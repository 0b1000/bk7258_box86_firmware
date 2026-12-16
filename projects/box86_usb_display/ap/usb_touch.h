#pragma once

#include <common/bk_err.h>
#include <driver/tp_types.h>

#define USB_TOUCH_INTERFACE 1
#define USB_TOUCH_EP 0x83
#define USB_TOUCH_MAX_CONTACTS 5
#define USB_TOUCH_CONTACT_BYTES 6
#define USB_TOUCH_REPORT_SIZE (1 + USB_TOUCH_CONTACT_BYTES * USB_TOUCH_MAX_CONTACTS + 3)
#define USB_TOUCH_DESCRIPTOR_SIZE 342

bk_err_t usb_touch_init(void);
void usb_touch_register(void);
void usb_touch_submit(const tp_data_t *points, size_t count);
