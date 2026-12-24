#include "ui_internal.h"

#include <stdio.h>

#define STICK_PAD_SIZE 92
#define STICK_DOT_SIZE 12
#define STICK_RADIUS   ((STICK_PAD_SIZE - STICK_DOT_SIZE) / 2 - 4)

static const char *const k_btn_names[GP_BTN_COUNT] = {
    "A", "B", "X", "Y", "LB", "RB",
    "LT", "RT", "View", "Menu", "L3", "R3",
    LV_SYMBOL_UP, LV_SYMBOL_DOWN, LV_SYMBOL_LEFT, LV_SYMBOL_RIGHT, "Home"
};

typedef struct {
    lv_obj_t *sub;
    lv_obj_t *tested;
    lv_obj_t *l_dot;
    lv_obj_t *r_dot;
    lv_obj_t *l_val;
    lv_obj_t *r_val;
    lv_obj_t *lt_bar;
    lv_obj_t *rt_bar;
    lv_obj_t *lt_lbl;
    lv_obj_t *rt_lbl;
    lv_obj_t *pill[GP_BTN_COUNT];
    lv_obj_t *pill_lbl[GP_BTN_COUNT];
    lv_obj_t *raw;
    lv_obj_t *rumble_btn;
} ui_gp_ctx_t;

static ui_gp_ctx_t s_gp = {0};

static void gp_reset_cb(lv_event_t *e)
{
    (void)e;
    usb_gamepad_reset_tested();
}

static void gp_rumble_cb(lv_event_t *e)
{
    (void)e;
    usb_gamepad_request_rumble(180, 180, 220);
}

static lv_obj_t *create_stick_pad(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                                  lv_obj_t **out_dot, lv_obj_t **out_lbl, const char *init_txt)
{
    lv_obj_t *pad = lv_obj_create(parent);
    lv_obj_set_size(pad, STICK_PAD_SIZE, STICK_PAD_SIZE);
    lv_obj_set_pos(pad, x, y);
    lv_obj_clear_flag(pad, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(pad, lv_color_hex(0x0B1220), 0);
    lv_obj_set_style_border_color(pad, lv_color_hex(0x475569), 0);
    lv_obj_set_style_border_width(pad, 2, 0);
    lv_obj_set_style_radius(pad, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(pad, 0, 0);

    lv_obj_t *hl = lv_obj_create(pad);
    lv_obj_set_size(hl, STICK_PAD_SIZE - 16, 1);
    lv_obj_align(hl, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(hl, lv_color_hex(0x1E293B), 0);
    lv_obj_set_style_border_width(hl, 0, 0);

    lv_obj_t *vl = lv_obj_create(pad);
    lv_obj_set_size(vl, 1, STICK_PAD_SIZE - 16);
    lv_obj_align(vl, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(vl, lv_color_hex(0x1E293B), 0);
    lv_obj_set_style_border_width(vl, 0, 0);

    lv_obj_t *dot = lv_obj_create(pad);
    lv_obj_set_size(dot, STICK_DOT_SIZE, STICK_DOT_SIZE);
    lv_obj_align(dot, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(dot, lv_color_hex(0xF8FAFC), 0);
    lv_obj_set_style_border_color(dot, lv_color_hex(0x22C55E), 0);
    lv_obj_set_style_border_width(dot, 2, 0);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    *out_dot = dot;

    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, init_txt);
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(0xCBD5E1), 0);
    lv_obj_set_width(lbl, 118);
    lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(lbl, x - 13, y + STICK_PAD_SIZE + 6);
    *out_lbl = lbl;
    return pad;
}

static void set_stick_dot(lv_obj_t *dot, lv_obj_t *lbl, const char *prefix, int16_t x, int16_t y)
{
    int32_t dx = ((int32_t)x * STICK_RADIUS) / 32767;
    int32_t dy = ((int32_t)y * STICK_RADIUS) / 32767;
    lv_obj_align(dot, LV_ALIGN_CENTER, dx, dy);

    int32_t xi = ((int32_t)x * 100) / 32767;
    int32_t yi = ((int32_t)y * 100) / 32767;
    const char *xs = (xi < 0) ? "-" : "";
    const char *ys = (yi < 0) ? "-" : "";
    int32_t ax = (xi < 0) ? -xi : xi;
    int32_t ay = (yi < 0) ? -yi : yi;
    lv_label_set_text_fmt(lbl, "%s %s%d.%02d, %s%d.%02d",
                          prefix, xs, (int)(ax / 100), (int)(ax % 100),
                          ys, (int)(ay / 100), (int)(ay % 100));
}

void ui_gamepad_build(lv_obj_t *page)
{
    s_gp.sub = lv_label_create(page);
    lv_label_set_text(s_gp.sub, "No gamepad attached");
    lv_obj_set_style_text_font(s_gp.sub, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_gp.sub, lv_color_hex(0x94A3B8), 0);
    lv_obj_set_pos(s_gp.sub, 16, 10);

    lv_obj_t *btn_reset = lv_btn_create(page);
    lv_obj_set_size(btn_reset, 68, 24);
    lv_obj_set_pos(btn_reset, 398, 4);
    lv_obj_set_style_bg_color(btn_reset, lv_color_hex(0x1E293B), 0);
    lv_obj_set_style_border_color(btn_reset, lv_color_hex(0x475569), 0);
    lv_obj_set_style_border_width(btn_reset, 1, 0);
    lv_obj_set_style_radius(btn_reset, 6, 0);
    lv_obj_add_event_cb(btn_reset, gp_reset_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *rl = lv_label_create(btn_reset);
    lv_label_set_text(rl, "Reset");
    lv_obj_set_style_text_font(rl, &lv_font_montserrat_12, 0);
    lv_obj_center(rl);

    /* Sticks */
    lv_obj_t *sticks = ui_make_card(page, 14, 34, 452, 138, 0x111827, 0x1F2937);
    create_stick_pad(sticks, 64, 12, &s_gp.l_dot, &s_gp.l_val, "L 0.00, 0.00");
    create_stick_pad(sticks, 296, 12, &s_gp.r_dot, &s_gp.r_val, "R 0.00, 0.00");
    lv_obj_t *sh = lv_label_create(sticks);
    lv_label_set_text(sh, "STICKS");
    lv_obj_set_style_text_font(sh, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(sh, lv_color_hex(0x64748B), 0);
    lv_obj_align(sh, LV_ALIGN_CENTER, 0, -4);

    /* Triggers */
    lv_obj_t *trigs = ui_make_card(page, 14, 180, 452, 54, 0x111827, 0x1F2937);
    s_gp.lt_lbl = lv_label_create(trigs);
    lv_label_set_text(s_gp.lt_lbl, "LT   0%");
    lv_obj_set_style_text_font(s_gp.lt_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_gp.lt_lbl, lv_color_hex(0xE2E8F0), 0);
    lv_obj_set_pos(s_gp.lt_lbl, 16, 8);

    s_gp.lt_bar = lv_bar_create(trigs);
    lv_obj_set_size(s_gp.lt_bar, 194, 14);
    lv_obj_set_pos(s_gp.lt_bar, 16, 28);
    lv_bar_set_range(s_gp.lt_bar, 0, 100);
    lv_obj_set_style_bg_color(s_gp.lt_bar, lv_color_hex(0x1E293B), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_gp.lt_bar, lv_color_hex(0x22C55E), LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_gp.lt_bar, 5, LV_PART_MAIN);
    lv_obj_set_style_radius(s_gp.lt_bar, 5, LV_PART_INDICATOR);

    s_gp.rt_lbl = lv_label_create(trigs);
    lv_label_set_text(s_gp.rt_lbl, "RT   0%");
    lv_obj_set_style_text_font(s_gp.rt_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_gp.rt_lbl, lv_color_hex(0xE2E8F0), 0);
    lv_obj_set_pos(s_gp.rt_lbl, 240, 8);

    s_gp.rt_bar = lv_bar_create(trigs);
    lv_obj_set_size(s_gp.rt_bar, 194, 14);
    lv_obj_set_pos(s_gp.rt_bar, 240, 28);
    lv_bar_set_range(s_gp.rt_bar, 0, 100);
    lv_obj_set_style_bg_color(s_gp.rt_bar, lv_color_hex(0x1E293B), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_gp.rt_bar, lv_color_hex(0x22C55E), LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_gp.rt_bar, 5, LV_PART_MAIN);
    lv_obj_set_style_radius(s_gp.rt_bar, 5, LV_PART_INDICATOR);

    /* 17-button grid */
    lv_obj_t *btns = ui_make_card(page, 14, 242, 452, 152, 0x111827, 0x1F2937);
    lv_obj_t *bh = lv_label_create(btns);
    lv_label_set_text(bh, "Buttons - One press counts as tested");
    lv_obj_set_style_text_font(bh, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(bh, lv_color_hex(0x94A3B8), 0);
    lv_obj_set_pos(bh, 14, 8);

    s_gp.tested = lv_label_create(btns);
    lv_label_set_text(s_gp.tested, "0 / 17");
    lv_obj_set_style_text_font(s_gp.tested, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_gp.tested, lv_color_hex(0x4ADE80), 0);
    lv_obj_set_pos(s_gp.tested, 392, 6);

    const int row_counts[3] = {6, 6, 5};
    int idx = 0;
    for (int r = 0; r < 3; r++) {
        int cols = row_counts[r];
        int gap = 8;
        int w = (424 - gap * (cols - 1)) / cols;
        int h = 32;
        int y = 32 + r * (h + 7);
        for (int c = 0; c < cols && idx < GP_BTN_COUNT; c++, idx++) {
            int x = 14 + c * (w + gap);
            lv_obj_t *pill = lv_obj_create(btns);
            lv_obj_set_size(pill, w, h);
            lv_obj_set_pos(pill, x, y);
            lv_obj_clear_flag(pill, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_style_bg_color(pill, lv_color_hex(0x1E293B), 0);
            lv_obj_set_style_border_color(pill, lv_color_hex(0x334155), 0);
            lv_obj_set_style_border_width(pill, 2, 0);
            lv_obj_set_style_radius(pill, 8, 0);
            lv_obj_set_style_pad_all(pill, 0, 0);

            lv_obj_t *lbl = lv_label_create(pill);
            lv_label_set_text(lbl, k_btn_names[idx]);
            lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
            lv_obj_set_style_text_color(lbl, lv_color_hex(0x94A3B8), 0);
            lv_obj_center(lbl);

            s_gp.pill[idx] = pill;
            s_gp.pill_lbl[idx] = lbl;
        }
    }

    /* Footer */
    s_gp.raw = lv_label_create(page);
    lv_obj_set_width(s_gp.raw, 344);
    lv_label_set_long_mode(s_gp.raw, LV_LABEL_LONG_CLIP);
    lv_label_set_text(s_gp.raw, "Waiting for USB report...");
    lv_obj_set_style_text_font(s_gp.raw, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_gp.raw, lv_color_hex(0x64748B), 0);
    lv_obj_set_pos(s_gp.raw, 16, 408);

    s_gp.rumble_btn = lv_btn_create(page);
    lv_obj_set_size(s_gp.rumble_btn, 96, 28);
    lv_obj_set_pos(s_gp.rumble_btn, 370, 400);
    lv_obj_set_style_bg_color(s_gp.rumble_btn, lv_color_hex(0x0D9488), 0);
    lv_obj_set_style_radius(s_gp.rumble_btn, 8, 0);
    lv_obj_add_state(s_gp.rumble_btn, LV_STATE_DISABLED);
    lv_obj_add_event_cb(s_gp.rumble_btn, gp_rumble_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *rml = lv_label_create(s_gp.rumble_btn);
    lv_label_set_text(rml, "Rumble");
    lv_obj_set_style_text_font(rml, &lv_font_montserrat_12, 0);
    lv_obj_center(rml);
}

void ui_gamepad_refresh(const gamepad_state_t *gp)
{
    lv_label_set_text(s_gp.sub, gp->connected ? gp->dev_label : "No gamepad attached");

    set_stick_dot(s_gp.l_dot, s_gp.l_val, "L", gp->lx, gp->ly);
    set_stick_dot(s_gp.r_dot, s_gp.r_val, "R", gp->rx, gp->ry);

    int lt_pct = ((int)gp->lt * 100) / 255;
    int rt_pct = ((int)gp->rt * 100) / 255;
    lv_bar_set_value(s_gp.lt_bar, lt_pct, LV_ANIM_OFF);
    lv_bar_set_value(s_gp.rt_bar, rt_pct, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_gp.lt_lbl, "LT %3d%%", lt_pct);
    lv_label_set_text_fmt(s_gp.rt_lbl, "RT %3d%%", rt_pct);

    int tested_cnt = 0;
    for (int i = 0; i < GP_BTN_COUNT; i++) {
        uint32_t mask = (1u << i);
        bool pressed = (gp->buttons_pressed & mask) != 0;
        bool tested = (gp->buttons_tested & mask) != 0;
        if (tested) {
            tested_cnt++;
        }
        if (pressed) {
            lv_obj_set_style_bg_color(s_gp.pill[i], lv_color_hex(0x22C55E), 0);
            lv_obj_set_style_border_color(s_gp.pill[i], lv_color_hex(0x86EFAC), 0);
            lv_obj_set_style_text_color(s_gp.pill_lbl[i], lv_color_hex(0x052E16), 0);
        } else if (tested) {
            lv_obj_set_style_bg_color(s_gp.pill[i], lv_color_hex(0x0F3D24), 0);
            lv_obj_set_style_border_color(s_gp.pill[i], lv_color_hex(0x22C55E), 0);
            lv_obj_set_style_text_color(s_gp.pill_lbl[i], lv_color_hex(0x4ADE80), 0);
        } else {
            lv_obj_set_style_bg_color(s_gp.pill[i], lv_color_hex(0x1E293B), 0);
            lv_obj_set_style_border_color(s_gp.pill[i], lv_color_hex(0x334155), 0);
            lv_obj_set_style_text_color(s_gp.pill_lbl[i], lv_color_hex(0x94A3B8), 0);
        }
    }
    lv_label_set_text_fmt(s_gp.tested, "%d / %d", tested_cnt, GP_BTN_COUNT);

    if (gp->raw_len > 0) {
        char hex[40];
        size_t pos = 0;
        uint8_t n = (gp->raw_len > 10) ? 10 : gp->raw_len;
        for (uint8_t i = 0; i < n && pos + 4 < sizeof(hex); i++) {
            pos += (size_t)snprintf(hex + pos, sizeof(hex) - pos, "%02x ", gp->raw[i]);
        }
        if (pos > 0) {
            hex[pos - 1] = '\0';
        }
        lv_label_set_text_fmt(s_gp.raw, "#%u (%uB): %s",
                              (unsigned)gp->pkt_count, (unsigned)gp->raw_len, hex);
    } else if (gp->connected && gp->proto == GP_PROTO_HID_GENERIC) {
        lv_label_set_text(s_gp.raw, "HID mode (no rumble). Replug for XInput.");
    } else {
        lv_label_set_text(s_gp.raw, "Waiting for USB report...");
    }

    if (gp->rumble_supported) {
        lv_obj_clear_state(s_gp.rumble_btn, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(s_gp.rumble_btn, LV_STATE_DISABLED);
    }
}
