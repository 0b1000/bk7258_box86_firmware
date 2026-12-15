/*
 * Copyright (c) 2026 Yuzuki Tsuru
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef BILI_API_BK_H_
#define BILI_API_BK_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bili_parse.h"
#include "../platform/net/bili_http_bk.h"

#define BILI_API_BK_JSON_MAX_BYTES (128U * 1024U)
#define BILI_API_BK_COOKIE_MAX     512U
#define BILI_API_BK_HEADERS_MAX    512U

typedef int64_t (*bili_api_bk_time_fn)(void *ctx);

struct bili_api_bk_config {
	/* CA PEM and other pointer fields in http must outlive the client. */
	struct bili_http_bk_opts http;
	/* Optional raw Cookie value, e.g. "DedeUserID=...; SESSDATA=...". */
	const char *cookie;
	/* Required epoch-seconds source for WBI timestamps. */
	bili_api_bk_time_fn time_now;
	void *time_ctx;
	/* 0 selects BILI_API_BK_JSON_MAX_BYTES; larger values are rejected. */
	size_t response_limit;
	/* Keep the returned CDN URL on HTTPS by default; set true to request HTTP. */
	bool allow_plain_cdn;
};

/* One client is intended for one serialized API worker; its WBI key and cookies are mutable. */
struct bili_api_bk {
	struct bili_http_bk_opts http;
	bili_api_bk_time_fn time_now;
	void *time_ctx;
	char extra_headers[BILI_API_BK_HEADERS_MAX];
	char user_cookie[BILI_API_BK_COOKIE_MAX];
	char buvid_cookie[200];
	char wbi_key[33];
	size_t response_limit;
	int last_server_code;
	bool prefer_https_cdn;
	bool initialized;
};

/* Requires verified TLS and a CA PEM because the API base URL is HTTPS. */
int bili_api_bk_init(struct bili_api_bk *api, const struct bili_api_bk_config *config);
int bili_api_bk_set_cookie(struct bili_api_bk *api, const char *cookie);

/* Blocking calls; invoke from a network worker, never from an LVGL callback. */
int bili_api_bk_feed(struct bili_api_bk *api, int page, struct bili_video *out, int max);
int bili_api_bk_popular(struct bili_api_bk *api, int page, struct bili_video *out, int max);
int bili_api_bk_search(struct bili_api_bk *api, const char *keyword, int page,
		       struct bili_video *out, int max, int *pages);
int bili_api_bk_hot_words(struct bili_api_bk *api,
			  char words[][BILI_HOT_WORD_LEN], int max);
int bili_api_bk_view_title(struct bili_api_bk *api, const char *bvid, char *title, size_t size,
			   uint64_t *cid);
int bili_api_bk_view_cid(struct bili_api_bk *api, const char *bvid, uint64_t *cid);
int bili_api_bk_stream(struct bili_api_bk *api, const struct bili_video *video,
		       struct bili_stream *out);

/* Last Bilibili envelope code returned by a failed API call, -EBADMSG for a malformed envelope,
 * or 0 when the last request completed successfully. */
int bili_api_bk_last_server_code(const struct bili_api_bk *api);

#endif /* BILI_API_BK_H_ */
