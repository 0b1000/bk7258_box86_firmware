/* SPDX-License-Identifier: Apache-2.0 */
#include "bili_font.h"
#include "bili_ui.h"
#include "bilibili/platform/storage/bili_sd.h"

#include <string.h>

#include <bk_posix.h>
#include <components/log.h>
#include <lv_vendor.h>
#include <mbedtls/sha256.h>
#include <os/mem.h>

#define FONT_PATH BILI_DATA_DIR "/fonts/bili-cjk-14.bin"
#define FONT_BYTES 4325616U
#define FONT_READ_CHUNK 8192U

LV_FONT_DECLARE(lv_font_bili_ui_zh)

static lv_font_t s_builtin_font;
static lv_font_t s_ui_font;
static lv_font_t *s_tf_font;

static const uint8_t s_font_sha256[32] = {
    0x20, 0xbd, 0x15, 0x4f, 0xa5, 0x5b, 0xff, 0x54,
    0xbb, 0xb5, 0x90, 0x8e, 0x29, 0x73, 0x6f, 0xfb,
    0x6b, 0x02, 0x30, 0xb2, 0xb4, 0xb1, 0x07, 0x8d,
    0xbf, 0x26, 0xc4, 0x2f, 0xd3, 0x92, 0x79, 0x0b,
};

void bili_font_init(void)
{
    s_builtin_font = lv_font_bili_ui_zh;
    s_builtin_font.fallback = LV_FONT_DEFAULT;
    if (s_tf_font == NULL) {
        s_ui_font = s_builtin_font;
    }
}

const lv_font_t *bili_font_get(void)
{
    return &s_ui_font;
}

static void show_font_status(const char *status)
{
    lv_vendor_disp_lock();
    bili_ui_set_boot_status(status);
    lv_vendor_disp_unlock();
    BK_LOGI("bili_font", "%s\r\n", status);
}

static bool read_font(uint8_t *data)
{
    int fd = open(FONT_PATH, O_RDONLY);
    if (fd < 0) {
        return false;
    }
    size_t offset = 0;
    while (offset < FONT_BYTES) {
        size_t count = LV_MIN(FONT_READ_CHUNK, FONT_BYTES - offset);
        ssize_t got = read(fd, data + offset, count);
        if (got <= 0) {
            break;
        }
        offset += (size_t)got;
    }
    close(fd);
    if (offset != FONT_BYTES) {
        return false;
    }

    /* The LVGL loader trusts the offsets in the file. Check the shipped
     * asset before handing it bytes from removable media. */
    show_font_status("正在检查字体");
    uint8_t digest[32];
    return mbedtls_sha256(data, FONT_BYTES, digest, 0) == 0 &&
           memcmp(digest, s_font_sha256, sizeof(digest)) == 0;
}

void bili_font_load(void)
{
    struct stat info;
    if (s_tf_font != NULL || bili_sd_mount() != 0 || stat(FONT_PATH, &info) != 0) {
        return;
    }
    if (!S_ISREG(info.st_mode) || info.st_size != FONT_BYTES) {
        BK_LOGW("bili_font", "Invalid TF font size\r\n");
        return;
    }

    show_font_status("正在读取字体");
    uint8_t *data = psram_malloc(FONT_BYTES);
    if (data == NULL) {
        BK_LOGW("bili_font", "No PSRAM for TF font file\r\n");
        return;
    }

    lv_font_t *font = NULL;
    if (read_font(data)) {
        show_font_status("正在加载字体");
        font = lv_binfont_create_from_buffer(data, FONT_BYTES);
    }
    psram_free(data);
    if (font == NULL) {
        BK_LOGW("bili_font", "Could not load TF bitmap font\r\n");
        return;
    }

    lv_vendor_disp_lock();
    s_tf_font = font;
    font->fallback = &s_builtin_font;
    s_ui_font = *font;
    bili_ui_refresh_font();
    lv_vendor_disp_unlock();
    BK_LOGI("bili_font", "TF font loaded (LVGL Binfont, 14 px, 4 bpp)\r\n");
}
