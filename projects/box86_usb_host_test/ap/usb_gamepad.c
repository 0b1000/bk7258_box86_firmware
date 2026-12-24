#include "usb_gamepad.h"

#include <stdio.h>
#include <string.h>
#include <os/os.h>
#include <components/cherryusb/usbh_hub.h>
#include <components/cherryusb/usbh_msc.h>
#include "usb_errno.h"

#define TAG "box86_gp"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

#define GP_TRIGGER_DIGITAL_THRESH 40 /* ~15% of 255 */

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
    uint32_t last_log_ms;
    uint8_t last_logged[64];
    uint8_t last_logged_len;
} gp_dev_t;

static gp_dev_t s_dev = {0};
static gamepad_state_t s_state = {
    .dev_label = "No gamepad",
    .status_line = "Plug in Xbox / HID gamepad or U-Disk",
};

static volatile uint8_t s_rumble_low = 0;
static volatile uint8_t s_rumble_high = 0;
static volatile uint16_t s_rumble_dur = 0;
static volatile bool s_rumble_pending = false;
static uint32_t s_rumble_stop_ms = 0;
static bool s_rumble_active = false;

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
    LOGI("OUT ep=0x%02x len=%u ret=%d\r\n", dev->ep_out_addr, (unsigned)len, ret);
    return ret;
}

static uint8_t s_ctrl_buf[256] __attribute__((aligned(32)));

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

static void gp_log_ascii_str(const char *label, const uint8_t *desc, int len)
{
    int real_len = (len >= 2 && desc[0] > 0 && desc[0] < len) ? desc[0] : len;
    char out[64];
    size_t pos = 0;
    for (int i = 2; i + 1 < real_len && pos + 1 < sizeof(out); i += 2) {
        uint8_t ch = desc[i];
        out[pos++] = (ch >= 0x20 && ch <= 0x7E) ? (char)ch : '.';
    }
    out[pos] = '\0';
    LOGI("  STR %s (len=%d): \"%s\"\r\n", label, real_len, out);
}

static void gp_do_msos_and_strings(struct usbh_hubport *hport, uint8_t intf, bool is_xinput)
{
    if (hport == NULL || hport->ep0 == NULL) {
        return;
    }
    struct usb_setup_packet *setup = &hport->setup;

    /* 1. Standard String Descriptors 0/1/2/3 (what Windows/Linux always read) */
    uint8_t str_ids[3] = {
        hport->device_desc.iManufacturer,
        hport->device_desc.iProduct,
        hport->device_desc.iSerialNumber,
    };
    const char *str_names[3] = {"Mfr", "Prod", "Ser"};

    memset(s_ctrl_buf, 0, sizeof(s_ctrl_buf));
    setup->bmRequestType = USB_REQUEST_DIR_IN | USB_REQUEST_STANDARD | USB_REQUEST_RECIPIENT_DEVICE;
    setup->bRequest = USB_REQUEST_GET_DESCRIPTOR;
    setup->wValue = (uint16_t)(USB_DESCRIPTOR_TYPE_STRING << 8);
    setup->wIndex = 0;
    setup->wLength = 4;
    int r = usbh_control_transfer(hport->ep0, setup, s_ctrl_buf);
    uint16_t lang = (r >= 4) ? (uint16_t)(s_ctrl_buf[2] | (s_ctrl_buf[3] << 8)) : 0x0409;
    LOGI("  STR LangID ret=%d lang=0x%04x\r\n", r, lang);

    for (int i = 0; i < 3; i++) {
        if (str_ids[i] == 0) continue;
        memset(s_ctrl_buf, 0, sizeof(s_ctrl_buf));
        setup->bmRequestType = USB_REQUEST_DIR_IN | USB_REQUEST_STANDARD | USB_REQUEST_RECIPIENT_DEVICE;
        setup->bRequest = USB_REQUEST_GET_DESCRIPTOR;
        setup->wValue = (uint16_t)((USB_DESCRIPTOR_TYPE_STRING << 8) | str_ids[i]);
        setup->wIndex = lang;
        setup->wLength = 128;
        r = usbh_control_transfer(hport->ep0, setup, s_ctrl_buf);
        if (r > 2) {
            gp_log_ascii_str(str_names[i], s_ctrl_buf, r);
        } else {
            LOGI("  STR %s(idx=%u) ret=%d\r\n", str_names[i], str_ids[i], r);
        }
    }

    /* 2. Microsoft OS 1.0 String Descriptor (index 0xEE -> "MSFT100" + bMS_VendorCode) */
    memset(s_ctrl_buf, 0, sizeof(s_ctrl_buf));
    setup->bmRequestType = USB_REQUEST_DIR_IN | USB_REQUEST_STANDARD | USB_REQUEST_RECIPIENT_DEVICE;
    setup->bRequest = USB_REQUEST_GET_DESCRIPTOR;
    setup->wValue = (uint16_t)((USB_DESCRIPTOR_TYPE_STRING << 8) | 0xEE);
    setup->wIndex = 0x0000;
    setup->wLength = 18;
    r = usbh_control_transfer(hport->ep0, setup, s_ctrl_buf);
    LOGI("  MS OS 0xEE ret=%d\r\n", r);
    if (r >= 18) {
        gp_dump_hex("  MS0xEE", s_ctrl_buf, r);
        uint8_t vcode = s_ctrl_buf[16];
        if (vcode != 0) {
            /* 3. Extended Compat ID Feature Descriptor (wIndex = 0x0004) */
            memset(s_ctrl_buf, 0, sizeof(s_ctrl_buf));
            setup->bmRequestType = USB_REQUEST_DIR_IN | USB_REQUEST_VENDOR | USB_REQUEST_RECIPIENT_DEVICE;
            setup->bRequest = vcode;
            setup->wValue = 0x0000;
            setup->wIndex = 0x0004;
            setup->wLength = 64;
            r = usbh_control_transfer(hport->ep0, setup, s_ctrl_buf);
            LOGI("  MS ExtCompatID(vc=0x%02x) ret=%d\r\n", vcode, r);
            if (r > 0) {
                gp_dump_hex("  MSCID", s_ctrl_buf, r);
            }

            /* 4. Extended Properties Feature Descriptor (wIndex = 0x0005) */
            memset(s_ctrl_buf, 0, sizeof(s_ctrl_buf));
            setup->bmRequestType = USB_REQUEST_DIR_IN | USB_REQUEST_VENDOR | USB_REQUEST_RECIPIENT_INTERFACE;
            setup->bRequest = vcode;
            setup->wValue = intf;
            setup->wIndex = 0x0005;
            setup->wLength = 128;
            r = usbh_control_transfer(hport->ep0, setup, s_ctrl_buf);
            LOGI("  MS ExtProp(vc=0x%02x,if=%u) ret=%d\r\n", vcode, intf, r);
            if (r > 0) {
                gp_dump_hex("  MSPRP", s_ctrl_buf, (r > 64) ? 64 : r);
            }
        }
    }

    /* 5. Dump raw config descriptor if available */
    if (hport->raw_config_desc != NULL) {
        uint16_t tlen = hport->config.config_desc.wTotalLength;
        LOGI("  Raw Config Desc len=%u\r\n", (unsigned)tlen);
        gp_dump_hex("  CFG", hport->raw_config_desc, (tlen > 128) ? 128 : (int)tlen);
    }

    /* 6. Standard Xbox 360 vendor control requests used by Windows/xpad */
    if (is_xinput) {
        memset(s_ctrl_buf, 0, sizeof(s_ctrl_buf));
        setup->bmRequestType = 0xC1; /* IN | VENDOR | INTERFACE */
        setup->bRequest = 0x01;
        setup->wValue = 0x0100;
        setup->wIndex = intf;
        setup->wLength = 20;
        r = usbh_control_transfer(hport->ep0, setup, s_ctrl_buf);
        LOGI("  XInput EP0 cap(0xC1,0x01,0x0100) ret=%d\r\n", r);
        if (r > 0) {
            gp_dump_hex("  XCAP", s_ctrl_buf, r);
        }

        memset(s_ctrl_buf, 0, sizeof(s_ctrl_buf));
        setup->bmRequestType = 0xC1;
        setup->bRequest = 0x01;
        setup->wValue = 0x0000;
        setup->wIndex = intf;
        setup->wLength = 8;
        r = usbh_control_transfer(hport->ep0, setup, s_ctrl_buf);
        LOGI("  XInput EP0 state(0xC1,0x01,0x0000) ret=%d\r\n", r);
        if (r > 0) {
            gp_dump_hex("  XST", s_ctrl_buf, r);
        }
    }
}

void usb_gamepad_probe_msos(void)
{
    if (!s_dev.active || s_dev.hport == NULL) {
        LOGW("No active gamepad for MS OS probe\r\n");
        return;
    }
    LOGI("=== MS OS / STRING PROBE (%04x:%04x proto=%d) ===\r\n",
         s_state.vid, s_state.pid, (int)s_dev.proto);
    gp_do_msos_and_strings(s_dev.hport, s_dev.intf, s_dev.proto == GP_PROTO_XINPUT_360);
}

static void gp_hex_summary(const uint8_t *buf, uint8_t len, char *out, size_t out_sz)
{
    size_t pos = 0;
    uint8_t max_b = (len > 12) ? 12 : len;
    for (uint8_t i = 0; i < max_b && pos + 4 < out_sz; i++) {
        pos += (size_t)snprintf(out + pos, out_sz - pos, "%02x ", buf[i]);
    }
    if (len > max_b && pos + 4 < out_sz) {
        snprintf(out + pos, out_sz - pos, "...");
    } else if (pos > 0) {
        out[pos - 1] = '\0';
    } else if (out_sz > 0) {
        out[0] = '\0';
    }
}

static void gp_parse_xinput(const uint8_t *buf, uint8_t len)
{
    /* Parse every 20-byte report chunk in case multiple reports coalesce inside a 64B packet */
    uint32_t tested_add = 0;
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

        tested_add |= btns;
        last_btns = btns;
        got = true;
    }

    if (!got) {
        return;
    }

    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    s_state.buttons_pressed = last_btns;
    s_state.buttons_tested |= tested_add;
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
    /* For 20bc:5158 / Betop DInput 11-byte HID report (id=0x03)
     * Verified via HID Report Descriptor (124B):
     *   buf[0]=0x03, buf[1]=pad, buf[2]=hat(0..7,0x0f=center),
     *   buf[3..4]=buttons 1..15 + consumer bit,
     *   buf[5]=LX, buf[6]=LY, buf[7]=RX, buf[8]=RY (0..255),
     *   buf[9]=LT(Brake), buf[10]=RT(Accelerator) (0..255). */
    if (buf[0] == 0x03 && len >= 11) {
        uint8_t hat = buf[2] & 0x0F;
        uint8_t b3 = buf[3];
        uint8_t b4 = buf[4];
        uint32_t btns = 0;

        /* Hat switch: 0=N, 1=NE, 2=E, 3=SE, 4=S, 5=SW, 6=W, 7=NW, 0x0F=center */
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
        s_state.buttons_pressed = btns;
        s_state.buttons_tested |= btns;
        s_state.lt = lt;
        s_state.rt = rt;
        s_state.lx = lx;
        s_state.ly = ly;
        s_state.rx = rx;
        s_state.ry = ry;
        GLOBAL_INT_RESTORE();
        return;
    }

    /* Switch Pro / 057e:2069 or generic HID — capture raw first; parse standard Switch 0x30/0x09 if detected */
    if (s_state.vid == 0x057e && s_state.pid == 0x2069) {
        /* Switch 2 / clone HID report format varies by firmware; keep raw visible and log changes */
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
        s_state.buttons_pressed = btns;
        s_state.buttons_tested |= btns;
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
        s_state.buttons_pressed = btns;
        s_state.buttons_tested |= btns;
        s_state.lt = (b5 & 0x80) ? 255 : 0;
        s_state.rt = (b3 & 0x80) ? 255 : 0;
        s_state.lx = (int16_t)(((int32_t)lx_u - 2048) * 16);
        s_state.ly = (int16_t)(-((int32_t)ly_u - 2048) * 16);
        s_state.rx = (int16_t)(((int32_t)rx_u - 2048) * 16);
        s_state.ry = (int16_t)(-((int32_t)ry_u - 2048) * 16);
        GLOBAL_INT_RESTORE();
    }
}

static int gp_connect_common(struct usbh_hubport *hport, uint8_t intf, gamepad_proto_t proto)
{
    if (s_dev.active) {
        LOGI("Gamepad already bound on IF[%u], skipping IF[%u] (proto=%d)\r\n",
             s_dev.intf, intf, (int)proto);
        return 0;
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
        LOGI("  EP[%u]: addr=0x%02x attr=0x%02x(type=%u) mps=%u interval=%u\r\n",
             i, ep->bEndpointAddress, ep->bmAttributes, type, ep->wMaxPacketSize, ep->bInterval);
        if (type != USB_ENDPOINT_TYPE_INTERRUPT) {
            continue;
        }
        if ((ep->bEndpointAddress & 0x80) && s_dev.ep_in == NULL) {
            int r = usbh_hport_activate_epx(&s_dev.ep_in, hport, ep);
            s_dev.ep_in_mps = (uint8_t)(ep->wMaxPacketSize & 0x7FF);
            s_dev.ep_in_addr = ep->bEndpointAddress;
            LOGI("  activate EP IN 0x%02x => %d\r\n", ep->bEndpointAddress, r);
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
            LOGI("  activate EP OUT 0x%02x (as bulk-out workaround) => %d\r\n", ep->bEndpointAddress, r);
        }
    }

    if (s_dev.ep_in == NULL) {
        LOGE("No Interrupt IN endpoint found on IF[%u]\r\n", intf);
        return -1;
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
    snprintf(s_state.dev_label, sizeof(s_state.dev_label), "%s %04x:%04x",
             (proto == GP_PROTO_XINPUT_360) ? "XInput" : "HID",
             s_state.vid, s_state.pid);
    snprintf(s_state.status_line, sizeof(s_state.status_line),
             "Bound IF[%u] IN=0x%02x OUT=0x%02x", intf, s_dev.ep_in_addr, s_dev.ep_out_addr);
    GLOBAL_INT_RESTORE();

    /* Start polling in usb_gamepad_poll() (or submit immediately) */
    return 0;
}

static int gp_disconnect_common(struct usbh_hubport *hport, uint8_t intf)
{
    gp_dev_t *dev = (gp_dev_t *)hport->config.intf[intf].priv;
    if (dev != &s_dev || !s_dev.active) {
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

    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    s_state.connected = false;
    s_state.proto = GP_PROTO_NONE;
    s_state.buttons_pressed = 0;
    s_state.rumble_supported = false;
    snprintf(s_state.dev_label, sizeof(s_state.dev_label), "Disconnected");
    snprintf(s_state.status_line, sizeof(s_state.status_line), "Waiting for gamepad / U-Disk...");
    GLOBAL_INT_RESTORE();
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

void usb_gamepad_register_drivers(void)
{
    int r1 = usbh_register_class_driver(0, (void *)&s_xinput_info);
    int r2 = usbh_register_class_driver(0, (void *)&s_hid_info);
    LOGI("Registered gamepad class drivers: xinput=%d hid_gp=%d\r\n", r1, r2);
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

void usb_gamepad_reset_tested(void)
{
    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    s_state.buttons_tested = s_state.buttons_pressed;
    GLOBAL_INT_RESTORE();
    LOGI("Tested button latch reset\r\n");
}

void usb_gamepad_request_rumble(uint8_t low, uint8_t high, uint16_t duration_ms)
{
    if (!s_dev.active || s_dev.proto != GP_PROTO_XINPUT_360 || s_dev.ep_out == NULL) {
        LOGW("Rumble ignored: current mode is %s (switch to XInput ff/5d/01 for rumble)\r\n",
             s_state.dev_label);
        return;
    }
    s_rumble_low = low;
    s_rumble_high = high;
    s_rumble_dur = duration_ms;
    s_rumble_pending = true;
}

void usb_gamepad_poll(void)
{
    if (!s_dev.active) {
        return;
    }

    uint32_t now = rtos_get_time();

    /* Run Windows/xpad-like string + MS OS 1.0 handshake IMMEDIATELY on connect */
    if (!s_dev.init_sent) {
        s_dev.init_sent = true;
        if (s_dev.proto == GP_PROTO_XINPUT_360) {
            LOGI("=== XInput handshake start ===\r\n");
            gp_do_msos_and_strings(s_dev.hport, s_dev.intf, true);
            if (s_dev.ep_out != NULL) {
                const uint8_t led_p1[3] = {0x01, 0x03, 0x06}; /* P1 LED ON */
                gp_send_out(&s_dev, led_p1, sizeof(led_p1));
            }
            LOGI("=== XInput handshake done ===\r\n");
        } else if (s_dev.proto == GP_PROTO_HID_GENERIC && s_dev.hport != NULL && s_dev.hport->ep0 != NULL) {
            static uint8_t rpt_desc[256] __attribute__((aligned(32)));
            struct usb_setup_packet *setup = &s_dev.hport->setup;
            memset(rpt_desc, 0, sizeof(rpt_desc));
            setup->bmRequestType = USB_REQUEST_DIR_IN | USB_REQUEST_STANDARD | USB_REQUEST_RECIPIENT_INTERFACE;
            setup->bRequest = USB_REQUEST_GET_DESCRIPTOR;
            setup->wValue = (uint16_t)(0x22 << 8);
            setup->wIndex = s_dev.intf;
            setup->wLength = sizeof(rpt_desc);
            int rlen = usbh_control_transfer(s_dev.hport->ep0, setup, rpt_desc);
            LOGI("HID report desc (IF[%u]) ret=%d\r\n", s_dev.intf, rlen);
            if (rlen > 0) {
                for (int off = 0; off < rlen; off += 16) {
                    char line[64];
                    size_t pos = 0;
                    for (int k = 0; k < 16 && (off + k) < rlen; k++) {
                        pos += (size_t)snprintf(line + pos, sizeof(line) - pos, "%02x ", rpt_desc[off + k]);
                    }
                    LOGI("  RPT[%03d]: %s\r\n", off, line);
                }
            }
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
            s_state.raw_len = local_len;
            memcpy(s_state.raw, local_buf, local_len);
            GLOBAL_INT_RESTORE();

            if (s_dev.proto == GP_PROTO_XINPUT_360) {
                gp_parse_xinput(local_buf, local_len);
            } else {
                gp_parse_hid(local_buf, local_len);
            }

            /* Log packet when content changes (throttled for analog noise) */
            bool changed = (local_len != s_dev.last_logged_len) ||
                           (memcmp(local_buf, s_dev.last_logged, local_len) != 0);
            if (changed && (s_state.pkt_count <= 5 || (now - s_dev.last_log_ms) >= 80)) {
                char hex[64];
                gp_hex_summary(local_buf, local_len, hex, sizeof(hex));
                LOGI("PKT#%u len=%u: %s\r\n",
                     (unsigned)s_state.pkt_count, (unsigned)local_len, hex);
                s_dev.last_log_ms = now;
                s_dev.last_logged_len = local_len;
                memcpy(s_dev.last_logged, local_buf, local_len);
            }
        } else if (res < 0) {
            LOGW("IN URB completed with err=%d\r\n", res);
        }
    }

    if (!s_dev.in_inflight) {
        gp_submit_in(&s_dev);
    }
}

void usb_gamepad_on_mount(struct usbh_hubport *hport)
{
    if (usbh_ms_media_get_status()) {
        GLOBAL_INT_DECLARATION();
        GLOBAL_INT_DISABLE();
        s_state.is_msc = true;
        s_state.connected = true;
        s_state.vid = hport->device_desc.idVendor;
        s_state.pid = hport->device_desc.idProduct;
        s_state.speed = hport->speed;
        snprintf(s_state.dev_label, sizeof(s_state.dev_label), "U-Disk %04x:%04x",
                 s_state.vid, s_state.pid);
        GLOBAL_INT_RESTORE();
    } else if (!s_dev.active) {
        GLOBAL_INT_DECLARATION();
        GLOBAL_INT_DISABLE();
        s_state.connected = true;
        s_state.is_msc = false;
        s_state.vid = hport->device_desc.idVendor;
        s_state.pid = hport->device_desc.idProduct;
        s_state.speed = hport->speed;
        snprintf(s_state.dev_label, sizeof(s_state.dev_label), "USB %04x:%04x (unbound)",
                 s_state.vid, s_state.pid);
        GLOBAL_INT_RESTORE();
    }
}

void usb_gamepad_on_unmount(struct usbh_hubport *hport)
{
    (void)hport;
    if (!s_dev.active) {
        GLOBAL_INT_DECLARATION();
        GLOBAL_INT_DISABLE();
        s_state.connected = false;
        s_state.is_msc = false;
        s_state.proto = GP_PROTO_NONE;
        s_state.buttons_pressed = 0;
        snprintf(s_state.dev_label, sizeof(s_state.dev_label), "Disconnected");
        GLOBAL_INT_RESTORE();
    }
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
            LOGI("  Port %u addr=0x%02x speed=%u VID:PID=%04x:%04x bcdUSB=%04x class=%02x/%02x/%02x ifs=%u\r\n",
                 hp->port, hp->dev_addr, hp->speed,
                 hp->device_desc.idVendor, hp->device_desc.idProduct,
                 hp->device_desc.bcdUSB,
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
                for (uint8_t e = 0; e < id->bNumEndpoints; e++) {
                    struct usb_endpoint_descriptor *ep = &intf->altsetting[0].ep[e].ep_desc;
                    LOGI("      EP[%u]: addr=0x%02x attr=0x%02x mps=%u intv=%u\r\n",
                         e, ep->bEndpointAddress, ep->bmAttributes,
                         (unsigned)ep->wMaxPacketSize, ep->bInterval);
                }
            }
        }
    }
}
