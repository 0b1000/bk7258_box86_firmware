/*
 * Copyright (c) 2026 Yuzuki Tsuru
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Adapted from YuzukiHD/zephyr-components/bilibili-tv/src/net/http_parse.c.
 */

#include "bili_http_parse.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

void bili_http_parser_init(struct bili_http_parser *p)
{
	memset(p, 0, sizeof(*p));
	p->state = BILI_HP_HEADER;
	p->content_length = -1;
}

static int parse_decimal(const char *start, const char *end, int64_t *out)
{
	uint64_t value = 0;
	const char *s;

	while (start < end && (*start == ' ' || *start == '\t')) {
		start++;
	}
	while (end > start && (end[-1] == ' ' || end[-1] == '\t')) {
		end--;
	}
	if (start == end) {
		return -EBADMSG;
	}
	for (s = start; s < end; s++) {
		unsigned int digit;
		if (*s < '0' || *s > '9') {
			return -EBADMSG;
		}
		digit = (unsigned int)(*s - '0');
		if (value > ((uint64_t)INT64_MAX - digit) / 10) {
			return -EBADMSG;
		}
		value = value * 10 + digit;
	}
	*out = (int64_t)value;
	return 0;
}

static int parse_chunked(const char *start, const char *end)
{
	while (start < end && (*start == ' ' || *start == '\t')) {
		start++;
	}
	while (end > start && (end[-1] == ' ' || end[-1] == '\t')) {
		end--;
	}
	return (size_t)(end - start) == 7 && strncasecmp(start, "chunked", 7) == 0;
}

static int headers_done(struct bili_http_parser *p)
{
	char *line, *end, *colon;
	int have_length = 0, have_transfer_encoding = 0;
	int64_t content_length = -1;
	int chunked = 0;

	line = p->hdr;
	end = strstr(line, "\r\n");
	if (end == NULL || (size_t)(end - line) < 12 ||
	    (strncmp(line, "HTTP/1.0 ", 9) != 0 && strncmp(line, "HTTP/1.1 ", 9) != 0) ||
	    !isdigit((unsigned char)line[9]) || !isdigit((unsigned char)line[10]) ||
	    !isdigit((unsigned char)line[11]) || (line[12] != ' ' && line[12] != '\r')) {
		return -EBADMSG;
	}
	p->status = (line[9] - '0') * 100 + (line[10] - '0') * 10 + (line[11] - '0');
	line = end + 2;
	while (line < p->hdr + p->hdr_len - 2 && *line != '\r') {
		end = strstr(line, "\r\n");
		if (end == NULL || end == line || (colon = memchr(line, ':', (size_t)(end - line))) == NULL || colon == line) {
			return -EBADMSG;
		}
		/* Field names are tokens; reject whitespace and control bytes before the colon. */
		for (char *name = line; name < colon; name++) {
			unsigned char c = (unsigned char)*name;
			if (!(isalnum(c) || strchr("!#$%&'*+-.^_`|~", c) != NULL)) {
				return -EBADMSG;
			}
		}
		if ((size_t)(colon - line) == 14 && strncasecmp(line, "Content-Length", 14) == 0) {
			int64_t parsed;
			int ret = parse_decimal(colon + 1, end, &parsed);
			if (ret < 0 || (have_length && parsed != content_length)) {
				return -EBADMSG;
			}
			have_length = 1;
			content_length = parsed;
		} else if ((size_t)(colon - line) == 17 && strncasecmp(line, "Transfer-Encoding", 17) == 0) {
			if (have_transfer_encoding || !parse_chunked(colon + 1, end)) {
				return -EBADMSG;
			}
			have_transfer_encoding = 1;
			chunked = 1;
		}
		line = end + 2;
	}
	if (chunked && have_length) {
		return -EBADMSG;
	}
	p->content_length = content_length;
	/* Informational responses have no message body; await the final response. */
	if (p->status >= 100 && p->status < 200) {
		if (p->status == 101) {
			return -EPROTO;
		}
		p->hdr_len = 0;
		p->hdr[0] = '\0';
		p->content_length = -1;
		p->state = BILI_HP_HEADER;
		return 1;
	}
	if (p->status == 204 || p->status == 304) {
		p->state = BILI_HP_DONE;
	} else if (chunked) {
		p->state = BILI_HP_CHUNK_SIZE;
		p->remaining = 0;
		p->line_len = 0;
	} else if (content_length >= 0) {
		p->remaining = (uint64_t)content_length;
		p->state = p->remaining == 0 ? BILI_HP_DONE : BILI_HP_BODY_LENGTH;
	} else {
		p->state = BILI_HP_BODY_CLOSE;
	}
	return 0;
}

int bili_http_parser_feed(struct bili_http_parser *p, const uint8_t *data, size_t len,
			  bili_http_parse_body_fn body_fn, void *body_ctx)
{
	while (len > 0 && p->state != BILI_HP_DONE) {
		int ret;
		switch (p->state) {
		case BILI_HP_HEADER:
			if ((size_t)p->hdr_len + 1 >= sizeof(p->hdr)) {
				return -EMSGSIZE;
			}
			p->hdr[p->hdr_len++] = (char)*data++;
			len--;
			p->hdr[p->hdr_len] = '\0';
			if (p->hdr_len >= 4 && memcmp(p->hdr + p->hdr_len - 4, "\r\n\r\n", 4) == 0) {
				ret = headers_done(p);
				if (ret < 0) {
					return ret;
				}
			}
			break;

		case BILI_HP_BODY_LENGTH:
		case BILI_HP_CHUNK_DATA: {
			size_t take = len < p->remaining ? len : (size_t)p->remaining;
			ret = body_fn(body_ctx, data, take);
			if (ret != 0) {
				return ret;
			}
			data += take;
			len -= take;
			p->remaining -= take;
			if (p->remaining == 0) {
				p->state = p->state == BILI_HP_BODY_LENGTH ? BILI_HP_DONE : BILI_HP_CHUNK_CR;
				p->line_len = 0;
				p->line_cr = 0;
			}
			break;
		}

		case BILI_HP_BODY_CLOSE:
			return body_fn(body_ctx, data, len);

		case BILI_HP_CHUNK_SIZE: {
			unsigned char c = *data++;
			len--;
			if (++p->line_len > 64) {
				return -EMSGSIZE;
			}
			if (p->line_cr) {
				if (c != '\n') {
					return -EBADMSG;
				}
				p->line_cr = 0;
				if (p->line_len <= 2) {
					return -EBADMSG;
				}
				p->state = p->remaining == 0 ? BILI_HP_TRAILER : BILI_HP_CHUNK_DATA;
				p->line_len = 0;
			} else if (c == '\r') {
				p->line_cr = 1;
			} else if (c == '\n') {
				return -EBADMSG;
			} else if (isxdigit(c)) {
				unsigned int digit = (unsigned int)(isdigit(c) ? c - '0' : (c | 0x20) - 'a' + 10);
				if (p->remaining > (UINT64_MAX - digit) / 16) {
					return -EBADMSG;
				}
				p->remaining = p->remaining * 16 + digit;
			} else if (c == ';' && p->line_len > 1) {
				p->state = BILI_HP_CHUNK_EXT;
			} else {
				return -EBADMSG;
			}
			break;
		}

		case BILI_HP_CHUNK_EXT: {
			unsigned char c = *data++;
			len--;
			if (++p->line_len > 1024) {
				return -EBADMSG;
			}
			if (p->line_cr) {
				if (c != '\n') {
					return -EBADMSG;
				}
				p->line_cr = 0;
				p->state = p->remaining == 0 ? BILI_HP_TRAILER : BILI_HP_CHUNK_DATA;
				p->line_len = 0;
			} else if (c == '\r') {
				p->line_cr = 1;
			} else if (c == '\n' || c < 0x20 || c == 0x7f) {
				return -EBADMSG;
			}
			break;
		}

		case BILI_HP_CHUNK_CR: {
			unsigned char c = *data++;
			len--;
			if (p->line_cr && c == '\n') {
				p->line_cr = 0;
				p->state = BILI_HP_CHUNK_SIZE;
				p->line_len = 0;
				p->remaining = 0;
			} else if (!p->line_cr && c == '\r') {
				p->line_cr = 1;
			} else {
				return -EBADMSG;
			}
			break;
		}

		case BILI_HP_TRAILER: {
			unsigned char c = *data++;
			len--;
			if (++p->line_len > 1024) {
				return -EMSGSIZE;
			}
			if (p->line_cr) {
				if (c != '\n') {
					return -EBADMSG;
				}
				p->line_cr = 0;
				if (p->line_len <= 2) {
					p->state = BILI_HP_DONE;
				}
				p->line_len = 0;
			} else if (c == '\r') {
				p->line_cr = 1;
			} else if (c == '\n' || c < 0x20 || c == 0x7f) {
				return -EBADMSG;
			}
			break;
		}

		default:
			return -EINVAL;
		}
	}
	return p->state == BILI_HP_DONE ? 1 : 0;
}

int bili_http_parser_eof(const struct bili_http_parser *p)
{
	return p->state == BILI_HP_BODY_CLOSE || p->state == BILI_HP_DONE ? 1 : -ECONNRESET;
}
