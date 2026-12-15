/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BILI_MP4_H
#define BILI_MP4_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BILI_MP4_MAX_SAMPLE_SIZE (256U * 1024U)

struct bili_mp4;

/* read_at returns 0 after reading exactly len bytes, or a negative errno.
 * The reader's context and underlying data must remain valid until close.
 */
struct bili_mp4_reader {
    void *ctx;
    uint64_t size;
    int (*read_at)(void *ctx, uint64_t offset, void *buf, size_t len);
    /* Optional independent reader for sample payloads. */
    int (*read_sample_at)(void *ctx, uint64_t offset, void *buf, size_t len);
};

enum bili_mp4_codec {
    BILI_MP4_AVC,
    BILI_MP4_MJPEG,
};

struct bili_mp4_info {
    enum bili_mp4_codec codec;
    uint32_t width;
    uint32_t height;
    uint32_t sample_count;
    uint64_t duration_ms;
};

struct bili_mp4_audio_info {
    uint32_t sample_rate;
    uint8_t channels;
};

struct bili_mp4_sample {
    size_t size;
    uint64_t dts_ms;
    int64_t pts_ms;
    bool keyframe;
};

/* Open the first supported AVC, MJPEG, or AAC-LC track in a non-fragmented MP4. */
int bili_mp4_open(const struct bili_mp4_reader *reader, struct bili_mp4 **out);
int bili_mp4_open_audio(const struct bili_mp4_reader *reader, struct bili_mp4 **out);
void bili_mp4_close(struct bili_mp4 *mp4);
const struct bili_mp4_info *bili_mp4_get_info(const struct bili_mp4 *mp4);

/* Repeat out-of-band AVC configuration at sync samples so decoding can restart there. */
bool bili_mp4_enable_video_resync(struct bili_mp4 *mp4);

/* Read one complete access unit in Annex B format, prepending the avcC
 * parameter sets to the first AVC sample, or one raw MJPEG or AAC frame.
 * AAC presentation timestamps account for encoder priming in a simple MP4 edit.
 * Returns 1 for a sample, 0 at EOF, or a negative errno. On -ENOBUFS
 * sample->size is the required capacity and the cursor is unchanged.
 */
int bili_mp4_next(struct bili_mp4 *mp4, uint8_t *buf, size_t capacity,
                  struct bili_mp4_sample *sample);

/* Seek using sample tables only. The next read begins at a sync sample. */
int bili_mp4_seek(struct bili_mp4 *mp4, int64_t pts_ms, int64_t *actual_pts);

const struct bili_mp4_audio_info *bili_mp4_get_audio_info(const struct bili_mp4 *mp4);

#endif /* BILI_MP4_H */
