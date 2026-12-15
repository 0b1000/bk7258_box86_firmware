/*
 * Copyright (c) 2026 Yuzuki Tsuru
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef BILI_HTTP_PARSE_H_
#define BILI_HTTP_PARSE_H_

#include <stddef.h>
#include <stdint.h>

#define BILI_HTTP_HEADER_MAX 4096

typedef int (*bili_http_parse_body_fn)(void *ctx, const uint8_t *data, size_t len);

enum bili_http_parse_state {
	BILI_HP_HEADER,
	BILI_HP_BODY_LENGTH,
	BILI_HP_BODY_CLOSE,
	BILI_HP_CHUNK_SIZE,
	BILI_HP_CHUNK_EXT,
	BILI_HP_CHUNK_DATA,
	BILI_HP_CHUNK_CR,
	BILI_HP_TRAILER,
	BILI_HP_DONE,
};

struct bili_http_parser {
	enum bili_http_parse_state state;
	int status;
	int64_t content_length; /* -1 when no Content-Length was supplied */
	uint64_t remaining;
	uint16_t hdr_len;
	uint16_t line_len;
	uint8_t line_cr;
	char hdr[BILI_HTTP_HEADER_MAX];
};

void bili_http_parser_init(struct bili_http_parser *parser);
int bili_http_parser_feed(struct bili_http_parser *parser, const uint8_t *data, size_t len,
			  bili_http_parse_body_fn body_fn, void *body_ctx);
int bili_http_parser_eof(const struct bili_http_parser *parser);

#endif
