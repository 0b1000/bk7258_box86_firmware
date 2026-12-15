/* SPDX-License-Identifier: Apache-2.0 */
#include "bili_http_bk.h"

#include "bili_http_parse.h"

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include <components/log.h>
#include <lwip/sockets.h>
#include <lwip/inet.h>
#include <netdb.h>
#include <os/os.h>

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/debug.h"
#include "mbedtls/entropy.h"
#include "mbedtls/net_sockets.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

#ifndef ECANCELED
#define ECANCELED 140
#endif

#define BILI_HTTP_DEFAULT_TIMEOUT_MS 15000
#define BILI_HTTP_REQUEST_MAX 8192
#define BILI_HTTP_READ_SIZE 2048
#define BILI_HTTP_TAG "bili_tls"

struct bili_http_url {
	char host[256];
	char host_header[272];
	char service[6];
	char path[2048];
	int port;
	bool secure;
};

struct bili_http_io {
	const struct bili_http_bk_opts *opts;
	int fd;
	int timeout_ms;
	uint32_t started_ms;
	uint8_t first_tls_record_header[5];
	size_t first_tls_record_header_len;
	bool first_tls_record_header_logged;
};

struct bili_http_tls {
	mbedtls_entropy_context entropy;
	mbedtls_ctr_drbg_context ctr_drbg;
	mbedtls_x509_crt ca;
	mbedtls_ssl_config conf;
	mbedtls_ssl_context ssl;
};

struct bili_http_body_ctx {
	bili_http_bk_body_fn callback;
	void *callback_ctx;
};

static int remaining_timeout_ms(const struct bili_http_io *io)
{
	uint32_t elapsed = (uint32_t)(rtos_get_time() - io->started_ms);
	if (elapsed >= (uint32_t)io->timeout_ms) {
		return 0;
	}
	return io->timeout_ms - (int)elapsed;
}

static void log_first_tls_record_bytes(struct bili_http_io *io,
				      const unsigned char *data, size_t len)
{
	size_t needed;

	if (io->first_tls_record_header_logged) {
		return;
	}
	needed = sizeof(io->first_tls_record_header) - io->first_tls_record_header_len;
	if (len > needed) {
		len = needed;
	}
	memcpy(io->first_tls_record_header + io->first_tls_record_header_len, data, len);
	io->first_tls_record_header_len += len;
	if (io->first_tls_record_header_len == sizeof(io->first_tls_record_header)) {
		BK_LOGI(BILI_HTTP_TAG,
			"TLS first inbound record header: %02x %02x %02x %02x %02x\r\n",
			(unsigned int)io->first_tls_record_header[0],
			(unsigned int)io->first_tls_record_header[1],
			(unsigned int)io->first_tls_record_header[2],
			(unsigned int)io->first_tls_record_header[3],
			(unsigned int)io->first_tls_record_header[4]);
		io->first_tls_record_header_logged = true;
	}
}

static int wait_socket(struct bili_http_io *io, bool writing)
{
	bool cancellable = io->opts != NULL && io->opts->cancelled != NULL;
	for (;;) {
		if (cancellable && io->opts->cancelled(io->opts->cancel_ctx)) {
			return -ECANCELED;
		}
		int remaining = remaining_timeout_ms(io);
		if (remaining <= 0) {
			return -ETIMEDOUT;
		}
		int poll_ms = cancellable && remaining > 100 ? 100 : remaining;
		fd_set ready;
		FD_ZERO(&ready);
		FD_SET(io->fd, &ready);
		struct timeval timeout = {.tv_sec = poll_ms / 1000, .tv_usec = (poll_ms % 1000) * 1000};
		int ret = select(io->fd + 1, writing ? NULL : &ready, writing ? &ready : NULL,
				 NULL, &timeout);
		if (ret != 0) {
			return ret < 0 ? -errno : 0;
		}
		if (poll_ms == remaining) {
			return -ETIMEDOUT;
		}
	}
}

static int connect_socket(struct bili_http_io *io, const struct bili_http_url *url)
{
	struct addrinfo hints = {0};
	struct addrinfo *addresses = NULL, *addr;
	int ret, last_error = -EHOSTUNREACH;

	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_protocol = IPPROTO_TCP;
	ret = getaddrinfo(url->host, url->service, &hints, &addresses);
	if (ret != 0) {
		return -EHOSTUNREACH;
	}

	for (addr = addresses; addr != NULL; addr = addr->ai_next) {
		int nonblocking = 1, error = 0;
		socklen_t error_len = sizeof(error);

		io->fd = socket(addr->ai_family, addr->ai_socktype, addr->ai_protocol);
		if (io->fd < 0) {
			last_error = -errno;
			continue;
		}
		/* Use lwIP's socket ioctl flag. FreeRTOS and lwIP define different
		 * O_NONBLOCK values, so POSIX fcntl flags can be rejected as ENOSYS.
		 */
		if (ioctl(io->fd, FIONBIO, &nonblocking) < 0) {
			last_error = -errno;
			close(io->fd);
			io->fd = -1;
			continue;
		}

		ret = connect(io->fd, addr->ai_addr, addr->ai_addrlen);
		if (ret < 0 && errno != EINPROGRESS && errno != EWOULDBLOCK && errno != EAGAIN) {
			last_error = -errno;
			close(io->fd);
			io->fd = -1;
			continue;
		}
		if (ret < 0) {
			ret = wait_socket(io, true);
			if (ret == 0 && getsockopt(io->fd, SOL_SOCKET, SO_ERROR, &error, &error_len) < 0) {
				ret = -errno;
			}
			if (ret == 0 && error != 0) {
				ret = -error;
			}
			if (ret < 0) {
				last_error = ret;
				close(io->fd);
				io->fd = -1;
				if (ret == -ETIMEDOUT || ret == -ECANCELED) {
					break;
				}
				continue;
			}
		}
		last_error = 0;
		if (addr->ai_family == AF_INET) {
			const struct sockaddr_in *ipv4 = (const struct sockaddr_in *)addr->ai_addr;
			char numeric_host[16];

			if (inet_ntop(AF_INET, &ipv4->sin_addr, numeric_host, sizeof(numeric_host)) != NULL) {
				BK_LOGI(BILI_HTTP_TAG, "Connected endpoint %s:%u\r\n", numeric_host,
					(unsigned int)ntohs(ipv4->sin_port));
			}
		} else {
			BK_LOGI(BILI_HTTP_TAG, "Connected endpoint family=%d\r\n", (int)addr->ai_family);
		}
		break;
	}
	freeaddrinfo(addresses);
	return last_error;
}

static int parse_port(const char *start, size_t len, int *port)
{
	unsigned int value = 0;
	size_t i;
	if (len == 0 || len > 5) {
		return -EINVAL;
	}
	for (i = 0; i < len; i++) {
		if (start[i] < '0' || start[i] > '9') {
			return -EINVAL;
		}
		value = value * 10 + (unsigned int)(start[i] - '0');
	}
	if (value == 0 || value > 65535) {
		return -EINVAL;
	}
	*port = (int)value;
	return 0;
}

static int parse_url(const char *url, struct bili_http_url *out)
{
	const char *authority, *authority_end, *path, *host_start, *host_end, *port_start = NULL;
	size_t host_len, path_len, port_len = 0;
	int ret;

	memset(out, 0, sizeof(*out));
	if (url == NULL) {
		return -EINVAL;
	}
	if (strncasecmp(url, "http://", 7) == 0) {
		out->secure = false;
		out->port = 80;
		authority = url + 7;
	} else if (strncasecmp(url, "https://", 8) == 0) {
		out->secure = true;
		out->port = 443;
		authority = url + 8;
	} else {
		return -EPROTONOSUPPORT;
	}
	authority_end = authority + strcspn(authority, "/?#");
	if (authority == authority_end || memchr(authority, '@', (size_t)(authority_end - authority)) != NULL) {
		return -EINVAL;
	}
	if (*authority == '[') {
		host_start = authority + 1;
		host_end = memchr(host_start, ']', (size_t)(authority_end - host_start));
		if (host_end == NULL || host_end == host_start) {
			return -EINVAL;
		}
		if (host_end + 1 < authority_end) {
			if (host_end[1] != ':') {
				return -EINVAL;
			}
			port_start = host_end + 2;
			port_len = (size_t)(authority_end - port_start);
		}
		if (snprintf(out->host_header, sizeof(out->host_header), "[%.*s]",
			     (int)(host_end - host_start), host_start) >= (int)sizeof(out->host_header)) {
			return -EINVAL;
		}
	} else {
		host_start = authority;
		host_end = authority_end;
		for (const char *c = authority; c < authority_end; c++) {
			if (*c == ':') {
				if (port_start != NULL) {
					return -EINVAL;
				}
				host_end = c;
				port_start = c + 1;
				port_len = (size_t)(authority_end - port_start);
			}
		}
	}
	host_len = (size_t)(host_end - host_start);
	if (host_len == 0 || host_len >= sizeof(out->host)) {
		return -EINVAL;
	}
	for (size_t i = 0; i < host_len; i++) {
		unsigned char c = (unsigned char)host_start[i];
		if (c <= 0x20 || c >= 0x7f || c == '/' || c == '\\') {
			return -EINVAL;
		}
	}
	memcpy(out->host, host_start, host_len);
	out->host[host_len] = '\0';
	if (out->host_header[0] == '\0') {
		memcpy(out->host_header, out->host, host_len + 1);
	}
	if (port_start != NULL) {
		ret = parse_port(port_start, port_len, &out->port);
		if (ret < 0) {
			return ret;
		}
		if (out->port != (out->secure ? 443 : 80)) {
			size_t used = strlen(out->host_header);
			if (snprintf(out->host_header + used, sizeof(out->host_header) - used, ":%d", out->port) >=
			    (int)(sizeof(out->host_header) - used)) {
				return -EINVAL;
		}
		}
	}
	snprintf(out->service, sizeof(out->service), "%d", out->port);

	path = authority_end;
	if (*path == '\0' || *path == '#') {
		strcpy(out->path, "/");
	} else if (*path == '?') {
		if (snprintf(out->path, sizeof(out->path), "/%s", path) >= (int)sizeof(out->path)) {
			return -EMSGSIZE;
		}
	} else {
		const char *fragment = strchr(path, '#');
		path_len = fragment == NULL ? strlen(path) : (size_t)(fragment - path);
		if (path_len == 0 || path_len >= sizeof(out->path)) {
			return -EMSGSIZE;
		}
		memcpy(out->path, path, path_len);
		out->path[path_len] = '\0';
	}
	for (const unsigned char *c = (const unsigned char *)out->path; *c != '\0'; c++) {
		if (*c <= 0x20 || *c == 0x7f || *c == '\r' || *c == '\n') {
			return -EINVAL;
		}
	}
	return 0;
}

static bool header_token_char(unsigned char c)
{
	return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
	       strchr("!#$%&'*+-.^_`|~", c) != NULL;
}

static int validate_custom_headers(const char *headers, size_t *len_out)
{
	const char *line, *end, *colon;
	size_t total;
	if (headers == NULL || *headers == '\0') {
		*len_out = 0;
		return 0;
	}
	total = strlen(headers);
	if (total > 4096) {
		return -EMSGSIZE;
	}
	line = headers;
	while (*line != '\0') {
		end = strstr(line, "\r\n");
		if (end == NULL || end == line || (colon = memchr(line, ':', (size_t)(end - line))) == NULL || colon == line) {
			return -EINVAL;
		}
		for (const char *c = line; c < colon; c++) {
			if (!header_token_char((unsigned char)*c)) {
				return -EINVAL;
			}
		}
		for (const char *c = colon + 1; c < end; c++) {
			unsigned char value = (unsigned char)*c;
			if ((value < 0x20 && value != '\t') || value == 0x7f) {
				return -EINVAL;
			}
		}
		/* These fields are generated locally to keep the request unambiguous. */
		if (((size_t)(colon - line) == 4 && strncasecmp(line, "Host", 4) == 0) ||
		    ((size_t)(colon - line) == 5 && strncasecmp(line, "Range", 5) == 0) ||
		    ((size_t)(colon - line) == 14 && strncasecmp(line, "Content-Length", 14) == 0) ||
		    ((size_t)(colon - line) == 17 && strncasecmp(line, "Transfer-Encoding", 17) == 0) ||
		    ((size_t)(colon - line) == 10 && strncasecmp(line, "Connection", 10) == 0) ||
		    ((size_t)(colon - line) == 6 && strncasecmp(line, "Expect", 6) == 0)) {
			return -EINVAL;
		}
		line = end + 2;
	}
	*len_out = total;
	return 0;
}

static int build_request(const struct bili_http_url *url, const struct bili_http_bk_opts *opts,
			 size_t post_len, char *request, size_t capacity, size_t *request_len)
{
	const char *headers = opts == NULL ? NULL : opts->headers;
	int64_t range_start = opts == NULL ? -1 : opts->range_start;
	size_t custom_len, used = 0;
	int n, ret;

	ret = validate_custom_headers(headers, &custom_len);
	if (ret < 0) {
		return ret;
	}
	if (range_start < -1) {
		return -EINVAL;
	}
	n = snprintf(request, capacity, "%s %s HTTP/1.1\r\nHost: %s\r\nAccept: */*\r\nConnection: close\r\n",
		     post_len ? "POST" : "GET", url->path, url->host_header);
	if (n < 0 || (size_t)n >= capacity) {
		return -EMSGSIZE;
	}
	used = (size_t)n;
	if (post_len != 0) {
		n = snprintf(request + used, capacity - used,
			     "Content-Type: text/plain\r\nContent-Length: %u\r\n", (unsigned)post_len);
		if (n < 0 || (size_t)n >= capacity - used) {
			return -EMSGSIZE;
		}
		used += (size_t)n;
	}
	if (range_start >= 0) {
		n = snprintf(request + used, capacity - used, "Range: bytes=%lld-\r\n", (long long)range_start);
		if (n < 0 || (size_t)n >= capacity - used) {
			return -EMSGSIZE;
		}
		used += (size_t)n;
	}
	if (custom_len >= capacity - used) {
		return -EMSGSIZE;
	}
	if (custom_len != 0) {
		memcpy(request + used, headers, custom_len);
		used += custom_len;
	}
	if (used + 2 >= capacity) {
		return -EMSGSIZE;
	}
	request[used++] = '\r';
	request[used++] = '\n';
	request[used] = '\0';
	*request_len = used;
	return 0;
}

static int socket_send_all(struct bili_http_io *io, const uint8_t *data, size_t len)
{
	while (len > 0) {
		int ret = wait_socket(io, true);
		ssize_t sent;
		if (ret < 0) {
			return ret;
		}
		sent = send(io->fd, data, len, 0);
		if (sent < 0) {
			if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
				continue;
			}
			return -errno;
		}
		if (sent == 0) {
			return -EPIPE;
		}
		data += sent;
		len -= (size_t)sent;
	}
	return 0;
}

static int socket_recv(struct bili_http_io *io, uint8_t *data, size_t capacity)
{
	for (;;) {
		int ret = wait_socket(io, false);
		ssize_t received;
		if (ret < 0) {
			return ret;
		}
		received = recv(io->fd, data, capacity, 0);
		if (received >= 0) {
			return (int)received;
		}
		if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
			return -errno;
		}
	}
}

static int tls_send(void *ctx, const unsigned char *data, size_t len)
{
	struct bili_http_io *io = (struct bili_http_io *)ctx;
	int ret = wait_socket(io, true);
	ssize_t sent;
	if (ret == -ETIMEDOUT) {
		return MBEDTLS_ERR_SSL_TIMEOUT;
	}
	if (ret < 0) {
		return MBEDTLS_ERR_NET_SEND_FAILED;
	}
	sent = send(io->fd, data, len, 0);
	if (sent >= 0) {
		return (int)sent;
	}
	if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
		return MBEDTLS_ERR_SSL_WANT_WRITE;
	}
	return MBEDTLS_ERR_NET_SEND_FAILED;
}

static int tls_recv(void *ctx, unsigned char *data, size_t len)
{
	struct bili_http_io *io = (struct bili_http_io *)ctx;
	int ret = wait_socket(io, false);
	ssize_t received;
	if (ret == -ETIMEDOUT) {
		return MBEDTLS_ERR_SSL_TIMEOUT;
	}
	if (ret < 0) {
		return MBEDTLS_ERR_NET_RECV_FAILED;
	}
	received = recv(io->fd, data, len, 0);
	if (received >= 0) {
		if (received > 0) {
			log_first_tls_record_bytes(io, data, (size_t)received);
		}
		return (int)received;
	}
	if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
		return MBEDTLS_ERR_SSL_WANT_READ;
	}
	return MBEDTLS_ERR_NET_RECV_FAILED;
}

static void tls_free(struct bili_http_tls *tls)
{
	mbedtls_ssl_free(&tls->ssl);
	mbedtls_ssl_config_free(&tls->conf);
	mbedtls_x509_crt_free(&tls->ca);
	mbedtls_ctr_drbg_free(&tls->ctr_drbg);
	mbedtls_entropy_free(&tls->entropy);
}

static int compare_x509_time_now(const mbedtls_x509_time *cert_time, const struct tm *now)
{
	int year = now->tm_year + 1900;
	int month = now->tm_mon + 1;
	if (cert_time->year != year) return cert_time->year < year ? -1 : 1;
	if (cert_time->mon != month) return cert_time->mon < month ? -1 : 1;
	if (cert_time->day != now->tm_mday) return cert_time->day < now->tm_mday ? -1 : 1;
	if (cert_time->hour != now->tm_hour) return cert_time->hour < now->tm_hour ? -1 : 1;
	if (cert_time->min != now->tm_min) return cert_time->min < now->tm_min ? -1 : 1;
	if (cert_time->sec != now->tm_sec) return cert_time->sec < now->tm_sec ? -1 : 1;
	return 0;
}

static void tls_debug_log(void *ctx, int level, const char *file, int line,
			  const char *message)
{
	(void)ctx;
	if (message == NULL) {
		return;
	}
	BK_LOGI(BILI_HTTP_TAG, "MbedTLS debug L%d %s:%d %s\r\n", level,
		file == NULL ? "?" : file, line, message);
}

/* The BK mbedTLS configuration may omit MBEDTLS_HAVE_TIME_DATE. Check every peer
 * certificate explicitly so the build cannot silently skip its validity period. */
static int verify_cert_time(void *ctx, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
	time_t epoch;
	struct tm now;
	int from_cmp, to_cmp;
	(void)ctx;
	(void)depth;

	epoch = time(NULL);
	/* An unset RTC commonly reports an epoch near 1970. Never verify against it. */
	if (epoch < (time_t)1577836800 || gmtime_r(&epoch, &now) == NULL) {
		BK_LOGE(BILI_HTTP_TAG, "RTC time invalid during certificate verification: %ld\r\n",
			(long)epoch);
		*flags |= MBEDTLS_X509_BADCERT_OTHER;
		return 0;
	}
	from_cmp = compare_x509_time_now(&crt->valid_from, &now);
	to_cmp = compare_x509_time_now(&crt->valid_to, &now);
	if (from_cmp > 0) {
		*flags |= MBEDTLS_X509_BADCERT_FUTURE;
	}
	if (to_cmp < 0) {
		*flags |= MBEDTLS_X509_BADCERT_EXPIRED;
	}
	if (from_cmp > 0 || to_cmp < 0) {
		BK_LOGE(BILI_HTTP_TAG,
			"RTC outside certificate validity depth=%d now=%04d-%02d-%02dT%02d:%02d:%02dZ "
			"from=%04d-%02d-%02dT%02d:%02d:%02dZ to=%04d-%02d-%02dT%02d:%02d:%02dZ\r\n",
			depth, now.tm_year + 1900, now.tm_mon + 1, now.tm_mday, now.tm_hour,
			now.tm_min, now.tm_sec, crt->valid_from.year, crt->valid_from.mon,
			crt->valid_from.day, crt->valid_from.hour, crt->valid_from.min,
			crt->valid_from.sec, crt->valid_to.year, crt->valid_to.mon,
			crt->valid_to.day, crt->valid_to.hour, crt->valid_to.min,
			crt->valid_to.sec);
	}
	return 0;
}

static int tls_init(struct bili_http_tls *tls, struct bili_http_io *io, const char *host,
		    const char *ca_pem)
{
	static const unsigned char personalization[] = "bili_http_bk";
	uint32_t verify_flags;
	int ret;

	mbedtls_entropy_init(&tls->entropy);
	mbedtls_ctr_drbg_init(&tls->ctr_drbg);
	mbedtls_x509_crt_init(&tls->ca);
	mbedtls_ssl_config_init(&tls->conf);
	mbedtls_ssl_init(&tls->ssl);
	ret = mbedtls_ctr_drbg_seed(&tls->ctr_drbg, mbedtls_entropy_func, &tls->entropy,
				    personalization, sizeof(personalization) - 1);
	if (ret != 0) {
		BK_LOGE(BILI_HTTP_TAG, "TLS random generator initialization failed: 0x%x\r\n",
			(unsigned int)(ret < 0 ? -ret : ret));
		return -EIO;
	}
	ret = mbedtls_x509_crt_parse(&tls->ca, (const unsigned char *)ca_pem, strlen(ca_pem) + 1);
	if (ret != 0) {
		BK_LOGE(BILI_HTTP_TAG, "TLS CA certificate parse failed: 0x%x\r\n",
			(unsigned int)(ret < 0 ? -ret : ret));
		return -EACCES;
	}
	ret = mbedtls_ssl_config_defaults(&tls->conf, MBEDTLS_SSL_IS_CLIENT,
					 MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
	if (ret != 0) {
		BK_LOGE(BILI_HTTP_TAG, "TLS defaults setup failed: 0x%x\r\n",
			(unsigned int)(ret < 0 ? -ret : ret));
		return -EIO;
	}
	mbedtls_ssl_conf_rng(&tls->conf, mbedtls_ctr_drbg_random, &tls->ctr_drbg);
	mbedtls_ssl_conf_authmode(&tls->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
	mbedtls_ssl_conf_ca_chain(&tls->conf, &tls->ca, NULL);
	mbedtls_ssl_conf_verify(&tls->conf, verify_cert_time, NULL);
	mbedtls_ssl_conf_dbg(&tls->conf, tls_debug_log, NULL);
	mbedtls_debug_set_threshold(1);
	ret = mbedtls_ssl_setup(&tls->ssl, &tls->conf);
	if (ret != 0) {
		BK_LOGE(BILI_HTTP_TAG, "TLS context setup failed: 0x%x\r\n",
			(unsigned int)(ret < 0 ? -ret : ret));
		return -EIO;
	}
	ret = mbedtls_ssl_set_hostname(&tls->ssl, host);
	if (ret != 0) {
		BK_LOGE(BILI_HTTP_TAG, "TLS hostname setup failed: 0x%x\r\n",
			(unsigned int)(ret < 0 ? -ret : ret));
		return -EINVAL;
	}
	mbedtls_ssl_set_bio(&tls->ssl, io, tls_send, tls_recv, NULL);
	while ((ret = mbedtls_ssl_handshake(&tls->ssl)) == MBEDTLS_ERR_SSL_WANT_READ ||
	       ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
		if (remaining_timeout_ms(io) <= 0) {
			return -ETIMEDOUT;
		}
	}
	if (ret == MBEDTLS_ERR_SSL_TIMEOUT) {
		return -ETIMEDOUT;
	}
	if (ret != 0) {
		if (io->first_tls_record_header_len > 0 && !io->first_tls_record_header_logged) {
			BK_LOGI(BILI_HTTP_TAG,
				"TLS inbound data before handshake failure (%u of 5 header bytes): "
				"%02x %02x %02x %02x %02x\r\n",
				(unsigned int)io->first_tls_record_header_len,
				(unsigned int)io->first_tls_record_header[0],
				(unsigned int)io->first_tls_record_header[1],
				(unsigned int)io->first_tls_record_header[2],
				(unsigned int)io->first_tls_record_header[3],
				(unsigned int)io->first_tls_record_header[4]);
			io->first_tls_record_header_logged = true;
		}
		BK_LOGE(BILI_HTTP_TAG, "TLS handshake failed: 0x%x, verification flags 0x%x\r\n",
			(unsigned int)(ret < 0 ? -ret : ret),
			(unsigned int)mbedtls_ssl_get_verify_result(&tls->ssl));
		return -EACCES;
	}
	verify_flags = mbedtls_ssl_get_verify_result(&tls->ssl);
	if (verify_flags != 0) {
		BK_LOGE(BILI_HTTP_TAG, "TLS certificate verification flags: 0x%x\r\n",
			(unsigned int)verify_flags);
		return -EACCES;
	}
	return 0;
}

static int tls_write_all(struct bili_http_io *io, mbedtls_ssl_context *ssl,
			 const uint8_t *data, size_t len)
{
	while (len > 0) {
		size_t piece = len > 1024 ? 1024 : len;
		int ret = mbedtls_ssl_write(ssl, data, piece);
		if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
			if (remaining_timeout_ms(io) <= 0) {
				return -ETIMEDOUT;
			}
			continue;
		}
		if (ret == MBEDTLS_ERR_SSL_TIMEOUT) {
			return -ETIMEDOUT;
		}
		if (ret <= 0) {
			return -EIO;
		}
		data += ret;
		len -= (size_t)ret;
	}
	return 0;
}

static int tls_read(struct bili_http_io *io, mbedtls_ssl_context *ssl, uint8_t *data, size_t len)
{
	for (;;) {
		int ret = mbedtls_ssl_read(ssl, data, len);
		if (ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
			if (remaining_timeout_ms(io) <= 0) {
				return -ETIMEDOUT;
			}
			continue;
		}
		if (ret == MBEDTLS_ERR_SSL_TIMEOUT) {
			return -ETIMEDOUT;
		}
		if (ret == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
			return 0;
		}
		if (ret == 0) {
			/* TLS EOF without close_notify is a truncated connection. */
			return -ECONNRESET;
		}
		if (ret < 0) {
			return -EIO;
		}
		return ret;
	}
}

static int body_callback(void *ctx, const uint8_t *data, size_t len)
{
	struct bili_http_body_ctx *body = (struct bili_http_body_ctx *)ctx;
	return body->callback == NULL ? 0 : body->callback(body->callback_ctx, data, len);
}

static int request_body(const char *url, const struct bili_http_bk_opts *opts,
			const char *post, bili_http_bk_body_fn body_fn, void *body_ctx,
			struct bili_http_bk_result *result)
{
	struct bili_http_url *parsed_url = NULL;
	struct bili_http_io io = {.opts = opts, .fd = -1};
	struct bili_http_tls *tls = NULL;
	struct bili_http_parser *parser = NULL;
	struct bili_http_body_ctx parser_body = {.callback = body_fn, .callback_ctx = body_ctx};
	char *request = NULL;
	uint8_t *rx = NULL;
	size_t request_len;
	size_t post_len = post != NULL ? strlen(post) : 0;
	int timeout_ms = opts == NULL || opts->timeout_ms == 0 ? BILI_HTTP_DEFAULT_TIMEOUT_MS : opts->timeout_ms;
	int ret;
	bool tls_initialized = false;

	if (result == NULL || timeout_ms < 0) {
		return -EINVAL;
	}
	result->status = 0;
	result->content_length = -1;
	if (timeout_ms == 0) {
		timeout_ms = BILI_HTTP_DEFAULT_TIMEOUT_MS;
	}
	parsed_url = (struct bili_http_url *)malloc(sizeof(*parsed_url));
	if (parsed_url == NULL) {
		return -ENOMEM;
	}
	ret = parse_url(url, parsed_url);
	if (ret < 0) {
		goto cleanup;
	}
	if (parsed_url->secure && (opts == NULL || !opts->verify_tls || opts->ca_pem == NULL || opts->ca_pem[0] == '\0')) {
		ret = -EACCES;
		goto cleanup;
	}
	request = (char *)malloc(BILI_HTTP_REQUEST_MAX);
	rx = (uint8_t *)malloc(BILI_HTTP_READ_SIZE);
	parser = (struct bili_http_parser *)malloc(sizeof(*parser));
	if (request == NULL || rx == NULL || parser == NULL) {
		ret = -ENOMEM;
		goto cleanup;
	}
	ret = build_request(parsed_url, opts, post_len, request, BILI_HTTP_REQUEST_MAX, &request_len);
	if (ret < 0) {
		goto cleanup;
	}
	io.timeout_ms = timeout_ms;
	io.started_ms = rtos_get_time();
	ret = connect_socket(&io, parsed_url);
	if (ret < 0) {
		goto cleanup;
	}
	if (parsed_url->secure) {
		tls = (struct bili_http_tls *)calloc(1, sizeof(*tls));
		if (tls == NULL) {
			ret = -ENOMEM;
			goto cleanup;
		}
		ret = tls_init(tls, &io, parsed_url->host, opts->ca_pem);
		tls_initialized = true;
		if (ret < 0) {
			goto cleanup;
		}
		ret = tls_write_all(&io, &tls->ssl, (const uint8_t *)request, request_len);
	} else {
		ret = socket_send_all(&io, (const uint8_t *)request, request_len);
	}
	if (ret == 0 && post_len != 0) {
		ret = tls != NULL ? tls_write_all(&io, &tls->ssl, (const uint8_t *)post, post_len) :
				  socket_send_all(&io, (const uint8_t *)post, post_len);
	}
	if (ret < 0) {
		goto cleanup;
	}

	bili_http_parser_init(parser);
	for (;;) {
		if (opts != NULL && opts->idle_timeout) {
			io.started_ms = rtos_get_time();
		}
		int received = parsed_url->secure ? tls_read(&io, &tls->ssl, rx, BILI_HTTP_READ_SIZE) :
							    socket_recv(&io, rx, BILI_HTTP_READ_SIZE);
		if (received < 0) {
			ret = received;
			goto cleanup;
		}
		if (received == 0) {
			ret = bili_http_parser_eof(parser) == 1 ? 0 : -ECONNRESET;
			break;
		}
		ret = bili_http_parser_feed(parser, rx, (size_t)received, body_callback, &parser_body);
		result->status = parser->status;
		result->content_length = parser->content_length;
		if (ret < 0) {
			goto cleanup;
		}
		if (parser->state == BILI_HP_DONE) {
			ret = 0;
			break;
		}
		if (ret != 0) {
			goto cleanup;
		}
	}

cleanup:
	if (tls_initialized) {
		tls_free(tls);
	}
	free(tls);
	if (io.fd >= 0) {
		close(io.fd);
	}
	free(parser);
	free(rx);
	free(request);
	free(parsed_url);
	return ret;
}


int bili_http_bk_get(const char *url, const struct bili_http_bk_opts *opts,
		     bili_http_bk_body_fn body_fn, void *body_ctx,
		     struct bili_http_bk_result *result)
{
	return request_body(url, opts, NULL, body_fn, body_ctx, result);
}

int bili_http_bk_post_text(const char *url, const struct bili_http_bk_opts *opts,
			   const char *text, bili_http_bk_body_fn body_fn, void *body_ctx,
			   struct bili_http_bk_result *result)
{
	return request_body(url, opts, text, body_fn, body_ctx, result);
}

int bili_http_bk_discover_servers(char *urls, size_t stride, size_t max)
{
	int fd = lwip_socket(AF_INET, SOCK_DGRAM, 0);
	if (fd < 0) {
		return -EIO;
	}
	int yes = 1;
	struct sockaddr_in broadcast = {
		.sin_family = AF_INET, .sin_port = htons(8766), .sin_addr.s_addr = INADDR_BROADCAST,
	};
	static const char request[] = "BOX86_DISCOVER/1";
	int ret = 0;
	if (lwip_setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes)) != 0 ||
	    lwip_sendto(fd, request, sizeof(request) - 1, 0,
			(struct sockaddr *)&broadcast, sizeof(broadcast)) < 0) {
		ret = -EIO;
	} else {
		uint32_t started = rtos_get_time();
		while ((uint32_t)(rtos_get_time() - started) < 1600U && (size_t)ret < max) {
			fd_set read_set;
			FD_ZERO(&read_set);
			FD_SET(fd, &read_set);
			struct timeval timeout = {.tv_usec = 200000};
			if (lwip_select(fd + 1, &read_set, NULL, NULL, &timeout) != 1) {
				continue;
			}
			char reply[32];
			struct sockaddr_in sender;
			socklen_t len = sizeof(sender);
			int n = lwip_recvfrom(fd, reply, sizeof(reply) - 1, 0, (struct sockaddr *)&sender, &len);
			if (n <= 8 || sender.sin_port != htons(8766)) {
				continue;
			}
			reply[n] = '\0';
			char *end;
			long port = strtol(reply + 8, &end, 10);
			if (strncmp(reply, "BOX86/1 ", 8) == 0 && end == reply + n && port > 0 && port <= 65535) {
				char ip[16];
				if (inet_ntop(AF_INET, &sender.sin_addr, ip, sizeof(ip)) != NULL) {
					char url[40];
					snprintf(url, sizeof(url), "http://%s:%ld/bilibili", ip, port);
					size_t i = 0;
					while (i < (size_t)ret && strcmp(urls + i * stride, url) != 0) {
						i++;
					}
					if (i == (size_t)ret) {
						snprintf(urls + i * stride, stride, "%s", url);
						ret++;
					}
				}
			}
		}
	}
	lwip_close(fd);
	return ret;
}

