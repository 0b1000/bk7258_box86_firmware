#pragma once

#include <common/bk_include.h>

/* Start the USB device after usb_panel_init() succeeds. */
bk_err_t usb_display_init(void);

/* Read the last USB SOF frame number after the controller is configured. */
uint16_t usb_display_bus_frame(void);
