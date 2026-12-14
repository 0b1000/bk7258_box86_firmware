#include "app_ui.h"

#include <stdio.h>
#include "lvgl.h"
#include "lcd_backlight.h"

typedef struct {
    lv_obj_t *counter_lbl;
    lv_obj_t *bl_lbl;
    uint32_t click_cnt;
} app_ui_ctx_t;

static app_ui_ctx_t s_ui = {0};

static void app_ui_btn_click_cb(lv_event_t *e)
{
    (void)e;
    s_ui.click_cnt++;
    if (s_ui.counter_lbl != NULL) {
        lv_label_set_text_fmt(s_ui.counter_lbl, "Button clicks: %u", (unsigned int)s_ui.click_cnt);
    }
}

static void app_ui_bl_slider_cb(lv_event_t *e)
{
    lv_obj_t *slider = lv_event_get_target(e);
    int32_t val = lv_slider_get_value(slider);
    if (val < 5) {
        val = 5;
    } else if (val > 100) {
        val = 100;
    }

    (void)bk_lcd_backlight_set_brightness((uint8_t)val);
    if (s_ui.bl_lbl != NULL) {
        lv_label_set_text_fmt(s_ui.bl_lbl, "Backlight: %d%%", (int)val);
    }
}

void app_ui_init(void)
{
    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0B1220), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    /* Top header */
    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "BOX86 App Template");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0xF8FAFC), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 28);

    lv_obj_t *sub = lv_label_create(scr);
    lv_label_set_text(sub, "BK7258 SMP | 480x480 RGB + CHSC5xxx Touch");
    lv_obj_set_style_text_font(sub, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(sub, lv_color_hex(0x94A3B8), 0);
    lv_obj_align(sub, LV_ALIGN_TOP_MID, 0, 66);

    /* Main card */
    lv_obj_t *card = lv_obj_create(scr);
    lv_obj_set_size(card, 420, 260);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 12);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(card, lv_color_hex(0x182238), 0);
    lv_obj_set_style_border_color(card, lv_color_hex(0x334155), 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_radius(card, 14, 0);
    lv_obj_set_style_pad_all(card, 20, 0);

    s_ui.counter_lbl = lv_label_create(card);
    lv_label_set_text(s_ui.counter_lbl, "Button clicks: 0");
    lv_obj_set_style_text_font(s_ui.counter_lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_ui.counter_lbl, lv_color_hex(0x38BDF8), 0);
    lv_obj_align(s_ui.counter_lbl, LV_ALIGN_TOP_MID, 0, 8);

    lv_obj_t *btn = lv_btn_create(card);
    lv_obj_set_size(btn, 220, 52);
    lv_obj_align(btn, LV_ALIGN_TOP_MID, 0, 52);
    lv_obj_set_style_bg_color(btn, lv_color_hex(0x2563EB), 0);
    lv_obj_set_style_radius(btn, 10, 0);
    lv_obj_add_event_cb(btn, app_ui_btn_click_cb, LV_EVENT_CLICKED, NULL);

    lv_obj_t *btn_lbl = lv_label_create(btn);
    lv_label_set_text(btn_lbl, "Tap Me");
    lv_obj_set_style_text_font(btn_lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(btn_lbl, lv_color_hex(0xF8FAFC), 0);
    lv_obj_center(btn_lbl);

    s_ui.bl_lbl = lv_label_create(card);
    lv_label_set_text(s_ui.bl_lbl, "Backlight: 100%");
    lv_obj_set_style_text_font(s_ui.bl_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_ui.bl_lbl, lv_color_hex(0xF8FAFC), 0);
    lv_obj_align(s_ui.bl_lbl, LV_ALIGN_BOTTOM_MID, 0, -44);

    lv_obj_t *slider = lv_slider_create(card);
    lv_obj_set_size(slider, 340, 20);
    lv_obj_align(slider, LV_ALIGN_BOTTOM_MID, 0, -8);
    lv_slider_set_range(slider, 5, 100);
    lv_slider_set_value(slider, 100, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x334155), LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x06B6D4), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0xF8FAFC), LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 6, LV_PART_KNOB);
    lv_obj_add_event_cb(slider, app_ui_bl_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);

    /* Footer hint */
    lv_obj_t *footer = lv_label_create(scr);
    lv_label_set_text(footer, "Edit ap/app_ui.c & ap/ap_main.c to start your project");
    lv_obj_set_style_text_font(footer, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(footer, lv_color_hex(0x64748B), 0);
    lv_obj_align(footer, LV_ALIGN_BOTTOM_MID, 0, -24);
}
