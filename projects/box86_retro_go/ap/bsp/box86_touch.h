#pragma once

#include <stddef.h>
#include <stdint.h>

#define BOX86_TOUCH_MAX_CONTACTS 5
#define BOX86_TOUCH_TRACK_IDS 15

typedef struct {
    uint16_t x;
    uint16_t y;
    uint8_t id;
} box86_touch_point_t;

typedef void (*box86_touch_callback_t)(const box86_touch_point_t *points, size_t count);

/* A non-NULL frame contains the active contacts in LCD pixels, including an
 * empty frame after release. NULL cancels all contacts when tracking is lost. */
int box86_touch_open(unsigned width, unsigned height, box86_touch_callback_t callback);
void box86_touch_close(void);
