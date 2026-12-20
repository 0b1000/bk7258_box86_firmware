#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <driver/tp_types.h>

enum usb_osd_feature {
    USB_OSD_CAMERA,
    USB_OSD_MICROPHONE,
    USB_OSD_FEATURE_COUNT,
};

#define USB_OSD_MENU_OPEN (1U << USB_OSD_FEATURE_COUNT)
#define USB_OSD_WAITING_FOR_FRAME (1U << 4)

bk_err_t usb_osd_init(void);
bool usb_osd_enabled(enum usb_osd_feature feature);
bool usb_osd_is_open(void);
uint32_t usb_osd_state(void);
bool usb_osd_touch_frame(const tp_data_t *points, size_t count);
void usb_osd_draw(uint16_t *pixels, uint32_t state);
