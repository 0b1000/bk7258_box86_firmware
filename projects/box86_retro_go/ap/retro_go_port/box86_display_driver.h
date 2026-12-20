#pragma once

#include "box86_display.h"

static inline void lcd_init(void)
{
    if (box86_display_init() != BK_OK)
        RG_PANIC("BOX86 LCD initialization failed");
}

static inline void lcd_deinit(void)
{
    box86_display_deinit();
}

static inline void lcd_begin(void)
{
    box86_display_begin();
}

static inline void lcd_end(void)
{
    box86_display_end();
}

static inline void lcd_sync(void)
{
    box86_display_refresh();
}

static inline void lcd_set_rotation(int rotation)
{
    (void)rotation;
}

static inline void lcd_set_backlight(float percent)
{
    box86_display_set_backlight((int)percent);
}

static inline void lcd_set_window(int left, int top, int width, int height)
{
    box86_display_set_window(left, top, width, height);
}

static inline uint16_t *lcd_get_buffer(size_t length)
{
    (void)length;
    return NULL;
}

static inline void lcd_send_buffer(uint16_t *buffer, size_t length)
{
    (void)buffer;
    (void)length;
}
