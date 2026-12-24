#include "usb_gamepad.h"

#include <stdio.h>
#include <string.h>
#include <os/os.h>
#include <modules/pm.h>
#include <components/usb.h>
#include <components/cherryusb/usbh_core.h>
#include <components/cherryusb/usbh_hub.h>
#if CONFIG_USBH_MSC
#include <components/cherryusb/usbh_msc.h>
#endif
#include "usb_errno.h"

#define TAG "box86_gp"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

#define GP_VERBOSE_LOG            0
#define GP_TRIGGER_DIGITAL_THRESH 40 /* ~15% of 255 */
#define GP_TASK_PRIORITY          4
#define GP_TASK_STACK_BYTES       3072
#define GP_POLL_INTERVAL_MS       4
#define GP_OPEN_DELAY_MS          500

/* Forward declaration for Retro-Go input hook implemented in box86_input.c */
extern bool box86_input_submit_gamepad(const gamepad_state_t *state);

typedef struct {
    struct usbh_hubport *hport;
    uint8_t intf;
    gamepad_proto_t proto;
    usbh_pipe_t ep_in;
    usbh_pipe_t ep_out;
    uint8_t ep_in_mps;
    uint8_t ep_out_mps;
    uint8_t ep_in_addr;
    uint8_t ep_out_addr;
    struct usbh_urb in_urb;
    struct usbh_urb out_urb;
    bool active;
    bool in_inflight;
    bool init_sent;
    uint8_t in_buf[64] __attribute__((aligned(32)));
    uint8_t out_buf[32] __attribute__((aligned(32)));
    uint8_t isr_buf[64];
    volatile uint8_t isr_len;
    volatile int isr_result;
    volatile bool isr_done;
} gp_dev_t;

static gp_dev_t s_dev;
static gamepad_state_t s_state;
static beken_mutex_t s_dev_lock;
static beken_thread_t s_gp_thread;
static bool s_started;
static bool s_usb_opened;

/* Shared aligned buffer for EP0 control transfers (MS OS 1.0 handshake & HID report desc) */
static uint8_t s_ctrl_buf[256] __attribute__((aligned(32)));

static volatile uint8_t s_rumble_low;
static volatile uint8_t s_rumble_high;
static volatile uint16_t s_rumble_dur;
static volatile bool s_rumble_pending;
static uint32_t s_rumble_stop_ms;
static bool s_rumble_active;

static void gp_in_complete(void *arg, int nbytes)
{
    gp_dev_t *dev = (gp_dev_t *)arg;
    if (dev == NULL || !dev->active) {
        return;
    }
    if (nbytes > 0) {
        uint8_t copy = (nbytes > 64) ? 64 : (uint8_t)nbytes;
        memcpy(dev->isr_buf, dev->in_buf, copy);
        dev->isr_len = copy;
    } else {
        dev->isr_len = 0;
    }
    dev->isr_result = nbytes;
    dev->in_inflight = false;
    dev->isr_done = true;
}

static int gp_submit_in(gp_dev_t *dev)
{
    if (!dev->active || dev->ep_in == NULL || dev->in_inflight) {
        return 0;
    }
    uint32_t req_len = dev->ep_in_mps;
    if (req_len == 0 || req_len > sizeof(dev->in_buf)) {
        req_len = sizeof(dev->in_buf);
    }
    memset(&dev->in_urb, 0, sizeof(dev->in_urb));
    /* timeout=0 uses non-blocking callback; avoids [URB-TO] spam when controller is idle */
    usbh_int_urb_fill(&dev->in_urb, dev->ep_in, dev->in_buf, req_len, 0, gp_in_complete, dev);
    dev->in_inflight = true;
    int ret = usbh_submit_urb(&dev->in_urb);
    if (ret == -EBUSY || ret == 0) {
        return 0;
    }
    dev->in_inflight = false;
    LOGW("usbh_submit_urb(IN) failed: %d\r\n", ret);
    return ret;
}

static int gp_send_out(gp_dev_t *dev, const uint8_t *data, uint8_t len)
{
    if (!dev->active || dev->ep_out == NULL || len == 0 || len > sizeof(dev->out_buf)) {
        return -1;
    }
    memcpy(dev->out_buf, data, len);
    memset(&dev->out_urb, 0, sizeof(dev->out_urb));
    usbh_int_urb_fill(&dev->out_urb, dev->ep_out, dev->out_buf, len, 200, NULL, NULL);
    int ret = usbh_submit_urb(&dev->out_urb);
#if GP_VERBOSE_LOG
    LOGI("OUT ep=0x%02x len=%u ret=%d\r\n", dev->ep_out_addr, (unsigned)len, ret);
#endif
    return ret;
}

#if GP_VERBOSE_LOG
static void gp_dump_hex(const char *prefix, const uint8_t *buf, int len)
{
    if (len <= 0) {
        return;
    }
    for (int off = 0; off < len; off += 16) {
        char line[64];
        size_t pos = 0;
        for (int k = 0; k < 16 && (off + k) < len; k++) {
            pos += (size_t)snprintf(line + pos, sizeof(line) - pos, "%02x ", buf[off + k]);
        }
        LOGI("%s[%03d]: %s\r\n", prefix, off, line);
    }
}
#endif

static void gp_do_msos_and_strings(struct usbh_hubport *hport, uint8_t intf, bool is_xinput)
{
    if (hport == NULL || hport->ep0 == NULL) {
        return;
    }
    struct usb_setup_packet *setup = &hport->setup;

    /* 1. Standard String Descriptors 0/1/2/3 (mirrors Windows/Linux enumeration) */
    uint8_t str_ids[3] = {
        hport->device_desc.iManufacturer,
        hport->device_desc.iProduct,
        hport->device_desc.iSerialNumber,
    };

    memset(s_ctrl_buf, 0, 4);
    setup->bmRequestType = USB_REQUEST_DIR_IN | USB_REQUEST_STANDARD | USB_REQUEST_RECIPIENT_DEVICE;
    setup->bRequest = USB_REQUEST_GET_DESCRIPTOR;
    setup->wValue = (uint16_t)(USB_DESCRIPTOR_TYPE_STRING << 8);
    setup->wIndex = 0;
    setup->wLength = 4;
    int r = usbh_control_transfer(hport->ep0, setup, s_ctrl_buf);
    uint16_t lang = (r >= 4) ? (uint16_t)(s_ctrl_buf[2] | (s_ctrl_buf[3] << 8)) : 0x0409;

    for (int i = 0; i < 3; i++) {
        if (str_ids[i] == 0) {
            continue;
        }
        memset(s_ctrl_buf, 0, 128);
        setup->bmRequestType = USB_REQUEST_DIR_IN | USB_REQUEST_STANDARD | USB_REQUEST_RECIPIENT_DEVICE;
        setup->bRequest = USB_REQUEST_GET_DESCRIPTOR;
        setup->wValue = (uint16_t)((USB_DESCRIPTOR_TYPE_STRING << 8) | str_ids[i]);
        setup->wIndex = lang;
        setup->wLength = 128;
        (void)usbh_control_transfer(hport->ep0, setup, s_ctrl_buf);
    }

    /* 2. Microsoft OS 1.0 String Descriptor (index 0xEE -> "MSFT100" + bMS_VendorCode) */
    memset(s_ctrl_buf, 0, 18);
    setup->bmRequestType = USB_REQUEST_DIR_IN | USB_REQUEST_STANDARD | USB_REQUEST_RECIPIENT_DEVICE;
    setup->bRequest = USB_REQUEST_GET_DESCRIPTOR;
    setup->wValue = (uint16_t)((USB_DESCRIPTOR_TYPE_STRING << 8) | 0xEE);
    setup->wIndex = 0x0000;
    setup->wLength = 18;
    r = usbh_control_transfer(hport->ep0, setup, s_ctrl_buf);
    if (r >= 18) {
#if GP_VERBOSE_LOG
        gp_dump_hex("  MS0xEE", s_ctrl_buf, r);
#endif
        uint8_t vcode = s_ctrl_buf[16];
        if (vcode != 0) {
            /* 3. Extended Compat ID Feature Descriptor (wIndex = 0x0004 -> "XUSB10") */
            memset(s_ctrl_buf, 0, 64);
            setup->bmRequestType = USB_REQUEST_DIR_IN | USB_REQUEST_VENDOR | USB_REQUEST_RECIPIENT_DEVICE;
            setup->bRequest = vcode;
            setup->wValue = 0x0000;
            setup->wIndex = 0x0004;
            setup->wLength = 64;
            r = usbh_control_transfer(hport->ep0, setup, s_ctrl_buf);
#if GP_VERBOSE_LOG
            LOGI("  MS ExtCompatID(vc=0x%02x) ret=%d\r\n", vcode, r);
            if (r > 0) gp_dump_hex("  MSCID", s_ctrl_buf, r);
#endif

            /* 4. Extended Properties Feature Descriptor (wIndex = 0x0005) */
            memset(s_ctrl_buf, 0, 128);
            setup->bmRequestType = USB_REQUEST_DIR_IN | USB_REQUEST_VENDOR | USB_REQUEST_RECIPIENT_INTERFACE;
            setup->bRequest = vcode;
            setup->wValue = intf;
            setup->wIndex = 0x0005;
            setup->wLength = 128;
            r = usbh_control_transfer(hport->ep0, setup, s_ctrl_buf);
#if GP_VERBOSE_LOG
            LOGI("  MS ExtProp(vc=0x%02x,if=%u) ret=%d\r\n", vcode, intf, r);
            if (r > 0) gp_dump_hex("  MSPRP", s_ctrl_buf, (r > 64) ? 64 : r);
#endif
        }
    }

    /* 5. Standard Xbox 360 vendor control requests used by Windows/xpad */
    if (is_xinput) {
        memset(s_ctrl_buf, 0, 20);
        setup->bmRequestType = 0xC1; /* IN | VENDOR | INTERFACE */
        setup->bRequest = 0x01;
        setup->wValue = 0x0100;
        setup->wIndex = intf;
        setup->wLength = 20;
        r = usbh_control_transfer(hport->ep0, setup, s_ctrl_buf);
#if GP_VERBOSE_LOG
        LOGI("  XInput EP0 cap(0xC1,0x01,0x0100) ret=%d\r\n", r);
        if (r > 0) gp_dump_hex("  XCAP", s_ctrl_buf, r);
#endif

        memset(s_ctrl_buf, 0, 8);
        setup->bmRequestType = 0xC1;
        setup->bRequest = 0x01;
        setup->wValue = 0x0000;
        setup->wIndex = intf;
        setup->wLength = 8;
        r = usbh_control_transfer(hport->ep0, setup, s_ctrl_buf);
#if GP_VERBOSE_LOG
        LOGI("  XInput EP0 state(0xC1,0x01,0x0000) ret=%d\r\n", r);
        if (r > 0) gp_dump_hex("  XST", s_ctrl_buf, r);
#endif
    }
    (void)r;
}

static void gp_parse_xinput(const uint8_t *buf, uint8_t len)
{
    /* Parse every 20-byte report chunk in case multiple reports coalesce inside a 40B/64B packet */
    uint32_t prev_btns;
    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    prev_btns = s_state.buttons_pressed;
    GLOBAL_INT_RESTORE();

    uint32_t edge_add = 0;
    uint32_t chunk_prev = prev_btns;
    uint32_t last_btns = 0;
    uint8_t lt = 0, rt = 0;
    int16_t lx = 0, rx = 0;
    int32_t ly = 0, ry = 0;
    bool got = false;

    for (uint8_t off = 0; off + 20 <= len; off += 20) {
        const uint8_t *p = buf + off;
        if (p[0] != 0x00 || p[1] < 0x14) {
            continue;
        }
        uint8_t b2 = p[2];
        uint8_t b3 = p[3];
        lt = p[4];
        rt = p[5];
        lx = (int16_t)((uint16_t)p[6] | ((uint16_t)p[7] << 8));
        int16_t ly_raw = (int16_t)((uint16_t)p[8] | ((uint16_t)p[9] << 8));
        rx = (int16_t)((uint16_t)p[10] | ((uint16_t)p[11] << 8));
        int16_t ry_raw = (int16_t)((uint16_t)p[12] | ((uint16_t)p[13] << 8));

        /* Convert XInput (+Y=up) to Gamepad API convention (-Y=up) */
        ly = -((int32_t)ly_raw);
        ry = -((int32_t)ry_raw);
        if (ly > 32767) ly = 32767;
        if (ly < -32768) ly = -32768;
        if (ry > 32767) ry = 32767;
        if (ry < -32768) ry = -32768;

        uint32_t btns = 0;
        if (b2 & 0x01) btns |= (1u << GP_BTN_UP);
        if (b2 & 0x02) btns |= (1u << GP_BTN_DOWN);
        if (b2 & 0x04) btns |= (1u << GP_BTN_LEFT);
        if (b2 & 0x08) btns |= (1u << GP_BTN_RIGHT);
        if (b2 & 0x10) btns |= (1u << GP_BTN_MENU);
        if (b2 & 0x20) btns |= (1u << GP_BTN_VIEW);
        if (b2 & 0x40) btns |= (1u << GP_BTN_L3);
        if (b2 & 0x80) btns |= (1u << GP_BTN_R3);

        if (b3 & 0x01) btns |= (1u << GP_BTN_LB);
        if (b3 & 0x02) btns |= (1u << GP_BTN_RB);
        if (b3 & 0x04) btns |= (1u << GP_BTN_HOME);
        if (b3 & 0x10) btns |= (1u << GP_BTN_A);
        if (b3 & 0x20) btns |= (1u << GP_BTN_B);
        if (b3 & 0x40) btns |= (1u << GP_BTN_X);
        if (b3 & 0x80) btns |= (1u << GP_BTN_Y);

        if (lt >= GP_TRIGGER_DIGITAL_THRESH) btns |= (1u << GP_BTN_LT);
        if (rt >= GP_TRIGGER_DIGITAL_THRESH) btns |= (1u << GP_BTN_RT);

        edge_add |= (btns & ~chunk_prev);
        chunk_prev = btns;
        last_btns = btns;
        got = true;
    }

    if (!got) {
        return;
    }

    GLOBAL_INT_DISABLE();
    s_state.buttons_pressed = last_btns;
    s_state.buttons_edge |= edge_add;
    s_state.lt = lt;
    s_state.rt = rt;
    s_state.lx = lx;
    s_state.ly = (int16_t)ly;
    s_state.rx = rx;
    s_state.ry = (int16_t)ry;
    GLOBAL_INT_RESTORE();
}

static void gp_parse_hid(const uint8_t *buf, uint8_t len)
{
    /* Betop DInput 11-byte HID report (id=0x03) */
    if (buf[0] == 0x03 && len >= 11) {
        uint8_t hat = buf[2] & 0x0F;
        uint8_t b3 = buf[3];
        uint8_t b4 = buf[4];
        uint32_t btns = 0;

        if (hat == 0 || hat == 1 || hat == 7) btns |= (1u << GP_BTN_UP);
        if (hat == 3 || hat == 4 || hat == 5) btns |= (1u << GP_BTN_DOWN);
        if (hat == 5 || hat == 6 || hat == 7) btns |= (1u << GP_BTN_LEFT);
        if (hat == 1 || hat == 2 || hat == 3) btns |= (1u << GP_BTN_RIGHT);

        if (b3 & 0x01) btns |= (1u << GP_BTN_A);
        if (b3 & 0x02) btns |= (1u << GP_BTN_B);
        if (b3 & 0x08) btns |= (1u << GP_BTN_X);
        if (b3 & 0x10) btns |= (1u << GP_BTN_Y);
        if (b3 & 0x40) btns |= (1u << GP_BTN_LB);
        if (b3 & 0x80) btns |= (1u << GP_BTN_RB);
        if (b4 & 0x01) btns |= (1u << GP_BTN_LT);
        if (b4 & 0x02) btns |= (1u << GP_BTN_RT);
        if (b4 & 0x04) btns |= (1u << GP_BTN_VIEW);
        if (b4 & 0x08) btns |= (1u << GP_BTN_MENU);
        if (b4 & 0x10) btns |= (1u << GP_BTN_HOME);
        if (b4 & 0x20) btns |= (1u << GP_BTN_L3);
        if (b4 & 0x40) btns |= (1u << GP_BTN_R3);

        int16_t lx = (int16_t)(((int32_t)buf[5] - 128) * 256);
        int16_t ly = (int16_t)(((int32_t)buf[6] - 128) * 256);
        int16_t rx = (int16_t)(((int32_t)buf[7] - 128) * 256);
        int16_t ry = (int16_t)(((int32_t)buf[8] - 128) * 256);
        uint8_t lt = buf[9];
        uint8_t rt = buf[10];
        if (lt >= GP_TRIGGER_DIGITAL_THRESH) btns |= (1u << GP_BTN_LT);
        if (rt >= GP_TRIGGER_DIGITAL_THRESH) btns |= (1u << GP_BTN_RT);

        GLOBAL_INT_DECLARATION();
        GLOBAL_INT_DISABLE();
        s_state.buttons_edge |= (btns & ~s_state.buttons_pressed);
        s_state.buttons_pressed = btns;
        s_state.lt = lt;
        s_state.rt = rt;
        s_state.lx = lx;
        s_state.ly = ly;
        s_state.rx = rx;
        s_state.ry = ry;
        GLOBAL_INT_RESTORE();
        return;
    }

    if (s_state.vid == 0x057e && s_state.pid == 0x2069) {
        return;
    }

    /* Switch Pro simple HID report (0x3f) */
    if (buf[0] == 0x3f && len >= 12) {
        uint8_t b1 = buf[1];
        uint8_t b2 = buf[2];
        uint8_t hat = buf[3] & 0x0F;
        uint32_t btns = 0;

        if (b1 & 0x01) btns |= (1u << GP_BTN_B);
        if (b1 & 0x02) btns |= (1u << GP_BTN_A);
        if (b1 & 0x04) btns |= (1u << GP_BTN_Y);
        if (b1 & 0x08) btns |= (1u << GP_BTN_X);
        if (b1 & 0x10) btns |= (1u << GP_BTN_LB);
        if (b1 & 0x20) btns |= (1u << GP_BTN_RB);
        if (b1 & 0x40) btns |= (1u << GP_BTN_LT);
        if (b1 & 0x80) btns |= (1u << GP_BTN_RT);

        if (b2 & 0x01) btns |= (1u << GP_BTN_VIEW);
        if (b2 & 0x02) btns |= (1u << GP_BTN_MENU);
        if (b2 & 0x04) btns |= (1u << GP_BTN_L3);
        if (b2 & 0x08) btns |= (1u << GP_BTN_R3);
        if (b2 & 0x10) btns |= (1u << GP_BTN_HOME);

        if (hat == 0 || hat == 1 || hat == 7) btns |= (1u << GP_BTN_UP);
        if (hat == 3 || hat == 4 || hat == 5) btns |= (1u << GP_BTN_DOWN);
        if (hat == 5 || hat == 6 || hat == 7) btns |= (1u << GP_BTN_LEFT);
        if (hat == 1 || hat == 2 || hat == 3) btns |= (1u << GP_BTN_RIGHT);

        uint16_t lx_u = (uint16_t)buf[4] | ((uint16_t)buf[5] << 8);
        uint16_t ly_u = (uint16_t)buf[6] | ((uint16_t)buf[7] << 8);
        uint16_t rx_u = (uint16_t)buf[8] | ((uint16_t)buf[9] << 8);
        uint16_t ry_u = (uint16_t)buf[10] | ((uint16_t)buf[11] << 8);

        GLOBAL_INT_DECLARATION();
        GLOBAL_INT_DISABLE();
        s_state.buttons_edge |= (btns & ~s_state.buttons_pressed);
        s_state.buttons_pressed = btns;
        s_state.lt = (b1 & 0x40) ? 255 : 0;
        s_state.rt = (b1 & 0x80) ? 255 : 0;
        s_state.lx = (int16_t)((int32_t)lx_u - 32768);
        s_state.ly = (int16_t)((int32_t)ly_u - 32768);
        s_state.rx = (int16_t)((int32_t)rx_u - 32768);
        s_state.ry = (int16_t)((int32_t)ry_u - 32768);
        GLOBAL_INT_RESTORE();
        return;
    }

    /* Standard Switch Pro full report (0x30) */
    if (buf[0] == 0x30 && len >= 12) {
        uint8_t b3 = buf[3]; /* Y=01 X=02 B=04 A=08 R=40 ZR=80 */
        uint8_t b4 = buf[4]; /* -=01 +=02 RS=04 LS=08 Home=10 */
        uint8_t b5 = buf[5]; /* Down=01 Up=02 Right=04 Left=08 L=40 ZL=80 */
        uint32_t btns = 0;

        if (b3 & 0x08) btns |= (1u << GP_BTN_B);
        if (b3 & 0x04) btns |= (1u << GP_BTN_A);
        if (b3 & 0x02) btns |= (1u << GP_BTN_Y);
        if (b3 & 0x01) btns |= (1u << GP_BTN_X);
        if (b3 & 0x40) btns |= (1u << GP_BTN_RB);
        if (b3 & 0x80) btns |= (1u << GP_BTN_RT);
        if (b5 & 0x40) btns |= (1u << GP_BTN_LB);
        if (b5 & 0x80) btns |= (1u << GP_BTN_LT);
        if (b4 & 0x01) btns |= (1u << GP_BTN_VIEW);
        if (b4 & 0x02) btns |= (1u << GP_BTN_MENU);
        if (b4 & 0x04) btns |= (1u << GP_BTN_R3);
        if (b4 & 0x08) btns |= (1u << GP_BTN_L3);
        if (b4 & 0x10) btns |= (1u << GP_BTN_HOME);
        if (b5 & 0x02) btns |= (1u << GP_BTN_UP);
        if (b5 & 0x01) btns |= (1u << GP_BTN_DOWN);
        if (b5 & 0x08) btns |= (1u << GP_BTN_LEFT);
        if (b5 & 0x04) btns |= (1u << GP_BTN_RIGHT);

        uint16_t lx_u = buf[6] | ((buf[7] & 0x0F) << 8);
        uint16_t ly_u = (buf[7] >> 4) | (buf[8] << 4);
        uint16_t rx_u = buf[9] | ((buf[10] & 0x0F) << 8);
        uint16_t ry_u = (buf[10] >> 4) | (buf[11] << 4);

        GLOBAL_INT_DECLARATION();
        GLOBAL_INT_DISABLE();
        s_state.buttons_edge |= (btns & ~s_state.buttons_pressed);
        s_state.buttons_pressed = btns;
        s_state.lt = (b5 & 0x80) ? 255 : 0;
        s_state.rt = (b3 & 0x80) ? 255 : 0;
        s_state.lx = (int16_t)(((int32_t)lx_u - 2048) * 16);
        s_state.ly = (int16_t)(-((int32_t)ly_u - 2048) * 16);
        s_state.rx = (int16_t)(((int32_t)rx_u - 2048) * 16);
        s_state.ry = (int16_t)(-((int32_t)ry_u - 2048) * 16);
        GLOBAL_INT_RESTORE();
    }
}

static void gp_clear_state_inputs(void)
{
    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    s_state.connected = false;
    s_state.proto = GP_PROTO_NONE;
    s_state.buttons_pressed = 0;
    s_state.buttons_edge = 0;
    s_state.lt = 0;
    s_state.rt = 0;
    s_state.lx = 0;
    s_state.ly = 0;
    s_state.rx = 0;
    s_state.ry = 0;
    s_state.rumble_supported = false;
    GLOBAL_INT_RESTORE();
}

static int gp_connect_common(struct usbh_hubport *hport, uint8_t intf, gamepad_proto_t proto)
{
    int rc = 0;

    if (s_dev_lock) {
        rtos_lock_mutex(&s_dev_lock);
    }
    if (s_dev.active) {
        LOGI("Gamepad already bound on IF[%u], skipping IF[%u] (proto=%d)\r\n",
             s_dev.intf, intf, (int)proto);
        goto out;
    }

    struct usbh_interface_altsetting *alt = &hport->config.intf[intf].altsetting[0];
    LOGI("Binding %s on IF[%u] (VID:PID=%04x:%04x eps=%u)\r\n",
         (proto == GP_PROTO_XINPUT_360) ? "XInput" : "HID",
         intf, hport->device_desc.idVendor, hport->device_desc.idProduct,
         alt->intf_desc.bNumEndpoints);

    memset(&s_dev, 0, sizeof(s_dev));
    s_dev.hport = hport;
    s_dev.intf = intf;
    s_dev.proto = proto;

    for (uint8_t i = 0; i < alt->intf_desc.bNumEndpoints; i++) {
        struct usb_endpoint_descriptor *ep = &alt->ep[i].ep_desc;
        uint8_t type = ep->bmAttributes & 0x03;
        if (type != USB_ENDPOINT_TYPE_INTERRUPT) {
            continue;
        }
        if ((ep->bEndpointAddress & 0x80) && s_dev.ep_in == NULL) {
            int r = usbh_hport_activate_epx(&s_dev.ep_in, hport, ep);
            s_dev.ep_in_mps = (uint8_t)(ep->wMaxPacketSize & 0x7FF);
            s_dev.ep_in_addr = ep->bEndpointAddress;
            LOGI("  EP IN 0x%02x mps=%u => %d\r\n", ep->bEndpointAddress, s_dev.ep_in_mps, r);
        } else if (!(ep->bEndpointAddress & 0x80) && s_dev.ep_out == NULL) {
            /* Workaround: SDK's musb_intr_pipe_init() writes FIFO using ep_addr&0x7f
             * instead of pipe->ep_local_index. On Full-Speed USB wire, Bulk OUT and
             * Interrupt OUT packets are identical, and musb_bulk_pipe_init() uses
             * pipe->ep_local_index correctly. */
            struct usb_endpoint_descriptor ep_out_cfg = *ep;
            ep_out_cfg.bmAttributes = (ep->bmAttributes & ~0x03) | USB_ENDPOINT_TYPE_BULK;
            int r = usbh_hport_activate_epx(&s_dev.ep_out, hport, &ep_out_cfg);
            s_dev.ep_out_mps = (uint8_t)(ep->wMaxPacketSize & 0x7FF);
            s_dev.ep_out_addr = ep->bEndpointAddress;
            LOGI("  EP OUT 0x%02x (bulk-out workaround) => %d\r\n", ep->bEndpointAddress, r);
        }
    }

    if (s_dev.ep_in == NULL) {
        LOGE("No Interrupt IN endpoint found on IF[%u]\r\n", intf);
        rc = -1;
        goto out;
    }

    s_dev.active = true;
    hport->config.intf[intf].priv = &s_dev;
    snprintf(hport->config.intf[intf].devname, CONFIG_USBHOST_DEV_NAMELEN,
             (proto == GP_PROTO_XINPUT_360) ? "/dev/xinput0" : "/dev/hid0");

    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    memset(&s_state, 0, sizeof(s_state));
    s_state.connected = true;
    s_state.proto = proto;
    s_state.vid = hport->device_desc.idVendor;
    s_state.pid = hport->device_desc.idProduct;
    s_state.speed = hport->speed;
    s_state.rumble_supported = (proto == GP_PROTO_XINPUT_360 && s_dev.ep_out != NULL);
    GLOBAL_INT_RESTORE();

out:
    if (s_dev_lock) {
        rtos_unlock_mutex(&s_dev_lock);
    }
    if (rc == 0) {
        gamepad_state_t snap;
        usb_gamepad_get_state(&snap);
        (void)box86_input_submit_gamepad(&snap);
    }
    return rc;
}

static int gp_disconnect_common(struct usbh_hubport *hport, uint8_t intf)
{
    if (s_dev_lock) {
        rtos_lock_mutex(&s_dev_lock);
    }

    gp_dev_t *dev = (gp_dev_t *)hport->config.intf[intf].priv;
    if (dev != &s_dev || !s_dev.active) {
        if (s_dev_lock) {
            rtos_unlock_mutex(&s_dev_lock);
        }
        return 0;
    }

    LOGW("Gamepad disconnected (IF[%u])\r\n", intf);
    s_dev.active = false;
    s_dev.in_inflight = false;
    s_dev.isr_done = false;
    s_rumble_active = false;
    s_rumble_pending = false;

    if (s_dev.ep_in) {
        usbh_kill_urb(&s_dev.in_urb);
        usbh_pipe_free(s_dev.ep_in);
        s_dev.ep_in = NULL;
    }
    if (s_dev.ep_out) {
        usbh_pipe_free(s_dev.ep_out);
        s_dev.ep_out = NULL;
    }
    hport->config.intf[intf].priv = NULL;

    gp_clear_state_inputs();

    if (s_dev_lock) {
        rtos_unlock_mutex(&s_dev_lock);
    }

    /* Immediately push zeroed state so no keys stay stuck after unplug */
    gamepad_state_t zero;
    usb_gamepad_get_state(&zero);
    (void)box86_input_submit_gamepad(&zero);
    return 0;
}

static int xinput_connect(struct usbh_hubport *hport, uint8_t intf)
{
    return gp_connect_common(hport, intf, GP_PROTO_XINPUT_360);
}

static int hid_gp_connect(struct usbh_hubport *hport, uint8_t intf)
{
    return gp_connect_common(hport, intf, GP_PROTO_HID_GENERIC);
}

static const struct usbh_class_driver s_xinput_drv = {
    .driver_name = "xinput",
    .connect = xinput_connect,
    .disconnect = gp_disconnect_common,
};

static const struct usbh_class_info s_xinput_info = {
    .match_flags = USB_CLASS_MATCH_INTF_CLASS | USB_CLASS_MATCH_INTF_SUBCLASS | USB_CLASS_MATCH_INTF_PROTOCOL,
    .class = 0xFF,
    .subclass = 0x5D,
    .protocol = 0x01,
    .vid = 0x0000,
    .pid = 0x0000,
    .class_driver = &s_xinput_drv,
};

static const struct usbh_class_driver s_hid_drv = {
    .driver_name = "hid_gp",
    .connect = hid_gp_connect,
    .disconnect = gp_disconnect_common,
};

static const struct usbh_class_info s_hid_info = {
    .match_flags = USB_CLASS_MATCH_INTF_CLASS,
    .class = 0x03,
    .subclass = 0x00,
    .protocol = 0x00,
    .vid = 0x0000,
    .pid = 0x0000,
    .class_driver = &s_hid_drv,
};

void usbh_device_mount_done_callback(struct usbh_hubport *hport)
{
    if (hport == NULL) {
        return;
    }
    LOGI("USB mounted: port=%u addr=%u speed=%u VID:PID=%04x:%04x ifs=%u\r\n",
         hport->port, hport->dev_addr, hport->speed,
         hport->device_desc.idVendor, hport->device_desc.idProduct,
         hport->config.config_desc.bNumInterfaces);
#if CONFIG_USBH_MSC
    if (usbh_ms_media_get_status()) {
        LOGI("USB MSC media ready\r\n");
    }
#endif
}

void usbh_device_unmount_done_callback(struct usbh_hubport *hport)
{
    LOGW("USB unmounted: port=%u addr=%u\r\n",
         hport ? hport->port : 0, hport ? hport->dev_addr : 0);
    if (!s_dev.active) {
        gp_clear_state_inputs();
        gamepad_state_t zero;
        usb_gamepad_get_state(&zero);
        (void)box86_input_submit_gamepad(&zero);
    }
}

static void usb_gamepad_register_drivers(void)
{
    int r1 = usbh_register_class_driver(0, (void *)&s_xinput_info);
    int r2 = usbh_register_class_driver(0, (void *)&s_hid_info);
    LOGI("Registered gamepad class drivers: xinput=%d hid_gp=%d\r\n", r1, r2);
}

static void usb_gamepad_poll(void)
{
    if (s_dev_lock) {
        rtos_lock_mutex(&s_dev_lock);
    }
    if (!s_dev.active) {
        if (s_dev_lock) {
            rtos_unlock_mutex(&s_dev_lock);
        }
        return;
    }

    uint32_t now = rtos_get_time();

    /* Run Windows/xpad-like string + MS OS 1.0 handshake immediately on connect */
    if (!s_dev.init_sent) {
        s_dev.init_sent = true;
        if (s_dev.proto == GP_PROTO_XINPUT_360) {
            gp_do_msos_and_strings(s_dev.hport, s_dev.intf, true);
            if (s_dev.ep_out != NULL) {
                const uint8_t led_p1[3] = {0x01, 0x03, 0x06}; /* P1 LED ON */
                gp_send_out(&s_dev, led_p1, sizeof(led_p1));
            }
            LOGI("XInput handshake done (%04x:%04x)\r\n", s_state.vid, s_state.pid);
        } else if (s_dev.proto == GP_PROTO_HID_GENERIC && s_dev.hport != NULL && s_dev.hport->ep0 != NULL) {
            struct usb_setup_packet *setup = &s_dev.hport->setup;
            memset(s_ctrl_buf, 0, sizeof(s_ctrl_buf));
            setup->bmRequestType = USB_REQUEST_DIR_IN | USB_REQUEST_STANDARD | USB_REQUEST_RECIPIENT_INTERFACE;
            setup->bRequest = USB_REQUEST_GET_DESCRIPTOR;
            setup->wValue = (uint16_t)(0x22 << 8);
            setup->wIndex = s_dev.intf;
            setup->wLength = sizeof(s_ctrl_buf);
            int rlen = usbh_control_transfer(s_dev.hport->ep0, setup, s_ctrl_buf);
            LOGI("HID report desc (IF[%u]) ret=%d\r\n", s_dev.intf, rlen);
#if GP_VERBOSE_LOG
            if (rlen > 0) gp_dump_hex("  RPT", s_ctrl_buf, rlen);
#endif
        }
    }

    /* Handle requested rumble pulse */
    if (s_rumble_pending && s_dev.proto == GP_PROTO_XINPUT_360 && s_dev.ep_out != NULL) {
        s_rumble_pending = false;
        uint8_t pkt[8] = {0x00, 0x08, 0x00, s_rumble_low, s_rumble_high, 0x00, 0x00, 0x00};
        gp_send_out(&s_dev, pkt, sizeof(pkt));
        s_rumble_active = (s_rumble_low || s_rumble_high);
        s_rumble_stop_ms = now + s_rumble_dur;
    } else if (s_rumble_active && (int32_t)(now - s_rumble_stop_ms) >= 0) {
        uint8_t stop[8] = {0x00, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
        gp_send_out(&s_dev, stop, sizeof(stop));
        s_rumble_active = false;
    }

    /* Process completed Interrupt IN packet */
    bool updated = false;
    if (s_dev.isr_done) {
        uint8_t local_buf[64];
        uint8_t local_len;
        int res;

        GLOBAL_INT_DECLARATION();
        GLOBAL_INT_DISABLE();
        s_dev.isr_done = false;
        res = s_dev.isr_result;
        local_len = s_dev.isr_len;
        if (local_len > 0) {
            memcpy(local_buf, s_dev.isr_buf, local_len);
        }
        GLOBAL_INT_RESTORE();

        if (res > 0 && local_len > 0) {
            GLOBAL_INT_DISABLE();
            s_state.pkt_count++;
            GLOBAL_INT_RESTORE();

            if (s_dev.proto == GP_PROTO_XINPUT_360) {
                gp_parse_xinput(local_buf, local_len);
            } else {
                gp_parse_hid(local_buf, local_len);
            }
            updated = true;
        } else if (res < 0) {
            LOGW("IN URB err=%d\r\n", res);
        }
    }

    if (!s_dev.in_inflight) {
        gp_submit_in(&s_dev);
    }

    if (s_dev_lock) {
        rtos_unlock_mutex(&s_dev_lock);
    }

    if (updated) {
        gamepad_state_t snap;
        GLOBAL_INT_DECLARATION();
        GLOBAL_INT_DISABLE();
        snap = s_state;
        GLOBAL_INT_RESTORE();
        if (box86_input_submit_gamepad(&snap)) {
            GLOBAL_INT_DISABLE();
            s_state.buttons_edge &= ~snap.buttons_edge;
            GLOBAL_INT_RESTORE();
        }
    }
}

static void usb_gp_task(beken_thread_arg_t arg)
{
    (void)arg;
    usb_gamepad_register_drivers();
    rtos_delay_milliseconds(GP_OPEN_DELAY_MS);

    bk_pm_module_vote_cpu_freq(PM_DEV_ID_USB_1, PM_CPU_FRQ_480M);
    bk_err_t ret = bk_usb_open(USB_HOST_MODE);
    LOGI("bk_usb_open(USB_HOST_MODE) => %d (VBAT_CTRL_GPIO=0x%02x)\r\n",
         ret, (unsigned)CONFIG_USB_VBAT_CONTROL_GPIO_ID);
    if (ret == BK_OK) {
        s_usb_opened = true;
    }

    while (1) {
        if (s_usb_opened) {
            usb_gamepad_poll();
        }
        rtos_delay_milliseconds(GP_POLL_INTERVAL_MS);
    }
}

int usb_gamepad_start(void)
{
    if (s_started) {
        return 0;
    }
    if (!s_dev_lock) {
        int mret = rtos_init_mutex(&s_dev_lock);
        if (mret != 0) {
            LOGE("init s_dev_lock failed: %d\r\n", mret);
            return mret;
        }
    }
    int ret = rtos_create_thread(&s_gp_thread, GP_TASK_PRIORITY, "usb_gp",
                                 (beken_thread_function_t)usb_gp_task,
                                 GP_TASK_STACK_BYTES, NULL);
    if (ret != kNoErr) {
        LOGE("create usb_gp thread failed: %d\r\n", ret);
        return ret;
    }
    s_started = true;
    return 0;
}

void usb_gamepad_get_state(gamepad_state_t *out)
{
    if (out == NULL) {
        return;
    }
    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    *out = s_state;
    GLOBAL_INT_RESTORE();
}

void usb_gamepad_consume_edges(gamepad_state_t *out)
{
    if (out == NULL) {
        return;
    }
    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    *out = s_state;
    s_state.buttons_edge = 0;
    GLOBAL_INT_RESTORE();
}

void usb_gamepad_request_rumble(uint8_t low, uint8_t high, uint16_t duration_ms)
{
    if (!s_dev.active || s_dev.proto != GP_PROTO_XINPUT_360 || s_dev.ep_out == NULL) {
        LOGW("Rumble ignored: no XInput gamepad with OUT EP\r\n");
        return;
    }
    s_rumble_low = low;
    s_rumble_high = high;
    s_rumble_dur = duration_ms;
    s_rumble_pending = true;
}

void usb_gamepad_dump_tree(void)
{
    usb_slist_t *hub_node;
    usb_slist_for_each(hub_node, &hub_class_head) {
        struct usbh_hub *hub = usb_slist_entry(hub_node, struct usbh_hub, list);
        LOGI("Hub %02u: ports=%u roothub=%d\r\n",
             hub->index, hub->hub_desc.bNbrPorts, (int)hub->is_roothub);
        for (uint8_t p = 0; p < hub->hub_desc.bNbrPorts; p++) {
            struct usbh_hubport *hp = &hub->child[p];
            if (!hp->connected) {
                continue;
            }
            LOGI("  Port %u addr=0x%02x speed=%u VID:PID=%04x:%04x class=%02x/%02x/%02x ifs=%u\r\n",
                 hp->port, hp->dev_addr, hp->speed,
                 hp->device_desc.idVendor, hp->device_desc.idProduct,
                 hp->device_desc.bDeviceClass, hp->device_desc.bDeviceSubClass, hp->device_desc.bDeviceProtocol,
                 hp->config.config_desc.bNumInterfaces);
            for (uint8_t i = 0; i < hp->config.config_desc.bNumInterfaces; i++) {
                struct usbh_interface *intf = &hp->config.intf[i];
                struct usb_interface_descriptor *id = &intf->altsetting[0].intf_desc;
                const char *drv = (intf->class_driver && intf->class_driver->driver_name)
                                      ? intf->class_driver->driver_name
                                      : "(none)";
                LOGI("    IF[%u]: %02x/%02x/%02x eps=%u drv=%s dev=%s\r\n",
                     i, id->bInterfaceClass, id->bInterfaceSubClass, id->bInterfaceProtocol,
                     id->bNumEndpoints, drv, intf->devname[0] ? intf->devname : "(none)");
            }
        }
    }
}
