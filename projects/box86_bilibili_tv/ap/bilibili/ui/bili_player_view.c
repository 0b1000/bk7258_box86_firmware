/* SPDX-License-Identifier: Apache-2.0 */
#include "bili_player_view.h"
#include "bili_font.h"
#include "bili_danmaku_view.h"
#include "bili_ui.h"
#include "bili_ui_theme.h"
#include "bsp/lcd_backlight.h"

#include <errno.h>
#include <stdbool.h>

#include "lvgl.h"

#define BILI_PLAYER_TITLE_BAR_HEIGHT 54
#define BILI_PLAYER_MARGIN 12
#define BILI_PLAYER_CONTROLS_HEIGHT 52
#define BILI_PLAYER_HIDE_MS 3500U
#define BILI_PLAYER_BRIGHTNESS_MIN 10
#define BILI_PLAYER_LEVEL_WIDTH 44
#define BILI_PLAYER_LEVEL_HEIGHT 146
#define BILI_PLAYER_SKIP_MS 10000U
#define BILI_PLAYER_TIMELINE_STEPS 10000

static struct {
    lv_obj_t *screen;
    lv_obj_t *previous_screen;
    lv_obj_t *image;
    lv_obj_t *heading;
    lv_obj_t *status;
    lv_obj_t *loading_spinner;
    lv_obj_t *nav;
    lv_obj_t *transport;
    lv_obj_t *panel;
    lv_obj_t *brightness_panel;
    lv_obj_t *volume_panel;
    lv_timer_t *hide_timer;
    lv_timer_t *toast_timer;
    lv_obj_t *timeline;
    lv_obj_t *time;
    lv_obj_t *pause;
    lv_obj_t *pause_icon;
    lv_obj_t *forward;
    lv_obj_t *backward;
    lv_obj_t *volume;
    lv_obj_t *volume_icon;
    lv_obj_t *danmaku_button;
    struct bili_dm_view danmaku;
    bool danmaku_enabled;
    uint32_t duration_ms;
    uint32_t position_ms;
    uint32_t clock_second;
    bool paused;
    bool has_frame;
    bool active;
    bool controls_visible;
    bool adjusting;
    bool scrubbing;
    bool seekable;
    lv_image_dsc_t frames[2];
    unsigned int frame_index;
    const struct bili_player_controls *controls;
    void *ctx;
    bool stopping;
} s_view;

static void set_controls_visible(bool visible)
{
    s_view.controls_visible = visible;
    bool buffering = s_view.loading_spinner != NULL;
    bool show_controls = visible || buffering;
    bool show_transport = show_controls && (s_view.active || buffering);
    lv_obj_set_flag(s_view.nav, LV_OBJ_FLAG_HIDDEN, !show_controls);
    lv_obj_set_flag(s_view.panel, LV_OBJ_FLAG_HIDDEN, !show_controls);
    lv_obj_set_flag(s_view.brightness_panel, LV_OBJ_FLAG_HIDDEN, !show_controls);
    lv_obj_set_flag(s_view.volume_panel, LV_OBJ_FLAG_HIDDEN, !show_controls);
    lv_obj_set_flag(s_view.transport, LV_OBJ_FLAG_HIDDEN, !show_transport);
    lv_obj_set_flag(s_view.pause, LV_OBJ_FLAG_HIDDEN, !show_transport);
    lv_obj_align(s_view.status, LV_ALIGN_BOTTOM_MID, 0,
                 -(show_controls ? BILI_PLAYER_CONTROLS_HEIGHT : 0) - BILI_PLAYER_MARGIN);
}

static void update_hide_timer(void)
{
    if (s_view.hide_timer == NULL) {
        return;
    }
    if (s_view.controls_visible && s_view.active && s_view.has_frame && !s_view.paused &&
        !s_view.scrubbing && !s_view.adjusting && !s_view.stopping && s_view.loading_spinner == NULL) {
        lv_timer_reset(s_view.hide_timer);
        lv_timer_resume(s_view.hide_timer);
    } else {
        lv_timer_pause(s_view.hide_timer);
    }
}

static void hide_controls(lv_timer_t *timer)
{
    lv_timer_pause(timer);
    set_controls_visible(false);
}

static void video_clicked(lv_event_t *event)
{
    (void)event;
    if (s_view.active && s_view.has_frame && !s_view.stopping && s_view.loading_spinner == NULL) {
        set_controls_visible(!s_view.controls_visible);
        update_hide_timer();
    }
}

static void back_clicked(lv_event_t *event)
{
    if (s_view.stopping) {
        return;
    }
    s_view.stopping = true;
    update_hide_timer();
    lv_obj_add_state(lv_event_get_current_target(event), LV_STATE_DISABLED);
    bili_player_view_set_status("正在退出…");
    s_view.controls->stop(s_view.ctx);
}

static void update_time(uint32_t position_ms)
{
    uint32_t second = position_ms / 1000U;
    if (s_view.clock_second == second) {
        return;
    }
    s_view.clock_second = second;
    uint32_t duration = s_view.duration_ms / 1000U;
    lv_label_set_text_fmt(s_view.time, "%u:%02u / %u:%02u", (unsigned)(second / 60),
                          (unsigned)(second % 60), (unsigned)(duration / 60),
                          (unsigned)(duration % 60));
}

static void pause_clicked(lv_event_t *event)
{
    (void)event;
    if (!s_view.stopping) {
        s_view.paused = !s_view.paused;
        lv_label_set_text(s_view.pause_icon, s_view.paused ? LV_SYMBOL_PLAY : LV_SYMBOL_PAUSE);
        s_view.controls->pause(s_view.ctx, s_view.paused);
        update_hide_timer();
    }
}

static int32_t timeline_value(uint32_t position_ms)
{
    return s_view.duration_ms ? (int32_t)((uint64_t)position_ms * BILI_PLAYER_TIMELINE_STEPS /
                                          s_view.duration_ms) : 0;
}

static uint32_t timeline_position(void)
{
    return (uint32_t)((uint64_t)lv_slider_get_value(s_view.timeline) * s_view.duration_ms /
                      BILI_PLAYER_TIMELINE_STEPS);
}

static void seek_to(uint32_t position_ms)
{
    if (!s_view.stopping && s_view.seekable) {
        s_view.position_ms = position_ms;
        lv_slider_set_value(s_view.timeline, timeline_value(position_ms), LV_ANIM_OFF);
        update_time(position_ms);
        s_view.controls->seek(s_view.ctx, position_ms);
        update_hide_timer();
    }
}

static void forward_clicked(lv_event_t *event)
{
    (void)event;
    uint32_t remaining = s_view.duration_ms - s_view.position_ms;
    seek_to(s_view.position_ms + (remaining < BILI_PLAYER_SKIP_MS ? remaining : BILI_PLAYER_SKIP_MS));
}

static void backward_clicked(lv_event_t *event)
{
    (void)event;
    uint32_t position = s_view.position_ms;
    seek_to(position > BILI_PLAYER_SKIP_MS ? position - BILI_PLAYER_SKIP_MS : 0);
}

static void timeline_event(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_PRESSED) {
        s_view.scrubbing = true;
        update_hide_timer();
    } else if (code == LV_EVENT_VALUE_CHANGED && s_view.scrubbing) {
        update_time(timeline_position());
    } else if (code == LV_EVENT_RELEASED && s_view.scrubbing) {
        s_view.scrubbing = false;
        seek_to(timeline_position());
    } else if (code == LV_EVENT_PRESS_LOST) {
        s_view.scrubbing = false;
        bili_player_view_set_progress(s_view.position_ms);
        update_hide_timer();
    }
}

static void slider_activity(lv_event_t *event)
{
    s_view.adjusting = lv_event_get_code(event) == LV_EVENT_PRESSED;
    update_hide_timer();
}

static void level_changed(lv_event_t *event)
{
    update_hide_timer();
    lv_obj_t *slider = lv_event_get_current_target(event);
    uint8_t level = (uint8_t)lv_slider_get_value(slider);
    if (slider == s_view.volume) {
        s_view.controls->volume(s_view.ctx, level);
        lv_label_set_text(s_view.volume_icon, level ? LV_SYMBOL_VOLUME_MAX : LV_SYMBOL_MUTE);
    } else {
        if (bk_lcd_backlight_set_brightness(level) != BK_OK) {
            (void)bk_lcd_backlight_get_brightness(&level);
            lv_slider_set_value(slider, level, LV_ANIM_OFF);
        }
    }
}

static lv_obj_t *make_slider(lv_obj_t *parent, int32_t width, int32_t height)
{
    lv_obj_t *slider = lv_slider_create(parent);
    if (slider != NULL) {
        lv_obj_set_size(slider, width, height);
        lv_obj_set_ext_click_area(slider, 10);
        lv_obj_remove_flag(slider, LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_set_style_bg_color(slider, lv_color_hex(BILI_THEME_PLAYER_TRACK), LV_PART_MAIN);
        lv_obj_set_style_bg_color(slider, lv_color_hex(BILI_THEME_PLAYER_FILL), LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(slider, lv_color_hex(BILI_THEME_PLAYER_TEXT), LV_PART_KNOB);
        lv_obj_set_style_pad_all(slider, 3, LV_PART_KNOB);
    }
    return slider;
}

void bili_ui_draw_brightness_icon(lv_event_t *event)
{
    lv_obj_t *icon = lv_event_get_current_target(event);
    lv_area_t area;
    lv_obj_get_coords(icon, &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    const lv_point_t center = {area.x1 + 10, area.y1 + 10};
    lv_color_t color = lv_obj_get_style_text_color(icon, LV_PART_MAIN);

    lv_draw_arc_dsc_t sun;
    lv_draw_arc_dsc_init(&sun);
    sun.center = center;
    sun.radius = 5;
    sun.width = 2;
    sun.color = color;
    sun.end_angle = 360;
    lv_draw_arc(layer, &sun);

    static const int8_t rays[][4] = {
        {0, -7, 0, -9}, {0, 7, 0, 9}, {-7, 0, -9, 0}, {7, 0, 9, 0},
        {-5, -5, -7, -7}, {5, 5, 7, 7}, {-5, 5, -7, 7}, {5, -5, 7, -7},
    };
    lv_draw_line_dsc_t ray;
    lv_draw_line_dsc_init(&ray);
    ray.width = 2;
    ray.color = color;
    for (unsigned i = 0; i < sizeof(rays) / sizeof(rays[0]); i++) {
        ray.p1.x = center.x + rays[i][0];
        ray.p1.y = center.y + rays[i][1];
        ray.p2.x = center.x + rays[i][2];
        ray.p2.y = center.y + rays[i][3];
        lv_draw_line(layer, &ray);
    }
}

static lv_obj_t *make_level(lv_obj_t *screen, lv_obj_t **panel_out, bool speaker,
                            int32_t low, int32_t value)
{
    lv_obj_t *panel = lv_obj_create(screen);
    if (panel == NULL) {
        return NULL;
    }
    *panel_out = panel;
    lv_obj_remove_style_all(panel);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(panel, BILI_PLAYER_LEVEL_WIDTH, BILI_PLAYER_LEVEL_HEIGHT);
    lv_obj_align(panel, speaker ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID,
                 speaker ? -BILI_PLAYER_MARGIN : BILI_PLAYER_MARGIN, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(BILI_THEME_PLAYER_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_80, 0);
    lv_obj_set_style_radius(panel, 18, 0);

    lv_obj_t *slider = make_slider(panel, 8, 97);
    lv_obj_t *icon = speaker ? lv_label_create(panel) : lv_obj_create(panel);
    if (slider == NULL || icon == NULL) {
        return NULL;
    }
    lv_obj_align(slider, LV_ALIGN_TOP_MID, 0, 13);
    lv_obj_set_ext_click_area(slider, 14);
    lv_slider_set_range(slider, low, 100);
    lv_slider_set_value(slider, value, LV_ANIM_OFF);
    lv_obj_add_event_cb(slider, level_changed, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_add_event_cb(slider, slider_activity, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(slider, slider_activity, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(slider, slider_activity, LV_EVENT_PRESS_LOST, NULL);

    if (speaker) {
        s_view.volume_icon = icon;
        lv_obj_set_style_text_font(icon, LV_FONT_DEFAULT, 0);
        lv_label_set_text(icon, value ? LV_SYMBOL_VOLUME_MAX : LV_SYMBOL_MUTE);
    } else {
        lv_obj_remove_style_all(icon);
        lv_obj_remove_flag(icon, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(icon, 21, 21);
        lv_obj_set_style_text_color(icon, lv_color_hex(BILI_THEME_PLAYER_TEXT), 0);
        lv_obj_add_event_cb(icon, bili_ui_draw_brightness_icon, LV_EVENT_DRAW_MAIN, NULL);
    }
    lv_obj_align(icon, LV_ALIGN_BOTTOM_MID, 0, -8);
    return slider;
}

static lv_obj_t *make_button(lv_obj_t *parent, int32_t width, int32_t height,
                             const char *text, lv_event_cb_t callback, lv_obj_t **label)
{
    lv_obj_t *button = lv_button_create(parent);
    if (button == NULL) {
        return NULL;
    }
    *label = lv_label_create(button);
    if (*label == NULL) {
        return NULL;
    }
    lv_obj_remove_style_all(button);
    lv_obj_set_size(button, width, height);
    lv_obj_set_style_bg_color(button, lv_color_hex(BILI_THEME_PLAYER_PANEL), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_80, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(BILI_THEME_PLAYER_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_text_font(*label, LV_FONT_DEFAULT, 0);
    lv_obj_set_style_text_color(*label, lv_color_hex(BILI_THEME_PLAYER_TEXT), 0);
    lv_label_set_text(*label, text);
    lv_obj_center(*label);
    lv_obj_add_event_cb(button, callback, LV_EVENT_SHORT_CLICKED, NULL);
    return button;
}

static void danmaku_clicked(lv_event_t *event)
{
    (void)event;
    s_view.danmaku_enabled = !s_view.danmaku_enabled;
    lv_obj_set_state(s_view.danmaku_button, LV_STATE_CHECKED, s_view.danmaku_enabled);
    lv_obj_invalidate(s_view.danmaku_button);
    bili_dm_view_reset(&s_view.danmaku);
    update_hide_timer();
}

void bili_ui_draw_danmaku_icon(lv_event_t *event)
{
    lv_obj_t *button = lv_event_get_current_target(event);
    lv_layer_t *layer = lv_event_get_layer(event);
    lv_area_t bounds;
    lv_obj_get_coords(button, &bounds);
    int32_t x = (bounds.x1 + bounds.x2) / 2;
    int32_t y = (bounds.y1 + bounds.y2) / 2;
    lv_color_t color = lv_obj_get_style_text_color(button, LV_PART_MAIN);

    lv_draw_rect_dsc_t frame;
    lv_draw_rect_dsc_init(&frame);
    frame.bg_opa = LV_OPA_TRANSP;
    frame.border_color = color;
    frame.border_width = 1;
    frame.radius = 3;
    lv_area_t display = {x - 10, y - 7, x + 10, y + 7};
    lv_draw_rect(layer, &frame, &display);

    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.width = 2;
    line.color = color;
    line.p1 = (lv_point_precise_t){x - 6, y - 2};
    line.p2 = (lv_point_precise_t){x + 4, y - 2};
    lv_draw_line(layer, &line);
    line.p1 = (lv_point_precise_t){x - 3, y + 3};
    line.p2 = (lv_point_precise_t){x + 6, y + 3};
    lv_draw_line(layer, &line);
    if (lv_event_get_user_data(event) != NULL && !lv_obj_has_state(button, LV_STATE_CHECKED)) {
        line.p1 = (lv_point_precise_t){x - 10, y + 9};
        line.p2 = (lv_point_precise_t){x + 10, y - 9};
        lv_draw_line(layer, &line);
    }
}

static int make_controls(lv_obj_t *screen, int32_t width, uint8_t volume)
{
    lv_obj_t *panel = lv_obj_create(screen);
    lv_obj_t *transport = lv_obj_create(screen);
    if (panel == NULL || transport == NULL) {
        return -ENOMEM;
    }
    s_view.panel = panel;
    s_view.transport = transport;
    lv_obj_remove_style_all(transport);
    lv_obj_remove_flag(transport, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(transport, 216, 128);
    lv_obj_align(transport, LV_ALIGN_CENTER, 0, 28);

    lv_obj_remove_style_all(panel);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(panel, width, BILI_PLAYER_CONTROLS_HEIGHT);
    lv_obj_align(panel, LV_ALIGN_BOTTOM_MID, 0, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(BILI_THEME_PLAYER_PANEL), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_80, 0);

    s_view.timeline = make_slider(panel, width - 2 * BILI_PLAYER_MARGIN, 7);
    s_view.time = lv_label_create(panel);
    lv_obj_t *dm_label;
    s_view.danmaku_button = make_button(transport, 38, 38, "", danmaku_clicked, &dm_label);
    if (s_view.danmaku_button != NULL) {
        lv_obj_align(s_view.danmaku_button, LV_ALIGN_TOP_MID, 0, 82);
        lv_obj_set_style_text_color(s_view.danmaku_button, lv_color_hex(BILI_THEME_PLAYER_TEXT), 0);
        lv_obj_add_event_cb(s_view.danmaku_button, bili_ui_draw_danmaku_icon, LV_EVENT_DRAW_MAIN,
                            s_view.danmaku_button);
        lv_obj_add_flag(s_view.danmaku_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_state(s_view.danmaku_button, LV_STATE_CHECKED);
        s_view.danmaku_enabled = true;
    }
    s_view.pause = make_button(screen, 66, 66, LV_SYMBOL_PLAY, pause_clicked, &s_view.pause_icon);
    lv_obj_t *forward_label;
    lv_obj_t *backward_label;
    s_view.forward = make_button(transport, 50, 46, "+10秒", forward_clicked, &forward_label);
    s_view.backward = make_button(transport, 50, 46, "-10秒", backward_clicked, &backward_label);
    uint8_t light = BK_LCD_BL_DEFAULT_BRIGHTNESS;
    (void)bk_lcd_backlight_get_brightness(&light);
    lv_obj_t *brightness = make_level(screen, &s_view.brightness_panel, false,
                                      BILI_PLAYER_BRIGHTNESS_MIN, light);
    s_view.volume = make_level(screen, &s_view.volume_panel, true, 0, volume);
    if (s_view.timeline == NULL || s_view.time == NULL || s_view.pause == NULL ||
        s_view.forward == NULL || s_view.backward == NULL || brightness == NULL ||
        s_view.volume == NULL) {
        return -ENOMEM;
    }

    lv_obj_center(s_view.pause);
    lv_obj_align(s_view.forward, LV_ALIGN_TOP_RIGHT, -1, 13);
    lv_obj_align(s_view.backward, LV_ALIGN_TOP_LEFT, 1, 13);
    lv_obj_set_pos(s_view.timeline, BILI_PLAYER_MARGIN, 10);
    lv_obj_set_pos(s_view.time, BILI_PLAYER_MARGIN, 23);
    lv_obj_set_style_text_font(forward_label, bili_font_get(), 0);
    lv_obj_set_style_text_font(backward_label, bili_font_get(), 0);
    lv_obj_set_style_text_font(s_view.time, bili_font_get(), 0);
    lv_obj_add_event_cb(s_view.timeline, timeline_event, LV_EVENT_ALL, NULL);
    s_view.clock_second = UINT32_MAX;
    update_time(0);

    bili_player_view_set_media(0, false, false);
    return 0;
}

int bili_player_view_open(const char *title, const struct bili_player_controls *controls,
                         void *ctx, uint8_t volume)
{
    if (s_view.screen != NULL) {
        return -EBUSY;
    }
    if (controls == NULL) {
        return -EINVAL;
    }

    lv_obj_t *previous_screen = lv_screen_active();
    if (previous_screen == NULL) {
        return -ENODEV;
    }
    lv_display_t *display = lv_obj_get_display(previous_screen);
    int32_t width = lv_display_get_horizontal_resolution(display);
    int32_t height = lv_display_get_vertical_resolution(display);

    lv_obj_t *screen = lv_obj_create(NULL);
    if (screen == NULL) {
        return -ENOMEM;
    }
    lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(screen, lv_color_hex(BILI_THEME_VIDEO_BACKGROUND), 0);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(screen, 0, 0);
    lv_obj_set_style_border_width(screen, 0, 0);
    lv_obj_set_style_text_color(screen, lv_color_hex(BILI_THEME_PLAYER_TEXT), 0);
    lv_obj_set_style_text_font(screen, bili_font_get(), 0);

    lv_obj_t *nav = lv_obj_create(screen);
    if (nav == NULL) {
        lv_obj_delete(screen);
        return -ENOMEM;
    }
    lv_obj_remove_style_all(nav);
    lv_obj_remove_flag(nav, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(nav, width, BILI_PLAYER_TITLE_BAR_HEIGHT);
    lv_obj_set_style_bg_color(nav, lv_color_hex(BILI_THEME_PLAYER_PANEL), 0);
    lv_obj_set_style_bg_opa(nav, LV_OPA_80, 0);

    lv_obj_t *image = lv_image_create(screen);
    lv_obj_t *heading = lv_label_create(nav);
    lv_obj_t *back = lv_button_create(nav);
    lv_obj_t *status = lv_label_create(screen);
    if (image == NULL || heading == NULL || back == NULL || status == NULL) {
        lv_obj_delete(screen);
        return -ENOMEM;
    }
    lv_obj_t *back_label = lv_label_create(back);
    if (back_label == NULL) {
        lv_obj_delete(screen);
        return -ENOMEM;
    }

    lv_obj_set_size(image, width, height);
    lv_obj_set_pos(image, 0, 0);
    lv_image_set_inner_align(image, LV_IMAGE_ALIGN_CONTAIN);
    lv_image_set_antialias(image, false);
    lv_obj_add_flag(image, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(image, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(image, video_clicked, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_move_foreground(nav);

    lv_obj_remove_style_all(back);
    lv_obj_set_size(back, BILI_UI_NAV_BUTTON_SIZE, BILI_UI_NAV_BUTTON_SIZE);
    lv_obj_set_ext_click_area(back, 4);
    lv_obj_align(back, LV_ALIGN_LEFT_MID, BILI_PLAYER_MARGIN + 4, 0);
    lv_obj_set_style_bg_color(back, lv_color_hex(BILI_THEME_PLAYER_PRESSED), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(back, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_set_style_radius(back, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_text_font(back_label, LV_FONT_DEFAULT, 0);
    lv_obj_set_style_text_color(back_label, lv_color_hex(BILI_THEME_PLAYER_TEXT), 0);
    lv_label_set_text(back_label, LV_SYMBOL_LEFT);
    lv_obj_center(back_label);
    lv_obj_add_event_cb(back, back_clicked, LV_EVENT_SHORT_CLICKED, NULL);

    int32_t title_left = BILI_UI_NAV_BUTTON_SIZE + 8 + 2 * BILI_PLAYER_MARGIN;
    lv_obj_set_width(heading, width - title_left - BILI_PLAYER_MARGIN);
    lv_obj_align(heading, LV_ALIGN_LEFT_MID, title_left, 0);
    lv_label_set_long_mode(heading, LV_LABEL_LONG_MODE_DOTS);
    lv_label_set_text(heading, title != NULL && title[0] != '\0' ? title : "视频");

    s_view.nav = nav;
    s_view.status = status;
    int ret = make_controls(screen, width, volume);
    if (ret == 0) {
        s_view.hide_timer = lv_timer_create(hide_controls, BILI_PLAYER_HIDE_MS, NULL);
        if (s_view.hide_timer == NULL) {
            ret = -ENOMEM;
        }
    }
    if (ret != 0) {
        lv_obj_delete(screen);
        __typeof__(s_view) empty = {0};
        s_view = empty;
        return ret;
    }

    s_view.toast_timer = bili_ui_init_toast(status, width - 2 * BILI_PLAYER_MARGIN);
    s_view.screen = screen;
    s_view.previous_screen = previous_screen;
    s_view.image = image;
    s_view.heading = heading;
    bili_dm_view_init(&s_view.danmaku, image);
    s_view.controls = controls;
    s_view.ctx = ctx;
    set_controls_visible(true);
    bili_player_view_set_buffering(true);
    update_hide_timer();
    lv_obj_move_foreground(status);
    lv_screen_load(screen);
    return 0;
}

static void set_media(uint32_t duration_ms, bool seekable, bool has_audio, bool streaming)
{
    if (s_view.timeline == NULL) {
        return;
    }
    s_view.seekable = seekable;
    s_view.active = duration_ms != 0 || streaming;
    if (!s_view.active) {
        set_controls_visible(true);
        update_hide_timer();
        lv_obj_add_state(s_view.pause, LV_STATE_DISABLED);
        lv_obj_add_state(s_view.timeline, LV_STATE_DISABLED);
        lv_obj_add_state(s_view.forward, LV_STATE_DISABLED);
        lv_obj_add_state(s_view.backward, LV_STATE_DISABLED);
        lv_obj_add_state(s_view.volume, LV_STATE_DISABLED);
        return;
    }
    lv_obj_set_flag(s_view.timeline, LV_OBJ_FLAG_HIDDEN, streaming);
    lv_obj_set_flag(s_view.forward, LV_OBJ_FLAG_HIDDEN, streaming);
    lv_obj_set_flag(s_view.backward, LV_OBJ_FLAG_HIDDEN, streaming);
    s_view.duration_ms = duration_ms;
    s_view.clock_second = UINT32_MAX;
    lv_slider_set_range(s_view.timeline, 0, BILI_PLAYER_TIMELINE_STEPS);
    lv_obj_set_state(s_view.pause, LV_STATE_DISABLED, !s_view.has_frame);
    lv_obj_set_state(s_view.timeline, LV_STATE_DISABLED, !seekable);
    lv_obj_set_state(s_view.forward, LV_STATE_DISABLED, !seekable);
    lv_obj_set_state(s_view.backward, LV_STATE_DISABLED, !seekable);
    lv_obj_set_state(s_view.volume, LV_STATE_DISABLED, !has_audio);
    lv_obj_set_style_opa(s_view.volume_panel, has_audio ? LV_OPA_COVER : LV_OPA_40, 0);
    set_controls_visible(s_view.controls_visible);
    update_hide_timer();
    if (!streaming) {
        bili_player_view_set_progress(s_view.position_ms);
    }
}

void bili_player_view_set_media(uint32_t duration_ms, bool seekable, bool has_audio)
{
    set_media(duration_ms, seekable, has_audio, false);
}

void bili_player_view_set_stream(bool has_audio)
{
    set_media(0, false, has_audio, true);
    lv_label_set_text(s_view.time, "局域网");
}

void bili_player_view_set_progress(uint32_t position_ms)
{
    s_view.position_ms = position_ms > s_view.duration_ms ? s_view.duration_ms : position_ms;
    if (!s_view.scrubbing) {
        lv_slider_set_value(s_view.timeline, timeline_value(s_view.position_ms), LV_ANIM_OFF);
        update_time(s_view.position_ms);
    }
}

void bili_player_view_enable_danmaku(bool available)
{
    if (s_view.danmaku_button != NULL) {
        lv_obj_set_flag(s_view.danmaku_button, LV_OBJ_FLAG_HIDDEN,
                        !available || s_view.danmaku.layer == NULL);
    }
}

void bili_player_view_reset_danmaku(void)
{
    bili_dm_view_reset(&s_view.danmaku);
}

unsigned bili_player_view_danmaku_tick(const struct bili_dm_segment *segment, uint32_t clock_ms)
{
    return s_view.danmaku_enabled && s_view.has_frame ?
        bili_dm_view_tick(&s_view.danmaku, segment, clock_ms) : 0;
}

void bili_player_view_set_title(const char *title)
{
    lv_label_set_text(s_view.heading, title);
}

void bili_player_view_set_buffering(bool buffering)
{
    if (s_view.pause == NULL || buffering == (s_view.loading_spinner != NULL) ||
        (buffering && s_view.stopping)) {
        return;
    }

    if (buffering) {
        lv_obj_t *ring = bili_ui_create_spinner(s_view.pause);
        lv_obj_set_size(ring, LV_PCT(100), LV_PCT(100));
        lv_obj_set_style_pad_all(ring, 1, LV_PART_MAIN);
        lv_obj_set_style_arc_color(ring, lv_obj_get_style_text_color(s_view.pause_icon, LV_PART_MAIN),
                                   LV_PART_INDICATOR);
        s_view.loading_spinner = ring;
    } else {
        lv_obj_delete(s_view.loading_spinner);
        s_view.loading_spinner = NULL;
    }
    set_controls_visible(s_view.controls_visible);
    update_hide_timer();
}

void bili_player_view_set_status(const char *status)
{
    bili_player_view_set_buffering(false);
    bili_ui_show_toast(s_view.toast_timer, status);
}

int bili_player_view_present(const uint16_t *pixels, uint32_t width,
                             uint32_t height, uint32_t stride_bytes)
{
    if (s_view.screen == NULL) {
        return -ENODEV;
    }
    if (s_view.stopping) {
        return -EINTR;
    }
    if (pixels == NULL || (uintptr_t)pixels % LV_DRAW_BUF_ALIGN != 0 ||
        width == 0 || width > UINT16_MAX / sizeof(*pixels) ||
        height == 0 || height > UINT16_MAX ||
        stride_bytes < width * sizeof(*pixels) || stride_bytes > UINT16_MAX ||
        stride_bytes % sizeof(*pixels) != 0) {
        return -EINVAL;
    }

    unsigned int next = 1U - s_view.frame_index;
    lv_image_dsc_t *frame = &s_view.frames[next];
    *frame = (lv_image_dsc_t){
        .header = {
            .magic = LV_IMAGE_HEADER_MAGIC,
            .cf = LV_COLOR_FORMAT_RGB565,
            .w = width,
            .h = height,
            .stride = stride_bytes,
        },
        .data_size = stride_bytes * height,
        .data = (const uint8_t *)pixels,
    };

    /* The locked refresh finishes drawing before a source can be swapped. */
    lv_image_set_src(s_view.image, frame);
    if (lv_image_get_src(s_view.image) != frame) {
        return -EIO;
    }
    if (s_view.frames[s_view.frame_index].data != NULL) {
        lv_image_cache_drop(&s_view.frames[s_view.frame_index]);
    }
    s_view.frame_index = next;
    if (!s_view.has_frame) {
        bili_dm_view_fit(&s_view.danmaku, width, height);
        s_view.has_frame = true;
        lv_label_set_text(s_view.pause_icon, LV_SYMBOL_PAUSE);
        lv_obj_set_state(s_view.pause, LV_STATE_DISABLED, !s_view.active);
        update_hide_timer();
    }
    bili_player_view_set_buffering(false);
    return 0;
}

void bili_player_view_close(void)
{
    if (s_view.screen == NULL) {
        return;
    }
    lv_timer_delete(s_view.hide_timer);
    if (s_view.toast_timer != NULL) {
        lv_timer_delete(s_view.toast_timer);
    }
    lv_image_set_src(s_view.image, NULL);
    for (unsigned int i = 0; i < 2; i++) {
        if (s_view.frames[i].data != NULL) {
            lv_image_cache_drop(&s_view.frames[i]);
            s_view.frames[i] = (lv_image_dsc_t){0};
        }
    }
    lv_screen_load(s_view.previous_screen);
    lv_obj_delete(s_view.screen);
    __typeof__(s_view) empty = {0};
    s_view = empty;
}
