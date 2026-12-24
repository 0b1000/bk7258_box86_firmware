#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "usb_gamepad.h"

#define BOX86_INPUT_WIDTH 480
#define BOX86_INPUT_HEIGHT 480
#define BOX86_INPUT_OVERLAY_Y 340

typedef enum {
    BOX86_TOUCH_DPAD,
    BOX86_TOUCH_JOYSTICK,
} box86_touch_direction_t;

typedef enum {
    BOX86_TOUCH_AB,
    BOX86_TOUCH_ABXY,
} box86_touch_actions_t;

int box86_input_init(void);
uint32_t box86_input_read(void);
bool box86_input_submit_gamepad(const gamepad_state_t *state);
void box86_input_set_game_mode(bool playing);
void box86_input_set_touch_layout(box86_touch_direction_t direction, box86_touch_actions_t actions);
void box86_input_set_auto_hide(bool enabled);
void box86_input_set_perf_enabled(bool enabled);
void box86_input_update_perf_stats(int render_fps, int total_fps, int busy_pct);
void box86_input_set_overlay_visible(bool visible);
bool box86_input_overlay_visible(void);
bool box86_input_fullscreen_active(void);
void box86_input_draw_overlay(uint16_t *buffer, unsigned stride);
void box86_input_draw_overlay_region(uint16_t *buffer, unsigned stride, unsigned y_origin);
