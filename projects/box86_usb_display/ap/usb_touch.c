#include "usb_touch.h"

#include <components/cherryusb/usbd_core.h>
#include <components/cherryusb/usb_hid.h>
#include <driver/drv_tp.h>
#include <os/os.h>
#include "usb_osd.h"
#include "usb_audio.h"
#include "usb_panel.h"

#define TOUCH_REPORT_ID 1
#define TOUCH_MAX_CONTACTS_ID 2
#define TOUCH_COORD_MAX 32767U

static const uint8_t s_touch_descriptor[] = {
    0x05, 0x0d,       // Digitizers
    0x09, 0x04,       // Touch Screen
    0xa1, 0x01,       // Application
    0x85, TOUCH_REPORT_ID,
    0x09, 0x22,       // Finger
    0xa1, 0x02,       // Logical
    0x09, 0x42,       // Tip Switch
    0x15, 0x00, 0x25, 0x01,
    0x75, 0x01, 0x95, 0x01, 0x81, 0x02,
    0x75, 0x07, 0x81, 0x03,
    0x09, 0x51,       // Contact Identifier
    0x25, 0x01, 0x75, 0x08, 0x81, 0x02,
    0x05, 0x01,       // Generic Desktop
    0x09, 0x30, 0x09, 0x31,  // X, Y
    0x26, 0xff, 0x7f,
    0x75, 0x10, 0x95, 0x02, 0x81, 0x02,
    0xc0,
    0x05, 0x0d,
    0x09, 0x54,       // Contact Count
    0x25, 0x01, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02,
    0x85, TOUCH_MAX_CONTACTS_ID,
    0x09, 0x55,       // Contact Count Maximum
    0xb1, 0x02,
    0xc0,
};

_Static_assert(sizeof(s_touch_descriptor) == USB_TOUCH_DESCRIPTOR_SIZE,
               "HID report descriptor length must match the configuration");

static uint8_t s_report[USB_TOUCH_REPORT_SIZE] __attribute__((aligned(4)));
static uint8_t s_idle;
static volatile bool s_configured;
static volatile bool s_busy;

static int touch_control(struct usb_setup_packet *setup, uint8_t **data, uint32_t *len)
{
    switch (setup->bRequest) {
    case HID_REQUEST_GET_REPORT:
        if (setup->wValue != ((3U << 8) | TOUCH_MAX_CONTACTS_ID)) {
            return -1;
        }
        (*data)[0] = TOUCH_MAX_CONTACTS_ID;
        (*data)[1] = 1;
        *len = 2;
        return 0;
    case HID_REQUEST_GET_IDLE:
        (*data)[0] = s_idle;
        *len = 1;
        return 0;
    case HID_REQUEST_SET_IDLE:
        s_idle = HI_BYTE(setup->wValue);
        return 0;
    default:
        return -1;
    }
}

static void touch_event(uint8_t event, void *arg)
{
    (void)arg;
    switch (event) {
    case USBD_EVENT_RESET:
    case USBD_EVENT_DISCONNECTED:
        s_configured = false;
        s_busy = false;
        s_idle = 0;
        break;
    case USBD_EVENT_CONFIGURED:
        s_busy = false;
        s_configured = true;
        break;
    default:
        break;
    }
}

static void touch_complete(uint8_t ep, uint32_t length)
{
    (void)ep;
    (void)length;
    s_busy = false;
}

static struct usbd_interface s_touch_interface = {
    .class_interface_handler = touch_control,
    .notify_handler = touch_event,
    .hid_report_descriptor = s_touch_descriptor,
    .hid_report_descriptor_len = sizeof(s_touch_descriptor),
};

static struct usbd_endpoint s_touch_in = {
    .ep_addr = USB_TOUCH_EP,
    .ep_cb = touch_complete,
};

void usb_touch_register(void)
{
    usbd_add_interface(&s_touch_interface);
    usbd_add_endpoint(&s_touch_in);
}

static void touch_worker(beken_thread_arg_t arg)
{
    (void)arg;
    tp_point_infor_t point;
    bool pending = false;
    bool host_pressed = false;
    for (;;) {
        bool forward = usb_osd_enabled(USB_OSD_TOUCH) && !usb_osd_is_open();
        if (!pending) {
            pending = drv_tp_read(&point) == BK_OK;
        }
        uint32_t flags = rtos_disable_int();
        if (!s_configured) {
            host_pressed = false;
            pending = false;
        } else if (!forward) {
            pending = false;
            if (host_pressed && !s_busy) {
                s_report[1] = 0;
                s_busy = usbd_ep_start_write(USB_TOUCH_EP, s_report, sizeof(s_report)) == 0;
                host_pressed = !s_busy;
            }
        } else if (pending && !s_busy) {
            uint16_t x = (uint32_t)point.m_x * TOUCH_COORD_MAX / (USB_PANEL_WIDTH - 1);
            uint16_t y = (uint32_t)point.m_y * TOUCH_COORD_MAX / (USB_PANEL_HEIGHT - 1);
            s_report[0] = TOUCH_REPORT_ID;
            s_report[1] = point.m_state != 0;
            s_report[2] = 0;
            s_report[3] = x;
            s_report[4] = x >> 8;
            s_report[5] = y;
            s_report[6] = y >> 8;
            s_report[7] = 1;
            s_busy = usbd_ep_start_write(USB_TOUCH_EP, s_report, sizeof(s_report)) == 0;
            if (s_busy) {
                host_pressed = point.m_state != 0;
                pending = false;
            }
        }
        rtos_enable_int(flags);
        usb_audio_poll();
        rtos_delay_milliseconds(4);
    }
}

bk_err_t usb_touch_init(void)
{
    bk_err_t ret = drv_tp_open(USB_PANEL_WIDTH, USB_PANEL_HEIGHT, TP_MIRROR_NONE);
    if (ret != BK_OK) {
        return ret;
    }
    // The MUSB driver shares one endpoint index register with its AP core 0 ISR.
    ret = rtos_core0_create_thread(NULL, BEKEN_DEFAULT_WORKER_PRIORITY,
                                   "usb_touch", touch_worker, 2048, NULL);
    if (ret != BK_OK) {
        drv_tp_close();
    }
    return ret;
}
