#include <stdint.h>
#include "at32f403a.h"
#include "rad_log.h"
#include "usb_msc.h"

/* Virtual 16 MB FAT16 U-Disk (32,768 x 512 B sectors) generated on-the-fly:
 *   LBA 0        : FAT16 Boot Sector (VBR, 2KB clusters = 4 sectors/cluster)
 *   LBA 1..32    : FAT #1
 *   LBA 33..64   : FAT #2
 *   LBA 65..96   : Root Directory (OPENND1 volume label, README.TXT, RAD_LOG.CSV)
 *   LBA 97..100  : Cluster 2 -> README.TXT
 *   LBA 101..    : Cluster 3+ -> RAD_LOG.CSV (full YYYY-MM-DD HH:MM:SS, 38-byte rows)
 * Holds full 6 MB Flash ring log (393,216 rows = 136.5 days @ 30s)! */
#define MSC_NUM_BLOCKS 32768u
#define MSC_BLOCK_SIZE 512u
#define FAT1_LBA       1u
#define FAT2_LBA       33u
#define ROOT_LBA       65u
#define DATA_LBA       97u
#define CSV_LBA        101u
#define CSV_ROW_LEN    38u

/* AT32F403A USBD Registers */
#define USBD_BASE      0x40005C00u
#define USBD_PMA       0x40006000u
#define USBD_EP(n)     REG32(USBD_BASE + (n) * 4u)
#define USBD_CTRL      REG32(USBD_BASE + 0x40u)
#define USBD_INTSTS    REG32(USBD_BASE + 0x44u)
#define USBD_DEVADDR   REG32(USBD_BASE + 0x4Cu)
#define USBD_BUFTBL    REG32(USBD_BASE + 0x50u)
#define USBD_CFG       REG32(USBD_BASE + 0x60u)

#define EP_CTR_RX      (1u << 15)
#define EP_STAT_RX     (3u << 12)
#define EP_SETUP       (1u << 11)
#define EP_TYPE_MASK   (3u << 9)
#define EP_TYPE_BULK   (0u << 9)
#define EP_TYPE_CTRL   (1u << 9)
#define EP_CTR_TX      (1u << 7)
#define EP_STAT_TX     (3u << 4)
#define EP_EA_MASK     0x0Fu
#define EP_INVARIANT   (EP_TYPE_MASK | (1u << 8) | EP_EA_MASK)

#define STAT_DIS   0u
#define STAT_STALL 1u
#define STAT_NAK   2u
#define STAT_VALID 3u

#define EP0_RX_ADDR 0x040u
#define EP0_TX_ADDR 0x080u
#define EP1_TX_ADDR 0x0C0u /* Bulk IN (64B) */
#define EP2_RX_ADDR 0x100u /* Bulk OUT (64B) */

static inline volatile uint32_t *pma_w(uint32_t off) {
  return (volatile uint32_t *)(USBD_PMA + off * 2u);
}
static void pma_wr(uint32_t off, const uint8_t *src, uint16_t len) {
  volatile uint32_t *d = pma_w(off);
  for (uint16_t i = 0; i < len; i += 2) {
    uint16_t w = src[i];
    if (i + 1 < len) w |= ((uint16_t)src[i + 1] << 8);
    *d++ = w;
  }
}
static void pma_rd(uint32_t off, uint8_t *dst, uint16_t len) {
  volatile uint32_t *s = pma_w(off);
  for (uint16_t i = 0; i < len; i += 2) {
    uint16_t w = (uint16_t)(*s++);
    dst[i] = (uint8_t)(w & 0xFFu);
    if (i + 1 < len) dst[i + 1] = (uint8_t)(w >> 8);
  }
}

static void ep_set_tx(uint8_t ep, uint32_t st) {
  uint32_t v = USBD_EP(ep);
  USBD_EP(ep) = (v & EP_INVARIANT) | EP_CTR_RX | EP_CTR_TX | ((v ^ (st << 4)) & EP_STAT_TX);
}
static void ep_set_rx(uint8_t ep, uint32_t st) {
  uint32_t v = USBD_EP(ep);
  USBD_EP(ep) = (v & EP_INVARIANT) | EP_CTR_RX | EP_CTR_TX | ((v ^ (st << 12)) & EP_STAT_RX);
}
static void ep_clr_rx(uint8_t ep) {
  USBD_EP(ep) = (USBD_EP(ep) & EP_INVARIANT) | EP_CTR_TX;
}
static void ep_clr_tx(uint8_t ep) {
  USBD_EP(ep) = (USBD_EP(ep) & EP_INVARIANT) | EP_CTR_RX;
}

/* ==================== USB MSC Descriptors (VID 2E3C / PID 5741) ==================== */
static const uint8_t msc_dev_desc[18] = {
  18, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 64,
  0x3C, 0x2E, 0x41, 0x57, /* VID 2E3C, PID 5741 */
  0x00, 0x03, 1, 2, 3, 1
};
static const uint8_t msc_cfg_desc[32] = {
  9, 0x02, 32, 0, 1, 1, 0, 0x80, 150,
  9, 0x04, 0, 0, 2, 0x08, 0x06, 0x50, 0,
  7, 0x05, 0x81, 0x02, 64, 0, 0,
  7, 0x05, 0x02, 0x02, 64, 0, 0
};
static const uint8_t str0[4]  = {4, 3, 0x09, 0x04};
static const uint8_t str1[24] = {24, 3, 'D',0,'a',0,'H',0,'a',0,'i',0,'V',0,'i',0,'s',0,'i',0,'o',0,'n',0};
static const uint8_t str2[32] = {32, 3, 'O',0,'p',0,'e',0,'n',0,'N',0,'D',0,'1',0,' ',0,'R',0,'a',0,'d',0,'L',0,'o',0,'g',0,' ',0};
static const uint8_t str3[18] = {18, 3, 'N',0,'D',0,'1',0,'L',0,'O',0,'G',0,'0',0,'3',0};

static const uint8_t *ep0_ptr = 0;
static uint16_t ep0_rem = 0;
static uint8_t  pend_addr = 0;

static void ep0_send(void) {
  uint16_t n = (ep0_rem > 64) ? 64 : ep0_rem;
  if (n > 0) pma_wr(EP0_TX_ADDR, ep0_ptr, n);
  *pma_w(0 * 8 + 2) = n;
  ep0_ptr += n; ep0_rem -= n;
  ep_set_tx(0, STAT_VALID);
}
static void ep0_start(const uint8_t *d, uint16_t len, uint16_t wLen) {
  ep0_ptr = d; ep0_rem = (len < wLen) ? len : wLen; ep0_send();
}

/* ==================== Virtual FAT16 Sector Synthesizer ==================== */
static const char g_readme_txt[] =
  "========================================\r\n"
  "  DaHaiVision OpenND1 v3.4 Radiation Log\r\n"
  "========================================\r\n"
  "MCU   : AT32F403ARGT7 @ 240 MHz\r\n"
  "Tube  : J321 GM Tube (210 CPM / uSv/h)\r\n"
  "BLE   : DaHaiVision-ND1 (1 Hz CSV)\r\n"
  "Flash : 6MB Ring Log (30s / 136.5 days)\r\n"
  "\r\n"
  "Files:\r\n"
  "  RAD_LOG.CSV - 30s Flash history log\r\n"
  "  Columns: DateTime,uSv/h,CPM,Bat_mV\r\n"
  "\r\n"
  "Press BACK or POWER on ND1 to exit U-Disk.\r\n";

static uint32_t csv_total_rows(void) {
  return 1u + g_flog_count + 1u; /* header + Flash history + live snapshot */
}
static uint32_t csv_file_size(void) {
  return csv_total_rows() * CSV_ROW_LEN;
}

static void put_le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put_le32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

/* Format exactly 38 bytes: "2026-12-17 13:06:24, 0.14,  28,4105 \r\n" */
static void fmt_csv_row(uint8_t *d, const rad_log_rec_t *r) {
  uint32_t days = r->rtc_sec / 86400u;
  uint32_t tod  = r->rtc_sec % 86400u;
  int32_t  z    = (int32_t)days + 719468;
  int32_t  era  = (z >= 0 ? z : z - 146096) / 146097;
  uint32_t doe  = (uint32_t)(z - era * 146097);
  uint32_t yoe  = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
  int32_t  yr   = (int32_t)yoe + era * 400;
  uint32_t doy  = doe - (365u * yoe + yoe / 4u - yoe / 100u);
  uint32_t mp   = (5u * doy + 2u) / 153u;
  uint32_t day  = doy - (153u * mp + 2u) / 5u + 1u;
  uint32_t mon  = (mp < 10u) ? (mp + 3u) : (mp - 9u);
  if (mon <= 2u) yr++;

  uint32_t y4 = (yr < 0) ? 1970u : (uint32_t)yr;
  d[0] = '0' + ((y4 / 1000u) % 10u);
  d[1] = '0' + ((y4 / 100u) % 10u);
  d[2] = '0' + ((y4 / 10u) % 10u);
  d[3] = '0' + (y4 % 10u);
  d[4] = '-';
  d[5] = '0' + (mon / 10u); d[6] = '0' + (mon % 10u); d[7] = '-';
  d[8] = '0' + (day / 10u); d[9] = '0' + (day % 10u); d[10] = ' ';

  uint32_t hh = tod / 3600u, mm = (tod % 3600u) / 60u, ss = tod % 60u;
  d[11] = '0' + (hh / 10u); d[12] = '0' + (hh % 10u); d[13] = ':';
  d[14] = '0' + (mm / 10u); d[15] = '0' + (mm % 10u); d[16] = ':';
  d[17] = '0' + (ss / 10u); d[18] = '0' + (ss % 10u); d[19] = ',';

  uint32_t u = r->usvh_x100; if (u > 9999u) u = 9999u;
  uint32_t ui = u / 100u, uf = u % 100u;
  d[20] = (ui >= 10u) ? ('0' + (ui / 10u)) : ' ';
  d[21] = '0' + (ui % 10u);
  d[22] = '.';
  d[23] = '0' + (uf / 10u);
  d[24] = '0' + (uf % 10u);
  d[25] = ',';

  uint32_t c = r->cpm; if (c > 9999u) c = 9999u;
  d[26] = (c >= 1000u) ? ('0' + (c / 1000u)) : ' ';
  d[27] = (c >= 100u)  ? ('0' + ((c / 100u) % 10u)) : ' ';
  d[28] = (c >= 10u)   ? ('0' + ((c / 10u) % 10u)) : ' ';
  d[29] = '0' + (c % 10u);
  d[30] = ',';

  uint32_t b = r->bat_mv; if (b > 9999u) b = 9999u;
  d[31] = '0' + (b / 1000u);
  d[32] = '0' + ((b / 100u) % 10u);
  d[33] = '0' + ((b / 10u) % 10u);
  d[34] = '0' + (b % 10u);
  d[35] = ' ';
  d[36] = '\r';
  d[37] = '\n';
}

static void disk_read_512(uint32_t lba, uint8_t *dst) {
  for (int i = 0; i < 512; i++) dst[i] = 0;

  if (lba == 0u) {
    /* FAT16 Boot Sector (VBR) */
    dst[0] = 0xEB; dst[1] = 0x3C; dst[2] = 0x90;
    const char *oem = "OPENND1 ";
    for (int i = 0; i < 8; i++) dst[3 + i] = (uint8_t)oem[i];
    put_le16(dst + 11, 512u);       /* BytesPerSec */
    dst[13] = 4u;                   /* SecPerClus (2 KB) */
    put_le16(dst + 14, 1u);         /* RsvdSecCnt */
    dst[16] = 2u;                   /* NumFATs */
    put_le16(dst + 17, 512u);       /* RootEntCnt (32 sectors) */
    put_le16(dst + 19, MSC_NUM_BLOCKS);
    dst[21] = 0xF8;                 /* Media */
    put_le16(dst + 22, 32u);        /* FATSz16 */
    put_le16(dst + 24, 32u);        /* SecPerTrk */
    put_le16(dst + 26, 64u);        /* NumHeads */
    dst[36] = 0x80;                 /* DrvNum */
    dst[38] = 0x29;                 /* BootSig */
    put_le32(dst + 39, 0x4E443134u);/* VolID */
    const char *vol = "OPENND1    ";
    for (int i = 0; i < 11; i++) dst[43 + i] = (uint8_t)vol[i];
    const char *fst = "FAT16   ";
    for (int i = 0; i < 8; i++) dst[54 + i] = (uint8_t)fst[i];
    dst[510] = 0x55; dst[511] = 0xAA;
    return;
  }

  if (lba >= FAT1_LBA && lba < ROOT_LBA) {
    uint32_t fat_sec = (lba < FAT2_LBA) ? (lba - FAT1_LBA) : (lba - FAT2_LBA);
    uint32_t csv_clus = (csv_file_size() + 2047u) / 2048u;
    if (csv_clus == 0u) csv_clus = 1u;
    uint32_t csv_last = 3u + csv_clus - 1u;

    for (uint32_t i = 0; i < 256u; i++) {
      uint32_t clus = fat_sec * 256u + i;
      uint16_t val = 0x0000u;
      if (clus == 0u) val = 0xFFF8u;
      else if (clus == 1u) val = 0xFFFFu;
      else if (clus == 2u) val = 0xFFFFu; /* README.TXT */
      else if (clus >= 3u && clus < csv_last) val = (uint16_t)(clus + 1u);
      else if (clus == csv_last) val = 0xFFFFu;
      if (val) put_le16(dst + i * 2u, val);
    }
    return;
  }

  if (lba == ROOT_LBA) {
    const char *v = "OPENND1    ";
    for (int i = 0; i < 11; i++) dst[i] = (uint8_t)v[i];
    dst[11] = 0x08;

    uint8_t *e1 = dst + 32;
    const char *n1 = "README  TXT";
    for (int i = 0; i < 11; i++) e1[i] = (uint8_t)n1[i];
    e1[11] = 0x21;
    put_le16(e1 + 26, 2u);
    put_le32(e1 + 28, (uint32_t)(sizeof(g_readme_txt) - 1u));

    uint8_t *e2 = dst + 64;
    const char *n2 = "RAD_LOG CSV";
    for (int i = 0; i < 11; i++) e2[i] = (uint8_t)n2[i];
    e2[11] = 0x21;
    put_le16(e2 + 26, 3u);
    put_le32(e2 + 28, csv_file_size());
    return;
  }

  if (lba == DATA_LBA) {
    uint32_t n = (uint32_t)(sizeof(g_readme_txt) - 1u);
    if (n > 512u) n = 512u;
    for (uint32_t i = 0; i < n; i++) dst[i] = (uint8_t)g_readme_txt[i];
    return;
  }

  if (lba >= CSV_LBA) {
    uint32_t base_off = (lba - CSV_LBA) * 512u;
    uint32_t fsize = csv_file_size();
    static const char hdr[CSV_ROW_LEN] = "DateTime           ,uSv/h,CPM,Bat_mV\r\n";
    uint8_t row_buf[CSV_ROW_LEN];
    uint32_t cur_row = 0xFFFFFFFFu;

    for (uint32_t i = 0; i < 512u; i++) {
      uint32_t off = base_off + i;
      if (off >= fsize) break;
      uint32_t r = off / CSV_ROW_LEN;
      uint32_t k = off % CSV_ROW_LEN;
      if (r != cur_row) {
        cur_row = r;
        if (r == 0u) {
          for (uint32_t j = 0; j < CSV_ROW_LEN; j++) row_buf[j] = (uint8_t)hdr[j];
        } else if (r <= g_flog_count) {
          rad_log_rec_t rec;
          if (flog_read_chrono(r - 1u, &rec)) fmt_csv_row(row_buf, &rec);
          else fmt_csv_row(row_buf, &g_rad_live_rec);
        } else {
          fmt_csv_row(row_buf, &g_rad_live_rec);
        }
      }
      dst[i] = row_buf[k];
    }
  }
}

/* ==================== BOT / SCSI State Machine ==================== */
#define BOT_IDLE     0
#define BOT_DATA_IN  1
#define BOT_DATA_OUT 2
#define BOT_CSW      3

static uint8_t  bot_state = BOT_IDLE;
static uint32_t cbw_tag = 0;
static uint32_t xfer_lba = 0, xfer_blks = 0;
static uint16_t blk_off = 0;
static uint8_t  blk_buf[512];
static uint8_t  csw_status = 0;

static void send_csw(uint8_t status) {
  uint8_t csw[13] = {'U','S','B','S',
    (uint8_t)cbw_tag, (uint8_t)(cbw_tag>>8), (uint8_t)(cbw_tag>>16), (uint8_t)(cbw_tag>>24),
    0, 0, 0, 0, status};
  pma_wr(EP1_TX_ADDR, csw, 13);
  *pma_w(1 * 8 + 2) = 13;
  bot_state = BOT_CSW;
  ep_set_tx(1, STAT_VALID);
}

static void send_small_in(const uint8_t *d, uint16_t n) {
  pma_wr(EP1_TX_ADDR, d, n);
  *pma_w(1 * 8 + 2) = n;
  xfer_blks = 0;
  bot_state = BOT_DATA_IN;
  ep_set_tx(1, STAT_VALID);
}

static void msc_reset(void) {
  USBD_BUFTBL = 0;
  *pma_w(0*8+0) = EP0_TX_ADDR; *pma_w(0*8+2) = 0; *pma_w(0*8+4) = EP0_RX_ADDR; *pma_w(0*8+6) = 0x8400;
  USBD_EP(0) = EP_TYPE_CTRL | 0; ep_set_rx(0, STAT_VALID); ep_set_tx(0, STAT_NAK);
  *pma_w(1*8+0) = EP1_TX_ADDR; *pma_w(1*8+2) = 0;
  USBD_EP(1) = EP_TYPE_BULK | 1; ep_set_tx(1, STAT_NAK); ep_set_rx(1, STAT_DIS);
  *pma_w(2*8+4) = EP2_RX_ADDR; *pma_w(2*8+6) = 0x8400;
  USBD_EP(2) = EP_TYPE_BULK | 2; ep_set_rx(2, STAT_VALID); ep_set_tx(2, STAT_DIS);
  USBD_DEVADDR = 0x80u;
  bot_state = BOT_IDLE;
}

static void handle_cbw(const uint8_t *cbw) {
  if (cbw[0] != 'U' || cbw[1] != 'S' || cbw[2] != 'B' || cbw[3] != 'C') return;
  cbw_tag = (uint32_t)cbw[4] | ((uint32_t)cbw[5]<<8) | ((uint32_t)cbw[6]<<16) | ((uint32_t)cbw[7]<<24);
  uint8_t op = cbw[15];
  csw_status = 0;

  if (op == 0x00 || op == 0x1E || op == 0x1B || op == 0x35) {
    send_csw(0);
  } else if (op == 0x12) { /* INQUIRY */
    static const uint8_t inq[36] = {
      0x00, 0x80, 0x02, 0x02, 31, 0, 0, 0,
      'D','a','H','a','i','V','i','s',
      'O','p','e','n','N','D','1',' ','R','a','d','L','o','g',' ',' ',
      '3','.','0',' '
    };
    uint16_t len = cbw[19]; if (len > 36 || len == 0) len = 36;
    send_small_in(inq, len);
  } else if (op == 0x03) { /* REQUEST_SENSE */
    static const uint8_t sense[18] = {0x70, 0, 0, 0, 0, 0, 0, 10, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    send_small_in(sense, 18);
  } else if (op == 0x1A) { /* MODE_SENSE_6 */
    static const uint8_t ms[4] = {0x03, 0x00, 0x00, 0x00};
    send_small_in(ms, 4);
  } else if (op == 0x23) { /* READ_FORMAT_CAPACITIES */
    uint32_t nb = MSC_NUM_BLOCKS;
    uint8_t rfc[12] = {0,0,0,8, (uint8_t)(nb>>24),(uint8_t)(nb>>16),(uint8_t)(nb>>8),(uint8_t)nb, 0x02, 0, 0x02, 0};
    send_small_in(rfc, 12);
  } else if (op == 0x25) { /* READ_CAPACITY_10 */
    uint32_t last = MSC_NUM_BLOCKS - 1u;
    uint8_t rc[8] = {(uint8_t)(last>>24),(uint8_t)(last>>16),(uint8_t)(last>>8),(uint8_t)last, 0,0,0x02,0};
    send_small_in(rc, 8);
  } else if (op == 0x28) { /* READ_10 */
    xfer_lba  = ((uint32_t)cbw[17]<<24)|((uint32_t)cbw[18]<<16)|((uint32_t)cbw[19]<<8)|cbw[20];
    xfer_blks = ((uint32_t)cbw[22]<<8)|cbw[23];
    if (xfer_blks == 0 || (xfer_lba + xfer_blks) > MSC_NUM_BLOCKS) { send_csw(1); return; }
    disk_read_512(xfer_lba, blk_buf);
    blk_off = 64;
    pma_wr(EP1_TX_ADDR, blk_buf, 64);
    *pma_w(1 * 8 + 2) = 64;
    bot_state = BOT_DATA_IN;
    ep_set_tx(1, STAT_VALID);
  } else if (op == 0x2A) { /* WRITE_10 (silent accept for Windows OS metadata writes) */
    xfer_lba  = ((uint32_t)cbw[17]<<24)|((uint32_t)cbw[18]<<16)|((uint32_t)cbw[19]<<8)|cbw[20];
    xfer_blks = ((uint32_t)cbw[22]<<8)|cbw[23];
    if (xfer_blks == 0 || (xfer_lba + xfer_blks) > MSC_NUM_BLOCKS) { send_csw(1); return; }
    blk_off = 0;
    bot_state = BOT_DATA_OUT;
  } else {
    send_csw(1);
  }
}

static void msc_poll(void) {
  uint32_t istr = USBD_INTSTS;
  if (istr & (1u << 10)) { USBD_INTSTS = ~(1u << 10); msc_reset(); return; }
  if (!(istr & (1u << 15))) return;
  uint8_t ep = (uint8_t)(istr & 0x0Fu);
  if (ep == 0) {
    uint32_t r = USBD_EP(0);
    if (r & EP_CTR_RX) {
      uint8_t is_setup = (r & EP_SETUP) ? 1u : 0u;
      ep_clr_rx(0);
      if (is_setup) {
        uint8_t s[8]; pma_rd(EP0_RX_ADDR, s, 8);
        uint8_t bm = s[0], req = s[1];
        uint16_t wVal = (uint16_t)(s[2] | (s[3]<<8)), wLen = (uint16_t)(s[6] | (s[7]<<8));
        if ((bm & 0x60u) == 0) {
          if (req == 6) {
            uint8_t dt = (uint8_t)(wVal >> 8), di = (uint8_t)(wVal & 0xFF);
            if (dt == 1) ep0_start(msc_dev_desc, sizeof(msc_dev_desc), wLen);
            else if (dt == 2) ep0_start(msc_cfg_desc, sizeof(msc_cfg_desc), wLen);
            else if (dt == 3) {
              if (di == 0) ep0_start(str0, sizeof(str0), wLen);
              else if (di == 1) ep0_start(str1, sizeof(str1), wLen);
              else if (di == 2) ep0_start(str2, sizeof(str2), wLen);
              else ep0_start(str3, sizeof(str3), wLen);
            } else ep_set_tx(0, STAT_STALL);
          } else if (req == 5) { pend_addr = (uint8_t)(wVal & 0x7F); ep0_start(0, 0, 0); }
          else { ep0_start(0, 0, 0); }
        } else {
          if (req == 0xFE) { static const uint8_t z = 0; ep0_start(&z, 1, wLen); }
          else { bot_state = BOT_IDLE; ep0_start(0, 0, 0); }
        }
      }
      ep_set_rx(0, STAT_VALID);
    }
    if (r & EP_CTR_TX) {
      ep_clr_tx(0);
      if (pend_addr) { USBD_DEVADDR = 0x80u | pend_addr; pend_addr = 0; }
      else if (ep0_rem > 0) ep0_send();
    }
  } else if (ep == 1) {
    if (USBD_EP(1) & EP_CTR_TX) {
      ep_clr_tx(1);
      if (bot_state == BOT_DATA_IN) {
        if (xfer_blks == 0) {
          send_csw(csw_status);
        } else {
          if (blk_off >= 512) {
            xfer_lba++; xfer_blks--;
            if (xfer_blks == 0) { send_csw(0); return; }
            disk_read_512(xfer_lba, blk_buf);
            blk_off = 0;
          }
          pma_wr(EP1_TX_ADDR, blk_buf + blk_off, 64);
          *pma_w(1 * 8 + 2) = 64;
          blk_off += 64;
          ep_set_tx(1, STAT_VALID);
        }
      } else if (bot_state == BOT_CSW) {
        bot_state = BOT_IDLE;
      }
    }
  } else if (ep == 2) {
    if (USBD_EP(2) & EP_CTR_RX) {
      uint16_t len = (uint16_t)(*pma_w(2 * 8 + 6) & 0x03FFu);
      ep_clr_rx(2);
      uint8_t tmp[64];
      if (len > 64) len = 64;
      pma_rd(EP2_RX_ADDR, tmp, len);
      if (bot_state == BOT_IDLE && len == 31) {
        handle_cbw(tmp);
      } else if (bot_state == BOT_DATA_OUT) {
        blk_off += len;
        if (blk_off >= 512) {
          xfer_lba++; xfer_blks--; blk_off = 0;
          if (xfer_blks == 0) send_csw(0);
        }
      }
      ep_set_rx(2, STAT_VALID);
    }
  }
}

void usb_msc_run_udisk(void) {
  /* Force clean 80ms SE0 disconnect so Windows drops CDC (COM30) and mounts FAT16 U-Disk! */
  CRM_APB2EN |= (1u << 2);
  USBD_CFG |= (1u << 15);
  gpio_cfg(GPIOA, 11, GPIO_OUT_PP10);
  gpio_cfg(GPIOA, 12, GPIO_OUT_PP10);
  GPIOA->CLR = (1u << 11) | (1u << 12);
  for (volatile uint32_t i = 0; i < 2400000u; i++) { REG32(0x40003000) = 0xAAAA; }
  gpio_cfg(GPIOA, 11, 0x4u);
  gpio_cfg(GPIOA, 12, 0x4u);

  CRM_MISC1 = (CRM_MISC1 & ~(1u << 24)) | (1u << 25);
  CRM_MISC2 |= (1u << 8);
  CRM_APB1EN |= (1u << 23);
  USBD_CTRL = 0x0003;
  for (volatile uint32_t i = 0; i < 120000u; i++) {}
  USBD_CTRL = 0x0001;
  for (volatile uint32_t i = 0; i < 120000u; i++) {}
  USBD_CTRL = 0x0000;
  USBD_INTSTS = 0;
  USBD_CFG &= ~(1u << 15);

  /* Wait until BACK (PC0) and PWR (PA0) are released, then run until either is pressed */
  while ((GPIOA->IDT & 1u) || (GPIOC->IDT & 1u)) { REG32(0x40003000) = 0xAAAA; msc_poll(); }
  uint32_t hold = 0;
  while (1) {
    REG32(0x40003000) = 0xAAAA;
    msc_poll();
    if ((GPIOA->IDT & 1u) || (GPIOC->IDT & 1u)) {
      if (++hold > 60000u) break;
    } else {
      hold = 0;
    }
  }
  /* Disconnect MSC cleanly before returning to OpenND1 CDC */
  USBD_CFG |= (1u << 15);
}
