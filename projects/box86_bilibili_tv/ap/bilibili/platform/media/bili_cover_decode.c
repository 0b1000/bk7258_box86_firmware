/* SPDX-License-Identifier: Apache-2.0 */
#include "bili_cover_decode.h"

#include <bk_posix.h>
#include <errno.h>
#include <frame_buffer.h>
#include <os/mem.h>
#include "src/libs/tjpgd/tjpgd.h"

#define JPEG_WORK_BYTES 4096
#define JPEG_MAX_WIDTH  512
#define JPEG_MAX_HEIGHT 512

_Static_assert(JD_FORMAT == 0, "Cover conversion expects BGR888 TJPGD output");

struct jpeg_reader {
    int fd;
    struct bili_cover image;
};

static size_t jpeg_read(JDEC *decoder, uint8_t *data, size_t len)
{
    struct jpeg_reader *reader = decoder->device;
    if (data == NULL) {
        off_t offset = lseek(reader->fd, 0, SEEK_CUR);
        return offset >= 0 && lseek(reader->fd, (off_t)len, SEEK_CUR) == offset + (off_t)len
            ? len : 0;
    }
    ssize_t bytes = read(reader->fd, data, len);
    return bytes > 0 ? (size_t)bytes : 0;
}

static unsigned int scaled_boundary(unsigned int source, unsigned int from,
                                    unsigned int to)
{
    return (source * to + from - 1U) / from;
}

static int jpeg_write(JDEC *decoder, void *data, JRECT *area)
{
    struct jpeg_reader *reader = decoder->device;
    const struct bili_cover *image = &reader->image;
    if (area->left > area->right || area->top > area->bottom ||
        area->right >= decoder->width || area->bottom >= decoder->height) {
        return 0;
    }

    unsigned int left = scaled_boundary(area->left, decoder->width, image->width);
    unsigned int right = scaled_boundary(area->right + 1U, decoder->width, image->width);
    unsigned int top = scaled_boundary(area->top, decoder->height, image->height);
    unsigned int bottom = scaled_boundary(area->bottom + 1U, decoder->height, image->height);
    unsigned int source_stride = (area->right - area->left + 1U) * 3U;
    uint16_t *pixels = (uint16_t *)image->pixels;

    for (unsigned int y = top; y < bottom; y++) {
        unsigned int source_y = y * decoder->height / image->height - area->top;
        const uint8_t *row = (const uint8_t *)data + source_y * source_stride;
        uint16_t *out = pixels + y * image->width + left;
        for (unsigned int x = left; x < right; x++) {
            unsigned int source_x = x * decoder->width / image->width - area->left;
            const uint8_t *bgr = row + source_x * 3U;
            *out++ = (uint16_t)(((bgr[2] & 0xf8U) << 8) |
                                ((bgr[1] & 0xfcU) << 3) | (bgr[0] >> 3));
        }
    }
    return 1;
}

int bili_cover_decode(const char *path, struct bili_cover *cover, bool use_display_pool)
{
    struct jpeg_reader reader = {.fd = open(path, O_RDONLY)};
    if (reader.fd < 0) {
        return -EIO;
    }
    void *workspace = os_malloc(JPEG_WORK_BYTES);
    if (workspace == NULL) {
        close(reader.fd);
        return -ENOMEM;
    }

    JDEC decoder;
    int ret = -EBADMSG;
    if (jd_prepare(&decoder, jpeg_read, workspace, JPEG_WORK_BYTES, &reader) != JDR_OK ||
        decoder.width == 0 || decoder.height == 0 ||
        decoder.width > JPEG_MAX_WIDTH || decoder.height > JPEG_MAX_HEIGHT) {
        goto finish;
    }

    unsigned int width = decoder.width;
    unsigned int height = decoder.height;
    if (width > BILI_COVER_WIDTH) {
        height = height * BILI_COVER_WIDTH / width;
        width = BILI_COVER_WIDTH;
    }
    if (height > BILI_COVER_HEIGHT) {
        width = width * BILI_COVER_HEIGHT / height;
        height = BILI_COVER_HEIGHT;
    }
    reader.image.width = width != 0 ? width : 1;
    reader.image.height = height != 0 ? height : 1;

    size_t bytes = reader.image.width * reader.image.height * sizeof(uint16_t);
    if (use_display_pool) {
        reader.image.display_buffer = frame_buffer_display_malloc(bytes);
        if (reader.image.display_buffer != NULL) {
            reader.image.pixels = reader.image.display_buffer->frame;
        }
    }
    if (reader.image.pixels == NULL) {
        reader.image.pixels = psram_malloc(bytes);
    }
    if (reader.image.pixels == NULL) {
        ret = -ENOMEM;
        goto finish;
    }
    if (jd_decomp(&decoder, jpeg_write, 0) == JDR_OK) {
        *cover = reader.image;
        ret = 0;
    } else {
        bili_cover_release(&reader.image);
    }

finish:
    os_free(workspace);
    close(reader.fd);
    return ret;
}

void bili_cover_release(struct bili_cover *cover)
{
    if (cover->display_buffer != NULL) {
        frame_buffer_display_free(cover->display_buffer);
    } else if (cover->pixels != NULL) {
        psram_free(cover->pixels);
    }
    *cover = (struct bili_cover){0};
}
