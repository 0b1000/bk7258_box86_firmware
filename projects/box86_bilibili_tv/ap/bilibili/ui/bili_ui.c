#include "bilibili/ui/bili_ui.h"
#include "bili_font.h"
#include "bili_danmaku_view.h"
#include "bilibili/platform/media/bili_player.h"
#include "bilibili/platform/storage/bili_settings_store.h"
#include "bilibili/platform/storage/bili_cache.h"
#include "bili_ui_theme.h"
#include "bilibili/platform/media/bili_cover_decode.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "lcd_backlight.h"
#include "lvgl.h"
#if LV_USE_IME_PINYIN
#include "pinyin_dict.h"
#endif

#define BILI_UI_ONLINE_TABS BILI_UI_TAB_LOCAL
#define BILI_UI_HOME_TABS 3
#define BILI_UI_MAX_VIDEOS 20
#define BILI_UI_SCREEN_W   480
#define BILI_UI_SCREEN_H   480
#define BILI_UI_WIFI_SSID_MAX 32
#define BILI_UI_WIFI_PSK_MAX  64
#define BILI_UI_BRIGHTNESS_MIN 10
#define BILI_UI_CARD_WIDTH 216
#define BILI_UI_CARD_HEIGHT 184
#define BILI_UI_CARD_METADATA_BASELINE (BILI_UI_CARD_HEIGHT - 9)
#define BILI_UI_KEYBOARD_HEIGHT 190
#define BILI_UI_SETTINGS_ROW_HEIGHT 46
#define BILI_UI_SETTINGS_TITLE_OFFSET 17
#define BILI_UI_CONNECTION_WIDTH 400
#define BILI_UI_CONNECTION_PAD 16
#define BILI_UI_CONNECTION_FIELD_WIDTH (BILI_UI_CONNECTION_WIDTH - 2 * BILI_UI_CONNECTION_PAD)
#define BILI_UI_CONNECTION_FIELD_HEIGHT 46
#define BILI_UI_CONNECTION_ACTION_TOP 146
#define BILI_UI_CONNECTION_ACTION_HEIGHT 36
#define BILI_UI_CONNECTION_ACTION_GAP 8
#define BILI_UI_CONNECTION_FORM_HEIGHT (BILI_UI_CONNECTION_ACTION_TOP + BILI_UI_CONNECTION_ACTION_HEIGHT + 20)
#define BILI_UI_CONNECTION_DETAILS_HEIGHT (BILI_UI_CONNECTION_FORM_HEIGHT + BILI_UI_CONNECTION_ACTION_HEIGHT + BILI_UI_CONNECTION_ACTION_GAP)
#define BILI_UI_SERVER_WIFI_REQUIRED "请先连接无线网络"
#define BILI_UI_TOOLBAR_HEIGHT 56
#define BILI_UI_SEARCH_WIDTH 288
#define BILI_UI_TAB_BAR_HEIGHT 44
#define BILI_UI_FEED_TOP_PAD 10
#define BILI_UI_LOCAL_PAD 16
#define BILI_UI_REFRESH_SIZE 30
#define BILI_UI_RING_RADIUS 11
#define BILI_UI_RING_SWEEP 100
#define BILI_UI_RING_PERIOD_MS 900
#define BILI_UI_REFRESH_GAP 8
#define BILI_UI_REFRESH_HEIGHT (BILI_UI_REFRESH_SIZE + 2 * BILI_UI_REFRESH_GAP)
#define BILI_UI_REFRESH_RETURN_MS 180
#define BILI_UI_REFRESH_TOP (BILI_UI_TOOLBAR_HEIGHT + BILI_UI_TAB_BAR_HEIGHT)
#define BILI_UI_TOAST_MARGIN 12
#define BILI_UI_TOAST_MS 3000

typedef struct {
    bili_ui_tab_t tab;
    struct bili_video video;
} card_context_t;

typedef struct {
    lv_obj_t *page;
    lv_obj_t *current;
    lv_obj_t *saved;
    lv_obj_t *scan;
    lv_obj_t *results;
} connection_page_t;

typedef struct {
    bili_ui_callbacks_t callbacks;
    lv_obj_t *boot_page;
    lv_obj_t *boot_status;
    lv_obj_t *home_page;
    lv_obj_t *settings_page;
    lv_obj_t *cache_page;
    lv_obj_t *cache_limit;
    lv_obj_t *cache_limit_value;
    lv_obj_t *cache_values[3];
    lv_obj_t *settings_back;
    connection_page_t wifi;
    connection_page_t server;
    struct bili_wifi_credentials history_wifi[BILI_HISTORY_MAX];
    char history_server[BILI_HISTORY_MAX][BILI_SERVER_URL_MAX];
    char history_token[BILI_HISTORY_MAX][BILI_SERVER_TOKEN_MAX + 1];
    char configured_server[BILI_SERVER_URL_MAX];
    lv_obj_t *server_summary;
    lv_obj_t *wifi_summary;
    lv_obj_t *connection_overlay;
    lv_obj_t *connection_form;
    lv_obj_t *connection_title;
    lv_obj_t *connection_name;
    lv_obj_t *connection_password;
    lv_obj_t *connection_eye;
    lv_obj_t *connection_keyboard;
    lv_obj_t *connection_save;
    lv_obj_t *connection_delete;
    connection_page_t *connection_page;
    char edited_name[BILI_SERVER_URL_MAX];
    lv_obj_t *volume_slider;
    lv_obj_t *volume_label;
    lv_obj_t *density_slider;
    lv_obj_t *density_label;
    lv_obj_t *opacity_slider;
    lv_obj_t *opacity_label;
    lv_obj_t *tabview;
    struct {
        int number;
        bool has_next;
        bool pending;
    } pages[BILI_UI_TAB_COUNT];
    lv_obj_t *list[BILI_UI_TAB_COUNT];
    lv_obj_t *tab_spinner[BILI_UI_TAB_COUNT];
    lv_obj_t *refresh_indicator;
    lv_obj_t *pull_list;
    lv_obj_t *refresh_space_list;
    bili_ui_tab_t refreshing_tab;
    int32_t refresh_space;
    lv_obj_t *cover_image[BILI_UI_ONLINE_TABS][BILI_UI_MAX_VIDEOS];
    lv_obj_t *cover_placeholder[BILI_UI_ONLINE_TABS][BILI_UI_MAX_VIDEOS];
    lv_obj_t *toast;
    lv_timer_t *toast_timer;
    lv_obj_t *search_ta;
    lv_obj_t *focused_field;
    bool online;
    bool searching;
    uint32_t search_id;
    uint32_t search_results_id;
    char search_keyword[96];
    lv_obj_t *keyboard;
    lv_obj_t *usb_button;
    lv_obj_t *usb_switch;
    bool usb_enabled;
    bool usb_pending;
    lv_obj_t *brightness_slider;
    lv_obj_t *brightness_label;
#if LV_USE_IME_PINYIN
    lv_obj_t *ime;
    lv_obj_t *candidates;
#endif
    struct bili_video videos[BILI_UI_ONLINE_TABS][BILI_UI_MAX_VIDEOS];
    struct bili_cover covers[BILI_UI_ONLINE_TABS][BILI_UI_MAX_VIDEOS];
    lv_image_dsc_t cover_source[BILI_UI_ONLINE_TABS][BILI_UI_MAX_VIDEOS];
    card_context_t card_ctx[BILI_UI_ONLINE_TABS][BILI_UI_MAX_VIDEOS];
    size_t video_count[BILI_UI_ONLINE_TABS];
    lv_obj_t *local_list;
    bool local_loaded;
    char local_names[BILI_UI_LOCAL_FILE_MAX][BILI_UI_LOCAL_NAME_MAX];
    bili_ui_tab_t reported_tab;
    bool tab_reported;
    bool initialized;
} bili_ui_state_t;

static bili_ui_state_t s_ui;
static void update_wifi_summary(void);
static void redraw_connections(connection_page_t *page);
static void close_connection_dialog(void);
static bool request_page(bili_ui_tab_t tab, int page);
static lv_style_t s_card_metadata_style;
static lv_style_t s_settings_text_style;

static void update_font_styles(void)
{
    const lv_font_t *font = bili_font_get();
    int32_t ascent = font->line_height - font->base_line;
    lv_style_set_y(&s_card_metadata_style, BILI_UI_CARD_METADATA_BASELINE - ascent);
    lv_style_set_height(&s_card_metadata_style, font->line_height);
    /* Align the visible glyphs around the row center with either font. */
    lv_style_set_translate_y(&s_settings_text_style, 5 - ascent);
}

static void center_textarea_text(lv_obj_t *field)
{
    const lv_font_t *font = bili_font_get();
    int32_t height = lv_obj_get_style_height(field, LV_PART_MAIN);
    /* Center the visible 14 px glyphs even when the font reserves a taller line box. */
    int32_t baseline = height / 2 + 5;
    lv_obj_set_style_pad_top(field, baseline - font->line_height + font->base_line, 0);
    lv_obj_set_style_pad_bottom(field, height - baseline - font->base_line, 0);
    lv_obj_scroll_to_y(field, 0, LV_ANIM_OFF);
}

void bili_ui_refresh_font(void)
{
    update_font_styles();
    center_textarea_text(s_ui.search_ta);
    center_textarea_text(s_ui.connection_name);
    center_textarea_text(s_ui.connection_password);
    lv_obj_report_style_change(NULL);
}

static void style_surface(lv_obj_t *obj, uint32_t color)
{
    lv_obj_set_style_bg_color(obj, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_radius(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
}

static lv_obj_t *make_page(lv_obj_t *screen, uint32_t color)
{
    lv_obj_t *page = lv_obj_create(screen);
    lv_obj_set_size(page, BILI_UI_SCREEN_W, BILI_UI_SCREEN_H);
    lv_obj_clear_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    style_surface(page, color);
    return page;
}

static void style_button(lv_obj_t *button, uint32_t background, uint32_t text)
{
    lv_obj_set_style_radius(button, 8, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(background), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(BILI_THEME_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_style_text_color(button, lv_color_hex(text), 0);
    lv_obj_set_style_border_width(button, 0, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
}

static lv_obj_t *make_button(lv_obj_t *parent, const char *text, lv_event_cb_t callback)
{
    lv_obj_t *button = lv_button_create(parent);
    style_button(button, BILI_THEME_CONTROL, BILI_THEME_TEXT);
    if (callback != NULL) {
        lv_obj_add_event_cb(button, callback, LV_EVENT_SHORT_CLICKED, NULL);
    }
    lv_obj_t *label = lv_label_create(button);
    lv_label_set_text(label, text);
    lv_obj_center(label);
    return button;
}

static void style_nav_button(lv_obj_t *button)
{
    style_button(button, BILI_THEME_BACKGROUND, BILI_THEME_ICON);
    lv_obj_set_size(button, BILI_UI_NAV_BUTTON_SIZE, BILI_UI_NAV_BUTTON_SIZE);
    lv_obj_set_ext_click_area(button, 4);
    lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_t *icon = lv_obj_get_child(button, 0);
    lv_obj_set_style_text_font(icon, LV_FONT_DEFAULT, 0);
    lv_obj_set_style_text_color(icon, lv_color_hex(BILI_THEME_ICON), 0);
}

static void style_textarea(lv_obj_t *field, uint32_t background, uint32_t focused_background)
{
    lv_obj_set_style_text_font(field, bili_font_get(), 0);
    lv_obj_set_style_text_color(field, lv_color_hex(BILI_THEME_TEXT), 0);
    lv_obj_set_style_text_color(field, lv_color_hex(BILI_THEME_MUTED), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_bg_color(field, lv_color_hex(background), 0);
    lv_obj_set_style_bg_opa(field, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(field, 0, 0);
    lv_obj_set_style_bg_color(field, lv_color_hex(focused_background), LV_STATE_FOCUSED);
    lv_obj_set_style_radius(field, 8, 0);
    lv_obj_set_style_pad_hor(field, 12, 0);
    center_textarea_text(field);
    lv_obj_set_scroll_dir(field, LV_DIR_HOR);
    lv_obj_set_style_outline_width(field, 0, LV_STATE_FOCUSED);
}

static void style_key_panel(lv_obj_t *panel)
{
    style_surface(panel, BILI_THEME_CONTROL);
    lv_obj_set_style_pad_all(panel, 6, 0);
    lv_obj_set_style_pad_gap(panel, 4, 0);
    lv_obj_set_style_text_color(panel, lv_color_hex(BILI_THEME_TEXT), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(panel, lv_color_hex(BILI_THEME_PANEL), LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_bg_color(panel, lv_color_hex(BILI_THEME_PRESSED),
                              LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_radius(panel, 6, LV_PART_ITEMS);
    lv_obj_set_style_border_width(panel, 0, LV_PART_ITEMS);
    lv_obj_set_style_shadow_width(panel, 0, LV_PART_ITEMS);
}

static lv_obj_t *make_scroll_list(lv_obj_t *parent)
{
    lv_obj_t *list = lv_list_create(parent);
    style_surface(list, BILI_THEME_CONTROL);
    lv_obj_set_style_pad_row(list, 6, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    return list;
}

static void style_list_row(lv_obj_t *button)
{
    style_button(button, BILI_THEME_PANEL, BILI_THEME_TEXT);
    lv_obj_set_height(button, 48);
    lv_obj_set_style_pad_hor(button, 12, 0);
    lv_obj_t *label = lv_obj_get_child(button, -1);
    lv_obj_set_style_text_font(label, bili_font_get(), 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
}

static void hide_toast(lv_timer_t *timer)
{
    lv_obj_add_flag(lv_timer_get_user_data(timer), LV_OBJ_FLAG_HIDDEN);
    lv_timer_pause(timer);
}

lv_timer_t *bili_ui_init_toast(lv_obj_t *toast, int32_t max_width)
{
    lv_obj_set_width(toast, LV_SIZE_CONTENT);
    lv_obj_set_style_max_width(toast, max_width, 0);
    lv_obj_set_style_bg_color(toast, lv_color_hex(BILI_THEME_TOAST_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(toast, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(toast, 8, 0);
    lv_obj_set_style_pad_hor(toast, 10, 0);
    lv_obj_set_style_pad_ver(toast, 5, 0);
    lv_obj_set_style_text_font(toast, bili_font_get(), 0);
    lv_obj_set_style_text_color(toast, lv_color_hex(BILI_THEME_TOAST_TEXT), 0);
    lv_obj_set_style_text_align(toast, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(toast, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_remove_flag(toast, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(toast, LV_OBJ_FLAG_HIDDEN);
    lv_timer_t *timer = lv_timer_create(hide_toast, BILI_UI_TOAST_MS, toast);
    if (timer != NULL) {
        lv_timer_pause(timer);
    }
    return timer;
}

void bili_ui_show_toast(lv_timer_t *timer, const char *text)
{
    if (timer == NULL) {
        return;
    }
    if (text == NULL || text[0] == '\0') {
        hide_toast(timer);
        return;
    }

    lv_obj_t *toast = lv_timer_get_user_data(timer);
    lv_label_set_text(toast, text);
    lv_obj_move_foreground(toast);
    lv_obj_remove_flag(toast, LV_OBJ_FLAG_HIDDEN);
    lv_timer_reset(timer);
    lv_timer_resume(timer);
}

static void show_toast(lv_obj_t *page, const char *text)
{
    if (!lv_obj_has_flag(page, LV_OBJ_FLAG_HIDDEN) ||
        (s_ui.connection_page != NULL && s_ui.connection_page->page == page)) {
        bili_ui_show_toast(s_ui.toast_timer, text);
    }
}

static bili_ui_tab_t active_tab(void)
{
    if (s_ui.searching) {
        return BILI_UI_TAB_SEARCH;
    }
    uint32_t index = lv_tabview_get_tab_active(s_ui.tabview);
    return index == BILI_UI_TAB_SEARCH ? BILI_UI_TAB_LOCAL : (bili_ui_tab_t)index;
}

static int page_number(bili_ui_tab_t tab)
{
    return LV_MAX(1, s_ui.pages[tab].number);
}

void bili_ui_set_page(bili_ui_tab_t tab, int page, bool has_next)
{
    s_ui.pages[tab].number = page;
    s_ui.pages[tab].has_next = has_next && page < UINT16_MAX;
}

static lv_obj_t *tab_scroll_list(bili_ui_tab_t tab)
{
    return tab == BILI_UI_TAB_LOCAL ? s_ui.local_list : s_ui.list[tab];
}

static void set_loading_ring_size(lv_obj_t *ring, int32_t diameter)
{
    int32_t radius = diameter * BILI_UI_RING_RADIUS / BILI_UI_REFRESH_SIZE;
    int32_t width = LV_MAX(1, diameter * 3 / BILI_UI_REFRESH_SIZE);
    lv_obj_set_size(ring, diameter, diameter);
    lv_obj_set_style_pad_all(ring, diameter / 2 - radius, LV_PART_MAIN);
    lv_obj_set_style_arc_width(ring, width, LV_PART_MAIN);
    lv_obj_set_style_arc_width(ring, width, LV_PART_INDICATOR);
}

static lv_obj_t *create_loading_ring(lv_obj_t *parent)
{
    lv_obj_t *ring = lv_arc_create(parent);
    lv_obj_remove_style_all(ring);
    lv_obj_set_style_arc_opa(ring, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_arc_color(ring, lv_color_hex(BILI_THEME_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(ring, true, LV_PART_INDICATOR);
    lv_obj_remove_flag(ring, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(ring, LV_OBJ_FLAG_FLOATING);
    set_loading_ring_size(ring, BILI_UI_REFRESH_SIZE);
    lv_arc_set_bg_angles(ring, 0, 360);
    return ring;
}

static void rotate_loading_ring(void *ring, int32_t angle)
{
    lv_arc_set_rotation(ring, angle);
}

static void start_rotation(lv_obj_t *obj, lv_anim_exec_xcb_t rotate)
{
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, obj);
    lv_anim_set_exec_cb(&anim, rotate);
    lv_anim_set_values(&anim, 0, 360);
    lv_anim_set_duration(&anim, BILI_UI_RING_PERIOD_MS);
    lv_anim_set_repeat_count(&anim, LV_ANIM_REPEAT_INFINITE);
    lv_anim_start(&anim);
}

static void start_loading_ring(lv_obj_t *ring)
{
    lv_arc_set_angles(ring, 0, BILI_UI_RING_SWEEP);
    start_rotation(ring, rotate_loading_ring);
}

lv_obj_t *bili_ui_create_spinner(lv_obj_t *parent)
{
    lv_obj_t *ring = create_loading_ring(parent);
    lv_obj_center(ring);
    start_loading_ring(ring);
    return ring;
}

static void draw_boot_logo(lv_event_t *event)
{
    static const int16_t strokes[][4] = {
        {49, 10, 64, 30}, {108, 10, 92, 30},
        {42, 99, 38, 108}, {114, 99, 118, 108},
        {46, 58, 59, 66}, {97, 66, 110, 58},
        {68, 75, 75, 81}, {75, 81, 82, 75}, {82, 75, 89, 81}, {89, 81, 96, 75},
    };
    lv_obj_t *logo = lv_event_get_current_target(event);
    lv_area_t area;
    lv_obj_get_coords(logo, &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_color_t outline = lv_color_hex(BILI_THEME_LOGO);
    lv_opa_t opacity = lv_obj_get_style_opa(logo, LV_PART_MAIN);

    lv_draw_rect_dsc_t body;
    lv_draw_rect_dsc_init(&body);
    body.radius = 16;
    body.bg_color = lv_color_hex(BILI_THEME_PANEL);
    body.bg_opa = opacity;
    body.border_width = 5;
    body.border_color = outline;
    body.border_opa = opacity;
    lv_area_t screen = {area.x1 + 14, area.y1 + 28, area.x1 + 142, area.y1 + 100};
    lv_draw_rect(layer, &body, &screen);

    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = outline;
    line.opa = opacity;
    line.width = 5;
    line.round_start = true;
    line.round_end = true;
    for (size_t i = 0; i < sizeof(strokes) / sizeof(strokes[0]); i++) {
        line.p1 = (lv_point_precise_t){area.x1 + strokes[i][0], area.y1 + strokes[i][1]};
        line.p2 = (lv_point_precise_t){area.x1 + strokes[i][2], area.y1 + strokes[i][3]};
        lv_draw_line(layer, &line);
    }
}

static void fade_boot_logo(void *logo, int32_t opacity)
{
    lv_obj_set_style_opa(logo, (lv_opa_t)opacity, LV_PART_MAIN);
}

static void make_boot_page(lv_obj_t *screen)
{
    s_ui.boot_page = make_page(screen, BILI_THEME_BACKGROUND);
    lv_obj_t *logo = lv_obj_create(s_ui.boot_page);
    lv_obj_remove_style_all(logo);
    lv_obj_remove_flag(logo, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(logo, 156, 116);
    lv_obj_align(logo, LV_ALIGN_CENTER, 0, -26);
    lv_obj_add_event_cb(logo, draw_boot_logo, LV_EVENT_DRAW_MAIN, NULL);

    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, logo);
    lv_anim_set_exec_cb(&anim, fade_boot_logo);
    lv_anim_set_values(&anim, LV_OPA_40, LV_OPA_COVER);
    lv_anim_set_duration(&anim, 380);
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_out);
    lv_anim_start(&anim);

    s_ui.boot_status = lv_label_create(s_ui.boot_page);
    lv_obj_set_style_text_font(s_ui.boot_status, bili_font_get(), LV_PART_MAIN);
    lv_obj_set_style_text_color(s_ui.boot_status, lv_color_hex(BILI_THEME_ICON), LV_PART_MAIN);
    lv_label_set_text(s_ui.boot_status, "正在读取存储卡");
    lv_obj_align(s_ui.boot_status, LV_ALIGN_CENTER, 0, 59);
    lv_obj_align(bili_ui_create_spinner(s_ui.boot_page), LV_ALIGN_CENTER, 0, 99);
}

void bili_ui_set_boot_status(const char *status)
{
    if (s_ui.boot_status != NULL) {
        lv_label_set_text(s_ui.boot_status, status);
    }
}

void bili_ui_set_tab_loading(bili_ui_tab_t tab, bool loading)
{
    if (!s_ui.initialized || tab >= BILI_UI_TAB_COUNT) {
        return;
    }
    lv_obj_t *list = tab_scroll_list(tab);
    lv_obj_t **spinner = &s_ui.tab_spinner[tab];
    if (loading) {
        if (*spinner != NULL || s_ui.refreshing_tab == tab ||
            (tab == BILI_UI_TAB_LOCAL ? s_ui.local_loaded : s_ui.video_count[tab] != 0)) {
            return;
        }
        *spinner = bili_ui_create_spinner(list);
        if (tab == active_tab()) {
            show_toast(s_ui.home_page, NULL);
        }
    } else {
        s_ui.pages[tab].pending = false;
        if (tab == BILI_UI_TAB_SEARCH) {
            bili_ui_finish_refresh(tab);
        }
        if (*spinner == NULL) {
            return;
        }
        lv_obj_delete(*spinner);
        *spinner = NULL;
    }
    lv_obj_t *empty = lv_obj_get_child(list, 0);
    if (empty != NULL && empty != *spinner) {
        lv_obj_set_flag(empty, LV_OBJ_FLAG_HIDDEN, loading);
    }
}

static int32_t refresh_base_gap(const lv_obj_t *list)
{
    return list == s_ui.local_list ? BILI_UI_LOCAL_PAD : BILI_UI_FEED_TOP_PAD;
}

static void show_refresh_progress(lv_obj_t *list, int32_t pull)
{
    bili_ui_tab_t tab = active_tab();
    if (lv_obj_has_flag(s_ui.home_page, LV_OBJ_FLAG_HIDDEN) || list != tab_scroll_list(tab)) {
        return;
    }

    lv_obj_t *indicator = s_ui.refresh_indicator;
    int32_t base_gap = refresh_base_gap(list);
    int32_t threshold = BILI_UI_REFRESH_HEIGHT - base_gap;
    int32_t progress = LV_CLAMP(0, pull, threshold);
    int32_t gap = base_gap + pull;
    int32_t diameter = LV_MIN(BILI_UI_REFRESH_SIZE * progress / threshold,
                              gap - 2 * BILI_UI_REFRESH_GAP);
    lv_obj_set_flag(indicator, LV_OBJ_FLAG_HIDDEN, diameter < 6);
    if (diameter < 6) {
        return;
    }

    int32_t top = (tab == BILI_UI_TAB_SEARCH ? BILI_UI_TOOLBAR_HEIGHT : BILI_UI_REFRESH_TOP) +
                  (gap - diameter) / 2;
    set_loading_ring_size(indicator, diameter);
    lv_obj_align(indicator, LV_ALIGN_TOP_MID, 0, top);
    if (s_ui.refreshing_tab != tab) {
        int32_t sweep = 360 * progress / threshold;
        int32_t start = sweep == 360 ? 0 : 270;
        rotate_loading_ring(indicator, 0);
        lv_arc_set_angles(indicator, start, start + sweep);
    }
}

static void set_refresh_space(void *obj, int32_t space)
{
    lv_obj_t *list = obj;
    lv_obj_t *gap_owner = lv_obj_get_parent(list);
    int32_t parent_pad = refresh_base_gap(list);
    if (list == s_ui.list[BILI_UI_TAB_SEARCH]) {
        gap_owner = list;
    } else if (list != s_ui.local_list) {
        /* Keep the reserved gap above the scrollable viewport. */
        int32_t list_pad = space > 0 ? 0 : BILI_UI_FEED_TOP_PAD;
        lv_obj_set_style_pad_top(list, list_pad, 0);
        parent_pad -= list_pad;
    }
    lv_obj_set_style_pad_top(gap_owner, parent_pad + space, 0);
    s_ui.refresh_space = space;
    s_ui.refresh_space_list = space > 0 ? list : NULL;
    show_refresh_progress(list, space);
}

static void animate_refresh_space(int32_t target)
{
    lv_obj_t *list = s_ui.refresh_space_list;
    if (list == NULL || s_ui.refresh_space == target) {
        return;
    }
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, list);
    lv_anim_set_exec_cb(&anim, set_refresh_space);
    lv_anim_set_values(&anim, s_ui.refresh_space, target);
    lv_anim_set_duration(&anim, BILI_UI_REFRESH_RETURN_MS);
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_out);
    lv_anim_start(&anim);
}

static void update_refresh_indicator(void)
{
    lv_obj_t *indicator = s_ui.refresh_indicator;
    if (indicator == NULL) {
        return;
    }
    lv_anim_delete(indicator, rotate_loading_ring);
    lv_obj_add_flag(indicator, LV_OBJ_FLAG_HIDDEN);
    if (s_ui.refresh_space_list == NULL) {
        return;
    }

    show_refresh_progress(s_ui.refresh_space_list, s_ui.refresh_space);
    if (lv_obj_has_flag(indicator, LV_OBJ_FLAG_HIDDEN) || s_ui.refreshing_tab != active_tab()) {
        return;
    }
    start_loading_ring(indicator);
}

static void refresh_scroll_event(lv_event_t *event)
{
    lv_obj_t *list = lv_event_get_current_target(event);
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_GET_SELF_SIZE) {
        /* Keep elastic scrolling available when the list fits in the viewport. */
        lv_point_t *size = lv_event_get_self_size_info(event);
        size->y = LV_MAX(size->y, lv_obj_get_content_height(list) + 1);
        return;
    }
    if (s_ui.refresh_indicator == NULL) {
        return;
    }

    lv_indev_t *indev = lv_indev_active();
    bili_ui_tab_t tab = active_tab();
    if (code == LV_EVENT_SCROLL_BEGIN) {
        bool can_refresh = tab == BILI_UI_TAB_SEARCH ? s_ui.callbacks.search != NULL :
                           s_ui.callbacks.refresh != NULL;
        if (list == tab_scroll_list(tab) && s_ui.tab_spinner[tab] == NULL &&
            !s_ui.pages[tab].pending && s_ui.refreshing_tab == BILI_UI_TAB_COUNT &&
            can_refresh && indev != NULL &&
            lv_indev_get_state(indev) == LV_INDEV_STATE_PRESSED && lv_indev_get_scroll_obj(indev) == list &&
            lv_obj_get_scroll_top(list) <= 0) {
            if (s_ui.refresh_space_list != NULL) {
                lv_anim_delete(s_ui.refresh_space_list, set_refresh_space);
                set_refresh_space(s_ui.refresh_space_list, 0);
            }
            s_ui.pull_list = list;
        }
        return;
    }
    if (s_ui.pull_list != list) {
        return;
    }

    int32_t pull = -lv_obj_get_scroll_top(list);
    int32_t threshold = BILI_UI_REFRESH_HEIGHT - refresh_base_gap(list);
    if (code == LV_EVENT_SCROLL && indev != NULL && lv_indev_get_state(indev) == LV_INDEV_STATE_PRESSED) {
        show_refresh_progress(list, pull);
    } else if (code == LV_EVENT_SCROLL_THROW_BEGIN || code == LV_EVENT_SCROLL_END ||
               code == LV_EVENT_INDEV_RESET) {
        s_ui.pull_list = NULL;
        if (code == LV_EVENT_SCROLL_THROW_BEGIN && pull > 0) {
            /* Transfer the overscroll to a fixed gap before LVGL starts its scroll throw. */
            lv_indev_reset(indev, list);
            lv_obj_scroll_to_y(list, 0, LV_ANIM_OFF);
            set_refresh_space(list, pull);
            if (pull >= threshold) {
                if (request_page(tab, page_number(tab))) {
                    s_ui.refreshing_tab = tab;
                    update_refresh_indicator();
                    animate_refresh_space(threshold);
                    return;
                }
                show_toast(s_ui.home_page, "暂时无法刷新");
            }
            animate_refresh_space(0);
        } else {
            if (pull > 0) {
                lv_obj_scroll_to_y(list, 0, LV_ANIM_OFF);
            }
            update_refresh_indicator();
        }
    }
}

static void focus_keyboard(lv_obj_t *keyboard, lv_obj_t *field)
{
    if (s_ui.focused_field != NULL && s_ui.focused_field != field) {
        lv_obj_remove_state(s_ui.focused_field, LV_STATE_FOCUSED);
    }
    s_ui.focused_field = field;
    lv_obj_add_state(field, LV_STATE_FOCUSED);
    lv_keyboard_set_textarea(keyboard, field);
    lv_obj_remove_flag(keyboard, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(keyboard);
    bool connection = keyboard == s_ui.connection_keyboard;
    if (connection) {
        lv_obj_align(s_ui.connection_form, LV_ALIGN_CENTER, 0, -BILI_UI_KEYBOARD_HEIGHT / 2);
    }
    if (s_ui.toast != NULL) {
        int32_t margin = connection ? 4 : BILI_UI_TOAST_MARGIN;
        lv_obj_set_y(s_ui.toast, -BILI_UI_KEYBOARD_HEIGHT - margin);
    }
}

static void dismiss_keyboards(void)
{
    if (s_ui.focused_field != NULL) {
        lv_obj_remove_state(s_ui.focused_field, LV_STATE_FOCUSED);
        s_ui.focused_field = NULL;
    }
    lv_obj_add_flag(s_ui.keyboard, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(s_ui.connection_keyboard, LV_OBJ_FLAG_HIDDEN);
    lv_obj_center(s_ui.connection_form);
    if (s_ui.toast != NULL) {
        lv_obj_set_y(s_ui.toast, -BILI_UI_TOAST_MARGIN);
    }
#if LV_USE_IME_PINYIN
    if (s_ui.candidates != NULL) {
        lv_obj_add_flag(s_ui.candidates, LV_OBJ_FLAG_HIDDEN);
    }
#endif
}

static void set_password_hidden(lv_obj_t *field, lv_obj_t *eye, bool hidden)
{
    lv_textarea_set_password_mode(field, hidden);
    lv_label_set_text(lv_obj_get_child(eye, 0), hidden ? LV_SYMBOL_EYE_OPEN : LV_SYMBOL_EYE_CLOSE);
}

static void password_eye_clicked(lv_event_t *event)
{
    lv_obj_t *field = lv_event_get_user_data(event);
    uint32_t cursor = lv_textarea_get_cursor_pos(field);
    set_password_hidden(field, lv_event_get_current_target(event), !lv_textarea_get_password_mode(field));
    lv_textarea_set_cursor_pos(field, (int32_t)cursor);
}

static void outside_keyboard_pressed(lv_event_t *event)
{
    for (lv_obj_t *obj = lv_event_get_param(event); obj != NULL; obj = lv_obj_get_parent(obj)) {
        if (obj == s_ui.keyboard || obj == s_ui.search_ta || obj == s_ui.connection_keyboard ||
            obj == s_ui.connection_name || obj == s_ui.connection_password || obj == s_ui.connection_eye ||
            (lv_obj_get_parent(obj) == s_ui.connection_form && lv_obj_check_type(obj, &lv_button_class))
#if LV_USE_IME_PINYIN
            || obj == s_ui.candidates
#endif
            ) {
            return;
        }
    }
    dismiss_keyboards();
}

static void show_page(lv_obj_t *page)
{
    if (page == s_ui.home_page && (s_ui.usb_enabled || s_ui.usb_pending)) {
        return;
    }
    close_connection_dialog();
    if (s_ui.boot_page != NULL && page != s_ui.boot_page) {
        lv_obj_delete(s_ui.boot_page);
        s_ui.boot_page = NULL;
        s_ui.boot_status = NULL;
    }
    lv_obj_set_flag(s_ui.home_page, LV_OBJ_FLAG_HIDDEN, page != s_ui.home_page);
    lv_obj_set_flag(s_ui.settings_page, LV_OBJ_FLAG_HIDDEN, page != s_ui.settings_page);
    lv_obj_set_flag(s_ui.cache_page, LV_OBJ_FLAG_HIDDEN, page != s_ui.cache_page);
    lv_obj_set_flag(s_ui.server.page, LV_OBJ_FLAG_HIDDEN, page != s_ui.server.page);
    lv_obj_set_flag(s_ui.wifi.page, LV_OBJ_FLAG_HIDDEN, page != s_ui.wifi.page);
    show_toast(page, NULL);
    s_ui.pull_list = NULL;
    update_refresh_indicator();
}

static void update_brightness_controls(bool apply_failed)
{
    uint8_t brightness;
    if (bk_lcd_backlight_get_brightness(&brightness) != BK_OK) {
        lv_obj_add_state(s_ui.brightness_slider, LV_STATE_DISABLED);
        lv_label_set_text(s_ui.brightness_label, "—");
        show_toast(s_ui.settings_page, "无法读取亮度");
        return;
    }
    lv_obj_remove_state(s_ui.brightness_slider, LV_STATE_DISABLED);
    lv_slider_set_value(s_ui.brightness_slider, brightness, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_ui.brightness_label, "%u%%", (unsigned)brightness);
    if (apply_failed) {
        show_toast(s_ui.settings_page, "调整失败");
    }
}

static void set_search_mode(bool enabled)
{
    s_ui.searching = enabled;
    lv_obj_set_flag(s_ui.list[BILI_UI_TAB_SEARCH], LV_OBJ_FLAG_HIDDEN, !enabled);
    lv_obj_set_flag(s_ui.tabview, LV_OBJ_FLAG_HIDDEN, enabled);
    s_ui.pull_list = NULL;
    update_refresh_indicator();
}

bool bili_ui_search_is_current(uint32_t request_id)
{
    return s_ui.searching && s_ui.search_id == request_id;
}

bool bili_ui_get_video(bili_ui_tab_t tab, uint32_t request_id, size_t index,
                       struct bili_video *video)
{
    if (tab >= BILI_UI_ONLINE_TABS || index >= s_ui.video_count[tab] ||
        (tab == BILI_UI_TAB_SEARCH && (!s_ui.searching || s_ui.search_results_id != request_id))) {
        return false;
    }
    if (video != NULL) {
        *video = s_ui.videos[tab][index];
    }
    return true;
}

static void logo_clicked(lv_event_t *event)
{
    (void)event;
    dismiss_keyboards();
    if (s_ui.searching) {
        set_search_mode(false);
        bili_ui_set_videos(BILI_UI_TAB_SEARCH, NULL, 0);
        lv_textarea_set_text(s_ui.search_ta, "");
        show_toast(s_ui.home_page, NULL);
    }
}

static bool request_search(const char *keyword, int page)
{
    uint32_t id = s_ui.search_id + 1U;
    if (id == 0) {
        id = 1;
    }
    if (s_ui.callbacks.search == NULL ||
        s_ui.callbacks.search(s_ui.callbacks.user_ctx, keyword, page, id) != 0) {
        return false;
    }
    s_ui.search_id = id;
    return true;
}

static bool request_page(bili_ui_tab_t tab, int page)
{
    if (tab == BILI_UI_TAB_SEARCH) {
        return request_search(s_ui.search_keyword, page);
    }
    return s_ui.callbacks.refresh != NULL && s_ui.callbacks.refresh(s_ui.callbacks.user_ctx, tab, page) == 0;
}

static void search_submit(void)
{
    if (s_ui.search_ta == NULL || !s_ui.online) {
        return;
    }

    const char *text = lv_textarea_get_text(s_ui.search_ta);
    char keyword[sizeof(s_ui.search_keyword)];
    size_t len = strlen(text);
    while (len > 0 && text[len - 1] == ' ') {
        len--;
    }
    while (len > 0 && *text == ' ') {
        text++;
        len--;
    }
    if (len == 0 || len >= sizeof(keyword)) {
        return;
    }
    memcpy(keyword, text, len);
    keyword[len] = '\0';

    if (!request_search(keyword, 1)) {
        show_toast(s_ui.home_page, "暂时无法搜索");
        return;
    }
    dismiss_keyboards();
    memcpy(s_ui.search_keyword, keyword, len + 1);
    set_search_mode(true);
    bili_ui_set_page(BILI_UI_TAB_SEARCH, 1, false);
    bili_ui_set_videos(BILI_UI_TAB_SEARCH, NULL, 0);
    bili_ui_set_tab_loading(BILI_UI_TAB_SEARCH, true);
}

static bool input_activated(lv_event_code_t code)
{
    lv_indev_t *indev = lv_indev_active();
    return code == LV_EVENT_SHORT_CLICKED ||
           (code == LV_EVENT_FOCUSED && (indev == NULL || lv_indev_get_type(indev) != LV_INDEV_TYPE_POINTER));
}

static void search_event_cb(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);

    if (input_activated(code)) {
        if (s_ui.keyboard != NULL) {
            focus_keyboard(s_ui.keyboard, s_ui.search_ta);
        }
#if LV_USE_IME_PINYIN
        /* The IME candidate panel is a sibling above the keyboard. Keep it in front so
         * the selected Chinese candidates remain tappable after the keyboard is raised. */
        if (s_ui.candidates != NULL) {
            lv_obj_move_foreground(s_ui.candidates);
        }
#endif
    } else if (code == LV_EVENT_READY) {
        search_submit();
    } else if (code == LV_EVENT_CANCEL) {
        dismiss_keyboards();
    }
}

void bili_ui_refresh_settings_levels(void)
{
    if (!s_ui.initialized) {
        return;
    }
    update_brightness_controls(false);
    uint8_t volume = bili_player_get_volume();
    uint8_t density = bili_dm_get_density();
    lv_slider_set_value(s_ui.volume_slider, volume, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_ui.volume_label, "%u%%", (unsigned)volume);
    lv_slider_set_value(s_ui.density_slider, density, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_ui.density_label, "%u%%", (unsigned)density);
    unsigned opacity = bili_dm_get_opacity();
    lv_slider_set_value(s_ui.opacity_slider, opacity, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_ui.opacity_label, "%u%%", opacity);
}

static void show_settings_event_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_SHORT_CLICKED) {
        update_wifi_summary();
        show_page(s_ui.settings_page);
        bili_ui_refresh_settings_levels();
    }
}

static void settings_back_event_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_SHORT_CLICKED) {
        show_page(s_ui.home_page);
    }
}

static void brightness_event_cb(lv_event_t *event)
{
    int32_t value = lv_slider_get_value(lv_event_get_current_target(event));
    bool failed = bk_lcd_backlight_set_brightness((uint8_t)value) != BK_OK;
    update_brightness_controls(failed);
}

static void volume_event_cb(lv_event_t *event)
{
    uint8_t value = (uint8_t)lv_slider_get_value(lv_event_get_current_target(event));
    bili_player_set_volume(value);
    lv_label_set_text_fmt(s_ui.volume_label, "%u%%", (unsigned)value);
}

static void density_event_cb(lv_event_t *event)
{
    uint8_t value = (uint8_t)lv_slider_get_value(lv_event_get_current_target(event));
    bili_dm_set_density(value);
    lv_label_set_text_fmt(s_ui.density_label, "%u%%", (unsigned)value);
}

static void opacity_event_cb(lv_event_t *event)
{
    uint8_t value = (uint8_t)lv_slider_get_value(lv_event_get_current_target(event));
    bili_dm_set_opacity(value);
    lv_label_set_text_fmt(s_ui.opacity_label, "%u%%", (unsigned)value);
}

static void usb_disk_clicked(lv_event_t *event)
{
    (void)event;
    if (s_ui.callbacks.usb_disk != NULL &&
        s_ui.callbacks.usb_disk(s_ui.callbacks.user_ctx, !s_ui.usb_enabled) == 0) {
        s_ui.usb_pending = true;
        lv_obj_add_state(s_ui.settings_back, LV_STATE_DISABLED);
        lv_obj_add_state(s_ui.usb_button, LV_STATE_DISABLED);
        show_toast(s_ui.settings_page, "正在切换…");
    }
}

static void notify_tab_changed(bili_ui_tab_t tab)
{
    /* Coalesce notifications from the tab and swipe paths. */
    if (tab >= BILI_UI_TAB_COUNT || (s_ui.tab_reported && s_ui.reported_tab == tab)) {
        return;
    }
    s_ui.reported_tab = tab;
    s_ui.tab_reported = true;
    s_ui.pull_list = NULL;
    update_refresh_indicator();
    if (s_ui.callbacks.tab_changed != NULL && tab != s_ui.refreshing_tab &&
        s_ui.tab_spinner[tab] == NULL &&
        (tab == BILI_UI_TAB_LOCAL ? !s_ui.local_loaded : s_ui.video_count[tab] == 0) &&
        s_ui.callbacks.tab_changed(s_ui.callbacks.user_ctx, tab) == 0) {
        bili_ui_set_tab_loading(tab, true);
    }
}

static void tab_event_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_VALUE_CHANGED || s_ui.searching) {
        return;
    }

    notify_tab_changed(active_tab());
}

static void tab_button_event_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_SHORT_CLICKED) {
        lv_obj_t *button = lv_event_get_current_target(event);
        int32_t index = lv_obj_get_index_by_type(button, &lv_button_class);
        if (index >= 0 && index < BILI_UI_HOME_TABS) {
            bili_ui_tab_t tab = index == BILI_UI_TAB_SEARCH ? BILI_UI_TAB_LOCAL : (bili_ui_tab_t)index;
            lv_tabview_set_active(s_ui.tabview, (uint32_t)index, LV_ANIM_OFF);
            lv_obj_scroll_to_y(tab_scroll_list(tab), 0, LV_ANIM_OFF);
            notify_tab_changed(tab);
        }
    }
}

static void card_event_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) != LV_EVENT_SHORT_CLICKED) {
        return;
    }

    const card_context_t *ctx = lv_event_get_user_data(event);
    if (ctx != NULL && s_ui.callbacks.video_selected != NULL) {
        s_ui.callbacks.video_selected(s_ui.callbacks.user_ctx, ctx->tab, &ctx->video);
    }
}

static size_t utf8_decode_one(const unsigned char *src, uint32_t *codepoint)
{
    unsigned char lead = src[0];

    if (lead < 0x80) {
        *codepoint = lead;
        return 1;
    }

    if (lead >= 0xC2 && lead <= 0xDF && src[1] != 0 && (src[1] & 0xC0) == 0x80) {
        *codepoint = ((uint32_t)(lead & 0x1F) << 6) | (src[1] & 0x3F);
        return 2;
    }

    if (lead >= 0xE0 && lead <= 0xEF && src[1] != 0 && src[2] != 0 &&
        (src[1] & 0xC0) == 0x80 && (src[2] & 0xC0) == 0x80 &&
        !(lead == 0xE0 && src[1] < 0xA0) && !(lead == 0xED && src[1] >= 0xA0)) {
        *codepoint = ((uint32_t)(lead & 0x0F) << 12) |
                     ((uint32_t)(src[1] & 0x3F) << 6) | (src[2] & 0x3F);
        return 3;
    }

    if (lead >= 0xF0 && lead <= 0xF4 && src[1] != 0 && src[2] != 0 && src[3] != 0 &&
        (src[1] & 0xC0) == 0x80 && (src[2] & 0xC0) == 0x80 && (src[3] & 0xC0) == 0x80 &&
        !(lead == 0xF0 && src[1] < 0x90) && !(lead == 0xF4 && src[1] > 0x8F)) {
        *codepoint = ((uint32_t)(lead & 0x07) << 18) |
                     ((uint32_t)(src[1] & 0x3F) << 12) |
                     ((uint32_t)(src[2] & 0x3F) << 6) | (src[3] & 0x3F);
        return 4;
    }

    return 0;
}

static void utf8_font_fallback(const char *src, char *dst, size_t size)
{
    const unsigned char *p = (const unsigned char *)src;
    size_t out = 0;

    if (dst == NULL || size == 0) {
        return;
    }
    dst[0] = '\0';
    if (p == NULL) {
        return;
    }

    while (*p != 0 && out + 1 < size) {
        uint32_t codepoint = 0;
        size_t codepoint_bytes = utf8_decode_one(p, &codepoint);
        lv_font_glyph_dsc_t glyph_dsc;
        bool has_glyph = codepoint_bytes != 0 &&
                         lv_font_get_glyph_dsc(bili_font_get(),
                                               &glyph_dsc, codepoint, 0) &&
                         !glyph_dsc.is_placeholder;

        if (!has_glyph) {
            /* Keep unsupported or malformed input visible without passing invalid UTF-8 on. */
            dst[out++] = '?';
            p += codepoint_bytes != 0 ? codepoint_bytes : 1;
            continue;
        }

        if (out + codepoint_bytes >= size) {
            break;
        }
        memcpy(&dst[out], p, codepoint_bytes);
        out += codepoint_bytes;
        p += codepoint_bytes;
    }
    dst[out] = '\0';
}

static void format_duration(uint32_t seconds, char *out, size_t size)
{
    uint32_t hours = seconds / 3600;
    uint32_t minutes = (seconds / 60) % 60;
    uint32_t secs = seconds % 60;

    if (hours != 0) {
        snprintf(out, size, "%u:%02u:%02u", (unsigned)hours, (unsigned)minutes, (unsigned)secs);
    } else {
        snprintf(out, size, "%u:%02u", (unsigned)minutes, (unsigned)secs);
    }
}

static void format_views(uint32_t views, char *out, size_t size)
{
    if (views >= 100000000) {
        snprintf(out, size, "%u.%u亿次播放", (unsigned)(views / 100000000),
                 (unsigned)((views % 100000000) / 10000000));
    } else if (views >= 10000) {
        snprintf(out, size, "%u.%u万播放", (unsigned)(views / 10000),
                 (unsigned)((views % 10000) / 1000));
    } else {
        snprintf(out, size, "%u次播放", (unsigned)views);
    }
}

static lv_obj_t *make_cover_placeholder(lv_obj_t *cover_box)
{
    lv_obj_t *label = lv_label_create(cover_box);
    lv_obj_set_style_text_font(label, bili_font_get(), 0);
    lv_label_set_text(label, "暂无封面");
    lv_obj_set_style_text_color(label, lv_color_hex(BILI_THEME_ICON), 0);
    lv_obj_center(label);
    return label;
}

static void make_card(bili_ui_tab_t tab, size_t index)
{
    const struct bili_video *video = &s_ui.videos[tab][index];
    card_context_t *ctx = &s_ui.card_ctx[tab][index];
    char title[sizeof(video->title)];
    char author[sizeof(video->author)];
    char duration[20];
    char views[32];

    ctx->tab = tab;
    ctx->video = *video;
    utf8_font_fallback(video->title, title, sizeof(title));
    utf8_font_fallback(video->author, author, sizeof(author));
    format_duration(video->duration, duration, sizeof(duration));
    format_views(video->views, views, sizeof(views));

    lv_obj_t *card = lv_button_create(s_ui.list[tab]);
    lv_obj_set_size(card, BILI_UI_CARD_WIDTH, BILI_UI_CARD_HEIGHT);
    style_button(card, BILI_THEME_PANEL, BILI_THEME_TEXT);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_add_event_cb(card, card_event_cb, LV_EVENT_SHORT_CLICKED, ctx);

    lv_obj_t *cover_box = lv_obj_create(card);
    lv_obj_set_size(cover_box, BILI_COVER_WIDTH, BILI_COVER_HEIGHT);
    lv_obj_align(cover_box, LV_ALIGN_TOP_MID, 0, 8);
    lv_obj_clear_flag(cover_box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    style_surface(cover_box, BILI_THEME_COVER_PLACEHOLDER);

    s_ui.cover_placeholder[tab][index] = video->cover[0] != '\0' ?
        bili_ui_create_spinner(cover_box) : make_cover_placeholder(cover_box);

    lv_obj_t *cover = lv_image_create(cover_box);
    lv_obj_set_size(cover, BILI_COVER_WIDTH, BILI_COVER_HEIGHT);
    lv_obj_set_style_bg_opa(cover, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(cover, 0, 0);
    lv_image_set_inner_align(cover, LV_IMAGE_ALIGN_CENTER);
    lv_image_set_antialias(cover, false);
    lv_obj_center(cover);
    s_ui.cover_image[tab][index] = cover;

    lv_obj_t *duration_label = lv_label_create(cover_box);
    lv_label_set_text(duration_label, duration);
    lv_obj_set_style_bg_color(duration_label, lv_color_hex(BILI_THEME_TEXT), 0);
    lv_obj_set_style_bg_opa(duration_label, LV_OPA_80, 0);
    lv_obj_set_style_text_color(duration_label, lv_color_hex(BILI_THEME_PANEL), 0);
    lv_obj_set_style_radius(duration_label, 3, 0);
    lv_obj_set_style_pad_hor(duration_label, 4, 0);
    lv_obj_align(duration_label, LV_ALIGN_BOTTOM_RIGHT, -4, -4);

    lv_obj_t *title_label = lv_label_create(card);
    lv_obj_set_style_text_font(title_label, bili_font_get(), 0);
    if (title[0] == '\0') {
        snprintf(title, sizeof(title), "视频 %.12s", video->bvid);
    }
    lv_label_set_text(title_label, title);
    lv_label_set_long_mode(title_label, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_size(title_label, BILI_COVER_WIDTH, 36);
    lv_obj_align(title_label, LV_ALIGN_TOP_MID, 0, 122);

    lv_obj_t *author_label = lv_label_create(card);
    lv_obj_add_style(author_label, &s_card_metadata_style, 0);
    lv_obj_set_style_text_font(author_label, bili_font_get(), 0);
    lv_label_set_text(author_label, author[0] != '\0' ? author : "未知作者");
    lv_label_set_long_mode(author_label, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(author_label, 108);
    lv_obj_set_x(author_label, 12);
    lv_obj_set_style_text_color(author_label, lv_color_hex(BILI_THEME_MUTED), 0);

    lv_obj_t *views_label = lv_label_create(card);
    lv_obj_add_style(views_label, &s_card_metadata_style, 0);
    lv_obj_set_style_text_font(views_label, bili_font_get(), 0);
    lv_label_set_text(views_label, views);
    lv_obj_set_align(views_label, LV_ALIGN_TOP_RIGHT);
    lv_obj_set_x(views_label, -12);
    lv_obj_set_style_text_color(views_label, lv_color_hex(BILI_THEME_MUTED), 0);
}

static void change_page(lv_event_t *event)
{
    bili_ui_tab_t tab = active_tab();
    int direction = lv_event_get_user_data(event) == NULL ? -1 : 1;
    int page = page_number(tab);
    if (s_ui.pages[tab].pending || s_ui.refreshing_tab == tab ||
        s_ui.tab_spinner[tab] != NULL ||
        (direction < 0 ? page == 1 : !s_ui.pages[tab].has_next)) {
        return;
    }
    if (request_page(tab, page + direction)) {
        s_ui.pages[tab].pending = true;
        show_toast(s_ui.home_page, "正在加载…");
    } else {
        show_toast(s_ui.home_page, "暂时无法刷新");
    }
}

static void make_page_buttons(bili_ui_tab_t tab)
{
    int page = page_number(tab);
    if (page == 1 && !s_ui.pages[tab].has_next) {
        return;
    }
    lv_obj_t *row = lv_obj_create(tab_scroll_list(tab));
    style_surface(row, BILI_THEME_BACKGROUND);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(row, LV_PCT(100), 46);
    lv_obj_t *previous = make_button(row, "上一页", NULL);
    lv_obj_t *next = make_button(row, "下一页", NULL);
    const lv_font_t *font = bili_font_get();
    lv_obj_set_style_text_font(lv_obj_get_child(previous, 0), font, 0);
    lv_obj_set_style_text_font(lv_obj_get_child(next, 0), font, 0);
    lv_obj_set_size(previous, 116, 40);
    lv_obj_set_size(next, 116, 40);
    lv_obj_align(previous, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_align(next, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_state(previous, LV_STATE_DISABLED, page == 1);
    lv_obj_set_state(next, LV_STATE_DISABLED, !s_ui.pages[tab].has_next);
    lv_obj_add_event_cb(previous, change_page, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(next, change_page, LV_EVENT_SHORT_CLICKED, row);

    lv_obj_t *number = lv_label_create(row);
    lv_obj_set_style_text_font(number, font, 0);
    lv_label_set_text_fmt(number, "第 %d 页", page);
    lv_obj_center(number);
}

static void redraw_list(bili_ui_tab_t tab)
{
    if (!s_ui.initialized || tab >= BILI_UI_ONLINE_TABS || s_ui.list[tab] == NULL) {
        return;
    }

    lv_obj_clean(s_ui.list[tab]);
    for (size_t i = 0; i < BILI_UI_MAX_VIDEOS; i++) {
        if (s_ui.covers[tab][i].pixels != NULL) {
            lv_image_cache_drop(&s_ui.cover_source[tab][i]);
            bili_cover_release(&s_ui.covers[tab][i]);
        }
    }
    memset(s_ui.cover_image[tab], 0, sizeof(s_ui.cover_image[tab]));
    memset(s_ui.cover_placeholder[tab], 0, sizeof(s_ui.cover_placeholder[tab]));
    for (size_t i = 0; i < s_ui.video_count[tab]; i++) {
        make_card(tab, i);
    }

    if (s_ui.video_count[tab] == 0) {
        lv_obj_t *empty = lv_label_create(s_ui.list[tab]);
        lv_obj_set_style_text_font(empty, bili_font_get(), 0);
        lv_label_set_text(empty, "暂无视频，下拉刷新");
        lv_obj_set_style_text_color(empty, lv_color_hex(BILI_THEME_MUTED), 0);
    }
    make_page_buttons(tab);
    lv_obj_scroll_to_y(s_ui.list[tab], 0, LV_ANIM_OFF);
}

static lv_obj_t *make_settings_header(lv_obj_t *page, const char *title, lv_event_cb_t back)
{
    lv_obj_t *header = lv_obj_create(page);
    style_surface(header, BILI_THEME_BACKGROUND);
    lv_obj_remove_flag(header, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(header, BILI_UI_SCREEN_W, 56);
    lv_obj_t *back_button = make_button(header, LV_SYMBOL_LEFT, back);
    style_nav_button(back_button);
    lv_obj_align(back_button, LV_ALIGN_LEFT_MID, 28, 0);
    lv_obj_t *label = lv_label_create(header);
    lv_obj_set_style_text_font(label, bili_font_get(), 0);
    lv_label_set_text(label, title);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 73, 0);
    return back_button;
}

static lv_obj_t *make_settings_group(lv_obj_t *page, const char *title, int32_t top, int32_t height)
{
    lv_obj_t *label = lv_label_create(page);
    lv_obj_set_style_text_font(label, bili_font_get(), 0);
    lv_obj_set_style_text_color(label, lv_color_hex(BILI_THEME_MUTED), 0);
    lv_label_set_text(label, title);
    lv_obj_add_style(label, &s_settings_text_style, 0);
    lv_obj_set_pos(label, 34, top - BILI_UI_SETTINGS_TITLE_OFFSET);

    lv_obj_t *group = lv_obj_create(page);
    style_surface(group, BILI_THEME_PANEL);
    lv_obj_set_style_radius(group, 14, 0);
    lv_obj_remove_flag(group, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(group, BILI_UI_SCREEN_W - 48, height);
    lv_obj_align(group, LV_ALIGN_TOP_MID, 0, top);
    return group;
}

static lv_obj_t *make_settings_row(lv_obj_t *group, const char *title, const char *symbol,
                                   int32_t y, lv_event_cb_t callback, bool chevron)
{
    lv_obj_t *row = make_button(group, title, callback);
    style_button(row, BILI_THEME_PANEL, BILI_THEME_TEXT);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_size(row, LV_PCT(100), BILI_UI_SETTINGS_ROW_HEIGHT);
    lv_obj_set_pos(row, 0, y);
    lv_obj_t *label = lv_obj_get_child(row, 0);
    lv_obj_set_style_text_font(label, bili_font_get(), 0);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 49, 0);

    lv_obj_t *icon = lv_label_create(row);
    lv_obj_set_style_text_font(icon, LV_FONT_DEFAULT, 0);
    lv_obj_set_style_text_color(icon, lv_color_hex(BILI_THEME_ICON), 0);
    lv_label_set_text(icon, symbol);
    lv_obj_align(icon, LV_ALIGN_LEFT_MID, 13, 0);
    if (chevron) {
        lv_obj_t *arrow = lv_label_create(row);
        lv_obj_set_style_text_font(arrow, LV_FONT_DEFAULT, 0);
        lv_obj_set_style_text_color(arrow, lv_color_hex(BILI_THEME_MUTED), 0);
        lv_label_set_text(arrow, LV_SYMBOL_RIGHT);
        lv_obj_align(arrow, LV_ALIGN_RIGHT_MID, -12, 0);
    }
    return row;
}

static lv_obj_t *make_settings_summary(lv_obj_t *row, const char *text)
{
    lv_obj_t *label = lv_label_create(row);
    lv_obj_set_style_text_font(label, bili_font_get(), 0);
    lv_obj_set_style_text_color(label, lv_color_hex(BILI_THEME_MUTED), 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_size(label, 230, 24);
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(label, LV_ALIGN_RIGHT_MID, -39, 0);
    lv_label_set_text(label, text);
    return label;
}

static lv_obj_t *make_settings_slider(lv_obj_t *group, const char *title, int32_t y,
                                     const char *symbol, lv_event_cb_t draw_icon,
                                     lv_obj_t **value, lv_event_cb_t callback)
{
    int32_t middle = y + 19;
    lv_obj_t *label = lv_label_create(group);
    lv_obj_set_style_text_font(label, bili_font_get(), 0);
    lv_label_set_text(label, title);
    lv_obj_add_style(label, &s_settings_text_style, 0);
    lv_obj_align(label, LV_ALIGN_TOP_LEFT, 49, middle + 1);
    *value = lv_label_create(group);
    lv_obj_set_style_text_font(*value, bili_font_get(), 0);
    lv_obj_set_style_text_color(*value, lv_color_hex(BILI_THEME_MUTED), 0);
    lv_obj_add_style(*value, &s_settings_text_style, 0);
    lv_obj_align(*value, LV_ALIGN_TOP_RIGHT, -17, middle + 1);
    lv_obj_t *slider = lv_slider_create(group);
    lv_obj_set_size(slider, 192, 7);
    lv_obj_set_pos(slider, 141, middle - 3);
    lv_obj_set_ext_click_area(slider, 12);
    lv_obj_set_style_bg_color(slider, lv_color_hex(BILI_THEME_SLIDER_TRACK), LV_PART_MAIN);
    lv_obj_set_style_bg_color(slider, lv_color_hex(BILI_THEME_SLIDER_FILL), LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(slider, lv_color_hex(BILI_THEME_ACCENT), LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 5, LV_PART_KNOB);
    lv_obj_add_event_cb(slider, callback, LV_EVENT_VALUE_CHANGED, NULL);
    if (draw_icon != NULL) {
        lv_obj_t *icon = lv_obj_create(group);
        lv_obj_remove_style_all(icon);
        lv_obj_remove_flag(icon, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(icon, 21, 21);
        lv_obj_set_pos(icon, 13, middle - 10);
        lv_obj_set_style_text_color(icon, lv_color_hex(BILI_THEME_ICON), 0);
        lv_obj_add_event_cb(icon, draw_icon, LV_EVENT_DRAW_MAIN, NULL);
    } else {
        const lv_font_t *font = LV_FONT_DEFAULT;
        lv_obj_t *icon = lv_label_create(group);
        lv_obj_set_style_text_font(icon, font, 0);
        lv_obj_set_style_text_color(icon, lv_color_hex(BILI_THEME_ICON), 0);
        lv_obj_set_style_text_align(icon, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_width(icon, 21);
        lv_label_set_text(icon, symbol);
        lv_obj_set_pos(icon, 13, middle + 6 - font->line_height + font->base_line);
    }
    return slider;
}

static lv_obj_t *make_connection_field(lv_obj_t *form, const char *hint, uint32_t max_length,
                                       int32_t y, lv_event_cb_t event_cb)
{
    lv_obj_t *field = lv_textarea_create(form);
    lv_obj_align(field, LV_ALIGN_TOP_MID, 0, y);
    lv_obj_remove_flag(field, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_textarea_set_one_line(field, true);
    lv_obj_set_size(field, BILI_UI_CONNECTION_FIELD_WIDTH, BILI_UI_CONNECTION_FIELD_HEIGHT);
    lv_obj_set_scrollbar_mode(field, LV_SCROLLBAR_MODE_OFF);
    lv_textarea_set_max_length(field, max_length);
    lv_textarea_set_placeholder_text(field, hint);
    style_textarea(field, BILI_THEME_CONTROL, BILI_THEME_FOCUS);
    lv_obj_set_style_anim_duration(field, 0, LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_add_event_cb(field, event_cb, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(field, event_cb, LV_EVENT_FOCUSED, NULL);
    lv_obj_add_event_cb(field, event_cb, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(field, event_cb, LV_EVENT_CANCEL, NULL);
    return field;
}

static lv_obj_t *make_connection_action(lv_obj_t *form, const char *label, bool right,
                                        int32_t y, lv_event_cb_t event_cb)
{
    lv_obj_t *button = make_button(form, label, event_cb);
    lv_obj_set_size(button, (BILI_UI_CONNECTION_FIELD_WIDTH - BILI_UI_CONNECTION_PAD) / 2,
                    BILI_UI_CONNECTION_ACTION_HEIGHT);
    lv_obj_align(button, right ? LV_ALIGN_TOP_RIGHT : LV_ALIGN_TOP_LEFT,
                 right ? -BILI_UI_CONNECTION_PAD : BILI_UI_CONNECTION_PAD, y);
    lv_obj_set_style_text_font(lv_obj_get_child(button, 0), bili_font_get(), 0);
    return button;
}

static lv_obj_t *make_password_eye(lv_obj_t *form, lv_obj_t *field)
{
    lv_obj_set_style_pad_right(field, 48, 0);
    lv_obj_t *button = make_button(form, LV_SYMBOL_EYE_OPEN, NULL);
    lv_obj_remove_style_all(button);
    lv_obj_remove_flag(button, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_set_size(button, 44, 44);
    lv_obj_align_to(button, field, LV_ALIGN_OUT_RIGHT_MID, -46, 0);
    lv_obj_add_event_cb(button, password_eye_clicked, LV_EVENT_SHORT_CLICKED, field);
    lv_obj_t *label = lv_obj_get_child(button, 0);
    lv_obj_set_style_text_font(label, LV_FONT_DEFAULT, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(BILI_THEME_MUTED), 0);
    set_password_hidden(field, button, true);
    return button;
}

static lv_obj_t *make_connection_keyboard(lv_obj_t *page, lv_obj_t *field)
{
    lv_obj_t *keyboard = lv_keyboard_create(page);
    style_key_panel(keyboard);
    lv_obj_set_style_text_font(keyboard, LV_FONT_DEFAULT, LV_PART_ITEMS);
    lv_keyboard_set_textarea(keyboard, field);
    lv_keyboard_set_mode(keyboard, LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_obj_set_size(keyboard, BILI_UI_SCREEN_W, BILI_UI_KEYBOARD_HEIGHT);
    lv_obj_align(keyboard, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_add_flag(keyboard, LV_OBJ_FLAG_HIDDEN);
    return keyboard;
}

static void close_connection_dialog(void)
{
    dismiss_keyboards();
    if (s_ui.connection_page != NULL) {
        lv_obj_add_flag(s_ui.connection_overlay, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_ui.connection_page->page, LV_OBJ_FLAG_HIDDEN);
        lv_textarea_set_text(s_ui.connection_password, "");
        set_password_hidden(s_ui.connection_password, s_ui.connection_eye, true);
        s_ui.connection_page = NULL;
    }
}

static void connection_cancel(lv_event_t *event)
{
    (void)event;
    close_connection_dialog();
}

static void connection_field_event(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    if (input_activated(code) && s_ui.connection_page != NULL) {
        focus_keyboard(s_ui.connection_keyboard, lv_event_get_current_target(event));
    } else if (code == LV_EVENT_READY || code == LV_EVENT_CANCEL) {
        dismiss_keyboards();
    }
}

static void open_connection_dialog(connection_page_t *page, const char *name,
                                   const char *password, bool saved)
{
    bool wifi = page == &s_ui.wifi;
    show_toast(page->page, NULL);
    s_ui.connection_page = page;
    snprintf(s_ui.edited_name, sizeof(s_ui.edited_name), "%s", saved ? name : "");
    lv_label_set_text(s_ui.connection_title, saved ? "详细信息" : (wifi ? "添加网络" : "添加服务"));
    lv_obj_set_flag(s_ui.connection_delete, LV_OBJ_FLAG_HIDDEN, !saved);
    lv_obj_set_flag(s_ui.connection_save, LV_OBJ_FLAG_HIDDEN, !saved);
    lv_obj_set_height(s_ui.connection_form, saved ? BILI_UI_CONNECTION_DETAILS_HEIGHT : BILI_UI_CONNECTION_FORM_HEIGHT);
    lv_textarea_set_max_length(s_ui.connection_name, wifi ? BILI_UI_WIFI_SSID_MAX : BILI_SERVER_URL_MAX - 1);
    lv_textarea_set_max_length(s_ui.connection_password, wifi ? BILI_UI_WIFI_PSK_MAX : BILI_SERVER_TOKEN_MAX);
    lv_textarea_set_placeholder_text(s_ui.connection_name, wifi ? "网络名称" : "服务地址");
    lv_textarea_set_placeholder_text(s_ui.connection_password, wifi ? "密码（开放网络可留空）" : "密码（从服务端获取）");
    lv_textarea_set_text(s_ui.connection_name, name);
    lv_textarea_set_text(s_ui.connection_password, password);
    set_password_hidden(s_ui.connection_password, s_ui.connection_eye, true);
    lv_obj_add_flag(page->page, LV_OBJ_FLAG_HIDDEN);
    lv_obj_remove_flag(s_ui.connection_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_ui.connection_overlay);
}

static void connection_submit(lv_event_t *event)
{
    connection_page_t *page = s_ui.connection_page;
    bool wifi = page == &s_ui.wifi;
    const char *name = lv_textarea_get_text(s_ui.connection_name);
    const char *password = lv_textarea_get_text(s_ui.connection_password);
    bool save = lv_event_get_current_target(event) == s_ui.connection_save;
    const bili_ui_callbacks_t *cb = &s_ui.callbacks;
    int ret = -1;
    if (save) {
        if (cb->edit_connection != NULL) {
            ret = cb->edit_connection(cb->user_ctx, wifi, s_ui.edited_name, name, password);
        }
    } else if (!wifi && bili_wifi_bk_state() != BILI_WIFI_CONNECTED) {
        show_toast(page->page, BILI_UI_SERVER_WIFI_REQUIRED);
        return;
    } else if (*name != '\0') {
        if (wifi && cb->join_wifi != NULL) {
            ret = cb->join_wifi(cb->user_ctx, name, password);
        } else if (!wifi && cb->server != NULL) {
            ret = cb->server(cb->user_ctx, name, password);
        }
    }
    if (ret == 0) {
        close_connection_dialog();
        show_toast(page->page, save ? "正在保存…" : "正在连接…");
    } else {
        show_toast(page->page, wifi ? "请检查网络名称和密码" : "请检查地址和密码");
    }
}

static void connection_delete(lv_event_t *event)
{
    (void)event;
    connection_page_t *page = s_ui.connection_page;
    if (s_ui.callbacks.history != NULL &&
        s_ui.callbacks.history(s_ui.callbacks.user_ctx, page == &s_ui.wifi, true, s_ui.edited_name) == 0) {
        close_connection_dialog();
    } else {
        show_toast(page->page, "请稍后重试");
    }
}

static void connection_add(lv_event_t *event)
{
    connection_page_t *page = lv_event_get_user_data(event);
    open_connection_dialog(page, "", "", false);
    focus_keyboard(s_ui.connection_keyboard, s_ui.connection_name);
}

static const char *saved_name(connection_page_t *page, size_t index)
{
    return page == &s_ui.wifi ? s_ui.history_wifi[index].ssid : s_ui.history_server[index];
}

static void open_saved_connection(connection_page_t *page, size_t index)
{
    const char *password = page == &s_ui.wifi ? s_ui.history_wifi[index].psk : s_ui.history_token[index];
    open_connection_dialog(page, saved_name(page, index), password, true);
}

static void connection_saved(lv_event_t *event)
{
    lv_obj_t *row = lv_event_get_current_target(event);
    connection_page_t *page = lv_event_get_user_data(event);
    size_t index = (size_t)(uintptr_t)lv_obj_get_user_data(row);
    if (index < BILI_HISTORY_MAX) {
        open_saved_connection(page, index);
    }
}

static size_t find_saved_connection(connection_page_t *page, const char *name)
{
    if (*name != '\0') {
        for (size_t i = 0; i < BILI_HISTORY_MAX; i++) {
            if (strcmp(name, saved_name(page, i)) == 0) {
                return i;
            }
        }
    }
    return BILI_HISTORY_MAX;
}

static void connection_result(lv_event_t *event)
{
    connection_page_t *page = lv_event_get_user_data(event);
    const char *name = lv_obj_get_user_data(lv_event_get_current_target(event));
    open_connection_dialog(page, name, "", false);
    focus_keyboard(s_ui.connection_keyboard, s_ui.connection_password);
}

static void add_connection_result(connection_page_t *page, const char *name, const char *display)
{
    lv_obj_t *row = lv_list_add_button(page->results, page == &s_ui.wifi ? LV_SYMBOL_WIFI : LV_SYMBOL_DRIVE, display);
    style_list_row(row);
    lv_obj_t *raw = lv_label_create(row);
    lv_label_set_text(raw, name);
    lv_obj_add_flag(raw, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_user_data(row, (void *)lv_label_get_text(raw));
    lv_obj_add_event_cb(row, connection_result, LV_EVENT_SHORT_CLICKED, page);
}

static void redraw_connections(connection_page_t *page)
{
    bool wifi = page == &s_ui.wifi;
    const char *current = wifi ?
        (bili_wifi_bk_state() == BILI_WIFI_CONNECTED ? bili_wifi_bk_current_ssid() : "") :
        s_ui.configured_server;
    size_t current_index = find_saved_connection(page, current);
    lv_obj_clean(page->saved);
    for (size_t i = 0; i < BILI_HISTORY_MAX; i++) {
        const char *name = saved_name(page, i);
        if (*name == '\0' || i == current_index) {
            continue;
        }
        char label[BILI_SERVER_URL_MAX];
        utf8_font_fallback(name, label, sizeof(label));
        lv_obj_t *row = lv_list_add_button(page->saved, wifi ? LV_SYMBOL_WIFI : LV_SYMBOL_DRIVE, label);
        style_list_row(row);
        lv_obj_set_user_data(row, (void *)(uintptr_t)i);
        lv_obj_add_event_cb(row, connection_saved, LV_EVENT_SHORT_CLICKED, page);
    }
    lv_obj_set_flag(page->saved, LV_OBJ_FLAG_HIDDEN, lv_obj_get_child_count(page->saved) == 0);
    char label[BILI_SERVER_URL_MAX];
    utf8_font_fallback(current, label, sizeof(label));
    lv_label_set_text(lv_obj_get_child(page->current, 0), *label != '\0' ? label : (wifi ? "未连接" : "未设置"));
    lv_obj_set_user_data(page->current, (void *)(uintptr_t)current_index);
    lv_obj_set_flag(page->current, LV_OBJ_FLAG_CLICKABLE, current_index < BILI_HISTORY_MAX);
    lv_obj_set_flag(lv_obj_get_child(page->current, -1), LV_OBJ_FLAG_HIDDEN, current_index == BILI_HISTORY_MAX);

    bool found = false;
    for (uint32_t i = 0; i < lv_obj_get_child_count(page->results); i++) {
        lv_obj_t *row = lv_obj_get_child(page->results, i);
        const char *name = lv_obj_get_user_data(row);
        bool available = strcmp(name, current) != 0 && find_saved_connection(page, name) == BILI_HISTORY_MAX;
        lv_obj_set_flag(row, LV_OBJ_FLAG_HIDDEN, !available);
        found |= available;
    }
    lv_obj_set_flag(page->results, LV_OBJ_FLAG_HIDDEN, !found);
}

static void rotate_scan_icon(void *icon, int32_t angle)
{
    lv_obj_set_style_transform_rotation(icon, angle * 10, 0);
}

static void set_connection_loading(connection_page_t *page, bool loading)
{
    if (lv_obj_has_state(page->scan, LV_STATE_DISABLED) == loading) {
        return;
    }
    lv_obj_set_state(page->scan, LV_STATE_DISABLED, loading);
    lv_obj_t *icon = lv_obj_get_child(page->scan, 0);
    if (loading) {
        start_rotation(icon, rotate_scan_icon);
    } else {
        lv_anim_delete(icon, rotate_scan_icon);
        rotate_scan_icon(icon, 0);
    }
}

static void scan_connections(connection_page_t *page)
{
    bool wifi = page == &s_ui.wifi;
    if (lv_obj_has_state(page->scan, LV_STATE_DISABLED)) {
        return;
    }
    if (!wifi && bili_wifi_bk_state() != BILI_WIFI_CONNECTED) {
        show_toast(page->page, BILI_UI_SERVER_WIFI_REQUIRED);
        return;
    }
    const bili_ui_callbacks_t *cb = &s_ui.callbacks;
    int ret = -1;
    if (wifi && cb->scan_wifi != NULL) {
        ret = cb->scan_wifi(cb->user_ctx);
    } else if (!wifi && cb->server != NULL) {
        ret = cb->server(cb->user_ctx, NULL, NULL);
    }
    if (ret == 0) {
        set_connection_loading(page, true);
    }
    show_toast(page->page, ret == 0 ? "正在扫描…" : "无法扫描");
}

static void connection_scan_clicked(lv_event_t *event)
{
    scan_connections(lv_event_get_user_data(event));
}

static void open_connection_page(connection_page_t *page)
{
    show_page(page->page);
    redraw_connections(page);
    lv_obj_scroll_to_y(lv_obj_get_parent(page->current), 0, LV_ANIM_OFF);
    scan_connections(page);
}

static void show_wifi_event_cb(lv_event_t *event)
{
    (void)event;
    open_connection_page(&s_ui.wifi);
}

static void server_page_event(lv_event_t *event)
{
    (void)event;
    open_connection_page(&s_ui.server);
}

static void connection_back(lv_event_t *event)
{
    show_settings_event_cb(event);
}

static lv_obj_t *connection_list(lv_obj_t *body)
{
    lv_obj_t *list = make_scroll_list(body);
    lv_obj_remove_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(list, lv_color_hex(BILI_THEME_PANEL), 0);
    lv_obj_set_style_radius(list, 14, 0);
    lv_obj_set_size(list, LV_PCT(100), LV_SIZE_CONTENT);
    return list;
}

static lv_obj_t *make_connection_heading(lv_obj_t *body, const char *title)
{
    lv_obj_t *heading = lv_obj_create(body);
    style_surface(heading, BILI_THEME_BACKGROUND);
    lv_obj_remove_flag(heading, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(heading, LV_PCT(100), BILI_UI_NAV_BUTTON_SIZE);
    lv_obj_t *label = lv_label_create(heading);
    lv_obj_set_style_text_font(label, bili_font_get(), 0);
    lv_obj_set_style_text_color(label, lv_color_hex(BILI_THEME_MUTED), 0);
    lv_label_set_text(label, title);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 10, 0);
    return heading;
}

static void make_connection_page(lv_obj_t *screen, connection_page_t *page, bool wifi)
{
    page->page = make_page(screen, BILI_THEME_BACKGROUND);
    make_settings_header(page->page, wifi ? "无线网络" : "转码服务", connection_back);
    lv_obj_t *body = make_scroll_list(page->page);
    style_surface(body, BILI_THEME_BACKGROUND);
    lv_obj_set_size(body, BILI_UI_SCREEN_W - 48, 410);
    lv_obj_align(body, LV_ALIGN_BOTTOM_MID, 0, -12);
    lv_obj_set_style_pad_row(body, 6, 0);
    make_connection_heading(body, "当前连接");
    page->current = make_settings_row(body, "", wifi ? LV_SYMBOL_WIFI : LV_SYMBOL_DRIVE, 0, NULL, true);
    lv_obj_t *label = lv_obj_get_child(page->current, 0);
    lv_obj_set_width(label, 355);
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_add_event_cb(page->current, connection_saved, LV_EVENT_SHORT_CLICKED, page);
    make_connection_heading(body, "已保存");
    page->saved = connection_list(body);
    lv_obj_t *nearby = make_connection_heading(body, wifi ? "附近网络" : "附近服务");
    page->scan = make_button(nearby, LV_SYMBOL_REFRESH, NULL);
    lv_obj_remove_style_all(page->scan);
    lv_obj_set_size(page->scan, BILI_UI_NAV_BUTTON_SIZE, BILI_UI_NAV_BUTTON_SIZE);
    lv_obj_set_ext_click_area(page->scan, 4);
    lv_obj_align(page->scan, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_t *scan_icon = lv_obj_get_child(page->scan, 0);
    lv_obj_set_style_text_font(scan_icon, LV_FONT_DEFAULT, 0);
    lv_obj_set_style_text_color(scan_icon, lv_color_hex(BILI_THEME_ACCENT), 0);
    lv_obj_set_style_transform_pivot_x(scan_icon, LV_PCT(50), 0);
    lv_obj_set_style_transform_pivot_y(scan_icon, LV_PCT(50), 0);
    lv_obj_add_event_cb(page->scan, connection_scan_clicked, LV_EVENT_SHORT_CLICKED, page);
    page->results = connection_list(body);
    lv_obj_t *add = make_settings_row(body, wifi ? "添加网络" : "添加服务", LV_SYMBOL_PLUS, 0, NULL, false);
    lv_obj_add_event_cb(add, connection_add, LV_EVENT_SHORT_CLICKED, page);
    redraw_connections(page);
}

static void make_connection_dialog(lv_obj_t *screen)
{
    lv_obj_t *overlay = make_page(screen, BILI_THEME_BACKGROUND);
    lv_obj_add_flag(overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *form = lv_obj_create(overlay);
    style_surface(form, BILI_THEME_PANEL);
    lv_obj_remove_flag(form, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_radius(form, 14, 0);
    lv_obj_set_size(form, BILI_UI_CONNECTION_WIDTH, BILI_UI_CONNECTION_DETAILS_HEIGHT);
    lv_obj_center(form);
    s_ui.connection_overlay = overlay;
    s_ui.connection_form = form;
    s_ui.connection_title = lv_label_create(form);
    lv_obj_set_style_text_font(s_ui.connection_title, bili_font_get(), 0);
    lv_obj_align(s_ui.connection_title, LV_ALIGN_TOP_LEFT, BILI_UI_CONNECTION_PAD, 12);
    s_ui.connection_name = make_connection_field(form, "", BILI_SERVER_URL_MAX - 1, 42, connection_field_event);
    s_ui.connection_password = make_connection_field(form, "", BILI_SERVER_TOKEN_MAX, 94, connection_field_event);
    s_ui.connection_eye = make_password_eye(form, s_ui.connection_password);
    make_connection_action(form, "取消", false, BILI_UI_CONNECTION_ACTION_TOP, connection_cancel);
    make_connection_action(form, "连接", true, BILI_UI_CONNECTION_ACTION_TOP, connection_submit);
    int32_t next_row = BILI_UI_CONNECTION_ACTION_TOP + BILI_UI_CONNECTION_ACTION_HEIGHT + BILI_UI_CONNECTION_ACTION_GAP;
    s_ui.connection_delete = make_connection_action(form, "删除", false, next_row, connection_delete);
    s_ui.connection_save = make_connection_action(form, "保存", true, next_row, connection_submit);
    s_ui.connection_keyboard = make_connection_keyboard(overlay, s_ui.connection_name);
}

static void request_cache(unsigned mib, unsigned clear)
{
    if (s_ui.usb_enabled || s_ui.usb_pending) {
        show_toast(s_ui.cache_page, "请先关闭共享存储");
        return;
    }
    int ret = s_ui.callbacks.cache != NULL ? s_ui.callbacks.cache(s_ui.callbacks.user_ctx, mib, clear) : -1;
    const char *pending = clear != 0 ? "正在清理…" : "正在读取…";
    show_toast(s_ui.cache_page, ret == 0 ? pending : "请稍后重试");
}

static void cache_open_event(lv_event_t *event)
{
    (void)event;
    show_page(s_ui.cache_page);
    request_cache(0, 0);
}

static void cache_back_event(lv_event_t *event)
{
    (void)event;
    show_page(s_ui.settings_page);
}

static void cache_clear_event(lv_event_t *event)
{
    request_cache(0, (unsigned)(uintptr_t)lv_event_get_user_data(event));
}

static void cache_limit_event(lv_event_t *event)
{
    unsigned mib = (unsigned)lv_slider_get_value(s_ui.cache_limit);
    lv_label_set_text_fmt(s_ui.cache_limit_value, "%u MiB", mib);
    if (lv_event_get_code(event) == LV_EVENT_RELEASED) {
        request_cache(mib, 0);
    }
}

static void make_cache_page(lv_obj_t *screen)
{
    s_ui.cache_page = make_page(screen, BILI_THEME_BACKGROUND);
    make_settings_header(s_ui.cache_page, "缓存管理", cache_back_event);
    lv_obj_t *limit = make_settings_group(s_ui.cache_page, "缓存上限", 102, BILI_UI_SETTINGS_ROW_HEIGHT);
    s_ui.cache_limit = make_settings_slider(limit, "大小", 4, LV_SYMBOL_DRIVE, NULL,
                                           &s_ui.cache_limit_value, cache_limit_event);
    lv_slider_set_range(s_ui.cache_limit, 1, 512);
    lv_slider_set_value(s_ui.cache_limit, 128, LV_ANIM_OFF);
    lv_label_set_text(s_ui.cache_limit_value, "128 MiB");
    lv_obj_add_event_cb(s_ui.cache_limit, cache_limit_event, LV_EVENT_RELEASED, NULL);
    lv_obj_t *usage = make_settings_group(s_ui.cache_page, "缓存占用", 191, 3 * BILI_UI_SETTINGS_ROW_HEIGHT);
    static const char *const labels[] = {"封面", "弹幕", "视频"};
    for (size_t i = 0; i < 3; i++) {
        lv_obj_t *row = make_settings_row(usage, labels[i], LV_SYMBOL_DRIVE,
                                          (int32_t)i * BILI_UI_SETTINGS_ROW_HEIGHT, NULL, false);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *value = make_settings_summary(row, "—");
        lv_obj_set_width(value, 150);
        lv_obj_align(value, LV_ALIGN_RIGHT_MID, -108, 0);
        s_ui.cache_values[i] = value;
        lv_obj_t *clear = make_button(row, "清除", NULL);
        lv_obj_set_size(clear, 80, 38);
        lv_obj_align(clear, LV_ALIGN_RIGHT_MID, -12, 0);
        lv_obj_set_style_text_font(lv_obj_get_child(clear, 0), bili_font_get(), 0);
        lv_obj_add_event_cb(clear, cache_clear_event, LV_EVENT_SHORT_CLICKED, (void *)(uintptr_t)(1U << i));
    }
}

static void make_settings_pages(lv_obj_t *screen)
{
    s_ui.settings_page = make_page(screen, BILI_THEME_BACKGROUND);
    s_ui.settings_back = make_settings_header(s_ui.settings_page, "设置", settings_back_event_cb);
    lv_obj_set_style_opa(s_ui.settings_back, LV_OPA_40, LV_STATE_DISABLED);
    lv_obj_t *body = lv_obj_create(s_ui.settings_page);
    style_surface(body, BILI_THEME_BACKGROUND);
    lv_obj_set_size(body, BILI_UI_SCREEN_W, BILI_UI_SCREEN_H - 56);
    lv_obj_align(body, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_scroll_dir(body, LV_DIR_VER);
    lv_obj_set_style_pad_bottom(body, 19, 0);
    lv_obj_t *network = make_settings_group(body, "网络", 37, 2 * BILI_UI_SETTINGS_ROW_HEIGHT);
    lv_obj_t *wifi_row = make_settings_row(network, "无线网络", LV_SYMBOL_WIFI, 0, show_wifi_event_cb, true);
    s_ui.wifi_summary = make_settings_summary(wifi_row, "未连接");
    lv_obj_t *server_row = make_settings_row(network, "转码服务", LV_SYMBOL_DRIVE,
                                             BILI_UI_SETTINGS_ROW_HEIGHT, server_page_event, true);
    s_ui.server_summary = make_settings_summary(server_row, "未设置");
    lv_obj_t *levels = make_settings_group(body, "播放", 163, 76);
    s_ui.brightness_slider = make_settings_slider(levels, "亮度", 0, NULL, bili_ui_draw_brightness_icon,
                                                &s_ui.brightness_label, brightness_event_cb);
    lv_slider_set_range(s_ui.brightness_slider, BILI_UI_BRIGHTNESS_MIN, BK_LCD_BL_BRIGHTNESS_MAX);
    s_ui.volume_slider = make_settings_slider(levels, "音量", 38, LV_SYMBOL_VOLUME_MAX, NULL,
                                             &s_ui.volume_label, volume_event_cb);
    lv_obj_t *danmaku = make_settings_group(body, "弹幕", 275, 76);
    s_ui.density_slider = make_settings_slider(danmaku, "密度", 0, NULL, bili_ui_draw_danmaku_icon,
                                              &s_ui.density_label, density_event_cb);
    lv_slider_set_range(s_ui.density_slider, 25, 100);
    s_ui.opacity_slider = make_settings_slider(danmaku, "透明度", 38, LV_SYMBOL_TINT, NULL,
                                              &s_ui.opacity_label, opacity_event_cb);
    lv_obj_t *storage = make_settings_group(body, "存储", 387, 2 * BILI_UI_SETTINGS_ROW_HEIGHT);
    s_ui.usb_button = make_settings_row(storage, "共享存储", LV_SYMBOL_USB, 0, usb_disk_clicked, false);
    make_settings_row(storage, "缓存管理", LV_SYMBOL_DRIVE, BILI_UI_SETTINGS_ROW_HEIGHT, cache_open_event, true);
    s_ui.usb_switch = lv_switch_create(s_ui.usb_button);
    lv_obj_remove_flag(s_ui.usb_switch, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_obj_set_size(s_ui.usb_switch, 52, 28);
    lv_obj_align(s_ui.usb_switch, LV_ALIGN_RIGHT_MID, -12, 0);
    lv_obj_set_style_bg_color(s_ui.usb_switch, lv_color_hex(BILI_THEME_CONTROL), LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_ui.usb_switch, lv_color_hex(BILI_THEME_ACCENT), LV_PART_INDICATOR | LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(s_ui.usb_switch, lv_color_hex(BILI_THEME_PANEL), LV_PART_KNOB);

}

void bili_ui_init(const bili_ui_callbacks_t *callbacks)
{
    if (s_ui.toast_timer != NULL) {
        lv_timer_delete(s_ui.toast_timer);
    }
    if (!s_ui.initialized) {
        lv_style_init(&s_card_metadata_style);
        lv_style_init(&s_settings_text_style);
    }
    memset(&s_ui, 0, sizeof(s_ui));
    bili_font_init();
    update_font_styles();
    s_ui.refreshing_tab = BILI_UI_TAB_COUNT;
    s_ui.online = true;
    if (callbacks != NULL) {
        s_ui.callbacks = *callbacks;
    }

    lv_obj_t *screen = lv_screen_active();
#if LV_USE_THEME_DEFAULT
    lv_display_t *display = lv_obj_get_display(screen);
    lv_display_set_theme(display, lv_theme_default_init(display, lv_color_hex(BILI_THEME_ACCENT),
                                                       lv_color_hex(BILI_THEME_SECONDARY), false, LV_FONT_DEFAULT));
#endif
    lv_obj_clean(screen);
    style_surface(screen, BILI_THEME_BACKGROUND);
    lv_obj_set_style_text_font(screen, bili_font_get(), 0);
    lv_obj_set_style_text_color(screen, lv_color_hex(BILI_THEME_TEXT), 0);
    lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);

    s_ui.home_page = make_page(screen, BILI_THEME_BACKGROUND);
    lv_obj_t *toolbar = lv_obj_create(s_ui.home_page);
    style_surface(toolbar, BILI_THEME_BACKGROUND);
    lv_obj_set_size(toolbar, BILI_UI_SCREEN_W, BILI_UI_TOOLBAR_HEIGHT);
    lv_obj_clear_flag(toolbar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_pad_hor(toolbar, 16, 0);

    lv_obj_t *title = lv_label_create(toolbar);
    lv_label_set_text(title, "bilibili");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_letter_space(title, 2, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(BILI_THEME_LOGO), 0);
    lv_obj_set_width(title, 72);
    lv_obj_align(title, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_set_ext_click_area(title, 10);
    lv_obj_add_flag(title, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(title, logo_clicked, LV_EVENT_SHORT_CLICKED, NULL);

    s_ui.search_ta = lv_textarea_create(toolbar);
    lv_obj_center(s_ui.search_ta);
    lv_obj_remove_flag(s_ui.search_ta, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    lv_textarea_set_one_line(s_ui.search_ta, true);
    lv_obj_set_size(s_ui.search_ta, BILI_UI_SEARCH_WIDTH, 42);
    lv_textarea_set_max_length(s_ui.search_ta, 96);
    lv_textarea_set_placeholder_text(s_ui.search_ta, "搜索视频");
    style_textarea(s_ui.search_ta, BILI_THEME_PANEL, BILI_THEME_PANEL);
    lv_obj_set_style_text_align(s_ui.search_ta, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_set_style_text_align(s_ui.search_ta, LV_TEXT_ALIGN_CENTER, LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_align(lv_textarea_get_label(s_ui.search_ta), LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_add_event_cb(s_ui.search_ta, search_event_cb, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_add_event_cb(s_ui.search_ta, search_event_cb, LV_EVENT_FOCUSED, NULL);
    lv_obj_add_event_cb(s_ui.search_ta, search_event_cb, LV_EVENT_READY, NULL);
    lv_obj_add_event_cb(s_ui.search_ta, search_event_cb, LV_EVENT_CANCEL, NULL);

    lv_obj_t *settings_entry = make_button(toolbar, LV_SYMBOL_SETTINGS, show_settings_event_cb);
    style_nav_button(settings_entry);
    lv_obj_align(settings_entry, LV_ALIGN_RIGHT_MID, -4, 0);

    s_ui.tabview = lv_tabview_create(s_ui.home_page);
    style_surface(s_ui.tabview, BILI_THEME_BACKGROUND);
    lv_tabview_set_tab_bar_position(s_ui.tabview, LV_DIR_TOP);
    lv_tabview_set_tab_bar_size(s_ui.tabview, BILI_UI_TAB_BAR_HEIGHT);
    lv_obj_set_size(s_ui.tabview, BILI_UI_SCREEN_W, BILI_UI_SCREEN_H - BILI_UI_TOOLBAR_HEIGHT);
    lv_obj_align(s_ui.tabview, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_add_event_cb(s_ui.tabview, tab_event_cb, LV_EVENT_VALUE_CHANGED, NULL);

    s_ui.list[BILI_UI_TAB_RECOMMEND] = lv_obj_create(lv_tabview_add_tab(s_ui.tabview, "推荐"));
    s_ui.list[BILI_UI_TAB_POPULAR] = lv_obj_create(lv_tabview_add_tab(s_ui.tabview, "热门"));
    s_ui.list[BILI_UI_TAB_LOCAL] = lv_tabview_add_tab(s_ui.tabview, "本地");
    lv_obj_t *tab_bar = lv_tabview_get_tab_bar(s_ui.tabview);
    style_surface(tab_bar, BILI_THEME_BACKGROUND);
    lv_obj_set_style_text_font(tab_bar, bili_font_get(), 0);
    lv_obj_set_style_pad_hor(tab_bar, 16, 0);
    lv_obj_set_style_pad_column(tab_bar, 8, 0);
    for (uint32_t i = 0; i < BILI_UI_HOME_TABS; i++) {
        lv_obj_t *button = lv_obj_get_child_by_type(tab_bar, (int32_t)i, &lv_button_class);
        style_button(button, BILI_THEME_BACKGROUND, BILI_THEME_MUTED);
        lv_obj_set_style_bg_color(button, lv_color_hex(BILI_THEME_CONTROL), LV_STATE_CHECKED);
        lv_obj_set_style_text_color(button, lv_color_hex(BILI_THEME_ICON), LV_STATE_CHECKED);
        lv_obj_set_style_border_side(button, LV_BORDER_SIDE_BOTTOM, LV_STATE_CHECKED);
        lv_obj_set_style_border_color(button, lv_color_hex(BILI_THEME_ACCENT), LV_STATE_CHECKED);
        lv_obj_set_style_border_width(button, 3, LV_STATE_CHECKED);
        /* lv_tabview_add_tab registers a click handler that also fires after a long press. */
        lv_obj_remove_event(button, 0);
        lv_obj_add_event_cb(button, tab_button_event_cb, LV_EVENT_SHORT_CLICKED, NULL);
        lv_obj_t *page = lv_obj_get_child(lv_tabview_get_content(s_ui.tabview), (int32_t)i);
        style_surface(page, BILI_THEME_BACKGROUND);
        lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    }

    s_ui.list[BILI_UI_TAB_SEARCH] = lv_obj_create(s_ui.home_page);
    style_surface(s_ui.list[BILI_UI_TAB_SEARCH], BILI_THEME_BACKGROUND);
    lv_obj_set_size(s_ui.list[BILI_UI_TAB_SEARCH], BILI_UI_SCREEN_W,
                    BILI_UI_SCREEN_H - BILI_UI_TOOLBAR_HEIGHT);
    lv_obj_align(s_ui.list[BILI_UI_TAB_SEARCH], LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_add_flag(s_ui.list[BILI_UI_TAB_SEARCH], LV_OBJ_FLAG_HIDDEN);

    for (uint32_t i = 0; i < BILI_UI_ONLINE_TABS; i++) {
        lv_obj_t *list = s_ui.list[i];
        if (i != BILI_UI_TAB_SEARCH) {
            style_surface(list, BILI_THEME_BACKGROUND);
            lv_obj_set_size(list, LV_PCT(100), LV_PCT(100));
        }
        lv_obj_add_event_cb(list, refresh_scroll_event, LV_EVENT_ALL, NULL);
        lv_obj_set_flex_flow(list, LV_FLEX_FLOW_ROW_WRAP);
        lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_hor(list, 18, 0);
        lv_obj_set_style_pad_ver(list, BILI_UI_FEED_TOP_PAD, 0);
        lv_obj_set_style_pad_gap(list, 12, 0);
        lv_obj_set_scroll_dir(list, LV_DIR_VER);
        lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_ACTIVE);
    }

    lv_obj_t *local_page = s_ui.list[BILI_UI_TAB_LOCAL];
    lv_obj_set_style_pad_all(local_page, BILI_UI_LOCAL_PAD, 0);
    s_ui.local_list = make_scroll_list(local_page);
    lv_obj_set_style_bg_color(s_ui.local_list, lv_color_hex(BILI_THEME_BACKGROUND), 0);
    lv_obj_set_size(s_ui.local_list, LV_PCT(100), LV_PCT(100));
    lv_obj_t *local_heading = lv_list_add_text(s_ui.local_list, "存储卡视频");
    lv_obj_set_style_text_font(local_heading, bili_font_get(), 0);
    lv_obj_set_scrollbar_mode(s_ui.local_list, LV_SCROLLBAR_MODE_ACTIVE);
    lv_obj_add_event_cb(s_ui.local_list, refresh_scroll_event, LV_EVENT_ALL, NULL);
    s_ui.reported_tab = BILI_UI_TAB_RECOMMEND;
    s_ui.tab_reported = true;

    s_ui.refresh_indicator = create_loading_ring(s_ui.home_page);
    lv_obj_add_flag(s_ui.refresh_indicator, LV_OBJ_FLAG_HIDDEN);

    s_ui.toast = lv_label_create(screen);
    if (s_ui.toast != NULL) {
        lv_obj_align(s_ui.toast, LV_ALIGN_BOTTOM_MID, 0, -BILI_UI_TOAST_MARGIN);
        s_ui.toast_timer = bili_ui_init_toast(s_ui.toast, BILI_UI_SCREEN_W - 2 * BILI_UI_TOAST_MARGIN);
    }

    s_ui.keyboard = lv_keyboard_create(s_ui.home_page);
    style_key_panel(s_ui.keyboard);
    lv_obj_set_style_text_font(s_ui.keyboard, LV_FONT_DEFAULT, LV_PART_ITEMS);
    lv_keyboard_set_textarea(s_ui.keyboard, s_ui.search_ta);
    lv_keyboard_set_mode(s_ui.keyboard, LV_KEYBOARD_MODE_TEXT_LOWER);
    lv_obj_set_size(s_ui.keyboard, BILI_UI_SCREEN_W, BILI_UI_KEYBOARD_HEIGHT);
    lv_obj_align(s_ui.keyboard, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_add_flag(s_ui.keyboard, LV_OBJ_FLAG_HIDDEN);

#if LV_USE_IME_PINYIN
    s_ui.ime = lv_ime_pinyin_create(s_ui.home_page);
    lv_obj_set_style_text_font(s_ui.ime, bili_font_get(), 0);
    lv_ime_pinyin_set_dict(s_ui.ime, (lv_pinyin_dict_t *)bili_pinyin_dict);
    lv_ime_pinyin_set_keyboard(s_ui.ime, s_ui.keyboard);
    lv_ime_pinyin_set_mode(s_ui.ime, LV_IME_PINYIN_MODE_K26);
    s_ui.candidates = lv_ime_pinyin_get_cand_panel(s_ui.ime);
    style_key_panel(s_ui.candidates);
    lv_obj_set_style_text_font(s_ui.candidates, bili_font_get(), LV_PART_ITEMS);
    lv_obj_set_size(s_ui.candidates, BILI_UI_SCREEN_W, 46);
    lv_obj_align_to(s_ui.candidates, s_ui.keyboard, LV_ALIGN_OUT_TOP_MID, 0, 0);
    lv_obj_add_flag(s_ui.candidates, LV_OBJ_FLAG_HIDDEN);
#endif

    make_settings_pages(screen);

    make_connection_page(screen, &s_ui.wifi, true);
    make_connection_page(screen, &s_ui.server, false);
    make_connection_dialog(screen);
    make_cache_page(screen);
    make_boot_page(screen);
    show_page(s_ui.boot_page);
    for (lv_indev_t *indev = lv_indev_get_next(NULL); indev != NULL; indev = lv_indev_get_next(indev)) {
        if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
            lv_indev_remove_event_cb_with_user_data(indev, outside_keyboard_pressed, NULL);
            lv_indev_add_event_cb(indev, outside_keyboard_pressed, LV_EVENT_PRESSED, NULL);
        }
    }

    s_ui.initialized = true;
    redraw_list(BILI_UI_TAB_RECOMMEND);
    redraw_list(BILI_UI_TAB_POPULAR);
}

void bili_ui_set_videos(bili_ui_tab_t tab, const struct bili_video *videos, size_t count)
{
    if (tab >= BILI_UI_ONLINE_TABS) {
        return;
    }
    if (count > BILI_UI_MAX_VIDEOS) {
        count = BILI_UI_MAX_VIDEOS;
    }
    if (videos == NULL) {
        count = 0;
    }

    if (count != 0) {
        memcpy(s_ui.videos[tab], videos, count * sizeof(s_ui.videos[tab][0]));
        for (size_t i = 0; i < count; i++) {
            s_ui.videos[tab][i].bvid[sizeof(s_ui.videos[tab][i].bvid) - 1] = '\0';
            s_ui.videos[tab][i].title[sizeof(s_ui.videos[tab][i].title) - 1] = '\0';
            s_ui.videos[tab][i].author[sizeof(s_ui.videos[tab][i].author) - 1] = '\0';
            s_ui.videos[tab][i].cover[sizeof(s_ui.videos[tab][i].cover) - 1] = '\0';
        }
    }
    if (tab == BILI_UI_TAB_SEARCH) {
        s_ui.search_results_id = s_ui.search_id;
    }
    bili_ui_set_tab_loading(tab, false);
    s_ui.video_count[tab] = count;
    redraw_list(tab);
}

static void local_file_clicked(lv_event_t *event)
{
    if (s_ui.callbacks.local_selected != NULL) {
        const char *name = lv_event_get_user_data(event);
        s_ui.callbacks.local_selected(s_ui.callbacks.user_ctx, name);
    }
}

void bili_ui_set_local_files(const char names[][BILI_UI_LOCAL_NAME_MAX], size_t count,
                             const char *status)
{
    if (s_ui.local_list == NULL) {
        return;
    }
    bili_ui_set_tab_loading(BILI_UI_TAB_LOCAL, false);
    s_ui.local_loaded = true;
    lv_obj_clean(s_ui.local_list);
    if (count == 0) {
        lv_obj_t *empty = lv_list_add_text(s_ui.local_list, status);
        lv_obj_set_style_text_font(empty, bili_font_get(), 0);
    }
    for (size_t i = 0; i < count && i < BILI_UI_LOCAL_FILE_MAX; i++) {
        char title[BILI_UI_LOCAL_NAME_MAX];
        memcpy(s_ui.local_names[i], names[i], sizeof(s_ui.local_names[i]));
        utf8_font_fallback(names[i], title, sizeof(title));
        lv_obj_t *button = lv_list_add_button(s_ui.local_list, LV_SYMBOL_PLAY, title);
        style_list_row(button);
        lv_obj_set_flex_align(button, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_text_font(lv_obj_get_child(button, 0), LV_FONT_DEFAULT, 0);
        lv_obj_set_style_max_height(lv_obj_get_child(button, -1), LV_PCT(100), 0);
        lv_obj_add_event_cb(button, local_file_clicked, LV_EVENT_SHORT_CLICKED, s_ui.local_names[i]);
    }
    make_page_buttons(BILI_UI_TAB_LOCAL);
    lv_obj_scroll_to_y(s_ui.local_list, 0, LV_ANIM_OFF);
    if (active_tab() == BILI_UI_TAB_LOCAL && s_ui.boot_page == NULL) {
        show_toast(s_ui.home_page, status);
    }
}

void bili_ui_set_local_title(size_t index, const char *title)
{
    if (s_ui.local_list == NULL || index >= lv_obj_get_child_count(s_ui.local_list)) {
        return;
    }
    lv_obj_t *row = lv_obj_get_child(s_ui.local_list, (int32_t)index);
    if (!lv_obj_check_type(row, &lv_list_button_class)) {
        return;
    }
    char text[BILI_UI_LOCAL_NAME_MAX];
    utf8_font_fallback(title, text, sizeof(text));
    if (text[0] != '\0') {
        lv_list_set_button_text(s_ui.local_list, row, text);
    }
}

static void finish_cover_placeholder(bili_ui_tab_t tab, size_t index, bool ready)
{
    lv_obj_t **placeholder = &s_ui.cover_placeholder[tab][index];
    if (*placeholder != NULL && (ready || lv_obj_check_type(*placeholder, &lv_arc_class))) {
        lv_obj_t *cover_box = lv_obj_get_parent(*placeholder);
        lv_obj_delete(*placeholder);
        *placeholder = ready ? NULL : make_cover_placeholder(cover_box);
    }
}

void bili_ui_set_video_cover(bili_ui_tab_t tab, size_t index, struct bili_cover *cover)
{
    if (!s_ui.initialized || tab >= BILI_UI_ONLINE_TABS || index >= s_ui.video_count[tab] ||
        s_ui.cover_image[tab][index] == NULL || s_ui.covers[tab][index].pixels != NULL) {
        return;
    }
    if (cover == NULL) {
        finish_cover_placeholder(tab, index, false);
        return;
    }

    lv_image_dsc_t *source = &s_ui.cover_source[tab][index];
    *source = (lv_image_dsc_t){
        .header = {
            .magic = LV_IMAGE_HEADER_MAGIC,
            .cf = LV_COLOR_FORMAT_RGB565,
            .w = cover->width,
            .h = cover->height,
            .stride = cover->width * sizeof(uint16_t),
        },
        .data_size = cover->width * cover->height * sizeof(uint16_t),
        .data = cover->pixels,
    };
    lv_obj_t *image = s_ui.cover_image[tab][index];
    lv_image_set_src(image, source);
    bool ready = lv_image_get_src(image) == source;
    if (ready) {
        s_ui.covers[tab][index] = *cover;
        *cover = (struct bili_cover){0};
    } else {
        lv_image_cache_drop(source);
        *source = (lv_image_dsc_t){0};
    }
    finish_cover_placeholder(tab, index, ready);
}

void bili_ui_finish_refresh(bili_ui_tab_t tab)
{
    if (s_ui.refreshing_tab == tab) {
        s_ui.refreshing_tab = BILI_UI_TAB_COUNT;
        update_refresh_indicator();
        animate_refresh_space(0);
    }
}

void bili_ui_set_status(const char *status)
{
    if (!s_ui.initialized) {
        return;
    }
    bili_ui_tab_t tab = active_tab();
    if (s_ui.tab_spinner[tab] == NULL) {
        show_toast(s_ui.home_page, status);
    }
}

void bili_ui_set_wifi_status(const char *status)
{
    show_toast(s_ui.wifi.page, status);
}

void bili_ui_set_history(const struct bili_settings *settings)
{
    memcpy(s_ui.history_wifi, settings->wifi_history, sizeof(s_ui.history_wifi));
    memcpy(s_ui.history_server, settings->server_history, sizeof(s_ui.history_server));
    memcpy(s_ui.history_token, settings->server_tokens, sizeof(s_ui.history_token));
    redraw_connections(&s_ui.wifi);
    redraw_connections(&s_ui.server);
}

void bili_ui_set_server(const char *url, const char *token, const char *status)
{
    (void)token;
    if (url != NULL) {
        snprintf(s_ui.configured_server, sizeof(s_ui.configured_server), "%s", url);
        lv_label_set_text(s_ui.server_summary, *url != '\0' ? url : "未设置");
        redraw_connections(&s_ui.server);
    }
    show_toast(s_ui.server.page, status);
}

void bili_ui_set_servers(const char *urls, size_t count)
{
    lv_obj_clean(s_ui.server.results);
    for (size_t i = 0; i < count; i++) {
        const char *url = urls + i * BILI_SERVER_URL_MAX;
        add_connection_result(&s_ui.server, url, url);
    }
    redraw_connections(&s_ui.server);
    set_connection_loading(&s_ui.server, false);
}

static void update_wifi_summary(void)
{
    const char *ssid = bili_wifi_bk_state() == BILI_WIFI_CONNECTED ? bili_wifi_bk_current_ssid() : "";
    char display[WIFI_SSID_STR_LEN];
    utf8_font_fallback(ssid, display, sizeof(display));
    lv_label_set_text(s_ui.wifi_summary, display[0] != '\0' ? display : "未连接");
}

void bili_ui_set_cache(unsigned mib, const uint32_t kib[3], const char *status)
{
    lv_slider_set_value(s_ui.cache_limit, mib, LV_ANIM_OFF);
    lv_label_set_text_fmt(s_ui.cache_limit_value, "%u MiB", mib);
    for (size_t i = 0; i < 3; i++) {
        if (kib != NULL) {
            unsigned tenths = (kib[i] * 10U + 512U) / 1024U;
            if (kib[i] < 1024U) {
                lv_label_set_text_fmt(s_ui.cache_values[i], "%u KiB", (unsigned)kib[i]);
            } else {
                lv_label_set_text_fmt(s_ui.cache_values[i], "%u.%u MiB", tenths / 10, tenths % 10);
            }
        } else {
            lv_label_set_text(s_ui.cache_values[i], "—");
        }
    }
    show_toast(s_ui.cache_page, status);
}

void bili_ui_set_usb_disk(bool enabled, const char *status)
{
    s_ui.usb_enabled = enabled;
    s_ui.usb_pending = false;
    lv_obj_set_state(s_ui.settings_back, LV_STATE_DISABLED, enabled);
    lv_obj_remove_state(s_ui.usb_button, LV_STATE_DISABLED);
    lv_obj_set_state(s_ui.usb_switch, LV_STATE_CHECKED, enabled);
    show_toast(s_ui.settings_page, status);
}

void bili_ui_set_wifi_loading(bool loading)
{
    set_connection_loading(&s_ui.wifi, loading);
}

void bili_ui_set_wifi_networks(const struct bili_wifi_network *networks, size_t count)
{
    bili_ui_set_wifi_loading(false);
    lv_obj_clean(s_ui.wifi.results);
    for (size_t i = 0; i < count; i++) {
        char ssid[WIFI_SSID_STR_LEN];
        char display[WIFI_SSID_STR_LEN + 16];
        utf8_font_fallback(networks[i].ssid, ssid, sizeof(ssid));
        snprintf(display, sizeof(display), "%s  %d dBm", ssid, networks[i].rssi);
        add_connection_result(&s_ui.wifi, networks[i].ssid, display);
    }
    redraw_connections(&s_ui.wifi);
}

void bili_ui_show_home(void)
{
    if (s_ui.initialized) {
        show_page(s_ui.home_page);
    }
}

void bili_ui_select_tab(bili_ui_tab_t tab)
{
    if (s_ui.initialized && tab < BILI_UI_TAB_COUNT && tab != BILI_UI_TAB_SEARCH &&
        (s_ui.online || tab == BILI_UI_TAB_LOCAL)) {
        if (s_ui.searching) {
            logo_clicked(NULL);
        }
        lv_tabview_set_active(s_ui.tabview, tab == BILI_UI_TAB_LOCAL ? BILI_UI_TAB_SEARCH : (uint32_t)tab,
                              LV_ANIM_OFF);
        s_ui.reported_tab = tab;
        s_ui.tab_reported = true;
        s_ui.pull_list = NULL;
        update_refresh_indicator();
    }
}

void bili_ui_set_online(bool online)
{
    s_ui.online = online;
    update_wifi_summary();
    redraw_connections(&s_ui.wifi);
    lv_obj_t *tab_bar = lv_tabview_get_tab_bar(s_ui.tabview);
    for (int32_t i = BILI_UI_TAB_RECOMMEND; i <= BILI_UI_TAB_POPULAR; i++) {
        lv_obj_t *button = lv_obj_get_child_by_type(tab_bar, i, &lv_button_class);
        lv_obj_set_flag(button, LV_OBJ_FLAG_HIDDEN, !online);
    }
    lv_obj_t *content = lv_tabview_get_content(s_ui.tabview);
    lv_obj_set_flag(content, LV_OBJ_FLAG_SCROLLABLE, online);

    lv_obj_set_flag(s_ui.search_ta, LV_OBJ_FLAG_HIDDEN, !online);
    bili_ui_select_tab(online ? BILI_UI_TAB_RECOMMEND : BILI_UI_TAB_LOCAL);
}
