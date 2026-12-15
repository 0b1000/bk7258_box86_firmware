/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BILI_SETTINGS_STORE_H
#define BILI_SETTINGS_STORE_H

#include "bilibili/platform/net/bili_wifi_bk.h"

#define BILI_SERVER_URL_MAX 192
#define BILI_HISTORY_MAX 5
#define BILI_SERVER_TOKEN_MAX 64
#define BILI_SERVER_SCAN_MAX 4

struct bili_settings {
    struct bili_wifi_credentials wifi;
    char server[BILI_SERVER_URL_MAX];
    uint8_t brightness;
    uint8_t volume;
    struct bili_wifi_credentials wifi_history[BILI_HISTORY_MAX];
    char server_history[BILI_HISTORY_MAX][BILI_SERVER_URL_MAX];
    char server_token[BILI_SERVER_TOKEN_MAX + 1];
    char server_tokens[BILI_HISTORY_MAX][BILI_SERVER_TOKEN_MAX + 1];
    uint8_t danmaku_density;
    uint8_t cache_mib_le[2];
    uint8_t danmaku_opacity;
};

bool bili_settings_valid_token(const char *token);
bool bili_settings_valid_server(const char *url);
int bili_settings_load(struct bili_settings *settings);
int bili_settings_save(const struct bili_settings *settings);

#endif
