#ifndef USB_CDC_H
#define USB_CDC_H

#include <stdint.h>

void usb_cdc_init(void);
void usb_cdc_poll(void);
uint8_t usb_cdc_configured(void);
void usb_cdc_write(const uint8_t *data, uint16_t len);
void usb_cdc_puts(const char *s);
int usb_cdc_getc(void); /* returns -1 if empty */

#endif
