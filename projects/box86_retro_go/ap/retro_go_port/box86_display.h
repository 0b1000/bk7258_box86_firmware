#pragma once

#include <stddef.h>
#include <stdint.h>

#include <common/bk_err.h>

#define BOX86_LCD_WIDTH 480
#define BOX86_LCD_HEIGHT 480

bk_err_t box86_display_init(void);
void box86_display_deinit(void);
void box86_display_begin(void);
void box86_display_end(void);
void box86_display_set_window(int x, int y, int width, int height);
void box86_display_write_be(const uint16_t *pixels, size_t count);
void box86_display_refresh(void);
void box86_display_set_backlight(int percent);
