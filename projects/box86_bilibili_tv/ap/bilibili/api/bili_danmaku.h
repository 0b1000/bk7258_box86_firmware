/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BILI_DANMAKU_H
#define BILI_DANMAKU_H

#include <stddef.h>
#include <stdint.h>

#define BILI_DM_SEGMENT_MS 360000U
#define BILI_DM_MAX_ITEMS  3000U
#define BILI_DM_TEXT_BYTES 129U

enum bili_dm_mode {
    BILI_DM_SCROLL = 1,
    BILI_DM_BOTTOM = 4,
    BILI_DM_TOP = 5,
};

struct bili_dm_item {
    uint32_t time_ms;
    uint32_t color;
    uint32_t text_offset;
    uint8_t text_length;
    uint8_t mode;
};

struct bili_dm_segment {
    uint32_t index;
    size_t count;
    uint8_t *data;
    struct bili_dm_item items[BILI_DM_MAX_ITEMS];
};

/* Parse a DmSegMobileReply. Text is borrowed from segment->data. */
int bili_dm_parse(struct bili_dm_segment *segment, size_t bytes);

#endif
