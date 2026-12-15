/* SPDX-License-Identifier: Apache-2.0 */
#include "bili_danmaku_view.h"
#include "bili_font.h"
#include "bili_ui_theme.h"

#include <stdatomic.h>
#include <string.h>

#define SCROLL_ROWS 4U
#define LANE_HEIGHT 23
#define FIXED_EDGE_MARGIN 1
#define FIXED_DURATION 3500U
#define SCROLL_CROSSING_MS 5500U
#define SCROLL_GAP 24
#define LATE_MS 1000U

static atomic_uint density = 100;
static atomic_uint opacity = 100;

uint8_t bili_dm_get_density(void)
{
    return (uint8_t)atomic_load(&density);
}

void bili_dm_set_density(uint8_t value)
{
    atomic_store(&density, value);
}

uint8_t bili_dm_get_opacity(void)
{
    return (uint8_t)atomic_load(&opacity);
}

void bili_dm_set_opacity(uint8_t value)
{
    atomic_store(&opacity, value);
}

void bili_dm_view_init(struct bili_dm_view *view, lv_obj_t *parent)
{
    lv_obj_t *layer = lv_obj_create(parent);
    if (layer == NULL) {
        return;
    }
    view->layer = layer;
    view->segment_index = UINT32_MAX;
    lv_obj_remove_style_all(layer);
    lv_obj_remove_flag(layer, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(layer, 1, 1);
    lv_obj_center(layer);

    for (size_t i = 0; i < BILI_DM_VISIBLE_MAX; i++) {
        lv_obj_t *label = lv_label_create(layer);
        if (label == NULL) {
            lv_obj_delete(layer);
            *view = (struct bili_dm_view){0};
            return;
        }
        view->lanes[i].label = label;
        lv_obj_set_style_text_font(label, bili_font_get(), 0);
        lv_obj_set_style_bg_color(label, lv_color_hex(BILI_THEME_DANMAKU_BACKGROUND), 0);
        lv_obj_set_style_bg_opa(label, LV_OPA_40, 0);
        lv_obj_set_style_radius(label, 3, 0);
        lv_obj_set_size(label, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_style_pad_hor(label, 3, 0);
        lv_obj_set_style_pad_ver(label, 1, 0);
        lv_obj_add_flag(label, LV_OBJ_FLAG_HIDDEN);
    }
}

void bili_dm_view_fit(struct bili_dm_view *view, uint32_t width, uint32_t height)
{
    if (view->layer == NULL) {
        return;
    }
    lv_display_t *display = lv_obj_get_display(view->layer);
    int32_t w = lv_display_get_horizontal_resolution(display);
    int32_t h = lv_display_get_vertical_resolution(display);
    if ((uint32_t)w * height > (uint32_t)h * width) {
        w = h * width / height;
    } else {
        h = w * height / width;
    }
    lv_obj_set_size(view->layer, w, h);
}

void bili_dm_view_reset(struct bili_dm_view *view)
{
    if (view->layer == NULL) {
        return;
    }
    view->segment_index = UINT32_MAX;
    view->last_ms = 0;
    for (size_t i = 0; i < BILI_DM_VISIBLE_MAX; i++) {
        view->lanes[i].active = false;
        lv_obj_add_flag(view->lanes[i].label, LV_OBJ_FLAG_HIDDEN);
    }
}

static size_t first_at(const struct bili_dm_segment *segment, uint32_t clock_ms)
{
    size_t low = 0, high = segment->count;
    uint32_t start = clock_ms > LATE_MS ? clock_ms - LATE_MS : 0;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        if (segment->items[middle].time_ms < start) {
            low = middle + 1;
        } else {
            high = middle;
        }
    }
    return low;
}

static int32_t scroll_x(const struct bili_dm_lane *lane, uint32_t clock_ms, int32_t width)
{
    uint32_t elapsed = clock_ms >= lane->start_ms ? clock_ms - lane->start_ms : 0;
    return width - (int32_t)((uint64_t)width * elapsed / SCROLL_CROSSING_MS);
}

static void move_lanes(struct bili_dm_view *view, uint32_t clock_ms, int32_t width)
{
    for (size_t i = 0; i < BILI_DM_VISIBLE_MAX; i++) {
        struct bili_dm_lane *lane = &view->lanes[i];
        if (!lane->active) {
            continue;
        }
        bool scrolling = i < BILI_DM_SCROLL_SLOTS;
        int32_t x = scrolling ? scroll_x(lane, clock_ms, width) : 0;
        uint32_t elapsed = clock_ms >= lane->start_ms ? clock_ms - lane->start_ms : 0;
        if (scrolling ? x + lane->width <= 0 : elapsed >= FIXED_DURATION) {
            lane->active = false;
            lv_obj_add_flag(lane->label, LV_OBJ_FLAG_HIDDEN);
        } else if (scrolling) {
            lv_obj_set_x(lane->label, x);
        }
    }
}

static bool show_item(struct bili_dm_view *view, const struct bili_dm_segment *segment,
                      const struct bili_dm_item *item, uint32_t clock_ms, int32_t width, int32_t height)
{
    bool scrolling = item->mode == BILI_DM_SCROLL;
    size_t slot = item->mode == BILI_DM_BOTTOM ? BILI_DM_SCROLL_SLOTS + 1 : BILI_DM_SCROLL_SLOTS;
    unsigned row = 0;
    int32_t y = item->mode == BILI_DM_BOTTOM ? height - LANE_HEIGHT - FIXED_EDGE_MARGIN : FIXED_EDGE_MARGIN;
    if (scrolling) {
        unsigned busy = 0;
        for (size_t i = 0; i < BILI_DM_SCROLL_SLOTS; i++) {
            const struct bili_dm_lane *lane = &view->lanes[i];
            if (lane->active && scroll_x(lane, clock_ms, width) + lane->width > width - SCROLL_GAP) {
                busy |= 1U << lane->row;
            }
        }
        for (slot = 0; slot < BILI_DM_SCROLL_SLOTS && view->lanes[slot].active; slot++) {
        }
        for (; row < SCROLL_ROWS && (busy & (1U << row)); row++) {
        }
        y = ((int32_t)row + 1) * LANE_HEIGHT;
        if (slot == BILI_DM_SCROLL_SLOTS || row == SCROLL_ROWS || y + 2 * LANE_HEIGHT > height) {
            return false;
        }
    }
    struct bili_dm_lane *lane = &view->lanes[slot];
    if (lane->active || y < 0 || y + LANE_HEIGHT > height) {
        return false;
    }

    char text[BILI_DM_TEXT_BYTES];
    memcpy(text, segment->data + item->text_offset, item->text_length);
    for (unsigned i = 0; i < item->text_length; i++) {
        if ((uint8_t)text[i] < 32) {
            text[i] = ' ';
        }
    }
    text[item->text_length] = '\0';
    lv_label_set_text(lane->label, text);
    lv_obj_set_style_text_color(lane->label, lv_color_hex(item->color), 0);
    lv_obj_remove_flag(lane->label, LV_OBJ_FLAG_HIDDEN);
    lv_obj_update_layout(view->layer);
    lane->width = lv_obj_get_width(lane->label);
    lane->start_ms = clock_ms;
    lane->row = row;
    lane->active = true;
    if (item->mode == BILI_DM_BOTTOM) {
        lv_obj_align(lane->label, LV_ALIGN_BOTTOM_MID, 0, -FIXED_EDGE_MARGIN);
    } else {
        lv_obj_set_pos(lane->label, scrolling ? width : (width - lane->width) / 2, y);
    }
    return true;
}

unsigned bili_dm_view_tick(struct bili_dm_view *view, const struct bili_dm_segment *segment,
                           uint32_t clock_ms)
{
    if (view->layer == NULL) {
        return 0;
    }
    lv_opa_t opa = (lv_opa_t)((bili_dm_get_opacity() * LV_OPA_COVER + 50U) / 100U);
    if (lv_obj_get_style_opa(view->layer, 0) != opa) {
        lv_obj_set_style_opa(view->layer, opa, 0);
    }
    if (clock_ms + 250U < view->last_ms) {
        bili_dm_view_reset(view);
    }
    int32_t width = lv_obj_get_width(view->layer);
    int32_t height = lv_obj_get_height(view->layer);
    move_lanes(view, clock_ms, width);
    view->last_ms = clock_ms;
    if (segment == NULL || width <= SCROLL_GAP || height <= 2 * LANE_HEIGHT) {
        return 0;
    }

    static const uint8_t modes[] = {BILI_DM_SCROLL, BILI_DM_TOP, BILI_DM_BOTTOM};
    if (view->segment_index != segment->index) {
        view->segment_index = segment->index;
        size_t first = first_at(segment, clock_ms);
        for (size_t i = 0; i < sizeof(modes); i++) {
            view->cursors[i] = first;
        }
    }
    unsigned active = 0;
    unsigned limit = (BILI_DM_VISIBLE_MAX * bili_dm_get_density() + 99U) / 100U;
    for (size_t i = 0; i < BILI_DM_VISIBLE_MAX; i++) {
        active += view->lanes[i].active;
    }
    unsigned shown = 0;
    for (size_t i = 0; i < sizeof(modes); i++) {
        size_t *cursor = &view->cursors[i];
        while (*cursor < segment->count) {
            const struct bili_dm_item *item = &segment->items[*cursor];
            if (item->time_ms > clock_ms) {
                break;
            }
            if (item->mode == modes[i] && clock_ms - item->time_ms <= LATE_MS) {
                if (active + shown < limit && show_item(view, segment, item, clock_ms, width, height)) {
                    (*cursor)++;
                    shown++;
                }
                break;
            }
            (*cursor)++;
        }
    }
    return shown;
}
