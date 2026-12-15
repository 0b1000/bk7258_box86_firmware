/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BILI_PLAYER_VIEW_H
#define BILI_PLAYER_VIEW_H

#include <stdbool.h>
#include <stdint.h>

struct bili_dm_segment;

struct bili_player_controls {
    void (*stop)(void *ctx);
    void (*pause)(void *ctx, bool paused);
    void (*seek)(void *ctx, uint32_t position_ms);
    void (*volume)(void *ctx, uint8_t percent);
};

/* Call with the display lock held. Callbacks signal the playback worker. */
int bili_player_view_open(const char *title, const struct bili_player_controls *controls,
                          void *ctx, uint8_t volume);
void bili_player_view_set_media(uint32_t duration_ms, bool seekable, bool has_audio);
void bili_player_view_set_stream(bool has_audio);
void bili_player_view_set_progress(uint32_t position_ms);

void bili_player_view_enable_danmaku(bool available);
void bili_player_view_reset_danmaku(void);
unsigned bili_player_view_danmaku_tick(const struct bili_dm_segment *segment, uint32_t clock_ms);

void bili_player_view_set_title(const char *title);
void bili_player_view_set_buffering(bool buffering);
void bili_player_view_set_status(const char *status);

/* The view borrows pixels until the next successful present or close.
 * Provide native RGB565 pixels aligned to LV_DRAW_BUF_ALIGN and an even
 * stride in bytes. Access to the displayed buffer requires the display lock. */
int bili_player_view_present(const uint16_t *pixels, uint32_t width,
                             uint32_t height, uint32_t stride_bytes);
void bili_player_view_close(void);

#endif
