#ifndef EXT_FLASH_H
#define EXT_FLASH_H
#include <stdint.h>
#include "at32f403a.h"

/* AT32F403A Hardware SPI3 @ 0x40003C00 (PB3=SCK, PB4=MISO, PB5=MOSI, PB6=CS) */
#define SPI3_CTRL1 REG32(0x40003C00)
#define SPI3_CTRL2 REG32(0x40003C04)
#define SPI3_STS   REG32(0x40003C08)
#define SPI3_DT    REG32(0x40003C0C)

#define NES_ROM_FLASH_BASE 0x006FF000u /* Top ~1 MB of 8 MB SPI Flash (0x6FF000..0x7FF010) */

extern uint32_t g_ext_flash_id;
extern uint8_t  g_ext_flash_mb;

static inline void ext_flash_cs_l(void) { GPIOB->CLR = (1u << 6); }
static inline void ext_flash_cs_h(void) { GPIOB->SCR = (1u << 6); }

static inline uint8_t ext_flash_xfer(uint8_t b) {
  while (!(SPI3_STS & (1u << 1))) {} /* TDBE */
  SPI3_DT = b;
  while (!(SPI3_STS & (1u << 0))) {} /* RDBF */
  return (uint8_t)SPI3_DT;
}

static inline void ext_flash_init(void) {
  CRM_APB2EN |= (1u << 0) | (1u << 3); /* IOMUX, GPIOB */
  CRM_APB1EN |= (1u << 15);            /* SPI3EN */
  /* PB3=SCK, PB5=MOSI AF_PP50; PB4=MISO IN_FLOAT; PB6=CS OUT_PP50 */
  gpio_cfg(GPIOB, 3, GPIO_AF_PP50);
  gpio_cfg(GPIOB, 4, GPIO_IN_FLOAT);
  gpio_cfg(GPIOB, 5, GPIO_AF_PP50);
  gpio_cfg(GPIOB, 6, GPIO_OUT_PP50);
  ext_flash_cs_h();

  /* Master, BR=001 (PCLK1/4 = 30 MHz @ 120MHz APB1!), SWCSEN|SWCSIL, SPIEN */
  SPI3_CTRL1 = 0;
  SPI3_CTRL1 = (1u << 9) | (1u << 8) | (1u << 6) | (1u << 3) | (1u << 2); /* div 4 = 30 MHz */
  (void)SPI3_DT;

  /* Wake from deep power-down (0xAB) + Read JEDEC ID (0x9F) */
  ext_flash_cs_l(); ext_flash_xfer(0xAB); ext_flash_cs_h();
  for (volatile int i = 0; i < 4000; i++) {}

  ext_flash_cs_l();
  ext_flash_xfer(0x9F);
  uint8_t mfr = ext_flash_xfer(0xFF);
  uint8_t typ = ext_flash_xfer(0xFF);
  uint8_t cap = ext_flash_xfer(0xFF);
  ext_flash_cs_h();

  g_ext_flash_id = ((uint32_t)mfr << 16) | ((uint32_t)typ << 8) | cap;
  if (cap >= 0x14 && cap <= 0x1A) {
    g_ext_flash_mb = (uint8_t)(1u << (cap - 0x14));
  }
}

static inline void ext_flash_wait_busy(void) {
  ext_flash_cs_l();
  ext_flash_xfer(0x05);
  while (ext_flash_xfer(0xFF) & 1u) {
    REG32(0x40003000) = 0xAAAA; /* Feed WDT */
  }
  ext_flash_cs_h();
}

static inline void ext_flash_wren(void) {
  ext_flash_cs_l();
  ext_flash_xfer(0x06);
  ext_flash_cs_h();
}

static inline void ext_flash_read(uint32_t addr, uint8_t *dst, uint32_t len) {
  ext_flash_cs_l();
  ext_flash_xfer(0x03);
  ext_flash_xfer((uint8_t)(addr >> 16));
  ext_flash_xfer((uint8_t)(addr >> 8));
  ext_flash_xfer((uint8_t)(addr));
  for (uint32_t i = 0; i < len; i++) {
    dst[i] = ext_flash_xfer(0xFF);
  }
  ext_flash_cs_h();
}

static inline void ext_flash_erase_4k(uint32_t addr) {
  ext_flash_wren();
  ext_flash_cs_l();
  ext_flash_xfer(0x20);
  ext_flash_xfer((uint8_t)(addr >> 16));
  ext_flash_xfer((uint8_t)(addr >> 8));
  ext_flash_xfer((uint8_t)(addr));
  ext_flash_cs_h();
  ext_flash_wait_busy();
}

static inline void ext_flash_write_page(uint32_t addr, const uint8_t *src, uint16_t len) {
  if (len == 0 || len > 256) return;
  ext_flash_wren();
  ext_flash_cs_l();
  ext_flash_xfer(0x02);
  ext_flash_xfer((uint8_t)(addr >> 16));
  ext_flash_xfer((uint8_t)(addr >> 8));
  ext_flash_xfer((uint8_t)(addr));
  for (uint16_t i = 0; i < len; i++) {
    ext_flash_xfer(src[i]);
  }
  ext_flash_cs_h();
  ext_flash_wait_busy();
}

#endif
