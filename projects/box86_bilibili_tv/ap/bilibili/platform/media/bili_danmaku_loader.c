/* SPDX-License-Identifier: Apache-2.0 */
#include "bili_danmaku_loader.h"

#include <bk_posix.h>
#include <components/log.h>
#include <errno.h>
#include <os/mem.h>
#include <os/os.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "bilibili/api/bili_parse.h"
#include "bilibili/api/json.h"
#include "bilibili/core/bili_ca_globalsign_r46.h"
#include "bilibili/platform/net/bili_http_bk.h"
#include "bilibili/platform/net/bili_wifi_bk.h"
#include "bilibili/platform/storage/bili_cache.h"

#define TAG "bili_dm"
#define DM_BYTES (256U * 1024U)
#define DM_HTTP_TIMEOUT 3500
#define TITLE_RESPONSE_BYTES (128U * 1024U)
#define DM_CACHE_TEMP BILI_CACHE_DANMAKU_DIR "/.part"

struct bili_dm_loader {
    atomic_bool stopping;
    atomic_bool title_ready;
    bool lookup_title;
    atomic_uint requested;
    atomic_uintptr_t ready;
    beken_semaphore_t wake;
    beken_semaphore_t done;
    uint64_t cid;
    char bvid[13];
    char title[sizeof(((struct bili_video *)0)->title)];
};

struct dm_buffer {
    struct bili_dm_loader *loader;
    uint8_t *data;
    size_t used;
    size_t capacity;
};

struct cache_header {
    char bvid[16];
    uint32_t index;
};

static void cache_path(const struct bili_dm_loader *loader, uint32_t index, char *path, size_t size)
{
    snprintf(path, size, BILI_CACHE_DANMAKU_DIR "/%s-%u.pb", loader->bvid, (unsigned)index);
}

static bool cache_read(const struct bili_dm_loader *loader, uint32_t index, struct dm_buffer *buffer)
{
    char path[64];
    cache_path(loader, index, path, sizeof(path));
    if (!bili_cache_pin(path)) {
        return false;
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        bili_cache_unpin(path);
        return false;
    }

    struct cache_header header;
    off_t total = lseek(fd, 0, SEEK_END);
    bool hit = total >= (off_t)sizeof(header) &&
        (uint64_t)(total - sizeof(header)) <= buffer->capacity &&
        lseek(fd, 0, SEEK_SET) == 0 && read(fd, &header, sizeof(header)) == sizeof(header) &&
        header.index == index && memcmp(header.bvid, loader->bvid, sizeof(loader->bvid)) == 0;
    if (hit) {
        buffer->used = (size_t)total - sizeof(header);
        hit = read(fd, buffer->data, buffer->used) == (ssize_t)buffer->used;
    }
    close(fd);
    bili_cache_unpin(path);
    return hit;
}

static void cache_write(const struct bili_dm_loader *loader, uint32_t index,
                        const struct dm_buffer *buffer)
{
    char path[64];
    cache_path(loader, index, path, sizeof(path));
    struct cache_header header = {.index = index};
    memcpy(header.bvid, loader->bvid, sizeof(loader->bvid));
    size_t bytes = sizeof(header) + buffer->used;
    (void)unlink(DM_CACHE_TEMP);
    if (bili_cache_reserve(bytes) != 0) {
        return;
    }
    int fd = open(DM_CACHE_TEMP, O_CREAT | O_TRUNC | O_WRONLY);
    if (fd < 0) {
        bili_cache_release(bytes);
        return;
    }
    bool written = write(fd, &header, sizeof(header)) == sizeof(header) &&
        write(fd, buffer->data, buffer->used) == (ssize_t)buffer->used && fsync(fd) == 0;
    int ret = close(fd);
    if (written && ret == 0) {
        (void)bili_cache_publish(DM_CACHE_TEMP, path, bytes);
    } else {
        bili_cache_release(bytes);
    }
    (void)unlink(DM_CACHE_TEMP);
}

static int collect(void *ctx, const uint8_t *data, size_t size)
{
    struct dm_buffer *buffer = ctx;
    if (atomic_load(&buffer->loader->stopping) || size > buffer->capacity - buffer->used) {
        return -EIO;
    }
    memcpy(buffer->data + buffer->used, data, size);
    buffer->used += size;
    return 0;
}

static int fetch(struct dm_buffer *buffer, const char *url)
{
    struct bili_http_bk_opts opts = {
        .headers = "User-Agent: Mozilla/5.0\r\nReferer: https://www.bilibili.com/\r\n",
        .timeout_ms = DM_HTTP_TIMEOUT,
        .range_start = -1,
        .verify_tls = true,
        .ca_pem = bili_ca_globalsign_r46_pem,
    };
    struct bili_http_bk_result result;
    buffer->used = 0;
    int ret = bili_http_bk_get(url, &opts, collect, buffer, &result);
    return ret == 0 && result.status != 200 ? -EIO : ret;
}

static bool resolve_cid(struct bili_dm_loader *loader, struct dm_buffer *buffer)
{
    if (loader->cid != 0) {
        return true;
    }
    char url[128];
    snprintf(url, sizeof(url), "https://api.bilibili.com/x/player/pagelist?bvid=%s", loader->bvid);
    if (fetch(buffer, url) != 0 || buffer->used == buffer->capacity) {
        return false;
    }
    buffer->data[buffer->used] = '\0';
    return bili_parse_view_cid((const char *)buffer->data, &loader->cid) == 0;
}

void bili_dm_free(struct bili_dm_segment *segment)
{
    if (segment != NULL) {
        psram_free(segment->data);
        psram_free(segment);
    }
}

static struct bili_dm_segment *load_segment(struct bili_dm_loader *loader, uint32_t index)
{
    struct bili_dm_segment *segment = psram_malloc(sizeof(*segment));
    if (segment == NULL) {
        return NULL;
    }
    segment->data = psram_malloc(DM_BYTES);
    if (segment->data == NULL) {
        bili_dm_free(segment);
        return NULL;
    }
    segment->index = index;
    struct dm_buffer buffer = {.loader = loader, .data = segment->data, .capacity = DM_BYTES};
    bool cached = cache_read(loader, index, &buffer) && bili_dm_parse(segment, buffer.used) == 0;
    if (!cached) {
        if (atomic_load(&loader->stopping) || bili_wifi_bk_state() != BILI_WIFI_CONNECTED ||
            time(NULL) < 1577836800 || !resolve_cid(loader, &buffer)) {
            bili_dm_free(segment);
            return NULL;
        }
        char url[152];
        snprintf(url, sizeof(url),
                 "https://api.bilibili.com/x/v2/dm/web/seg.so?type=1&oid=%llu&segment_index=%u",
                 (unsigned long long)loader->cid, (unsigned)index);
        if (fetch(&buffer, url) != 0 || bili_dm_parse(segment, buffer.used) != 0) {
            bili_dm_free(segment);
            return NULL;
        }
        if (!atomic_load(&loader->stopping)) {
            cache_write(loader, index, &buffer);
        }
    }
    BK_LOGI(TAG, "Danmaku segment %u: %u items (%s)\r\n",
            (unsigned)index, (unsigned)segment->count, cached ? "TF" : "network");
    return segment;
}

static void load_title(struct bili_dm_loader *loader)
{
    if (!loader->lookup_title || atomic_load(&loader->stopping) ||
        bili_wifi_bk_state() != BILI_WIFI_CONNECTED || time(NULL) < 1577836800) {
        return;
    }
    loader->lookup_title = false;
    uint8_t *data = psram_malloc(TITLE_RESPONSE_BYTES + 1U);
    if (data == NULL) {
        return;
    }
    struct dm_buffer buffer = {.loader = loader, .data = data, .capacity = TITLE_RESPONSE_BYTES};
    char url[128];
    snprintf(url, sizeof(url), "https://api.bilibili.com/x/web-interface/view?bvid=%s", loader->bvid);
    if (fetch(&buffer, url) == 0) {
        data[buffer.used] = '\0';
        if (bili_parse_view_title((const char *)data, loader->title, sizeof(loader->title)) == 0) {
            atomic_store(&loader->title_ready, true);
        }
    }
    psram_free(data);
}

const char *bili_dm_title(const struct bili_dm_loader *loader)
{
    return atomic_load(&loader->title_ready) ? loader->title : NULL;
}

static void loader_thread(beken_thread_arg_t arg)
{
    struct bili_dm_loader *loader = arg;
    uint32_t loaded = 0;
    while (!atomic_load(&loader->stopping)) {
        rtos_get_semaphore(&loader->wake, BEKEN_WAIT_FOREVER);
        if (atomic_load(&loader->stopping)) {
            break;
        }
        uint32_t index = atomic_load(&loader->requested);
        if (index != 0 && index != loaded) {
            loaded = index;
            struct bili_dm_segment *segment = load_segment(loader, index);
            if (segment != NULL && index == atomic_load(&loader->requested)) {
                bili_dm_free((struct bili_dm_segment *)atomic_exchange(&loader->ready, (uintptr_t)segment));
            } else {
                bili_dm_free(segment);
            }
        }
        load_title(loader);
    }
    rtos_set_semaphore(&loader->done);
    rtos_delete_thread(NULL);
}

struct bili_dm_loader *bili_dm_start(const char *bvid, uint64_t cid, bool lookup_title)
{
    if (bvid == NULL || strlen(bvid) != 12 || strncmp(bvid, "BV", 2) != 0 ||
        strspn(bvid, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") != 12) {
        return NULL;
    }
    struct bili_dm_loader *loader = psram_malloc(sizeof(*loader));
    if (loader == NULL) {
        return NULL;
    }
    atomic_init(&loader->stopping, false);
    atomic_init(&loader->title_ready, false);
    loader->lookup_title = lookup_title;
    atomic_init(&loader->requested, 0);
    atomic_init(&loader->ready, 0);
    loader->cid = cid;
    memcpy(loader->bvid, bvid, sizeof(loader->bvid));
    if (rtos_init_semaphore_ex(&loader->wake, 1, 0) != BK_OK) {
        goto fail;
    }
    if (rtos_init_semaphore_ex(&loader->done, 1, 0) != BK_OK) {
        rtos_deinit_semaphore(&loader->wake);
        goto fail;
    }
    if (rtos_create_thread(NULL, 4, "bili_dm", loader_thread, 8192, loader) == BK_OK) {
        return loader;
    }
    rtos_deinit_semaphore(&loader->done);
    rtos_deinit_semaphore(&loader->wake);
fail:
    psram_free(loader);
    return NULL;
}

void bili_dm_request(struct bili_dm_loader *loader, uint32_t index)
{
    if (atomic_exchange(&loader->requested, index) != index) {
        rtos_set_semaphore(&loader->wake);
    }
}

struct bili_dm_segment *bili_dm_take(struct bili_dm_loader *loader)
{
    return (struct bili_dm_segment *)atomic_exchange(&loader->ready, 0);
}

void bili_dm_stop(struct bili_dm_loader *loader)
{
    if (loader != NULL) {
        atomic_store(&loader->stopping, true);
        rtos_set_semaphore(&loader->wake);
        rtos_get_semaphore(&loader->done, BEKEN_WAIT_FOREVER);
        bili_dm_free(bili_dm_take(loader));
        rtos_deinit_semaphore(&loader->done);
        rtos_deinit_semaphore(&loader->wake);
        psram_free(loader);
    }
}
