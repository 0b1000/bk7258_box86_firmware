#pragma once

#include <stddef.h>
#include <stdint.h>

#define BOX86_TOUCH_MAX_CONTACTS 5

typedef struct {
    uint16_t x;
    uint16_t y;
    uint8_t id;
} box86_touch_point_t;

typedef void (*box86_touch_callback_t)(const box86_touch_point_t *points, size_t count);

/* The callback receives the active contacts in the current frame, in LCD pixels. */
int box86_touch_open(unsigned width, unsigned height, box86_touch_callback_t callback);
void box86_touch_close(void);
