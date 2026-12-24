#include "app_ui.h"
#include "ui_internal.h"

#include <os/os.h>

extern void app_usb_request_action(int action);

typedef struct {
    lv_obj_t *tab_btn[APP_PAGE_COUNT];
    lv_obj_t *tab_lbl[APP_PAGE_COUNT];
    lv_obj_t *top_badge;
    lv_obj_t *top_badge_lbl;
    lv_obj_t *pages[APP_PAGE_COUNT];
    app_page_t cur_page;
} app_ui_shell_t;

static app_ui_shell_t s_ui = {0};

static usb_probe_info_t s_probe = {0};
static bool s_probe_dirty = true;
static usb_msc_info_t s_msc = {0};
static bool s_msc_dirty = true;
static volatile int s_req_page = -1;

const char *ui_speed_str(uint8_t speed)
{
    switch (speed) {
    case 1: return "LS 1.5M";
    case 2: return "FS 12M";
    case 3: return "HS 480M";
    default: return "--";
    }
}

lv_obj_t *ui_make_card(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                       lv_coord_t w, lv_coord_t h, uint32_t bg, uint32_t border)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_set_size(c, w, h);
    lv_obj_set_pos(c, x, y);
    lv_obj_clear_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(c, lv_color_hex(bg), 0);
    lv_obj_set_style_border_color(c, lv_color_hex(border), 0);
    lv_obj_set_style_border_width(c, 1, 0);
    lv_obj_set_style_radius(c, 12, 0);
    lv_obj_set_style_pad_all(c, 0, 0);
    return c;
}

lv_obj_t *ui_make_btn(lv_obj_t *parent, lv_coord_t x, lv_coord_t y,
                      lv_coord_t w, lv_coord_t h, const char *txt,
                      uint32_t bg, lv_event_cb_t cb, void *user)
{
    lv_obj_t *b = lv_btn_create(parent);
    lv_obj_set_size(b, w, h);
    lv_obj_set_pos(b, x, y);
    lv_obj_set_style_bg_color(b, lv_color_hex(bg), 0);
    lv_obj_set_style_radius(b, 9, 0);
    lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user);
    lv_obj_t *l = lv_label_create(b);
    lv_label_set_text(l, txt);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(0xF8FAFC), 0);
    lv_obj_center(l);
    return b;
}

void ui_switch_page(app_page_t page)
{
    if (page >= APP_PAGE_COUNT) {
        return;
    }
    s_ui.cur_page = page;
    for (int i = 0; i < APP_PAGE_COUNT; i++) {
        bool active = (i == (int)page);
        if (s_ui.pages[i] != NULL) {
            if (active) {
                lv_obj_clear_flag(s_ui.pages[i], LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(s_ui.pages[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
        if (s_ui.tab_btn[i] != NULL) {
            lv_obj_set_style_bg_color(s_ui.tab_btn[i],
                                      lv_color_hex(active ? 0x2563EB : 0x1E293B), 0);
            lv_obj_set_style_border_color(s_ui.tab_btn[i],
                                          lv_color_hex(active ? 0x60A5FA : 0x334155), 0);
        }
        if (s_ui.tab_lbl[i] != NULL) {
            lv_obj_set_style_text_color(s_ui.tab_lbl[i],
                                        lv_color_hex(active ? 0xFFFFFF : 0x94A3B8), 0);
        }
    }
}

void ui_tab_click_cb(lv_event_t *e)
{
    app_page_t p = (app_page_t)(intptr_t)lv_event_get_user_data(e);
    ui_switch_page(p);
}

void ui_reopen_host_cb(lv_event_t *e)
{
    (void)e;
    app_usb_request_action(1);
}

void app_ui_update_probe(const usb_probe_info_t *info)
{
    if (info == NULL) {
        return;
    }
    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    s_probe = *info;
    s_probe_dirty = true;
    GLOBAL_INT_RESTORE();
}

void app_ui_update_msc(const usb_msc_info_t *info)
{
    if (info == NULL) {
        return;
    }
    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    s_msc = *info;
    s_msc_dirty = true;
    GLOBAL_INT_RESTORE();
}

void app_ui_request_page(app_page_t page)
{
    if (page < APP_PAGE_COUNT) {
        s_req_page = (int)page;
    }
}

static void app_ui_timer_cb(lv_timer_t *timer)
{
    (void)timer;

    if (s_req_page >= 0) {
        int p = s_req_page;
        s_req_page = -1;
        ui_switch_page((app_page_t)p);
    }

    gamepad_state_t gp;
    usb_gamepad_get_state(&gp);

    usb_probe_info_t pr;
    bool pr_d;
    usb_msc_info_t msc;
    bool msc_d;
    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    pr = s_probe;
    pr_d = s_probe_dirty;
    s_probe_dirty = false;
    msc = s_msc;
    msc_d = s_msc_dirty;
    s_msc_dirty = false;
    GLOBAL_INT_RESTORE();

    /* Top badge */
    if (gp.is_msc || pr.is_msc) {
        lv_obj_set_style_bg_color(s_ui.top_badge, lv_color_hex(0x0284C7), 0);
        lv_label_set_text(s_ui.top_badge_lbl, "U-Disk");
    } else if (gp.proto == GP_PROTO_XINPUT_360) {
        lv_obj_set_style_bg_color(s_ui.top_badge, lv_color_hex(0x16A34A), 0);
        lv_label_set_text(s_ui.top_badge_lbl, "XInput");
    } else if (gp.proto == GP_PROTO_HID_GENERIC) {
        lv_obj_set_style_bg_color(s_ui.top_badge, lv_color_hex(0x0D9488), 0);
        lv_label_set_text(s_ui.top_badge_lbl, "HID");
    } else if (pr.connected) {
        lv_obj_set_style_bg_color(s_ui.top_badge, lv_color_hex(0xD97706), 0);
        lv_label_set_text(s_ui.top_badge_lbl, "Unbound");
    } else {
        lv_obj_set_style_bg_color(s_ui.top_badge, lv_color_hex(0x475569), 0);
        lv_label_set_text(s_ui.top_badge_lbl, "Waiting");
    }

    if (pr_d) {
        ui_probe_refresh(&pr);
    }
    if (msc_d) {
        ui_msc_refresh(&msc);
    }
    if (s_ui.cur_page == APP_PAGE_GAMEPAD) {
        ui_gamepad_refresh(&gp);
    }
}

void app_ui_init(void)
{
    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0B1220), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    /* Top tab bar */
    static const char *const tab_titles[APP_PAGE_COUNT] = {"Probe", "MSC", "Gamepad"};
    const lv_coord_t tab_w[APP_PAGE_COUNT] = {92, 82, 114};
    lv_coord_t tx = 14;
    for (int i = 0; i < APP_PAGE_COUNT; i++) {
        lv_obj_t *b = lv_btn_create(scr);
        lv_obj_set_size(b, tab_w[i], 30);
        lv_obj_set_pos(b, tx, 8);
        lv_obj_set_style_bg_color(b, lv_color_hex(0x1E293B), 0);
        lv_obj_set_style_border_color(b, lv_color_hex(0x334155), 0);
        lv_obj_set_style_border_width(b, 1, 0);
        lv_obj_set_style_radius(b, 8, 0);
        lv_obj_add_event_cb(b, ui_tab_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        lv_obj_t *l = lv_label_create(b);
        lv_label_set_text(l, tab_titles[i]);
        lv_obj_set_style_text_font(l, &lv_font_montserrat_14, 0);
        lv_obj_center(l);

        s_ui.tab_btn[i] = b;
        s_ui.tab_lbl[i] = l;
        tx += tab_w[i] + 8;
    }

    s_ui.top_badge = lv_obj_create(scr);
    lv_obj_set_size(s_ui.top_badge, 120, 30);
    lv_obj_set_pos(s_ui.top_badge, 346, 8);
    lv_obj_clear_flag(s_ui.top_badge, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(s_ui.top_badge, lv_color_hex(0x475569), 0);
    lv_obj_set_style_border_width(s_ui.top_badge, 0, 0);
    lv_obj_set_style_radius(s_ui.top_badge, 8, 0);
    s_ui.top_badge_lbl = lv_label_create(s_ui.top_badge);
    lv_label_set_text(s_ui.top_badge_lbl, "Waiting");
    lv_obj_set_style_text_font(s_ui.top_badge_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_ui.top_badge_lbl, lv_color_hex(0xF8FAFC), 0);
    lv_obj_center(s_ui.top_badge_lbl);

    /* Three full-width page containers */
    for (int i = 0; i < APP_PAGE_COUNT; i++) {
        lv_obj_t *p = lv_obj_create(scr);
        lv_obj_set_size(p, 480, 434);
        lv_obj_set_pos(p, 0, 44);
        lv_obj_clear_flag(p, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_bg_opa(p, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(p, 0, 0);
        lv_obj_set_style_pad_all(p, 0, 0);
        s_ui.pages[i] = p;
    }

    ui_probe_build(s_ui.pages[APP_PAGE_PROBE]);
    ui_msc_build(s_ui.pages[APP_PAGE_MSC]);
    ui_gamepad_build(s_ui.pages[APP_PAGE_GAMEPAD]);
    ui_switch_page(APP_PAGE_PROBE);

    lv_timer_create(app_ui_timer_cb, 33, NULL);
}
