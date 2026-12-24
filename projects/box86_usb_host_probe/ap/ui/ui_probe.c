#include "ui_internal.h"

#include <stdio.h>

typedef struct {
    lv_obj_t *hero;
    lv_obj_t *state;
    lv_obj_t *dev;
    lv_obj_t *intf_lbl;
    lv_obj_t *hint_lbl;
    lv_obj_t *regs_lbl;
} ui_probe_ctx_t;

static ui_probe_ctx_t s_pr = {0};

void ui_probe_build(lv_obj_t *page)
{
    s_pr.hero = ui_make_card(page, 14, 6, 452, 92, 0x1E293B, 0x334155);
    s_pr.state = lv_label_create(s_pr.hero);
    lv_label_set_text(s_pr.state, "Waiting for USB Device...");
    lv_obj_set_style_text_font(s_pr.state, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(s_pr.state, lv_color_hex(0xF8FAFC), 0);
    lv_obj_set_pos(s_pr.state, 16, 14);

    s_pr.dev = lv_label_create(s_pr.hero);
    lv_obj_set_width(s_pr.dev, 420);
    lv_label_set_text(s_pr.dev, "Plug in U-Disk (MSC) or Xbox / HID Gamepad");
    lv_obj_set_style_text_font(s_pr.dev, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_pr.dev, lv_color_hex(0xCBD5E1), 0);
    lv_obj_set_pos(s_pr.dev, 16, 46);

    lv_obj_t *if_card = ui_make_card(page, 14, 108, 452, 152, 0x111827, 0x1F2937);
    lv_obj_t *if_hdr = lv_label_create(if_card);
    lv_label_set_text(if_hdr, "USB INTERFACES & DRIVERS");
    lv_obj_set_style_text_font(if_hdr, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(if_hdr, lv_color_hex(0x64748B), 0);
    lv_obj_set_pos(if_hdr, 14, 10);

    s_pr.intf_lbl = lv_label_create(if_card);
    lv_obj_set_width(s_pr.intf_lbl, 424);
    lv_label_set_long_mode(s_pr.intf_lbl, LV_LABEL_LONG_WRAP);
    lv_label_set_text(s_pr.intf_lbl, "(no device attached)");
    lv_obj_set_style_text_font(s_pr.intf_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_pr.intf_lbl, lv_color_hex(0xE2E8F0), 0);
    lv_obj_set_pos(s_pr.intf_lbl, 14, 34);

    s_pr.hint_lbl = lv_label_create(if_card);
    lv_obj_set_width(s_pr.hint_lbl, 424);
    lv_label_set_text(s_pr.hint_lbl, "Auto-switches to MSC or Gamepad page on plug-in.");
    lv_obj_set_style_text_font(s_pr.hint_lbl, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(s_pr.hint_lbl, lv_color_hex(0x38BDF8), 0);
    lv_obj_set_pos(s_pr.hint_lbl, 14, 124);

    lv_obj_t *reg_card = ui_make_card(page, 14, 270, 452, 96, 0x111827, 0x1F2937);
    lv_obj_t *reg_hdr = lv_label_create(reg_card);
    lv_label_set_text(reg_hdr, "MUSB HOST REGISTERS");
    lv_obj_set_style_text_font(reg_hdr, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(reg_hdr, lv_color_hex(0x64748B), 0);
    lv_obj_set_pos(reg_hdr, 14, 10);

    s_pr.regs_lbl = lv_label_create(reg_card);
    lv_obj_set_width(s_pr.regs_lbl, 424);
    lv_label_set_long_mode(s_pr.regs_lbl, LV_LABEL_LONG_WRAP);
    lv_label_set_text(s_pr.regs_lbl, "DEVCTL=--  POWER=--\nFADDR=--  FRAME=--  GSTAT=--");
    lv_obj_set_style_text_font(s_pr.regs_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_pr.regs_lbl, lv_color_hex(0x94A3B8), 0);
    lv_obj_set_pos(s_pr.regs_lbl, 14, 34);

    ui_make_btn(page, 14, 378, 144, 42, "Reopen Host", 0x2563EB, ui_reopen_host_cb, NULL);
    ui_make_btn(page, 168, 378, 144, 42, "Open MSC", 0x0284C7, ui_tab_click_cb, (void *)(intptr_t)APP_PAGE_MSC);
    ui_make_btn(page, 322, 378, 144, 42, "Open Gamepad", 0x0D9488, ui_tab_click_cb, (void *)(intptr_t)APP_PAGE_GAMEPAD);
}

void ui_probe_refresh(const usb_probe_info_t *pr)
{
    if (!pr->connected) {
        lv_obj_set_style_bg_color(s_pr.hero, lv_color_hex(0x1E293B), 0);
        lv_obj_set_style_border_color(s_pr.hero, lv_color_hex(0x334155), 0);
        lv_label_set_text(s_pr.state, pr->usb_open ? "Waiting for USB Device..." : "USB Host Closed");
        lv_label_set_text(s_pr.dev, "Plug in U-Disk (MSC) or Xbox / HID Gamepad");
        lv_label_set_text(s_pr.intf_lbl, "(no device attached)");
        lv_label_set_text(s_pr.hint_lbl, "Auto-switches to MSC or Gamepad page on plug-in.");
    } else {
        uint32_t bg = 0x1E3A5F, bd = 0x38BDF8;
        const char *st = "USB Device Connected";
        if (pr->is_msc) {
            bg = 0x0C4A6E;
            bd = 0x38BDF8;
            st = "U-Disk (MSC) Ready";
        } else if (pr->is_gamepad) {
            bg = 0x064E3B;
            bd = 0x22C55E;
            st = "Gamepad Connected";
        } else {
            bg = 0x451A03;
            bd = 0xF59E0B;
            st = "USB Device (Unbound)";
        }
        lv_obj_set_style_bg_color(s_pr.hero, lv_color_hex(bg), 0);
        lv_obj_set_style_border_color(s_pr.hero, lv_color_hex(bd), 0);
        lv_label_set_text(s_pr.state, st);
        lv_label_set_text_fmt(s_pr.dev,
                              "VID:PID %04x:%04x  |  %s  |  Addr %u  |  bcdUSB %04x",
                              pr->vid, pr->pid, ui_speed_str(pr->speed), pr->addr, pr->bcd_usb);

        char buf[256];
        size_t pos = 0;
        uint8_t n = pr->num_if;
        if (n > MAX_PROBE_INTFS) {
            n = MAX_PROBE_INTFS;
        }
        for (uint8_t i = 0; i < n && pos + 64 < sizeof(buf); i++) {
            const usb_probe_intf_t *f = &pr->intfs[i];
            pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos,
                                    "IF[%u]: %02x/%02x/%02x  drv=%-7s  IN=%02x OUT=%02x\n",
                                    i, f->cls, f->sub, f->proto,
                                    f->drv[0] ? f->drv : "(none)", f->ep_in, f->ep_out);
        }
        if (pos == 0) {
            snprintf(buf, sizeof(buf), "(no interfaces)");
        }
        lv_label_set_text(s_pr.intf_lbl, buf);

        if (pr->is_gamepad && pr->vid == 0x20bc && pr->intfs[0].cls == 0x03) {
            lv_label_set_text(s_pr.hint_lbl, "HID mode (no rumble). Replug pad for XInput (ff/5d/01).");
        } else if (pr->is_msc) {
            lv_label_set_text(s_pr.hint_lbl, "Tap 'Open MSC' to inspect sector 0 & FatFs files.");
        } else if (pr->is_gamepad) {
            lv_label_set_text(s_pr.hint_lbl, "Tap 'Open Gamepad' for sticks, triggers & 17 buttons.");
        } else {
            lv_label_set_text(s_pr.hint_lbl, "Unsupported USB class for auto-routing.");
        }
    }

    lv_label_set_text_fmt(s_pr.regs_lbl,
                          "DEVCTL=0x%02x (FS=%d LS=%d VBUS=%d HOST=%d SES=%d)\n"
                          "POWER =0x%02x (HS=%d HSEN=%d RST=%d)   FADDR=%u   FRM=%u\n"
                          "GSTAT =0x%08x   CFG=0x%08x",
                          pr->devctl, !!(pr->devctl & 0x40), !!(pr->devctl & 0x20),
                          (pr->devctl >> 3) & 3, !!(pr->devctl & 4), !!(pr->devctl & 1),
                          pr->power, !!(pr->power & 0x10), !!(pr->power & 0x20), !!(pr->power & 0x08),
                          (unsigned)pr->faddr, (unsigned)pr->frame,
                          (unsigned)pr->gstat, (unsigned)pr->cfg);
}
