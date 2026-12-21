/* SPDX-License-Identifier: Apache-2.0 */

#include "usb_display.h"

#include <stddef.h>
#include <string.h>
#include <components/cherryusb/usbd_core.h>
#include <components/cherryusb/usb_hid.h>
#include <components/usb.h>

#include "usb_audio.h"
#include "usb_camera.h"
#include "usb_dma.h"
#include "usb_panel.h"
#include "usb_touch.h"

#define DISPLAY_VID 0x303a
#define DISPLAY_PID 0x2986
#define DISPLAY_IN_EP 0x81
#define DISPLAY_OUT_EP 0x02
#define DISPLAY_FS_MPS 64
#define DISPLAY_HS_MPS 512
#define DISPLAY_BASE_INTERFACE_COUNT USB_CAMERA_CONTROL_INTERFACE
#define DISPLAY_INTERFACE_COUNT (USB_CAMERA_STREAM_INTERFACE + 1)
#define DISPLAY_BASE_CONFIG_SIZE (USB_SIZEOF_CONFIG_DESC + 2 * USB_SIZEOF_INTERFACE_DESC + \
                                  3 * USB_SIZEOF_ENDPOINT_DESC + 9 + USB_AUDIO_DESCRIPTOR_SIZE)
#define DISPLAY_CONFIG_SIZE (DISPLAY_BASE_CONFIG_SIZE + USB_CAMERA_DESCRIPTOR_SIZE)
#define DISPLAY_ENDPOINT_MPS_OFFSET 4
#define DISPLAY_CONFIG_IN_OFFSET (USB_SIZEOF_CONFIG_DESC + USB_SIZEOF_INTERFACE_DESC)
#define DISPLAY_CONFIG_OUT_OFFSET (DISPLAY_CONFIG_IN_OFFSET + USB_SIZEOF_ENDPOINT_DESC)
#define DISPLAY_HEADER_SIZE 16
#define DISPLAY_TYPE_RGB565 0
#define DISPLAY_RX_CHUNK_SIZE 4096
#define DISPLAY_MANUFACTURER "CherryUSB"
/* 451 KiB holds one 480x480 RGB565 frame and its 16-byte header. */
#define DISPLAY_PRODUCT "cherryusb_R480x480_Ergb16_Fps30_Bl451"
#define DISPLAY_SERIAL "BOX86USB"
#define DISPLAY_AUDIO_NAME "Box86 Speaker"
#define DISPLAY_MIC_NAME "Box86 Microphone"
#define DISPLAY_CAMERA_NAME "Box86 Camera"

/* The SDK's single-bus CherryUSB core does not expose negotiated speed. */
#define MUSB_POWER_OFFSET 0x01
#define MUSB_POWER_HSMODE (1u << 4)
#define MUSB_INTRTX_OFFSET 0x02
#define MUSB_INTRTXE_OFFSET 0x06
#define MUSB_FRAME_OFFSET 0x0c
#define MUSB_FRAME_MASK 0x07ffU
#define MUSB_INDEX_OFFSET 0x0e
#define MUSB_TXCSR_OFFSET 0x12
#define MUSB_TXCSR_FLUSH (1U << 3)
#define MUSB_TXCSR_CLEAR_TOGGLE (1U << 6)

#define DISPLAY_CONFIG_BODY(mps) \
    USB_INTERFACE_DESCRIPTOR_INIT(0, 0, 2, 0xff, 0, 0, USB_STRING_PRODUCT_INDEX), \
    USB_ENDPOINT_DESCRIPTOR_INIT(DISPLAY_IN_EP, USB_ENDPOINT_TYPE_BULK, mps, 0), \
    USB_ENDPOINT_DESCRIPTOR_INIT(DISPLAY_OUT_EP, USB_ENDPOINT_TYPE_BULK, mps, 0), \
    USB_INTERFACE_DESCRIPTOR_INIT(USB_TOUCH_INTERFACE, 0, 1, 3, 0, 0, 0), \
    9, HID_DESCRIPTOR_TYPE_HID, WBVAL(0x0111), 0, 1, \
    HID_DESCRIPTOR_TYPE_HID_REPORT, WBVAL(USB_TOUCH_DESCRIPTOR_SIZE), \
    USB_ENDPOINT_DESCRIPTOR_INIT(USB_TOUCH_EP, USB_ENDPOINT_TYPE_INTERRUPT, USB_TOUCH_REPORT_SIZE, \
                                 (mps) == DISPLAY_HS_MPS ? 6 : 4), \
    USB_AUDIO_DESCRIPTORS((mps) == DISPLAY_HS_MPS ? 4 : 1), \
    USB_CAMERA_DESCRIPTORS((mps) == DISPLAY_HS_MPS ? 2 : 1)

static struct usb_display_descriptors {
    uint8_t device[USB_SIZEOF_DEVICE_DESC];
    uint8_t qualifier[USB_SIZEOF_DEVICE_QUALIFIER_DESC];
    uint8_t other_speed_config[DISPLAY_CONFIG_SIZE];
    uint8_t config[DISPLAY_CONFIG_SIZE];
    uint8_t language[4];
    uint8_t manufacturer[2 * sizeof(DISPLAY_MANUFACTURER)];
    uint8_t product[2 * sizeof(DISPLAY_PRODUCT)];
    uint8_t serial[2 * sizeof(DISPLAY_SERIAL)];
    uint8_t audio[2 * sizeof(DISPLAY_AUDIO_NAME)];
    uint8_t mic[2 * sizeof(DISPLAY_MIC_NAME)];
    uint8_t camera[2 * sizeof(DISPLAY_CAMERA_NAME)];
    uint8_t end;
} s_descriptors = {
    .device = {USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0xef, 2, 1, DISPLAY_VID, DISPLAY_PID, 0x0107, 1)},
    .qualifier = {USB_SIZEOF_DEVICE_QUALIFIER_DESC, USB_DESCRIPTOR_TYPE_DEVICE_QUALIFIER,
                  WBVAL(USB_2_0), 0xef, 2, 1, USB_CTRL_EP_MPS, 1, 0},
    /* The legacy core scans endpoint descriptors through the end of the list.
     * Place the other-speed endpoints first so the active config takes precedence. */
    .other_speed_config = {USB_SIZEOF_CONFIG_DESC, USB_DESCRIPTOR_TYPE_OTHER_SPEED,
                           WBVAL(DISPLAY_CONFIG_SIZE), DISPLAY_INTERFACE_COUNT, 1, 0,
                           USB_CONFIG_BUS_POWERED, USB_CONFIG_POWER_MA(100),
                           DISPLAY_CONFIG_BODY(DISPLAY_HS_MPS)},
    .config = {USB_CONFIG_DESCRIPTOR_INIT(DISPLAY_CONFIG_SIZE, DISPLAY_INTERFACE_COUNT, 1,
                                          USB_CONFIG_BUS_POWERED, 100),
               DISPLAY_CONFIG_BODY(DISPLAY_FS_MPS)},
    .language = {USB_LANGID_INIT(0x0409)},
};

static uint8_t *s_active_config = s_descriptors.config;

/* Always request a multiple of both packet sizes. The MUSB driver completes
 * the read early when the transfer ends in a short packet or ZLP. */
static uint8_t s_rx_chunk[DISPLAY_RX_CHUNK_SIZE] __attribute__((aligned(4)));
static uint8_t *s_pixels;
static uint32_t s_pixels_received;
static bool s_drop_frame;
static bool s_direct_rx;
static bool s_configured;
static uint16_t s_open_iso_endpoints;

/* The SDK keeps FIFO space allocated after a SET_INTERFACE closes an endpoint. */
int __real_usbd_ep_open(const struct usbd_endpoint_cfg *cfg);
int __wrap_usbd_ep_open(const struct usbd_endpoint_cfg *cfg)
{
    if (cfg->ep_type != USB_ENDPOINT_TYPE_ISOCHRONOUS) {
        return __real_usbd_ep_open(cfg);
    }
    unsigned int mask = 1U << (cfg->ep_addr & 0x0f);
    if (s_open_iso_endpoints & mask) {
        return 0;
    }
    int ret = __real_usbd_ep_open(cfg);
    if (ret == 0) {
        s_open_iso_endpoints |= mask;
    }
    return ret;
}

int __real_usbd_ep_close(uint8_t ep);
int __wrap_usbd_ep_close(uint8_t ep)
{
    if (ep != USB_MIC_IN_EP && ep != USB_CAMERA_EP) {
        return __real_usbd_ep_close(ep);
    }
    uint8_t index = ep & 0x0f;
    uint16_t mask = 1U << index;
    if (s_open_iso_endpoints & mask) {
        /* The host can stop polling with a packet still in the TX FIFO. */
        volatile uint16_t *tx_enable = (volatile uint16_t *)(SOC_USB_REG_BASE + MUSB_INTRTXE_OFFSET);
        volatile uint16_t *tx_status = (volatile uint16_t *)(SOC_USB_REG_BASE + MUSB_INTRTX_OFFSET);
        volatile uint8_t *index_reg = (volatile uint8_t *)(SOC_USB_REG_BASE + MUSB_INDEX_OFFSET);
        volatile uint8_t *tx_csr = (volatile uint8_t *)(SOC_USB_REG_BASE + MUSB_TXCSR_OFFSET);
        uint8_t previous_index = *index_reg;
        *tx_enable &= ~mask;
        *index_reg = index;
        *tx_csr = MUSB_TXCSR_FLUSH | MUSB_TXCSR_CLEAR_TOGGLE;
        *index_reg = previous_index;
        *tx_status = mask;
    }
    return 0;
}

static void usb_display_write_string(uint8_t *desc, size_t size, const char *string)
{
    desc[0] = size;
    desc[1] = USB_DESCRIPTOR_TYPE_STRING;
    for (size_t i = 0; i < (size - 2) / 2; ++i) {
        desc[2 + 2 * i] = (uint8_t)string[i];
        desc[3 + 2 * i] = 0;
    }
}

static void usb_display_omit_camera(void)
{
    /* The SDK walks one contiguous descriptor list up to a zero bLength. */
    uint8_t *descriptors = (uint8_t *)&s_descriptors;
    uint8_t *other_speed = descriptors + offsetof(struct usb_display_descriptors, other_speed_config);
    s_active_config = other_speed + DISPLAY_BASE_CONFIG_SIZE;
    memmove(s_active_config, s_descriptors.config, DISPLAY_BASE_CONFIG_SIZE);

    uint8_t *strings = s_active_config + DISPLAY_BASE_CONFIG_SIZE;
    const size_t string_length = offsetof(struct usb_display_descriptors, camera) -
                                 offsetof(struct usb_display_descriptors, language);
    memmove(strings, descriptors + offsetof(struct usb_display_descriptors, language), string_length);
    strings[string_length] = 0;

    other_speed[2] = s_active_config[2] = (uint8_t)DISPLAY_BASE_CONFIG_SIZE;
    other_speed[3] = s_active_config[3] = (uint8_t)(DISPLAY_BASE_CONFIG_SIZE >> 8);
    other_speed[4] = s_active_config[4] = DISPLAY_BASE_INTERFACE_COUNT;
}

static void usb_display_set_mps(uint8_t *config, uint16_t mps)
{
    config[DISPLAY_CONFIG_IN_OFFSET + DISPLAY_ENDPOINT_MPS_OFFSET] = (uint8_t)mps;
    config[DISPLAY_CONFIG_IN_OFFSET + DISPLAY_ENDPOINT_MPS_OFFSET + 1] = (uint8_t)(mps >> 8);
    config[DISPLAY_CONFIG_OUT_OFFSET + DISPLAY_ENDPOINT_MPS_OFFSET] = (uint8_t)mps;
    config[DISPLAY_CONFIG_OUT_OFFSET + DISPLAY_ENDPOINT_MPS_OFFSET + 1] = (uint8_t)(mps >> 8);
    unsigned int audio_end = DISPLAY_BASE_CONFIG_SIZE;
    config[audio_end - USB_AUDIO_DESCRIPTOR_SIZE - 1] = mps == DISPLAY_HS_MPS ? 6 : 4;
    unsigned int speaker_end = audio_end - USB_MIC_DESCRIPTOR_SIZE;
    config[audio_end - AUDIO_SIZEOF_CS_EP_GENERAL_DESC - 3] = mps == DISPLAY_HS_MPS ? 4 : 1;
    config[speaker_end - 9] = mps == DISPLAY_HS_MPS ? 4 : 1;
    config[speaker_end - AUDIO_V2_AS_DESCRIPTOR_INIT_LEN - 1] = mps == DISPLAY_HS_MPS ? 7 : 8;
    size_t length = (size_t)config[2] | (size_t)config[3] << 8;
    if (length == DISPLAY_CONFIG_SIZE) {
        config[DISPLAY_CONFIG_SIZE - 1] = mps == DISPLAY_HS_MPS ? 2 : 1;
    }
}

static void usb_display_reset_frame(void)
{
    if (s_pixels != NULL) {
        usb_panel_release(s_pixels);
    }
    s_pixels = NULL;
    s_pixels_received = 0;
    s_drop_frame = false;
    s_direct_rx = false;
}

static uint16_t usb_display_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | (uint16_t)p[1] << 8;
}

static bool usb_display_valid_header(const uint8_t *data)
{
    /* The final little-endian word contains a 10-bit frame ID and 22-bit payload size. */
    uint32_t payload_size = ((uint32_t)data[13] >> 2) |
                            ((uint32_t)data[14] << 6) |
                            ((uint32_t)data[15] << 14);

    return data[2] == DISPLAY_TYPE_RGB565 &&
           usb_display_le16(data + 4) == 0 && usb_display_le16(data + 6) == 0 &&
           usb_display_le16(data + 8) == USB_PANEL_WIDTH &&
           usb_display_le16(data + 10) == USB_PANEL_HEIGHT &&
           payload_size == USB_PANEL_FRAME_SIZE;
}

static void usb_display_receive_chunk(const uint8_t *data, uint32_t length, bool transfer_end)
{
    if (!s_drop_frame && s_pixels == NULL) {
        if (length >= DISPLAY_HEADER_SIZE && usb_display_valid_header(data)) {
            s_pixels = usb_panel_acquire();
            data += DISPLAY_HEADER_SIZE;
            length -= DISPLAY_HEADER_SIZE;
        }
        s_drop_frame = s_pixels == NULL;
    }

    if (!s_drop_frame) {
        if (length <= USB_PANEL_FRAME_SIZE - s_pixels_received) {
            memcpy(s_pixels + s_pixels_received, data, length);
            s_pixels_received += length;
        } else {
            usb_display_reset_frame();
            s_drop_frame = true;
        }
    }

    if (transfer_end) {
        if (s_pixels != NULL && s_pixels_received == USB_PANEL_FRAME_SIZE) {
            usb_panel_submit(s_pixels);
            s_pixels = NULL;
        }
        usb_display_reset_frame();
    }
}

static void usb_display_bulk_out(uint8_t ep, uint32_t nbytes)
{
    if (!s_configured) {
        return;
    }

    if (s_direct_rx) {
        s_pixels_received += nbytes;
        if (s_pixels != NULL && s_pixels_received == USB_PANEL_FRAME_SIZE) {
            usb_panel_submit(s_pixels);
            s_pixels = NULL;
        }
        usb_display_reset_frame();
        usbd_ep_start_read(ep, s_rx_chunk, sizeof(s_rx_chunk));
        return;
    }

    bool transfer_end = nbytes < sizeof(s_rx_chunk);
    usb_display_receive_chunk(s_rx_chunk, nbytes, transfer_end);
    if (!transfer_end && !s_drop_frame && s_pixels != NULL &&
        s_pixels_received < USB_PANEL_FRAME_SIZE &&
        (((uintptr_t)(s_pixels + s_pixels_received)) & 3U) == 0U) {
        s_direct_rx = true;
        usbd_ep_start_read(ep, s_pixels + s_pixels_received,
                           USB_PANEL_FRAME_SIZE - s_pixels_received);
        return;
    }
    usbd_ep_start_read(ep, s_rx_chunk, sizeof(s_rx_chunk));
}

uint16_t usb_display_bus_frame(void)
{
    return *(volatile const uint16_t *)(SOC_USB_REG_BASE + MUSB_FRAME_OFFSET) & MUSB_FRAME_MASK;
}

static void usb_display_event(uint8_t event, void *arg)
{
    switch (event) {
    case USBD_EVENT_RESET: {
        usb_dma_abort();
        usb_panel_reset_link();
        s_open_iso_endpoints = 0;
        uint8_t power = *(volatile const uint8_t *)(SOC_USB_REG_BASE + MUSB_POWER_OFFSET);
        bool high_speed = (power & MUSB_POWER_HSMODE) != 0;
        uint16_t active_mps = high_speed ? DISPLAY_HS_MPS : DISPLAY_FS_MPS;
        usb_dma_set_mps(active_mps);
        usb_display_set_mps(s_active_config, active_mps);
        usb_display_set_mps(s_descriptors.other_speed_config, high_speed ? DISPLAY_FS_MPS : DISPLAY_HS_MPS);
        s_configured = false;
        usb_display_reset_frame();
        break;
    }
    case USBD_EVENT_DISCONNECTED:
        usb_dma_abort();
        usb_panel_reset_link();
        s_configured = false;
        usb_display_reset_frame();
        break;
    case USBD_EVENT_SUSPEND:
        usb_dma_abort();
        usb_panel_set_link_active(false);
        break;
    case USBD_EVENT_RESUME:
        usb_panel_set_link_active(s_configured);
        break;
    case USBD_EVENT_SET_INTERFACE:
        if (arg == NULL || !s_configured ||
            ((const struct usb_interface_descriptor *)arg)->bInterfaceNumber != 0) {
            break;
        }
        /* Reopening the only alternate setting also flushes the endpoint FIFO. */
        /* fall through */
    case USBD_EVENT_CONFIGURED:
        usb_dma_abort();
        usb_display_reset_frame();
        s_configured = usbd_ep_start_read(DISPLAY_OUT_EP, s_rx_chunk, sizeof(s_rx_chunk)) == 0;
        usb_panel_set_link_active(s_configured);
        break;
    default:
        break;
    }
}

static struct usbd_interface s_display_interface = {
    .class_endpoint_handler = usb_mic_ep_control,
    .notify_handler = usb_display_event,
};

static struct usbd_endpoint s_display_out = {
    .ep_addr = DISPLAY_OUT_EP,
    .ep_cb = usb_display_bulk_out,
};

bk_err_t usb_display_init(void)
{
    static bool registered;

    if (!registered) {
        bool has_camera = usb_camera_available();
        usb_display_write_string(s_descriptors.manufacturer, sizeof(s_descriptors.manufacturer), DISPLAY_MANUFACTURER);
        usb_display_write_string(s_descriptors.product, sizeof(s_descriptors.product), DISPLAY_PRODUCT);
        usb_display_write_string(s_descriptors.serial, sizeof(s_descriptors.serial), DISPLAY_SERIAL);
        usb_display_write_string(s_descriptors.audio, sizeof(s_descriptors.audio), DISPLAY_AUDIO_NAME);
        usb_display_write_string(s_descriptors.mic, sizeof(s_descriptors.mic), DISPLAY_MIC_NAME);
        if (has_camera) {
            usb_display_write_string(s_descriptors.camera, sizeof(s_descriptors.camera), DISPLAY_CAMERA_NAME);
        } else {
            usb_display_omit_camera();
        }
        usbd_desc_register((const uint8_t *)&s_descriptors);
        usbd_add_interface(&s_display_interface);
        usbd_add_endpoint(&s_display_out);
        usb_touch_register();
        usb_audio_register();
        if (has_camera) {
            usb_camera_register();
        }
        registered = true;
    }

    bk_err_t ret = bk_usb_open(USB_DEVICE_MODE);
    if (ret == BK_OK) {
        ret = usb_dma_init(usb_display_bulk_out);
    }
    return ret;
}
