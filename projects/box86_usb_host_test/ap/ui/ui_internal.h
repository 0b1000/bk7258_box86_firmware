#pragma once

#include "app_ui.h"
#include "usb_gamepad.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

const char *ui_speed_str(uint8_t speed);
lv_obj_t *ui_make_card(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                       lv_coord_t w, lv_coord_t h, uint32_t bg, uint32_t border);
lv_obj_t *ui_make_btn(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                      lv_coord_t w, lv_coord_t h, const char *txt,
                      uint32_t bg, lv_event_cb_t cb, void *user);
void ui_switch_page(app_page_t page);
void ui_reopen_host_cb(lv_event_t *e);
void ui_tab_click_cb(lv_event_t *e);

/* Probe page */
void ui_probe_build(lv_obj_t *page);
void ui_probe_refresh(const usb_probe_info_t *pr);

/* MSC page */
void ui_msc_build(lv_obj_t *page);
void ui_msc_refresh(const usb_msc_info_t *msc);

/* Gamepad page */
void ui_gamepad_build(lv_obj_t *page);
void ui_gamepad_refresh(const gamepad_state_t *gp);

#ifdef __cplusplus
}
#endif
