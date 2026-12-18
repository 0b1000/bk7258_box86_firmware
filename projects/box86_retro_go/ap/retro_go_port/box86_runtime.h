#pragma once

#include <stdbool.h>
#include <stdint.h>

void box86_retro_run(void);
void box86_retro_request(const char *partition, const char *system, const char *path, uint32_t flags);
bool box86_retro_has_request(void);
bool box86_retro_launch_requested(void);
