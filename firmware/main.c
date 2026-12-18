#include <stdint.h>
#include "at32f403a.h"
#include "hd_fonts.h"
#include "dahai_splash.h"
#include "usb_cdc.h"
#include "usb_msc.h"
#include "ext_flash.h"
#include "rad_log.h"

/* RGB565 Cyber-Instrument Palette */
#define C_BG       0x0841
#define C_CARD     0x10A2
#define C_SEL      0x1947
#define C_BORDER   0x2965
#define C_GRID     0x18E3
#define C_WHITE    0xFFFF
#define C_GRAY     0x9CD3
#define C_CYAN     0x07FF
#define C_GREEN    0x07E0
#define C_AMBER    0xFD20
#define C_RED      0xF800
#define C_PURPLE   0xB81F

#define COREDEBUG_DEMCR REG32(0xE000EDFC)
#define DWT_CTRL        REG32(0xE0001000)
#define DWT_CYCCNT      REG32(0xE0001004)
#define DEBUG_CTRL      REG32(0xE0042004)

/* HV Safety Redline Constants (TMR4_CH2 -> PB7 @ 240MHz -> 9.000 kHz exact factory freq) */
#define HV_PWM_DIV        5u      /* 240MHz / 6 = 40.0 MHz */
#define HV_PWM_PR         4443u   /* 40MHz / 4444 = 9.000 kHz */
#define HV_PWM_MAX_DUTY   3333u   /* Hard cap: 75.0% MAX */
#define HV_PWM_NOM_DUTY   3277u   /* Factory measured: 73.75% (~380V) */
#define J321_CPM_PER_USVH 210u    /* Factory calibration from live SRAM */

volatile uint32_t g_ms = 0;
static volatile uint32_t g_tick_ms = 1;
static uint32_t g_sysclk_mhz = 240;
static uint8_t  g_usb_inited = 0;
static uint8_t  g_low_power  = 0;

/* Recent 1440 x 30s = 12h cached in SRAM + 2MB SPI Flash Ring Buffer (45.5 days @ 30s) */
rad_log_rec_t g_rad_log[RAD_LOG_CAP];
uint16_t      g_rad_log_head = 0;
uint16_t      g_rad_log_count = 0;
rad_log_rec_t g_rad_live_rec;

uint32_t        g_flog_count = 0;
static uint32_t g_flog_write_slot = 0;
static uint32_t g_flog_oldest_slot = 0;
static uint32_t g_flog_next_seq = 1;

static uint8_t flog_calc_chk(const flog_rec_t *r) {
  const uint8_t *p = (const uint8_t *)r;
  uint8_t c = 0x5Au;
  for (int i = 0; i < 15; i++) c ^= p[i];
  return c;
}

static uint8_t flog_valid(const flog_rec_t *r) {
  return (r->magic == FLOG_MAGIC && r->seq != 0u && r->seq != 0xFFFFFFFFu && r->chk == flog_calc_chk(r)) ? 1u : 0u;
}

static void flog_unpack(const flog_rec_t *fr, rad_log_rec_t *out) {
  out->rtc_sec   = fr->rtc_sec;
  out->usvh_x100 = fr->usvh_x100;
  out->cpm       = fr->cpm;
  out->bat_mv    = (uint16_t)(250u + (uint16_t)fr->bat_cv) * 10u;
  out->temp_c    = 0;
  out->rh_pct    = 0;
}

uint8_t flog_read_chrono(uint32_t idx, rad_log_rec_t *out) {
  if (idx >= g_flog_count) return 0u;
  uint32_t slot = (g_flog_oldest_slot + idx) % FLOG_SLOTS;
  flog_rec_t fr;
  ext_flash_read(FLOG_BASE + slot * 16u, (uint8_t *)&fr, 16u);
  if (!flog_valid(&fr)) return 0u;
  flog_unpack(&fr, out);
  return 1u;
}

static void flog_init(void) {
  g_flog_count = 0;
  g_flog_write_slot = 0;
  g_flog_oldest_slot = 0;
  g_flog_next_seq = 1;
  g_rad_log_head = 0;
  g_rad_log_count = 0;
  if (g_ext_flash_mb < 2u) return;

  uint32_t best_seq = 0, min_seq = 0xFFFFFFFFu;
  uint32_t best_sec = 0, min_sec = 0;
  uint8_t  found = 0;
  flog_rec_t fr;

  for (uint32_t sec = 0; sec < FLOG_SECTORS; sec++) {
    ext_flash_read(FLOG_BASE + sec * 4096u, (uint8_t *)&fr, 16u);
    if (flog_valid(&fr)) {
      if (!found || fr.seq > best_seq) { best_seq = fr.seq; best_sec = sec; }
      if (!found || fr.seq < min_seq)  { min_seq  = fr.seq; min_sec  = sec; }
      found = 1;
    }
  }
  if (!found) return;

  uint32_t best_slot = best_sec * FLOG_PER_SEC;
  for (uint32_t k = 1u; k < FLOG_PER_SEC; k++) {
    uint32_t s = best_sec * FLOG_PER_SEC + k;
    ext_flash_read(FLOG_BASE + s * 16u, (uint8_t *)&fr, 16u);
    if (flog_valid(&fr) && fr.seq > best_seq) {
      best_seq = fr.seq;
      best_slot = s;
    } else {
      break;
    }
  }

  g_flog_next_seq    = best_seq + 1u;
  g_flog_write_slot  = (best_slot + 1u) % FLOG_SLOTS;
  g_flog_oldest_slot = min_sec * FLOG_PER_SEC;
  if (g_flog_write_slot > g_flog_oldest_slot) {
    g_flog_count = g_flog_write_slot - g_flog_oldest_slot;
  } else if (g_flog_write_slot < g_flog_oldest_slot) {
    g_flog_count = FLOG_SLOTS - g_flog_oldest_slot + g_flog_write_slot;
  } else {
    g_flog_count = FLOG_SLOTS;
  }

  /* Preload most recent records into SRAM for instant on-device trend chart */
  uint32_t load_n = (g_flog_count < RAD_LOG_CAP) ? g_flog_count : RAD_LOG_CAP;
  uint32_t start_idx = g_flog_count - load_n;
  for (uint32_t i = 0; i < load_n; i++) {
    rad_log_rec_t rec;
    if (flog_read_chrono(start_idx + i, &rec)) {
      g_rad_log[g_rad_log_head] = rec;
      g_rad_log_head = (uint16_t)((g_rad_log_head + 1u) % RAD_LOG_CAP);
      if (g_rad_log_count < RAD_LOG_CAP) g_rad_log_count++;
    }
  }
}

static void flog_append(const rad_log_rec_t *r) {
  /* Update SRAM ring for on-device chart */
  g_rad_log[g_rad_log_head] = *r;
  g_rad_log_head = (uint16_t)((g_rad_log_head + 1u) % RAD_LOG_CAP);
  if (g_rad_log_count < RAD_LOG_CAP) g_rad_log_count++;

  if (g_ext_flash_mb < 2u) return;

  if ((g_flog_write_slot % FLOG_PER_SEC) == 0u) {
    ext_flash_erase_4k(FLOG_BASE + g_flog_write_slot * 16u);
    if (g_flog_count > 0u && g_flog_oldest_slot == g_flog_write_slot) {
      g_flog_oldest_slot = (g_flog_oldest_slot + FLOG_PER_SEC) % FLOG_SLOTS;
      g_flog_count = (g_flog_count > FLOG_PER_SEC) ? (g_flog_count - FLOG_PER_SEC) : 0u;
    }
  }

  flog_rec_t fr;
  fr.magic     = FLOG_MAGIC;
  fr.seq       = g_flog_next_seq++;
  fr.rtc_sec   = r->rtc_sec;
  fr.usvh_x100 = r->usvh_x100;
  fr.cpm       = r->cpm;
  uint32_t cv  = r->bat_mv / 10u;
  fr.bat_cv    = (cv <= 250u) ? 0u : ((cv >= 505u) ? 255u : (uint8_t)(cv - 250u));
  fr.chk       = flog_calc_chk(&fr);

  ext_flash_write_page(FLOG_BASE + g_flog_write_slot * 16u, (const uint8_t *)&fr, 16u);
  g_flog_write_slot = (g_flog_write_slot + 1u) % FLOG_SLOTS;
  if (g_flog_count < FLOG_SLOTS) g_flog_count++;
}

void SysTick_Handler(void) {
  g_ms += g_tick_ms;
  REG32(0x40003000) = 0xAAAA;
}

static void delay_ms(uint32_t ms) {
  uint32_t start = g_ms;
  while ((g_ms - start) < ms) {
    if (g_usb_inited && !g_low_power) usb_cdc_poll();
    __asm__ volatile("nop");
  }
}

static void delay_us(uint32_t us) {
  uint32_t cycles = us * (g_sysclk_mhz / 4u);
  while (cycles--) { __asm__ volatile("nop"); }
}

static void clock_init_240mhz(void) {
  COREDEBUG_DEMCR |= (1u << 24);
  DWT_CYCCNT = 0;
  DWT_CTRL |= 1u;
  DEBUG_CTRL |= (1u << 12) | (1u << 13);

  CRM_CTRL |= (1u << 16);
  uint32_t t = 500000;
  while (!(CRM_CTRL & (1u << 17)) && --t) {}
  if (!t) {
    g_sysclk_mhz = 8;
    SYST_RVR = 8000 - 1; SYST_CVR = 0; SYST_CSR = 7;
    return;
  }

  CRM_CFG = 0xA0352400; /* 8MHz * 30 = 240.000 MHz */
  CRM_CTRL |= (1u << 24);
  t = 500000;
  while (!(CRM_CTRL & (1u << 25)) && --t) {}
  if (!t) {
    g_sysclk_mhz = 8;
    SYST_RVR = 8000 - 1; SYST_CVR = 0; SYST_CSR = 7;
    return;
  }

  CRM_MISC2 |= (0x3u << 4);
  CRM_CFG = (CRM_CFG & ~0x3u) | 0x2u;
  while (((CRM_CFG >> 2) & 0x3u) != 0x2u) {}
  CRM_MISC2 &= ~(0x3u << 4);

  g_sysclk_mhz = 240;
  SYST_RVR = 240000 - 1; SYST_CVR = 0; SYST_CSR = 7;
}

/* ==================== Hardware 32.768kHz LEXT RTC ==================== */
static void rtc_wait_sync(void) {
  RTC_CTRLL &= ~(1u << 3);
  uint32_t t = 500000;
  while (!(RTC_CTRLL & (1u << 3)) && --t) {}
}

static void rtc_wait_done(void) {
  uint32_t t = 500000;
  while (!(RTC_CTRLL & (1u << 5)) && --t) {}
}

static void rtc_init_lext(void) {
  CRM_APB1EN |= (1u << 28) | (1u << 27);
  PWC_CTRL |= (1u << 8);
  if ((CRM_BPDC & 0x8303u) != 0x8103u) {
    CRM_BPDC |= (1u << 0);
    uint32_t t = 1000000;
    while (!(CRM_BPDC & (1u << 1)) && --t) {}
    if (t) {
      CRM_BPDC = (CRM_BPDC & ~(3u << 8)) | (1u << 8) | (1u << 15);
      rtc_wait_sync(); rtc_wait_done();
      RTC_CTRLL |= (1u << 4); RTC_DIVH = 0; RTC_DIVL = 32767; RTC_CTRLL &= ~(1u << 4);
      rtc_wait_done();
    }
  } else {
    rtc_wait_sync();
  }
}

static uint32_t rtc_get_sec(void) {
  uint16_t h1 = (uint16_t)RTC_CNTH, l = (uint16_t)RTC_CNTL, h2 = (uint16_t)RTC_CNTH;
  if (h1 != h2) l = (uint16_t)RTC_CNTL;
  return ((uint32_t)h2 << 16) | l;
}

static void rtc_set_sec(uint32_t sec) {
  CRM_APB1EN |= (1u << 28) | (1u << 27);
  PWC_CTRL |= (1u << 8);
  rtc_wait_done();
  RTC_CTRLL |= (1u << 4);
  RTC_DIVH = 0; RTC_DIVL = 32767;
  RTC_CNTH = (sec >> 16) & 0xFFFFu;
  RTC_CNTL = sec & 0xFFFFu;
  RTC_CTRLL &= ~(1u << 4);
  rtc_wait_done();
}

/* ==================== BLE UART5 (PB9=TX, PB8=RX via IOMUX_REMAP5[3:0]=1, PC10=WAKE) ==================== */
#define UART5_STS   REG32(0x40005000)
#define UART5_DT    REG32(0x40005004)
#define UART5_BAUDR REG32(0x40005008)
#define UART5_CTRL1 REG32(0x4000500C)

static uint8_t g_ble_on = 1;

static void ble_uart_init(void) {
  CRM_APB2EN |= (1u << 0) | (1u << 3) | (1u << 4);
  REG32(0x40010028) = (REG32(0x40010028) & ~0xFu) | 0x1u;
  gpio_cfg(GPIOB, 9, GPIO_AF_PP10);
  gpio_cfg(GPIOB, 8, GPIO_IN_FLOAT);
  gpio_cfg(GPIOC, 10, GPIO_OUT_PP10);
  GPIOC->CLR = (1u << 10);
  CRM_APB1EN |= (1u << 20);
  uint32_t pclk1 = (g_sysclk_mhz == 240) ? 120000000u : 8000000u;
  UART5_BAUDR = pclk1 / 115200u;
  UART5_CTRL1 = (1u << 13) | (1u << 3) | (1u << 2);
}

static void ble_uart_puts(const char *s) {
  while (*s) {
    uint32_t t = 50000;
    while (!(UART5_STS & (1u << 7)) && --t) {}
    UART5_DT = (uint8_t)*s++;
  }
}

static int ble_uart_getc(void) {
  if (UART5_STS & (1u << 5)) return (int)(UART5_DT & 0xFF);
  return -1;
}

uint32_t g_ext_flash_id = 0;
uint8_t  g_ext_flash_mb = 0;

/* ==================== Software I2C (PB10=SCL, PB11=SDA) + AHT20 ==================== */
#define I2C_SCL_H() (GPIOB->SCR = (1u << 10))
#define I2C_SCL_L() (GPIOB->CLR = (1u << 10))
#define I2C_SDA_H() (GPIOB->SCR = (1u << 11))
#define I2C_SDA_L() (GPIOB->CLR = (1u << 11))
#define I2C_SDA_IN()  do { gpio_cfg(GPIOB, 11, GPIO_IN_PUPD); GPIOB->SCR = (1u << 11); } while(0)
#define I2C_SDA_OUT() do { gpio_cfg(GPIOB, 11, GPIO_OUT_PP50); } while(0)
#define I2C_SDA_RD()  ((GPIOB->IDT >> 11) & 1u)

static void sw_i2c_start(void) { I2C_SDA_OUT(); I2C_SDA_H(); I2C_SCL_H(); delay_us(5); I2C_SDA_L(); delay_us(5); I2C_SCL_L(); delay_us(5); }
static void sw_i2c_stop(void)  { I2C_SDA_OUT(); I2C_SCL_L(); I2C_SDA_L(); delay_us(5); I2C_SCL_H(); delay_us(5); I2C_SDA_H(); delay_us(5); }

static uint8_t sw_i2c_write(uint8_t b) {
  I2C_SDA_OUT();
  for (int i = 0; i < 8; i++) {
    if (b & 0x80) I2C_SDA_H(); else I2C_SDA_L();
    delay_us(4); I2C_SCL_H(); delay_us(5); I2C_SCL_L(); delay_us(4);
    b <<= 1;
  }
  I2C_SDA_IN(); delay_us(4); I2C_SCL_H(); delay_us(5);
  uint8_t ack = (I2C_SDA_RD() == 0) ? 1u : 0u;
  I2C_SCL_L(); delay_us(4);
  return ack;
}

static uint8_t sw_i2c_read(uint8_t ack) {
  uint8_t v = 0; I2C_SDA_IN();
  for (int i = 0; i < 8; i++) {
    I2C_SCL_L(); delay_us(4); I2C_SCL_H(); delay_us(5);
    v = (uint8_t)((v << 1) | I2C_SDA_RD());
  }
  I2C_SCL_L(); I2C_SDA_OUT();
  if (ack) I2C_SDA_L(); else I2C_SDA_H();
  delay_us(4); I2C_SCL_H(); delay_us(5); I2C_SCL_L(); delay_us(4);
  return v;
}

static int16_t  g_temp_x10 = 0;
static uint16_t g_rh_x10   = 0;
static uint8_t  g_aht_ok   = 0;

static void aht20_trigger(void) {
  sw_i2c_start();
  if (!sw_i2c_write(0x70)) { sw_i2c_stop(); return; }
  sw_i2c_write(0xAC); sw_i2c_write(0x33); sw_i2c_write(0x00);
  sw_i2c_stop();
}

static void aht20_read(void) {
  sw_i2c_start();
  if (!sw_i2c_write(0x71)) { sw_i2c_stop(); return; }
  uint8_t d[6];
  for (int i = 0; i < 6; i++) d[i] = sw_i2c_read(i < 5 ? 1 : 0);
  sw_i2c_stop();
  if ((d[0] & 0x80) == 0) {
    uint32_t raw_rh = ((uint32_t)d[1] << 12) | ((uint32_t)d[2] << 4) | (d[3] >> 4);
    uint32_t raw_t  = (((uint32_t)d[3] & 0x0Fu) << 16) | ((uint32_t)d[4] << 8) | d[5];
    g_rh_x10   = (uint16_t)((raw_rh * 1000ull) >> 20);
    g_temp_x10 = (int16_t)(((raw_t * 2000ull) >> 20) - 500);
    g_aht_ok   = 1;
  }
}

/* ==================== LCD (Dynamic Landscape 320x240 <-> Portrait 240x320) ==================== */
static uint8_t  g_orient = 0; /* 0=LAND0(0x60), 1=LAND180(0xA0), 2=PORT0(0x00) */
static uint16_t g_lcd_w = 320u, g_lcd_h = 240u;

static void lcd_apply_orientation(void) {
  static const uint8_t mad[3] = {0x60, 0xA0, 0x00};
  LCD_CMD = 0x36;
  LCD_DATA = mad[g_orient % 3u];
  if (g_orient == 2) { g_lcd_w = 240u; g_lcd_h = 320u; }
  else               { g_lcd_w = 320u; g_lcd_h = 240u; }
}

static void lcd_set_window(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {
  LCD_CMD = 0x2A; LCD_DATA = x0 >> 8; LCD_DATA = x0 & 0xFF; LCD_DATA = x1 >> 8; LCD_DATA = x1 & 0xFF;
  LCD_CMD = 0x2B; LCD_DATA = y0 >> 8; LCD_DATA = y0 & 0xFF; LCD_DATA = y1 >> 8; LCD_DATA = y1 & 0xFF;
  LCD_CMD = 0x2C;
}

static void lcd_fill_rect(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color) {
  if (w == 0 || h == 0) return;
  lcd_set_window(x, y, x + w - 1, y + h - 1);
  uint8_t hi = color >> 8, lo = color & 0xFF;
  uint32_t n = (uint32_t)w * (uint32_t)h;
  while (n--) { LCD_DATA = hi; LCD_DATA = lo; }
}

static void lcd_draw_box(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t fill, uint16_t border) {
  lcd_fill_rect(x, y, w, h, fill);
  lcd_fill_rect(x, y, w, 1, border);
  lcd_fill_rect(x, y + h - 1, w, 1, border);
  lcd_fill_rect(x, y, 1, h, border);
  lcd_fill_rect(x + w - 1, y, 1, h, border);
}

static uint16_t blend565(uint16_t bg, uint16_t fg, uint8_t num, uint8_t den) {
  uint32_t br = (bg >> 11) & 0x1F, bgg = (bg >> 5) & 0x3F, bb = bg & 0x1F;
  uint32_t fr = (fg >> 11) & 0x1F, fgg = (fg >> 5) & 0x3F, fb = fg & 0x1F;
  uint32_t r = (br * (den - num) + fr * num) / den;
  uint32_t g = (bgg * (den - num) + fgg * num) / den;
  uint32_t b = (bb * (den - num) + fb * num) / den;
  return (uint16_t)((r << 11) | (g << 5) | b);
}

static void lcd_draw_aa_glyph(uint16_t x, uint16_t y, const uint8_t *glyph, uint8_t w, uint8_t h, uint8_t bpr, const uint16_t pal[4]) {
  lcd_set_window(x, y, x + w - 1, y + h - 1);
  for (uint8_t row = 0; row < h; row++) {
    const uint8_t *rp = glyph + (uint16_t)row * bpr;
    for (uint8_t col = 0; col < w; col++) {
      uint8_t lvl = (rp[col >> 2] >> (6 - ((col & 3) << 1))) & 3u;
      uint16_t c = pal[lvl];
      LCD_DATA = (uint8_t)(c >> 8);
      LCD_DATA = (uint8_t)(c & 0xFF);
    }
  }
}

static void make_pal(uint16_t pal[4], uint16_t fg, uint16_t bg) {
  pal[0] = bg;
  pal[1] = blend565(bg, fg, 1, 3);
  pal[2] = blend565(bg, fg, 2, 3);
  pal[3] = fg;
}

static void lcd_draw_str(uint16_t x, uint16_t y, const char *s, uint16_t fg, uint16_t bg, uint8_t scale) {
  uint16_t pal[4];
  make_pal(pal, fg, bg);
  if (scale >= 4) {
    while (*s) {
      char c = *s++;
      if (c == '.') {
        lcd_fill_rect(x, y, 14, FONT64_H, bg);
        lcd_fill_rect(x + 3, y + FONT64_H - 19, 8, 8, fg);
        x += 14;
      } else if ((c >= '0' && c <= '9') || c == '-') {
        int idx = (c == '-') ? 11 : (c - '0');
        lcd_draw_aa_glyph(x, y, font_aa_64[idx], FONT64_W, FONT64_H, FONT64_BPR, pal);
        x += FONT64_W;
      } else {
        lcd_fill_rect(x, y, 14, FONT64_H, bg);
        x += 14;
      }
    }
  } else if (scale == 3) {
    while (*s) {
      char c = *s++;
      if (c == '.') {
        lcd_fill_rect(x, y, 12, FONT48_H, bg);
        lcd_fill_rect(x + 3, y + FONT48_H - 14, 6, 6, fg);
        x += 12;
      } else if ((c >= '0' && c <= '9') || c == '-') {
        int idx = (c == '-') ? 11 : (c - '0');
        lcd_draw_aa_glyph(x, y, font_aa_48[idx], FONT48_W, FONT48_H, FONT48_BPR, pal);
        x += FONT48_W;
      } else {
        lcd_fill_rect(x, y, 12, FONT48_H, bg);
        x += 12;
      }
    }
  } else if (scale == 2) {
    while (*s) {
      char c = *s++;
      if (c < 0x20 || c > 0x7E) c = '?';
      lcd_draw_aa_glyph(x, y, font_aa_24[c - 0x20], FONT24_W, FONT24_H, FONT24_BPR, pal);
      x += FONT24_W;
    }
  } else {
    while (*s) {
      char c = *s++;
      if (c < 0x20 || c > 0x7E) c = '?';
      lcd_draw_aa_glyph(x, y, font_aa_16[c - 0x20], FONT16_W, FONT16_H, FONT16_BPR, pal);
      x += FONT16_W;
    }
  }
}

static void fmt_u32(char *buf, uint32_t v) {
  char tmp[12]; int i = 0;
  if (v == 0) { buf[0] = '0'; buf[1] = 0; return; }
  while (v > 0) { tmp[i++] = '0' + (v % 10); v /= 10; }
  int j = 0; while (i > 0) buf[j++] = tmp[--i];
  buf[j] = 0;
}

static void fmt_fixed2(char *buf, uint32_t val_x100) {
  uint32_t ip = val_x100 / 100, fp = val_x100 % 100;
  char tmp[12]; fmt_u32(tmp, ip);
  int i = 0; while (tmp[i]) { buf[i] = tmp[i]; i++; }
  buf[i++] = '.'; buf[i++] = '0' + (fp / 10); buf[i++] = '0' + (fp % 10); buf[i] = 0;
}

static int s_cat(char *dst, int pos, const char *src) {
  while (*src) dst[pos++] = *src++;
  dst[pos] = 0;
  return pos;
}

static void s_pad(char *dst, int pos, int width) {
  while (pos < width) dst[pos++] = ' ';
  dst[pos] = 0;
}

static uint8_t g_bl_level = 3; /* 0=OFF, 1=20%, 2=60%, 3=100%(HI) */

static void lcd_set_backlight(uint8_t pct) {
  if (pct == 0) { TMR12->CTRL1 = 0; gpio_cfg(GPIOB, 15, GPIO_OUT_PP10); GPIOB->CLR = (1u << 15); return; }
  if (pct >= 100) { TMR12->CTRL1 = 0; gpio_cfg(GPIOB, 15, GPIO_OUT_PP10); GPIOB->SCR = (1u << 15); return; }
  CRM_APB1EN |= (1u << 6);
  gpio_cfg(GPIOB, 15, GPIO_AF_PP10);
  TMR12->CTRL1 = 0; TMR12->DIV = 239; TMR12->PR = 249;
  TMR12->C2DT = (uint32_t)pct * 250u / 100u;
  TMR12->CM1 = 0x6800; TMR12->CCTRL = 0x0010; TMR12->SWEVT = 1; TMR12->CTRL1 = 0x0081;
}

static uint16_t lcd_init(void) {
  CRM_APB2EN |= (1u << 0) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5);
  CRM_AHBEN  |= (1u << 8);
  IOMUX_REMAP  = 0x02000000; IOMUX_REMAP2 = 0x00000400; IOMUX_REMAP6 = 0x09020000;

  gpio_cfg(GPIOA, 2, GPIO_AF_PP50);  gpio_cfg(GPIOA, 3, GPIO_AF_PP50);
  gpio_cfg(GPIOA, 4, GPIO_AF_PP50);  gpio_cfg(GPIOA, 5, GPIO_AF_PP50);
  gpio_cfg(GPIOB, 14, GPIO_AF_PP50);
  gpio_cfg(GPIOC, 3, GPIO_AF_PP50);  gpio_cfg(GPIOC, 4, GPIO_AF_PP50);
  gpio_cfg(GPIOC, 5, GPIO_AF_PP50);  gpio_cfg(GPIOC, 6, GPIO_AF_PP50);
  gpio_cfg(GPIOC, 11, GPIO_AF_PP50); gpio_cfg(GPIOC, 12, GPIO_AF_PP50);
  gpio_cfg(GPIOD, 2, GPIO_AF_PP50);
  gpio_cfg(GPIOB, 13, GPIO_OUT_PP50);
  lcd_set_backlight(0);

  XMC_BK1CTRL4 = 0x00005081; XMC_BK1TMG4 = 0x00000202;
  GPIOB->SCR = (1u << 13); delay_ms(50);
  GPIOB->CLR = (1u << 13); delay_ms(50);
  GPIOB->SCR = (1u << 13); delay_ms(100);

  LCD_CMD = 0xDB; (void)LCD_DATA; uint8_t id1 = LCD_DATA;
  LCD_CMD = 0xDC; (void)LCD_DATA; uint8_t id2 = LCD_DATA;
  uint16_t id = ((uint16_t)id1 << 8) | id2;
  LCD_CMD = 0x11; delay_ms(120);

  if (id == 0x81B3) {
    LCD_CMD = 0xB2; LCD_DATA = 0x0C; LCD_DATA = 0x0C; LCD_DATA = 0x00; LCD_DATA = 0x33; LCD_DATA = 0x33;
    LCD_CMD = 0x35; LCD_DATA = 0x00; LCD_CMD = 0x36; LCD_DATA = 0x60; LCD_CMD = 0x3A; LCD_DATA = 0x05;
    LCD_CMD = 0xB7; LCD_DATA = 0x06; LCD_CMD = 0xBB; LCD_DATA = 0x1F; LCD_CMD = 0xC0; LCD_DATA = 0x2C;
    LCD_CMD = 0xC2; LCD_DATA = 0x01; LCD_CMD = 0xC3; LCD_DATA = 0x00; LCD_CMD = 0xC6; LCD_DATA = 0x0F;
    LCD_CMD = 0xD0; LCD_DATA = 0xA4; LCD_DATA = 0xA1; LCD_CMD = 0xD6; LCD_DATA = 0xA1;
    LCD_CMD = 0x21; LCD_CMD = 0x29;
  } else {
    LCD_CMD = 0x36; LCD_DATA = 0x60; LCD_CMD = 0x3A; LCD_DATA = 0x05;
    LCD_CMD = 0xB2; LCD_DATA = 0x0C; LCD_DATA = 0x0C; LCD_DATA = 0x00; LCD_DATA = 0x33; LCD_DATA = 0x33;
    LCD_CMD = 0xB7; LCD_DATA = 0x35; LCD_CMD = 0xBB; LCD_DATA = 0x3B; LCD_CMD = 0xC0; LCD_DATA = 0x2C;
    LCD_CMD = 0xC2; LCD_DATA = 0x01; LCD_CMD = 0xC3; LCD_DATA = 0x0A; LCD_CMD = 0xC4; LCD_DATA = 0x20;
    LCD_CMD = 0xC6; LCD_DATA = 0x0F; LCD_CMD = 0xD0; LCD_DATA = 0xA4; LCD_DATA = 0xA1;
    LCD_CMD = 0x21; LCD_CMD = 0x29;
  }
  delay_ms(20);
  lcd_fill_rect(0, 0, g_lcd_w, g_lcd_h, C_BG);
  lcd_set_backlight(100);
  return id;
}

/* ==================== Buzzer & HV Boost ==================== */
static uint8_t g_sound_on  = 0; /* Silent CPM by default */
static uint8_t g_hv_on     = 0;
static uint8_t g_unit      = 0; /* 0=uSv/h, 1=uR/h, 2=CPM */
static uint8_t g_alarm_idx = 2; /* 0=OFF, 1=0.30, 2=0.50, 3=1.00, 4=2.50 uSv/h */
static uint8_t g_aoff_idx  = 2; /* 0=OFF, 1=30s, 2=60s, 3=5m (battery auto-sleep) */
static const uint16_t g_alarm_x100[5] = {0u, 30u, 50u, 100u, 250u};
static const uint16_t g_aoff_secs[4]  = {0u, 30u, 60u, 300u};
static uint8_t  g_screen_sleeping = 0;
static uint32_t g_idle_sec = 0;
static uint8_t  g_usb_plugged = 0;
static uint8_t  g_low_bat_alert = 0;
static uint8_t  g_json_stream = 1; /* 1=auto 1Hz JSON, 0=quiet interactive console */

static void serial_print_menu(void) {
  static const char *u_s[3]  = {"uSv/h", "uR/h", "CPM"};
  static const char *a_s[5]  = {"OFF", "0.30", "0.50", "1.00", "2.50"};
  static const char *ao_s[4] = {"OFF", "30s", "60s", "5m"};
  static const char *r_s[3]  = {"L-0", "L-180", "PORT"};
  char nb[16];
  usb_cdc_puts("\r\n======== OpenND1 v3.7 Serial Menu ========\r\n");
  usb_cdc_puts(" [1/H] 380V HV        : "); usb_cdc_puts(g_hv_on ? "ON\r\n" : "OFF\r\n");
  usb_cdc_puts(" [2/M] Particle Sound : "); usb_cdc_puts(g_sound_on ? "ON\r\n" : "MUT\r\n");
  usb_cdc_puts(" [3]   Display Unit   : "); usb_cdc_puts(u_s[g_unit % 3u]); usb_cdc_puts("\r\n");
  usb_cdc_puts(" [4]   Alarm Thresh   : "); usb_cdc_puts(a_s[g_alarm_idx % 5u]); usb_cdc_puts("\r\n");
  usb_cdc_puts(" [5]   Battery AOFF   : "); usb_cdc_puts(ao_s[g_aoff_idx & 3u]); usb_cdc_puts("\r\n");
  usb_cdc_puts(" [6]   BLE Telemetry  : "); usb_cdc_puts(g_ble_on ? "ON\r\n" : "OFF\r\n");
  usb_cdc_puts(" [7/F] Screen Rotate  : "); usb_cdc_puts(r_s[g_orient % 3u]); usb_cdc_puts("\r\n");
  usb_cdc_puts(" [8/S] 1Hz JSON Stream: "); usb_cdc_puts(g_json_stream ? "ON\r\n" : "PAUSED\r\n");
  usb_cdc_puts(" [9/R] Reset Session  | Flash Logs: "); fmt_u32(nb, g_flog_count); usb_cdc_puts(nb); usb_cdc_puts("\r\n");
  usb_cdc_puts(" [D]   16MB FAT16 U-Disk (RAD_LOG.CSV)\r\n");
  usb_cdc_puts(" [T]   Sync RTC       : T<unix_sec>\r\n");
  usb_cdc_puts(" [B]   BLE AT Bridge  : B<AT_cmd>\r\n");
  usb_cdc_puts(" [P]   Standby Power-Off\r\n");
  usb_cdc_puts(" [U]   Reboot to USB Bootloader\r\n");
  usb_cdc_puts(" [?]   Show this menu\r\n");
  usb_cdc_puts("==========================================\r\n> ");
}

static void buzzer_click(uint32_t freq_hz, uint32_t ms) {
  CRM_APB1EN |= (1u << 1);
  gpio_cfg(GPIOA, 6, GPIO_AF_PP10);
  uint32_t pr = (1000000u / freq_hz) - 1;
  TMR3->CTRL1 = 0; TMR3->DIV = g_sysclk_mhz - 1; TMR3->PR = pr; TMR3->C1DT = pr / 4;
  TMR3->CM1 = 0x0068; TMR3->CCTRL = 0x0001; TMR3->SWEVT = 1; TMR3->CTRL1 = 0x0081;
  delay_ms(ms);
  TMR3->CTRL1 = 0;
  gpio_cfg(GPIOA, 6, GPIO_IN_FLOAT);
}

static void hv_stop_safe(void) {
  TMR4->CTRL1 = 0; TMR4->C2DT = 0;
  gpio_cfg(GPIOB, 7, GPIO_OUT_PP10); GPIOB->CLR = (1u << 7);
  g_hv_on = 0;
}

static void hv_start_soft(uint16_t target_duty) {
  if (g_sysclk_mhz != 240) { hv_stop_safe(); return; }
  if (target_duty > HV_PWM_MAX_DUTY) target_duty = HV_PWM_MAX_DUTY;
  CRM_APB1EN |= (1u << 2);
  gpio_cfg(GPIOB, 7, GPIO_AF_PP10);
  TMR4->CTRL1 = 0; TMR4->DIV = HV_PWM_DIV; TMR4->PR = HV_PWM_PR; TMR4->C2DT = 0;
  TMR4->CM1 = 0x6800; TMR4->CCTRL = 0x0010; TMR4->SWEVT = 1; TMR4->CTRL1 = 0x0081;
  for (uint16_t d = 400; d <= target_duty; d += 250) { TMR4->C2DT = d; delay_ms(20); }
  TMR4->C2DT = target_duty;
  g_hv_on = 1;
}

static void enter_standby_poweroff(void) {
  hv_stop_safe();
  if (g_low_power) {
    CRM_AHBEN |= (1u << 8);
    g_low_power = 0;
  }
  lcd_fill_rect(0, 0, g_lcd_w, g_lcd_h, C_BG);
  lcd_draw_str((g_lcd_w - 117u) / 2u, (g_lcd_h - 24u) / 2u, "POWER OFF", C_AMBER, C_BG, 2);
  buzzer_click(2200, 60); delay_ms(30); buzzer_click(1400, 100);
  while ((GPIOA->IDT & 1u) != 0) { delay_ms(10); }
  delay_ms(100);
  lcd_set_backlight(0);
  LCD_CMD = 0x28; LCD_CMD = 0x10; delay_ms(20);
  GPIOB->CLR = (1u << 2);
  GPIOC->CLR = (1u << 9);
  CRM_APB1EN |= (1u << 28) | (1u << 27);
  PWC_CTRL |= (1u << 2) | (1u << 3) | (1u << 1);
  PWC_CTRLSTS |= (1u << 8);
  SCB_SCR |= (1u << 2);
  __asm__ volatile("dsb");
  __asm__ volatile("wfi");
  while (1) { __asm__ volatile("wfi"); }
}

/* ==================== Geiger & ADC ==================== */
static void geiger_counter_init(void) {
  CRM_APB1EN |= (1u << 0);
  TMR2->CTRL1 = 0; TMR2->DIV = g_sysclk_mhz - 1; TMR2->PR = 0xFFFF;
  TMR2->CVAL = 0; TMR2->SWEVT = 1; TMR2->CTRL1 = 0x0001;

  CRM_APB2EN |= (1u << 13);
  gpio_cfg(GPIOC, 7, GPIO_IN_FLOAT);
  TMR8->CTRL1 = 0; TMR8->DIV = 0; TMR8->PR = 0xFFFF; TMR8->CVAL = 0;
  TMR8->CM1 = 0x9100; TMR8->CCTRL = 0x0030; TMR8->STCTRL = 0x0067; TMR8->CTRL1 = 0x0001;
}

static void adc1_init(void) {
  CRM_APB2EN |= (1u << 9);
  gpio_cfg(GPIOB, 0, GPIO_ANALOG);
  ADC1_CTRL2 = (1u << 0) | (1u << 20) | (7u << 17) | (1u << 23);
  delay_ms(2);
  ADC1_CTRL2 |= (1u << 3); while (ADC1_CTRL2 & (1u << 3)) {}
  ADC1_CTRL2 |= (1u << 2); while (ADC1_CTRL2 & (1u << 2)) {}
  ADC1_SPT1 = 0x00FFFFFF; ADC1_SPT2 = 0x3FFFFFFF; ADC1_OSQ1 = 0;
}

static uint16_t adc1_read(uint8_t ch) {
  ADC1_OSQ3 = ch & 0x1F;
  ADC1_STS = 0;
  ADC1_CTRL2 |= (1u << 22);
  uint32_t t = 50000;
  while (!(ADC1_STS & (1u << 1)) && --t) {}
  return (uint16_t)(ADC1_ODT & 0xFFF);
}

/* ==================== Quantum TRNG ==================== */
static uint32_t g_last_pulse_us = 0, g_dt1 = 0, g_dt2 = 0;
static uint8_t  g_have_dt = 0;
static uint32_t g_trng_bits = 0;
static uint64_t g_trng_word = 0;

static void trng_feed_pulse(uint32_t now_us) {
  if (g_last_pulse_us != 0) {
    uint32_t dt = now_us - g_last_pulse_us;
    if (!g_have_dt) { g_dt1 = dt; g_have_dt = 1; }
    else {
      g_dt2 = dt;
      if (dt != g_dt1) {
        g_trng_word = (g_trng_word << 1) | ((dt > g_dt1) ? 1u : 0u);
        g_trng_bits++;
      }
      g_have_dt = 0;
    }
  }
  g_last_pulse_us = now_us;
}

/* ==================== Flash Settings Persistence (0x0807F800) ==================== */
#define CFG_FLASH_ADDR 0x0807F800u
#define CFG_MAGIC      0x4E443135u /* "ND15" */
#define FLASH_UNLOCK   REG32(0x40022004)
#define FLASH_STS      REG32(0x4002200C)
#define FLASH_CTRL     REG32(0x40022010)
#define FLASH_ADDR_REG REG32(0x40022014)

static void cfg_load(void) {
  uint32_t m = REG32(CFG_FLASH_ADDR);
  uint32_t v = REG32(CFG_FLASH_ADDR + 4u);
  uint32_t c = REG32(CFG_FLASH_ADDR + 8u);
  if (m == CFG_MAGIC && c == (m ^ v ^ 0xA55A1234u)) {
    uint8_t o  = (uint8_t)(v & 0x0Fu);
    uint8_t s  = (uint8_t)((v >> 4) & 0x0Fu);
    uint8_t b  = (uint8_t)((v >> 8) & 0x0Fu);
    uint8_t u  = (uint8_t)((v >> 12) & 0x0Fu);
    uint8_t a  = (uint8_t)((v >> 16) & 0x0Fu);
    uint8_t ao = (uint8_t)((v >> 20) & 0x0Fu);
    uint8_t bl = (uint8_t)((v >> 24) & 0x0Fu);
    if (o < 3u) g_orient = o;
    g_sound_on = s ? 1u : 0u;
    if (b >= 1u && b <= 3u) g_bl_level = b;
    if (u < 3u) g_unit = u;
    if (a < 5u) g_alarm_idx = a;
    if (ao < 4u) g_aoff_idx = ao;
    g_ble_on = bl ? 1u : 0u;
  }
}

static void cfg_save(void) {
  uint32_t v = (uint32_t)g_orient
             | ((uint32_t)g_sound_on << 4)
             | ((uint32_t)(g_bl_level ? g_bl_level : 2u) << 8)
             | ((uint32_t)g_unit << 12)
             | ((uint32_t)g_alarm_idx << 16)
             | ((uint32_t)g_aoff_idx << 20)
             | ((uint32_t)g_ble_on << 24);
  uint32_t words[3] = { CFG_MAGIC, v, CFG_MAGIC ^ v ^ 0xA55A1234u };
  if (FLASH_CTRL & (1u << 7)) {
    FLASH_UNLOCK = 0x45670123u;
    FLASH_UNLOCK = 0xCDEF89ABu;
  }
  while (FLASH_STS & 1u) {}
  FLASH_STS = (1u << 5) | (1u << 4) | (1u << 2);
  FLASH_CTRL |= (1u << 1);
  FLASH_ADDR_REG = CFG_FLASH_ADDR;
  FLASH_CTRL |= (1u << 6);
  while (FLASH_STS & 1u) {}
  FLASH_CTRL &= ~(1u << 1);
  FLASH_CTRL |= (1u << 0);
  for (uint32_t i = 0; i < 6u; i++) {
    uint16_t hw = ((const uint16_t *)words)[i];
    REG16(CFG_FLASH_ADDR + i * 2u) = hw;
    while (FLASH_STS & 1u) {}
  }
  FLASH_CTRL &= ~(1u << 0);
}

/* ==================== OpenND1 v3.0 Menu-First UI ==================== */
#define PAGE_DESK  0 /* Real-time Geiger HUD */
#define PAGE_HIST  1 /* 24h History Trend Graph */
#define PAGE_STATS 2 /* Cumulative Dose & Diagnostics */
#define PAGE_MENU  3 /* 10-Item Paginated Menu (ALL extra features & settings!) */
#define PAGE_CLOCK 4 /* Sub-tool: Giant Cyber Desk Clock HUD */
#define PAGE_TRNG  5 /* Sub-tool: Quantum Decay 64-bit TRNG */

#define MENU_ITEMS 12u

static uint8_t  g_page = PAGE_DESK;
static uint8_t  g_menu_idx = 0;
static uint16_t g_sec_ring[76];
static uint8_t  g_sec_idx = 0;
static uint32_t g_uptime_sec = 0;
static uint32_t g_total_pulses = 0;
static uint32_t g_max_usvh_x100 = 0;
static uint16_t g_min_pulses = 0;
static uint8_t  g_min_sec_cnt = 0;
static uint8_t  g_alarm_active = 0;

static void reset_session_data(void) {
  g_total_pulses = 0;
  g_uptime_sec = 0;
  g_max_usvh_x100 = 0;
  g_min_pulses = 0;
  g_min_sec_cnt = 0;
  for (int i = 0; i < 76; i++) g_sec_ring[i] = 0;
}

static void draw_header(void) {
  uint16_t hbg = g_alarm_active ? 0x6000 : C_CARD;
  uint16_t acc = g_alarm_active ? C_RED  : C_CYAN;
  lcd_fill_rect(0, 0, g_lcd_w, 32, hbg);
  lcd_fill_rect(0, 32, g_lcd_w, 2, acc);
  if (g_page == PAGE_DESK)       lcd_draw_str(8, 4, "OPEN-ND1", g_alarm_active ? C_RED : C_CYAN, hbg, 2);
  else if (g_page == PAGE_HIST)  lcd_draw_str(8, 4, "24H-LOG ", C_GREEN, hbg, 2);
  else if (g_page == PAGE_STATS) lcd_draw_str(8, 4, "DOSE-LOG", C_AMBER, hbg, 2);
  else if (g_page == PAGE_CLOCK) lcd_draw_str(8, 4, "DESK-CLK", C_CYAN, hbg, 2);
  else if (g_page == PAGE_TRNG)  lcd_draw_str(8, 4, "Q-TRNG  ", C_PURPLE, hbg, 2);
  else {
    lcd_draw_str(8, 4, (g_menu_idx < 6u) ? "MENU 1/2" : "MENU 2/2", C_AMBER, hbg, 2);
  }

  uint16_t bx = g_lcd_w - 82u;
  if (g_hv_on) {
    lcd_draw_box(bx, 3, 74, 26, 0x4100, C_AMBER);
    lcd_draw_str(bx + 11u, 4, "380V", C_AMBER, 0x4100, 2);
  } else {
    lcd_draw_box(bx, 3, 74, 26, 0x0240, C_GREEN);
    lcd_draw_str(bx + 11u, 4, "SAFE", C_GREEN, 0x0240, 2);
  }
}

static void draw_waveform(uint16_t gx, uint16_t gy, uint16_t gw, uint16_t gh, uint8_t bars) {
  lcd_fill_rect(gx, gy, gw, gh, C_BG);
  lcd_fill_rect(gx, gy + gh / 3, gw, 1, C_GRID);
  lcd_fill_rect(gx, gy + (gh * 2) / 3, gw, 1, C_GRID);

  uint16_t maxv = 4;
  for (int i = 0; i < bars; i++) {
    int idx = (g_sec_idx - bars + i + 76) % 76;
    if (g_sec_ring[idx] > maxv) maxv = g_sec_ring[idx];
  }
  for (int i = 0; i < bars; i++) {
    int idx = (g_sec_idx - bars + i + 76) % 76;
    uint16_t v = g_sec_ring[idx];
    uint16_t bh = (uint16_t)(((uint32_t)v * (gh - 2)) / maxv);
    if (v > 0 && bh < 2) bh = 2;
    if (bh > 0) lcd_fill_rect(gx + i * 4, gy + gh - bh, 3, bh, (v >= 3) ? C_AMBER : C_CYAN);
  }
}

static void draw_seg_bar(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint32_t usvh_x100, uint16_t col) {
  uint16_t segs = w / 7u;
  uint32_t lit = (usvh_x100 * segs) / 100u;
  if (usvh_x100 > 0u && lit == 0u) lit = 1u;
  if (lit > segs) lit = segs;
  for (uint16_t i = 0; i < segs; i++) {
    uint16_t c = (i < lit) ? col : C_BG;
    lcd_fill_rect(x + i * 7u, y, 5u, h, c);
  }
}

static void draw_history_chart(uint16_t gx, uint16_t gy, uint16_t gw, uint16_t gh, uint8_t bars, uint16_t live_u) {
  lcd_fill_rect(gx, gy, gw, gh, C_BG);
  lcd_fill_rect(gx, gy + gh / 3, gw, 1, C_GRID);
  lcd_fill_rect(gx, gy + (gh * 2) / 3, gw, 1, C_GRID);

  uint16_t total = g_rad_log_count + 1u; /* include live current minute at right edge */
  uint16_t n = (total < bars) ? total : bars;
  uint16_t maxu = 50u; /* minimum 0.50 uSv/h full-scale */
  for (uint16_t k = 0; k < n; k++) {
    uint16_t v;
    if (k == n - 1u) {
      v = live_u;
    } else {
      uint16_t back = (n - 1u) - k; /* 1..g_rad_log_count */
      uint16_t idx = (uint16_t)((g_rad_log_head + RAD_LOG_CAP - back) % RAD_LOG_CAP);
      v = g_rad_log[idx].usvh_x100;
    }
    if (v > maxu) maxu = v;
  }

  uint16_t x_off = (uint16_t)((bars - n) * 4u);
  for (uint16_t k = 0; k < n; k++) {
    uint16_t v;
    if (k == n - 1u) {
      v = live_u;
    } else {
      uint16_t back = (n - 1u) - k;
      uint16_t idx = (uint16_t)((g_rad_log_head + RAD_LOG_CAP - back) % RAD_LOG_CAP);
      v = g_rad_log[idx].usvh_x100;
    }
    uint16_t bh = (uint16_t)(((uint32_t)v * (gh - 4u)) / maxu);
    if (v > 0 && bh < 2) bh = 2;
    uint16_t col = (v >= 50u) ? C_RED : ((v >= 30u) ? C_AMBER : ((k == n - 1u) ? C_CYAN : C_GREEN));
    if (bh > 0) lcd_fill_rect(gx + x_off + k * 4u, gy + gh - bh, 3, bh, col);
  }
}

static void draw_menu_items(void) {
  static const char *labels[MENU_ITEMS] = {
    "UNIT ", "ALRM ", "SND  ", "BL   ", "ROT  ", "HV   ",
    "AOFF ", "BLE  ", "CLCK ", "TRNG ", "UDISK", "RESET"
  };
  static const char *unit_str[3] = {"uSv", "uRh", "CPM"};
  static const char *alrm_str[5] = {"OFF", "0.3", "0.5", "1.0", "2.5"};
  static const char *bl_str[4]   = {"OFF", "20%", "60%", "HI "};
  static const char *rot_str[3]  = {"L-0", "L18", "PRT"};
  static const char *aoff_str[4] = {"OFF", "30s", "60s", "5m "};

  uint8_t land = (g_lcd_w == 320u);
  uint8_t page0 = (g_menu_idx < 6u) ? 0u : 6u;

  /* Update page indicator in header */
  lcd_draw_str(8, 4, (page0 == 0u) ? "MENU 1/2" : "MENU 2/2", C_AMBER, g_alarm_active ? 0x6000 : C_CARD, 2);

  for (uint8_t slot = 0; slot < 6; slot++) {
    uint8_t i = page0 + slot;
    uint16_t x = land ? ((slot < 3) ? 8 : 164) : 8;
    uint16_t y = land ? (42 + (slot % 3) * 52) : (40 + slot * 39);
    uint16_t w = land ? 148 : 224;
    uint16_t h = land ? 44  : 34;

    if (i >= MENU_ITEMS) {
      lcd_fill_rect(x, y, w, h, C_BG);
      continue;
    }

    uint16_t ty = land ? (y + 10) : (y + 5);
    uint16_t vx = land ? (x + 98) : (x + 172);
    uint16_t bg = (i == g_menu_idx) ? C_SEL : C_CARD;
    uint16_t bd = (i == g_menu_idx) ? C_CYAN : C_BORDER;
    lcd_draw_box(x, y, w, h, bg, bd);
    if (i == g_menu_idx) lcd_fill_rect(x + 2, y + 4, 4, h - 8, C_CYAN);
    lcd_draw_str(x + 10, ty, labels[i], (i == g_menu_idx) ? C_CYAN : C_WHITE, bg, 2);

    if (i == 0)       lcd_draw_str(vx, ty, unit_str[g_unit % 3u], C_CYAN, bg, 2);
    else if (i == 1)  lcd_draw_str(vx, ty, alrm_str[g_alarm_idx % 5u], g_alarm_idx ? C_RED : C_GRAY, bg, 2);
    else if (i == 2)  lcd_draw_str(vx, ty, g_sound_on ? "ON " : "MUT", g_sound_on ? C_CYAN : C_GRAY, bg, 2);
    else if (i == 3)  lcd_draw_str(vx, ty, bl_str[g_bl_level & 3u], (g_bl_level == 0) ? C_GRAY : C_AMBER, bg, 2);
    else if (i == 4)  lcd_draw_str(vx, ty, rot_str[g_orient % 3u], C_PURPLE, bg, 2);
    else if (i == 5)  lcd_draw_str(vx, ty, g_hv_on ? "ON " : "OFF", g_hv_on ? C_AMBER : C_GREEN, bg, 2);
    else if (i == 6)  lcd_draw_str(vx, ty, aoff_str[g_aoff_idx & 3u], g_aoff_idx ? C_GREEN : C_GRAY, bg, 2);
    else if (i == 7)  lcd_draw_str(vx, ty, g_ble_on ? "ON " : "OFF", g_ble_on ? C_CYAN : C_GRAY, bg, 2);
    else if (i == 8)  lcd_draw_str(vx, ty, "GO ", C_CYAN, bg, 2);
    else if (i == 9)  lcd_draw_str(vx, ty, "GO ", C_PURPLE, bg, 2);
    else if (i == 10) lcd_draw_str(vx, ty, "GO ", C_GREEN, bg, 2);
    else if (i == 11) lcd_draw_str(vx, ty, "CLR", C_RED, bg, 2);
  }
}

static void draw_page_static(void) {
  lcd_fill_rect(0, 34, g_lcd_w, g_lcd_h - 34, C_BG);
  draw_header();
  uint8_t land = (g_lcd_w == 320u);
  static const char *unit_lbl[3] = {"uSv/h", "uR/h ", "CPM  "};

  if (g_page == PAGE_DESK) {
    if (land) {
      lcd_draw_box(2,   35, 206, 111, C_CARD, C_BORDER);
      lcd_draw_str(135, 42, unit_lbl[g_unit % 3u], C_CYAN, C_CARD, 2);
      lcd_draw_box(211, 35, 107,  35, C_CARD, C_BORDER);
      lcd_draw_str(215, 43, "AVG", C_GRAY, C_CARD, 1);
      lcd_draw_box(211, 73, 107,  35, C_CARD, C_BORDER);
      lcd_draw_str(215, 81, "MAX", C_GRAY, C_CARD, 1);
      lcd_draw_box(211, 111, 107, 35, C_CARD, C_BORDER);
      lcd_draw_box(2,   150, 316, 88, C_CARD, C_BORDER);
    } else {
      lcd_draw_box(2,   35, 236, 115, C_CARD, C_BORDER);
      lcd_draw_str(140, 62, unit_lbl[g_unit % 3u], C_CYAN, C_CARD, 2);
      lcd_draw_box(2,   154, 116, 30, C_CARD, C_BORDER);
      lcd_draw_str(7,   160, "AVG", C_GRAY, C_CARD, 1);
      lcd_draw_box(122, 154, 116, 30, C_CARD, C_BORDER);
      lcd_draw_str(127, 160, "MAX", C_GRAY, C_CARD, 1);
      lcd_draw_box(2,   188, 116, 30, C_CARD, C_BORDER);
      lcd_draw_str(7,   194, "CPM", C_GRAY, C_CARD, 1);
      lcd_draw_box(122, 188, 116, 30, C_CARD, C_BORDER);
      lcd_draw_str(127, 194, "N:",  C_GRAY, C_CARD, 1);
      lcd_draw_box(2,   222, 236, 96, C_CARD, C_BORDER);
    }
  } else if (g_page == PAGE_HIST) {
    if (land) {
      lcd_draw_box(3, 36, 314, 44, C_CARD, C_BORDER);
      lcd_draw_box(3, 84, 314, 153, C_CARD, C_BORDER);
      lcd_draw_str(10, 88, "30s FLASH LOG (136 DAYS)", C_GREEN, C_CARD, 1);
    } else {
      lcd_draw_box(3, 36, 234, 72, C_CARD, C_BORDER);
      lcd_draw_box(3, 112, 234, 205, C_CARD, C_BORDER);
      lcd_draw_str(10, 118, "30s FLASH LOG (136D)", C_GREEN, C_CARD, 1);
    }
  } else if (g_page == PAGE_STATS) {
    if (land) {
      lcd_draw_box(3,   36, 155, 102, C_CARD, C_BORDER);
      lcd_draw_str(10,  40, "PEAK (uSv/h)", C_AMBER, C_CARD, 1);
      lcd_draw_box(162, 36, 155, 102, C_CARD, C_BORDER);
      lcd_draw_str(169, 40, "DOSE (nSv)", C_CYAN, C_CARD, 1);
      lcd_draw_box(3,  142, 314, 95, C_CARD, C_BORDER);
    } else {
      lcd_draw_box(3,  36, 234, 92, C_CARD, C_BORDER);
      lcd_draw_str(10, 40, "PEAK RATE (uSv/h)", C_AMBER, C_CARD, 1);
      lcd_draw_box(3, 132, 234, 92, C_CARD, C_BORDER);
      lcd_draw_str(10, 136, "TOTAL DOSE (nSv)", C_CYAN, C_CARD, 1);
      lcd_draw_box(3, 228, 234, 89, C_CARD, C_BORDER);
    }
  } else if (g_page == PAGE_CLOCK) {
    if (land) {
      lcd_draw_box(3,  36, 314, 110, C_CARD, C_BORDER);
      lcd_draw_box(3, 150, 314,  87, C_CARD, C_BORDER);
    } else {
      lcd_draw_box(3,  36, 234, 138, C_CARD, C_BORDER);
      lcd_draw_box(3, 178, 234, 139, C_CARD, C_BORDER);
    }
  } else if (g_page == PAGE_TRNG) {
    if (land) {
      lcd_draw_box(3,  36, 314, 106, C_CARD, C_BORDER);
      lcd_draw_str(12, 42, "QUANTUM DECAY 64-BIT HEX", C_PURPLE, C_CARD, 1);
      lcd_draw_box(3, 146, 314,  91, C_CARD, C_BORDER);
    } else {
      lcd_draw_box(3,  36, 234, 142, C_CARD, C_BORDER);
      lcd_draw_str(10, 42, "QUANTUM 64-BIT HEX", C_PURPLE, C_CARD, 1);
      lcd_draw_box(3, 182, 234, 135, C_CARD, C_BORDER);
    }
  } else {
    draw_menu_items();
    if (land) {
      lcd_draw_box(8, 198, 304, 36, C_CARD, C_BORDER);
      lcd_draw_str(16, 207, "UP/DN:SEL  OK:SET  BACK:EXIT", C_GRAY, C_CARD, 1);
    } else {
      lcd_draw_box(8, 276, 224, 36, C_CARD, C_BORDER);
      lcd_draw_str(16, 285, "OK:SET   BACK:EXIT", C_GRAY, C_CARD, 1);
    }
  }
}

static void draw_boot_splash(void) {
  lcd_fill_rect(0, 0, g_lcd_w, g_lcd_h, C_BG);
  uint16_t lx = (g_lcd_w - DAHAI_LOGO_W) / 2u;
  uint16_t ly = 22u;
  lcd_set_window(lx, ly, lx + DAHAI_LOGO_W - 1u, ly + DAHAI_LOGO_H - 1u);
  for (uint16_t y = 0; y < DAHAI_LOGO_H; y++) {
    for (uint16_t bx = 0; bx < DAHAI_LOGO_WB; bx++) {
      uint8_t b = DAHAI_LOGO_1B[y][bx];
      for (uint8_t bit = 0; bit < 8; bit++) {
        uint16_t x = bx * 8u + bit;
        uint16_t col = ((b >> (7u - bit)) & 1u) ? ((x < 94u) ? C_CYAN : C_WHITE) : C_BG;
        LCD_DATA = col >> 8; LCD_DATA = col & 0xFF;
      }
    }
  }
  lcd_fill_rect(36, 126, 248, 2, C_CYAN);

  uint16_t sx = (g_lcd_w - DAHAI_SLOGAN_W) / 2u;
  uint16_t sy = 138u;
  uint16_t pal[4] = { C_BG, blend565(C_BG, C_AMBER, 1, 3), blend565(C_BG, C_AMBER, 2, 3), C_AMBER };
  lcd_set_window(sx, sy, sx + DAHAI_SLOGAN_W - 1u, sy + DAHAI_SLOGAN_H - 1u);
  for (uint16_t y = 0; y < DAHAI_SLOGAN_H; y++) {
    for (uint16_t x = 0; x < DAHAI_SLOGAN_W; x++) {
      uint8_t q = (DAHAI_SLOGAN_2B[y][x >> 2] >> (6u - ((x & 3u) * 2u))) & 3u;
      uint16_t col = pal[q];
      LCD_DATA = col >> 8; LCD_DATA = col & 0xFF;
    }
  }
  lcd_draw_str(30, 178, "OPEN-ND1 v3.0 GEIGER", C_GRAY, C_BG, 1);

  lcd_draw_box(36, 206, 248, 12, C_CARD, C_BORDER);
  for (uint16_t step = 0; step <= 24; step++) {
    uint16_t w = (uint16_t)((step * 244u) / 24u);
    if (w > 0) lcd_fill_rect(38, 208, w, 8, (step < 18) ? C_CYAN : C_GREEN);
    delay_ms(40);
  }
}

static void draw_alert_border(uint16_t col) {
  lcd_fill_rect(0, 0, g_lcd_w, 4, col);
  lcd_fill_rect(0, g_lcd_h - 4u, g_lcd_w, 4, col);
  lcd_fill_rect(0, 0, 4, g_lcd_h, col);
  lcd_fill_rect(g_lcd_w - 4u, 0, 4, g_lcd_h, col);
}

static void screen_enter_sleep(void) {
  if (g_screen_sleeping) return;
  lcd_set_backlight(0);
  LCD_CMD = 0x28; /* Display OFF */
  LCD_CMD = 0x10; /* Sleep IN */
  g_screen_sleeping = 1;

  /* True Ultra-Low-Power Mode: 240 MHz PLL -> 2 MHz HEXT/4, 50 ms SysTick, Peripheral Clock Gating! */
  CRM_AHBEN  &= ~(1u << 8);   /* Gate off XMC LCD bus */
  REG32(0x40005C60) |= (1u << 15); /* Disconnect USB D+ pull-up */
  CRM_APB1EN &= ~(1u << 23);  /* Gate off USBD */
  ADC1_CTRL2 &= ~(1u << 0);   /* Power down ADC1 */
  CRM_APB2EN &= ~(1u << 9);   /* Gate off ADC1 */
  if (!g_ble_on) CRM_APB1EN &= ~(1u << 20); /* Gate off UART5 when BLE OFF */

  /* Switch SCLK: PLL -> HEXT (8 MHz), set AHB=/4 (2 MHz), APB1=/1, APB2=/1, then power OFF PLL */
  CRM_CFG = (CRM_CFG & ~0x3u) | 0x1u;
  while (((CRM_CFG >> 2) & 0x3u) != 0x1u) {}
  CRM_CFG = (CRM_CFG & ~0x3FF0u) | (0x9u << 4); /* AHBDIV=/4 -> HCLK=PCLK1=PCLK2=2.000 MHz */
  CRM_CTRL &= ~(1u << 24); /* PLL OFF (~12 mA saved!) */

  /* Keep HV PWM locked at exact 9.009 kHz / 73.42% @ 2 MHz (<= 75% safety cap!) */
  if (g_hv_on) {
    TMR4->DIV = 0; TMR4->PR = 221; TMR4->C2DT = 163; TMR4->SWEVT = 1;
  }
  TMR2->DIV = 1; TMR2->SWEVT = 1; /* 2 MHz / 2 = 1 MHz (1 us TRNG tick) */
  g_sysclk_mhz = 2;
  g_tick_ms = 50;
  SYST_RVR = 100000 - 1; /* 50 ms SysTick @ 2 MHz (20 wakeups/s instead of 1000/s!) */
  SYST_CVR = 0;
  g_low_power = 1;
}

static void screen_wake(void) {
  static const uint8_t pcts[4] = {0, 20, 60, 100};
  if (g_low_power) {
    /* Restore 240 MHz PLL first (with safe step-switch) */
    CRM_CFG = 0xA0352400; /* HEXT 8MHz * 30 = 240 MHz, AHB=/1, APB1=/2, APB2=/2 */
    CRM_CTRL |= (1u << 24); /* PLL ON */
    uint32_t t = 500000;
    while (!(CRM_CTRL & (1u << 25)) && --t) {}
    CRM_MISC2 |= (0x3u << 4);
    CRM_CFG = (CRM_CFG & ~0x3u) | 0x2u;
    while (((CRM_CFG >> 2) & 0x3u) != 0x2u) {}
    CRM_MISC2 &= ~(0x3u << 4);

    g_sysclk_mhz = 240;
    g_tick_ms = 1;
    SYST_RVR = 240000 - 1;
    SYST_CVR = 0;
    g_low_power = 0;

    /* Restore exact 9.000 kHz / 73.75% HV PWM @ 240 MHz */
    if (g_hv_on) {
      TMR4->DIV = HV_PWM_DIV; TMR4->PR = HV_PWM_PR; TMR4->C2DT = HV_PWM_NOM_DUTY; TMR4->SWEVT = 1;
    }
    TMR2->DIV = 239; TMR2->SWEVT = 1;

    /* Re-enable XMC, ADC1, UART5, and USB CDC */
    CRM_AHBEN |= (1u << 8);
    adc1_init();
    if (g_ble_on) CRM_APB1EN |= (1u << 20);
    usb_cdc_init();
  }
  if (g_screen_sleeping) {
    LCD_CMD = 0x11; /* Sleep OUT */
    delay_ms(60);
    LCD_CMD = 0x29; /* Display ON */
    g_screen_sleeping = 0;
    if (g_bl_level == 0) g_bl_level = 2;
    lcd_set_backlight(pcts[g_bl_level & 3u]);
    draw_page_static();
  } else if (g_bl_level == 0) {
    g_bl_level = 2;
    lcd_set_backlight(60);
    if (g_page == PAGE_MENU) draw_menu_items();
  }
  g_idle_sec = 0;
}

static void launch_udisk(void) {
  hv_stop_safe(); /* 0V HV SAFETY BEFORE U-DISK MODE! */
  lcd_fill_rect(0, 0, g_lcd_w, g_lcd_h, C_BG);
  lcd_draw_str(14, 28, "USB FAT16 U-DISK", C_CYAN, C_BG, 2);
  lcd_draw_str(14, 68, "HV: 0V SAFE", C_GREEN, C_BG, 2);
  lcd_draw_str(14, 108, "RAD_LOG.CSV READY", C_AMBER, C_BG, 2);
  char cbuf[24];
  fmt_u32(cbuf, g_flog_count + 1u);
  lcd_draw_str(14, 148, "ROWS:", C_GRAY, C_BG, 1);
  lcd_draw_str(70, 148, cbuf, C_WHITE, C_BG, 1);
  lcd_draw_str(14, 186, "BACK / PWR TO EXIT", C_GRAY, C_BG, 1);
  usb_msc_run_udisk();
  usb_cdc_init();
  hv_start_soft(HV_PWM_NOM_DUTY);
  draw_page_static();
}

static void draw_big_colon(uint16_t x, uint16_t y, uint16_t col) {
  lcd_fill_rect(x + 5, y + 12, 6, 6, col);
  lcd_fill_rect(x + 5, y + 30, 6, 6, col);
}

int main(void) {
  CRM_APB2EN |= (1u << 0) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5);
  hv_stop_safe();

  gpio_cfg(GPIOB, 2, GPIO_OUT_PP10);  GPIOB->SCR = (1u << 2);
  gpio_cfg(GPIOB, 6, GPIO_OUT_PP10);  GPIOB->SCR = (1u << 6);
  gpio_cfg(GPIOB, 10, GPIO_OUT_PP50); GPIOB->SCR = (1u << 10);
  gpio_cfg(GPIOB, 11, GPIO_OUT_PP50); GPIOB->SCR = (1u << 11);
  gpio_cfg(GPIOC, 9, GPIO_OUT_PP10);  GPIOC->SCR = (1u << 9);

  IOMUX_REMAP = 0x02000000;
  gpio_cfg(GPIOA, 0, GPIO_IN_PUPD);  GPIOA->CLR = (1u << 0);  /* POWER */
  gpio_cfg(GPIOC, 0, GPIO_IN_PUPD);  GPIOC->CLR = (1u << 0);  /* BACK (Left) */
  gpio_cfg(GPIOC, 1, GPIO_IN_PUPD);  GPIOC->CLR = (1u << 1);  /* DOWN */
  gpio_cfg(GPIOC, 2, GPIO_IN_PUPD);  GPIOC->CLR = (1u << 2);  /* OK */
  gpio_cfg(GPIOA, 15, GPIO_IN_PUPD); GPIOA->CLR = (1u << 15); /* UP */

  clock_init_240mhz();
  rtc_init_lext();
  cfg_load();
  (void)lcd_init();
  adc1_init();
  geiger_counter_init();
  ext_flash_init();
  flog_init();
  ble_uart_init();
  usb_cdc_init();
  g_usb_inited = 1;

  aht20_trigger();
  buzzer_click(2600, 40); delay_ms(25); buzzer_click(3500, 50);
  draw_boot_splash();
  lcd_apply_orientation();
  { static const uint8_t pcts[4] = {0, 20, 60, 100}; lcd_set_backlight(pcts[g_bl_level & 3u]); }
  hv_start_soft(HV_PWM_NOM_DUTY);
  draw_page_static();

  uint16_t last_cval = (uint16_t)TMR8->CVAL;
  uint32_t last_sec_ms = g_ms;
  uint16_t cur_sec_pulses = 0;
  uint32_t pwr_start_ms = 0;
  uint8_t  pwr_holding = 0;
  uint8_t  prev_c0 = 0, prev_c1 = 0, prev_c2 = 0, prev_a15 = 0;
  char     cmd_buf[40];
  uint8_t  cmd_len = 0;
  char     buf[32];

  while (1) {
    if (!g_low_power) {
      usb_cdc_poll();

      int bch = ble_uart_getc();
      if (bch >= 0 && usb_cdc_configured()) {
        uint8_t b = (uint8_t)bch;
        usb_cdc_write(&b, 1);
      }
    }

    int ch = g_low_power ? -1 : usb_cdc_getc();
    if (ch >= 0) {
      static uint8_t prev_cr = 0;
      if (ch == '\n' && prev_cr) {
        prev_cr = 0;
      } else if (ch == '\r' || ch == '\n') {
        prev_cr = (ch == '\r') ? 1u : 0u;
        cmd_buf[cmd_len] = 0;
        if (cmd_len == 0) {
          serial_print_menu();
        } else if (cmd_len == 1) {
          char c0 = cmd_buf[0];
          if (c0 == '?' || c0 == 'i' || c0 == 'I') {
            serial_print_menu();
          } else if (c0 == '1' || c0 == 'h' || c0 == 'H') {
            if (g_hv_on) hv_stop_safe(); else hv_start_soft(HV_PWM_NOM_DUTY);
            draw_header(); if (g_page == PAGE_MENU) draw_menu_items();
            usb_cdc_puts(g_hv_on ? "# HV=ON\r\n" : "# HV=OFF\r\n");
          } else if (c0 == '2' || c0 == 'm' || c0 == 'M') {
            g_sound_on ^= 1; cfg_save(); if (g_page == PAGE_MENU) draw_menu_items();
            usb_cdc_puts(g_sound_on ? "# SND=ON\r\n" : "# SND=OFF\r\n");
          } else if (c0 == '3') {
            g_unit = (g_unit + 1u) % 3u; cfg_save(); draw_page_static();
            usb_cdc_puts(g_unit == 0 ? "# UNIT=uSv/h\r\n" : (g_unit == 1 ? "# UNIT=uR/h\r\n" : "# UNIT=CPM\r\n"));
          } else if (c0 == '4') {
            static const char *a_s[5] = {"OFF", "0.30", "0.50", "1.00", "2.50"};
            g_alarm_idx = (g_alarm_idx + 1u) % 5u; cfg_save(); if (g_page == PAGE_MENU) draw_menu_items();
            usb_cdc_puts("# ALRM="); usb_cdc_puts(a_s[g_alarm_idx]); usb_cdc_puts("\r\n");
          } else if (c0 == '5') {
            static const char *ao_s[4] = {"OFF", "30s", "60s", "5m"};
            g_aoff_idx = (g_aoff_idx + 1u) % 4u; cfg_save(); if (g_page == PAGE_MENU) draw_menu_items();
            usb_cdc_puts("# AOFF="); usb_cdc_puts(ao_s[g_aoff_idx]); usb_cdc_puts("\r\n");
          } else if (c0 == '6') {
            g_ble_on ^= 1u; cfg_save(); if (g_page == PAGE_MENU) draw_menu_items();
            usb_cdc_puts(g_ble_on ? "# BLE=ON\r\n" : "# BLE=OFF\r\n");
          } else if (c0 == '7' || c0 == 'f' || c0 == 'F') {
            g_orient = (g_orient + 1u) % 3u; cfg_save();
            lcd_apply_orientation(); draw_page_static();
            usb_cdc_puts(g_orient == 0 ? "# ROT=L-0\r\n" : (g_orient == 1 ? "# ROT=L180\r\n" : "# ROT=PORT\r\n"));
          } else if (c0 == '8' || c0 == 's' || c0 == 'S') {
            g_json_stream ^= 1u;
            usb_cdc_puts(g_json_stream ? "# JSON=ON\r\n" : "# JSON=PAUSED (send ? for menu)\r\n");
          } else if (c0 == '9' || c0 == 'r' || c0 == 'R') {
            reset_session_data();
            usb_cdc_puts("# RESET\r\n");
          } else if (c0 == 'd' || c0 == 'D') {
            usb_cdc_puts("# UDISK\r\n"); delay_ms(20); launch_udisk();
          } else if (c0 == 'p' || c0 == 'P') {
            usb_cdc_puts("# STANDBY\r\n"); delay_ms(50); enter_standby_poweroff();
          } else if (c0 == 'u' || c0 == 'U') {
            usb_cdc_puts("# REBOOT_BL\r\n");
            hv_stop_safe();
            delay_ms(50);
            REG32(0x20017FF0) = 0xB00710ADu;
            REG32(0xE000ED0C) = 0x05FA0004u;
            while (1) {}
          } else {
            serial_print_menu();
          }
        } else if (cmd_len == 4 && (cmd_buf[0] == 'h' || cmd_buf[0] == 'H' || cmd_buf[0] == 'm' || cmd_buf[0] == 'M')) {
          serial_print_menu();
        } else if (cmd_len > 2 && (cmd_buf[0] == 'T' || cmd_buf[0] == 't')) {
          uint32_t ts = 0;
          for (uint8_t i = 1; i < cmd_len; i++) {
            if (cmd_buf[i] >= '0' && cmd_buf[i] <= '9') ts = ts * 10u + (uint32_t)(cmd_buf[i] - '0');
          }
          rtc_set_sec(ts);
          usb_cdc_puts("# RTC_SYNCED\r\n");
        } else if (cmd_len > 1 && (cmd_buf[0] == 'B' || cmd_buf[0] == 'b')) {
          if (cmd_buf[1] == '9' && cmd_len == 2) { UART5_BAUDR = 120000000u / 9600u; usb_cdc_puts("# BLE=9600\r\n"); }
          else if (cmd_buf[1] == '1' && cmd_len == 2) { UART5_BAUDR = 120000000u / 115200u; usb_cdc_puts("# BLE=115200\r\n"); }
          else if (cmd_buf[1] == 'P' && cmd_len == 2) { GPIOC->SCR = (1u << 10); delay_ms(50); GPIOC->CLR = (1u << 10); usb_cdc_puts("# BLE_PULSE\r\n"); }
          else { ble_uart_puts(cmd_buf + 1); ble_uart_puts("\r\n"); }
        }
        cmd_len = 0;
      } else if (cmd_len < sizeof(cmd_buf) - 1) {
        cmd_buf[cmd_len++] = (char)ch;
      }
    }

    uint16_t now_cval = (uint16_t)TMR8->CVAL;
    uint16_t delta = (uint16_t)(now_cval - last_cval);
    if (delta > 0) {
      uint32_t ts_us = (g_ms * 1000u) + (TMR2->CVAL & 0x3FFu);
      last_cval = now_cval;
      g_total_pulses += delta;
      cur_sec_pulses += delta;
      trng_feed_pulse(ts_us);
      if (g_sound_on && !g_low_power) buzzer_click(3600, 4);
    }

    /* Exact physical silkscreen button mapping:
     * PA0=POWER, PA15=UP, PC1=DOWN, PC2=OK, PC0=BACK(Left) */
    uint8_t k_pwr  = (GPIOA->IDT >> 0) & 1u;
    uint8_t k_back = (GPIOC->IDT >> 0) & 1u;
    uint8_t k_dn   = (GPIOC->IDT >> 1) & 1u;
    uint8_t k_ok   = (GPIOC->IDT >> 2) & 1u;
    uint8_t k_up   = (GPIOA->IDT >> 15) & 1u;

    /* Screen-off or LCD Sleep-In mode: ANY key immediately wakes screen! */
    uint8_t any_edge = (uint8_t)((k_back && !prev_c0) || (k_dn && !prev_c1) || (k_ok && !prev_c2) || (k_up && !prev_a15) || (k_pwr && !pwr_holding));
    if (any_edge) g_idle_sec = 0;
    if ((g_screen_sleeping || g_bl_level == 0) && any_edge) {
      screen_wake();
      buzzer_click(3000, 12);
      delay_ms(160);
      prev_c0 = k_back; prev_c1 = k_dn; prev_c2 = k_ok; prev_a15 = k_up;
      continue;
    }

    /* POWER (PA0): Hold >= 1.2s -> Standby Power-Off; Short release -> Cycle Backlight! */
    if (k_pwr) {
      if (!pwr_holding) { pwr_holding = 1; pwr_start_ms = g_ms; }
      uint32_t held = g_ms - pwr_start_ms;
      if (held > 250u) {
        uint16_t bar_w = (uint16_t)((held * g_lcd_w) / 1200u);
        if (bar_w > g_lcd_w) bar_w = g_lcd_w;
        lcd_fill_rect(0, 32, bar_w, 4, C_RED);
      }
      if (held >= 1200u) enter_standby_poweroff();
    } else if (pwr_holding) {
      uint32_t held = g_ms - pwr_start_ms;
      pwr_holding = 0;
      lcd_fill_rect(0, 32, g_lcd_w, 2, g_alarm_active ? C_RED : C_CYAN);
      lcd_fill_rect(0, 34, g_lcd_w, 2, C_BG);
      if (held >= 30u && held < 500u) {
        static const uint8_t pcts[4] = {0, 20, 60, 100};
        g_bl_level = (g_bl_level + 3u) % 4u;
        lcd_set_backlight(pcts[g_bl_level]);
        cfg_save();
        if (g_page == PAGE_MENU) draw_menu_items();
        buzzer_click(2800, 12);
        if (g_bl_level == 0u && !g_usb_plugged) screen_enter_sleep();
      }
    }

    if (g_page == PAGE_MENU) {
      if (k_up && !prev_a15) {
        g_menu_idx = (g_menu_idx + MENU_ITEMS - 1u) % MENU_ITEMS;
        draw_menu_items(); buzzer_click(2600, 10); delay_ms(120);
      }
      if (k_dn && !prev_c1) {
        g_menu_idx = (g_menu_idx + 1u) % MENU_ITEMS;
        draw_menu_items(); buzzer_click(2600, 10); delay_ms(120);
      }
      if (k_back && !prev_c0) {
        g_page = PAGE_DESK;
        draw_page_static(); buzzer_click(2200, 14); delay_ms(120);
      }
      if (k_ok && !prev_c2) {
        static const uint8_t pcts[4] = {0, 20, 60, 100};
        if (g_menu_idx == 0)       { g_unit = (g_unit + 1u) % 3u; cfg_save(); draw_menu_items(); }
        else if (g_menu_idx == 1)  { g_alarm_idx = (g_alarm_idx + 1u) % 5u; cfg_save(); draw_menu_items(); }
        else if (g_menu_idx == 2)  { g_sound_on ^= 1u; cfg_save(); draw_menu_items(); }
        else if (g_menu_idx == 3)  { g_bl_level = (g_bl_level + 3u) % 4u; lcd_set_backlight(pcts[g_bl_level]); cfg_save(); draw_menu_items(); }
        else if (g_menu_idx == 4)  { g_orient = (g_orient + 1u) % 3u; cfg_save(); lcd_apply_orientation(); draw_page_static(); }
        else if (g_menu_idx == 5)  { if (g_hv_on) hv_stop_safe(); else hv_start_soft(HV_PWM_NOM_DUTY); draw_header(); draw_menu_items(); }
        else if (g_menu_idx == 6)  { g_aoff_idx = (g_aoff_idx + 1u) % 4u; cfg_save(); draw_menu_items(); }
        else if (g_menu_idx == 7)  { g_ble_on ^= 1u; cfg_save(); draw_menu_items(); }
        else if (g_menu_idx == 8)  { g_page = PAGE_CLOCK; draw_page_static(); }
        else if (g_menu_idx == 9)  { g_page = PAGE_TRNG;  draw_page_static(); }
        else if (g_menu_idx == 10) { launch_udisk(); }
        else if (g_menu_idx == 11) { reset_session_data(); g_page = PAGE_DESK; draw_page_static(); }
        buzzer_click(3400, 18); delay_ms(140);
      }
    } else if (g_page == PAGE_CLOCK || g_page == PAGE_TRNG) {
      if ((k_back && !prev_c0) || (k_ok && !prev_c2)) {
        g_page = PAGE_MENU;
        draw_page_static(); buzzer_click(2400, 14); delay_ms(120);
      }
    } else {
      /* Core Geiger Pages (DESK <-> HIST <-> STATS):
       * UP/DOWN cycle the 3 Geiger views; OK enters MENU; BACK returns to DESK! */
      if (k_up && !prev_a15) {
        g_page = (g_page + 2u) % 3u;
        draw_page_static(); buzzer_click(3000, 12); delay_ms(120);
      }
      if (k_dn && !prev_c1) {
        g_page = (g_page + 1u) % 3u;
        draw_page_static(); buzzer_click(3000, 12); delay_ms(120);
      }
      if (k_ok && !prev_c2) {
        g_page = PAGE_MENU;
        draw_page_static(); buzzer_click(3400, 15); delay_ms(140);
      }
      if (k_back && !prev_c0 && g_page != PAGE_DESK) {
        g_page = PAGE_DESK;
        draw_page_static(); buzzer_click(2200, 12); delay_ms(120);
      }
    }
    prev_c0 = k_back; prev_c1 = k_dn; prev_c2 = k_ok; prev_a15 = k_up;

    /* ==================== 1 Hz Telemetry, Logging & Display Refresh ==================== */
    if ((g_ms - last_sec_ms) >= 1000u) {
      static uint8_t low_bat_sec = 0;
      last_sec_ms += 1000u;
      g_sec_ring[g_sec_idx] = cur_sec_pulses;
      g_min_pulses += cur_sec_pulses;
      cur_sec_pulses = 0;
      g_sec_idx = (g_sec_idx + 1u) % 76u;
      g_uptime_sec++;

      if (!g_low_power) {
        aht20_read();
        aht20_trigger();
      }

      uint32_t win_sec = (g_uptime_sec < 60u) ? g_uptime_sec : 60u;
      uint32_t sum = 0;
      for (uint32_t i = 0; i < 60u; i++) {
        sum += g_sec_ring[(g_sec_idx + 76u - 1u - i) % 76u];
      }
      uint32_t cpm = (win_sec > 0u) ? ((sum * 60u) / win_sec) : 0u;
      uint32_t usvh_x100 = (cpm * 100u) / J321_CPM_PER_USVH;
      if (g_uptime_sec >= 10u && usvh_x100 > g_max_usvh_x100) g_max_usvh_x100 = usvh_x100;
      uint32_t dose_nsv = (g_total_pulses * 1000u) / (J321_CPM_PER_USVH * 60u);

      /* 5-minute smoothed average uSv/h (x100): last 9 x 30s samples + live */
      uint32_t avg5_x100 = usvh_x100;
      if (g_rad_log_count > 0u) {
        uint16_t n5 = (g_rad_log_count < 9u) ? g_rad_log_count : 9u;
        uint32_t acc5 = usvh_x100;
        for (uint16_t k = 1u; k <= n5; k++) {
          uint16_t idx = (uint16_t)((g_rad_log_head + RAD_LOG_CAP - k) % RAD_LOG_CAP);
          acc5 += g_rad_log[idx].usvh_x100;
        }
        avg5_x100 = acc5 / (n5 + 1u);
      }

      uint32_t rsec = rtc_get_sec();
      uint32_t tod = rsec % 86400u;
      uint32_t hh = tod / 3600u, mm = (tod % 3600u) / 60u, ss = tod % 60u;
      char tbuf[12];
      tbuf[0] = '0' + (hh / 10u); tbuf[1] = '0' + (hh % 10u); tbuf[2] = ':';
      tbuf[3] = '0' + (mm / 10u); tbuf[4] = '0' + (mm % 10u); tbuf[5] = ':';
      tbuf[6] = '0' + (ss / 10u); tbuf[7] = '0' + (ss % 10u); tbuf[8] = 0;

      static uint32_t last_bat_mv = 4000u;
      uint32_t bat_mv = last_bat_mv;
      if (!g_low_power) {
        uint16_t bat_raw = adc1_read(8);
        bat_mv = ((uint32_t)bat_raw * 4950u) / 4095u;
        last_bat_mv = bat_mv;
      } else if ((g_uptime_sec % 10u) == 0u) {
        /* Briefly wake ADC1 for ~20us every 10s during 2MHz sleep to monitor battery! */
        CRM_APB2EN |= (1u << 9);
        ADC1_CTRL2 |= (1u << 0);
        for (volatile int d = 0; d < 40; d++) {}
        uint16_t bat_raw = adc1_read(8);
        bat_mv = ((uint32_t)bat_raw * 4950u) / 4095u;
        last_bat_mv = bat_mv;
        ADC1_CTRL2 &= ~(1u << 0);
        CRM_APB2EN &= ~(1u << 9);
      }

      /* Update live snapshot & persist to 6MB SPI Flash ring buffer every 30s! */
      g_rad_live_rec.rtc_sec   = rsec;
      g_rad_live_rec.usvh_x100 = (uint16_t)((usvh_x100 > 65535u) ? 65535u : usvh_x100);
      g_rad_live_rec.cpm       = (uint16_t)((cpm > 65535u) ? 65535u : cpm);
      g_rad_live_rec.bat_mv    = (uint16_t)bat_mv;
      g_rad_live_rec.temp_c    = g_aht_ok ? (int8_t)(g_temp_x10 / 10) : 0;
      g_rad_live_rec.rh_pct    = g_aht_ok ? (uint8_t)(g_rh_x10 / 10) : 0;

      if (++g_min_sec_cnt >= 30u) {
        flog_append(&g_rad_live_rec);
        g_min_pulses = 0;
        g_min_sec_cnt = 0;
      }

      /* Configurable Radiation Safety Alarm (wakes 2MHz sleep + full-screen RED flash!) */
      uint16_t thresh = g_alarm_x100[g_alarm_idx % 5u];
      uint8_t prev_alrm = g_alarm_active;
      g_alarm_active = (thresh > 0u && g_uptime_sec >= 15u && usvh_x100 >= thresh) ? 1u : 0u;
      if (g_alarm_active && g_screen_sleeping) screen_wake();
      if (g_alarm_active != prev_alrm && !g_screen_sleeping) {
        draw_page_static();
      }
      if (g_alarm_active && (g_uptime_sec % 2u == 0u)) {
        buzzer_click(3800, 35); delay_ms(20); buzzer_click(2800, 35);
      }

      /* Low-Battery Flash Alert (<3.40V wakes screen & flashes!) & 3.25V EVE 50E Cutoff */
      uint8_t prev_lbat = g_low_bat_alert;
      g_low_bat_alert = (bat_mv > 2400u && bat_mv < 3400u) ? 1u : 0u;
      if (g_low_bat_alert && g_screen_sleeping) screen_wake();
      if (g_low_bat_alert != prev_lbat && !g_screen_sleeping) draw_page_static();
      if (g_low_bat_alert && !g_alarm_active && (g_uptime_sec % 5u == 0u)) {
        buzzer_click(1800, 25); delay_ms(25); buzzer_click(1400, 25);
      }

      if (bat_mv > 2400u && bat_mv < 3250u) {
        if (++low_bat_sec >= 10u) enter_standby_poweroff();
      } else {
        low_bat_sec = 0;
      }

      /* Battery Auto-Screen-Off (AOFF): stays lit on USB or active alarm; auto-sleeps @ 2MHz on battery! */
      if (g_usb_plugged || g_alarm_active || g_low_bat_alert) {
        g_idle_sec = 0;
        if (g_screen_sleeping) screen_wake();
      } else {
        uint16_t aoff_lim = g_aoff_secs[g_aoff_idx & 3u];
        if (aoff_lim > 0u && !g_screen_sleeping) {
          if (++g_idle_sec >= aoff_lim) screen_enter_sleep();
        }
      }

      static const char hex[] = "0123456789ABCDEF";
      char hbuf[20];
      for (int i = 0; i < 16; i++) hbuf[i] = hex[(g_trng_word >> (60 - i * 4)) & 0xF];
      hbuf[16] = 0;

      uint16_t bcol = (bat_mv < 3400u) ? C_RED : ((bat_mv < 3600u) ? C_AMBER : C_GREEN);
      uint8_t land = (g_lcd_w == 320u);

      if (!g_screen_sleeping) {
      if (land) {
        lcd_draw_str(122, 4, tbuf, C_WHITE, g_alarm_active ? 0x6000 : C_CARD, 2);
      }

      uint16_t dcol = (thresh > 0u && usvh_x100 >= thresh) ? C_RED : ((usvh_x100 >= 30u) ? C_AMBER : C_GREEN);
      if (g_unit == 0u)      fmt_fixed2(buf, usvh_x100);
      else if (g_unit == 1u) fmt_u32(buf, usvh_x100); /* 1 uSv/h = 100 uR/h */
      else                   fmt_u32(buf, cpm);

      if (g_page == PAGE_DESK) {
        const char *st_lbl = (thresh > 0u && usvh_x100 >= thresh) ? "HIGH" : ((usvh_x100 >= 30u) ? "WARN" : "NORM");
        uint32_t bpct = (bat_mv <= 3250u) ? 0u : ((bat_mv >= 4180u) ? 100u : ((bat_mv - 3250u) * 100u) / 930u);
        char line[36];
        if (land) {
          lcd_fill_rect(6, 38, 126, 64, C_CARD);
          lcd_draw_str(6, 38, buf, dcol, C_CARD, 4);
          lcd_draw_str(135, 72, st_lbl, dcol, C_CARD, 2);

          draw_seg_bar(6, 105, 198, 10, usvh_x100, dcol);

          int lp = 0;
          fmt_u32(buf, cpm); lp = s_cat(line, lp, buf); lp = s_cat(line, lp, "CPM ");
          fmt_u32(buf, g_total_pulses); lp = s_cat(line, lp, buf); lp = s_cat(line, lp, "N");
          s_pad(line, lp, 15);
          lcd_draw_str(6, 119, line, C_WHITE, C_CARD, 2);

          fmt_fixed2(buf, avg5_x100);
          lcd_draw_str(249, 41, "     ", C_CARD, C_CARD, 2);
          lcd_draw_str(249, 41, buf, C_GREEN, C_CARD, 2);

          fmt_fixed2(buf, g_max_usvh_x100);
          lcd_draw_str(249, 79, "     ", C_CARD, C_CARD, 2);
          lcd_draw_str(249, 79, buf, (g_max_usvh_x100 >= 50u) ? C_RED : C_AMBER, C_CARD, 2);

          lp = 0;
          fmt_fixed2(buf, bat_mv / 10u); lp = s_cat(line, lp, buf); lp = s_cat(line, lp, "V ");
          fmt_u32(buf, bpct); lp = s_cat(line, lp, buf); lp = s_cat(line, lp, "%");
          s_pad(line, lp, 10);
          lcd_draw_str(215, 120, line, bcol, C_CARD, 1);

          lp = 0;
          lp = s_cat(line, lp, "76s ");
          fmt_u32(buf, dose_nsv); lp = s_cat(line, lp, buf); lp = s_cat(line, lp, "nSv ");
          if (g_aht_ok) {
            fmt_u32(buf, (uint32_t)(g_temp_x10 / 10)); lp = s_cat(line, lp, buf); lp = s_cat(line, lp, "C ");
            fmt_u32(buf, (uint32_t)(g_rh_x10 / 10)); lp = s_cat(line, lp, buf); lp = s_cat(line, lp, "% ");
          }
          lp = s_cat(line, lp, usb_cdc_configured() ? "USB " : "");
          lp = s_cat(line, lp, g_sound_on ? "SND" : "MUT");
          s_pad(line, lp, 30);
          lcd_draw_str(8, 153, line, C_CYAN, C_CARD, 1);

          draw_waveform(8, 173, 304, 61, 76);
        } else {
          lcd_fill_rect(6, 58, 130, 64, C_CARD);
          lcd_draw_str(6, 58, buf, dcol, C_CARD, 4);
          lcd_draw_str(140, 92, st_lbl, dcol, C_CARD, 2);

          int lp = 0;
          lp = s_cat(line, lp, tbuf); lp = s_cat(line, lp, " ");
          fmt_fixed2(buf, bat_mv / 10u); lp = s_cat(line, lp, buf); lp = s_cat(line, lp, "V ");
          lp = s_cat(line, lp, usb_cdc_configured() ? "USB" : (g_sound_on ? "SND" : "MUT"));
          s_pad(line, lp, 22);
          lcd_draw_str(8, 38, line, C_CYAN, C_CARD, 1);

          draw_seg_bar(6, 129, 226, 12, usvh_x100, dcol);

          fmt_fixed2(buf, avg5_x100);
          lcd_draw_str(44, 157, "     ", C_CARD, C_CARD, 2);
          lcd_draw_str(44, 157, buf, C_GREEN, C_CARD, 2);

          fmt_fixed2(buf, g_max_usvh_x100);
          lcd_draw_str(163, 157, "     ", C_CARD, C_CARD, 2);
          lcd_draw_str(163, 157, buf, (g_max_usvh_x100 >= 50u) ? C_RED : C_AMBER, C_CARD, 2);

          fmt_u32(buf, cpm);
          lcd_draw_str(44, 191, "     ", C_CARD, C_CARD, 2);
          lcd_draw_str(44, 191, buf, C_WHITE, C_CARD, 2);

          fmt_u32(buf, g_total_pulses);
          lcd_draw_str(150, 191, "      ", C_CARD, C_CARD, 2);
          lcd_draw_str(150, 191, buf, C_CYAN, C_CARD, 2);

          lp = 0;
          fmt_u32(buf, dose_nsv); lp = s_cat(line, lp, buf); lp = s_cat(line, lp, "nSv ");
          if (g_aht_ok) {
            fmt_u32(buf, (uint32_t)(g_temp_x10 / 10)); lp = s_cat(line, lp, buf); lp = s_cat(line, lp, "C ");
            fmt_u32(buf, (uint32_t)(g_rh_x10 / 10)); lp = s_cat(line, lp, buf); lp = s_cat(line, lp, "% ");
          }
          fmt_u32(buf, bpct); lp = s_cat(line, lp, buf); lp = s_cat(line, lp, "%");
          s_pad(line, lp, 22);
          lcd_draw_str(8, 225, line, C_CYAN, C_CARD, 1);

          draw_waveform(8, 245, 224, 69, 56);
        }
      } else if (g_page == PAGE_HIST) {
        if (land) {
          lcd_draw_str(12, 46, "AVG5:", C_GREEN, C_CARD, 2);
          fmt_fixed2(buf, avg5_x100);
          lcd_draw_str(78, 46, "     ", C_CARD, C_CARD, 2);
          lcd_draw_str(78, 46, buf, C_WHITE, C_CARD, 2);
          lcd_draw_str(160, 46, "FLG:", C_CYAN, C_CARD, 2);
          fmt_u32(buf, g_flog_count);
          lcd_draw_str(214, 46, "       ", C_CARD, C_CARD, 2);
          lcd_draw_str(214, 46, buf, C_AMBER, C_CARD, 2);
          draw_history_chart(8, 110, 304, 122, 76, (uint16_t)usvh_x100);
        } else {
          lcd_draw_str(12, 44, "AVG5:", C_GREEN, C_CARD, 2);
          fmt_fixed2(buf, avg5_x100); lcd_draw_str(80, 44, "     ", C_CARD, C_CARD, 2);
          lcd_draw_str(80, 44, buf, C_WHITE, C_CARD, 2);
          lcd_draw_str(12, 76, "FLG: ", C_CYAN, C_CARD, 2);
          fmt_u32(buf, g_flog_count); lcd_draw_str(80, 76, "       ", C_CARD, C_CARD, 2);
          lcd_draw_str(80, 76, buf, C_AMBER, C_CARD, 2);
          draw_history_chart(8, 142, 224, 170, 56, (uint16_t)usvh_x100);
        }
      } else if (g_page == PAGE_STATS) {
        uint32_t uh = g_uptime_sec / 3600u, um = (g_uptime_sec % 3600u) / 60u, us = g_uptime_sec % 60u;
        char ubuf[12];
        ubuf[0] = '0' + (uh / 10u) % 10u; ubuf[1] = '0' + (uh % 10u); ubuf[2] = ':';
        ubuf[3] = '0' + (um / 10u); ubuf[4] = '0' + (um % 10u); ubuf[5] = ':';
        ubuf[6] = '0' + (us / 10u); ubuf[7] = '0' + (us % 10u); ubuf[8] = 0;
        uint32_t bpct = (bat_mv <= 3250u) ? 0u : ((bat_mv >= 4180u) ? 100u : ((bat_mv - 3250u) * 100u) / 930u);
        if (land) {
          fmt_fixed2(buf, g_max_usvh_x100);
          lcd_fill_rect(10, 68, 140, 48, C_CARD);
          lcd_draw_str(10, 68, buf, (g_max_usvh_x100 >= 50u) ? C_RED : C_AMBER, C_CARD, 3);

          fmt_u32(buf, dose_nsv);
          lcd_fill_rect(169, 68, 140, 48, C_CARD);
          lcd_draw_str(169, 68, buf, C_CYAN, C_CARD, 3);

          lcd_draw_str(12, 156, "UP:", C_GRAY, C_CARD, 2);
          lcd_draw_str(54, 156, ubuf, C_WHITE, C_CARD, 2);
          lcd_draw_str(184, 156, "BAT:", C_GRAY, C_CARD, 2);
          lcd_draw_str(240, 156, "    ", C_CARD, C_CARD, 2);
          fmt_u32(buf, bpct); lcd_draw_str(240, 156, buf, bcol, C_CARD, 2);
          lcd_draw_str(282, 156, "%", C_GRAY, C_CARD, 2);

          if (g_aht_ok) {
            lcd_draw_str(12, 198, "PCB:", C_GRAY, C_CARD, 2);
            fmt_u32(buf, (uint32_t)(g_temp_x10 / 10)); lcd_draw_str(70, 198, buf, C_AMBER, C_CARD, 2);
            lcd_draw_str(100, 198, "C   RH:", C_GRAY, C_CARD, 2);
            fmt_u32(buf, (uint32_t)(g_rh_x10 / 10)); lcd_draw_str(196, 198, buf, C_CYAN, C_CARD, 2);
            lcd_draw_str(226, 198, "%", C_GRAY, C_CARD, 2);
          }
        } else {
          fmt_fixed2(buf, g_max_usvh_x100);
          lcd_fill_rect(12, 60, 210, 64, C_CARD);
          lcd_draw_str(12, 60, buf, (g_max_usvh_x100 >= 50u) ? C_RED : C_AMBER, C_CARD, 4);

          fmt_u32(buf, dose_nsv);
          lcd_fill_rect(12, 156, 210, 64, C_CARD);
          lcd_draw_str(12, 156, buf, C_CYAN, C_CARD, 4);

          lcd_draw_str(12, 240, "UP: ", C_GRAY, C_CARD, 2);
          lcd_draw_str(60, 240, ubuf, C_WHITE, C_CARD, 2);
          lcd_draw_str(12, 276, "BAT:", C_GRAY, C_CARD, 2);
          fmt_u32(buf, bpct); lcd_draw_str(70, 276, buf, bcol, C_CARD, 2);
          lcd_draw_str(112, 276, "%", C_GRAY, C_CARD, 2);
          if (g_aht_ok) {
            fmt_u32(buf, (uint32_t)(g_temp_x10 / 10)); lcd_draw_str(150, 276, buf, C_AMBER, C_CARD, 2);
            lcd_draw_str(180, 276, "C", C_GRAY, C_CARD, 2);
          }
        }
      } else if (g_page == PAGE_CLOCK) {
        char p2[3]; p2[2] = 0;
        uint16_t ccol = (ss & 1u) ? C_CYAN : C_BORDER;
        if (land) {
          p2[0] = tbuf[0]; p2[1] = tbuf[1]; lcd_draw_str(26,  60, p2, C_WHITE, C_CARD, 4);
          draw_big_colon(98, 68, ccol);
          p2[0] = tbuf[3]; p2[1] = tbuf[4]; lcd_draw_str(114, 60, p2, C_WHITE, C_CARD, 4);
          draw_big_colon(186, 68, ccol);
          p2[0] = tbuf[6]; p2[1] = tbuf[7]; lcd_draw_str(202, 68, p2, C_CYAN,  C_CARD, 3);

          fmt_fixed2(buf, usvh_x100);
          lcd_draw_str(12, 160, "      ", C_CARD, C_CARD, 2);
          lcd_draw_str(12, 160, buf, dcol, C_CARD, 2);
          lcd_draw_str(88, 166, "uSv/h", C_GRAY, C_CARD, 1);
          lcd_draw_str(164, 160, "CPM:", C_GRAY, C_CARD, 2);
          fmt_u32(buf, cpm); lcd_draw_str(220, 160, "    ", C_CARD, C_CARD, 2);
          lcd_draw_str(220, 160, buf, C_WHITE, C_CARD, 2);

          fmt_fixed2(buf, bat_mv / 10u);
          lcd_draw_str(12, 198, buf, bcol, C_CARD, 2);
          lcd_draw_str(66, 198, "V", C_GRAY, C_CARD, 2);
          if (g_aht_ok) {
            lcd_draw_str(110, 198, "T:", C_GRAY, C_CARD, 2);
            fmt_u32(buf, (uint32_t)(g_temp_x10 / 10)); lcd_draw_str(136, 198, buf, C_AMBER, C_CARD, 2);
            lcd_draw_str(164, 198, "C RH:", C_GRAY, C_CARD, 2);
            fmt_u32(buf, (uint32_t)(g_rh_x10 / 10)); lcd_draw_str(232, 198, buf, C_CYAN, C_CARD, 2);
            lcd_draw_str(260, 198, "%", C_GRAY, C_CARD, 2);
          }
        } else {
          p2[0] = tbuf[0]; p2[1] = tbuf[1]; lcd_draw_str(40,  58, p2, C_WHITE, C_CARD, 4);
          draw_big_colon(112, 66, ccol);
          p2[0] = tbuf[3]; p2[1] = tbuf[4]; lcd_draw_str(128, 58, p2, C_WHITE, C_CARD, 4);
          lcd_draw_str(102, 134, tbuf + 5, C_CYAN, C_CARD, 2);

          fmt_fixed2(buf, usvh_x100);
          lcd_draw_str(16, 194, "      ", C_CARD, C_CARD, 2);
          lcd_draw_str(16, 194, buf, dcol, C_CARD, 2);
          lcd_draw_str(100, 200, "uSv/h", C_GRAY, C_CARD, 1);

          fmt_fixed2(buf, bat_mv / 10u);
          lcd_draw_str(16, 234, buf, bcol, C_CARD, 2);
          lcd_draw_str(70, 234, "V", C_GRAY, C_CARD, 2);
          if (g_aht_ok) {
            fmt_u32(buf, (uint32_t)(g_temp_x10 / 10)); lcd_draw_str(114, 234, buf, C_AMBER, C_CARD, 2);
            lcd_draw_str(142, 234, "C ", C_GRAY, C_CARD, 2);
            fmt_u32(buf, (uint32_t)(g_rh_x10 / 10)); lcd_draw_str(170, 234, buf, C_CYAN, C_CARD, 2);
            lcd_draw_str(198, 234, "%", C_GRAY, C_CARD, 2);
          }
          lcd_draw_str(16, 276, "BACK: MENU", C_GRAY, C_CARD, 2);
        }
      } else if (g_page == PAGE_TRNG) {
        if (land) {
          lcd_draw_str(56, 68, hbuf, C_CYAN, C_CARD, 2);
          lcd_draw_str(56, 104, "BITS:        ", C_GRAY, C_CARD, 2);
          fmt_u32(buf, g_trng_bits); lcd_draw_str(126, 104, buf, C_AMBER, C_CARD, 2);

          lcd_draw_str(12, 160, "dt1:      ", C_GRAY, C_CARD, 2);
          fmt_u32(buf, g_dt1); lcd_draw_str(66, 160, buf, C_WHITE, C_CARD, 2);
          lcd_draw_str(12, 198, "dt2:      ", C_GRAY, C_CARD, 2);
          fmt_u32(buf, g_dt2); lcd_draw_str(66, 198, buf, C_WHITE, C_CARD, 2);
          lcd_draw_str(176, 160, "N:     ", C_GRAY, C_CARD, 2);
          fmt_u32(buf, g_total_pulses); lcd_draw_str(206, 160, buf, C_GREEN, C_CARD, 2);
          lcd_draw_str(176, 198, "C:     ", C_GRAY, C_CARD, 2);
          fmt_u32(buf, cpm); lcd_draw_str(206, 198, buf, C_CYAN, C_CARD, 2);
        } else {
          char row1[9], row2[9];
          for (int i = 0; i < 8; i++) { row1[i] = hbuf[i]; row2[i] = hbuf[i + 8]; }
          row1[8] = 0; row2[8] = 0;
          lcd_draw_str(44, 74,  row1, C_CYAN, C_CARD, 2);
          lcd_draw_str(44, 106, row2, C_CYAN, C_CARD, 2);
          lcd_draw_str(16, 144, "BITS:     ", C_GRAY, C_CARD, 2);
          fmt_u32(buf, g_trng_bits); lcd_draw_str(86, 144, buf, C_AMBER, C_CARD, 2);

          lcd_draw_str(14, 196, "dt1:       ", C_GRAY, C_CARD, 2);
          fmt_u32(buf, g_dt1); lcd_draw_str(70, 196, buf, C_WHITE, C_CARD, 2);
          lcd_draw_str(14, 234, "dt2:       ", C_GRAY, C_CARD, 2);
          fmt_u32(buf, g_dt2); lcd_draw_str(70, 234, buf, C_WHITE, C_CARD, 2);
          lcd_draw_str(14, 272, "CNT:       ", C_GRAY, C_CARD, 2);
          fmt_u32(buf, g_total_pulses); lcd_draw_str(70, 272, buf, C_GREEN, C_CARD, 2);
        }
      }

      /* Visual Full-Screen Flash Border for High Radiation or Low Battery (<3.40V)! */
      if (g_alarm_active) {
        draw_alert_border((g_uptime_sec & 1u) ? C_RED : C_AMBER);
        lcd_draw_str(8, 4, (g_uptime_sec & 1u) ? "RAD HIGH" : "ALARM!! ", C_RED, 0x6000, 2);
      } else if (g_low_bat_alert) {
        draw_alert_border((g_uptime_sec & 1u) ? C_RED : C_BG);
        lcd_draw_str(8, 4, (g_uptime_sec & 1u) ? "LOW BAT!" : "CHARGE! ", C_RED, C_CARD, 2);
      }
      } /* end if (!g_screen_sleeping) */

      /* USB CDC JSON Telemetry (only when awake @ 240MHz & JSON stream enabled) */
      if (!g_low_power && g_json_stream && usb_cdc_configured()) {
        usb_cdc_puts("{\"rtc\":\""); usb_cdc_puts(tbuf);
        usb_cdc_puts("\",\"usvh\":"); fmt_fixed2(buf, usvh_x100); usb_cdc_puts(buf);
        usb_cdc_puts(",\"avg5\":"); fmt_fixed2(buf, avg5_x100); usb_cdc_puts(buf);
        usb_cdc_puts(",\"max_usvh\":"); fmt_fixed2(buf, g_max_usvh_x100); usb_cdc_puts(buf);
        usb_cdc_puts(",\"cpm\":"); fmt_u32(buf, cpm); usb_cdc_puts(buf);
        usb_cdc_puts(",\"cnt\":"); fmt_u32(buf, g_total_pulses); usb_cdc_puts(buf);
        usb_cdc_puts(",\"dose_nsv\":"); fmt_u32(buf, dose_nsv); usb_cdc_puts(buf);
        usb_cdc_puts(",\"bat_mv\":"); fmt_u32(buf, bat_mv); usb_cdc_puts(buf);
        usb_cdc_puts(",\"log_cnt\":"); fmt_u32(buf, g_flog_count); usb_cdc_puts(buf);
        if (g_aht_ok) {
          usb_cdc_puts(",\"temp_c\":"); fmt_u32(buf, (uint32_t)(g_temp_x10 / 10)); usb_cdc_puts(buf);
          usb_cdc_puts(",\"rh\":"); fmt_u32(buf, (uint32_t)(g_rh_x10 / 10)); usb_cdc_puts(buf);
        }
        usb_cdc_puts(",\"trng_bits\":"); fmt_u32(buf, g_trng_bits); usb_cdc_puts(buf);
        usb_cdc_puts(",\"trng_hex\":\""); usb_cdc_puts(hbuf);
        usb_cdc_puts("\"}\r\n");
      }

      /* BLE 1 Hz CSV Stream (only when awake @ 240MHz & BLE ON) */
      if (!g_low_power && g_ble_on) {
        ble_uart_puts("ND1,");
        fmt_fixed2(buf, usvh_x100); ble_uart_puts(buf); ble_uart_puts(",");
        fmt_u32(buf, cpm); ble_uart_puts(buf); ble_uart_puts(",");
        fmt_u32(buf, g_total_pulses); ble_uart_puts(buf); ble_uart_puts(",");
        fmt_u32(buf, bat_mv); ble_uart_puts(buf); ble_uart_puts(",");
        ble_uart_puts(hbuf); ble_uart_puts("\r\n");
      }
    }

    /* Track live USB SOF activity; engage WFI sleep when unplugged or in 2MHz deep-sleep */
    if (g_low_power) {
      g_usb_plugged = 0;
      __asm__ volatile("wfi");
    } else {
      static uint16_t last_fn = 0;
      static uint32_t last_usb_ms = 0;
      uint16_t fn = (uint16_t)(REG32(0x40005C48) & 0x7FFu);
      if (fn != last_fn) { last_fn = fn; last_usb_ms = g_ms; }
      g_usb_plugged = ((g_ms - last_usb_ms) <= 250u) ? 1u : 0u;
      if (!g_usb_plugged) {
        __asm__ volatile("wfi");
      }
    }
  }
}
