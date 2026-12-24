#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <common/bk_err.h>

#define BOX86_LCD_WIDTH 480
#define BOX86_LCD_HEIGHT 480
#define BOX86_LCD_VISIBLE_HEIGHT 340

typedef struct {
    uint32_t submit_count;
    uint32_t flush_count;
    uint32_t retire_count;
    uint32_t replace_count;
    uint32_t dma2d_copy_count;
    uint32_t dma2d_fill_count;
    uint32_t dma2d_total_us;
    uint32_t in_flight;
    int presented_idx;
} box86_display_stats_t;

bk_err_t box86_display_init(void);
void box86_display_deinit(void);
void box86_display_begin(void);
void box86_display_end(void);
uint16_t *box86_display_begin_frame(bool full_viewport);
uint16_t *box86_display_draw_buffer(void);
void box86_display_set_viewport(int left, int top, int width, int height, bool has_border);
void box86_display_blit_strip_async(const uint16_t *src_sram, int src_stride_px,
                                    int dst_x, int dst_y, int width, int height);
void box86_display_blit_wait(void);
void box86_display_clear_rect_le(int x, int y, int width, int height, uint16_t color_le);
void box86_display_write_rect_le(int x, int y, int width, int height, int stride_bytes, const uint16_t *pixels_le);
void box86_display_set_window(int x, int y, int width, int height);
void box86_display_write_be(const uint16_t *pixels, size_t count);
void box86_display_refresh(void);
void box86_display_invalidate_overlay(void);
void box86_display_set_fullscreen(bool fullscreen);
void box86_display_set_backlight(int percent);
void box86_display_get_stats(box86_display_stats_t *out);
