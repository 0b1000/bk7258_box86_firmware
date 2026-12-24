#include "ui_internal.h"

#include <stdio.h>

extern void app_usb_request_action(int action);

typedef struct {
    lv_obj_t *hero;
    lv_obj_t *title;
    lv_obj_t *meta;
    lv_obj_t *check;
    lv_obj_t *list_lbl;
} ui_msc_ctx_t;

static ui_msc_ctx_t s_msc = {0};

static void msc_reprobe_cb(lv_event_t *e)
{
    (void)e;
    app_usb_request_action(2);
}

static void fmt_size(uint32_t bytes, char *out, size_t out_sz)
{
    if (bytes >= 1024U * 1024U) {
        uint32_t mb10 = (uint32_t)(((uint64_t)bytes * 10ULL) / (1024U * 1024U));
        snprintf(out, out_sz, "%u.%uM", (unsigned)(mb10 / 10), (unsigned)(mb10 % 10));
    } else if (bytes >= 1024U) {
        uint32_t kb10 = (uint32_t)(((uint64_t)bytes * 10ULL) / 1024U);
        snprintf(out, out_sz, "%u.%uK", (unsigned)(kb10 / 10), (unsigned)(kb10 % 10));
    } else {
        snprintf(out, out_sz, "%uB", (unsigned)bytes);
    }
}

void ui_msc_build(lv_obj_t *page)
{
    s_msc.hero = ui_make_card(page, 14, 6, 452, 98, 0x111827, 0x1F2937);
    s_msc.title = lv_label_create(s_msc.hero);
    lv_label_set_text(s_msc.title, "No U-Disk Attached");
    lv_obj_set_style_text_font(s_msc.title, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_msc.title, lv_color_hex(0xF8FAFC), 0);
    lv_obj_set_pos(s_msc.title, 16, 12);

    s_msc.meta = lv_label_create(s_msc.hero);
    lv_obj_set_width(s_msc.meta, 420);
    lv_label_set_text(s_msc.meta, "Plug in a USB flash drive to inspect capacity & FatFs.");
    lv_obj_set_style_text_font(s_msc.meta, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_msc.meta, lv_color_hex(0x94A3B8), 0);
    lv_obj_set_pos(s_msc.meta, 16, 42);

    s_msc.check = lv_label_create(s_msc.hero);
    lv_obj_set_width(s_msc.check, 420);
    lv_label_set_text(s_msc.check, "Sector 0: --    FatFs 2:: --");
    lv_obj_set_style_text_font(s_msc.check, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_msc.check, lv_color_hex(0x38BDF8), 0);
    lv_obj_set_pos(s_msc.check, 16, 66);

    lv_obj_t *list_card = ui_make_card(page, 14, 114, 452, 254, 0x111827, 0x1F2937);
    lv_obj_t *lhdr = lv_label_create(list_card);
    lv_label_set_text(lhdr, "ROOT DIRECTORY (2:/)");
    lv_obj_set_style_text_font(lhdr, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(lhdr, lv_color_hex(0x64748B), 0);
    lv_obj_set_pos(lhdr, 14, 10);

    lv_obj_t *scroll = lv_obj_create(list_card);
    lv_obj_set_size(scroll, 432, 214);
    lv_obj_set_pos(scroll, 10, 32);
    lv_obj_set_style_bg_opa(scroll, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(scroll, 0, 0);
    lv_obj_set_style_pad_all(scroll, 4, 0);
    lv_obj_set_scroll_dir(scroll, LV_DIR_VER);

    s_msc.list_lbl = lv_label_create(scroll);
    lv_obj_set_width(s_msc.list_lbl, 412);
    lv_label_set_long_mode(s_msc.list_lbl, LV_LABEL_LONG_WRAP);
    lv_label_set_text(s_msc.list_lbl, "(waiting for U-Disk mount...)");
    lv_obj_set_style_text_font(s_msc.list_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_msc.list_lbl, lv_color_hex(0xE2E8F0), 0);

    ui_make_btn(page, 14, 378, 220, 42, "Re-probe MSC", 0x0284C7, msc_reprobe_cb, NULL);
    ui_make_btn(page, 246, 378, 220, 42, "Reopen Host", 0x2563EB, ui_reopen_host_cb, NULL);
}

void ui_msc_refresh(const usb_msc_info_t *m)
{
    if (!m->ready) {
        lv_obj_set_style_border_color(s_msc.hero, lv_color_hex(0x1F2937), 0);
        lv_label_set_text(s_msc.title, "No U-Disk Attached");
        lv_label_set_text(s_msc.meta, "Plug in a USB flash drive to inspect capacity & FatFs.");
        lv_label_set_text(s_msc.check, "Sector 0: --    FatFs 2:: --");
        lv_label_set_text(s_msc.list_lbl, "(waiting for U-Disk mount...)");
        return;
    }

    lv_obj_set_style_border_color(s_msc.hero, lv_color_hex(0x0284C7), 0);
    lv_label_set_text_fmt(s_msc.title, "U-Disk  %u MB", (unsigned)m->cap_mb);
    lv_label_set_text_fmt(s_msc.meta,
                          "VID:PID %04x:%04x  |  %s  |  %u x %u B  |  /dev/sda",
                          m->vid, m->pid, ui_speed_str(m->speed),
                          (unsigned)m->blocks, (unsigned)m->block_size);

    if (!m->probed) {
        lv_label_set_text(s_msc.check, "Probing sector 0 & FatFs 2:/ ...");
        lv_label_set_text(s_msc.list_lbl, "(reading...)");
        return;
    }

    bool sig_ok = (m->sec0_ret == 0 && m->sig0 == 0x55 && m->sig1 == 0xAA);
    lv_label_set_text_fmt(s_msc.check, "Sector 0: %s (%02x %02x)   |   FatFs 2: %s (%d)",
                          sig_ok ? "OK" : "ERR", m->sig0, m->sig1,
                          (m->fatfs_mount_ret == 0) ? "OK" : "ERR", m->fatfs_mount_ret);

    if (m->fatfs_mount_ret != 0 || m->fatfs_dir_ret != 0) {
        lv_label_set_text_fmt(s_msc.list_lbl, "FatFs error: mount=%d opendir=%d",
                              m->fatfs_mount_ret, m->fatfs_dir_ret);
        return;
    }
    if (m->entry_count == 0) {
        lv_label_set_text(s_msc.list_lbl, "(empty directory)");
        return;
    }

    static char list_buf[1024];
    size_t pos = 0;
    for (uint8_t i = 0; i < m->entry_count && pos + 64 < sizeof(list_buf); i++) {
        const usb_msc_entry_t *e = &m->entries[i];
        if (e->is_dir) {
            pos += (size_t)snprintf(list_buf + pos, sizeof(list_buf) - pos,
                                    "[DIR ] %s/\n", e->name);
        } else {
            char sz[16];
            fmt_size(e->size, sz, sizeof(sz));
            pos += (size_t)snprintf(list_buf + pos, sizeof(list_buf) - pos,
                                    "[FILE] %s  (%s)\n", e->name, sz);
        }
    }
    lv_label_set_text(s_msc.list_lbl, list_buf);
}
