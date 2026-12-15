#include "bili_h264.h"

#include <errno.h>
#include <stdbool.h>

#include "bili_h264_alloc.h"
#include "h264bsd/h264bsd_decoder.h"
#include "h264bsd/h264bsd_nal_unit.h"

struct bili_h264 {
    storage_t storage;
    int error;
    bool flushed;
};

static int next_picture(struct bili_h264 *decoder, struct bili_h264_frame *frame)
{
    storage_t *storage = &decoder->storage;
    u32 picture_id, is_idr, concealed_mbs;
    const uint8_t *pixels = h264bsdNextOutputPicture(storage, &picture_id,
                                                     &is_idr, &concealed_mbs);
    if (pixels == NULL) {
        return 0;
    }

    u32 y_stride = 16 * h264bsdPicWidth(storage);
    u32 coded_height = 16 * h264bsdPicHeight(storage);
    u32 cropped, left, width, top, height;
    h264bsdCroppingParams(storage, &cropped, &left, &width, &top, &height);
    if (!cropped) {
        width = y_stride;
        height = coded_height;
    }
    if (left >= y_stride || top >= coded_height ||
        width == 0 || height == 0 ||
        width > y_stride - left || height > coded_height - top) {
        return -EBADMSG;
    }

    u32 y_size = y_stride * coded_height;
    u32 uv_stride = y_stride / 2;
    u32 uv_offset = (top / 2) * uv_stride + left / 2;
    *frame = (struct bili_h264_frame) {
        .y = pixels + top * y_stride + left,
        .u = pixels + y_size + uv_offset,
        .v = pixels + y_size + y_size / 4 + uv_offset,
        .width = (uint16_t)width,
        .height = (uint16_t)height,
        .y_stride = (uint16_t)y_stride,
        .uv_stride = (uint16_t)uv_stride,
        .picture_id = picture_id,
    };
    return 1;
}

static int decode_status(u32 status)
{
    switch (status) {
    case H264BSD_RDY:
    case H264BSD_PIC_RDY:
        return 0;
    case H264BSD_MEMALLOC_ERROR:
        return -ENOMEM;
    case H264BSD_UNSUPPORTED:
        return -EOPNOTSUPP;
    default:
        return -EBADMSG;
    }
}

int bili_h264_open(struct bili_h264 **decoder)
{
    if (decoder == NULL) {
        return -EINVAL;
    }
    *decoder = NULL;

    struct bili_h264 *instance = bili_h264_alloc(sizeof(*instance));
    if (instance == NULL) {
        return -ENOMEM;
    }
    if (h264bsdInit(&instance->storage, 1) != 0) {
        h264bsdShutdown(&instance->storage);
        bili_h264_free(instance);
        return -ENOMEM;
    }
    instance->error = 0;
    instance->flushed = false;
    *decoder = instance;
    return 0;
}

void bili_h264_close(struct bili_h264 *decoder)
{
    if (decoder != NULL) {
        h264bsdShutdown(&decoder->storage);
        bili_h264_free(decoder);
    }
}

int bili_h264_decode(struct bili_h264 *decoder, uint8_t *annex_b, size_t size,
                     uint32_t picture_id, size_t *consumed,
                     struct bili_h264_frame *frame)
{
    if (consumed == NULL) {
        return -EINVAL;
    }
    *consumed = 0;
    if (decoder == NULL || annex_b == NULL || frame == NULL ||
        size < 4 || size > UINT32_MAX / 8 || decoder->flushed) {
        return -EINVAL;
    }
    if (decoder->error != 0) {
        return decoder->error;
    }

    storage_t *storage = &decoder->storage;
    if (storage->prevBufNotFinished &&
        (annex_b != storage->prevBufPointer || size < storage->prevBytesConsumed)) {
        return -EINVAL;
    }

    size_t prefix = 2;
    while (prefix < size && annex_b[prefix] == 0) {
        ++prefix;
    }
    if (annex_b[0] != 0 || annex_b[1] != 0 ||
        prefix >= size - 1 || annex_b[prefix] != 1) {
        decoder->error = -EBADMSG;
        return decoder->error;
    }

    u32 bytes = 0;
    u32 status = h264bsdDecode(storage, annex_b, (u32)size, picture_id, &bytes);
    if (status == H264BSD_HDRS_RDY && bytes == 0) {
        /* SPS activation leaves this NAL cached for a second pass. */
        status = h264bsdDecode(storage, annex_b, (u32)size, picture_id, &bytes);
    }

    int rv = decode_status(status);
    if (rv == 0 && (bytes > size || (bytes == 0 && status != H264BSD_PIC_RDY))) {
        rv = -EBADMSG;
    }
    if (rv == 0) {
        *consumed = bytes;
        rv = next_picture(decoder, frame);
        if (rv == 0 && bytes == 0) {
            rv = -EBADMSG;
        }
    }
    if (rv < 0) {
        decoder->error = rv;
    }
    return rv;
}

int bili_h264_flush(struct bili_h264 *decoder, struct bili_h264_frame *frame)
{
    if (decoder == NULL || frame == NULL) {
        return -EINVAL;
    }
    if (decoder->error != 0) {
        return decoder->error;
    }
    if (!decoder->flushed) {
        storage_t *storage = &decoder->storage;
        if (storage->prevBufNotFinished) {
            return -EINVAL;
        }
        decoder->flushed = true;
        if (storage->picStarted) {
            /* Close the last access unit so h264bsd can conceal missing blocks. */
            uint8_t end_nal[] = {0, 0, 1, NAL_END_OF_STREAM, 0x80};
            u32 bytes = 0;
            int rv = decode_status(h264bsdDecode(storage, end_nal,
                                                 sizeof(end_nal), 0, &bytes));
            if (rv < 0) {
                decoder->error = rv;
                return rv;
            }
        }
        h264bsdFlushBuffer(storage);
    }
    return next_picture(decoder, frame);
}
