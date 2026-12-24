#include "bk_private/bk_init.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <components/system.h>
#include <os/os.h>
#include <components/shell_task.h>
#include <modules/pm.h>
#include <driver/pwr_clk.h>
#include <driver/gpio.h>
#include "cli.h"
#include "components/media_types.h"
#include "driver/drv_tp.h"
#if CONFIG_LVGL
#include "lvgl.h"
#include "lv_vendor.h"
#endif
#include "media_service.h"
#include "components/bk_display.h"
#include <components/usb.h>
#include <components/cherryusb/usbh_core.h>
#include <components/cherryusb/usbh_msc.h>
#include "ff.h"
#include "diskio.h"
#include "lcd_box86.h"
#include "lcd_backlight.h"
#include "tp_chsc5xxx.h"
#include "app_ui.h"
#include "usb_gamepad.h"

#define TAG "box86_usbh"

#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

/* Non-destructive MUSB / BK7258 wrapper registers (do NOT read 0x0A IS, it clears IRQs). */
#define MUSB_REG_B(off) (*((volatile uint8_t *)(SOC_USB_REG_BASE + (off))))
#define MUSB_REG_H(off) (*((volatile uint16_t *)(SOC_USB_REG_BASE + (off))))
#define MUSB_REG_W(off) (*((volatile uint32_t *)(SOC_USB_REG_BASE + (off))))

#define MUSB_OFF_FADDR       0x00
#define MUSB_OFF_POWER       0x01
#define MUSB_OFF_IE          0x0B
#define MUSB_OFF_FRAME       0x0C
#define MUSB_OFF_DEVCTL      0x60
#define MUSB_OFF_USR_DEVID   0x700
#define MUSB_OFF_USR_VERID   0x704
#define MUSB_OFF_USR_RSTEN   0x708
#define MUSB_OFF_USR_GSTAT   0x70C
#define MUSB_OFF_USR_CFG     0x710

extern struct usbh_msc *current_msc_class;

static bk_display_rgb_ctlr_config_t s_rgb_ctlr_config = {
    .lcd_device = &lcd_device_box86,
    .clk_pin = -1,
    .cs_pin = -1,
    .sda_pin = -1,
    .rst_pin = -1,
};

static volatile bool s_usb_opened = false;
static volatile bool s_dev_mounted = false;
static volatile bool s_need_msc_probe = false;
static volatile int s_pending_action = 0;
static uint8_t s_sector0_buf[512] __attribute__((aligned(32)));
static FATFS *s_udisk_fs = NULL;
static beken_thread_t s_mon_thread = NULL;

static usb_probe_info_t s_probe_info = {0};
static usb_msc_info_t s_msc_info = {0};

static const char *usb_speed_str(uint8_t speed)
{
    switch (speed) {
    case USB_SPEED_LOW:  return "LS (1.5M)";
    case USB_SPEED_FULL: return "FS (12M)";
    case USB_SPEED_HIGH: return "HS (480M)";
    default:             return "UNKNOWN";
    }
}

static void dump_musb_regs(const char *reason)
{
    uint8_t faddr = MUSB_REG_B(MUSB_OFF_FADDR);
    uint8_t power = MUSB_REG_B(MUSB_OFF_POWER);
    uint8_t ie = MUSB_REG_B(MUSB_OFF_IE);
    uint16_t frame = MUSB_REG_H(MUSB_OFF_FRAME);
    uint8_t devctl = MUSB_REG_B(MUSB_OFF_DEVCTL);
    uint32_t devid = MUSB_REG_W(MUSB_OFF_USR_DEVID);
    uint32_t verid = MUSB_REG_W(MUSB_OFF_USR_VERID);
    uint32_t rsten = MUSB_REG_W(MUSB_OFF_USR_RSTEN);
    uint32_t gstat = MUSB_REG_W(MUSB_OFF_USR_GSTAT);
    uint32_t cfg = MUSB_REG_W(MUSB_OFF_USR_CFG);

    LOGI("[%s] POWER=0x%02x(HS=%d,HSEN=%d,RST=%d,SUSP=%d) DEVCTL=0x%02x(BDEV=%d,FS=%d,LS=%d,VBUS=%d,HOST=%d,SES=%d) FADDR=%u FRAME=%u IE=0x%02x\r\n",
         reason,
         power, !!(power & 0x10), !!(power & 0x20), !!(power & 0x08), !!(power & 0x02),
         devctl, !!(devctl & 0x80), !!(devctl & 0x40), !!(devctl & 0x20),
         (devctl >> 3) & 0x03, !!(devctl & 0x04), !!(devctl & 0x01),
         (unsigned)faddr, (unsigned)frame, ie);
    LOGI("[%s] USR ID=0x%08x VER=0x%08x RSTEN=0x%08x GSTAT=0x%08x CFG=0x%08x mounted=%d msc_ready=%d\r\n",
         reason, (unsigned)devid, (unsigned)verid, (unsigned)rsten,
         (unsigned)gstat, (unsigned)cfg, (int)s_dev_mounted, (int)usbh_ms_media_get_status());

    s_probe_info.usb_open = s_usb_opened;
    s_probe_info.faddr = faddr;
    s_probe_info.power = power;
    s_probe_info.ie = ie;
    s_probe_info.devctl = devctl;
    s_probe_info.frame = frame;
    s_probe_info.gstat = gstat;
    s_probe_info.cfg = cfg;
    app_ui_update_probe(&s_probe_info);
}

void usbh_device_mount_done_callback(struct usbh_hubport *hport)
{
    s_dev_mounted = true;
    LOGI("=== USB DEVICE MOUNT DONE ===\r\n");
    LOGI("port=%u addr=%u speed=%s VID:PID=%04x:%04x bcdUSB=%04x class=%02x/%02x/%02x mps0=%u num_cfg=%u num_if=%u\r\n",
         hport->port, hport->dev_addr, usb_speed_str(hport->speed),
         hport->device_desc.idVendor, hport->device_desc.idProduct,
         hport->device_desc.bcdUSB,
         hport->device_desc.bDeviceClass,
         hport->device_desc.bDeviceSubClass,
         hport->device_desc.bDeviceProtocol,
         hport->device_desc.bMaxPacketSize0,
         hport->device_desc.bNumConfigurations,
         hport->config.config_desc.bNumInterfaces);

    memset(&s_probe_info, 0, sizeof(s_probe_info));
    s_probe_info.usb_open = s_usb_opened;
    s_probe_info.connected = true;
    s_probe_info.port = hport->port;
    s_probe_info.addr = hport->dev_addr;
    s_probe_info.speed = hport->speed;
    s_probe_info.vid = hport->device_desc.idVendor;
    s_probe_info.pid = hport->device_desc.idProduct;
    s_probe_info.bcd_usb = hport->device_desc.bcdUSB;
    s_probe_info.dev_cls = hport->device_desc.bDeviceClass;
    s_probe_info.dev_sub = hport->device_desc.bDeviceSubClass;
    s_probe_info.dev_proto = hport->device_desc.bDeviceProtocol;
    s_probe_info.num_if = hport->config.config_desc.bNumInterfaces;

    bool has_msc = false;
    bool has_gp = false;
    for (uint8_t i = 0; i < hport->config.config_desc.bNumInterfaces; i++) {
        struct usbh_interface *intf = &hport->config.intf[i];
        struct usb_interface_descriptor *id = &intf->altsetting[0].intf_desc;
        const char *drv = (intf->class_driver && intf->class_driver->driver_name)
                              ? intf->class_driver->driver_name
                              : "(none)";
        LOGI("  IF[%u]: class=%02x/%02x/%02x eps=%u drv=%s dev=%s\r\n",
             i, id->bInterfaceClass, id->bInterfaceSubClass, id->bInterfaceProtocol,
             id->bNumEndpoints, drv, intf->devname[0] ? intf->devname : "(none)");
        if (strcmp(drv, "msc") == 0) has_msc = true;
        if (strcmp(drv, "xinput") == 0 || strcmp(drv, "hid_gp") == 0) has_gp = true;
        if (i < MAX_PROBE_INTFS) {
            usb_probe_intf_t *pi = &s_probe_info.intfs[i];
            pi->cls = id->bInterfaceClass;
            pi->sub = id->bInterfaceSubClass;
            pi->proto = id->bInterfaceProtocol;
            pi->eps = id->bNumEndpoints;
            snprintf(pi->drv, sizeof(pi->drv), "%s", drv);
            for (uint8_t e = 0; e < id->bNumEndpoints; e++) {
                uint8_t ea = intf->altsetting[0].ep[e].ep_desc.bEndpointAddress;
                if ((ea & 0x80) && pi->ep_in == 0) pi->ep_in = ea;
                if (!(ea & 0x80) && pi->ep_out == 0) pi->ep_out = ea;
            }
        }
    }

    s_probe_info.is_msc = has_msc && usbh_ms_media_get_status();
    s_probe_info.is_gamepad = has_gp;
    app_ui_update_probe(&s_probe_info);

    usb_gamepad_on_mount(hport);

    if (usbh_ms_media_get_status() && current_msc_class != NULL) {
        uint64_t cap_mb = ((uint64_t)current_msc_class->blocknum * current_msc_class->blocksize) / (1024ULL * 1024ULL);
        LOGI("MSC ready: blocks=%u blocksize=%u (~%u MB)\r\n",
             (unsigned)current_msc_class->blocknum,
             (unsigned)current_msc_class->blocksize,
             (unsigned)cap_mb);
        memset(&s_msc_info, 0, sizeof(s_msc_info));
        s_msc_info.ready = true;
        s_msc_info.probed = false;
        s_msc_info.vid = hport->device_desc.idVendor;
        s_msc_info.pid = hport->device_desc.idProduct;
        s_msc_info.speed = hport->speed;
        s_msc_info.blocks = current_msc_class->blocknum;
        s_msc_info.block_size = current_msc_class->blocksize;
        s_msc_info.cap_mb = (uint32_t)cap_mb;
        app_ui_update_msc(&s_msc_info);
        s_need_msc_probe = true;
        app_ui_request_page(APP_PAGE_MSC);
    } else if (has_gp) {
        app_ui_request_page(APP_PAGE_GAMEPAD);
    } else {
        app_ui_request_page(APP_PAGE_PROBE);
    }
}

void usbh_device_unmount_done_callback(struct usbh_hubport *hport)
{
    usb_gamepad_on_unmount(hport);
    s_dev_mounted = false;
    s_need_msc_probe = false;
    LOGW("=== USB DEVICE UNMOUNTED (port=%u addr=%u) ===\r\n",
         hport ? hport->port : 0, hport ? hport->dev_addr : 0);

    s_probe_info.connected = false;
    s_probe_info.is_msc = false;
    s_probe_info.is_gamepad = false;
    s_probe_info.num_if = 0;
    app_ui_update_probe(&s_probe_info);

    memset(&s_msc_info, 0, sizeof(s_msc_info));
    app_ui_update_msc(&s_msc_info);

    app_ui_request_page(APP_PAGE_PROBE);
}

static void probe_msc_and_fatfs(void)
{
    if (!usbh_ms_media_get_status() || current_msc_class == NULL) {
        LOGW("MSC probe skipped: media not ready\r\n");
        return;
    }

    uint32_t blknum = current_msc_class->blocknum;
    uint32_t blksz = current_msc_class->blocksize;
    uint64_t cap_mb = ((uint64_t)blknum * blksz) / (1024ULL * 1024ULL);

    memset(s_sector0_buf, 0, sizeof(s_sector0_buf));
    int rret = usbh_device_read(0, s_sector0_buf, 1);
    LOGI("MSC read sector 0 ret=%d sig=%02x %02x\r\n",
         rret, s_sector0_buf[510], s_sector0_buf[511]);
    if (rret == 0) {
        LOGI("  sec0[0..15]: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\r\n",
             s_sector0_buf[0], s_sector0_buf[1], s_sector0_buf[2], s_sector0_buf[3],
             s_sector0_buf[4], s_sector0_buf[5], s_sector0_buf[6], s_sector0_buf[7],
             s_sector0_buf[8], s_sector0_buf[9], s_sector0_buf[10], s_sector0_buf[11],
             s_sector0_buf[12], s_sector0_buf[13], s_sector0_buf[14], s_sector0_buf[15]);
    }

    s_msc_info.ready = true;
    s_msc_info.probed = true;
    s_msc_info.blocks = blknum;
    s_msc_info.block_size = (uint16_t)blksz;
    s_msc_info.cap_mb = (uint32_t)cap_mb;
    s_msc_info.sec0_ret = rret;
    s_msc_info.sig0 = s_sector0_buf[510];
    s_msc_info.sig1 = s_sector0_buf[511];
    s_msc_info.entry_count = 0;

    char path[8];
    snprintf(path, sizeof(path), "%d:", DISK_NUMBER_UDISK);
    if (s_udisk_fs == NULL) {
        s_udisk_fs = os_malloc(sizeof(FATFS));
    }
    if (s_udisk_fs == NULL) {
        LOGE("malloc FATFS failed\r\n");
        s_msc_info.fatfs_mount_ret = -1;
        app_ui_update_msc(&s_msc_info);
        return;
    }

    FRESULT fr = f_mount(s_udisk_fs, path, 1);
    LOGI("f_mount(%s) => %d\r\n", path, (int)fr);
    s_msc_info.fatfs_mount_ret = (int)fr;
    s_msc_info.fatfs_dir_ret = -1;

    if (fr == FR_OK) {
        DIR dir;
        FILINFO fno;
        FRESULT dfr = f_opendir(&dir, path);
        LOGI("f_opendir(%s) => %d\r\n", path, (int)dfr);
        s_msc_info.fatfs_dir_ret = (int)dfr;
        if (dfr == FR_OK) {
            int files_found = 0;
            while (files_found < MAX_MSC_ENTRIES) {
                dfr = f_readdir(&dir, &fno);
                if (dfr != FR_OK || fno.fname[0] == 0) {
                    break;
                }
                usb_msc_entry_t *e = &s_msc_info.entries[files_found];
                snprintf(e->name, sizeof(e->name), "%s", fno.fname);
                e->size = (uint32_t)fno.fsize;
                e->is_dir = (fno.fattrib & AM_DIR) != 0;
                LOGI("  [%s] %s (%lu B)\r\n",
                     e->is_dir ? "DIR " : "FILE",
                     e->name, (unsigned long)e->size);
                files_found++;
            }
            s_msc_info.entry_count = (uint8_t)files_found;
            f_closedir(&dir);
        }
    }
    app_ui_update_msc(&s_msc_info);
}

static void usb_host_open(void)
{
    if (s_usb_opened) {
        LOGW("USB host already open\r\n");
        return;
    }
    bk_pm_module_vote_cpu_freq(PM_DEV_ID_USB_1, PM_CPU_FRQ_480M);
    bk_err_t ret = bk_usb_open(USB_HOST_MODE);
    LOGI("bk_usb_open(USB_HOST_MODE) => %d\r\n", ret);
    if (ret == BK_OK) {
        s_usb_opened = true;
    }
    dump_musb_regs("after_open");
}

static void usb_host_close(void)
{
    if (!s_usb_opened) {
        return;
    }
    if (s_udisk_fs != NULL) {
        char path[8];
        snprintf(path, sizeof(path), "%d:", DISK_NUMBER_UDISK);
        f_mount(NULL, path, 0);
    }
    bk_err_t ret = bk_usb_close();
    LOGI("bk_usb_close() => %d\r\n", ret);
    s_usb_opened = false;
    usb_gamepad_on_unmount(NULL);
    s_dev_mounted = false;
    s_need_msc_probe = false;
    s_probe_info.usb_open = false;
    s_probe_info.connected = false;
    s_probe_info.is_msc = false;
    s_probe_info.is_gamepad = false;
    app_ui_update_probe(&s_probe_info);
    memset(&s_msc_info, 0, sizeof(s_msc_info));
    app_ui_update_msc(&s_msc_info);
    app_ui_request_page(APP_PAGE_PROBE);
}

void app_usb_request_action(int action)
{
    s_pending_action = action;
}

static void usb_monitor_task(void *arg)
{
    (void)arg;
    uint32_t tick = 0;
    uint8_t last_devctl = 0xFF;
    uint8_t last_power = 0xFF;

    usb_gamepad_register_drivers();
    rtos_delay_milliseconds(500);
    LOGI("Opening USB Host mode automatically (VBAT_CTRL_GPIO=0x%02x)...\r\n",
         (unsigned)CONFIG_USB_VBAT_CONTROL_GPIO_ID);
    usb_host_open();

    uint32_t last_mon_ms = 0;
    while (1) {
        if (s_pending_action == 1) {
            s_pending_action = 0;
            usb_host_close();
            rtos_delay_milliseconds(300);
            usb_host_open();
            last_devctl = 0xFF;
        } else if (s_pending_action == 2) {
            s_pending_action = 0;
            probe_msc_and_fatfs();
        }

        if (s_need_msc_probe) {
            s_need_msc_probe = false;
            rtos_delay_milliseconds(150);
            probe_msc_and_fatfs();
        }

        usb_gamepad_poll();

        uint32_t now = rtos_get_time();
        if (s_usb_opened && (now - last_mon_ms) >= 1000) {
            last_mon_ms = now;
            uint8_t devctl = MUSB_REG_B(MUSB_OFF_DEVCTL);
            uint8_t power = MUSB_REG_B(MUSB_OFF_POWER);
            if (devctl != last_devctl || power != last_power || tick < 5 || (tick % 10 == 0)) {
                char tag[24];
                snprintf(tag, sizeof(tag), "mon#%u", (unsigned)tick);
                dump_musb_regs(tag);
                last_devctl = devctl;
                last_power = power;
            }
            tick++;
        }
        rtos_delay_milliseconds(10);
    }
}

static bk_err_t app_display_init(void)
{
    lv_vnd_config_t lv_vnd_config = {0};
    bk_lcd_backlight_config_t bl_config = BK_LCD_BACKLIGHT_DEFAULT_PWM_CONFIG(GPIO_7, PWM_ID_1);

    BK_LOG_ON_ERR(bk_lcd_backlight_init(&bl_config));

    lv_vnd_config.width = s_rgb_ctlr_config.lcd_device->width;
    lv_vnd_config.height = s_rgb_ctlr_config.lcd_device->height;
    lv_vnd_config.render_mode = RENDER_PARTIAL_MODE;
    lv_vnd_config.rotation = ROTATE_NONE;

    uint32_t fb_bytes = lv_vnd_config.width * lv_vnd_config.height * sizeof(bk_color_t);
    for (int i = 0; i < CONFIG_LVGL_FRAME_BUFFER_NUM; i++) {
        lv_vnd_config.frame_buffer[i] = frame_buffer_display_malloc(fb_bytes);
        if (lv_vnd_config.frame_buffer[i] == NULL) {
            LOGE("lv_frame_buffer[%d] malloc failed\r\n", i);
            return BK_FAIL;
        }
        memset(lv_vnd_config.frame_buffer[i]->frame, 0, fb_bytes);
    }

    bk_display_rgb_new(&lv_vnd_config.handle, &s_rgb_ctlr_config);
    lv_vendor_init(&lv_vnd_config);
    bk_display_open(lv_vnd_config.handle);

    drv_tp_open(lv_vnd_config.width, lv_vnd_config.height, TP_MIRROR_NONE);

    lv_vendor_disp_lock();
    app_ui_init();
    lv_refr_now(NULL);
    lv_vendor_disp_unlock();

    lv_vendor_start();
    rtos_delay_milliseconds(100);
    BK_LOG_ON_ERR(bk_lcd_backlight_on());
    return BK_OK;
}

static void app_cli_cmd(char *pcWriteBuffer, int xWriteBufferLen, int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "status") == 0) {
        dump_musb_regs("cli_status");
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s", CLI_CMD_RSP_SUCCEED);
        return;
    }
    if (argc >= 2 && strcmp(argv[1], "open") == 0) {
        usb_host_open();
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s", CLI_CMD_RSP_SUCCEED);
        return;
    }
    if (argc >= 2 && strcmp(argv[1], "close") == 0) {
        usb_host_close();
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s", CLI_CMD_RSP_SUCCEED);
        return;
    }
    if (argc >= 2 && strcmp(argv[1], "reopen") == 0) {
        app_usb_request_action(1);
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s", CLI_CMD_RSP_SUCCEED);
        return;
    }
    if (argc >= 2 && strcmp(argv[1], "msc") == 0) {
        probe_msc_and_fatfs();
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s", CLI_CMD_RSP_SUCCEED);
        return;
    }
    if (argc >= 2 && strcmp(argv[1], "lsusb") == 0) {
        usb_gamepad_dump_tree();
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s", CLI_CMD_RSP_SUCCEED);
        return;
    }
    if (argc >= 2 && strcmp(argv[1], "page") == 0 && argc >= 3) {
        if (strcmp(argv[2], "probe") == 0) app_ui_request_page(APP_PAGE_PROBE);
        else if (strcmp(argv[2], "msc") == 0) app_ui_request_page(APP_PAGE_MSC);
        else if (strcmp(argv[2], "gp") == 0 || strcmp(argv[2], "gamepad") == 0) app_ui_request_page(APP_PAGE_GAMEPAD);
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s", CLI_CMD_RSP_SUCCEED);
        return;
    }
    if (argc >= 2 && strcmp(argv[1], "reset") == 0) {
        usb_gamepad_reset_tested();
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s", CLI_CMD_RSP_SUCCEED);
        return;
    }
    if (argc >= 2 && strcmp(argv[1], "rumble") == 0) {
        usb_gamepad_request_rumble(180, 180, 250);
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s", CLI_CMD_RSP_SUCCEED);
        return;
    }
    if (argc >= 2 && strcmp(argv[1], "msos") == 0) {
        usb_gamepad_probe_msos();
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s", CLI_CMD_RSP_SUCCEED);
        return;
    }
    if (argc >= 3 && strcmp(argv[1], "bl") == 0) {
        long pct = strtol(argv[2], NULL, 10);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        bk_err_t ret = (pct == 0) ? bk_lcd_backlight_off() : bk_lcd_backlight_set_brightness((uint8_t)pct);
        if (ret == BK_OK && pct > 0 && !bk_lcd_backlight_is_on()) {
            ret = bk_lcd_backlight_on();
        }
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s",
                 (ret == BK_OK) ? CLI_CMD_RSP_SUCCEED : CLI_CMD_RSP_ERROR);
        return;
    }

    LOGI("heap free=%u min=%u psram free=%u\r\n",
         (unsigned int)rtos_get_free_heap_size(),
         (unsigned int)rtos_get_minimum_free_heap_size(),
         (unsigned int)rtos_get_psram_free_heap_size());
    dump_musb_regs("cli");
    snprintf(pcWriteBuffer, xWriteBufferLen,
             "Usage: app [status|open|close|reopen|lsusb|msc|page <probe|msc|gp>|reset|rumble|bl <0-100>]\r\n%s",
             CLI_CMD_RSP_SUCCEED);
}

static const struct cli_command s_app_cli_commands[] = {
    {"app", "usb host test: app [status|open|close|reopen|lsusb|msc|page|reset|rumble|bl]", app_cli_cmd},
};

int main(void)
{
    bk_init();

    media_service_init();

    bk_pm_module_vote_psram_ctrl(PM_POWER_PSRAM_MODULE_NAME_LVGL_CODE_RUN, PM_POWER_MODULE_STATE_ON);

    if (app_display_init() != BK_OK) {
        LOGE("app_display_init failed\r\n");
    }

    cli_register_commands(s_app_cli_commands,
                          sizeof(s_app_cli_commands) / sizeof(s_app_cli_commands[0]));

    if (rtos_create_thread(&s_mon_thread, 5, "usbh_mon", usb_monitor_task, 4096, NULL) != kNoErr) {
        LOGE("create usbh_mon thread failed\r\n");
    }

    LOGI("box86_usb_host_probe started\r\n");
    return 0;
}
