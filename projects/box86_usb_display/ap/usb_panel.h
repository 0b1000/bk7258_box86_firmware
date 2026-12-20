#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <common/bk_err.h>

#define USB_PANEL_WIDTH      480U
#define USB_PANEL_HEIGHT     480U
#define USB_PANEL_FRAME_SIZE (USB_PANEL_WIDTH * USB_PANEL_HEIGHT * 2U)

/* Initialize after the media service and PSRAM are ready. */
bk_err_t usb_panel_init(void);
void usb_panel_refresh(void);

/* Called by the USB event handler. Reset also invalidates queued host frames. */
void usb_panel_set_link_active(bool active);
void usb_panel_reset_link(void);

/* These functions can run in USB interrupt context after initialization.
 * Each acquisition must end with either a full RGB565 frame submission
 * or a release. Frame storage belongs to the panel again after either call.
 */
uint8_t *usb_panel_acquire(void);
void usb_panel_submit(uint8_t *pixels);
void usb_panel_release(uint8_t *pixels);
