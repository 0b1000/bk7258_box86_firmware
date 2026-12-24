#pragma once

#include <stdbool.h>
#include <stdint.h>

void box86_retro_run(void);
void box86_retro_request(const char *partition, const char *system, const char *path, uint32_t flags);
bool box86_retro_has_request(void);
bool box86_retro_launch_requested(void);

#define BOX86_SETTING_TOUCH_DIRECTION "TouchDirection"
#define BOX86_SETTING_TOUCH_ACTIONS "TouchActions"
#define BOX86_SETTING_AUTO_HIDE_TOUCH "AutoHideTouch"
#define BOX86_SETTING_PERF_STATS "PerfStats"

void box86_retro_apply_touch_layout(void);
uint32_t box86_retro_turbo_buttons(uint32_t keys, uint8_t phase[2]);
