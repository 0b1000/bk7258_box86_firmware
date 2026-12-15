/* SPDX-License-Identifier: Apache-2.0 */
#include "bili_settings_store.h"
#include "bili_sd.h"
#include "bilibili/api/md5.h"

#include <bk_posix.h>
#include <errno.h>
#include <mbedtls/platform_util.h>
#include <stdio.h>
#include <string.h>

#define SETTINGS_DIR BILI_DATA_DIR "/configs"
#define SETTINGS_FILE SETTINGS_DIR "/settings.cfg"
#define SETTINGS_TEMP SETTINGS_DIR "/settings.tmp"
#define SETTINGS_BACKUP SETTINGS_DIR "/settings.bak"

struct settings_record {
    char magic[4];
    struct bili_settings values;
    char checksum[33];
};

bool bili_settings_valid_server(const char *url)
{
    size_t len = strnlen(url, BILI_SERVER_URL_MAX);
    if (len == 0) {
        return true;
    }
    if (len >= BILI_SERVER_URL_MAX || len <= 7 || strncmp(url, "http://", 7) != 0) {
        return false;
    }
    const char *host = url + 7;
    const char *path = strchr(host, '/');
    if (path == host || *host == ':' || (path != NULL && strcmp(path, "/bilibili") != 0)) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)host; *p != 0; ++p) {
        if (*p <= ' ' || *p >= 127 || *p == '@' || *p == '?' || *p == '#') {
            return false;
        }
    }
    return true;
}

bool bili_settings_valid_token(const char *token)
{
    size_t len = strnlen(token, BILI_SERVER_TOKEN_MAX + 1);
    if (len > BILI_SERVER_TOKEN_MAX) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        char c = token[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
              (c >= 'A' && c <= 'Z') || c == '-' || c == '_' || c == '.')) {
            return false;
        }
    }
    return true;
}

static bool valid_wifi(const struct bili_wifi_credentials *wifi)
{
    size_t psk = strnlen(wifi->psk, sizeof(wifi->psk));
    return memchr(wifi->ssid, '\0', sizeof(wifi->ssid)) != NULL &&
           psk < sizeof(wifi->psk) && (psk == 0 || psk >= 8);
}

static bool valid_settings(const struct bili_settings *values)
{
    if (!valid_wifi(&values->wifi) || !bili_settings_valid_server(values->server) ||
        !bili_settings_valid_token(values->server_token) ||
        values->brightness < 10 || values->brightness > 100 || values->volume > 100 ||
        values->danmaku_opacity > 100 || values->danmaku_density < 25 || values->danmaku_density > 100 ||
        ((unsigned)values->cache_mib_le[0] | ((unsigned)values->cache_mib_le[1] << 8)) > 512) {
        return false;
    }
    for (size_t i = 0; i < BILI_HISTORY_MAX; i++) {
        if (!valid_wifi(&values->wifi_history[i]) || !bili_settings_valid_server(values->server_history[i]) ||
            !bili_settings_valid_token(values->server_tokens[i])) {
            return false;
        }
    }
    return true;
}

static int read_settings(const char *path, struct bili_settings *out)
{
    struct settings_record record;
    char checksum[33], extra;
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -ENOENT;
    }
    ssize_t n = read(fd, &record, sizeof(record));
    ssize_t tail = n > 0 ? read(fd, &extra, 1) : -1;
    int closed = close(fd);
    size_t values_len = 0;
    const size_t old_size = offsetof(struct bili_settings, wifi_history);
    const size_t history_size = offsetof(struct bili_settings, server_token);
    const size_t token_size = offsetof(struct bili_settings, danmaku_density);
    const size_t density_size = offsetof(struct bili_settings, cache_mib_le);
    const size_t cache_size = offsetof(struct bili_settings, danmaku_opacity);
    if (tail == 0 && closed == 0) {
        if (n == sizeof(record) && memcmp(record.magic, "BSC6", 4) == 0) {
            values_len = sizeof(record.values);
        } else if (n == sizeof(record.magic) + cache_size + sizeof(checksum) &&
                   memcmp(record.magic, "BSC5", 4) == 0) {
            values_len = cache_size;
        } else if (n == sizeof(record.magic) + density_size + sizeof(checksum) &&
                   memcmp(record.magic, "BSC4", 4) == 0) {
            values_len = density_size;
        } else if (n == sizeof(record.magic) + token_size + sizeof(checksum) &&
                   memcmp(record.magic, "BSC3", 4) == 0) {
            values_len = token_size;
        } else if (n == sizeof(record.magic) + history_size + sizeof(checksum) &&
                   memcmp(record.magic, "BSC2", 4) == 0) {
            values_len = history_size;
        } else if (n == sizeof(record.magic) + old_size + sizeof(checksum) &&
                   memcmp(record.magic, "BSC1", 4) == 0) {
            values_len = old_size;
        }
    }
    int ret = -EINVAL;
    if (values_len != 0) {
        size_t prefix = sizeof(record.magic) + values_len;
        md5_hex(&record, prefix, checksum);
        if (memcmp(checksum, (const char *)&record + prefix, sizeof(checksum)) == 0) {
            memset((char *)&record.values + values_len, 0, sizeof(record.values) - values_len);
            if (values_len <= token_size) {
                record.values.danmaku_density = 100;
            }
            if (values_len <= cache_size) {
                record.values.danmaku_opacity = 100;
            }
            if (valid_settings(&record.values)) {
                *out = record.values;
                ret = 0;
            }
        }
    }
    mbedtls_platform_zeroize(&record, sizeof(record));
    return ret;
}

int bili_settings_load(struct bili_settings *settings)
{
    int ret = bili_sd_mount();
    if (ret != 0) {
        return ret;
    }
    ret = read_settings(SETTINGS_FILE, settings);
    return ret == 0 ? 0 : read_settings(SETTINGS_BACKUP, settings);
}

int bili_settings_save(const struct bili_settings *settings)
{
    int ret = bili_sd_mount();
    if (ret != 0) {
        return ret;
    }
    (void)mkdir(BILI_DATA_DIR, 0777);
    (void)mkdir(SETTINGS_DIR, 0777);
    struct settings_record record = {.magic = "BSC6", .values = *settings};
    md5_hex(&record, offsetof(struct settings_record, checksum), record.checksum);
    int fd = open(SETTINGS_TEMP, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd >= 0) {
        bool written = write(fd, &record, sizeof(record)) == sizeof(record) && fsync(fd) == 0;
        int closed = close(fd);
        ret = written && closed == 0 ? 0 : -EIO;
    } else {
        ret = -EIO;
    }
    mbedtls_platform_zeroize(&record, sizeof(record));
    if (ret != 0) {
        return ret;
    }

    struct stat st;
    if (stat(SETTINGS_FILE, &st) == 0) {
        (void)unlink(SETTINGS_BACKUP);
        if (rename(SETTINGS_FILE, SETTINGS_BACKUP) != 0) {
            return -EIO;
        }
    }
    if (rename(SETTINGS_TEMP, SETTINGS_FILE) != 0) {
        return -EIO;
    }
    (void)unlink(SETTINGS_BACKUP);
    return 0;
}
