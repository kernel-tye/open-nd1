#ifndef USB_MSC_H
#define USB_MSC_H
#include <stdint.h>

/* Enter dedicated USB Mass Storage (Virtual FAT16 U-Disk) mode exposing:
 *   - README.TXT  (device info & calibration)
 *   - RAD_LOG.CSV (all 1-minute radiation history records + live snapshot)
 * Caller MUST stop 380V HV (hv_stop_safe()) before calling.
 * Returns when user presses PC0 (Back key) or PA0 (Power key). */
void usb_msc_run_udisk(void);

#endif
