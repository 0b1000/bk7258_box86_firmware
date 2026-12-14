#include "ft_ui.h"

#include <stdio.h>
#include <string.h>
#include <os/os.h>
#include <os/mem.h>
#include <components/log.h>
#include "lvgl.h"

#define TAG "ft_ui"

#define FT_UI_WIDTH                 480
#define FT_UI_HEIGHT                480
#define FT_UI_TOP_BAR_H             48
#define FT_UI_BOT_BAR_H             56
#define FT_UI_CONTENT_H             (FT_UI_HEIGHT - FT_UI_TOP_BAR_H - FT_UI_BOT_BAR_H)

#define FT_UI_TIMER_PERIOD_MS       100U
#define FT_UI_DIRTY_ALL_MASK        ((1U << FT_ITEM_MAX) - 1U)
#define FT_UI_DIRTY_SUMMARY_BIT     (1U << FT_ITEM_MAX)

#define FT_UI_TOUCH_PAD_X           10
#define FT_UI_TOUCH_PAD_Y           110
#define FT_UI_TOUCH_PAD_W           460
#define FT_UI_TOUCH_PAD_H           260

#define FT_UI_CAM_PREV_W            320
#define FT_UI_CAM_PREV_H            240

/* Color palette */
#define FT_COL_BG_SCREEN            0x0B1220
#define FT_COL_BG_BAR               0x111A2E
#define FT_COL_BG_PANEL             0x182238
#define FT_COL_BORDER_MUTED         0x334155
#define FT_COL_TEXT_PRIMARY         0xF8FAFC
#define FT_COL_TEXT_SECONDARY       0x94A3B8
#define FT_COL_ACCENT_BLUE          0x2563EB
#define FT_COL_ACCENT_CYAN          0x06B6D4
#define FT_COL_WARN_BG              0x451A03
#define FT_COL_WARN_BORDER          0xF59E0B
#define FT_COL_WARN_TEXT            0xFCD34D

#define FT_COL_WAIT_BG              0x1E293B
#define FT_COL_WAIT_BD              0x475569
#define FT_COL_RUN_BG               0x172554
#define FT_COL_RUN_BD               0x38BDF8
#define FT_COL_PASS_BG              0x14532D
#define FT_COL_PASS_BD              0x22C55E
#define FT_COL_FAIL_BG              0x7F1D1D
#define FT_COL_FAIL_BD              0xEF4444

typedef struct {
    bool initialized;
    volatile uint32_t dirty_mask;

    lv_timer_t *refresh_timer;
    lv_timer_t *bl_restore_timer;
    uint8_t bl_restore_pct;

    ft_item_t active_page;
    bool prev_auto_running;
    uint32_t sub_tick_cnt;

    /* Worker guards for blocking single-item tests */
    volatile bool sd_task_busy;
    volatile bool audio_loop_busy;

    /* Root containers */
    lv_obj_t *scr;
    lv_obj_t *dash_cont;
    lv_obj_t *sub_cont;

    /* Dashboard widgets */
    lv_obj_t *dash_summary_lbl;
    lv_obj_t *dash_vbat_lbl;
    lv_obj_t *card_btns[FT_ITEM_MAX];
    lv_obj_t *card_state_lbls[FT_ITEM_MAX];
    lv_obj_t *card_detail_lbls[FT_ITEM_MAX];
    lv_obj_t *btn_auto;
    lv_obj_t *btn_auto_lbl;

    /* Subpage common chrome */
    lv_obj_t *sub_title_lbl;
    lv_obj_t *sub_state_badge;
    lv_obj_t *sub_state_lbl;
    lv_obj_t *sub_content;

    /* LCD & BL subpage */
    lv_obj_t *lcd_bl_slider;
    lv_obj_t *lcd_bl_val_lbl;
    lv_obj_t *lcd_pattern_lbl;
    lv_obj_t *lcd_status_lbl;
    lv_obj_t *pattern_overlay;
    lv_obj_t *pattern_bars[8];
    ft_lcd_pattern_t pattern_cur;

    /* Touch subpage */
    lv_obj_t *touch_canvas;
    uint16_t *touch_buf;
    lv_obj_t *touch_info_lbl;
    lv_obj_t *touch_zone_lbls[4];
    bool touch_has_prev;
    lv_point_t touch_prev_pt;

    /* TF Card subpage */
    lv_obj_t *tf_cd_lbl;
    lv_obj_t *tf_cap_lbl;
    lv_obj_t *tf_speed_lbl;
    lv_obj_t *tf_detail_lbl;

    /* Audio subpage */
    lv_obj_t *aud_vol_slider;
    lv_obj_t *aud_vol_lbl;
    lv_obj_t *aud_state_lbl;
    lv_obj_t *aud_metrics_lbl;
    lv_obj_t *aud_detail_lbl;

    /* Camera subpage */
    lv_obj_t *cam_img;
    lv_obj_t *cam_placeholder_lbl;
    lv_obj_t *cam_meta_lbl;
    lv_obj_t *cam_detail_lbl;
    lv_obj_t *cam_mirror_btn;
    lv_obj_t *cam_mirror_lbl;
    uint16_t *cam_buf;
    lv_img_dsc_t cam_img_dsc;
    uint32_t cam_last_frame_id;

    /* Battery subpage */
    lv_obj_t *bat_adc_lbl;
    lv_obj_t *bat_vbat_lbl;
    lv_obj_t *bat_gpio_lbl;
    lv_obj_t *bat_detail_lbl;

    /* Wi-Fi subpage */
    lv_obj_t *wifi_mac_lbl;
    lv_obj_t *wifi_sum_lbl;
    lv_obj_t *wifi_ap_lbls[FT_WIFI_MAX_TOP_APS];

    /* BLE subpage */
    lv_obj_t *ble_mac_lbl;
    lv_obj_t *ble_sum_lbl;
    lv_obj_t *ble_best_lbl;
    lv_obj_t *ble_detail_lbl;

    /* USB / Info subpage */
    lv_obj_t *usb_state_lbl;
    lv_obj_t *usb_mem_lbl;
    lv_obj_t *usb_sys_lbl;
    lv_obj_t *usb_mac_lbl;
} ft_ui_ctx_t;

static ft_ui_ctx_t s_ui = {0};

static const char *const s_ui_item_titles[FT_ITEM_MAX] = {
    [FT_ITEM_LCD_BL]   = "LCD & BL",
    [FT_ITEM_TOUCH]    = "Touch",
    [FT_ITEM_SDCARD]   = "TF Card",
    [FT_ITEM_AUDIO]    = "Audio",
    [FT_ITEM_CAMERA]   = "Camera",
    [FT_ITEM_BATTERY]  = "Battery",
    [FT_ITEM_WIFI]     = "Wi-Fi",
    [FT_ITEM_BLE]      = "BLE",
    [FT_ITEM_USB_INFO] = "USB / Info",
};

static void ft_ui_open_subpage(ft_item_t item);
static void ft_ui_leave_subpage(void);
static void ft_ui_refresh_subpage(ft_item_t item);

/* ============================================================================
 * Styling & Small Helpers
 * ========================================================================== */

static void ft_ui_get_state_colors(ft_state_t state, lv_color_t *bg, lv_color_t *bd, const char **tag)
{
    switch (state) {
    case FT_STATE_RUNNING:
        *bg = lv_color_hex(FT_COL_RUN_BG);
        *bd = lv_color_hex(FT_COL_RUN_BD);
        *tag = "RUN";
        break;
    case FT_STATE_PASS:
        *bg = lv_color_hex(FT_COL_PASS_BG);
        *bd = lv_color_hex(FT_COL_PASS_BD);
        *tag = "PASS";
        break;
    case FT_STATE_FAIL:
        *bg = lv_color_hex(FT_COL_FAIL_BG);
        *bd = lv_color_hex(FT_COL_FAIL_BD);
        *tag = "FAIL";
        break;
    case FT_STATE_WAIT:
    default:
        *bg = lv_color_hex(FT_COL_WAIT_BG);
        *bd = lv_color_hex(FT_COL_WAIT_BD);
        *tag = "WAIT";
        break;
    }
}

static lv_obj_t *ft_ui_make_btn(lv_obj_t *parent, lv_coord_t w, lv_coord_t h,
                                const char *text, const lv_font_t *font,
                                uint32_t bg_hex, uint32_t bd_hex,
                                lv_event_cb_t cb, void *user_data)
{
    lv_obj_t *btn = lv_btn_create(parent);
    lv_obj_set_size(btn, w, h);
    lv_obj_set_style_bg_color(btn, lv_color_hex(bg_hex), 0);
    lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(btn, lv_color_hex(bd_hex), 0);
    lv_obj_set_style_border_width(btn, 2, 0);
    lv_obj_set_style_radius(btn, 10, 0);
    lv_obj_set_style_shadow_width(btn, 0, 0);
    lv_obj_set_style_pad_all(btn, 4, 0);
    if (cb != NULL) {
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, user_data);
    }

    lv_obj_t *lbl = lv_label_create(btn);
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(FT_COL_TEXT_PRIMARY), 0);
    lv_obj_center(lbl);
    return btn;
}

static lv_obj_t *ft_ui_make_panel(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                                  lv_coord_t w, lv_coord_t h)
{
    lv_obj_t *panel = lv_obj_create(parent);
    lv_obj_set_pos(panel, x, y);
    lv_obj_set_size(panel, w, h);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(panel, lv_color_hex(FT_COL_BG_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(FT_COL_BORDER_MUTED), 0);
    lv_obj_set_style_border_width(panel, 1, 0);
    lv_obj_set_style_radius(panel, 10, 0);
    lv_obj_set_style_pad_all(panel, 10, 0);
    return panel;
}

static lv_obj_t *ft_ui_make_label(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                                  lv_coord_t w, const char *text,
                                  const lv_font_t *font, uint32_t color_hex)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_obj_set_pos(lbl, x, y);
    if (w > 0) {
        lv_obj_set_width(lbl, w);
    }
    lv_label_set_text(lbl, text);
    lv_obj_set_style_text_font(lbl, font, 0);
    lv_obj_set_style_text_color(lbl, lv_color_hex(color_hex), 0);
    return lbl;
}

static void ft_ui_clear_sub_ptrs(void)
{
    s_ui.sub_tick_cnt = 0;

    s_ui.lcd_bl_slider = NULL;
    s_ui.lcd_bl_val_lbl = NULL;
    s_ui.lcd_pattern_lbl = NULL;
    s_ui.lcd_status_lbl = NULL;

    s_ui.touch_canvas = NULL;
    s_ui.touch_info_lbl = NULL;
    for (int i = 0; i < 4; i++) {
        s_ui.touch_zone_lbls[i] = NULL;
    }
    s_ui.touch_has_prev = false;

    s_ui.tf_cd_lbl = NULL;
    s_ui.tf_cap_lbl = NULL;
    s_ui.tf_speed_lbl = NULL;
    s_ui.tf_detail_lbl = NULL;

    s_ui.aud_vol_slider = NULL;
    s_ui.aud_vol_lbl = NULL;
    s_ui.aud_state_lbl = NULL;
    s_ui.aud_metrics_lbl = NULL;
    s_ui.aud_detail_lbl = NULL;

    s_ui.cam_img = NULL;
    s_ui.cam_placeholder_lbl = NULL;
    s_ui.cam_meta_lbl = NULL;
    s_ui.cam_detail_lbl = NULL;
    s_ui.cam_mirror_btn = NULL;
    s_ui.cam_mirror_lbl = NULL;
    s_ui.cam_last_frame_id = 0;

    s_ui.bat_adc_lbl = NULL;
    s_ui.bat_vbat_lbl = NULL;
    s_ui.bat_gpio_lbl = NULL;
    s_ui.bat_detail_lbl = NULL;

    s_ui.wifi_mac_lbl = NULL;
    s_ui.wifi_sum_lbl = NULL;
    for (int i = 0; i < FT_WIFI_MAX_TOP_APS; i++) {
        s_ui.wifi_ap_lbls[i] = NULL;
    }

    s_ui.ble_mac_lbl = NULL;
    s_ui.ble_sum_lbl = NULL;
    s_ui.ble_best_lbl = NULL;
    s_ui.ble_detail_lbl = NULL;

    s_ui.usb_state_lbl = NULL;
    s_ui.usb_mem_lbl = NULL;
    s_ui.usb_sys_lbl = NULL;
    s_ui.usb_mac_lbl = NULL;
}

static void ft_ui_free_touch_buf(void)
{
    if (s_ui.touch_buf != NULL) {
        psram_free(s_ui.touch_buf);
        s_ui.touch_buf = NULL;
    }
}

static void ft_ui_free_cam_buf(void)
{
    if (s_ui.cam_buf != NULL) {
        psram_free(s_ui.cam_buf);
        s_ui.cam_buf = NULL;
    }
    memset(&s_ui.cam_img_dsc, 0, sizeof(s_ui.cam_img_dsc));
}

/* ============================================================================
 * Background Worker Helpers for Blocking Single-Item Tests
 * ========================================================================== */

static void ft_ui_sd_worker_thread(beken_thread_arg_t arg)
{
    (void)arg;
    ft_sdcard_run_test();
    s_ui.sd_task_busy = false;
    ft_ui_notify_update(FT_ITEM_SDCARD);
    rtos_delete_thread(NULL);
}

static void ft_ui_audio_loop_worker_thread(beken_thread_arg_t arg)
{
    (void)arg;
    ft_audio_run_loopback_test();
    s_ui.audio_loop_busy = false;
    ft_ui_notify_update(FT_ITEM_AUDIO);
    rtos_delete_thread(NULL);
}

/* ============================================================================
 * Dashboard Refresh & Callbacks
 * ========================================================================== */

static void ft_ui_refresh_dashboard(uint32_t item_mask)
{
    ft_summary_t sum;
    if (ft_manager_get_summary(&sum) == BK_OK) {
        if (s_ui.dash_summary_lbl != NULL) {
            lv_label_set_text_fmt(s_ui.dash_summary_lbl, "PASS %u/9 | FAIL %u",
                                  sum.pass_cnt, sum.fail_cnt);
        }

        if (s_ui.btn_auto != NULL && s_ui.btn_auto_lbl != NULL) {
            if (sum.auto_running) {
                lv_label_set_text(s_ui.btn_auto_lbl, "Auto Running...");
                lv_obj_set_style_bg_color(s_ui.btn_auto, lv_color_hex(FT_COL_RUN_BG), 0);
                lv_obj_set_style_border_color(s_ui.btn_auto, lv_color_hex(FT_COL_RUN_BD), 0);
            } else {
                lv_label_set_text(s_ui.btn_auto_lbl, "Auto Check");
                lv_obj_set_style_bg_color(s_ui.btn_auto, lv_color_hex(FT_COL_ACCENT_BLUE), 0);
                lv_obj_set_style_border_color(s_ui.btn_auto, lv_color_hex(0x60A5FA), 0);
            }
        }

        for (int i = 0; i < FT_ITEM_MAX; i++) {
            if ((item_mask & (1U << i)) == 0U || s_ui.card_btns[i] == NULL) {
                continue;
            }
            const ft_item_result_t *res = &sum.items[i];
            lv_color_t bg, bd;
            const char *tag = NULL;
            ft_ui_get_state_colors(res->state, &bg, &bd, &tag);

            lv_obj_set_style_bg_color(s_ui.card_btns[i], bg, 0);
            lv_obj_set_style_border_color(s_ui.card_btns[i], bd, 0);

            if (s_ui.card_state_lbls[i] != NULL) {
                lv_label_set_text(s_ui.card_state_lbls[i], tag);
                lv_obj_set_style_text_color(s_ui.card_state_lbls[i], bd, 0);
            }
            if (s_ui.card_detail_lbls[i] != NULL) {
                lv_label_set_text(s_ui.card_detail_lbls[i], res->detail);
            }
        }
    }

    if (s_ui.dash_vbat_lbl != NULL) {
        ft_power_info_t pwr;
        if (ft_power_get_info(&pwr) == BK_OK && pwr.valid) {
            lv_label_set_text_fmt(s_ui.dash_vbat_lbl, "VBAT %u.%02uV",
                                  (unsigned int)(pwr.vbat_mv / 1000U),
                                  (unsigned int)((pwr.vbat_mv % 1000U) / 10U));
        } else {
            lv_label_set_text(s_ui.dash_vbat_lbl, "VBAT --.--V");
        }
    }
}

static void ft_ui_card_click_cb(lv_event_t *e)
{
    ft_item_t item = (ft_item_t)(uintptr_t)lv_event_get_user_data(e);
    ft_ui_open_subpage(item);
}

static void ft_ui_auto_check_click_cb(lv_event_t *e)
{
    (void)e;
    if (!ft_manager_is_auto_running()) {
        bk_err_t ret = ft_manager_start_auto_check();
        if (ret == BK_OK) {
            ft_ui_notify_update(FT_ITEM_MAX);
        }
    }
}

static void ft_ui_reset_all_click_cb(lv_event_t *e)
{
    (void)e;
    ft_manager_reset_all();
    ft_display_run_touch_reset();
    s_ui.touch_has_prev = false;
    ft_ui_notify_update(FT_ITEM_MAX);
}

static void ft_ui_build_dashboard(void)
{
    s_ui.dash_cont = lv_obj_create(s_ui.scr);
    lv_obj_set_pos(s_ui.dash_cont, 0, 0);
    lv_obj_set_size(s_ui.dash_cont, FT_UI_WIDTH, FT_UI_HEIGHT);
    lv_obj_clear_flag(s_ui.dash_cont, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_ui.dash_cont, lv_color_hex(FT_COL_BG_SCREEN), 0);
    lv_obj_set_style_border_width(s_ui.dash_cont, 0, 0);
    lv_obj_set_style_pad_all(s_ui.dash_cont, 0, 0);

    /* Top Status Bar (48px) */
    lv_obj_t *top_bar = lv_obj_create(s_ui.dash_cont);
    lv_obj_set_pos(top_bar, 0, 0);
    lv_obj_set_size(top_bar, FT_UI_WIDTH, FT_UI_TOP_BAR_H);
    lv_obj_clear_flag(top_bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(top_bar, lv_color_hex(FT_COL_BG_BAR), 0);
    lv_obj_set_style_border_width(top_bar, 0, 0);
    lv_obj_set_style_radius(top_bar, 0, 0);
    lv_obj_set_style_pad_all(top_bar, 0, 0);

    ft_ui_make_label(top_bar, 10, 13, 185, "BOX86 Factory Test",
                     &lv_font_montserrat_16, FT_COL_TEXT_PRIMARY);

    s_ui.dash_summary_lbl = ft_ui_make_label(top_bar, 198, 15, 165, "PASS 0/9 | FAIL 0",
                                             &lv_font_montserrat_14, FT_COL_ACCENT_CYAN);

    s_ui.dash_vbat_lbl = ft_ui_make_label(top_bar, 366, 15, 106, "VBAT --.--V",
                                          &lv_font_montserrat_14, FT_COL_WARN_TEXT);
    lv_obj_set_style_text_align(s_ui.dash_vbat_lbl, LV_TEXT_ALIGN_RIGHT, 0);

    /* Center 3x3 Card Grid (480 x 376) */
    const lv_coord_t card_w = 146;
    const lv_coord_t card_h = 112;
    const lv_coord_t gap_x = 11;
    const lv_coord_t gap_y = 10;
    const lv_coord_t start_x = 10;
    const lv_coord_t start_y = FT_UI_TOP_BAR_H + 10;

    for (int i = 0; i < FT_ITEM_MAX; i++) {
        int col = i % 3;
        int row = i / 3;
        lv_coord_t cx = start_x + col * (card_w + gap_x);
        lv_coord_t cy = start_y + row * (card_h + gap_y);

        lv_obj_t *card = lv_btn_create(s_ui.dash_cont);
        lv_obj_set_pos(card, cx, cy);
        lv_obj_set_size(card, card_w, card_h);
        lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_bg_color(card, lv_color_hex(FT_COL_WAIT_BG), 0);
        lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
        lv_obj_set_style_border_color(card, lv_color_hex(FT_COL_WAIT_BD), 0);
        lv_obj_set_style_border_width(card, 2, 0);
        lv_obj_set_style_radius(card, 12, 0);
        lv_obj_set_style_shadow_width(card, 0, 0);
        lv_obj_set_style_pad_all(card, 8, 0);
        lv_obj_add_event_cb(card, ft_ui_card_click_cb, LV_EVENT_CLICKED, (void *)(uintptr_t)i);

        lv_obj_t *title = lv_label_create(card);
        lv_obj_set_pos(title, 2, 2);
        lv_obj_set_width(title, card_w - 20);
        lv_label_set_text(title, s_ui_item_titles[i]);
        lv_obj_set_style_text_font(title, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(title, lv_color_hex(FT_COL_TEXT_PRIMARY), 0);

        lv_obj_t *st_lbl = lv_label_create(card);
        lv_obj_set_pos(st_lbl, 2, 28);
        lv_obj_set_width(st_lbl, card_w - 20);
        lv_label_set_text(st_lbl, "WAIT");
        lv_obj_set_style_text_font(st_lbl, &lv_font_montserrat_14, 0);
        lv_obj_set_style_text_color(st_lbl, lv_color_hex(FT_COL_WAIT_BD), 0);

        lv_obj_t *dt_lbl = lv_label_create(card);
        lv_obj_set_pos(dt_lbl, 2, 50);
        lv_obj_set_size(dt_lbl, card_w - 20, 42);
        lv_label_set_long_mode(dt_lbl, LV_LABEL_LONG_DOT);
        lv_label_set_text(dt_lbl, "Not tested");
        lv_obj_set_style_text_font(dt_lbl, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(dt_lbl, lv_color_hex(FT_COL_TEXT_SECONDARY), 0);

        s_ui.card_btns[i] = card;
        s_ui.card_state_lbls[i] = st_lbl;
        s_ui.card_detail_lbls[i] = dt_lbl;
    }

    /* Bottom Action Bar (56px) */
    lv_obj_t *bot_bar = lv_obj_create(s_ui.dash_cont);
    lv_obj_set_pos(bot_bar, 0, FT_UI_HEIGHT - FT_UI_BOT_BAR_H);
    lv_obj_set_size(bot_bar, FT_UI_WIDTH, FT_UI_BOT_BAR_H);
    lv_obj_clear_flag(bot_bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(bot_bar, lv_color_hex(FT_COL_BG_BAR), 0);
    lv_obj_set_style_border_width(bot_bar, 0, 0);
    lv_obj_set_style_radius(bot_bar, 0, 0);
    lv_obj_set_style_pad_all(bot_bar, 0, 0);

    s_ui.btn_auto = ft_ui_make_btn(bot_bar, 222, 44, "Auto Check",
                                   &lv_font_montserrat_20, FT_COL_ACCENT_BLUE, 0x60A5FA,
                                   ft_ui_auto_check_click_cb, NULL);
    lv_obj_set_pos(s_ui.btn_auto, 12, 6);
    s_ui.btn_auto_lbl = lv_obj_get_child(s_ui.btn_auto, 0);

    lv_obj_t *btn_reset = ft_ui_make_btn(bot_bar, 222, 44, "Reset All",
                                         &lv_font_montserrat_20, 0x334155, 0x64748B,
                                         ft_ui_reset_all_click_cb, NULL);
    lv_obj_set_pos(btn_reset, 246, 6);
}

/* ============================================================================
 * Subpage 1: LCD & Backlight
 * ========================================================================== */

static const char *ft_ui_pattern_name(ft_lcd_pattern_t pat)
{
    switch (pat) {
    case FT_LCD_PATTERN_COLORBAR: return "Colorbar";
    case FT_LCD_PATTERN_RED:      return "Red";
    case FT_LCD_PATTERN_GREEN:    return "Green";
    case FT_LCD_PATTERN_BLUE:     return "Blue";
    case FT_LCD_PATTERN_WHITE:    return "White";
    case FT_LCD_PATTERN_BLACK:    return "Black";
    default:                      return "None";
    }
}

static void ft_ui_destroy_pattern_overlay(void)
{
    if (s_ui.pattern_overlay != NULL) {
        lv_obj_del(s_ui.pattern_overlay);
        s_ui.pattern_overlay = NULL;
    }
    for (int i = 0; i < 8; i++) {
        s_ui.pattern_bars[i] = NULL;
    }
    s_ui.pattern_cur = FT_LCD_PATTERN_NONE;
}

static void ft_ui_apply_pattern_overlay(ft_lcd_pattern_t pat)
{
    if (s_ui.pattern_overlay == NULL) {
        return;
    }
    s_ui.pattern_cur = pat;

    bool show_bars = (pat == FT_LCD_PATTERN_COLORBAR);
    for (int i = 0; i < 8; i++) {
        if (s_ui.pattern_bars[i] != NULL) {
            if (show_bars) {
                lv_obj_clear_flag(s_ui.pattern_bars[i], LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(s_ui.pattern_bars[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
    }

    uint32_t bg = 0x000000;
    switch (pat) {
    case FT_LCD_PATTERN_RED:   bg = 0xFF0000; break;
    case FT_LCD_PATTERN_GREEN: bg = 0x00FF00; break;
    case FT_LCD_PATTERN_BLUE:  bg = 0x0000FF; break;
    case FT_LCD_PATTERN_WHITE: bg = 0xFFFFFF; break;
    case FT_LCD_PATTERN_BLACK: bg = 0x000000; break;
    default: break;
    }
    lv_obj_set_style_bg_color(s_ui.pattern_overlay, lv_color_hex(bg), 0);
}

static void ft_ui_pattern_overlay_click_cb(lv_event_t *e)
{
    (void)e;
    ft_lcd_pattern_t next = (ft_lcd_pattern_t)((int)s_ui.pattern_cur + 1);
    if (next >= FT_LCD_PATTERN_MAX) {
        ft_ui_destroy_pattern_overlay();
        ft_display_stop_pattern();
        if (s_ui.lcd_pattern_lbl != NULL) {
            lv_label_set_text(s_ui.lcd_pattern_lbl, "Pattern: None (Tap to start)");
        }
        return;
    }

    ft_ui_apply_pattern_overlay(next);
    ft_display_show_pattern(next);
    if (s_ui.lcd_pattern_lbl != NULL) {
        lv_label_set_text_fmt(s_ui.lcd_pattern_lbl, "Pattern: %s", ft_ui_pattern_name(next));
    }
}

static void ft_ui_lcd_start_pattern_cb(lv_event_t *e)
{
    (void)e;
    ft_ui_destroy_pattern_overlay();

    lv_obj_t *ov = lv_obj_create(lv_layer_top());
    lv_obj_set_pos(ov, 0, 0);
    lv_obj_set_size(ov, FT_UI_WIDTH, FT_UI_HEIGHT);
    lv_obj_clear_flag(ov, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(ov, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_border_width(ov, 0, 0);
    lv_obj_set_style_radius(ov, 0, 0);
    lv_obj_set_style_pad_all(ov, 0, 0);
    lv_obj_set_style_bg_opa(ov, LV_OPA_COVER, 0);
    lv_obj_add_event_cb(ov, ft_ui_pattern_overlay_click_cb, LV_EVENT_CLICKED, NULL);

    static const uint32_t bar_colors[8] = {
        0xFFFFFF, 0xFFFF00, 0x00FFFF, 0x00FF00,
        0xFF00FF, 0xFF0000, 0x0000FF, 0x000000
    };
    const lv_coord_t bar_w = FT_UI_WIDTH / 8;
    for (int i = 0; i < 8; i++) {
        lv_obj_t *bar = lv_obj_create(ov);
        lv_obj_set_pos(bar, i * bar_w, 0);
        lv_obj_set_size(bar, bar_w, FT_UI_HEIGHT);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_border_width(bar, 0, 0);
        lv_obj_set_style_radius(bar, 0, 0);
        lv_obj_set_style_pad_all(bar, 0, 0);
        lv_obj_set_style_bg_color(bar, lv_color_hex(bar_colors[i]), 0);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, 0);
        s_ui.pattern_bars[i] = bar;
    }

    s_ui.pattern_overlay = ov;
    ft_ui_apply_pattern_overlay(FT_LCD_PATTERN_COLORBAR);
    ft_display_show_pattern(FT_LCD_PATTERN_COLORBAR);
}

static void ft_ui_bl_slider_cb(lv_event_t *e)
{
    lv_obj_t *slider = lv_event_get_target(e);
    int32_t val = lv_slider_get_value(slider);
    if (val < 5) {
        val = 5;
    } else if (val > 100) {
        val = 100;
    }
    ft_display_set_backlight((uint8_t)val);
    if (s_ui.lcd_bl_val_lbl != NULL) {
        lv_label_set_text_fmt(s_ui.lcd_bl_val_lbl, "Backlight PWM: %d%%", (int)val);
    }
}

static void ft_ui_bl_restore_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    s_ui.bl_restore_timer = NULL;

    uint8_t target = (s_ui.bl_restore_pct >= 5U) ? s_ui.bl_restore_pct : 80U;
    ft_display_set_backlight(target);

    if (s_ui.active_page == FT_ITEM_LCD_BL) {
        if (s_ui.lcd_bl_slider != NULL) {
            lv_slider_set_value(s_ui.lcd_bl_slider, target, LV_ANIM_OFF);
        }
        if (s_ui.lcd_bl_val_lbl != NULL) {
            lv_label_set_text_fmt(s_ui.lcd_bl_val_lbl, "Backlight PWM: %u%%", (unsigned int)target);
        }
        if (s_ui.lcd_status_lbl != NULL) {
            lv_label_set_text_fmt(s_ui.lcd_status_lbl, "Backlight restored to %u%%", (unsigned int)target);
        }
    }
}

static void ft_ui_lcd_off_2s_cb(lv_event_t *e)
{
    (void)e;
    if (s_ui.bl_restore_timer != NULL) {
        return;
    }

    ft_display_info_t info = {0};
    uint8_t cur_pct = 80U;
    if (ft_display_get_info(&info) == BK_OK && info.backlight_pct >= 5U) {
        cur_pct = info.backlight_pct;
    }
    s_ui.bl_restore_pct = cur_pct;

    ft_display_set_backlight(0U);
    if (s_ui.lcd_status_lbl != NULL) {
        lv_label_set_text_fmt(s_ui.lcd_status_lbl, "Backlight OFF for 2s (restore %u%%)...",
                              (unsigned int)cur_pct);
    }

    s_ui.bl_restore_timer = lv_timer_create(ft_ui_bl_restore_timer_cb, 2000U, NULL);
    if (s_ui.bl_restore_timer != NULL) {
        lv_timer_set_repeat_count(s_ui.bl_restore_timer, 1);
    } else {
        ft_display_set_backlight(cur_pct);
    }
}

static void ft_ui_build_lcd_page(void)
{
    lv_obj_t *p1 = ft_ui_make_panel(s_ui.sub_content, 14, 12, 452, 128);
    ft_ui_make_label(p1, 4, 0, 420, "Fullscreen Color & Pattern Test",
                     &lv_font_montserrat_16, FT_COL_TEXT_PRIMARY);
    s_ui.lcd_pattern_lbl = ft_ui_make_label(p1, 4, 28, 420,
                                            "Tap fullscreen to cycle: Colorbar/R/G/B/W/K",
                                            &lv_font_montserrat_14, FT_COL_TEXT_SECONDARY);

    lv_obj_t *btn_pat = ft_ui_make_btn(p1, 424, 48, "Start Pattern Test",
                                       &lv_font_montserrat_16, FT_COL_ACCENT_BLUE, 0x60A5FA,
                                       ft_ui_lcd_start_pattern_cb, NULL);
    lv_obj_set_pos(btn_pat, 2, 56);

    lv_obj_t *p2 = ft_ui_make_panel(s_ui.sub_content, 14, 152, 452, 146);
    s_ui.lcd_bl_val_lbl = ft_ui_make_label(p2, 4, 2, 270, "Backlight PWM: 100%",
                                           &lv_font_montserrat_16, FT_COL_TEXT_PRIMARY);

    lv_obj_t *btn_off = ft_ui_make_btn(p2, 128, 44, "Off 2s",
                                       &lv_font_montserrat_16, 0x7C2D12, FT_COL_WARN_BORDER,
                                       ft_ui_lcd_off_2s_cb, NULL);
    lv_obj_set_pos(btn_off, 298, 0);

    lv_obj_t *slider = lv_slider_create(p2);
    lv_obj_set_pos(slider, 12, 68);
    lv_obj_set_size(slider, 404, 24);
    lv_slider_set_range(slider, 5, 100);
    lv_slider_set_value(slider, 100, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x334155), LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(FT_COL_ACCENT_CYAN), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(FT_COL_TEXT_PRIMARY), LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 6, LV_PART_KNOB);
    lv_obj_add_event_cb(slider, ft_ui_bl_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);
    s_ui.lcd_bl_slider = slider;

    ft_ui_make_label(p2, 10, 102, 410, "Range clamped to 5%..100% (prevents blind screen)",
                     &lv_font_montserrat_12, FT_COL_TEXT_SECONDARY);

    lv_obj_t *p3 = ft_ui_make_panel(s_ui.sub_content, 14, 310, 452, 54);
    s_ui.lcd_status_lbl = ft_ui_make_label(p3, 4, 6, 424, "Ready",
                                           &lv_font_montserrat_14, FT_COL_ACCENT_CYAN);
}

static void ft_ui_refresh_lcd_page(void)
{
    ft_display_info_t info;
    if (ft_display_get_info(&info) != BK_OK) {
        return;
    }

    if (s_ui.lcd_bl_slider != NULL && s_ui.bl_restore_timer == NULL) {
        uint8_t clamped = (info.backlight_pct < 5U) ? 5U : info.backlight_pct;
        if (lv_slider_get_value(s_ui.lcd_bl_slider) != clamped) {
            lv_slider_set_value(s_ui.lcd_bl_slider, clamped, LV_ANIM_OFF);
        }
        if (s_ui.lcd_bl_val_lbl != NULL) {
            lv_label_set_text_fmt(s_ui.lcd_bl_val_lbl, "Backlight PWM: %u%%",
                                  (unsigned int)info.backlight_pct);
        }
    }

    ft_item_result_t res;
    if (s_ui.lcd_status_lbl != NULL && s_ui.bl_restore_timer == NULL &&
        ft_manager_get_result(FT_ITEM_LCD_BL, &res) == BK_OK) {
        lv_label_set_text_fmt(s_ui.lcd_status_lbl, "Display %ux%u | %s",
                              info.width, info.height, res.detail);
    }
}

/* ============================================================================
 * Subpage 2: Touch
 * ========================================================================== */

static uint8_t ft_ui_popcount4(uint8_t mask)
{
    uint8_t cnt = 0;
    for (int i = 0; i < 4; i++) {
        if ((mask & (1U << i)) != 0U) {
            cnt++;
        }
    }
    return cnt;
}

static void ft_ui_touch_redraw_bg(void)
{
    if (s_ui.touch_canvas == NULL || s_ui.touch_buf == NULL) {
        return;
    }

    lv_canvas_fill_bg(s_ui.touch_canvas, lv_color_hex(0x0F172A), LV_OPA_COVER);

    /* Quadrant divider lines aligned to screen center (240, 240) -> local (230, 130) */
    lv_draw_line_dsc_t line_dsc;
    lv_draw_line_dsc_init(&line_dsc);
    line_dsc.color = lv_color_hex(0x334155);
    line_dsc.width = 2;

    const lv_point_t v_pts[2] = { {230, 0}, {230, FT_UI_TOUCH_PAD_H - 1} };
    const lv_point_t h_pts[2] = { {0, 130}, {FT_UI_TOUCH_PAD_W - 1, 130} };
    lv_canvas_draw_line(s_ui.touch_canvas, v_pts, 2, &line_dsc);
    lv_canvas_draw_line(s_ui.touch_canvas, h_pts, 2, &line_dsc);

    /* Four quadrant target boxes */
    lv_draw_rect_dsc_t box_dsc;
    lv_draw_rect_dsc_init(&box_dsc);
    box_dsc.bg_opa = LV_OPA_TRANSP;
    box_dsc.border_color = lv_color_hex(FT_COL_WARN_BORDER);
    box_dsc.border_width = 2;
    box_dsc.radius = 6;

    lv_canvas_draw_rect(s_ui.touch_canvas, 14, 14, 86, 46, &box_dsc);
    lv_canvas_draw_rect(s_ui.touch_canvas, FT_UI_TOUCH_PAD_W - 100, 14, 86, 46, &box_dsc);
    lv_canvas_draw_rect(s_ui.touch_canvas, 14, FT_UI_TOUCH_PAD_H - 60, 86, 46, &box_dsc);
    lv_canvas_draw_rect(s_ui.touch_canvas, FT_UI_TOUCH_PAD_W - 100, FT_UI_TOUCH_PAD_H - 60, 86, 46, &box_dsc);

    lv_obj_invalidate(s_ui.touch_canvas);
}

static void ft_ui_touch_update_labels(bool pressed, uint16_t sx, uint16_t sy)
{
    ft_display_info_t info = {0};
    uint8_t mask = 0;
    if (ft_display_get_info(&info) == BK_OK) {
        mask = info.tp_zone_mask;
    }
    uint8_t zones = ft_ui_popcount4(mask);

    if (s_ui.touch_info_lbl != NULL) {
        lv_label_set_text_fmt(s_ui.touch_info_lbl,
                              "(%3u, %3u)  Pressed: %s  |  %u/4 Zones",
                              (unsigned int)sx, (unsigned int)sy,
                              pressed ? "YES" : "NO",
                              (unsigned int)zones);
    }

    static const char *const znames[4] = { "Z1 TL", "Z2 TR", "Z3 BL", "Z4 BR" };
    for (int i = 0; i < 4; i++) {
        if (s_ui.touch_zone_lbls[i] != NULL) {
            bool hit = ((mask & (1U << i)) != 0U);
            lv_label_set_text_fmt(s_ui.touch_zone_lbls[i], "%s %s",
                                  znames[i], hit ? "OK" : "..");
            lv_obj_set_style_text_color(s_ui.touch_zone_lbls[i],
                                        lv_color_hex(hit ? FT_COL_PASS_BD : FT_COL_WARN_TEXT), 0);
        }
    }
}

static void ft_ui_touch_canvas_event_cb(lv_event_t *e)
{
    lv_event_code_t code = lv_event_get_code(e);
    bool pressed = false;
    uint16_t sx = 0, sy = 0;
    ft_display_read_touch(&pressed, &sx, &sy);

    if (code == LV_EVENT_RELEASED) {
        s_ui.touch_has_prev = false;
        ft_ui_touch_update_labels(false, sx, sy);
        return;
    }

    if ((code == LV_EVENT_PRESSED || code == LV_EVENT_PRESSING) &&
        s_ui.touch_canvas != NULL && s_ui.touch_buf != NULL) {
        int32_t lx = (int32_t)sx - FT_UI_TOUCH_PAD_X;
        int32_t ly = (int32_t)sy - FT_UI_TOUCH_PAD_Y;
        if (lx < 0) lx = 0;
        if (lx >= FT_UI_TOUCH_PAD_W) lx = FT_UI_TOUCH_PAD_W - 1;
        if (ly < 0) ly = 0;
        if (ly >= FT_UI_TOUCH_PAD_H) ly = FT_UI_TOUCH_PAD_H - 1;

        lv_point_t cur = { (lv_coord_t)lx, (lv_coord_t)ly };

        if (code == LV_EVENT_PRESSED || !s_ui.touch_has_prev) {
            lv_draw_rect_dsc_t dot_dsc;
            lv_draw_rect_dsc_init(&dot_dsc);
            dot_dsc.bg_color = lv_color_hex(FT_COL_ACCENT_CYAN);
            dot_dsc.bg_opa = LV_OPA_COVER;
            dot_dsc.radius = 3;
            lv_coord_t dx = (cur.x >= 2) ? (cur.x - 2) : 0;
            lv_coord_t dy = (cur.y >= 2) ? (cur.y - 2) : 0;
            lv_canvas_draw_rect(s_ui.touch_canvas, dx, dy, 5, 5, &dot_dsc);
        } else {
            lv_draw_line_dsc_t line_dsc;
            lv_draw_line_dsc_init(&line_dsc);
            line_dsc.color = lv_color_hex(FT_COL_ACCENT_CYAN);
            line_dsc.width = 3;
            line_dsc.round_start = 1;
            line_dsc.round_end = 1;
            const lv_point_t seg[2] = { s_ui.touch_prev_pt, cur };
            lv_canvas_draw_line(s_ui.touch_canvas, seg, 2, &line_dsc);
        }

        s_ui.touch_prev_pt = cur;
        s_ui.touch_has_prev = true;
        lv_obj_invalidate(s_ui.touch_canvas);
        ft_ui_touch_update_labels(true, sx, sy);
    }
}

static void ft_ui_touch_clear_cb(lv_event_t *e)
{
    (void)e;
    ft_display_run_touch_reset();
    s_ui.touch_has_prev = false;
    ft_ui_touch_redraw_bg();
    ft_ui_touch_update_labels(false, 0, 0);
}

static void ft_ui_build_touch_page(void)
{
    s_ui.touch_info_lbl = ft_ui_make_label(s_ui.sub_content, 12, 16, 350,
                                           "(  0,   0)  Pressed: NO  |  0/4 Zones",
                                           &lv_font_montserrat_16, FT_COL_TEXT_PRIMARY);

    lv_obj_t *btn_clr = ft_ui_make_btn(s_ui.sub_content, 96, 40, "Clear",
                                       &lv_font_montserrat_16, 0x334155, 0x64748B,
                                       ft_ui_touch_clear_cb, NULL);
    lv_obj_set_pos(btn_clr, 372, 6);

    ft_ui_free_touch_buf();
    size_t buf_bytes = (size_t)FT_UI_TOUCH_PAD_W * (size_t)FT_UI_TOUCH_PAD_H * sizeof(uint16_t);
    s_ui.touch_buf = (uint16_t *)psram_malloc(buf_bytes);

    if (s_ui.touch_buf == NULL) {
        ft_ui_make_label(s_ui.sub_content, 20, 140, 440, "Touch canvas PSRAM OOM",
                         &lv_font_montserrat_16, FT_COL_FAIL_BD);
        return;
    }

    lv_obj_t *canvas = lv_canvas_create(s_ui.sub_content);
    /* sub_content starts at y=48, so local y = 110 - 48 = 62 aligns pad center with (240, 240) */
    lv_obj_set_pos(canvas, FT_UI_TOUCH_PAD_X, FT_UI_TOUCH_PAD_Y - FT_UI_TOP_BAR_H);
    lv_canvas_set_buffer(canvas, s_ui.touch_buf, FT_UI_TOUCH_PAD_W, FT_UI_TOUCH_PAD_H, LV_IMG_CF_TRUE_COLOR);
    lv_obj_add_flag(canvas, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(canvas, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_border_color(canvas, lv_color_hex(FT_COL_BORDER_MUTED), 0);
    lv_obj_set_style_border_width(canvas, 2, 0);
    lv_obj_add_event_cb(canvas, ft_ui_touch_canvas_event_cb, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(canvas, ft_ui_touch_canvas_event_cb, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(canvas, ft_ui_touch_canvas_event_cb, LV_EVENT_RELEASED, NULL);
    s_ui.touch_canvas = canvas;

    ft_ui_touch_redraw_bg();

    /* Corner labels inside canvas (non-clickable) */
    const lv_coord_t y_top = (FT_UI_TOUCH_PAD_Y - FT_UI_TOP_BAR_H) + 28;
    const lv_coord_t y_bot = (FT_UI_TOUCH_PAD_Y - FT_UI_TOP_BAR_H) + FT_UI_TOUCH_PAD_H - 46;
    s_ui.touch_zone_lbls[0] = ft_ui_make_label(s_ui.sub_content, 28, y_top, 76, "Z1 TL ..",
                                               &lv_font_montserrat_12, FT_COL_WARN_TEXT);
    s_ui.touch_zone_lbls[1] = ft_ui_make_label(s_ui.sub_content, 382, y_top, 76, "Z2 TR ..",
                                               &lv_font_montserrat_12, FT_COL_WARN_TEXT);
    s_ui.touch_zone_lbls[2] = ft_ui_make_label(s_ui.sub_content, 28, y_bot, 76, "Z3 BL ..",
                                               &lv_font_montserrat_12, FT_COL_WARN_TEXT);
    s_ui.touch_zone_lbls[3] = ft_ui_make_label(s_ui.sub_content, 382, y_bot, 76, "Z4 BR ..",
                                               &lv_font_montserrat_12, FT_COL_WARN_TEXT);

    ft_ui_make_label(s_ui.sub_content, 12, 336, 456,
                     "Draw across all 4 corner target boxes to verify touch.",
                     &lv_font_montserrat_14, FT_COL_TEXT_SECONDARY);
}

static void ft_ui_refresh_touch_page(void)
{
    bool pressed = false;
    uint16_t sx = 0, sy = 0;
    if (ft_display_read_touch(&pressed, &sx, &sy) == BK_OK) {
        ft_ui_touch_update_labels(pressed, sx, sy);
    }
}

/* ============================================================================
 * Subpage 3: TF Card
 * ========================================================================== */

static void ft_ui_tf_run_cb(lv_event_t *e)
{
    (void)e;
    if (s_ui.sd_task_busy) {
        return;
    }
    s_ui.sd_task_busy = true;
    ft_manager_set_result(FT_ITEM_SDCARD, FT_STATE_RUNNING, BK_OK, "Starting TF card test...");

    beken_thread_t tid = NULL;
    if (rtos_create_thread(&tid, 5, "ft_sd_ui", ft_ui_sd_worker_thread, 4096, NULL) != kNoErr) {
        s_ui.sd_task_busy = false;
        ft_manager_set_result(FT_ITEM_SDCARD, FT_STATE_FAIL, BK_FAIL, "Spawn TF test thread failed");
    }
}

static void ft_ui_build_tf_page(void)
{
    lv_obj_t *btn = ft_ui_make_btn(s_ui.sub_content, 452, 52, "Run TF Test",
                                   &lv_font_montserrat_20, FT_COL_ACCENT_BLUE, 0x60A5FA,
                                   ft_ui_tf_run_cb, NULL);
    lv_obj_set_pos(btn, 14, 14);

    lv_obj_t *panel = ft_ui_make_panel(s_ui.sub_content, 14, 80, 452, 280);
    s_ui.tf_cd_lbl     = ft_ui_make_label(panel, 6, 8, 420, "SD_CD (GPIO_6): --",
                                          &lv_font_montserrat_16, FT_COL_TEXT_PRIMARY);
    s_ui.tf_cap_lbl    = ft_ui_make_label(panel, 6, 50, 420, "Capacity / Free: --",
                                          &lv_font_montserrat_16, FT_COL_TEXT_PRIMARY);
    s_ui.tf_speed_lbl  = ft_ui_make_label(panel, 6, 92, 420, "Write / Read: --",
                                          &lv_font_montserrat_16, FT_COL_ACCENT_CYAN);
    s_ui.tf_detail_lbl = ft_ui_make_label(panel, 6, 140, 420, "Detail: Not tested",
                                          &lv_font_montserrat_14, FT_COL_TEXT_SECONDARY);
    lv_obj_set_height(s_ui.tf_detail_lbl, 110);
    lv_label_set_long_mode(s_ui.tf_detail_lbl, LV_LABEL_LONG_WRAP);
}

static void ft_ui_refresh_tf_page(void)
{
    ft_sdcard_info_t info;
    if (ft_sdcard_get_info(&info) == BK_OK) {
        if (s_ui.tf_cd_lbl != NULL) {
            lv_label_set_text_fmt(s_ui.tf_cd_lbl, "SD_CD (GPIO_6): %s",
                                  info.card_inserted ? "Inserted (LOW)" : "Not Inserted (HIGH)");
            lv_obj_set_style_text_color(s_ui.tf_cd_lbl,
                                        lv_color_hex(info.card_inserted ? FT_COL_PASS_BD : FT_COL_FAIL_BD), 0);
        }
        if (s_ui.tf_cap_lbl != NULL) {
            lv_label_set_text_fmt(s_ui.tf_cap_lbl, "Capacity: %u MB  |  Free: %u MB",
                                  (unsigned int)info.capacity_mb, (unsigned int)info.free_mb);
        }
        if (s_ui.tf_speed_lbl != NULL) {
            lv_label_set_text_fmt(s_ui.tf_speed_lbl, "Write: %u KB/s  |  Read: %u KB/s  |  Verify: %s",
                                  (unsigned int)info.write_kbps, (unsigned int)info.read_kbps,
                                  info.rw_verified ? "OK" : "--");
        }
    }

    ft_item_result_t res;
    if (s_ui.tf_detail_lbl != NULL && ft_manager_get_result(FT_ITEM_SDCARD, &res) == BK_OK) {
        lv_label_set_text_fmt(s_ui.tf_detail_lbl, "Detail (err=%d): %s", (int)res.err_code, res.detail);
    }
}

/* ============================================================================
 * Subpage 4: Audio
 * ========================================================================== */

static void ft_ui_aud_play_tone_cb(lv_event_t *e)
{
    (void)e;
    ft_audio_play_tone(1000U, 1200U);
}

static void ft_ui_aud_record_cb(lv_event_t *e)
{
    (void)e;
    ft_audio_start_record(2000U);
}

static void ft_ui_aud_playback_cb(lv_event_t *e)
{
    (void)e;
    bk_err_t ret = ft_audio_play_recorded();
    if (ret == BK_ERR_STATE && s_ui.aud_detail_lbl != NULL) {
        lv_label_set_text(s_ui.aud_detail_lbl, "No recorded audio yet. Tap Record 2s first.");
    }
}

static void ft_ui_aud_autoloop_cb(lv_event_t *e)
{
    (void)e;
    if (s_ui.audio_loop_busy) {
        return;
    }
    s_ui.audio_loop_busy = true;
    beken_thread_t tid = NULL;
    if (rtos_create_thread(&tid, 5, "ft_aud_loop", ft_ui_audio_loop_worker_thread, 4096, NULL) != kNoErr) {
        s_ui.audio_loop_busy = false;
        ft_manager_set_result(FT_ITEM_AUDIO, FT_STATE_FAIL, BK_FAIL, "Spawn audio loop thread failed");
    }
}

static void ft_ui_aud_stop_cb(lv_event_t *e)
{
    (void)e;
    ft_audio_stop();
}

static void ft_ui_aud_vol_slider_cb(lv_event_t *e)
{
    lv_obj_t *slider = lv_event_get_target(e);
    int32_t val = lv_slider_get_value(slider);
    if (val < 0) {
        val = 0;
    } else if (val > 100) {
        val = 100;
    }
    ft_audio_set_volume((uint8_t)val);
    if (s_ui.aud_vol_lbl != NULL) {
        lv_label_set_text_fmt(s_ui.aud_vol_lbl, "Speaker Volume: %d%%", (int)val);
    }
}

static void ft_ui_build_audio_page(void)
{
    /* Row 1: 3 buttons */
    lv_obj_t *b1 = ft_ui_make_btn(s_ui.sub_content, 144, 46, "Play 1kHz",
                                  &lv_font_montserrat_16, FT_COL_ACCENT_BLUE, 0x60A5FA,
                                  ft_ui_aud_play_tone_cb, NULL);
    lv_obj_set_pos(b1, 14, 8);

    lv_obj_t *b2 = ft_ui_make_btn(s_ui.sub_content, 144, 46, "Record 2s",
                                  &lv_font_montserrat_16, 0x0F766E, 0x2DD4BF,
                                  ft_ui_aud_record_cb, NULL);
    lv_obj_set_pos(b2, 168, 8);

    lv_obj_t *b3 = ft_ui_make_btn(s_ui.sub_content, 144, 46, "Playback",
                                  &lv_font_montserrat_16, 0x1D4ED8, 0x60A5FA,
                                  ft_ui_aud_playback_cb, NULL);
    lv_obj_set_pos(b3, 322, 8);

    /* Row 2: 2 buttons */
    lv_obj_t *b4 = ft_ui_make_btn(s_ui.sub_content, 220, 46, "Auto Loop",
                                  &lv_font_montserrat_16, 0x4338CA, 0x818CF8,
                                  ft_ui_aud_autoloop_cb, NULL);
    lv_obj_set_pos(b4, 14, 62);

    lv_obj_t *b5 = ft_ui_make_btn(s_ui.sub_content, 220, 46, "Stop",
                                  &lv_font_montserrat_16, 0x991B1B, 0xF87171,
                                  ft_ui_aud_stop_cb, NULL);
    lv_obj_set_pos(b5, 246, 62);

    /* Volume slider panel */
    lv_obj_t *vol_panel = ft_ui_make_panel(s_ui.sub_content, 14, 116, 452, 72);
    s_ui.aud_vol_lbl = ft_ui_make_label(vol_panel, 4, 0, 260, "Speaker Volume: 71%",
                                        &lv_font_montserrat_16, FT_COL_TEXT_PRIMARY);

    lv_obj_t *slider = lv_slider_create(vol_panel);
    lv_obj_set_pos(slider, 10, 28);
    lv_obj_set_size(slider, 410, 20);
    lv_slider_set_range(slider, 0, 100);
    lv_slider_set_value(slider, 71, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(slider, lv_color_hex(0x334155), LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(FT_COL_ACCENT_CYAN), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(FT_COL_TEXT_PRIMARY), LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 6, LV_PART_KNOB);
    lv_obj_add_event_cb(slider, ft_ui_aud_vol_slider_cb, LV_EVENT_VALUE_CHANGED, NULL);
    s_ui.aud_vol_slider = slider;

    lv_obj_t *panel = ft_ui_make_panel(s_ui.sub_content, 14, 196, 452, 168);
    s_ui.aud_state_lbl   = ft_ui_make_label(panel, 6, 4, 420, "State: IDLE",
                                            &lv_font_montserrat_20, FT_COL_TEXT_PRIMARY);
    s_ui.aud_metrics_lbl = ft_ui_make_label(panel, 6, 42, 420,
                                            "peak_amp: 0   rms_amp: 0\nrecorded_bytes: 0 B",
                                            &lv_font_montserrat_16, FT_COL_ACCENT_CYAN);
    s_ui.aud_detail_lbl  = ft_ui_make_label(panel, 6, 98, 420, "Detail: Ready",
                                            &lv_font_montserrat_14, FT_COL_TEXT_SECONDARY);
    lv_obj_set_height(s_ui.aud_detail_lbl, 52);
    lv_label_set_long_mode(s_ui.aud_detail_lbl, LV_LABEL_LONG_WRAP);
}

static const char *ft_ui_audio_state_str(ft_audio_state_t st)
{
    switch (st) {
    case FT_AUDIO_PLAYING_TONE:   return "PLAYING 1kHz TONE";
    case FT_AUDIO_RECORDING:      return "RECORDING MIC";
    case FT_AUDIO_PLAYING_RECORD: return "PLAYING RECORDED";
    case FT_AUDIO_IDLE:
    default:                      return "IDLE";
    }
}

static void ft_ui_refresh_audio_page(void)
{
    ft_audio_info_t info;
    if (ft_audio_get_info(&info) == BK_OK) {
        if (s_ui.aud_vol_slider != NULL && lv_slider_get_value(s_ui.aud_vol_slider) != info.volume_pct) {
            lv_slider_set_value(s_ui.aud_vol_slider, info.volume_pct, LV_ANIM_OFF);
        }
        if (s_ui.aud_vol_lbl != NULL) {
            lv_label_set_text_fmt(s_ui.aud_vol_lbl, "Speaker Volume: %u%%", (unsigned int)info.volume_pct);
        }
        if (s_ui.aud_state_lbl != NULL) {
            lv_label_set_text_fmt(s_ui.aud_state_lbl, "State: %s", ft_ui_audio_state_str(info.state));
        }
        if (s_ui.aud_metrics_lbl != NULL) {
            lv_label_set_text_fmt(s_ui.aud_metrics_lbl,
                                  "peak_amp: %d   |   rms_amp: %u\nrecorded_bytes: %u B (%u Hz)",
                                  (int)info.peak_amp, (unsigned int)info.rms_amp,
                                  (unsigned int)info.recorded_bytes, (unsigned int)info.sample_rate);
        }
    }

    ft_item_result_t res;
    if (s_ui.aud_detail_lbl != NULL && ft_manager_get_result(FT_ITEM_AUDIO, &res) == BK_OK) {
        lv_label_set_text_fmt(s_ui.aud_detail_lbl, "Detail (err=%d): %s", (int)res.err_code, res.detail);
    }
}

/* ============================================================================
 * Subpage 5: Camera (DVP on shared I2C1)
 * ========================================================================== */

static void ft_ui_cam_start_cb(lv_event_t *e)
{
    (void)e;
    s_ui.cam_last_frame_id = 0;
    if (s_ui.cam_buf != NULL) {
        memset(s_ui.cam_buf, 0, (size_t)FT_UI_CAM_PREV_W * FT_UI_CAM_PREV_H * sizeof(uint16_t));
        if (s_ui.cam_img != NULL) {
            lv_obj_invalidate(s_ui.cam_img);
        }
    }
    if (s_ui.cam_placeholder_lbl != NULL) {
        lv_label_set_text(s_ui.cam_placeholder_lbl, "Starting DVP Camera...");
        lv_obj_clear_flag(s_ui.cam_placeholder_lbl, LV_OBJ_FLAG_HIDDEN);
    }
    ft_camera_start();
    ft_ui_refresh_subpage(FT_ITEM_CAMERA);
}

static void ft_ui_cam_stop_cb(lv_event_t *e)
{
    (void)e;
    ft_camera_stop();
    if (s_ui.cam_placeholder_lbl != NULL) {
        lv_label_set_text(s_ui.cam_placeholder_lbl, "Camera Stopped");
        lv_obj_clear_flag(s_ui.cam_placeholder_lbl, LV_OBJ_FLAG_HIDDEN);
    }
    ft_ui_refresh_subpage(FT_ITEM_CAMERA);
}

static void ft_ui_cam_update_mirror_btn(bool mirror_h)
{
    if (s_ui.cam_mirror_lbl != NULL) {
        lv_label_set_text(s_ui.cam_mirror_lbl, mirror_h ? "Mirror: ON" : "Mirror: OFF");
    }
    if (s_ui.cam_mirror_btn != NULL) {
        lv_obj_set_style_bg_color(s_ui.cam_mirror_btn,
                                  lv_color_hex(mirror_h ? FT_COL_ACCENT_BLUE : 0x334155), 0);
        lv_obj_set_style_border_color(s_ui.cam_mirror_btn,
                                      lv_color_hex(mirror_h ? 0x60A5FA : 0x64748B), 0);
    }
}

static void ft_ui_cam_mirror_cb(lv_event_t *e)
{
    (void)e;
    bool cur_mirror = false;
    if (ft_camera_get_mirror(&cur_mirror) != BK_OK) {
        return;
    }
    bool next_mirror = !cur_mirror;
    if (ft_camera_set_mirror(next_mirror) == BK_OK) {
        ft_ui_cam_update_mirror_btn(next_mirror);
        ft_ui_refresh_subpage(FT_ITEM_CAMERA);
    }
}

static void ft_ui_build_camera_page(void)
{
    lv_obj_t *btn_start = ft_ui_make_btn(s_ui.sub_content, 72, 40, "Start",
                                         &lv_font_montserrat_16, 0x15803D, FT_COL_PASS_BD,
                                         ft_ui_cam_start_cb, NULL);
    lv_obj_set_pos(btn_start, 10, 6);

    lv_obj_t *btn_stop = ft_ui_make_btn(s_ui.sub_content, 72, 40, "Stop",
                                        &lv_font_montserrat_16, 0x991B1B, FT_COL_FAIL_BD,
                                        ft_ui_cam_stop_cb, NULL);
    lv_obj_set_pos(btn_stop, 88, 6);

    bool mirror_h = false;
    (void)ft_camera_get_mirror(&mirror_h);
    lv_obj_t *btn_mirror = ft_ui_make_btn(s_ui.sub_content, 104, 40,
                                          mirror_h ? "Mirror: ON" : "Mirror: OFF",
                                          &lv_font_montserrat_14,
                                          mirror_h ? FT_COL_ACCENT_BLUE : 0x334155,
                                          mirror_h ? 0x60A5FA : 0x64748B,
                                          ft_ui_cam_mirror_cb, NULL);
    lv_obj_set_pos(btn_mirror, 166, 6);
    s_ui.cam_mirror_btn = btn_mirror;
    s_ui.cam_mirror_lbl = lv_obj_get_child(btn_mirror, 0);

    s_ui.cam_meta_lbl = ft_ui_make_label(s_ui.sub_content, 276, 6, 196,
                                         "Sensor: None | 0x0\nFrames: 0  FPS: 0.0",
                                         &lv_font_montserrat_14, FT_COL_ACCENT_CYAN);

    /* Preview frame container (324 x 244 centered) */
    lv_obj_t *frame = lv_obj_create(s_ui.sub_content);
    lv_obj_set_pos(frame, (FT_UI_WIDTH - (FT_UI_CAM_PREV_W + 4)) / 2, 50);
    lv_obj_set_size(frame, FT_UI_CAM_PREV_W + 4, FT_UI_CAM_PREV_H + 4);
    lv_obj_clear_flag(frame, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(frame, lv_color_hex(0x000000), 0);
    lv_obj_set_style_border_color(frame, lv_color_hex(FT_COL_BORDER_MUTED), 0);
    lv_obj_set_style_border_width(frame, 2, 0);
    lv_obj_set_style_radius(frame, 4, 0);
    lv_obj_set_style_pad_all(frame, 0, 0);

    ft_ui_free_cam_buf();
    size_t cam_bytes = (size_t)FT_UI_CAM_PREV_W * (size_t)FT_UI_CAM_PREV_H * sizeof(uint16_t);
    s_ui.cam_buf = (uint16_t *)psram_malloc(cam_bytes);
    if (s_ui.cam_buf != NULL) {
        memset(s_ui.cam_buf, 0, cam_bytes);
        s_ui.cam_img_dsc.header.always_zero = 0;
        s_ui.cam_img_dsc.header.w = FT_UI_CAM_PREV_W;
        s_ui.cam_img_dsc.header.h = FT_UI_CAM_PREV_H;
        s_ui.cam_img_dsc.header.cf = LV_IMG_CF_TRUE_COLOR;
        s_ui.cam_img_dsc.data_size = (uint32_t)cam_bytes;
        s_ui.cam_img_dsc.data = (const uint8_t *)s_ui.cam_buf;

        s_ui.cam_img = lv_img_create(frame);
        lv_obj_set_pos(s_ui.cam_img, 0, 0);
        lv_obj_set_size(s_ui.cam_img, FT_UI_CAM_PREV_W, FT_UI_CAM_PREV_H);
        lv_img_set_src(s_ui.cam_img, &s_ui.cam_img_dsc);
    }

    s_ui.cam_placeholder_lbl = lv_label_create(frame);
    lv_label_set_text(s_ui.cam_placeholder_lbl,
                      (s_ui.cam_buf != NULL) ? "Tap Start for 320x240 Preview" : "Preview PSRAM OOM");
    lv_obj_set_style_text_font(s_ui.cam_placeholder_lbl, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_ui.cam_placeholder_lbl, lv_color_hex(FT_COL_TEXT_SECONDARY), 0);
    lv_obj_center(s_ui.cam_placeholder_lbl);

    s_ui.cam_detail_lbl = ft_ui_make_label(s_ui.sub_content, 12, 300, 456, "Status: Idle",
                                           &lv_font_montserrat_14, FT_COL_TEXT_PRIMARY);

    lv_obj_t *warn_box = lv_obj_create(s_ui.sub_content);
    lv_obj_set_pos(warn_box, 10, 326);
    lv_obj_set_size(warn_box, 460, 42);
    lv_obj_clear_flag(warn_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(warn_box, lv_color_hex(FT_COL_WARN_BG), 0);
    lv_obj_set_style_border_color(warn_box, lv_color_hex(FT_COL_WARN_BORDER), 0);
    lv_obj_set_style_border_width(warn_box, 1, 0);
    lv_obj_set_style_radius(warn_box, 6, 0);
    lv_obj_set_style_pad_all(warn_box, 6, 0);

    lv_obj_t *warn_lbl = lv_label_create(warn_box);
    lv_label_set_text(warn_lbl, "Avoid touching during Camera Start/Stop (shared I2C1)");
    lv_obj_set_style_text_font(warn_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(warn_lbl, lv_color_hex(FT_COL_WARN_TEXT), 0);
    lv_obj_center(warn_lbl);
}

static void ft_ui_refresh_camera_page(void)
{
    ft_camera_info_t info;
    if (ft_camera_get_info(&info) == BK_OK) {
        ft_ui_cam_update_mirror_btn(info.mirror_h);
        if (s_ui.cam_meta_lbl != NULL) {
            lv_label_set_text_fmt(s_ui.cam_meta_lbl,
                                  "%s | %ux%u\nFrames:%u  FPS:%u.%u",
                                  info.sensor_name, info.width, info.height,
                                  (unsigned int)info.frame_count,
                                  (unsigned int)(info.fps_x10 / 10U),
                                  (unsigned int)(info.fps_x10 % 10U));
        }

        if (info.running && s_ui.cam_buf != NULL && s_ui.cam_img != NULL) {
            uint32_t fid = 0;
            if (ft_camera_copy_preview_rgb565(s_ui.cam_buf, FT_UI_CAM_PREV_W, FT_UI_CAM_PREV_H, &fid) == BK_OK &&
                fid != s_ui.cam_last_frame_id) {
                s_ui.cam_last_frame_id = fid;
                if (s_ui.cam_placeholder_lbl != NULL) {
                    lv_obj_add_flag(s_ui.cam_placeholder_lbl, LV_OBJ_FLAG_HIDDEN);
                }
                lv_obj_invalidate(s_ui.cam_img);
            }
        }
    }

    ft_item_result_t res;
    if (s_ui.cam_detail_lbl != NULL && ft_manager_get_result(FT_ITEM_CAMERA, &res) == BK_OK) {
        lv_label_set_text_fmt(s_ui.cam_detail_lbl, "Status: %s", res.detail);
    }
}

/* ============================================================================
 * Subpage 6: Battery
 * ========================================================================== */

static void ft_ui_bat_sample_cb(lv_event_t *e)
{
    (void)e;
    ft_power_run_test();
    ft_ui_refresh_subpage(FT_ITEM_BATTERY);
}

static void ft_ui_build_battery_page(void)
{
    lv_obj_t *btn = ft_ui_make_btn(s_ui.sub_content, 452, 50, "Sample (1s Auto Refresh Active)",
                                   &lv_font_montserrat_16, FT_COL_ACCENT_BLUE, 0x60A5FA,
                                   ft_ui_bat_sample_cb, NULL);
    lv_obj_set_pos(btn, 14, 14);

    lv_obj_t *panel = ft_ui_make_panel(s_ui.sub_content, 14, 78, 452, 282);
    s_ui.bat_vbat_lbl   = ft_ui_make_label(panel, 6, 8, 420, "VBAT: -- mV",
                                           &lv_font_montserrat_24, FT_COL_ACCENT_CYAN);
    s_ui.bat_adc_lbl    = ft_ui_make_label(panel, 6, 56, 420, "ADC_14 Raw: --   |   Pin mV: -- mV",
                                           &lv_font_montserrat_16, FT_COL_TEXT_PRIMARY);
    s_ui.bat_gpio_lbl   = ft_ui_make_label(panel, 6, 102, 420,
                                           "BAT_STBY (GPIO_54): --   BAT_CHRG (GPIO_55): --\nCharge Status: --",
                                           &lv_font_montserrat_16, FT_COL_WARN_TEXT);
    s_ui.bat_detail_lbl = ft_ui_make_label(panel, 6, 174, 420, "Detail: Not tested",
                                           &lv_font_montserrat_14, FT_COL_TEXT_SECONDARY);
    lv_obj_set_height(s_ui.bat_detail_lbl, 80);
    lv_label_set_long_mode(s_ui.bat_detail_lbl, LV_LABEL_LONG_WRAP);
}

static void ft_ui_refresh_battery_page(void)
{
    ft_power_info_t info;
    if (ft_power_get_info(&info) == BK_OK) {
        if (s_ui.bat_vbat_lbl != NULL) {
            if (info.valid) {
                lv_label_set_text_fmt(s_ui.bat_vbat_lbl, "VBAT: %u mV (2x)",
                                      (unsigned int)info.vbat_mv);
            } else {
                lv_label_set_text(s_ui.bat_vbat_lbl, "VBAT: -- mV");
            }
        }
        if (s_ui.bat_adc_lbl != NULL) {
            lv_label_set_text_fmt(s_ui.bat_adc_lbl, "ADC_14 Raw: %u   |   Pin: %u mV",
                                  (unsigned int)info.adc_raw, (unsigned int)info.adc_pin_mv);
        }
        if (s_ui.bat_gpio_lbl != NULL) {
            lv_label_set_text_fmt(s_ui.bat_gpio_lbl,
                                  "BAT_STBY(GPIO_54): %u   BAT_CHRG(GPIO_55): %u\nCharge Status: %s",
                                  (unsigned int)info.stby_level, (unsigned int)info.chrg_level,
                                  info.chg_status);
        }
    }

    ft_item_result_t res;
    if (s_ui.bat_detail_lbl != NULL && ft_manager_get_result(FT_ITEM_BATTERY, &res) == BK_OK) {
        lv_label_set_text_fmt(s_ui.bat_detail_lbl, "Detail (err=%d): %s", (int)res.err_code, res.detail);
    }
}

/* ============================================================================
 * Subpage 7: Wi-Fi
 * ========================================================================== */

static void ft_ui_wifi_scan_cb(lv_event_t *e)
{
    (void)e;
    ft_wifi_start_scan();
}

static void ft_ui_build_wifi_page(void)
{
    lv_obj_t *btn = ft_ui_make_btn(s_ui.sub_content, 452, 48, "Scan Wi-Fi",
                                   &lv_font_montserrat_20, FT_COL_ACCENT_BLUE, 0x60A5FA,
                                   ft_ui_wifi_scan_cb, NULL);
    lv_obj_set_pos(btn, 14, 12);

    lv_obj_t *panel = ft_ui_make_panel(s_ui.sub_content, 14, 72, 452, 290);
    s_ui.wifi_mac_lbl = ft_ui_make_label(panel, 6, 4, 420, "STA MAC: --",
                                         &lv_font_montserrat_16, FT_COL_TEXT_PRIMARY);
    s_ui.wifi_sum_lbl = ft_ui_make_label(panel, 6, 32, 420, "APs Found: 0 (Idle)",
                                         &lv_font_montserrat_16, FT_COL_ACCENT_CYAN);

    for (int i = 0; i < FT_WIFI_MAX_TOP_APS; i++) {
        s_ui.wifi_ap_lbls[i] = ft_ui_make_label(panel, 6, 70 + i * 38, 420, "",
                                                &lv_font_montserrat_14, FT_COL_TEXT_SECONDARY);
        lv_label_set_long_mode(s_ui.wifi_ap_lbls[i], LV_LABEL_LONG_DOT);
    }
}

static void ft_ui_refresh_wifi_page(void)
{
    ft_wifi_info_t info;
    if (ft_wifi_get_info(&info) != BK_OK) {
        return;
    }

    if (s_ui.wifi_mac_lbl != NULL) {
        lv_label_set_text_fmt(s_ui.wifi_mac_lbl,
                              "STA MAC: %02X:%02X:%02X:%02X:%02X:%02X",
                              info.mac[0], info.mac[1], info.mac[2],
                              info.mac[3], info.mac[4], info.mac[5]);
    }
    if (s_ui.wifi_sum_lbl != NULL) {
        lv_label_set_text_fmt(s_ui.wifi_sum_lbl, "Total APs: %u  (%s)",
                              (unsigned int)info.ap_count,
                              info.scanning ? "Scanning..." : (info.done ? "Done" : "Idle"));
    }

    for (int i = 0; i < FT_WIFI_MAX_TOP_APS; i++) {
        if (s_ui.wifi_ap_lbls[i] == NULL) {
            continue;
        }
        if (i < (int)info.top_count) {
            const ft_wifi_ap_t *ap = &info.top_aps[i];
            lv_label_set_text_fmt(s_ui.wifi_ap_lbls[i], "#%d  %-22s  %4d dBm  CH %u",
                                  i + 1, ap->ssid, (int)ap->rssi, (unsigned int)ap->channel);
            lv_obj_set_style_text_color(s_ui.wifi_ap_lbls[i], lv_color_hex(FT_COL_TEXT_PRIMARY), 0);
        } else {
            lv_label_set_text_fmt(s_ui.wifi_ap_lbls[i], "#%d  --", i + 1);
            lv_obj_set_style_text_color(s_ui.wifi_ap_lbls[i], lv_color_hex(FT_COL_TEXT_SECONDARY), 0);
        }
    }
}

/* ============================================================================
 * Subpage 8: BLE
 * ========================================================================== */

static void ft_ui_ble_scan_cb(lv_event_t *e)
{
    (void)e;
    ft_ble_start_scan(4000U);
}

static void ft_ui_ble_stop_cb(lv_event_t *e)
{
    (void)e;
    ft_ble_stop_scan();
}

static void ft_ui_build_ble_page(void)
{
    lv_obj_t *b1 = ft_ui_make_btn(s_ui.sub_content, 220, 50, "Scan BLE",
                                  &lv_font_montserrat_20, FT_COL_ACCENT_BLUE, 0x60A5FA,
                                  ft_ui_ble_scan_cb, NULL);
    lv_obj_set_pos(b1, 14, 12);

    lv_obj_t *b2 = ft_ui_make_btn(s_ui.sub_content, 220, 50, "Stop",
                                  &lv_font_montserrat_20, 0x991B1B, FT_COL_FAIL_BD,
                                  ft_ui_ble_stop_cb, NULL);
    lv_obj_set_pos(b2, 246, 12);

    lv_obj_t *panel = ft_ui_make_panel(s_ui.sub_content, 14, 76, 452, 284);
    s_ui.ble_mac_lbl    = ft_ui_make_label(panel, 6, 8, 420, "BLE MAC: --",
                                           &lv_font_montserrat_16, FT_COL_TEXT_PRIMARY);
    s_ui.ble_sum_lbl    = ft_ui_make_label(panel, 6, 48, 420, "Devices Found: 0 (Idle)",
                                           &lv_font_montserrat_20, FT_COL_ACCENT_CYAN);
    s_ui.ble_best_lbl   = ft_ui_make_label(panel, 6, 102, 420,
                                           "Best Addr: --\nBest Name: --\nBest RSSI: -- dBm",
                                           &lv_font_montserrat_16, FT_COL_TEXT_PRIMARY);
    s_ui.ble_detail_lbl = ft_ui_make_label(panel, 6, 198, 420, "Detail: Not tested",
                                           &lv_font_montserrat_14, FT_COL_TEXT_SECONDARY);
    lv_obj_set_height(s_ui.ble_detail_lbl, 64);
    lv_label_set_long_mode(s_ui.ble_detail_lbl, LV_LABEL_LONG_WRAP);
}

static void ft_ui_refresh_ble_page(void)
{
    ft_ble_info_t info;
    if (ft_ble_get_info(&info) == BK_OK) {
        if (s_ui.ble_mac_lbl != NULL) {
            lv_label_set_text_fmt(s_ui.ble_mac_lbl,
                                  "BLE MAC: %02X:%02X:%02X:%02X:%02X:%02X",
                                  info.own_mac[0], info.own_mac[1], info.own_mac[2],
                                  info.own_mac[3], info.own_mac[4], info.own_mac[5]);
        }
        if (s_ui.ble_sum_lbl != NULL) {
            lv_label_set_text_fmt(s_ui.ble_sum_lbl, "Found: %u devs (%s)",
                                  (unsigned int)info.dev_count,
                                  info.scanning ? "Scanning..." : (info.done ? "Done" : "Idle"));
        }
        if (s_ui.ble_best_lbl != NULL) {
            if (info.dev_count > 0) {
                lv_label_set_text_fmt(s_ui.ble_best_lbl,
                                      "Best Addr: %02X:%02X:%02X:%02X:%02X:%02X\n"
                                      "Best Name: %s\n"
                                      "Best RSSI: %d dBm",
                                      info.best_addr[5], info.best_addr[4], info.best_addr[3],
                                      info.best_addr[2], info.best_addr[1], info.best_addr[0],
                                      (info.best_name[0] != '\0') ? info.best_name : "<unnamed>",
                                      (int)info.best_rssi);
            } else {
                lv_label_set_text(s_ui.ble_best_lbl,
                                  "Best Addr: --\nBest Name: --\nBest RSSI: -- dBm");
            }
        }
    }

    ft_item_result_t res;
    if (s_ui.ble_detail_lbl != NULL && ft_manager_get_result(FT_ITEM_BLE, &res) == BK_OK) {
        lv_label_set_text_fmt(s_ui.ble_detail_lbl, "Detail (err=%d): %s", (int)res.err_code, res.detail);
    }
}

/* ============================================================================
 * Subpage 9: USB / Info
 * ========================================================================== */

static void ft_ui_usb_init_cb(lv_event_t *e)
{
    (void)e;
    bk_err_t ret = ft_usb_init();
    if (ret != BK_OK) {
        ft_manager_set_result(FT_ITEM_USB_INFO, FT_STATE_FAIL, ret, "USB init failed (%d)", ret);
    } else {
        ft_manager_set_result(FT_ITEM_USB_INFO, FT_STATE_RUNNING, BK_OK, "USB inited, waiting host");
    }
    ft_ui_refresh_subpage(FT_ITEM_USB_INFO);
}

static void ft_ui_usb_send_hid_cb(lv_event_t *e)
{
    (void)e;
    ft_usb_run_test();
    ft_ui_refresh_subpage(FT_ITEM_USB_INFO);
}

static void ft_ui_build_usb_page(void)
{
    lv_obj_t *b1 = ft_ui_make_btn(s_ui.sub_content, 220, 48, "Init USB",
                                  &lv_font_montserrat_16, FT_COL_ACCENT_BLUE, 0x60A5FA,
                                  ft_ui_usb_init_cb, NULL);
    lv_obj_set_pos(b1, 14, 10);

    lv_obj_t *b2 = ft_ui_make_btn(s_ui.sub_content, 220, 48, "Send HID (Move)",
                                  &lv_font_montserrat_16, 0x0F766E, 0x2DD4BF,
                                  ft_ui_usb_send_hid_cb, NULL);
    lv_obj_set_pos(b2, 246, 10);

    lv_obj_t *warn_box = lv_obj_create(s_ui.sub_content);
    lv_obj_set_pos(warn_box, 14, 66);
    lv_obj_set_size(warn_box, 452, 42);
    lv_obj_clear_flag(warn_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(warn_box, lv_color_hex(FT_COL_WARN_BG), 0);
    lv_obj_set_style_border_color(warn_box, lv_color_hex(FT_COL_WARN_BORDER), 0);
    lv_obj_set_style_border_width(warn_box, 2, 0);
    lv_obj_set_style_radius(warn_box, 8, 0);
    lv_obj_set_style_pad_all(warn_box, 4, 0);

    lv_obj_t *warn_lbl = lv_label_create(warn_box);
    lv_label_set_text(warn_lbl, "Do not connect USB1 & UART0 across diff hosts");
    lv_obj_set_style_text_font(warn_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(warn_lbl, lv_color_hex(FT_COL_WARN_TEXT), 0);
    lv_obj_center(warn_lbl);

    lv_obj_t *panel = ft_ui_make_panel(s_ui.sub_content, 14, 116, 452, 248);
    s_ui.usb_state_lbl = ft_ui_make_label(panel, 6, 4, 420, "USB: --",
                                          &lv_font_montserrat_20, FT_COL_ACCENT_CYAN);
    s_ui.usb_mem_lbl   = ft_ui_make_label(panel, 6, 44, 420, "Heap: --\nPSRAM: --",
                                          &lv_font_montserrat_16, FT_COL_TEXT_PRIMARY);
    s_ui.usb_sys_lbl   = ft_ui_make_label(panel, 6, 104, 420, "Uptime: --\nFW: --",
                                          &lv_font_montserrat_14, FT_COL_TEXT_SECONDARY);
    s_ui.usb_mac_lbl   = ft_ui_make_label(panel, 6, 160, 420, "WiFi MAC: --\nBLE MAC: --",
                                          &lv_font_montserrat_14, FT_COL_TEXT_SECONDARY);
}

static void ft_ui_refresh_usb_page(void)
{
    ft_sys_info_t sys;
    if (ft_sys_get_info(&sys) != BK_OK) {
        return;
    }

    if (s_ui.usb_state_lbl != NULL) {
        if (sys.usb_enumerated) {
            lv_label_set_text_fmt(s_ui.usb_state_lbl, "USB: ENUMERATED (HID TX: %u)",
                                  (unsigned int)sys.hid_tx_cnt);
        } else {
            lv_label_set_text(s_ui.usb_state_lbl,
                              sys.usb_inited ? "USB: INITED (Not Enumerated)" : "USB: OFF");
        }
        lv_obj_set_style_text_color(s_ui.usb_state_lbl,
                                    lv_color_hex(sys.usb_enumerated ? FT_COL_PASS_BD : FT_COL_ACCENT_CYAN), 0);
    }

    if (s_ui.usb_mem_lbl != NULL) {
        lv_label_set_text_fmt(s_ui.usb_mem_lbl,
                              "Heap Free / Min: %u KB / %u KB\nPSRAM Free / Total: %u KB / %u KB",
                              (unsigned int)(sys.free_heap / 1024U),
                              (unsigned int)(sys.min_free_heap / 1024U),
                              (unsigned int)(sys.free_psram / 1024U),
                              (unsigned int)(sys.total_psram / 1024U));
    }

    if (s_ui.usb_sys_lbl != NULL) {
        uint32_t sec = sys.uptime_ms / 1000U;
        uint32_t hh = sec / 3600U;
        uint32_t mm = (sec % 3600U) / 60U;
        uint32_t ss = sec % 60U;
        lv_label_set_text_fmt(s_ui.usb_sys_lbl,
                              "Uptime: %02u:%02u:%02u (%u ms)\nFW: %s",
                              (unsigned int)hh, (unsigned int)mm, (unsigned int)ss,
                              (unsigned int)sys.uptime_ms, sys.fw_version);
    }

    if (s_ui.usb_mac_lbl != NULL) {
        lv_label_set_text_fmt(s_ui.usb_mac_lbl,
                              "WiFi MAC: %02X:%02X:%02X:%02X:%02X:%02X\n"
                              "BLE  MAC: %02X:%02X:%02X:%02X:%02X:%02X",
                              sys.wifi_mac[0], sys.wifi_mac[1], sys.wifi_mac[2],
                              sys.wifi_mac[3], sys.wifi_mac[4], sys.wifi_mac[5],
                              sys.ble_mac[0], sys.ble_mac[1], sys.ble_mac[2],
                              sys.ble_mac[3], sys.ble_mac[4], sys.ble_mac[5]);
    }
}

/* ============================================================================
 * Subpage Container & Navigation
 * ========================================================================== */

static void ft_ui_refresh_sub_badge(ft_item_t item)
{
    ft_item_result_t res;
    if (s_ui.sub_state_badge == NULL || s_ui.sub_state_lbl == NULL) {
        return;
    }
    if (ft_manager_get_result(item, &res) != BK_OK) {
        return;
    }

    lv_color_t bg, bd;
    const char *tag = NULL;
    ft_ui_get_state_colors(res.state, &bg, &bd, &tag);
    lv_obj_set_style_bg_color(s_ui.sub_state_badge, bg, 0);
    lv_obj_set_style_border_color(s_ui.sub_state_badge, bd, 0);
    lv_label_set_text(s_ui.sub_state_lbl, tag);
    lv_obj_set_style_text_color(s_ui.sub_state_lbl, bd, 0);
}

static void ft_ui_refresh_subpage(ft_item_t item)
{
    if (item < 0 || item >= FT_ITEM_MAX) {
        return;
    }
    ft_ui_refresh_sub_badge(item);

    switch (item) {
    case FT_ITEM_LCD_BL:   ft_ui_refresh_lcd_page(); break;
    case FT_ITEM_TOUCH:    ft_ui_refresh_touch_page(); break;
    case FT_ITEM_SDCARD:   ft_ui_refresh_tf_page(); break;
    case FT_ITEM_AUDIO:    ft_ui_refresh_audio_page(); break;
    case FT_ITEM_CAMERA:   ft_ui_refresh_camera_page(); break;
    case FT_ITEM_BATTERY:  ft_ui_refresh_battery_page(); break;
    case FT_ITEM_WIFI:     ft_ui_refresh_wifi_page(); break;
    case FT_ITEM_BLE:      ft_ui_refresh_ble_page(); break;
    case FT_ITEM_USB_INFO: ft_ui_refresh_usb_page(); break;
    default: break;
    }
}

static void ft_ui_back_click_cb(lv_event_t *e)
{
    (void)e;
    ft_ui_leave_subpage();
}

static void ft_ui_manual_judge_cb(lv_event_t *e)
{
    ft_state_t st = (ft_state_t)(uintptr_t)lv_event_get_user_data(e);
    if (s_ui.active_page >= 0 && s_ui.active_page < FT_ITEM_MAX) {
        const char *msg = (st == FT_STATE_PASS) ? "Manual PASS verified" : "Manual FAIL marked";
        ft_manager_set_result(s_ui.active_page, st, (st == FT_STATE_PASS) ? BK_OK : BK_FAIL, "%s", msg);
        ft_ui_refresh_sub_badge(s_ui.active_page);
    }
}

static void ft_ui_build_sub_chrome(void)
{
    s_ui.sub_cont = lv_obj_create(s_ui.scr);
    lv_obj_set_pos(s_ui.sub_cont, 0, 0);
    lv_obj_set_size(s_ui.sub_cont, FT_UI_WIDTH, FT_UI_HEIGHT);
    lv_obj_clear_flag(s_ui.sub_cont, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_ui.sub_cont, lv_color_hex(FT_COL_BG_SCREEN), 0);
    lv_obj_set_style_border_width(s_ui.sub_cont, 0, 0);
    lv_obj_set_style_pad_all(s_ui.sub_cont, 0, 0);
    lv_obj_add_flag(s_ui.sub_cont, LV_OBJ_FLAG_HIDDEN);

    /* Top Header (48px) */
    lv_obj_t *top = lv_obj_create(s_ui.sub_cont);
    lv_obj_set_pos(top, 0, 0);
    lv_obj_set_size(top, FT_UI_WIDTH, FT_UI_TOP_BAR_H);
    lv_obj_clear_flag(top, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(top, lv_color_hex(FT_COL_BG_BAR), 0);
    lv_obj_set_style_border_width(top, 0, 0);
    lv_obj_set_style_radius(top, 0, 0);
    lv_obj_set_style_pad_all(top, 0, 0);

    lv_obj_t *btn_back = ft_ui_make_btn(top, 96, 38, "Back",
                                        &lv_font_montserrat_16, 0x334155, 0x64748B,
                                        ft_ui_back_click_cb, NULL);
    lv_obj_set_pos(btn_back, 8, 5);

    s_ui.sub_title_lbl = ft_ui_make_label(top, 114, 11, 250, "Test Item",
                                          &lv_font_montserrat_20, FT_COL_TEXT_PRIMARY);

    s_ui.sub_state_badge = lv_obj_create(top);
    lv_obj_set_pos(s_ui.sub_state_badge, 384, 7);
    lv_obj_set_size(s_ui.sub_state_badge, 86, 34);
    lv_obj_clear_flag(s_ui.sub_state_badge, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_border_width(s_ui.sub_state_badge, 2, 0);
    lv_obj_set_style_radius(s_ui.sub_state_badge, 8, 0);
    lv_obj_set_style_pad_all(s_ui.sub_state_badge, 0, 0);

    s_ui.sub_state_lbl = lv_label_create(s_ui.sub_state_badge);
    lv_label_set_text(s_ui.sub_state_lbl, "WAIT");
    lv_obj_set_style_text_font(s_ui.sub_state_lbl, &lv_font_montserrat_14, 0);
    lv_obj_center(s_ui.sub_state_lbl);

    /* Content Area (480 x 376) */
    s_ui.sub_content = lv_obj_create(s_ui.sub_cont);
    lv_obj_set_pos(s_ui.sub_content, 0, FT_UI_TOP_BAR_H);
    lv_obj_set_size(s_ui.sub_content, FT_UI_WIDTH, FT_UI_CONTENT_H);
    lv_obj_clear_flag(s_ui.sub_content, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_ui.sub_content, lv_color_hex(FT_COL_BG_SCREEN), 0);
    lv_obj_set_style_border_width(s_ui.sub_content, 0, 0);
    lv_obj_set_style_radius(s_ui.sub_content, 0, 0);
    lv_obj_set_style_pad_all(s_ui.sub_content, 0, 0);

    /* Fixed Bottom Manual Judge Bar (56px) */
    lv_obj_t *bot = lv_obj_create(s_ui.sub_cont);
    lv_obj_set_pos(bot, 0, FT_UI_HEIGHT - FT_UI_BOT_BAR_H);
    lv_obj_set_size(bot, FT_UI_WIDTH, FT_UI_BOT_BAR_H);
    lv_obj_clear_flag(bot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(bot, lv_color_hex(FT_COL_BG_BAR), 0);
    lv_obj_set_style_border_width(bot, 0, 0);
    lv_obj_set_style_radius(bot, 0, 0);
    lv_obj_set_style_pad_all(bot, 0, 0);

    lv_obj_t *btn_fail = ft_ui_make_btn(bot, 222, 44, "FAIL",
                                        &lv_font_montserrat_20, FT_COL_FAIL_BG, FT_COL_FAIL_BD,
                                        ft_ui_manual_judge_cb, (void *)(uintptr_t)FT_STATE_FAIL);
    lv_obj_set_pos(btn_fail, 12, 6);

    lv_obj_t *btn_pass = ft_ui_make_btn(bot, 222, 44, "PASS",
                                        &lv_font_montserrat_20, FT_COL_PASS_BG, FT_COL_PASS_BD,
                                        ft_ui_manual_judge_cb, (void *)(uintptr_t)FT_STATE_PASS);
    lv_obj_set_pos(btn_pass, 246, 6);
}

static void ft_ui_leave_subpage(void)
{
    ft_item_t leaving = s_ui.active_page;
    s_ui.active_page = FT_ITEM_MAX;

    if (leaving == FT_ITEM_CAMERA) {
        /* Always stop camera and power off GPIO_28 when leaving Camera page */
        ft_camera_stop();
        ft_ui_free_cam_buf();
    } else if (leaving == FT_ITEM_TOUCH) {
        ft_ui_free_touch_buf();
    } else if (leaving == FT_ITEM_LCD_BL) {
        ft_ui_destroy_pattern_overlay();
        ft_display_stop_pattern();
    }

    lv_obj_clean(s_ui.sub_content);
    ft_ui_clear_sub_ptrs();

    lv_obj_add_flag(s_ui.sub_cont, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_ui.dash_cont, LV_OBJ_FLAG_HIDDEN);

    ft_ui_refresh_dashboard(FT_UI_DIRTY_ALL_MASK);
}

static void ft_ui_open_subpage(ft_item_t item)
{
    if (item < 0 || item >= FT_ITEM_MAX) {
        return;
    }

    if (s_ui.active_page != FT_ITEM_MAX) {
        ft_ui_leave_subpage();
    }

    lv_obj_clean(s_ui.sub_content);
    ft_ui_clear_sub_ptrs();

    s_ui.active_page = item;
    lv_label_set_text(s_ui.sub_title_lbl, s_ui_item_titles[item]);

    switch (item) {
    case FT_ITEM_LCD_BL:   ft_ui_build_lcd_page(); break;
    case FT_ITEM_TOUCH:    ft_ui_build_touch_page(); break;
    case FT_ITEM_SDCARD:   ft_ui_build_tf_page(); break;
    case FT_ITEM_AUDIO:    ft_ui_build_audio_page(); break;
    case FT_ITEM_CAMERA:   ft_ui_build_camera_page(); break;
    case FT_ITEM_BATTERY:  ft_ui_build_battery_page(); break;
    case FT_ITEM_WIFI:     ft_ui_build_wifi_page(); break;
    case FT_ITEM_BLE:      ft_ui_build_ble_page(); break;
    case FT_ITEM_USB_INFO: ft_ui_build_usb_page(); break;
    default: break;
    }

    lv_obj_add_flag(s_ui.dash_cont, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(s_ui.sub_cont, LV_OBJ_FLAG_HIDDEN);

    ft_ui_refresh_subpage(item);
}

/* ============================================================================
 * 100ms LVGL Timer & Thread-Safe Dirty Notification
 * ========================================================================== */

static void ft_ui_refresh_timer_cb(lv_timer_t *timer)
{
    (void)timer;

    uint32_t int_mask = rtos_enter_critical();
    uint32_t mask = s_ui.dirty_mask;
    s_ui.dirty_mask = 0;
    rtos_exit_critical(int_mask);

    bool auto_now = ft_manager_is_auto_running();
    if (auto_now != s_ui.prev_auto_running) {
        s_ui.prev_auto_running = auto_now;
        mask |= FT_UI_DIRTY_SUMMARY_BIT;
    }

    s_ui.sub_tick_cnt++;

    if (s_ui.active_page == FT_ITEM_MAX) {
        /* Refresh dashboard every 1s for live VBAT, or immediately when dirty */
        if (mask != 0U || (s_ui.sub_tick_cnt % 10U) == 0U) {
            ft_ui_refresh_dashboard(mask & FT_UI_DIRTY_ALL_MASK);
        }
        return;
    }

    ft_item_t page = s_ui.active_page;
    bool dirty_active = ((mask & (1U << page)) != 0U) || ((mask & FT_UI_DIRTY_SUMMARY_BIT) != 0U);

    if (page == FT_ITEM_TOUCH) {
        ft_ui_refresh_touch_page();
        if (dirty_active) {
            ft_ui_refresh_sub_badge(page);
        }
    } else if (page == FT_ITEM_CAMERA) {
        ft_ui_refresh_camera_page();
        if (dirty_active) {
            ft_ui_refresh_sub_badge(page);
        }
    } else if (page == FT_ITEM_BATTERY) {
        if ((s_ui.sub_tick_cnt % 10U) == 0U) {
            ft_power_sample(NULL);
            dirty_active = true;
        }
        if (dirty_active) {
            ft_ui_refresh_subpage(page);
        }
    } else if (page == FT_ITEM_USB_INFO) {
        if (dirty_active || (s_ui.sub_tick_cnt % 5U) == 0U) {
            ft_ui_refresh_subpage(page);
        }
    } else if (dirty_active) {
        ft_ui_refresh_subpage(page);
    }
}

void ft_ui_init(void)
{
    if (s_ui.initialized) {
        return;
    }

    memset(&s_ui, 0, sizeof(s_ui));
    s_ui.active_page = FT_ITEM_MAX;
    s_ui.dirty_mask = FT_UI_DIRTY_ALL_MASK | FT_UI_DIRTY_SUMMARY_BIT;

    s_ui.scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(s_ui.scr, lv_color_hex(FT_COL_BG_SCREEN), 0);
    lv_obj_clear_flag(s_ui.scr, LV_OBJ_FLAG_SCROLLABLE);

    ft_ui_build_dashboard();
    ft_ui_build_sub_chrome();

    lv_scr_load(s_ui.scr);
    ft_ui_refresh_dashboard(FT_UI_DIRTY_ALL_MASK);

    s_ui.refresh_timer = lv_timer_create(ft_ui_refresh_timer_cb, FT_UI_TIMER_PERIOD_MS, NULL);
    s_ui.initialized = true;

    BK_LOGI(TAG, "480x480 factory test UI initialized\r\n");
}

void ft_ui_notify_update(ft_item_t item)
{
    uint32_t bits = 0;
    if (item >= 0 && item < FT_ITEM_MAX) {
        bits = (1U << (uint32_t)item) | FT_UI_DIRTY_SUMMARY_BIT;
    } else {
        bits = FT_UI_DIRTY_ALL_MASK | FT_UI_DIRTY_SUMMARY_BIT;
    }

    uint32_t int_mask = rtos_enter_critical();
    s_ui.dirty_mask |= bits;
    rtos_exit_critical(int_mask);
}
