#include <components/media_types.h>
#include <driver/lcd_types.h>

#include "lcd_box86.h"

static const lcd_rgb_t lcd_rgb = {
	.clk = LCD_17M,
	.data_out_clk_edge = POSEDGE_OUTPUT,
	.hsync_pulse_width = 5,
	.vsync_pulse_width = 2,
	.hsync_back_porch = 15,
	.hsync_front_porch = 15,
	.vsync_back_porch = 20,
	.vsync_front_porch = 20,
};

const lcd_device_t lcd_device_box86 = {
	.id = LCD_DEVICE_UNKNOW,
	.name = "box86",
	.type = LCD_TYPE_RGB,
	.width = 480,
	.height = 480,
	.src_fmt = PIXEL_FMT_RGB565,
	.rgb = &lcd_rgb,
	.out_fmt = PIXEL_FMT_RGB666,
	.init = NULL,
	.off = NULL,
};
