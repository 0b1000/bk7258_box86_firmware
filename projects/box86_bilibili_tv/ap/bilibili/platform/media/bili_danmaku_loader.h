/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BILI_DANMAKU_LOADER_H
#define BILI_DANMAKU_LOADER_H

#include <stdbool.h>
#include "bilibili/api/bili_danmaku.h"

struct bili_dm_loader;
struct bili_dm_loader *bili_dm_start(const char *bvid, uint64_t cid, bool lookup_title);
void bili_dm_request(struct bili_dm_loader *loader, uint32_t index);
struct bili_dm_segment *bili_dm_take(struct bili_dm_loader *loader);
void bili_dm_free(struct bili_dm_segment *segment);
const char *bili_dm_title(const struct bili_dm_loader *loader);
void bili_dm_stop(struct bili_dm_loader *loader);

#endif
