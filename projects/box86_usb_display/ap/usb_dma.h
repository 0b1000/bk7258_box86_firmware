#pragma once

#include <stdint.h>
#include <common/bk_err.h>

/* Install the MUSB DMA Mode 0 wrapper for bulk OUT endpoint 0x02 after
 * bk_usb_open(USB_DEVICE_MODE) has registered the SDK's USBD_IRQHandler. */
bk_err_t usb_dma_init(void (*ep2_out_cb)(uint8_t ep, uint32_t nbytes));

/* Stop any in-flight DMA transfer on endpoint 0x02 (safe from USB ISR). */
void usb_dma_abort(void);

/* Update the negotiated max packet size for endpoint 0x02. */
void usb_dma_set_mps(uint16_t mps);
