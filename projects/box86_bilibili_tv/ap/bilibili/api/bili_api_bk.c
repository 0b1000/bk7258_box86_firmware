/*
 * Copyright (c) 2026 Yuzuki Tsuru
 * SPDX-License-Identifier: Apache-2.0
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bili_api_bk.h"
#include "json.h"
#include "wbi.h"

#define BILI_API_BASE          "https://api.bilibili.com"
#define BILI_API_QN_360P       16
#define BILI_API_CODE_RISK     (-412)
#define BILI_API_CODE_SIGN_1   (-403)
#define BILI_API_CODE_SIGN_2   (-352)
#define BILI_API_URL_MAX       1024U
#define BILI_API_QUERY_MAX     640U
#define BILI_API_COOKIE_HEADER_MAX (BILI_API_BK_HEADERS_MAX + BILI_API_BK_COOKIE_MAX + 64U)

struct response_buffer {
	char *data;
	size_t used;
	size_t limit;
};

static int copy_string(char *dst, size_t size, const char *src)
{
	size_t n;

	if (dst == NULL || size == 0) {
		return -EINVAL;
	}
	if (src == NULL) {
		dst[0] = '\0';
		return 0;
	}
	n = strlen(src);
	if (n >= size) {
		return -ENOSPC;
	}
	memcpy(dst, src, n + 1);
	return 0;
}

static int append_text(char *dst, size_t size, size_t *used, const char *text)
{
	size_t n = strlen(text);

	if (n >= size - *used) {
		return -ENOSPC;
	}
	memcpy(dst + *used, text, n);
	*used += n;
	dst[*used] = '\0';
	return 0;
}

static bool contains_line_break(const char *s)
{
	return s != NULL && (strchr(s, '\r') != NULL || strchr(s, '\n') != NULL);
}

int bili_api_bk_set_cookie(struct bili_api_bk *api, const char *cookie)
{
	if (api == NULL || !api->initialized) {
		return -EINVAL;
	}
	if (contains_line_break(cookie)) {
		return -EINVAL;
	}
	return copy_string(api->user_cookie, sizeof(api->user_cookie), cookie);
}

int bili_api_bk_init(struct bili_api_bk *api, const struct bili_api_bk_config *config)
{
	int ret;

	if (api == NULL || config == NULL || config->time_now == NULL ||
	    !config->http.verify_tls || config->http.ca_pem == NULL) {
		return -EINVAL;
	}
	if (contains_line_break(config->cookie)) {
		return -EINVAL;
	}
	if (config->http.headers != NULL && config->http.headers[0] != '\0') {
		size_t n = strlen(config->http.headers);

		if (n < 2 || config->http.headers[n - 2] != '\r' || config->http.headers[n - 1] != '\n') {
			return -EINVAL;
		}
	}

	memset(api, 0, sizeof(*api));
	api->http = config->http;
	api->http.range_start = -1;
	api->http.headers = NULL;
	api->time_now = config->time_now;
	api->time_ctx = config->time_ctx;
	api->response_limit = config->response_limit != 0 ? config->response_limit :
			      BILI_API_BK_JSON_MAX_BYTES;
	if (api->response_limit == 0 || api->response_limit > BILI_API_BK_JSON_MAX_BYTES) {
		memset(api, 0, sizeof(*api));
		return -EINVAL;
	}
	api->prefer_https_cdn = !config->allow_plain_cdn;
	ret = copy_string(api->extra_headers, sizeof(api->extra_headers), config->http.headers);
	if (ret != 0) {
		memset(api, 0, sizeof(*api));
		return ret;
	}
	api->initialized = true;
	ret = bili_api_bk_set_cookie(api, config->cookie);
	if (ret != 0) {
		memset(api, 0, sizeof(*api));
		return ret;
	}
	return 0;
}

static int request_headers(const struct bili_api_bk *api, char *out, size_t size)
{
	size_t used = 0;
	int ret;

	if (size == 0) {
		return -EINVAL;
	}
	out[0] = '\0';
	if (api->extra_headers[0] != '\0') {
		ret = append_text(out, size, &used, api->extra_headers);
		if (ret != 0) {
			return ret;
		}
	}
	if (api->buvid_cookie[0] != '\0' || api->user_cookie[0] != '\0') {
		ret = append_text(out, size, &used, "Cookie: ");
		if (ret == 0 && api->buvid_cookie[0] != '\0') {
			ret = append_text(out, size, &used, api->buvid_cookie);
		}
		if (ret == 0 && api->buvid_cookie[0] != '\0' && api->user_cookie[0] != '\0') {
			ret = append_text(out, size, &used, "; ");
		}
		if (ret == 0 && api->user_cookie[0] != '\0') {
			ret = append_text(out, size, &used, api->user_cookie);
		}
		if (ret == 0) {
			ret = append_text(out, size, &used, "\r\n");
		}
		if (ret != 0) {
			return ret;
		}
	}
	return 0;
}

static int collect_body(void *ctx, const uint8_t *data, size_t len)
{
	struct response_buffer *b = ctx;

	if (data == NULL && len != 0) {
		return -EINVAL;
	}
	if (len > b->limit - b->used) {
		return -EMSGSIZE;
	}
	if (len == 0) {
		return 0;
	}
	memcpy(b->data + b->used, data, len);
	b->used += len;
	return 0;
}

/* The body callback only sees transient chunks; JSON is retained up to the configured hard cap. */
static int fetch_json(struct bili_api_bk *api, const char *url, char **out)
{
	char headers[BILI_API_COOKIE_HEADER_MAX];
	struct bili_http_bk_opts opts;
	struct bili_http_bk_result result = {0};
	struct response_buffer body = {0};
	int ret;

	*out = NULL;
	ret = request_headers(api, headers, sizeof(headers));
	if (ret != 0) {
		return ret;
	}
	body.data = malloc(api->response_limit + 1);
	if (body.data == NULL) {
		return -ENOMEM;
	}
	body.limit = api->response_limit;
	opts = api->http;
	opts.range_start = -1;
	opts.headers = headers[0] != '\0' ? headers : NULL;
	ret = bili_http_bk_get(url, &opts, collect_body, &body, &result);
	if (ret != 0) {
		ret = ret < 0 ? ret : -EIO;
		goto fail;
	}
	if (result.status < 200 || result.status >= 300) {
		ret = -EIO;
		goto fail;
	}
	if (result.content_length > (int64_t)api->response_limit) {
		ret = -EMSGSIZE;
		goto fail;
	}
	body.data[body.used] = '\0';
	*out = body.data;
	return 0;

fail:
	free(body.data);
	return ret;
}

static int load_wbi_key(struct bili_api_bk *api)
{
	char *answer = NULL;
	int ret;

	ret = fetch_json(api, BILI_API_BASE "/x/web-interface/nav", &answer);
	if (ret == 0) {
		ret = bili_parse_nav(answer, api->wbi_key);
	}
	free(answer);
	return ret;
}

static int load_buvid_cookie(struct bili_api_bk *api)
{
	char *answer = NULL;
	char b3[80], b4[96];
	int ret;

	ret = fetch_json(api, BILI_API_BASE "/x/frontend/finger/spi", &answer);
	if (ret != 0) {
		return ret;
	}
	if (js_str(js_path(answer, "data.b_3"), b3, sizeof(b3)) <= 0 ||
	    js_str(js_path(answer, "data.b_4"), b4, sizeof(b4)) <= 0 ||
	    contains_line_break(b3) || contains_line_break(b4)) {
		free(answer);
		return -EBADMSG;
	}
	ret = snprintf(api->buvid_cookie, sizeof(api->buvid_cookie), "buvid3=%s; buvid4=%s", b3, b4);
	free(answer);
	return ret < 0 || (size_t)ret >= sizeof(api->buvid_cookie) ? -ENOSPC : 0;
}

static int api_call(struct bili_api_bk *api, const char *path,
		    const char *const *params, int count, char **answer_out)
{
	bool refreshed_key = false;
	bool loaded_cookie = false;
	int ret;

	*answer_out = NULL;
	api->last_server_code = 0;
	for (int attempt = 0; attempt < 3; attempt++) {
		char query[BILI_API_QUERY_MAX], url[BILI_API_URL_MAX];
		char *answer = NULL;
		int64_t now;
		int code;

		if (api->wbi_key[0] == '\0') {
			ret = load_wbi_key(api);
			if (ret != 0) {
				return ret;
			}
		}
		now = api->time_now(api->time_ctx);
		if (now <= 0) {
			return -EINVAL;
		}
		ret = wbi_query(params, count, api->wbi_key, now, query, sizeof(query));
		if (ret < 0) {
			return ret;
		}
		ret = snprintf(url, sizeof(url), BILI_API_BASE "%s?%s", path, query);
		if (ret < 0 || (size_t)ret >= sizeof(url)) {
			return -ENOSPC;
		}
		ret = fetch_json(api, url, &answer);
		if (ret != 0) {
			return ret;
		}
		code = bili_parse_code(answer);
		if (code == 0) {
			api->last_server_code = 0;
			*answer_out = answer;
			return 0;
		}
		free(answer);
		api->last_server_code = code;
		if (code == -EBADMSG) {
			return -EBADMSG;
		}
		if ((code == BILI_API_CODE_SIGN_1 || code == BILI_API_CODE_SIGN_2) && !refreshed_key) {
			refreshed_key = true;
			api->wbi_key[0] = '\0';
			continue;
		}
		if (code == BILI_API_CODE_RISK && !loaded_cookie) {
			loaded_cookie = true;
			ret = load_buvid_cookie(api);
			if (ret != 0) {
				return ret;
			}
			continue;
		}
		return -EACCES;
	}
	return -EACCES;
}

static int valid_page_result_args(const struct bili_api_bk *api, int page,
				  const struct bili_video *out, int max)
{
	if (api == NULL || !api->initialized || page < 1 || out == NULL || max < 1 || max > 30) {
		return -EINVAL;
	}
	return 0;
}

int bili_api_bk_feed(struct bili_api_bk *api, int page, struct bili_video *out, int max)
{
	char ps[16], idx[24];
	const char *params[] = {ps, "fresh_type=4", idx, "web_location=1430650"};
	char *answer = NULL;
	int ret;

	ret = valid_page_result_args(api, page, out, max);
	if (ret != 0) {
		return ret;
	}
	snprintf(ps, sizeof(ps), "ps=%d", max);
	snprintf(idx, sizeof(idx), "fresh_idx=%d", page);
	ret = api_call(api, "/x/web-interface/wbi/index/top/feed/rcmd", params,
		       (int)(sizeof(params) / sizeof(params[0])), &answer);
	if (ret != 0) {
		return ret;
	}
	ret = bili_parse_feed(answer, out, max);
	free(answer);
	return ret;
}

int bili_api_bk_popular(struct bili_api_bk *api, int page, struct bili_video *out, int max)
{
	char ps[16], pn[16];
	const char *params[] = {ps, pn};
	char *answer = NULL;
	int ret;

	ret = valid_page_result_args(api, page, out, max);
	if (ret != 0) {
		return ret;
	}
	snprintf(ps, sizeof(ps), "ps=%d", max);
	snprintf(pn, sizeof(pn), "pn=%d", page);
	ret = api_call(api, "/x/web-interface/popular", params,
		       (int)(sizeof(params) / sizeof(params[0])), &answer);
	if (ret != 0) {
		return ret;
	}
	ret = bili_parse_popular(answer, out, max);
	free(answer);
	return ret;
}

int bili_api_bk_search(struct bili_api_bk *api, const char *keyword, int page,
		       struct bili_video *out, int max, int *pages)
{
	char kw[128], pg[16];
	const char *params[] = {"search_type=video", kw, pg};
	char *answer = NULL;
	size_t n;
	int ret;

	ret = valid_page_result_args(api, page, out, max);
	if (ret != 0 || keyword == NULL || keyword[0] == '\0') {
		return -EINVAL;
	}
	n = strlen(keyword);
	if (n > sizeof(kw) - sizeof("keyword=") || contains_line_break(keyword)) {
		return -ENAMETOOLONG;
	}
	snprintf(kw, sizeof(kw), "keyword=%s", keyword);
	snprintf(pg, sizeof(pg), "page=%d", page);
	ret = api_call(api, "/x/web-interface/wbi/search/type", params,
		       (int)(sizeof(params) / sizeof(params[0])), &answer);
	if (ret != 0) {
		return ret;
	}
	ret = bili_parse_search(answer, out, max, pages);
	free(answer);
	return ret;
}

int bili_api_bk_hot_words(struct bili_api_bk *api,
			  char words[][BILI_HOT_WORD_LEN], int max)
{
	const char *params[] = {"limit=10"};
	char *answer = NULL;
	int ret;

	if (api == NULL || !api->initialized || words == NULL || max < 1) {
		return -EINVAL;
	}
	if (max > 10) {
		max = 10;
	}
	ret = api_call(api, "/x/web-interface/wbi/search/square", params, 1, &answer);
	if (ret != 0) {
		return ret;
	}
	ret = bili_parse_hot_words(answer, words, max);
	free(answer);
	return ret;
}

int bili_api_bk_view_cid(struct bili_api_bk *api, const char *bvid, uint64_t *cid)
{
	char b[32];
	const char *params[] = {b};
	char *answer = NULL;
	int n, ret;

	if (api == NULL || !api->initialized || bvid == NULL || cid == NULL || bvid[0] == '\0') {
		return -EINVAL;
	}
	n = snprintf(b, sizeof(b), "bvid=%s", bvid);
	if (n < 0 || (size_t)n >= sizeof(b)) {
		return -ENOSPC;
	}
	ret = api_call(api, "/x/player/pagelist", params, 1, &answer);
	if (ret != 0) {
		return ret;
	}
	ret = bili_parse_view_cid(answer, cid);
	free(answer);
	return ret;
}

int bili_api_bk_view_title(struct bili_api_bk *api, const char *bvid, char *title, size_t size,
			   uint64_t *cid)
{
	char param[18];
	const char *params[] = {param};
	char *answer = NULL;
	if (api == NULL || !api->initialized || bvid == NULL || strlen(bvid) != 12 ||
	    title == NULL || size == 0) {
		return -EINVAL;
	}
	snprintf(param, sizeof(param), "bvid=%s", bvid);
	int ret = api_call(api, "/x/web-interface/view", params, 1, &answer);
	if (ret == 0) {
		ret = bili_parse_view_title(answer, title, size);
		if (ret == 0 && cid != NULL) {
			bili_parse_view_cid(answer, cid);
		}
		free(answer);
	}
	return ret;
}

static int set_cdn_scheme(char *url, size_t size, bool https)
{
	if (!https && strncmp(url, "https://", 8) == 0) {
		memmove(url + 4, url + 5, strlen(url + 5) + 1);
	} else if (https && strncmp(url, "http://", 7) == 0 &&
		   strlen(url) + 2 > size) {
		return -ENOSPC;
	} else if (https && strncmp(url, "http://", 7) == 0) {
		memmove(url + 5, url + 4, strlen(url + 4) + 1);
		url[4] = 's';
	}
	return 0;
}

int bili_api_bk_stream(struct bili_api_bk *api, const struct bili_video *video,
		       struct bili_stream *out)
{
	char bvid[32], cid[32], qn[16];
	const char *params[] = {bvid, cid, qn, "fnval=0", "fnver=0", "fourk=0",
				"platform=html5", "high_quality=1"};
	uint64_t id;
	char *answer = NULL;
	int n, ret;

	if (api == NULL || !api->initialized || video == NULL || out == NULL || video->bvid[0] == '\0') {
		return -EINVAL;
	}
	id = video->cid;
	if (id == 0) {
		ret = bili_api_bk_view_cid(api, video->bvid, &id);
		if (ret != 0) {
			return ret;
		}
	}
	n = snprintf(bvid, sizeof(bvid), "bvid=%s", video->bvid);
	if (n < 0 || (size_t)n >= sizeof(bvid)) {
		return -ENOSPC;
	}
	n = snprintf(cid, sizeof(cid), "cid=%llu", (unsigned long long)id);
	if (n < 0 || (size_t)n >= sizeof(cid)) {
		return -ENOSPC;
	}
	snprintf(qn, sizeof(qn), "qn=%d", BILI_API_QN_360P);
	ret = api_call(api, "/x/player/wbi/playurl", params,
		       (int)(sizeof(params) / sizeof(params[0])), &answer);
	if (ret != 0) {
		return ret;
	}
	ret = bili_parse_playurl(answer, out);
	free(answer);
	if (ret == 0) {
		out->cid = id;
		ret = set_cdn_scheme(out->url, sizeof(out->url), api->prefer_https_cdn);
	}
	return ret;
}

int bili_api_bk_last_server_code(const struct bili_api_bk *api)
{
	return api != NULL ? api->last_server_code : 0;
}
