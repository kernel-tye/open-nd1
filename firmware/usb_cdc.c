#include <stdint.h>
#include "at32f403a.h"
#include "usb_cdc.h"

/* AT32F403A USBD Registers (STM32F103 compatible + USBD_CFG pull-up) */
#define USBD_BASE      0x40005C00u
#define USBD_PMA       0x40006000u
#define USBD_EP(n)     REG32(USBD_BASE + (n) * 4u)
#define USBD_CTRL      REG32(USBD_BASE + 0x40u)
#define USBD_INTSTS    REG32(USBD_BASE + 0x44u)
#define USBD_FN        REG32(USBD_BASE + 0x48u)
#define USBD_DEVADDR   REG32(USBD_BASE + 0x4Cu)
#define USBD_BUFTBL    REG32(USBD_BASE + 0x50u)
#define USBD_CFG       REG32(USBD_BASE + 0x60u) /* Bit 15 PUO: 0=1.5k pull-up ON, 1=OFF */

/* EPnR bits */
#define EP_CTR_RX      (1u << 15)
#define EP_DTOG_RX     (1u << 14)
#define EP_STAT_RX     (3u << 12)
#define EP_SETUP       (1u << 11)
#define EP_TYPE_MASK   (3u << 9)
#define EP_TYPE_BULK   (0u << 9)
#define EP_TYPE_CTRL   (1u << 9)
#define EP_TYPE_INT    (3u << 9)
#define EP_CTR_TX      (1u << 7)
#define EP_DTOG_TX     (1u << 6)
#define EP_STAT_TX     (3u << 4)
#define EP_EA_MASK     0x0Fu
#define EP_INVARIANT   (EP_TYPE_MASK | (1u << 8) | EP_EA_MASK)

#define STAT_DIS   0u
#define STAT_STALL 1u
#define STAT_NAK   2u
#define STAT_VALID 3u

/* PMA Buffer Layout (512 bytes total, BTABLE at 0x000..0x03F) */
#define EP0_RX_ADDR 0x040u
#define EP0_TX_ADDR 0x080u
#define EP1_TX_ADDR 0x0C0u /* Bulk IN (64B) */
#define EP2_TX_ADDR 0x100u /* CDC Interrupt IN (16B) */
#define EP3_RX_ADDR 0x120u /* Bulk OUT (64B) */

static inline volatile uint32_t *pma_word(uint32_t offset) {
  return (volatile uint32_t *)(USBD_PMA + (offset * 2u));
}

static void pma_write(uint32_t pma_off, const uint8_t *src, uint16_t len) {
  volatile uint32_t *dst = pma_word(pma_off);
  for (uint16_t i = 0; i < len; i += 2) {
    uint16_t w = src[i];
    if (i + 1 < len) w |= ((uint16_t)src[i + 1] << 8);
    *dst++ = w;
  }
}

static void pma_read(uint32_t pma_off, uint8_t *dst, uint16_t len) {
  volatile uint32_t *src = pma_word(pma_off);
  for (uint16_t i = 0; i < len; i += 2) {
    uint16_t w = (uint16_t)(*src++);
    dst[i] = (uint8_t)(w & 0xFF);
    if (i + 1 < len) dst[i + 1] = (uint8_t)(w >> 8);
  }
}

static void btable_set(uint8_t ep, uint16_t tx_addr, uint16_t tx_cnt, uint16_t rx_addr, uint16_t rx_cnt_reg) {
  uint32_t base = ep * 8u;
  *pma_word(base + 0) = tx_addr;
  *pma_word(base + 2) = tx_cnt;
  *pma_word(base + 4) = rx_addr;
  *pma_word(base + 6) = rx_cnt_reg;
}

static void ep_set_tx_status(uint8_t ep, uint32_t stat) {
  uint32_t v = USBD_EP(ep);
  uint32_t toggle = ((v & EP_STAT_TX) ^ (stat << 4)) & EP_STAT_TX;
  USBD_EP(ep) = (v & EP_INVARIANT) | EP_CTR_RX | EP_CTR_TX | toggle;
}

static void ep_set_rx_status(uint8_t ep, uint32_t stat) {
  uint32_t v = USBD_EP(ep);
  uint32_t toggle = ((v & EP_STAT_RX) ^ (stat << 12)) & EP_STAT_RX;
  USBD_EP(ep) = (v & EP_INVARIANT) | EP_CTR_RX | EP_CTR_TX | toggle;
}

static void ep_clear_ctr_rx(uint8_t ep) {
  uint32_t v = USBD_EP(ep);
  USBD_EP(ep) = (v & EP_INVARIANT) | EP_CTR_TX;
}

static void ep_clear_ctr_tx(uint8_t ep) {
  uint32_t v = USBD_EP(ep);
  USBD_EP(ep) = (v & EP_INVARIANT) | EP_CTR_RX;
}

/* ==================== USB Descriptors (CDC-ACM) ==================== */
static const uint8_t dev_desc[18] = {
  18, 0x01, 0x00, 0x02, /* USB 2.0 */
  0x02, 0x00, 0x00,     /* CDC Class */
  64,                   /* EP0 MaxPacketSize */
  0x3C, 0x2E,           /* VID: 0x2E3C (Artery) */
  0x40, 0x57,           /* PID: 0x5740 (CDC VCP) */
  0x00, 0x01,           /* bcdDevice 1.00 */
  1, 2, 3,              /* iMfg, iProd, iSer */
  1                     /* bNumConfigurations */
};

static const uint8_t cfg_desc[67] = {
  /* Config Descriptor */
  9, 0x02, 67, 0, 2, 1, 0, 0x80, 250,
  /* Interface 0: CDC Control */
  9, 0x04, 0, 0, 1, 0x02, 0x02, 0x01, 0,
  /* CDC Header */
  5, 0x24, 0x00, 0x10, 0x01,
  /* CDC Call Management */
  5, 0x24, 0x01, 0x00, 0x01,
  /* CDC ACM */
  4, 0x24, 0x02, 0x02,
  /* CDC Union */
  5, 0x24, 0x06, 0x00, 0x01,
  /* EP2 Interrupt IN */
  7, 0x05, 0x82, 0x03, 16, 0, 16,
  /* Interface 1: CDC Data */
  9, 0x04, 1, 0, 2, 0x0A, 0x00, 0x00, 0,
  /* EP3 Bulk OUT */
  7, 0x05, 0x03, 0x02, 64, 0, 0,
  /* EP1 Bulk IN */
  7, 0x05, 0x81, 0x02, 64, 0, 0
};

static const uint8_t str_lang[4] = { 4, 0x03, 0x09, 0x04 };
static const uint8_t str_mfg[24] = {
  24, 0x03, 'D',0,'A',0,'H',0,'A',0,'I',0,'V',0,'I',0,'S',0,'I',0,'O',0,'N',0
};
static const uint8_t str_prod[38] = {
  38, 0x03, 'O',0,'p',0,'e',0,'n',0,'N',0,'D',0,'1',0,' ',0,'G',0,'e',0,'i',0,'g',0,'e',0,'r',0,'T',0,'R',0,'N',0,'G',0
};
static const uint8_t str_ser[18] = {
  18, 0x03, 'N',0,'D',0,'1',0,'-',0,'0',0,'0',0,'0',0,'1',0
};

static uint8_t line_coding[7] = { 0x00, 0xC2, 0x01, 0x00, 0x00, 0x00, 0x08 }; /* 115200 8N1 */

static uint8_t  g_usb_cfg = 0;
static uint8_t  g_pending_addr = 0;
static const uint8_t *g_ep0_tx_ptr = 0;
static uint16_t g_ep0_tx_rem = 0;
static volatile uint8_t g_ep1_busy = 0;

/* TX & RX Ring Buffers */
static uint8_t  g_tx_buf[512];
static uint16_t g_tx_head = 0, g_tx_tail = 0;
static uint8_t  g_rx_buf[128];
static uint16_t g_rx_head = 0, g_rx_tail = 0;

static void ep0_send_next(void) {
  uint16_t n = (g_ep0_tx_rem > 64) ? 64 : g_ep0_tx_rem;
  if (n > 0) {
    pma_write(EP0_TX_ADDR, g_ep0_tx_ptr, n);
    g_ep0_tx_ptr += n;
    g_ep0_tx_rem -= n;
  }
  *pma_word(2) = n;
  ep_set_tx_status(0, STAT_VALID);
}

static void ep0_start_tx(const uint8_t *data, uint16_t len, uint16_t wLength) {
  if (len > wLength) len = wLength;
  g_ep0_tx_ptr = data;
  g_ep0_tx_rem = len;
  ep0_send_next();
}

static void usb_reset(void) {
  USBD_BUFTBL = 0;
  g_usb_cfg = 0;
  g_pending_addr = 0;
  g_ep0_tx_rem = 0;
  g_ep1_busy = 0;

  /* EP0 Control (64B RX = BL_SIZE=1, NUM_BLOCK=1 => 0x8400) */
  btable_set(0, EP0_TX_ADDR, 0, EP0_RX_ADDR, 0x8400);
  USBD_EP(0) = EP_TYPE_CTRL | 0;
  (void)USBD_EP(0);
  ep_set_rx_status(0, STAT_VALID);
  ep_set_tx_status(0, STAT_NAK);

  /* EP1 Bulk IN (64B) */
  btable_set(1, EP1_TX_ADDR, 0, 0, 0);
  USBD_EP(1) = EP_TYPE_BULK | 1;
  ep_set_tx_status(1, STAT_NAK);
  ep_set_rx_status(1, STAT_DIS);

  /* EP2 Interrupt IN (16B) */
  btable_set(2, EP2_TX_ADDR, 0, 0, 0);
  USBD_EP(2) = EP_TYPE_INT | 2;
  ep_set_tx_status(2, STAT_NAK);
  ep_set_rx_status(2, STAT_DIS);

  /* EP3 Bulk OUT (64B) */
  btable_set(3, 0, 0, EP3_RX_ADDR, 0x8400);
  USBD_EP(3) = EP_TYPE_BULK | 3;
  ep_set_rx_status(3, STAT_VALID);
  ep_set_tx_status(3, STAT_DIS);

  USBD_DEVADDR = 0x80; /* Enable device at addr 0 */
}

static void handle_ep0(void) {
  uint32_t ep0 = USBD_EP(0);
  if (ep0 & EP_CTR_RX) {
    uint8_t is_setup = (ep0 & EP_SETUP) ? 1 : 0;
    uint16_t rx_len = (uint16_t)(*pma_word(6) & 0x03FFu);
    ep_clear_ctr_rx(0);
    if (is_setup && rx_len >= 8) {
      uint8_t s[8];
      pma_read(EP0_RX_ADDR, s, 8);
      uint8_t bmReq = s[0], bReq = s[1];
      uint16_t wVal = (uint16_t)s[2] | ((uint16_t)s[3] << 8);
      uint16_t wLen = (uint16_t)s[6] | ((uint16_t)s[7] << 8);

      if ((bmReq & 0x60) == 0x00) { /* Standard */
        if (bReq == 0x06) { /* GET_DESCRIPTOR */
          uint8_t dtype = (uint8_t)(wVal >> 8);
          uint8_t didx  = (uint8_t)(wVal & 0xFF);
          if (dtype == 1)      ep0_start_tx(dev_desc, sizeof(dev_desc), wLen);
          else if (dtype == 2) ep0_start_tx(cfg_desc, sizeof(cfg_desc), wLen);
          else if (dtype == 3) {
            if (didx == 0)      ep0_start_tx(str_lang, sizeof(str_lang), wLen);
            else if (didx == 1) ep0_start_tx(str_mfg,  sizeof(str_mfg),  wLen);
            else if (didx == 2) ep0_start_tx(str_prod, sizeof(str_prod), wLen);
            else                ep0_start_tx(str_ser,  sizeof(str_ser),  wLen);
          } else {
            ep_set_tx_status(0, STAT_STALL);
          }
        } else if (bReq == 0x05) { /* SET_ADDRESS */
          g_pending_addr = (uint8_t)(wVal & 0x7F);
          ep0_start_tx(0, 0, 0);
        } else if (bReq == 0x09) { /* SET_CONFIGURATION */
          g_usb_cfg = (uint8_t)(wVal & 0xFF);
          ep0_start_tx(0, 0, 0);
        } else if (bReq == 0x00) { /* GET_STATUS */
          static const uint8_t z2[2] = {0, 0};
          ep0_start_tx(z2, 2, wLen);
        } else {
          ep0_start_tx(0, 0, 0);
        }
      } else { /* Class CDC requests */
        if (bReq == 0x21) { /* GET_LINE_CODING */
          ep0_start_tx(line_coding, 7, wLen);
        } else { /* SET_LINE_CODING (0x20), SET_CONTROL_LINE_STATE (0x22) */
          ep0_start_tx(0, 0, 0);
        }
      }
    } else if (rx_len == 7) {
      pma_read(EP0_RX_ADDR, line_coding, 7);
    }
    ep_set_rx_status(0, STAT_VALID);
  }
  if (ep0 & EP_CTR_TX) {
    ep_clear_ctr_tx(0);
    if (g_pending_addr) {
      USBD_DEVADDR = 0x80u | g_pending_addr;
      g_pending_addr = 0;
    } else if (g_ep0_tx_rem > 0) {
      ep0_send_next();
    }
  }
}

void usb_cdc_init(void) {
  /* Force clean USB SE0 disconnect on PA11/PA12 (D-/D+) for ~60ms so Windows always re-enumerates */
  CRM_APB2EN |= (1u << 2); /* GPIOA */
  gpio_cfg(GPIOA, 11, GPIO_OUT_PP10);
  gpio_cfg(GPIOA, 12, GPIO_OUT_PP10);
  GPIOA->CLR = (1u << 11) | (1u << 12);
  for (volatile uint32_t i = 0; i < 1800000u; i++) {}
  gpio_cfg(GPIOA, 11, 0x4u);
  gpio_cfg(GPIOA, 12, 0x4u);

  /* Route internal 48MHz HICK directly to USBD:
   * CRM_MISC1 bit 25 = HICKDIV (1 = 48MHz undivided!), CRM_MISC3 bit 8 = HICK_TO_USB */
  CRM_MISC1 = (CRM_MISC1 & ~(1u << 24)) | (1u << 25);
  CRM_MISC2 |= (1u << 8);
  CRM_APB1EN |= (1u << 23); /* USBD clock enable */

  /* Disconnect pull-up briefly for clean re-enumeration */
  USBD_CFG |= (1u << 15);
  USBD_CTRL = 0x0003; /* CSRST | LPM */
  for (volatile int i = 0; i < 40000; i++) {}
  USBD_CTRL = 0x0001; /* Clear LPM, hold CSRST */
  for (volatile int i = 0; i < 4000; i++) {}
  USBD_CTRL = 0x0000; /* Release reset */
  USBD_INTSTS = 0;
  USBD_CFG &= ~(1u << 15); /* Enable internal 1.5k DP pull-up! */
}

static void pump_tx(void) {
  if (!g_usb_cfg || g_ep1_busy || g_tx_head == g_tx_tail) return;
  uint8_t pkt[64];
  uint16_t n = 0;
  while (n < 64 && g_tx_head != g_tx_tail) {
    pkt[n++] = g_tx_buf[g_tx_tail];
    g_tx_tail = (uint16_t)((g_tx_tail + 1u) % sizeof(g_tx_buf));
  }
  pma_write(EP1_TX_ADDR, pkt, n);
  *pma_word(1 * 8 + 2) = n;
  g_ep1_busy = 1;
  ep_set_tx_status(1, STAT_VALID);
}

void usb_cdc_poll(void) {
  uint32_t istr = USBD_INTSTS;
  if (istr & (1u << 10)) { /* RST */
    USBD_INTSTS = ~(1u << 10);
    usb_reset();
    return;
  }
  if (istr & (1u << 15)) { /* ST (Successful Transfer) */
    uint8_t ep = (uint8_t)(istr & 0x0Fu);
    if (ep == 0) {
      handle_ep0();
    } else if (ep == 1) {
      if (USBD_EP(1) & EP_CTR_TX) {
        ep_clear_ctr_tx(1);
        g_ep1_busy = 0;
      }
    } else if (ep == 3) {
      if (USBD_EP(3) & EP_CTR_RX) {
        uint16_t rx_len = (uint16_t)(*pma_word(3 * 8 + 6) & 0x03FFu);
        ep_clear_ctr_rx(3);
        uint8_t tmp[64];
        if (rx_len > 64) rx_len = 64;
        pma_read(EP3_RX_ADDR, tmp, rx_len);
        for (uint16_t i = 0; i < rx_len; i++) {
          uint16_t nxt = (uint16_t)((g_rx_head + 1u) % sizeof(g_rx_buf));
          if (nxt != g_rx_tail) {
            g_rx_buf[g_rx_head] = tmp[i];
            g_rx_head = nxt;
          }
        }
        ep_set_rx_status(3, STAT_VALID);
      }
    }
  }
  pump_tx();
}

uint8_t usb_cdc_configured(void) {
  return g_usb_cfg ? 1u : 0u;
}

void usb_cdc_write(const uint8_t *data, uint16_t len) {
  if (!g_usb_cfg) return;
  for (uint16_t i = 0; i < len; i++) {
    uint16_t nxt = (uint16_t)((g_tx_head + 1u) % sizeof(g_tx_buf));
    if (nxt == g_tx_tail) break;
    g_tx_buf[g_tx_head] = data[i];
    g_tx_head = nxt;
  }
  pump_tx();
}

void usb_cdc_puts(const char *s) {
  uint16_t n = 0;
  while (s[n]) n++;
  usb_cdc_write((const uint8_t *)s, n);
}

int usb_cdc_getc(void) {
  if (g_rx_head == g_rx_tail) return -1;
  uint8_t c = g_rx_buf[g_rx_tail];
  g_rx_tail = (uint16_t)((g_rx_tail + 1u) % sizeof(g_rx_buf));
  return (int)c;
}
