/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BILI_HTTP_BK_H_
#define BILI_HTTP_BK_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct bili_http_bk_opts {
	/* Additional HTTP header lines, each terminated by CRLF. Protected fields are rejected. */
	const char *headers;
	/* -1 disables Range; otherwise requests bytes=<range_start>-. */
	int64_t range_start;
	/* 0 selects the 15 second default. Applies to connect, TLS and socket I/O. */
	int timeout_ms;
	/* Limit time between reads instead of the total response time. */
	bool idle_timeout;
	/* Optional polling hook for cancelling socket waits. */
	bool (*cancelled)(void *ctx);
	void *cancel_ctx;
	/* HTTPS is rejected unless verification is enabled and ca_pem is provided. A valid RTC is required. */
	bool verify_tls;
	const char *ca_pem;
};

struct bili_http_bk_result {
	int status;
	int64_t content_length; /* -1 if absent or the response is chunked */
};

/* Body chunks are transient and must be consumed/copied before callback return. A nonzero
 * callback result stops the request and is returned unchanged. The function returns 0 after a
 * complete response, otherwise a negative errno value. HTTP status codes are reported in result;
 * non-2xx status alone is not a transport error. Only direct HTTP(S) connections are supported.
 */
typedef int (*bili_http_bk_body_fn)(void *ctx, const uint8_t *data, size_t len);

int bili_http_bk_get(const char *url, const struct bili_http_bk_opts *opts,
		     bili_http_bk_body_fn body_fn, void *body_ctx,
		     struct bili_http_bk_result *result);

/* Send a nonempty, NUL-terminated text/plain request body. */
int bili_http_bk_post_text(const char *url, const struct bili_http_bk_opts *opts,
			   const char *text, bili_http_bk_body_fn body_fn, void *body_ctx,
			   struct bili_http_bk_result *result);

int bili_http_bk_discover_servers(char *urls, size_t stride, size_t max);

#endif
