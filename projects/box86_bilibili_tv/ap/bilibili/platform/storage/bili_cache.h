/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BILI_CACHE_H
#define BILI_CACHE_H

#include "bili_sd.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BILI_CACHE_DIR BILI_DATA_DIR
#define BILI_CACHE_COVER_DIR BILI_CACHE_DIR "/covers"
#define BILI_CACHE_DANMAKU_DIR BILI_CACHE_DIR "/danmakus"
#define BILI_CACHE_VIDEO_DIR BILI_CACHE_DIR "/videos"
#define BILI_CACHE_MAX_BYTES (128U * 1024U * 1024U)
#define BILI_CACHE_COVER 1U
#define BILI_CACHE_DANMAKU 2U
#define BILI_CACHE_VIDEO 4U
#define BILI_CACHE_ALL 7U

/* Initialize the shared cache lock before starting the worker. */
void bili_cache_init(void);
void bili_cache_prepare(void);
void bili_cache_set_limit_mib(unsigned mib);
unsigned bili_cache_get_limit_mib(void);
int bili_cache_usage(unsigned clear_mask, uint32_t kib[3]);
int bili_cache_directory(void);
bool bili_cache_pin(const char *path);
void bili_cache_unpin(const char *path);
void bili_cache_touch(const char *path);
int bili_cache_reserve(size_t bytes);
void bili_cache_release(size_t bytes);

/* Publication exchanges a temporary file and its reservation for a cache entry. */
bool bili_cache_publish(const char *temp, const char *path, size_t reserved);

#endif
