#include "app_ui.h"

#include <stdio.h>
#include <string.h>
#include <os/os.h>
#include "lvgl.h"

typedef struct {
    lv_obj_t *state_badge;
    lv_obj_t *state_lbl;
    lv_obj_t *dev_lbl;
    lv_obj_t *msc_lbl;
    lv_obj_t *regs_lbl;
    lv_obj_t *hint_lbl;
} app_ui_ctx_t;

static app_ui_ctx_t s_ui = {0};
static usb_host_ui_snapshot_t s_pending = {
    .state = "Initializing...",
    .dev_info = "Device: waiting...",
    .msc_info = "MSC: not ready",
    .regs_info = "DEVCTL=-- POWER=-- FRAME=--",
    .state_color = 0x64748B,
};
static bool s_dirty = true;

extern void app_usb_request_action(int action);

static void app_ui_btn_reopen_cb(lv_event_t *e)
{
    (void)e;
    app_usb_request_action(1); /* reopen host */
}

static void app_ui_btn_msc_cb(lv_event_t *e)
{
    (void)e;
    app_usb_request_action(2); /* probe msc / fatfs */
}

static void app_ui_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    if (!s_dirty) {
        return;
    }
    usb_host_ui_snapshot_t snap;
    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    snap = s_pending;
    s_dirty = false;
    GLOBAL_INT_RESTORE();

    if (s_ui.state_badge != NULL) {
        lv_obj_set_style_bg_color(s_ui.state_badge, lv_color_hex(snap.state_color), 0);
    }
    if (s_ui.state_lbl != NULL) {
        lv_label_set_text(s_ui.state_lbl, snap.state);
    }
    if (s_ui.dev_lbl != NULL) {
        lv_label_set_text(s_ui.dev_lbl, snap.dev_info);
    }
    if (s_ui.msc_lbl != NULL) {
        lv_label_set_text(s_ui.msc_lbl, snap.msc_info);
    }
    if (s_ui.regs_lbl != NULL) {
        lv_label_set_text(s_ui.regs_lbl, snap.regs_info);
    }
}

void app_ui_update_snapshot(const usb_host_ui_snapshot_t *snap)
{
    if (snap == NULL) {
        return;
    }
    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    s_pending = *snap;
    s_dirty = true;
    GLOBAL_INT_RESTORE();
}

void app_ui_init(void)
{
    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0B1220), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "BOX86 USB Host Test");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0xF8FAFC), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 24);

    lv_obj_t *sub = lv_label_create(scr);
    lv_label_set_text(sub, "BK7258 MUSB Host | MSC / U-Disk Probe");
    lv_obj_set_style_text_font(sub, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(sub, lv_color_hex(0x94A3B8), 0);
    lv_obj_align(sub, LV_ALIGN_TOP_MID, 0, 58);

    lv_obj_t *card = lv_obj_create(scr);
    lv_obj_set_size(card, 432, 260);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(card, lv_color_hex(0x182238), 0);
    lv_obj_set_style_border_color(card, lv_color_hex(0x334155), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_radius(card, 14, 0);
    lv_obj_set_style_pad_all(card, 18, 0);

    s_ui.state_badge = lv_obj_create(card);
    lv_obj_set_size(s_ui.state_badge, 392, 46);
    lv_obj_align(s_ui.state_badge, LV_ALIGN_TOP_MID, 0, 2);
    lv_obj_clear_flag(s_ui.state_badge, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_ui.state_badge, lv_color_hex(0x475569), 0);
    lv_obj_set_style_border_width(s_ui.state_badge, 0, 0);
    lv_obj_set_style_radius(s_ui.state_badge, 10, 0);

    s_ui.state_lbl = lv_label_create(s_ui.state_badge);
    lv_label_set_text(s_ui.state_lbl, "Initializing...");
    lv_obj_set_style_text_font(s_ui.state_lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_ui.state_lbl, lv_color_hex(0xF8FAFC), 0);
    lv_obj_center(s_ui.state_lbl);

    s_ui.dev_lbl = lv_label_create(card);
    lv_obj_set_width(s_ui.dev_lbl, 392);
    lv_label_set_long_mode(s_ui.dev_lbl, LV_LABEL_LONG_WRAP);
    lv_label_set_text(s_ui.dev_lbl, "Device: waiting...");
    lv_obj_set_style_text_font(s_ui.dev_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_ui.dev_lbl, lv_color_hex(0xE2E8F0), 0);
    lv_obj_align(s_ui.dev_lbl, LV_ALIGN_TOP_LEFT, 2, 64);

    s_ui.msc_lbl = lv_label_create(card);
    lv_obj_set_width(s_ui.msc_lbl, 392);
    lv_label_set_long_mode(s_ui.msc_lbl, LV_LABEL_LONG_WRAP);
    lv_label_set_text(s_ui.msc_lbl, "MSC: not ready");
    lv_obj_set_style_text_font(s_ui.msc_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_ui.msc_lbl, lv_color_hex(0x38BDF8), 0);
    lv_obj_align(s_ui.msc_lbl, LV_ALIGN_TOP_LEFT, 2, 120);

    s_ui.regs_lbl = lv_label_create(card);
    lv_obj_set_width(s_ui.regs_lbl, 392);
    lv_label_set_long_mode(s_ui.regs_lbl, LV_LABEL_LONG_WRAP);
    lv_label_set_text(s_ui.regs_lbl, "DEVCTL=-- POWER=-- FRAME=--");
    lv_obj_set_style_text_font(s_ui.regs_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_ui.regs_lbl, lv_color_hex(0x94A3B8), 0);
    lv_obj_align(s_ui.regs_lbl, LV_ALIGN_TOP_LEFT, 2, 180);

    /* Action buttons */
    lv_obj_t *btn_reopen = lv_btn_create(scr);
    lv_obj_set_size(btn_reopen, 200, 48);
    lv_obj_align(btn_reopen, LV_ALIGN_BOTTOM_LEFT, 24, -46);
    lv_obj_set_style_bg_color(btn_reopen, lv_color_hex(0x2563EB), 0);
    lv_obj_set_style_radius(btn_reopen, 10, 0);
    lv_obj_add_event_cb(btn_reopen, app_ui_btn_reopen_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *r_lbl = lv_label_create(btn_reopen);
    lv_label_set_text(r_lbl, "Reopen Host");
    lv_obj_set_style_text_font(r_lbl, &lv_font_montserrat_16, 0);
    lv_obj_center(r_lbl);

    lv_obj_t *btn_msc = lv_btn_create(scr);
    lv_obj_set_size(btn_msc, 200, 48);
    lv_obj_align(btn_msc, LV_ALIGN_BOTTOM_RIGHT, -24, -46);
    lv_obj_set_style_bg_color(btn_msc, lv_color_hex(0x0D9488), 0);
    lv_obj_set_style_radius(btn_msc, 10, 0);
    lv_obj_add_event_cb(btn_msc, app_ui_btn_msc_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *m_lbl = lv_label_create(btn_msc);
    lv_label_set_text(m_lbl, "Probe MSC");
    lv_obj_set_style_text_font(m_lbl, &lv_font_montserrat_16, 0);
    lv_obj_center(m_lbl);

    s_ui.hint_lbl = lv_label_create(scr);
    lv_label_set_text(s_ui.hint_lbl, "CLI: app status | reopen | lsusb | msc");
    lv_obj_set_style_text_font(s_ui.hint_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_ui.hint_lbl, lv_color_hex(0x64748B), 0);
    lv_obj_align(s_ui.hint_lbl, LV_ALIGN_BOTTOM_MID, 0, -16);

    lv_timer_create(app_ui_timer_cb, 200, NULL);
}
