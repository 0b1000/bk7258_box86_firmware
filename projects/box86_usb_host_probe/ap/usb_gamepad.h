#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <components/cherryusb/usbh_core.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 17 standard buttons matching the Gamepad Tester layout */
enum {
    GP_BTN_A = 0,
    GP_BTN_B,
    GP_BTN_X,
    GP_BTN_Y,
    GP_BTN_LB,
    GP_BTN_RB,
    GP_BTN_LT,
    GP_BTN_RT,
    GP_BTN_VIEW,
    GP_BTN_MENU,
    GP_BTN_L3,
    GP_BTN_R3,
    GP_BTN_UP,
    GP_BTN_DOWN,
    GP_BTN_LEFT,
    GP_BTN_RIGHT,
    GP_BTN_HOME,
    GP_BTN_COUNT
};

typedef enum {
    GP_PROTO_NONE = 0,
    GP_PROTO_XINPUT_360,
    GP_PROTO_HID_GENERIC,
} gamepad_proto_t;

typedef struct {
    bool connected;
    bool is_msc;
    gamepad_proto_t proto;
    uint16_t vid;
    uint16_t pid;
    uint8_t speed;
    char dev_label[40];
    uint32_t buttons_pressed;
    uint32_t buttons_tested;
    uint8_t lt; /* 0..255 */
    uint8_t rt; /* 0..255 */
    int16_t lx; /* -32768..32767, +right */
    int16_t ly; /* -32768..32767, +down (Gamepad API convention) */
    int16_t rx;
    int16_t ry;
    uint8_t raw[64];
    uint8_t raw_len;
    uint32_t pkt_count;
    bool rumble_supported;
    char status_line[96];
} gamepad_state_t;

void usb_gamepad_register_drivers(void);
void usb_gamepad_get_state(gamepad_state_t *out);
void usb_gamepad_reset_tested(void);
void usb_gamepad_request_rumble(uint8_t low, uint8_t high, uint16_t duration_ms);
void usb_gamepad_poll(void);
void usb_gamepad_on_mount(struct usbh_hubport *hport);
void usb_gamepad_on_unmount(struct usbh_hubport *hport);
void usb_gamepad_probe_msos(void);
void usb_gamepad_dump_tree(void);

#ifdef __cplusplus
}
#endif
