/* SPDX-License-Identifier: Apache-2.0 */
#include "bili_mp4.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define FOURCC(a, b, c, d) \
    (((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (d))
#define MAX_BOXES 4096U
#define MAX_MDATS 16U
#define MAX_SAMPLES 1000000U
#define MAX_AVCC_SIZE 4096U
#define MAX_NALS_PER_SAMPLE 4096U

struct box {
    uint64_t data;
    uint64_t end;
    uint32_t type;
};

struct table {
    uint64_t data;
    uint32_t count;
    uint8_t stride;
    uint8_t version;
};

struct byte_range {
    uint64_t start;
    uint64_t end;
};

struct cursor {
    uint64_t offset;
    uint64_t dts;
    uint32_t sample;
    uint32_t chunk;
    uint32_t stsc_index;
    uint32_t samples_per_chunk;
    uint32_t chunk_remaining;
    uint32_t stts_index;
    uint32_t dts_remaining;
    uint32_t dts_delta;
    uint32_t ctts_index;
    uint32_t pts_remaining;
    int64_t pts_offset;
    uint32_t stss_index;
};

struct track {
    struct bili_mp4_info info;
    struct bili_mp4_audio_info audio;
    int64_t start_ms;
    struct table sizes;
    struct table chunks;
    struct table stsc;
    struct table stts;
    struct table ctts;
    struct table stss;
    uint32_t time_scale;
    uint32_t fixed_size;
    uint8_t nal_length_size;
    bool in_band_config;
    uint8_t *parameter_sets;
    size_t parameter_size;
};

struct bili_mp4 {
    struct bili_mp4_reader reader;
    struct byte_range mdats[MAX_MDATS];
    size_t mdat_count;
    unsigned boxes_left;
    bool audio_only;
    bool repeat_video_config;
    struct track track;
    struct cursor cursor;
};

static uint32_t read_be(const uint8_t *data, size_t len)
{
    uint32_t value = 0;
    for (size_t i = 0; i < len; i++) {
        value = (value << 8) | data[i];
    }
    return value;
}

static uint64_t read_be64(const uint8_t *data)
{
    return ((uint64_t)read_be(data, 4) << 32) | read_be(data + 4, 4);
}

static int read_at(const struct bili_mp4 *mp4, uint64_t offset, void *buf, size_t len)
{
    if (offset > mp4->reader.size || len > mp4->reader.size - offset) {
        return -EBADMSG;
    }
    int ret = mp4->reader.read_at(mp4->reader.ctx, offset, buf, len);
    return ret > 0 ? -EIO : ret;
}

static int read_box(struct bili_mp4 *mp4, uint64_t start, uint64_t end, struct box *box)
{
    uint8_t header[16];
    uint64_t size;
    unsigned header_size = 8;

    if (mp4->boxes_left == 0) {
        return -EFBIG;
    }
    mp4->boxes_left--;
    if (end - start < header_size) {
        return -EBADMSG;
    }
    int ret = read_at(mp4, start, header, header_size);
    if (ret != 0) {
        return ret;
    }
    size = read_be(header, 4);
    if (size == 1) {
        header_size = 16;
        if (end - start < header_size) {
            return -EBADMSG;
        }
        ret = read_at(mp4, start + 8, header + 8, 8);
        if (ret != 0) {
            return ret;
        }
        size = read_be64(header + 8);
    } else if (size == 0) {
        size = end - start;
    }

    box->type = read_be(header + 4, 4);
    if (box->type == FOURCC('u', 'u', 'i', 'd')) {
        header_size += 16;
    }
    if (size < header_size || size > end - start) {
        return -EBADMSG;
    }
    box->data = start + header_size;
    box->end = start + size;
    return 0;
}

/* Return -ENOENT only when the parent is well-formed and the child is absent. */
static int find_box(struct bili_mp4 *mp4, const struct box *parent, uint32_t type,
                    struct box *found)
{
    for (uint64_t offset = parent->data; offset < parent->end;) {
        struct box child;
        int ret = read_box(mp4, offset, parent->end, &child);
        if (ret != 0) {
            return ret;
        }
        if (child.type == type) {
            *found = child;
            return 0;
        }
        offset = child.end;
    }
    return -ENOENT;
}

static int read_box_data(const struct bili_mp4 *mp4, const struct box *box,
                         size_t offset, void *buf, size_t len)
{
    if (offset > box->end - box->data || len > box->end - box->data - offset) {
        return -EBADMSG;
    }
    return read_at(mp4, box->data + offset, buf, len);
}

static int parse_table(const struct bili_mp4 *mp4, const struct box *box,
                       uint8_t stride, uint8_t max_version, struct table *table)
{
    uint8_t header[8];
    int ret = read_box_data(mp4, box, 0, header, sizeof(header));
    if (ret != 0) {
        return ret;
    }
    if (header[0] > max_version) {
        return -EOPNOTSUPP;
    }
    uint32_t count = read_be(header + 4, 4);
    if (count > MAX_SAMPLES) {
        return -EFBIG;
    }
    if ((uint64_t)count * stride != box->end - box->data - sizeof(header)) {
        return -EBADMSG;
    }
    *table = (struct table){
        .data = box->data + sizeof(header),
        .count = count,
        .stride = stride,
        .version = header[0],
    };
    return 0;
}

static int read_entry(const struct bili_mp4 *mp4, const struct table *table,
                      uint32_t index, uint8_t *data)
{
    if (index >= table->count) {
        return -EBADMSG;
    }
    return read_at(mp4, table->data + (uint64_t)index * table->stride, data, table->stride);
}

static int parse_sizes(const struct bili_mp4 *mp4, const struct box *box, struct track *track)
{
    uint8_t header[12];
    int ret = read_box_data(mp4, box, 0, header, sizeof(header));
    if (ret != 0) {
        return ret;
    }
    if (header[0] != 0) {
        return -EOPNOTSUPP;
    }
    track->fixed_size = read_be(header + 4, 4);
    uint32_t count = read_be(header + 8, 4);
    if (count == 0) {
        return -EBADMSG;
    }
    if (count > MAX_SAMPLES || track->fixed_size > BILI_MP4_MAX_SAMPLE_SIZE) {
        return -EFBIG;
    }
    uint8_t stride = track->fixed_size == 0 ? 4 : 0;
    if ((uint64_t)count * stride != box->end - box->data - sizeof(header)) {
        return -EBADMSG;
    }
    track->info.sample_count = count;
    track->sizes = (struct table){
        .data = box->data + sizeof(header), .count = count, .stride = stride,
    };
    return 0;
}

static int parse_parameter_sets(const uint8_t *data, size_t len, uint8_t *out,
                                size_t *total, bool in_band)
{
    size_t offset = 6;
    unsigned count = data[5] & 31U;

    *total = 0;
    for (unsigned type = 7; type <= 8; type++) {
        if (type == 8) {
            if (offset == len) {
                return -EBADMSG;
            }
            count = data[offset++];
        }
        if (!in_band && count == 0) {
            return -EBADMSG;
        }
        for (unsigned i = 0; i < count; i++) {
            if (len - offset < 2) {
                return -EBADMSG;
            }
            size_t nal_size = read_be(data + offset, 2);
            offset += 2;
            if (nal_size == 0 || nal_size > len - offset || (data[offset] & 31U) != type) {
                return -EBADMSG;
            }
            if (out != NULL) {
                memcpy(out + *total, "\0\0\0\1", 4);
                memcpy(out + *total + 4, data + offset, nal_size);
            }
            *total += 4 + nal_size;
            offset += nal_size;
        }
    }
    return 0;
}

static int parse_avcc(const struct bili_mp4 *mp4, const struct box *box, bool in_band,
                      struct track *track)
{
    uint64_t len = box->end - box->data;
    if (len < 7) {
        return -EBADMSG;
    }
    if (len > MAX_AVCC_SIZE) {
        return -EFBIG;
    }
    uint8_t *data = malloc((size_t)len);
    if (data == NULL) {
        return -ENOMEM;
    }
    int ret = read_at(mp4, box->data, data, (size_t)len);
    if (ret != 0) {
        goto done;
    }
    track->nal_length_size = (data[4] & 3U) + 1U;
    if (data[0] != 1 || track->nal_length_size == 3) {
        ret = -EOPNOTSUPP;
        goto done;
    }
    ret = parse_parameter_sets(data, (size_t)len, NULL, &track->parameter_size, in_band);
    if (ret != 0 || track->parameter_size == 0) {
        goto done;
    }
    track->parameter_sets = malloc(track->parameter_size);
    if (track->parameter_sets == NULL) {
        ret = -ENOMEM;
        goto done;
    }
    ret = parse_parameter_sets(data, (size_t)len, track->parameter_sets, &track->parameter_size,
                               in_band);

done:
    free(data);
    return ret;
}

static bool descriptor(const uint8_t **data, const uint8_t **end, unsigned tag)
{
    const uint8_t *p = *data;
    if (p == *end || *p++ != tag) {
        return false;
    }
    size_t length = 0;
    for (unsigned i = 0; i < 4 && p < *end; i++) {
        uint8_t byte = *p++;
        length = (length << 7) | (byte & 0x7f);
        if ((byte & 0x80) == 0) {
            if (length > (size_t)(*end - p)) {
                return false;
            }
            *data = p;
            *end = p + length;
            return true;
        }
    }
    return false;
}

static int parse_aac(struct bili_mp4 *mp4, struct box entry, struct track *track)
{
    uint8_t data[128];
    int ret = read_box_data(mp4, &entry, 8, data, 2);
    if (ret != 0) {
        return ret;
    }
    uint32_t version = read_be(data, 2);
    if (version > 1) {
        return -EOPNOTSUPP;
    }
    size_t entry_size = version == 0 ? 28 : 44;
    if (entry.end - entry.data < entry_size) {
        return -EBADMSG;
    }

    struct box esds;
    entry.data += entry_size;
    ret = find_box(mp4, &entry, FOURCC('e', 's', 'd', 's'), &esds);
    if (ret == -ENOENT && version == 1) {
        struct box wave;
        ret = find_box(mp4, &entry, FOURCC('w', 'a', 'v', 'e'), &wave);
        if (ret == 0) {
            ret = find_box(mp4, &wave, FOURCC('e', 's', 'd', 's'), &esds);
        }
    }
    if (ret != 0) {
        return ret == -ENOENT ? -EOPNOTSUPP : ret;
    }
    uint64_t len = esds.end - esds.data;
    if (len <= 4 || len > sizeof(data)) {
        return -EOPNOTSUPP;
    }
    ret = read_box_data(mp4, &esds, 0, data, (size_t)len);
    if (ret != 0) {
        return ret;
    }

    const uint8_t *p = data + 4;
    const uint8_t *end = data + len;
    if (!descriptor(&p, &end, 3) || end - p < 3 || (p[2] & 0xe0) != 0) {
        return -EOPNOTSUPP;
    }
    p += 3;
    if (!descriptor(&p, &end, 4) || end - p < 13 || p[0] != 0x40 || (p[1] >> 2) != 5) {
        return -EOPNOTSUPP;
    }
    p += 13;
    if (!descriptor(&p, &end, 5) || end - p < 2) {
        return -EBADMSG;
    }
    uint32_t config = read_be(p, 2);
    unsigned rate = (config >> 7) & 15;
    unsigned channels = (config >> 3) & 15;
    static const uint32_t rates[] = {
        0, 0, 0, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000
    };
    if ((config >> 11) != 2 || (config & 7) != 0 || channels < 1 || channels > 2 ||
        rate >= sizeof(rates) / sizeof(rates[0]) || rates[rate] == 0) {
        return -EOPNOTSUPP;
    }
    track->audio = (struct bili_mp4_audio_info){rates[rate], channels};
    return 0;
}

static int parse_description(struct bili_mp4 *mp4, const struct box *stsd, struct track *track)
{
    uint8_t header[8];
    struct box entry;
    struct box avcc;
    int ret = read_box_data(mp4, stsd, 0, header, sizeof(header));
    if (ret != 0) {
        return ret;
    }
    if (header[0] != 0 || read_be(header + 4, 4) != 1) {
        return -EOPNOTSUPP;
    }
    ret = read_box(mp4, stsd->data + sizeof(header), stsd->end, &entry);
    if (ret != 0) {
        return ret;
    }
    if (mp4->audio_only) {
        return entry.type == FOURCC('m', 'p', '4', 'a') && entry.end == stsd->end ?
            parse_aac(mp4, entry, track) : -EOPNOTSUPP;
    }
    bool in_band = entry.type == FOURCC('a', 'v', 'c', '3');
    bool mjpeg = entry.type == FOURCC('j', 'p', 'e', 'g') ||
                 entry.type == FOURCC('m', 'j', 'p', 'g');
    if (entry.type != FOURCC('a', 'v', 'c', '1') && !in_band && !mjpeg) {
        return -EOPNOTSUPP;
    }

    const size_t visual_entry_size = 78;
    if (entry.end - entry.data < visual_entry_size || entry.end != stsd->end) {
        return -EBADMSG;
    }
    ret = read_box_data(mp4, &entry, 24, header, 4);
    if (ret != 0) {
        return ret;
    }
    track->info.width = read_be(header, 2);
    track->info.height = read_be(header + 2, 2);
    if (track->info.width == 0 || track->info.height == 0) {
        return -EBADMSG;
    }
    if (mjpeg) {
        track->info.codec = BILI_MP4_MJPEG;
        return 0;
    }
    entry.data += visual_entry_size;
    ret = find_box(mp4, &entry, FOURCC('a', 'v', 'c', 'C'), &avcc);
    if (ret != 0) {
        return ret == -ENOENT ? -EBADMSG : ret;
    }
    track->in_band_config = in_band;
    return parse_avcc(mp4, &avcc, in_band, track);
}

static int parse_timescale(const struct bili_mp4 *mp4, const struct box *mdhd, uint32_t *scale)
{
    uint8_t header[4];
    int ret = read_box_data(mp4, mdhd, 0, header, sizeof(header));
    if (ret != 0) {
        return ret;
    }
    if (header[0] > 1) {
        return -EOPNOTSUPP;
    }
    ret = read_box_data(mp4, mdhd, header[0] == 0 ? 12 : 20, header, sizeof(header));
    if (ret != 0) {
        return ret;
    }
    *scale = read_be(header, 4);
    return *scale == 0 ? -EBADMSG : 0;
}

static uint64_t to_ms(uint64_t ticks, uint32_t scale)
{
    uint64_t seconds = ticks / scale;
    uint64_t fraction = (ticks % scale) * 1000U / scale;
    if (seconds > (UINT64_MAX - fraction) / 1000U) {
        return UINT64_MAX;
    }
    return seconds * 1000U + fraction;
}

/* A single rate-1 edit is commonly used to trim AAC encoder priming. */
static void parse_audio_start(struct bili_mp4 *mp4, const struct box *trak, struct track *track)
{
    struct box edts, elst;
    uint8_t data[20];
    if (find_box(mp4, trak, FOURCC('e', 'd', 't', 's'), &edts) != 0 ||
        find_box(mp4, &edts, FOURCC('e', 'l', 's', 't'), &elst) != 0 ||
        read_box_data(mp4, &elst, 0, data, 8) != 0 ||
        data[0] > 1 || read_be(data + 4, 4) != 1) {
        return;
    }
    unsigned width = data[0] == 0 ? 4 : 8;
    if (read_box_data(mp4, &elst, 8, data, 2 * width + 4) != 0 ||
        read_be(data + 2 * width, 4) != 0x10000) {
        return;
    }
    uint64_t start = width == 4 ? read_be(data + width, 4) : read_be64(data + width);
    if (start <= INT32_MAX) {
        track->start_ms = (int64_t)to_ms(start, track->time_scale);
    }
}

static int parse_track(struct bili_mp4 *mp4, const struct box *trak, struct track *track)
{
    struct box mdia, child, mdhd, minf, stbl;
    uint8_t handler[4];
    int ret = find_box(mp4, trak, FOURCC('m', 'd', 'i', 'a'), &mdia);

    if (ret == 0) {
        ret = find_box(mp4, &mdia, FOURCC('h', 'd', 'l', 'r'), &child);
    }
    if (ret == 0) {
        ret = read_box_data(mp4, &child, 8, handler, sizeof(handler));
    }
    if (ret != 0) {
        return ret == -ENOENT ? -EBADMSG : ret;
    }
    uint32_t expected = mp4->audio_only ? FOURCC('s', 'o', 'u', 'n') : FOURCC('v', 'i', 'd', 'e');
    if (read_be(handler, sizeof(handler)) != expected) {
        return -EOPNOTSUPP;
    }

    ret = find_box(mp4, &mdia, FOURCC('m', 'd', 'h', 'd'), &mdhd);
    if (ret == 0) {
        ret = find_box(mp4, &mdia, FOURCC('m', 'i', 'n', 'f'), &minf);
    }
    if (ret == 0) {
        ret = find_box(mp4, &minf, FOURCC('s', 't', 'b', 'l'), &stbl);
    }
    if (ret != 0) {
        return ret == -ENOENT ? -EBADMSG : ret;
    }

    ret = parse_timescale(mp4, &mdhd, &track->time_scale);
    if (ret != 0) {
        return ret;
    }
    uint8_t time[8];
    ret = read_box_data(mp4, &mdhd, 0, time, 1);
    if (ret != 0) {
        return ret;
    }
    bool long_duration = time[0] == 1;
    ret = read_box_data(mp4, &mdhd, long_duration ? 24 : 16, time, long_duration ? 8 : 4);
    if (ret != 0) {
        return ret;
    }
    uint64_t duration = long_duration ? read_be64(time) : read_be(time, 4);
    track->info.duration_ms = to_ms(duration, track->time_scale);

    ret = find_box(mp4, &stbl, FOURCC('s', 't', 's', 'd'), &child);
    if (ret == 0) {
        ret = parse_description(mp4, &child, track);
    }
    if (ret != 0) {
        return ret == -ENOENT ? -EBADMSG : ret;
    }

    ret = find_box(mp4, &stbl, FOURCC('s', 't', 's', 'z'), &child);
    if (ret == -ENOENT) {
        ret = find_box(mp4, &stbl, FOURCC('s', 't', 'z', '2'), &child);
        return ret == 0 ? -EOPNOTSUPP : ret == -ENOENT ? -EBADMSG : ret;
    }
    if (ret == 0) {
        ret = parse_sizes(mp4, &child, track);
    }
    if (ret != 0) {
        return ret;
    }

    uint8_t chunk_stride = 4;
    ret = find_box(mp4, &stbl, FOURCC('s', 't', 'c', 'o'), &child);
    if (ret == -ENOENT) {
        chunk_stride = 8;
        ret = find_box(mp4, &stbl, FOURCC('c', 'o', '6', '4'), &child);
    }
    if (ret == 0) {
        ret = parse_table(mp4, &child, chunk_stride, 0, &track->chunks);
    }
    if (ret != 0 || track->chunks.count == 0) {
        return ret == 0 || ret == -ENOENT ? -EBADMSG : ret;
    }

    struct {
        uint32_t type;
        uint8_t stride;
        uint8_t max_version;
        bool optional;
        struct table *table;
    } tables[] = {
        {FOURCC('s', 't', 's', 'c'), 12, 0, false, &track->stsc},
        {FOURCC('s', 't', 't', 's'),  8, 0, false, &track->stts},
        {FOURCC('c', 't', 't', 's'),  8, 1, true,  &track->ctts},
        {FOURCC('s', 't', 's', 's'),  4, 0, true,  &track->stss},
    };
    for (size_t i = 0; i < sizeof(tables) / sizeof(tables[0]); i++) {
        ret = find_box(mp4, &stbl, tables[i].type, &child);
        if (ret == -ENOENT && tables[i].optional) {
            continue;
        }
        if (ret == 0) {
            ret = parse_table(mp4, &child, tables[i].stride, tables[i].max_version, tables[i].table);
        }
        if (ret != 0) {
            return ret == -ENOENT ? -EBADMSG : ret;
        }
        if ((!tables[i].optional && tables[i].table->count == 0) ||
            tables[i].table->count > track->info.sample_count) {
            return -EBADMSG;
        }
    }
    if (mp4->audio_only) {
        parse_audio_start(mp4, trak, track);
    }
    return 0;
}

static int open_track(const struct bili_mp4_reader *reader, struct bili_mp4 **out, bool audio)
{
    if (out == NULL) {
        return -EINVAL;
    }
    *out = NULL;
    if (reader == NULL || reader->read_at == NULL || reader->size == 0) {
        return -EINVAL;
    }
    struct bili_mp4 *mp4 = calloc(1, sizeof(*mp4));
    if (mp4 == NULL) {
        return -ENOMEM;
    }
    mp4->reader = *reader;
    mp4->audio_only = audio;
    mp4->boxes_left = MAX_BOXES;
    struct box moov = {0};
    int ret;
    for (uint64_t offset = 0; offset < reader->size;) {
        struct box box;
        ret = read_box(mp4, offset, reader->size, &box);
        if (ret != 0) {
            goto fail;
        }
        if (box.type == FOURCC('m', 'o', 'o', 'f')) {
            ret = -EOPNOTSUPP;
            goto fail;
        }
        if (box.type == FOURCC('m', 'o', 'o', 'v')) {
            if (moov.data != 0) {
                ret = -EBADMSG;
                goto fail;
            }
            moov = box;
        } else if (box.type == FOURCC('m', 'd', 'a', 't')) {
            if (mp4->mdat_count == MAX_MDATS) {
                ret = -EFBIG;
                goto fail;
            }
            mp4->mdats[mp4->mdat_count++] = (struct byte_range){box.data, box.end};
        }
        offset = box.end;
    }
    if (moov.data == 0 || mp4->mdat_count == 0) {
        ret = -EBADMSG;
        goto fail;
    }

    for (uint64_t offset = moov.data; offset < moov.end;) {
        struct box box;
        ret = read_box(mp4, offset, moov.end, &box);
        if (ret != 0) {
            goto fail;
        }
        if (box.type == FOURCC('t', 'r', 'a', 'k')) {
            ret = parse_track(mp4, &box, &mp4->track);
            if (ret == 0) {
                *out = mp4;
                return 0;
            }
            if (ret != -EOPNOTSUPP) {
                goto fail;
            }
            free(mp4->track.parameter_sets);
            memset(&mp4->track, 0, sizeof(mp4->track));
        }
        offset = box.end;
    }
    ret = -EOPNOTSUPP;

fail:
    bili_mp4_close(mp4);
    return ret;
}

int bili_mp4_open(const struct bili_mp4_reader *reader, struct bili_mp4 **out)
{
    return open_track(reader, out, false);
}

int bili_mp4_open_audio(const struct bili_mp4_reader *reader, struct bili_mp4 **out)
{
    return open_track(reader, out, true);
}

const struct bili_mp4_audio_info *bili_mp4_get_audio_info(const struct bili_mp4 *mp4)
{
    return mp4 != NULL && mp4->audio_only ? &mp4->track.audio : NULL;
}

void bili_mp4_close(struct bili_mp4 *mp4)
{
    if (mp4 != NULL) {
        free(mp4->track.parameter_sets);
        free(mp4);
    }
}

const struct bili_mp4_info *bili_mp4_get_info(const struct bili_mp4 *mp4)
{
    return mp4 == NULL ? NULL : &mp4->track.info;
}

static int next_chunk(const struct bili_mp4 *mp4, struct cursor *cursor)
{
    const struct track *track = &mp4->track;
    uint8_t data[12];
    int ret;

    cursor->chunk++;
    if (cursor->stsc_index < track->stsc.count) {
        ret = read_entry(mp4, &track->stsc, cursor->stsc_index, data);
        if (ret != 0) {
            return ret;
        }

        uint32_t first_chunk = read_be(data, 4);
        if (first_chunk < cursor->chunk || first_chunk > track->chunks.count) {
            return -EBADMSG;
        }
        if (first_chunk == cursor->chunk) {
            cursor->samples_per_chunk = read_be(data + 4, 4);
            if (read_be(data + 8, 4) != 1) {
                return -EOPNOTSUPP;
            }
            cursor->stsc_index++;
        }
    }
    if (cursor->samples_per_chunk == 0 ||
        cursor->samples_per_chunk > track->info.sample_count - cursor->sample) {
        return -EBADMSG;
    }

    ret = read_entry(mp4, &track->chunks, cursor->chunk - 1, data);
    if (ret != 0) {
        return ret;
    }
    cursor->chunk_remaining = cursor->samples_per_chunk;
    cursor->offset = track->chunks.stride == 4 ? read_be(data, 4) : read_be64(data);
    return 0;
}

static int update_timestamps(const struct bili_mp4 *mp4, struct cursor *cursor,
                             struct bili_mp4_sample *sample)
{
    const struct track *track = &mp4->track;
    uint8_t data[8];
    int ret;

    if (cursor->dts_remaining == 0) {
        ret = read_entry(mp4, &track->stts, cursor->stts_index, data);
        if (ret != 0) {
            return ret;
        }
        cursor->stts_index++;
        cursor->dts_remaining = read_be(data, 4);
        cursor->dts_delta = read_be(data + 4, 4);
        if (cursor->dts_remaining == 0 ||
            cursor->dts_remaining > track->info.sample_count - cursor->sample) {
            return -EBADMSG;
        }
    }
    if (track->ctts.data != 0) {
        if (cursor->pts_remaining == 0) {
            ret = read_entry(mp4, &track->ctts, cursor->ctts_index, data);
            if (ret != 0) {
                return ret;
            }
            cursor->ctts_index++;
            cursor->pts_remaining = read_be(data, 4);
            if (cursor->pts_remaining == 0 ||
                cursor->pts_remaining > track->info.sample_count - cursor->sample) {
                return -EBADMSG;
            }
            cursor->pts_offset = read_be(data + 4, 4);
            if (track->ctts.version == 1 && cursor->pts_offset > INT32_MAX) {
                cursor->pts_offset -= INT64_C(1) << 32;
            }
        }
        cursor->pts_remaining--;
    }

    sample->dts_ms = to_ms(cursor->dts, track->time_scale);
    /* The stsz sample count limit keeps the accumulated DTS and PTS in range. */
    int64_t pts = (int64_t)cursor->dts + cursor->pts_offset;
    sample->pts_ms = pts < 0 ? -(int64_t)to_ms((uint64_t)-pts, track->time_scale) :
                               (int64_t)to_ms((uint64_t)pts, track->time_scale);
    cursor->dts += cursor->dts_delta;
    cursor->dts_remaining--;
    return 0;
}

static int update_keyframe(const struct bili_mp4 *mp4, struct cursor *cursor,
                           struct bili_mp4_sample *sample)
{
    const struct table *stss = &mp4->track.stss;
    sample->keyframe = stss->data == 0;
    if (cursor->stss_index == stss->count) {
        return 0;
    }
    uint8_t data[4];
    int ret = read_entry(mp4, stss, cursor->stss_index, data);
    if (ret != 0) {
        return ret;
    }
    uint32_t sync_sample = read_be(data, 4);
    if (sync_sample < cursor->sample + 1 || sync_sample > mp4->track.info.sample_count) {
        return -EBADMSG;
    }
    sample->keyframe = sync_sample == cursor->sample + 1;
    if (sample->keyframe) {
        cursor->stss_index++;
    }
    return 0;
}

static int sample_size(const struct bili_mp4 *mp4, const struct cursor *cursor, uint32_t *size)
{
    const struct track *track = &mp4->track;
    *size = track->fixed_size;
    if (*size == 0) {
        uint8_t data[4];
        int ret = read_entry(mp4, &track->sizes, cursor->sample, data);
        if (ret != 0) {
            return ret;
        }
        *size = read_be(data, 4);
    }
    if (*size == 0) {
        return -EBADMSG;
    }
    if (*size > BILI_MP4_MAX_SAMPLE_SIZE) {
        return -EFBIG;
    }
    for (size_t i = 0; i < mp4->mdat_count; i++) {
        const struct byte_range *mdat = &mp4->mdats[i];
        if (cursor->offset >= mdat->start && cursor->offset < mdat->end &&
            *size <= mdat->end - cursor->offset) {
            return 0;
        }
    }
    return -EBADMSG;
}

static int read_sample_at(const struct bili_mp4 *mp4, uint64_t offset, void *buf, size_t len)
{
    if (mp4->reader.read_sample_at == NULL) {
        return read_at(mp4, offset, buf, len);
    }
    /* sample_size() validated this access unit against its mdat and the file size. */
    int ret = mp4->reader.read_sample_at(mp4->reader.ctx, offset, buf, len);
    return ret > 0 ? -EIO : ret;
}

static int parse_nals(const struct bili_mp4 *mp4, uint64_t offset, uint32_t bytes,
                      uint8_t *out, size_t capacity, size_t *size)
{
    const uint8_t length_size = mp4->track.nal_length_size;
    unsigned count = 0;
    size_t written = 0;

    while (bytes != 0) {
        if (bytes < length_size) {
            return -EBADMSG;
        }
        if (++count > MAX_NALS_PER_SAMPLE) {
            return -EFBIG;
        }
        uint8_t prefix[4];
        int ret = read_sample_at(mp4, offset, prefix, length_size);
        if (ret != 0) {
            return ret;
        }
        uint32_t nal_size = read_be(prefix, length_size);
        if (nal_size == 0 || nal_size > bytes - length_size) {
            return -EBADMSG;
        }
        if (out != NULL) {
            if (4U + nal_size > capacity - written) {
                return -EBADMSG;
            }
            memcpy(out + written, "\0\0\0\1", 4);
            ret = read_sample_at(mp4, offset + length_size, out + written + 4, nal_size);
            if (ret != 0) {
                return ret;
            }
        }
        written += 4 + nal_size;
        offset += length_size + nal_size;
        bytes -= length_size + nal_size;
    }
    *size = written;
    return 0;
}

bool bili_mp4_enable_video_resync(struct bili_mp4 *mp4)
{
    if (mp4 == NULL || mp4->audio_only || mp4->track.in_band_config ||
        mp4->track.parameter_size == 0) {
        return false;
    }
    mp4->repeat_video_config = true;
    return true;
}

static int convert_sample(const struct bili_mp4 *mp4, const struct cursor *cursor,
                          uint32_t bytes, uint8_t *buf, size_t capacity, size_t *required, bool keyframe)
{
    const struct track *track = &mp4->track;
    bool include_config = cursor->sample == 0 || (mp4->repeat_video_config && keyframe);
    size_t parameter_size = include_config ? track->parameter_size : 0;
    size_t payload_size = bytes;
    int ret;

    if (track->nal_length_size != 4) {
        ret = parse_nals(mp4, cursor->offset, bytes, NULL, 0, &payload_size);
        if (ret != 0) {
            return ret;
        }
    }
    *required = parameter_size + payload_size;
    if (*required > BILI_MP4_MAX_SAMPLE_SIZE) {
        return -EFBIG;
    }
    if (capacity < *required) {
        return -ENOBUFS;
    }
    if (parameter_size != 0) {
        memcpy(buf, track->parameter_sets, parameter_size);
    }
    buf += parameter_size;

    if (track->nal_length_size != 4) {
        size_t written;
        ret = parse_nals(mp4, cursor->offset, bytes, buf, payload_size, &written);
        if (ret != 0) {
            return ret;
        }
        return written == payload_size ? 0 : -EBADMSG;
    }
    ret = read_sample_at(mp4, cursor->offset, buf, bytes);
    if (ret != 0) {
        return ret;
    }
    unsigned count = 0;
    for (size_t offset = 0; offset < bytes;) {
        if (bytes - offset < 4) {
            return -EBADMSG;
        }
        if (++count > MAX_NALS_PER_SAMPLE) {
            return -EFBIG;
        }
        uint32_t nal_size = read_be(buf + offset, 4);
        if (nal_size == 0 || nal_size > bytes - offset - 4) {
            return -EBADMSG;
        }
        memcpy(buf + offset, "\0\0\0\1", 4);
        offset += 4 + nal_size;
    }
    return 0;
}

static int sample_info(const struct bili_mp4 *mp4, struct cursor *next,
                       struct bili_mp4_sample *sample, uint32_t *bytes)
{
    int ret = next->chunk_remaining == 0 ? next_chunk(mp4, next) : 0;
    if (ret == 0) {
        ret = update_timestamps(mp4, next, sample);
    }
    if (ret == 0) {
        ret = update_keyframe(mp4, next, sample);
    }
    if (ret == 0) {
        ret = sample_size(mp4, next, bytes);
    }
    if (mp4->audio_only || mp4->track.info.codec == BILI_MP4_MJPEG) {
        sample->pts_ms -= mp4->track.start_ms;
    }
    return ret;
}

static void advance_cursor(struct cursor *cursor, uint32_t bytes)
{
    cursor->offset += bytes;
    cursor->chunk_remaining--;
    cursor->sample++;
}

int bili_mp4_seek(struct bili_mp4 *mp4, int64_t pts_ms, int64_t *actual_pts)
{
    if (mp4 == NULL || actual_pts == NULL) {
        return -EINVAL;
    }
    struct cursor cursor = {0}, selected = {0};
    bool found = false;
    while (cursor.sample < mp4->track.info.sample_count) {
        struct cursor before = cursor;
        struct bili_mp4_sample sample = {0};
        uint32_t bytes;
        int ret = sample_info(mp4, &cursor, &sample, &bytes);
        if (ret != 0) {
            return ret;
        }
        if (sample.pts_ms > pts_ms && found) {
            break;
        }
        if (sample.keyframe && (!found || sample.pts_ms <= pts_ms)) {
            selected = before;
            *actual_pts = sample.pts_ms;
            found = true;
        }
        advance_cursor(&cursor, bytes);
    }
    if (!found) {
        return -EBADMSG;
    }
    mp4->cursor = selected;
    return 0;
}

int bili_mp4_next(struct bili_mp4 *mp4, uint8_t *buf, size_t capacity,
                  struct bili_mp4_sample *sample)
{
    if (mp4 == NULL || sample == NULL || (buf == NULL && capacity != 0)) {
        return -EINVAL;
    }
    *sample = (struct bili_mp4_sample){0};
    struct cursor next = mp4->cursor;
    if (next.sample == mp4->track.info.sample_count) {
        return 0;
    }

    uint32_t bytes;
    int ret = sample_info(mp4, &next, sample, &bytes);
    if (ret == 0) {
        if (mp4->audio_only || mp4->track.info.codec == BILI_MP4_MJPEG) {
            sample->size = bytes;
            ret = bytes > capacity ? -ENOBUFS : read_sample_at(mp4, next.offset, buf, bytes);
        } else {
            ret = convert_sample(mp4, &next, bytes, buf, capacity, &sample->size, sample->keyframe);
        }
    }
    if (ret != 0) {
        return ret;
    }

    advance_cursor(&next, bytes);
    mp4->cursor = next;
    return 1;
}
