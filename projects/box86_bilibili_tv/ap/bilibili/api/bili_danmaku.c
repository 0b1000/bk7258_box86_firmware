/* SPDX-License-Identifier: Apache-2.0 */
#include "bili_danmaku.h"

#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>

struct proto {
    const uint8_t *p;
    const uint8_t *end;
};

static bool varint(struct proto *input, uint64_t *value)
{
    *value = 0;
    for (unsigned shift = 0; shift < 64 && input->p != input->end; shift += 7) {
        uint8_t b = *input->p++;
        if (shift == 63 && b > 1) {
            return false;
        }
        *value |= (uint64_t)(b & 127) << shift;
        if (!(b & 128)) {
            return true;
        }
    }
    return false;
}

static bool take_bytes(struct proto *input, uint64_t size, struct proto *field)
{
    if (size > (uint64_t)(input->end - input->p)) {
        return false;
    }
    field->p = input->p;
    input->p += (size_t)size;
    field->end = input->p;
    return true;
}

static bool field_value(struct proto *input, unsigned wire, uint64_t *value, struct proto *field)
{
    switch (wire) {
    case 0:
        return varint(input, value);
    case 1:
        return take_bytes(input, 8, field);
    case 2:
        return varint(input, value) && take_bytes(input, *value, field);
    case 5:
        return take_bytes(input, 4, field);
    default:
        return false;
    }
}

static bool parse_item(struct bili_dm_segment *segment, struct proto input)
{
    struct bili_dm_item item = {.mode = BILI_DM_SCROLL, .color = 0xffffff};
    while (input.p != input.end) {
        uint64_t key, value = 0;
        struct proto field = {0};
        if (!varint(&input, &key) || key < 8 || key > UINT32_MAX ||
            !field_value(&input, key & 7, &value, &field)) {
            return false;
        }
        unsigned wire = key & 7;
        switch (key >> 3) {
        case 2:
            if (wire == 0 && value <= INT32_MAX) {
                item.time_ms = (uint32_t)value;
            }
            break;
        case 3:
            if (wire == 0) {
                item.mode = value <= 6 ? (uint8_t)value : 0;
            }
            break;
        case 5:
            if (wire == 0 && value <= 0xffffff) {
                item.color = (uint32_t)value;
            }
            break;
        case 7:
            if (wire == 2) {
                size_t length = field.end - field.p;
                if (length >= BILI_DM_TEXT_BYTES) {
                    length = BILI_DM_TEXT_BYTES - 1;
                    while (length > 0 && (field.p[length] & 0xc0) == 0x80) {
                        length--;
                    }
                }
                item.text_offset = (uint32_t)(field.p - segment->data);
                item.text_length = (uint8_t)length;
            }
            break;
        }
    }
    if (item.mode == 2 || item.mode == 3) {
        item.mode = BILI_DM_SCROLL;
    }
    if (item.text_length && segment->count < BILI_DM_MAX_ITEMS &&
        (item.mode == BILI_DM_SCROLL || item.mode == BILI_DM_TOP || item.mode == BILI_DM_BOTTOM)) {
        segment->items[segment->count++] = item;
    }
    return true;
}

static int compare_items(const void *left, const void *right)
{
    const struct bili_dm_item *a = left;
    const struct bili_dm_item *b = right;
    return (a->time_ms > b->time_ms) - (a->time_ms < b->time_ms);
}

int bili_dm_parse(struct bili_dm_segment *segment, size_t bytes)
{
    segment->count = 0;
    struct proto input = {segment->data, segment->data + bytes};
    while (input.p != input.end) {
        uint64_t key, value = 0;
        struct proto field = {0};
        if (!varint(&input, &key) || key < 8 || key > UINT32_MAX ||
            !field_value(&input, key & 7, &value, &field) ||
            (key == 10 && !parse_item(segment, field))) {
            segment->count = 0;
            return -EBADMSG;
        }
    }
    qsort(segment->items, segment->count, sizeof(segment->items[0]), compare_items);
    return 0;
}
