/* SPDX-License-Identifier: Apache-2.0 */
#include "bili_cache.h"

#include <bk_posix.h>
#include <components/log.h>
#include <errno.h>
#include <os/os.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#define PREFIX BILI_CACHE_DIR "/"
#define CACHE_NAME 64U
#define RECENT_COUNT 160U

static const char *const directories[] = {
    BILI_CACHE_COVER_DIR, BILI_CACHE_DANMAKU_DIR, BILI_CACHE_VIDEO_DIR,
};

struct access {
    char name[CACHE_NAME];
    uint32_t used;
    unsigned pins;
};

static beken_mutex_t s_lock;
static size_t s_reserved;
static uint32_t s_clock;
static size_t s_limit = BILI_CACHE_MAX_BYTES;
static bool s_prepared;
static struct access s_recent[RECENT_COUNT];

void bili_cache_init(void)
{
    if (s_lock == NULL) {
        rtos_init_mutex(&s_lock);
    }
}

int bili_cache_directory(void)
{
    struct stat info;
    if (s_lock == NULL) {
        return -ENOMEM;
    }
    (void)mkdir(BILI_CACHE_DIR, 0777);
    for (size_t i = 0; i < 3; i++) {
        (void)mkdir(directories[i], 0777);
        if (stat(directories[i], &info) != 0 || !S_ISDIR(info.st_mode)) {
            return -EIO;
        }
    }
    return 0;
}

void bili_cache_prepare(void)
{
    if (bili_cache_directory() != 0) {
        return;
    }
    rtos_lock_mutex(&s_lock);
    /* Remove partial writes after power loss. */
    if (!s_prepared) {
        (void)unlink(BILI_CACHE_DANMAKU_DIR "/.part");
        (void)unlink(BILI_CACHE_VIDEO_DIR "/.part");
        s_prepared = true;
    }
    rtos_unlock_mutex(&s_lock);
    (void)bili_cache_reserve(0);
}

void bili_cache_set_limit_mib(unsigned mib)
{
    if (s_lock != NULL) {
        rtos_lock_mutex(&s_lock);
        s_limit = mib ? mib * 1024U * 1024U : BILI_CACHE_MAX_BYTES;
        rtos_unlock_mutex(&s_lock);
    }
    if (bili_sd_mount() == 0) {
        bili_cache_prepare();
    }
}

unsigned bili_cache_get_limit_mib(void)
{
    return s_limit / (1024U * 1024U);
}

static const char *entry_name(const char *path)
{
    if (path == NULL || strncmp(path, PREFIX, sizeof(PREFIX) - 1) != 0) {
        return NULL;
    }
    const char *name = path + sizeof(PREFIX) - 1;
    const char *slash = strchr(name, '/');
    return slash != NULL && slash[1] != '\0' && strlen(name) < CACHE_NAME &&
           strchr(slash + 1, '/') == NULL ? name : NULL;
}

static struct access *find(const char *name)
{
    for (size_t i = 0; i < RECENT_COUNT; i++) {
        if (s_recent[i].used && strcasecmp(s_recent[i].name, name) == 0) {
            return &s_recent[i];
        }
    }
    return NULL;
}

static struct access *touch(const char *name)
{
    struct access *entry = find(name);
    if (entry == NULL) {
        for (size_t i = 0; i < RECENT_COUNT; i++) {
            if (!s_recent[i].pins && (entry == NULL || s_recent[i].used < entry->used)) {
                entry = &s_recent[i];
            }
        }
    }
    if (entry != NULL) {
        strcpy(entry->name, name);
        entry->used = ++s_clock;
    }
    return entry;
}

bool bili_cache_pin(const char *path)
{
    const char *name = entry_name(path);
    if (name == NULL || s_lock == NULL) {
        return false;
    }
    rtos_lock_mutex(&s_lock);
    struct access *entry = touch(name);
    if (entry != NULL) {
        entry->pins++;
    }
    rtos_unlock_mutex(&s_lock);
    return entry != NULL;
}

void bili_cache_unpin(const char *path)
{
    const char *name = entry_name(path);
    if (name == NULL || s_lock == NULL) {
        return;
    }
    rtos_lock_mutex(&s_lock);
    struct access *entry = find(name);
    if (entry != NULL && entry->pins != 0) {
        entry->pins--;
    }
    rtos_unlock_mutex(&s_lock);
}

void bili_cache_touch(const char *path)
{
    const char *name = entry_name(path);
    if (name != NULL && s_lock != NULL) {
        rtos_lock_mutex(&s_lock);
        touch(name);
        rtos_unlock_mutex(&s_lock);
    }
}

static const char *skip_digits(const char *name)
{
    return name + strspn(name, "0123456789");
}

static bool valid_entry(size_t kind, const char *name)
{
    size_t n = strlen(name);
    if (n + 9 >= CACHE_NAME) {
        return false;
    }
    if (strncasecmp(name, "BV", 2) != 0 ||
        strspn(name, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") != 12) {
        return false;
    }
    if (kind == 0) {
        return strcasecmp(name + 12, ".jpg") == 0;
    }
    if (name[12] != '-') {
        return false;
    }
    const char *number = name + 13;
    const char *end = skip_digits(number);
    if (kind == 2 && end != number && *end == '-') {
        number = end + 1;
        end = skip_digits(number);
    } else if (kind == 2) {
        return false;
    }
    return end != number && strcasecmp(end, kind == 1 ? ".pb" : ".mjc") == 0;
}

static int inspect_cache(unsigned clear_mask, uint64_t bytes[3], char *oldest)
{
    int ret = 0;
    uint32_t oldest_used = UINT32_MAX;
    time_t oldest_time = 0;
    for (size_t i = 0; i < 3; i++) {
        DIR *dir = opendir(directories[i]);
        if (dir == NULL) {
            ret = -EIO;
            continue;
        }
        struct dirent *de;
        while ((de = readdir(dir)) != NULL) {
            if (de->d_type != DT_REG || !valid_entry(i, de->d_name)) {
                continue;
            }
            char path[sizeof(PREFIX) + CACHE_NAME];
            snprintf(path, sizeof(path), "%s/%s", directories[i], de->d_name);
            const char *key = path + sizeof(PREFIX) - 1;
            struct access *entry = find(key);
            bool pinned = entry != NULL && entry->pins;
            if (clear_mask & (1U << i)) {
                if (!pinned && s_reserved == 0 && unlink(path) == 0) {
                    if (entry != NULL) {
                        memset(entry, 0, sizeof(*entry));
                    }
                    continue;
                }
                ret = pinned || s_reserved ? -EBUSY : -EIO;
            }
            if (!de->d_stat_valid || de->d_size < 0) {
                ret = -EIO;
                continue;
            }
            bytes[i] += (uint64_t)de->d_size;
            uint32_t used = entry != NULL ? entry->used : 0;
            if (oldest != NULL && !pinned && de->d_size > 0 &&
                (oldest[0] == '\0' || used < oldest_used ||
                 (used == oldest_used && de->d_mtime < oldest_time))) {
                strcpy(oldest, key);
                oldest_used = used;
                oldest_time = de->d_mtime;
            }
        }
        closedir(dir);
    }
    return ret;
}

int bili_cache_usage(unsigned clear_mask, uint32_t kib[3])
{
    int ret = bili_sd_mount();
    if (ret != 0 || bili_cache_directory() != 0) {
        return ret != 0 ? ret : -EIO;
    }
    uint64_t bytes[3] = {0};
    rtos_lock_mutex(&s_lock);
    ret = inspect_cache(clear_mask, bytes, NULL);
    rtos_unlock_mutex(&s_lock);
    for (size_t i = 0; i < 3; i++) {
        kib[i] = (bytes[i] + 1023U) >> 10;
    }
    return ret;
}

int bili_cache_reserve(size_t bytes)
{
    if (bili_cache_directory() != 0) {
        return -ENOSPC;
    }
    rtos_lock_mutex(&s_lock);
    int ret = -ENOSPC;
    if (bytes <= s_limit && s_reserved <= s_limit - bytes) {
        for (;;) {
            uint64_t used[3] = {0};
            char oldest[CACHE_NAME] = {0};
            if (inspect_cache(0, used, oldest) != 0) {
                break;
            }
            if (used[0] + used[1] + used[2] + s_reserved + bytes <= s_limit) {
                s_reserved += bytes;
                ret = 0;
                break;
            }
            if (oldest[0] == '\0') {
                break;
            }
            char path[sizeof(PREFIX) + CACHE_NAME];
            snprintf(path, sizeof(path), PREFIX "%s", oldest);
            if (unlink(path) != 0) {
                break;
            }
            struct access *entry = find(oldest);
            if (entry != NULL) {
                memset(entry, 0, sizeof(*entry));
            }
            BK_LOGI("bili_cache", "Evicted %s\r\n", oldest);
        }
    }
    rtos_unlock_mutex(&s_lock);
    return ret;
}

void bili_cache_release(size_t bytes)
{
    if (bytes != 0) {
        rtos_lock_mutex(&s_lock);
        s_reserved -= bytes;
        rtos_unlock_mutex(&s_lock);
    }
}

bool bili_cache_publish(const char *temp, const char *path, size_t reserved)
{
    const char *name = entry_name(path);
    rtos_lock_mutex(&s_lock);
    struct access *entry = name != NULL ? find(name) : NULL;
    bool ok = false;
    if (name != NULL && (entry == NULL || !entry->pins)) {
        (void)unlink(path);
        ok = rename(temp, path) == 0;
        if (ok) {
            touch(name);
        }
    }
    s_reserved -= reserved;
    rtos_unlock_mutex(&s_lock);
    return ok;
}
