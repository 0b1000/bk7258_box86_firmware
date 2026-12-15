/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BILI_DANMAKU_VIEW_H
#define BILI_DANMAKU_VIEW_H

#include "bilibili/api/bili_danmaku.h"
#include "lvgl.h"

#define BILI_DM_SCROLL_SLOTS 6
#define BILI_DM_VISIBLE_MAX  (BILI_DM_SCROLL_SLOTS + 2)

struct bili_dm_view {
    lv_obj_t *layer;
    uint32_t segment_index;
    size_t cursors[3];
    uint32_t last_ms;
    struct bili_dm_lane {
        lv_obj_t *label;
        uint32_t start_ms;
        int32_t width;
        uint8_t row;
        bool active;
    } lanes[BILI_DM_VISIBLE_MAX];
};

uint8_t bili_dm_get_density(void);
void bili_dm_set_density(uint8_t density);
uint8_t bili_dm_get_opacity(void);
void bili_dm_set_opacity(uint8_t opacity);

void bili_dm_view_init(struct bili_dm_view *view, lv_obj_t *parent);
void bili_dm_view_fit(struct bili_dm_view *view, uint32_t width, uint32_t height);
void bili_dm_view_reset(struct bili_dm_view *view);
unsigned bili_dm_view_tick(struct bili_dm_view *view, const struct bili_dm_segment *segment,
                           uint32_t clock_ms);

#endif
