/* SPDX-License-Identifier: Apache-2.0 */
#include "bili_cover_store.h"
#include "bili_sd.h"
#include "bili_cache.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include <bk_posix.h>
#include <components/log.h>
#include <os/os.h>

#define BILI_COVER_STORE_DIR        BILI_CACHE_COVER_DIR
#define BILI_COVER_STORE_PREFIX     BILI_COVER_STORE_DIR "/"
static bool s_ready;
static struct bili_cover_store_writer *s_writer;

static int error_from_errno(int fallback)
{
	int error = errno;
	if (error < 0) {
		error = -error;
	}
	return error != 0 ? -error : -fallback;
}

static bool is_bvid_char(char c)
{
	return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static bool is_valid_bvid(const char *bvid)
{
	if (bvid == NULL || strlen(bvid) != 12 || bvid[0] != 'B' || bvid[1] != 'V') {
		return false;
	}
	for (size_t i = 2; i < 12; i++) {
		if (!is_bvid_char(bvid[i])) {
			return false;
		}
	}
	return true;
}

int bili_cover_store_pin(const char *path)
{
	return bili_cache_pin(path) ? 0 : -ENOENT;
}

void bili_cover_store_unpin(const char *path)
{
	bili_cache_unpin(path);
}

static int make_paths(const char *bvid, char *final_path, size_t final_size,
		      char *temp_path, size_t temp_size)
{
	int n;
	if (!is_valid_bvid(bvid)) {
		return -EINVAL;
	}
	n = snprintf(final_path, final_size, BILI_COVER_STORE_PREFIX "%s.jpg", bvid);
	if (n < 0 || (size_t)n >= final_size) {
		return -ENAMETOOLONG;
	}
	n = snprintf(temp_path, temp_size, BILI_COVER_STORE_PREFIX ".%s.part", bvid);
	if (n < 0 || (size_t)n >= temp_size) {
		return -ENAMETOOLONG;
	}
	return 0;
}

static int cleanup_stale_parts(void)
{
	DIR *dir = opendir(BILI_COVER_STORE_DIR);
	struct dirent *entry;
	if (dir == NULL) {
		BK_LOGE("bili_sd", "Cannot open cache directory %s\r\n", BILI_COVER_STORE_DIR);
		return -ENODEV;
	}
	while ((entry = readdir(dir)) != NULL) {
		const char *name = entry->d_name;
		size_t name_len = strlen(name);
		char bvid[13];
		char path[BILI_COVER_STORE_PATH_MAX];

		/* A temp file is "." + 12-character BVID + ".part". */
		if (name_len != 18 || name[0] != '.' || memcmp(name + 13, ".part", 5) != 0) {
			continue;
		}
		memcpy(bvid, name + 1, 12);
		bvid[12] = '\0';
		if (!is_valid_bvid(bvid)) {
			continue;
		}
		int n = snprintf(path, sizeof(path), BILI_COVER_STORE_PREFIX "%s", name);
		if (n < 0 || (size_t)n >= sizeof(path)) {
			(void)closedir(dir);
			return -ENAMETOOLONG;
		}
		if (unlink(path) != 0) {
			(void)closedir(dir);
			return -EIO;
		}
	}
	(void)closedir(dir);
	return 0;
}

static int ensure_ready(void)
{
	int ret = bili_sd_mount();
	if (ret != 0 || s_ready) {
		return ret;
	}
	ret = bili_cache_directory();
	if (ret != 0) {
		return ret;
	}
	ret = cleanup_stale_parts();
	if (ret != 0) {
		return ret;
	}
	s_ready = true;
	return 0;
}

int bili_cover_store_init(void)
{
	return ensure_ready();
}

int bili_cover_store_lookup(const char *bvid, char *path, size_t path_size)
{
	char temp_path[BILI_COVER_STORE_PATH_MAX];
	struct stat st;
	int ret;
	int fd;
	uint8_t start_marker[2];
	uint8_t end_marker[2];

	if (path == NULL || path_size == 0 || !is_valid_bvid(bvid)) {
		return -EINVAL;
	}
	ret = ensure_ready();
	if (ret != 0) {
		return ret;
	}
	ret = make_paths(bvid, path, path_size, temp_path, sizeof(temp_path));
	if (ret != 0) {
		return ret;
	}
	/* The SDK FatFS adapter returns raw FRESULT values from stat. A later I/O
	 * operation reports a storage error if the mounted volume is unavailable.
	 */
	if (stat(path, &st) != 0) {
		return -ENOENT;
	}
	if (!S_ISREG(st.st_mode)) {
		return -EINVAL;
	}
	if (st.st_size < 4 || (uint64_t)st.st_size > BILI_COVER_STORE_FILE_MAX_BYTES) {
		return unlink(path) == 0 ? -ENOENT : -EIO;
	}
	errno = 0;
	fd = open(path, O_RDONLY);
	if (fd < 0) {
		return error_from_errno(EIO);
	}
	ssize_t got_start = read(fd, start_marker, sizeof(start_marker));
	int64_t end_pos = lseek(fd, -2, SEEK_END);
	ssize_t got_end = end_pos < 0 ? -1 : read(fd, end_marker, sizeof(end_marker));
	int closed = close(fd);
	if (got_start < 0 || got_end < 0 || closed != 0) {
		return -EIO;
	}
	if (got_start != (ssize_t)sizeof(start_marker) ||
	    got_end != (ssize_t)sizeof(end_marker) ||
	    start_marker[0] != 0xFF || start_marker[1] != 0xD8 ||
	    end_marker[0] != 0xFF || end_marker[1] != 0xD9) {
		return unlink(path) == 0 ? -ENOENT : -EIO;
	}
	bili_cache_touch(path);
	return 0;
}

int bili_cover_store_begin(struct bili_cover_store_writer *writer, const char *bvid)
{
	char lookup_path[BILI_COVER_STORE_PATH_MAX];
	int ret;

	if (writer == NULL || !is_valid_bvid(bvid)) {
		return -EINVAL;
	}
	if (s_writer != NULL) {
		return -EBUSY;
	}
	ret = ensure_ready();
	if (ret != 0) {
		return ret;
	}
	ret = bili_cover_store_lookup(bvid, lookup_path, sizeof(lookup_path));
	if (ret == 0) {
		return -EEXIST;
	}
	if (ret != -ENOENT) {
		return ret;
	}
	memset(writer, 0, sizeof(*writer));
	writer->fd = -1;
	ret = make_paths(bvid, writer->final_path, sizeof(writer->final_path),
			  writer->temp_path, sizeof(writer->temp_path));
	if (ret != 0) {
		return ret;
	}
	(void)unlink(writer->temp_path); /* Remove an incomplete file left by a prior reset. */
	if (bili_cache_reserve(BILI_COVER_STORE_FILE_MAX_BYTES) != 0) {
		return -ENOSPC;
	}
	errno = 0;
	writer->fd = open(writer->temp_path, O_WRONLY | O_CREAT | O_TRUNC);
	if (writer->fd < 0) {
		int error = error_from_errno(EIO);
		bili_cache_release(BILI_COVER_STORE_FILE_MAX_BYTES);
		return error;
	}
	memcpy(writer->bvid, bvid, sizeof(writer->bvid));
	writer->active = true;
	s_writer = writer;
	return 0;
}

static int write_all(int fd, const uint8_t *data, size_t len)
{
	while (len != 0) {
		errno = 0;
		ssize_t written = write(fd, data, len);
		if (written <= 0) {
			return -EIO;
		}
		data += written;
		len -= (size_t)written;
	}
	return 0;
}

int bili_cover_store_body_cb(void *ctx, const uint8_t *data, size_t len)
{
	struct bili_cover_store_writer *writer = ctx;
	int ret;

	if (writer == NULL || s_writer != writer || !writer->active || writer->failed ||
	    (data == NULL && len != 0)) {
		return -EINVAL;
	}
	if (len == 0) {
		return 0;
	}
	if (len > BILI_COVER_STORE_FILE_MAX_BYTES - writer->bytes) {
		writer->failed = true;
		return -EMSGSIZE;
	}
	ret = write_all(writer->fd, data, len);
	if (ret != 0) {
		writer->failed = true;
		return ret;
	}
	for (size_t i = 0; i < len; i++) {
		if (writer->first_count < 2) {
			writer->first_bytes[writer->first_count++] = data[i];
		}
		if (writer->last_count < 2) {
			writer->last_bytes[writer->last_count++] = data[i];
		} else {
			writer->last_bytes[0] = writer->last_bytes[1];
			writer->last_bytes[1] = data[i];
		}
	}
	writer->bytes += (uint32_t)len;
	return 0;
}

void bili_cover_store_abort(struct bili_cover_store_writer *writer)
{
	if (writer == NULL || s_writer != writer) {
		return;
	}
	if (writer->fd >= 0) {
		(void)close(writer->fd);
		writer->fd = -1;
	}
	if (writer->temp_path[0] != '\0') {
		(void)unlink(writer->temp_path);
	}
	bili_cache_release(BILI_COVER_STORE_FILE_MAX_BYTES);
	writer->active = false;
	s_writer = NULL;
}

int bili_cover_store_commit(struct bili_cover_store_writer *writer)
{

	if (writer == NULL || s_writer != writer || !writer->active || writer->failed || writer->fd < 0) {
		return -EINVAL;
	}
	if (writer->bytes < 4 || writer->first_count < 2 || writer->last_count < 2 ||
	    writer->first_bytes[0] != 0xFF || writer->first_bytes[1] != 0xD8 ||
	    writer->last_bytes[0] != 0xFF || writer->last_bytes[1] != 0xD9) {
		bili_cover_store_abort(writer);
		return -EBADMSG;
	}
	if (fsync(writer->fd) != 0) {
		bili_cover_store_abort(writer);
		return -EIO;
	}
	if (close(writer->fd) != 0) {
		writer->fd = -1;
		bili_cover_store_abort(writer);
		return -EIO;
	}
	writer->fd = -1;
	bool published = bili_cache_publish(writer->temp_path, writer->final_path,
					    BILI_COVER_STORE_FILE_MAX_BYTES);
	if (!published) {
		(void)unlink(writer->temp_path);
	}
	s_writer = NULL;
	memset(writer, 0, sizeof(*writer));
	writer->fd = -1;
	return published ? 0 : -EIO;
}
