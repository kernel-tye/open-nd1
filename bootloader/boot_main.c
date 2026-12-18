#include <stdint.h>
#include "at32f403a.h"
#include "font5x7.h"
#include "usb_cdc.h"

#define APP_BASE       0x08004000u
#define APP_MAX_ADDR   0x08080000u /* Bank 1 (512KB, 2KB/page -> 496KB for App!) */
#define BOOT_MAGIC_ADR 0x20017FF0u
#define BOOT_MAGIC_VAL 0xB00710ADu
#define SCB_VTOR       REG32(0xE000ED08)
#define SCB_AIRCR      REG32(0xE000ED0C)

/* AT32F403A Bank 1 Flash Controller */
#define FLASH_UNLOCK   REG32(0x40022004)
#define FLASH_STS      REG32(0x4002200C)
#define FLASH_CTRL     REG32(0x40022010)
#define FLASH_ADDR     REG32(0x40022014)

#define C_BG     0x0841
#define C_CARD   0x10A2
#define C_BORDER 0x2965
#define C_WHITE  0xFFFF
#define C_CYAN   0x07FF
#define C_GREEN  0x07E0
#define C_AMBER  0xFD20
#define C_RED    0xF800

static volatile uint32_t g_ms = 0;

void SysTick_Handler(void) {
  g_ms++;
  REG32(0x40003000) = 0xAAAA;
}

static void delay_ms(uint32_t ms) {
  uint32_t s = g_ms;
  while ((g_ms - s) < ms) { __asm__ volatile("nop"); }
}

static void jump_to_app(void) {
  uint32_t sp = REG32(APP_BASE);
  uint32_t rv = REG32(APP_BASE + 4u);
  /* Disable SysTick & USB pull-up cleanly before jumping */
  SYST_CSR = 0;
  REG32(0x40005C60) |= (1u << 15); /* USBD_CFG PUO=1 (disconnect) */
  SCB_VTOR = APP_BASE;
  __asm__ volatile(
    "msr msp, %0\n"
    "bx  %1\n"
    : : "r"(sp), "r"(rv)
  );
  while (1) {}
}

/* ==================== Minimal LCD Helpers ==================== */
static void lcd_win(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {
  LCD_CMD = 0x2A; LCD_DATA = x0 >> 8; LCD_DATA = x0 & 0xFF; LCD_DATA = x1 >> 8; LCD_DATA = x1 & 0xFF;
  LCD_CMD = 0x2B; LCD_DATA = y0 >> 8; LCD_DATA = y0 & 0xFF; LCD_DATA = y1 >> 8; LCD_DATA = y1 & 0xFF;
  LCD_CMD = 0x2C;
}

static void lcd_fill(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t col) {
  if (!w || !h) return;
  lcd_win(x, y, x + w - 1, y + h - 1);
  uint8_t hi = col >> 8, lo = col & 0xFF;
  uint32_t n = (uint32_t)w * (uint32_t)h;
  while (n--) { LCD_DATA = hi; LCD_DATA = lo; }
}

static void lcd_str(uint16_t x, uint16_t y, const char *s, uint16_t fg, uint16_t bg, uint8_t sc) {
  while (*s) {
    char c = *s++;
    if (c < 0x20 || c > 0x7E) c = '?';
    const uint8_t *col = font5x7[c - 0x20];
    lcd_win(x, y, x + 6 * sc - 1, y + 8 * sc - 1);
    uint8_t fh = fg >> 8, fl = fg & 0xFF, bh = bg >> 8, bl = bg & 0xFF;
    for (uint8_t r = 0; r < 8; r++)
      for (uint8_t sy = 0; sy < sc; sy++)
        for (uint8_t cx = 0; cx < 6; cx++) {
          uint8_t on = (cx < 5 && r < 7) ? ((col[cx] >> r) & 1) : 0;
          uint8_t hi = on ? fh : bh, lo = on ? fl : bl;
          for (uint8_t sx = 0; sx < sc; sx++) { LCD_DATA = hi; LCD_DATA = lo; }
        }
    x += 6 * sc;
  }
}

static void lcd_init_fast(void) {
  CRM_APB2EN |= (1u << 0) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5);
  CRM_AHBEN  |= (1u << 8);
  IOMUX_REMAP = 0x02000000; IOMUX_REMAP2 = 0x00000400; IOMUX_REMAP6 = 0x09020000;
  gpio_cfg(GPIOA, 2, GPIO_AF_PP50);  gpio_cfg(GPIOA, 3, GPIO_AF_PP50);
  gpio_cfg(GPIOA, 4, GPIO_AF_PP50);  gpio_cfg(GPIOA, 5, GPIO_AF_PP50);
  gpio_cfg(GPIOB, 14, GPIO_AF_PP50);
  gpio_cfg(GPIOC, 3, GPIO_AF_PP50);  gpio_cfg(GPIOC, 4, GPIO_AF_PP50);
  gpio_cfg(GPIOC, 5, GPIO_AF_PP50);  gpio_cfg(GPIOC, 6, GPIO_AF_PP50);
  gpio_cfg(GPIOC, 11, GPIO_AF_PP50); gpio_cfg(GPIOC, 12, GPIO_AF_PP50);
  gpio_cfg(GPIOD, 2, GPIO_AF_PP50);
  gpio_cfg(GPIOB, 13, GPIO_OUT_PP50);
  gpio_cfg(GPIOB, 15, GPIO_OUT_PP10); GPIOB->CLR = (1u << 15);

  XMC_BK1CTRL4 = 0x00005081; XMC_BK1TMG4 = 0x00000202;
  GPIOB->SCR = (1u << 13); delay_ms(20);
  GPIOB->CLR = (1u << 13); delay_ms(20);
  GPIOB->SCR = (1u << 13); delay_ms(60);

  LCD_CMD = 0x11; delay_ms(100);
  LCD_CMD = 0x36; LCD_DATA = 0x00;
  LCD_CMD = 0x3A; LCD_DATA = 0x05;
  LCD_CMD = 0x21; LCD_CMD = 0x29;
  delay_ms(10);
  lcd_fill(0, 0, 240, 320, C_BG);
  GPIOB->SCR = (1u << 15);
}

/* ==================== AT32F403A Flash Erase / Program ==================== */
static void flash_unlock(void) {
  if (FLASH_CTRL & (1u << 7)) {
    FLASH_UNLOCK = 0x45670123u;
    FLASH_UNLOCK = 0xCDEF89ABu;
  }
}

static void flash_wait(void) {
  while (FLASH_STS & 1u) {}
  FLASH_STS = (1u << 5) | (1u << 4) | (1u << 2);
}

static uint8_t flash_erase_page(uint32_t addr) {
  if (addr < APP_BASE || addr >= APP_MAX_ADDR) return 0;
  flash_unlock();
  flash_wait();
  FLASH_CTRL |= (1u << 1);  /* SECERS */
  FLASH_ADDR = addr;
  FLASH_CTRL |= (1u << 6);  /* ERSTR */
  flash_wait();
  FLASH_CTRL &= ~(1u << 1);
  return 1;
}

static uint8_t flash_write_buf(uint32_t addr, const uint8_t *buf, uint16_t len) {
  if (addr < APP_BASE || (addr + len) > APP_MAX_ADDR || (addr & 1u)) return 0;
  flash_unlock();
  flash_wait();
  FLASH_CTRL |= (1u << 0); /* FPRGM */
  for (uint16_t i = 0; i < len; i += 2) {
    uint16_t hw = buf[i];
    if (i + 1 < len) hw |= ((uint16_t)buf[i + 1] << 8);
    REG16(addr + i) = hw;
    flash_wait();
  }
  FLASH_CTRL &= ~(1u << 0);
  return 1;
}

static uint8_t usb_read_exact(uint8_t *dst, uint16_t len) {
  uint16_t got = 0;
  uint32_t t0 = g_ms;
  while (got < len) {
    usb_cdc_poll();
    int c = usb_cdc_getc();
    if (c >= 0) {
      dst[got++] = (uint8_t)c;
      t0 = g_ms;
    } else if ((g_ms - t0) > 3000u) {
      return 0;
    }
  }
  return 1;
}

int main(void) {
  /* HV SAFETY FIRST: PB7 LOW = 0V! */
  CRM_APB2EN |= (1u << 0) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5);
  gpio_cfg(GPIOB, 7, GPIO_OUT_PP10);  GPIOB->CLR = (1u << 7);
  gpio_cfg(GPIOB, 2, GPIO_OUT_PP10);  GPIOB->SCR = (1u << 2);
  gpio_cfg(GPIOC, 9, GPIO_OUT_PP10);  GPIOC->SCR = (1u << 9);
  gpio_cfg(GPIOC, 0, GPIO_IN_PUPD);   GPIOC->CLR = (1u << 0);

  /* Brief settle for PC0 button check */
  for (volatile int i = 0; i < 8000; i++) {}
  uint8_t force_boot = ((GPIOC->IDT & 1u) != 0) ? 1u : 0u;
  if (REG32(BOOT_MAGIC_ADR) == BOOT_MAGIC_VAL) {
    REG32(BOOT_MAGIC_ADR) = 0;
    force_boot = 1u;
  }

  /* Check if App at 0x08004000 is valid */
  uint32_t app_sp = REG32(APP_BASE);
  uint32_t app_rv = REG32(APP_BASE + 4u);
  uint8_t app_ok = (app_sp >= 0x20001000u && app_sp <= 0x20018000u &&
                    app_rv >= APP_BASE && app_rv < APP_MAX_ADDR) ? 1u : 0u;

  if (!force_boot && app_ok) {
    jump_to_app();
  }

  /* Stay in USB Bootloader @ true 240MHz (so APB1=120MHz for rock-solid USB FS!) */
  CRM_CTRL |= (1u << 16);
  for (uint32_t t = 500000; !(CRM_CTRL & (1u << 17)) && t; t--) {}
  CRM_CFG = 0xA0352400;
  CRM_CTRL |= (1u << 24);
  for (uint32_t t = 500000; !(CRM_CTRL & (1u << 25)) && t; t--) {}
  CRM_MISC2 |= (0x3u << 4);
  CRM_CFG = (CRM_CFG & ~0x3u) | 0x2u;
  while (((CRM_CFG >> 2) & 0x3u) != 0x2u) {}
  CRM_MISC2 &= ~(0x3u << 4);

  SYST_RVR = 240000 - 1; SYST_CVR = 0; SYST_CSR = 7;
  lcd_init_fast();

  lcd_fill(0, 0, 240, 42, C_CARD);
  lcd_fill(0, 42, 240, 2, C_AMBER);
  lcd_str(12, 12, "USB BOOTLOADER", C_AMBER, C_CARD, 2);
  lcd_str(12, 64, "HV: 0V SAFE", C_GREEN, C_BG, 2);
  lcd_str(12, 96, "CONNECT TYPE-C", C_CYAN, C_BG, 2);
  lcd_str(12, 128, "RUN flash_usb.py", C_WHITE, C_BG, 2);
  lcd_fill(12, 180, 216, 22, C_CARD);

  usb_cdc_init();

  uint32_t total_pages = 1;
  uint32_t written_bytes = 0;
  uint8_t  pkt[256];

  while (1) {
    usb_cdc_poll();
    int cmd = usb_cdc_getc();
    if (cmd < 0) continue;

    if (cmd == 'I') {
      usb_cdc_puts("OPENND1_BL_V1\n");
      lcd_str(12, 154, "PC CONNECTED!  ", C_GREEN, C_BG, 2);
    } else if (cmd == 'E') {
      uint8_t b[4];
      if (!usb_read_exact(b, 4)) continue;
      uint32_t pages = (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
      if (pages == 0 || pages > 248) { usb_cdc_puts("X"); continue; }
      total_pages = pages;
      written_bytes = 0;
      lcd_str(12, 154, "ERASING FLASH..", C_AMBER, C_BG, 2);
      lcd_fill(14, 182, 212, 18, C_BG);
      uint8_t ok = 1;
      for (uint32_t p = 0; p < pages; p++) {
        usb_cdc_poll();
        if (!flash_erase_page(APP_BASE + p * 2048u)) { ok = 0; break; }
      }
      usb_cdc_puts(ok ? "K" : "X");
      lcd_str(12, 154, "FLASHING...    ", C_CYAN, C_BG, 2);
    } else if (cmd == 'W') {
      uint8_t hdr[6];
      if (!usb_read_exact(hdr, 6)) continue;
      uint32_t addr = (uint32_t)hdr[0] | ((uint32_t)hdr[1] << 8) | ((uint32_t)hdr[2] << 16) | ((uint32_t)hdr[3] << 24);
      uint16_t len  = (uint16_t)hdr[4] | ((uint16_t)hdr[5] << 8);
      if (len == 0 || len > 256 || !usb_read_exact(pkt, len)) { usb_cdc_puts("X"); continue; }
      uint8_t csum_b[4];
      if (!usb_read_exact(csum_b, 4)) { usb_cdc_puts("X"); continue; }
      uint32_t expected = (uint32_t)csum_b[0] | ((uint32_t)csum_b[1] << 8) | ((uint32_t)csum_b[2] << 16) | ((uint32_t)csum_b[3] << 24);
      uint32_t sum = 0;
      for (uint16_t i = 0; i < len; i++) sum += pkt[i];
      if (sum != expected || !flash_write_buf(addr, pkt, len)) {
        usb_cdc_puts("X");
        continue;
      }
      written_bytes += len;
      uint32_t total_b = total_pages * 2048u;
      uint16_t bw = (uint16_t)((written_bytes * 212u) / total_b);
      if (bw > 212) bw = 212;
      lcd_fill(14, 182, bw, 18, C_CYAN);
      usb_cdc_puts("K");
    } else if (cmd == 'G') {
      lcd_str(12, 154, "DONE! REBOOTING", C_GREEN, C_BG, 2);
      usb_cdc_puts("K");
      for (uint32_t i = 0; i < 60; i++) { usb_cdc_poll(); delay_ms(2); }
      SCB_AIRCR = 0x05FA0004u; /* Clean System Reset -> Boots into new App! */
      while (1) {}
    }
  }
}
