#include "usb_touch.h"

#include <string.h>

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
#define TOUCH_QUEUE_DEPTH 16
#define TOUCH_TIP_SWITCH 0x01
#define TOUCH_CONFIDENCE 0x02

/* Each Finger collection contributes status, ID and one X/Y pair. HID Push
 * and Pop keep the coordinate unit and range local to each pair. */
#define TOUCH_CONTACT_DESCRIPTOR \
    0x09, 0x22, 0xa1, 0x02, \
    0x09, 0x42, 0x09, 0x47, \
    0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02, \
    0x75, 0x06, 0x95, 0x01, 0x81, 0x03, \
    0x09, 0x51, 0x25, 0x0e, 0x75, 0x08, 0x81, 0x02, \
    0xa4, 0x05, 0x01, 0x09, 0x30, 0x09, 0x31, \
    0x26, 0xff, 0x7f, 0x35, 0x00, 0x46, 0xd0, 0x02, \
    0x55, 0x0e, 0x65, 0x11, 0x75, 0x10, 0x95, 0x02, 0x81, 0x02, \
    0xb4, 0xc0

static const uint8_t s_touch_descriptor[] = {
    0x05, 0x0d, 0x09, 0x04, 0xa1, 0x01, 0x85, TOUCH_REPORT_ID,
    TOUCH_CONTACT_DESCRIPTOR,
    TOUCH_CONTACT_DESCRIPTOR,
    TOUCH_CONTACT_DESCRIPTOR,
    TOUCH_CONTACT_DESCRIPTOR,
    TOUCH_CONTACT_DESCRIPTOR,
    0x09, 0x56,       // Scan Time in 100 us units
    0x15, 0x00, 0x27, 0xff, 0xff, 0x00, 0x00,
    0x55, 0x0c, 0x66, 0x01, 0x10, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02,
    0x55, 0x00, 0x65, 0x00,
    0x09, 0x54,       // Contact Count
    0x25, USB_TOUCH_MAX_CONTACTS, 0x75, 0x08, 0x81, 0x02,
    0x85, TOUCH_MAX_CONTACTS_ID,
    0x09, 0x55,       // Contact Count Maximum
    0xb1, 0x02,
    0xc0,
};

_Static_assert(sizeof(s_touch_descriptor) == USB_TOUCH_DESCRIPTOR_SIZE,
               "HID report descriptor length must match the configuration");

struct touch_contact {
    uint16_t x;
    uint16_t y;
    uint8_t id;
};

struct touch_frame {
    struct touch_contact contacts[USB_TOUCH_MAX_CONTACTS];
    uint16_t scan_time;
    uint8_t count;
};

static beken_queue_t s_touch_queue;
static volatile unsigned int s_connection;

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
        (*data)[1] = USB_TOUCH_MAX_CONTACTS;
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
        ++s_connection;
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

void usb_touch_submit(const tp_data_t *points, size_t count)
{
    struct touch_frame frame = { .scan_time = (uint16_t)(rtos_get_time() * 10U) };
    for (size_t i = 0; i < count && frame.count < USB_TOUCH_MAX_CONTACTS; ++i) {
        if (points[i].event == TP_EVENT_TYPE_DOWN || points[i].event == TP_EVENT_TYPE_MOVE) {
            frame.contacts[frame.count++] = (struct touch_contact) {
                .x = points[i].x_coordinate,
                .y = points[i].y_coordinate,
                .id = points[i].track_id,
            };
        }
    }
    if (rtos_push_to_queue(&s_touch_queue, &frame, BEKEN_NO_WAIT) != BK_OK) {
        /* Keep the newest state, including releases, if the host stops polling. */
        struct touch_frame discarded;
        rtos_pop_from_queue(&s_touch_queue, &discarded, BEKEN_NO_WAIT);
        rtos_push_to_queue(&s_touch_queue, &frame, BEKEN_NO_WAIT);
    }
}

static bool has_contact(const struct touch_frame *frame, uint8_t id)
{
    for (unsigned int i = 0; i < frame->count; ++i) {
        if (frame->contacts[i].id == id) {
            return true;
        }
    }
    return false;
}

static void encode_contact(unsigned int slot, const struct touch_contact *contact, bool tip)
{
    uint8_t *data = &s_report[1 + slot * USB_TOUCH_CONTACT_BYTES];
    uint16_t x = (uint32_t)contact->x * TOUCH_COORD_MAX / (USB_PANEL_WIDTH - 1);
    uint16_t y = (uint32_t)contact->y * TOUCH_COORD_MAX / (USB_PANEL_HEIGHT - 1);
    data[0] = TOUCH_CONFIDENCE | (tip ? TOUCH_TIP_SWITCH : 0);
    data[1] = contact->id;
    data[2] = x;
    data[3] = x >> 8;
    data[4] = y;
    data[5] = y >> 8;
}

static bool send_frame(const struct touch_frame *frame, struct touch_frame *host)
{
    struct touch_frame sent = {0};
    unsigned int slot = 0;
    memset(s_report, 0, sizeof(s_report));
    s_report[0] = TOUCH_REPORT_ID;

    for (unsigned int i = 0; i < host->count; ++i) {
        const struct touch_contact *contact = &host->contacts[i];
        if (!has_contact(frame, contact->id)) {
            encode_contact(slot++, contact, false);
        }
    }

    /* Keep previously reported contacts in this frame. When releases and
     * new touches exceed five slots, the next report carries the rest. */
    for (unsigned int i = 0; i < frame->count; ++i) {
        const struct touch_contact *contact = &frame->contacts[i];
        if (has_contact(host, contact->id)) {
            encode_contact(slot++, contact, true);
            sent.contacts[sent.count++] = *contact;
        }
    }
    for (unsigned int i = 0; i < frame->count && slot < USB_TOUCH_MAX_CONTACTS; ++i) {
        const struct touch_contact *contact = &frame->contacts[i];
        if (!has_contact(host, contact->id)) {
            encode_contact(slot++, contact, true);
            sent.contacts[sent.count++] = *contact;
        }
    }
    if (slot == 0) {
        return true;
    }
    s_report[USB_TOUCH_REPORT_SIZE - 3] = frame->scan_time;
    s_report[USB_TOUCH_REPORT_SIZE - 2] = frame->scan_time >> 8;
    s_report[USB_TOUCH_REPORT_SIZE - 1] = slot;
    if (usbd_ep_start_write(USB_TOUCH_EP, s_report, sizeof(s_report)) != 0) {
        return false;
    }
    s_busy = true;
    *host = sent;
    return sent.count == frame->count;
}

static void touch_worker(beken_thread_arg_t arg)
{
    (void)arg;
    struct touch_frame frame;
    struct touch_frame host = {0};
    unsigned int connection = s_connection;
    bool pending = false;

    for (;;) {
        if (!pending) {
            pending = rtos_pop_from_queue(&s_touch_queue, &frame, BEKEN_NO_WAIT) == BK_OK;
        }
        uint32_t flags = rtos_disable_int();
        if (connection != s_connection || !s_configured) {
            connection = s_connection;
            host.count = 0;
            pending = false;
        } else if (usb_osd_is_open()) {
            frame.count = 0;
            frame.scan_time = (uint16_t)(rtos_get_time() * 10U);
            if (!s_busy) {
                send_frame(&frame, &host);
            }
            pending = false;
        } else if (pending && !s_busy) {
            pending = !send_frame(&frame, &host);
        }
        rtos_enable_int(flags);
        usb_audio_poll();
        rtos_delay_milliseconds((pending || s_busy) ? 4 : 8);
    }
}

bk_err_t usb_touch_init(void)
{
    BK_RETURN_ON_ERR(rtos_init_queue(&s_touch_queue, "touch_frames", sizeof(struct touch_frame), TOUCH_QUEUE_DEPTH));
    bk_err_t ret = drv_tp_open(USB_PANEL_WIDTH, USB_PANEL_HEIGHT, TP_MIRROR_NONE);
    if (ret != BK_OK) {
        rtos_deinit_queue(&s_touch_queue);
        return ret;
    }
    // The MUSB driver shares one endpoint index register with its AP core 0 ISR.
    ret = rtos_core0_create_thread(NULL, BEKEN_DEFAULT_WORKER_PRIORITY,
                                   "usb_touch", touch_worker, 2048, NULL);
    if (ret != BK_OK) {
        drv_tp_close();
        rtos_deinit_queue(&s_touch_queue);
    }
    return ret;
}
