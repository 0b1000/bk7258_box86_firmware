/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BILI_COVER_STORE_H_
#define BILI_COVER_STORE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BILI_COVER_STORE_FILE_MAX_BYTES  (256U * 1024U)
#define BILI_COVER_STORE_PATH_MAX        64U

struct bili_cover_store_writer {
	int fd;
	uint32_t bytes;
	uint8_t first_bytes[2];
	uint8_t last_bytes[2];
	uint8_t first_count;
	uint8_t last_count;
	bool active;
	bool failed;
	char bvid[13];
	char temp_path[BILI_COVER_STORE_PATH_MAX];
	char final_path[BILI_COVER_STORE_PATH_MAX];
};

/* Mount the SDK SD card at /sd0 and create /sd0/bilibili. Safe to retry if no card is present. */
int bili_cover_store_init(void);

/* Returns 0 on a valid JPEG hit, -ENOENT on a miss/stat failure, or another negative error. */
int bili_cover_store_lookup(const char *bvid, char *path, size_t path_size);

/* Pin a path returned by lookup before publishing it to LVGL. Release one pin
 * per image after its source is removed or replaced. Both calls only use RAM.
 * The worker serializes lookup and publication with the next cache mutation.
 */
int bili_cover_store_pin(const char *path);
void bili_cover_store_unpin(const char *path);

/* Start a single streamed write. Existing cache entries return -EEXIST. */
int bili_cover_store_begin(struct bili_cover_store_writer *writer, const char *bvid);

/* Matches bili_http_bk_body_fn. The callback copies the transient body bytes to the SD card. */
int bili_cover_store_body_cb(void *ctx, const uint8_t *data, size_t len);

/* Validate and flush the .part file, evict unpinned covers as needed, then rename.
 * The 4 MiB committed cache limit excludes one in-progress file of up to 256 KiB.
 */
int bili_cover_store_commit(struct bili_cover_store_writer *writer);

/* Close and remove an incomplete .part file. Safe after any begin/write/commit failure. */
void bili_cover_store_abort(struct bili_cover_store_writer *writer);

#ifdef __cplusplus
}
#endif

#endif /* BILI_COVER_STORE_H_ */
