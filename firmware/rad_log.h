#ifndef RAD_LOG_H
#define RAD_LOG_H
#include <stdint.h>

#define RAD_LOG_CAP   1440u    /* Recent 1440 x 30s = 12 hours cached in SRAM for instant UI chart */

/* 6 MB External SPI NOR Flash Ring Buffer (0x000000..0x5FFFFF):
 *   1536 sectors x 4 KB = 393,216 records x 30s = 136.5 DAYS continuous power-off-safe logging!
 *   Leaves 0x600000..0x7FFFFF (top 2 MB) untouched. */
#define FLOG_BASE     0x000000u
#define FLOG_SECTORS  1536u
#define FLOG_PER_SEC  256u     /* 4096 / 16 */
#define FLOG_SLOTS    (FLOG_SECTORS * FLOG_PER_SEC) /* 393,216 */
#define FLOG_MAGIC    0x4E44u  /* "ND" */

typedef struct {
  uint32_t rtc_sec;
  uint16_t usvh_x100;
  uint16_t cpm;
  uint16_t bat_mv;
  int8_t   temp_c;
  uint8_t  rh_pct;
} rad_log_rec_t;

typedef struct {
  uint16_t magic;      /* 0x4E44 */
  uint32_t seq;        /* monotonic 1..0xFFFFFFFE */
  uint32_t rtc_sec;    /* RTC seconds */
  uint16_t usvh_x100;  /* uSv/h * 100 */
  uint16_t cpm;        /* CPM */
  uint8_t  bat_cv;     /* (bat_mv/10) - 250 -> 2.50V..5.05V */
  uint8_t  chk;        /* XOR of bytes 0..14 ^ 0x5A */
} __attribute__((packed)) flog_rec_t; /* 16 bytes exact */

extern rad_log_rec_t g_rad_log[RAD_LOG_CAP];
extern uint16_t      g_rad_log_head;
extern uint16_t      g_rad_log_count;
extern rad_log_rec_t g_rad_live_rec;

extern uint32_t      g_flog_count;
uint8_t flog_read_chrono(uint32_t idx, rad_log_rec_t *out);

#endif
