/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BILI_COVER_DECODE_H
#define BILI_COVER_DECODE_H

#include <stdbool.h>
#include <stdint.h>

#include <components/media_types.h>

#define BILI_COVER_WIDTH 192
#define BILI_COVER_HEIGHT 108

struct bili_cover {
    uint8_t *pixels;
    frame_buffer_t *display_buffer;
    uint16_t width;
    uint16_t height;
};

/* On success the caller owns the RGB565 pixels. */
int bili_cover_decode(const char *path, struct bili_cover *cover, bool use_display_pool);
void bili_cover_release(struct bili_cover *cover);

#endif
