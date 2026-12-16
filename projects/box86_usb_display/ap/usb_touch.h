#pragma once

#include <common/bk_err.h>

#define USB_TOUCH_INTERFACE 1
#define USB_TOUCH_EP 0x83
#define USB_TOUCH_REPORT_SIZE 8
#define USB_TOUCH_DESCRIPTOR_SIZE 71

bk_err_t usb_touch_init(void);
void usb_touch_register(void);
