#ifndef BILI_H264_H
#define BILI_H264_H

#include <stddef.h>
#include <stdint.h>

struct bili_h264;

struct bili_h264_frame {
    const uint8_t *y;
    const uint8_t *u;
    const uint8_t *v;
    uint16_t width;
    uint16_t height;
    uint16_t y_stride;
    uint16_t uv_stride;
    uint32_t picture_id;
};

/* Decodes progressive H.264 Baseline (CAVLC), up to 640x480 coded and 3 refs. */
int bili_h264_open(struct bili_h264 **decoder);
void bili_h264_close(struct bili_h264 *decoder);

/*
 * Pass writable Annex B bytes beginning at a start code. The input must
 * contain at least one complete NAL unit and may be modified in place.
 * Advance by *consumed and retry the same input if a frame consumes no bytes.
 * Use the same picture_id for all NAL units in one access unit.
 *
 * Returns 1 for a planar YUV420 frame, 0 for no frame, or a negative errno.
 * The planes are borrowed until the next decode, flush, or close call.
 * Close the decoder on a stream or allocation error.
 */
int bili_h264_decode(struct bili_h264 *decoder, uint8_t *annex_b, size_t size,
                     uint32_t picture_id, size_t *consumed,
                     struct bili_h264_frame *frame);

/* At EOF, call until 0 to drain frames. Decode requires a new instance after EOF. */
int bili_h264_flush(struct bili_h264 *decoder, struct bili_h264_frame *frame);

#endif
