#include "ft_common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <components/log.h>
#include <components/system.h>
#include <components/usb.h>
#include <components/usb_types.h>
#include <components/cherryusb/usbd_core.h>
#include <components/cherryusb/usbd_hid.h>
#include <components/cherryusb/usb_dc.h>
#include <os/os.h>
#include "cli.h"

#define TAG "ft_usb_cli"

extern volatile const uint8_t build_version[];

/* ============================================================================
 * Lightweight GPIO-free CherryUSB HID Device
 * (Avoids bk_usbd_hid_mouse_init() which hardcodes GPIO_12/13/5 conflicts)
 * ========================================================================== */

#define FT_HID_INT_EP               0x81U
#define FT_HID_INT_EP_SIZE          4U
#define FT_HID_INT_EP_INTERVAL      10U

#define FT_USBD_VID                 0xFFFFU
#define FT_USBD_PID                 0x7258U
#define FT_USBD_MAX_POWER           100U
#define FT_USBD_LANGID_STRING       1033U

#define FT_HID_CONFIG_DESC_SIZE     34U
#define FT_HID_REPORT_DESC_SIZE     52U

static const uint8_t s_ft_hid_descriptor[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0x00, 0x00, 0x00, FT_USBD_VID, FT_USBD_PID, 0x0100, 0x01),
    USB_CONFIG_DESCRIPTOR_INIT(FT_HID_CONFIG_DESC_SIZE, 0x01, 0x01, USB_CONFIG_BUS_POWERED, FT_USBD_MAX_POWER),

    /* Interface Descriptor: HID */
    0x09,                           /* bLength */
    USB_DESCRIPTOR_TYPE_INTERFACE,  /* bDescriptorType */
    0x00,                           /* bInterfaceNumber */
    0x00,                           /* bAlternateSetting */
    0x01,                           /* bNumEndpoints */
    0x03,                           /* bInterfaceClass: HID */
    0x01,                           /* bInterfaceSubClass: BOOT */
    0x02,                           /* bInterfaceProtocol: Mouse */
    0x00,                           /* iInterface */

    /* HID Descriptor */
    0x09,                           /* bLength */
    HID_DESCRIPTOR_TYPE_HID,        /* bDescriptorType */
    0x11, 0x01,                     /* bcdHID 1.11 */
    0x00,                           /* bCountryCode */
    0x01,                           /* bNumDescriptors */
    0x22,                           /* bDescriptorType: Report */
    FT_HID_REPORT_DESC_SIZE, 0x00,  /* wItemLength */

    /* Endpoint Descriptor: IN Interrupt */
    0x07,                           /* bLength */
    USB_DESCRIPTOR_TYPE_ENDPOINT,   /* bDescriptorType */
    FT_HID_INT_EP,                  /* bEndpointAddress */
    0x03,                           /* bmAttributes: Interrupt */
    FT_HID_INT_EP_SIZE, 0x00,       /* wMaxPacketSize */
    FT_HID_INT_EP_INTERVAL,         /* bInterval */

    /* String 0: LangID */
    USB_LANGID_INIT(FT_USBD_LANGID_STRING),

    /* String 1: Manufacturer ("BEKEN-USB", 9 chars -> 2 + 18 = 20 = 0x14) */
    0x14, USB_DESCRIPTOR_TYPE_STRING,
    'B', 0x00, 'E', 0x00, 'K', 0x00, 'E', 0x00, 'N', 0x00,
    '-', 0x00, 'U', 0x00, 'S', 0x00, 'B', 0x00,

    /* String 2: Product ("BK7258 Factory HID", 18 chars -> 2 + 36 = 38 = 0x26) */
    0x26, USB_DESCRIPTOR_TYPE_STRING,
    'B', 0x00, 'K', 0x00, '7', 0x00, '2', 0x00, '5', 0x00, '8', 0x00,
    ' ', 0x00, 'F', 0x00, 'a', 0x00, 'c', 0x00, 't', 0x00, 'o', 0x00,
    'r', 0x00, 'y', 0x00, ' ', 0x00, 'H', 0x00, 'I', 0x00, 'D', 0x00,

    /* String 3: Serial ("2026121401", 10 chars -> 2 + 20 = 22 = 0x16) */
    0x16, USB_DESCRIPTOR_TYPE_STRING,
    '2', 0x00, '0', 0x00, '2', 0x00, '6', 0x00, '1', 0x00,
    '2', 0x00, '1', 0x00, '4', 0x00, '0', 0x00, '1', 0x00,

#ifdef CONFIG_USB_HS
    0x0A,
    USB_DESCRIPTOR_TYPE_DEVICE_QUALIFIER,
    0x00, 0x02,
    0x00, 0x00, 0x00,
    0x40,
    0x00, 0x00,
#endif

    0x00
};

static const uint8_t s_ft_hid_report_desc[FT_HID_REPORT_DESC_SIZE] = {
    0x05, 0x01, /* USAGE_PAGE (Generic Desktop) */
    0x09, 0x02, /* USAGE (Mouse) */
    0xA1, 0x01, /* COLLECTION (Application) */
    0x09, 0x01, /*   USAGE (Pointer) */
    0xA1, 0x00, /*   COLLECTION (Physical) */
    0x05, 0x09, /*     USAGE_PAGE (Button) */
    0x19, 0x01, /*     USAGE_MINIMUM (Button 1) */
    0x29, 0x03, /*     USAGE_MAXIMUM (Button 3) */
    0x15, 0x00, /*     LOGICAL_MINIMUM (0) */
    0x25, 0x01, /*     LOGICAL_MAXIMUM (1) */
    0x95, 0x03, /*     REPORT_COUNT (3) */
    0x75, 0x01, /*     REPORT_SIZE (1) */
    0x81, 0x02, /*     INPUT (Data,Var,Abs) */
    0x95, 0x01, /*     REPORT_COUNT (1) */
    0x75, 0x05, /*     REPORT_SIZE (5) */
    0x81, 0x03, /*     INPUT (Const,Var,Abs) */
    0x05, 0x01, /*     USAGE_PAGE (Generic Desktop) */
    0x09, 0x30, /*     USAGE (X) */
    0x09, 0x31, /*     USAGE (Y) */
    0x09, 0x38, /*     USAGE (Wheel) */
    0x15, 0x81, /*     LOGICAL_MINIMUM (-127) */
    0x25, 0x7F, /*     LOGICAL_MAXIMUM (127) */
    0x75, 0x08, /*     REPORT_SIZE (8) */
    0x95, 0x03, /*     REPORT_COUNT (3) */
    0x81, 0x06, /*     INPUT (Data,Var,Rel) */
    0xC0, 0xC0  /*   END_COLLECTION, END_COLLECTION */
};

typedef struct {
    bool inited;
    volatile bool tx_busy;
    uint32_t hid_tx_cnt;
    struct usbd_interface intf;
    struct usbd_endpoint in_ep;
} ft_usb_ctx_t;

static ft_usb_ctx_t s_usb = {0};
static uint8_t s_hid_report_buf[4] = {0};

static void ft_usbd_hid_ep_in_cb(uint8_t ep, uint32_t nbytes)
{
    (void)ep;
    (void)nbytes;
    s_usb.tx_busy = false;
}

bk_err_t ft_usb_init(void)
{
    if (s_usb.inited) {
        return BK_OK;
    }

    /* bk_init() may already have called bk_usb_driver_init(); ignore BK_FAIL in that case. */
    (void)bk_usb_driver_init();

    memset(&s_usb.intf, 0, sizeof(s_usb.intf));
    s_usb.in_ep.ep_addr = FT_HID_INT_EP;
    s_usb.in_ep.ep_cb = ft_usbd_hid_ep_in_cb;
    s_usb.tx_busy = false;

    usbd_desc_register(s_ft_hid_descriptor);
    usbd_add_interface(usbd_hid_init_intf(&s_usb.intf, s_ft_hid_report_desc, sizeof(s_ft_hid_report_desc)));
    usbd_add_endpoint(&s_usb.in_ep);

    /* bk_usb_open(USB_DEVICE_MODE) powers USB PHY/clocks and invokes usbd_initialize(). */
    bk_err_t ret = bk_usb_open(USB_DEVICE_MODE);
    if (ret != BK_OK && ret != BK_ERR_USB_NOT_CLOSE) {
        BK_LOGE(TAG, "bk_usb_open(USB_DEVICE_MODE) failed: %d\r\n", ret);
        return ret;
    }

    s_usb.inited = true;
    BK_LOGI(TAG, "USB HID device initialized (GPIO-free)\r\n");
    return BK_OK;
}

bk_err_t ft_usb_deinit(void)
{
    if (!s_usb.inited) {
        return BK_OK;
    }

    bk_err_t ret = bk_usb_close();
    if (ret != BK_OK && ret != BK_ERR_USB_NOT_OPEN) {
        BK_LOGW(TAG, "bk_usb_close failed: %d\r\n", ret);
    }

    s_usb.tx_busy = false;
    s_usb.inited = false;
    BK_LOGI(TAG, "USB HID device deinitialized\r\n");
    return BK_OK;
}

bool ft_usb_is_enumerated(void)
{
    if (!s_usb.inited) {
        return false;
    }
    return usb_device_is_configured();
}

static bk_err_t ft_usb_send_one_hid_report(int8_t dx, int8_t dy)
{
    uint32_t wait_ms = 0;
    while (s_usb.tx_busy && wait_ms < 200U) {
        rtos_delay_milliseconds(5);
        wait_ms += 5U;
    }
    if (s_usb.tx_busy) {
        return BK_ERR_BUSY;
    }

    s_hid_report_buf[0] = 0x00;
    s_hid_report_buf[1] = (uint8_t)dx;
    s_hid_report_buf[2] = (uint8_t)dy;
    s_hid_report_buf[3] = 0x00;

    s_usb.tx_busy = true;
    int rc = usbd_ep_start_write(FT_HID_INT_EP, s_hid_report_buf, sizeof(s_hid_report_buf));
    if (rc < 0) {
        s_usb.tx_busy = false;
        BK_LOGE(TAG, "usbd_ep_start_write failed: %d\r\n", rc);
        return BK_FAIL;
    }

    wait_ms = 0;
    while (s_usb.tx_busy && wait_ms < 200U) {
        rtos_delay_milliseconds(5);
        wait_ms += 5U;
    }

    return s_usb.tx_busy ? BK_ERR_TIMEOUT : BK_OK;
}

bk_err_t ft_usb_send_hid_test_report(void)
{
    if (!s_usb.inited) {
        return BK_ERR_NOT_INIT;
    }
    if (!usb_device_is_configured()) {
        return BK_ERR_STATE;
    }

    /* Move host cursor in a visible ~80px clockwise square and return to origin */
    static const int8_t dirs[4][2] = {
        {  16,   0 },
        {   0,  16 },
        { -16,   0 },
        {   0, -16 },
    };

    for (size_t d = 0; d < 4; d++) {
        for (int step = 0; step < 5; step++) {
            bk_err_t ret = ft_usb_send_one_hid_report(dirs[d][0], dirs[d][1]);
            if (ret != BK_OK) {
                return ret;
            }
            rtos_delay_milliseconds(12);
        }
    }

    s_usb.hid_tx_cnt++;
    BK_LOGI(TAG, "HID cursor square pattern sent (count=%u)\r\n", (unsigned int)s_usb.hid_tx_cnt);
    return BK_OK;
}

bk_err_t ft_sys_get_info(ft_sys_info_t *info)
{
    if (info == NULL) {
        return BK_ERR_PARAM;
    }

    memset(info, 0, sizeof(*info));
    info->usb_inited = s_usb.inited;
    info->usb_enumerated = ft_usb_is_enumerated();
    info->hid_tx_cnt = s_usb.hid_tx_cnt;
    info->free_heap = (uint32_t)rtos_get_free_heap_size();
    info->min_free_heap = (uint32_t)rtos_get_minimum_free_heap_size();
    info->free_psram = (uint32_t)rtos_get_psram_free_heap_size();
    info->total_psram = (uint32_t)rtos_get_psram_total_heap_size();
    info->uptime_ms = rtos_get_time();
    snprintf(info->fw_version, sizeof(info->fw_version), "%s", (const char *)build_version);
    (void)bk_get_mac(info->wifi_mac, MAC_TYPE_STA);
    (void)bk_get_mac(info->ble_mac, MAC_TYPE_BLUETOOTH);

    return BK_OK;
}

bk_err_t ft_usb_run_test(void)
{
    ft_manager_set_result(FT_ITEM_USB_INFO, FT_STATE_RUNNING, BK_OK, "Checking USB & sys info...");

    if (!s_usb.inited) {
        bk_err_t init_ret = ft_usb_init();
        if (init_ret != BK_OK) {
            ft_manager_set_result(FT_ITEM_USB_INFO, FT_STATE_FAIL, init_ret,
                                  "USB init failed (%d)", init_ret);
            return init_ret;
        }
    }

    ft_sys_info_t sys = {0};
    ft_sys_get_info(&sys);

    uint32_t heap_kb = sys.free_heap / 1024U;
    uint32_t psram_kb = sys.free_psram / 1024U;

    if (!sys.usb_enumerated) {
        ft_manager_set_result(FT_ITEM_USB_INFO, FT_STATE_FAIL, BK_ERR_STATE,
                              "USB not enumerated; Heap=%uK PSRAM=%uK",
                              (unsigned int)heap_kb, (unsigned int)psram_kb);
        return BK_ERR_STATE;
    }

    bk_err_t rpt_ret = ft_usb_send_hid_test_report();
    if (rpt_ret != BK_OK) {
        ft_manager_set_result(FT_ITEM_USB_INFO, FT_STATE_FAIL, rpt_ret,
                              "HID report failed (%d), Heap=%uK PSRAM=%uK",
                              rpt_ret, (unsigned int)heap_kb, (unsigned int)psram_kb);
        return rpt_ret;
    }

    ft_manager_set_result(FT_ITEM_USB_INFO, FT_STATE_PASS, BK_OK,
                          "USB HID enum OK, Heap=%uK PSRAM=%uK",
                          (unsigned int)heap_kb, (unsigned int)psram_kb);
    return BK_OK;
}

/* ============================================================================
 * Factory Test CLI Commands (`ft ...`)
 * ========================================================================== */

static ft_item_t ft_cli_parse_item(const char *s)
{
    if (s == NULL) {
        return FT_ITEM_MAX;
    }
    if (strcasecmp(s, "lcd") == 0 || strcasecmp(s, "lcd_bl") == 0 || strcasecmp(s, "bl") == 0) {
        return FT_ITEM_LCD_BL;
    }
    if (strcasecmp(s, "touch") == 0 || strcasecmp(s, "tp") == 0) {
        return FT_ITEM_TOUCH;
    }
    if (strcasecmp(s, "sd") == 0 || strcasecmp(s, "sdcard") == 0) {
        return FT_ITEM_SDCARD;
    }
    if (strcasecmp(s, "audio") == 0 || strcasecmp(s, "aud") == 0) {
        return FT_ITEM_AUDIO;
    }
    if (strcasecmp(s, "cam") == 0 || strcasecmp(s, "camera") == 0) {
        return FT_ITEM_CAMERA;
    }
    if (strcasecmp(s, "bat") == 0 || strcasecmp(s, "battery") == 0 || strcasecmp(s, "power") == 0) {
        return FT_ITEM_BATTERY;
    }
    if (strcasecmp(s, "wifi") == 0) {
        return FT_ITEM_WIFI;
    }
    if (strcasecmp(s, "ble") == 0 || strcasecmp(s, "bt") == 0) {
        return FT_ITEM_BLE;
    }
    if (strcasecmp(s, "usb") == 0 || strcasecmp(s, "usb_info") == 0 || strcasecmp(s, "sys") == 0) {
        return FT_ITEM_USB_INFO;
    }

    char *endp = NULL;
    long idx = strtol(s, &endp, 10);
    if (endp != s && *endp == '\0' && idx >= 0 && idx < FT_ITEM_MAX) {
        return (ft_item_t)idx;
    }
    return FT_ITEM_MAX;
}

static void ft_cli_print_help(void)
{
    BK_RAW_LOGI(TAG, "\r\nFactory Test CLI commands:\r\n");
    BK_RAW_LOGI(TAG, "  ft status                  - Show all item states & sys info\r\n");
    BK_RAW_LOGI(TAG, "  ft run <item|all>          - Run item (lcd/touch/sd/audio/cam/bat/wifi/ble/usb/all)\r\n");
    BK_RAW_LOGI(TAG, "  ft bl <0-100|on|off>       - Control LCD backlight\r\n");
    BK_RAW_LOGI(TAG, "  ft sd                      - Run SD card RW test\r\n");
    BK_RAW_LOGI(TAG, "  ft audio [tone|rec|play|stop|loop|vol <0-100>] - Run audio test or set volume\r\n");
    BK_RAW_LOGI(TAG, "  ft cam <start|stop|mirror [on|off]> - Control camera preview\r\n");
    BK_RAW_LOGI(TAG, "  ft bat                     - Sample battery ADC & charger status\r\n");
    BK_RAW_LOGI(TAG, "  ft wifi                    - Run Wi-Fi scan\r\n");
    BK_RAW_LOGI(TAG, "  ft ble [stop|ms]           - Start/stop BLE scan\r\n");
    BK_RAW_LOGI(TAG, "  ft usb                     - Check USB enumeration & HID report\r\n");
    BK_RAW_LOGI(TAG, "  ft pass <item> [msg]       - Mark item PASS\r\n");
    BK_RAW_LOGI(TAG, "  ft fail <item> [msg]       - Mark item FAIL\r\n");
    BK_RAW_LOGI(TAG, "  ft reset                   - Reset all test results\r\n");
}

static void ft_cli_print_status(void)
{
    ft_summary_t sum = {0};
    if (ft_manager_get_summary(&sum) != BK_OK) {
        BK_LOGE(TAG, "ft_manager not initialized\r\n");
        return;
    }

    ft_sys_info_t sys = {0};
    ft_sys_get_info(&sys);

    BK_RAW_LOGI(TAG, "\r\n=== Factory Test Status (PASS=%u FAIL=%u RUN=%u WAIT=%u, auto=%d) ===\r\n",
                sum.pass_cnt, sum.fail_cnt, sum.running_cnt, sum.wait_cnt, sum.auto_running);
    for (int i = 0; i < FT_ITEM_MAX; i++) {
        const ft_item_result_t *r = &sum.items[i];
        BK_RAW_LOGI(TAG, "  [%d] %-9s %-4s err=%-4d %5ums  %s\r\n",
                    i, ft_item_name((ft_item_t)i), ft_state_name(r->state),
                    (int)r->err_code, (unsigned int)r->duration_ms, r->detail);
    }
    BK_RAW_LOGI(TAG, "  SYS: fw=%s up=%ums heap=%u(min=%u) psram=%u/%u usb=%s\r\n",
                sys.fw_version, (unsigned int)sys.uptime_ms,
                (unsigned int)sys.free_heap, (unsigned int)sys.min_free_heap,
                (unsigned int)sys.free_psram, (unsigned int)sys.total_psram,
                sys.usb_enumerated ? "ENUM" : (sys.usb_inited ? "INIT" : "OFF"));
    BK_RAW_LOGI(TAG, "  MAC: WiFi=%02X:%02X:%02X:%02X:%02X:%02X BLE=%02X:%02X:%02X:%02X:%02X:%02X\r\n",
                sys.wifi_mac[0], sys.wifi_mac[1], sys.wifi_mac[2],
                sys.wifi_mac[3], sys.wifi_mac[4], sys.wifi_mac[5],
                sys.ble_mac[0], sys.ble_mac[1], sys.ble_mac[2],
                sys.ble_mac[3], sys.ble_mac[4], sys.ble_mac[5]);
}

static bk_err_t ft_cli_run_item(ft_item_t item)
{
    switch (item) {
    case FT_ITEM_LCD_BL:
        return ft_display_run_lcd_check();
    case FT_ITEM_TOUCH:
        return ft_display_run_touch_reset();
    case FT_ITEM_SDCARD:
        return ft_sdcard_run_test();
    case FT_ITEM_AUDIO:
        return ft_audio_run_loopback_test();
    case FT_ITEM_CAMERA:
        return ft_camera_start();
    case FT_ITEM_BATTERY:
        return ft_power_run_test();
    case FT_ITEM_WIFI:
        return ft_wifi_start_scan();
    case FT_ITEM_BLE:
        return ft_ble_start_scan(3000U);
    case FT_ITEM_USB_INFO:
        return ft_usb_run_test();
    default:
        return BK_ERR_PARAM;
    }
}

static void ft_cli_cmd(char *pcWriteBuffer, int xWriteBufferLen, int argc, char **argv)
{
    if (argc < 2) {
        ft_cli_print_help();
        snprintf(pcWriteBuffer, xWriteBufferLen, CLI_CMD_RSP_ERROR);
        return;
    }

    const char *sub = argv[1];
    bk_err_t ret = BK_OK;

    if (strcmp(sub, "status") == 0) {
        ft_cli_print_status();
    } else if (strcmp(sub, "run") == 0) {
        if (argc < 3) {
            ft_cli_print_help();
            snprintf(pcWriteBuffer, xWriteBufferLen, CLI_CMD_RSP_ERROR);
            return;
        }
        if (strcasecmp(argv[2], "all") == 0) {
            ret = ft_manager_start_auto_check();
        } else {
            ft_item_t item = ft_cli_parse_item(argv[2]);
            if (item == FT_ITEM_MAX) {
                BK_LOGE(TAG, "unknown item: %s\r\n", argv[2]);
                ret = BK_ERR_PARAM;
            } else {
                ret = ft_cli_run_item(item);
            }
        }
    } else if (strcmp(sub, "bl") == 0) {
        if (argc < 3) {
            ret = BK_ERR_PARAM;
        } else if (strcasecmp(argv[2], "on") == 0) {
            ret = ft_display_set_backlight(100U);
        } else if (strcasecmp(argv[2], "off") == 0) {
            ret = ft_display_set_backlight(0U);
        } else {
            long pct = strtol(argv[2], NULL, 10);
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
            ret = ft_display_set_backlight((uint8_t)pct);
        }
    } else if (strcmp(sub, "sd") == 0) {
        ret = ft_sdcard_run_test();
    } else if (strcmp(sub, "audio") == 0) {
        if (argc < 3 || strcasecmp(argv[2], "loop") == 0) {
            ret = ft_audio_run_loopback_test();
        } else if (strcasecmp(argv[2], "tone") == 0) {
            ret = ft_audio_play_tone(1000U, 1000U);
        } else if (strcasecmp(argv[2], "rec") == 0) {
            ret = ft_audio_start_record(2000U);
        } else if (strcasecmp(argv[2], "play") == 0) {
            ret = ft_audio_play_recorded();
        } else if (strcasecmp(argv[2], "stop") == 0) {
            ret = ft_audio_stop();
        } else if (strcasecmp(argv[2], "vol") == 0) {
            if (argc < 4) {
                ret = BK_ERR_PARAM;
            } else {
                long pct = strtol(argv[3], NULL, 10);
                if (pct < 0) pct = 0;
                if (pct > 100) pct = 100;
                ret = ft_audio_set_volume((uint8_t)pct);
            }
        } else {
            ret = BK_ERR_PARAM;
        }
    } else if (strcmp(sub, "cam") == 0) {
        if (argc < 3) {
            ret = BK_ERR_PARAM;
        } else if (strcasecmp(argv[2], "start") == 0) {
            ret = ft_camera_start();
        } else if (strcasecmp(argv[2], "stop") == 0) {
            ret = ft_camera_stop();
        } else if (strcasecmp(argv[2], "mirror") == 0) {
            bool cur_mirror = false;
            if (argc >= 4) {
                if (strcasecmp(argv[3], "on") == 0 || strcmp(argv[3], "1") == 0) {
                    ret = ft_camera_set_mirror(true);
                } else if (strcasecmp(argv[3], "off") == 0 || strcmp(argv[3], "0") == 0) {
                    ret = ft_camera_set_mirror(false);
                } else {
                    ret = BK_ERR_PARAM;
                }
            } else {
                ret = ft_camera_get_mirror(&cur_mirror);
                if (ret == BK_OK) {
                    ret = ft_camera_set_mirror(!cur_mirror);
                }
            }
        } else {
            ret = BK_ERR_PARAM;
        }
    } else if (strcmp(sub, "bat") == 0) {
        ret = ft_power_run_test();
    } else if (strcmp(sub, "wifi") == 0) {
        ret = ft_wifi_start_scan();
    } else if (strcmp(sub, "ble") == 0) {
        if (argc >= 3 && strcasecmp(argv[2], "stop") == 0) {
            ret = ft_ble_stop_scan();
        } else {
            uint32_t dur = (argc >= 3) ? (uint32_t)strtoul(argv[2], NULL, 10) : 3000U;
            if (dur == 0U) dur = 3000U;
            ret = ft_ble_start_scan(dur);
        }
    } else if (strcmp(sub, "usb") == 0) {
        ret = ft_usb_run_test();
    } else if (strcmp(sub, "pass") == 0 || strcmp(sub, "fail") == 0) {
        if (argc < 3) {
            ret = BK_ERR_PARAM;
        } else {
            ft_item_t item = ft_cli_parse_item(argv[2]);
            if (item == FT_ITEM_MAX) {
                ret = BK_ERR_PARAM;
            } else {
                ft_state_t st = (strcmp(sub, "pass") == 0) ? FT_STATE_PASS : FT_STATE_FAIL;
                const char *msg = (argc >= 4) ? argv[3] : ((st == FT_STATE_PASS) ? "Manual PASS" : "Manual FAIL");
                ret = ft_manager_set_result(item, st, (st == FT_STATE_PASS) ? BK_OK : BK_FAIL, "%s", msg);
            }
        }
    } else if (strcmp(sub, "reset") == 0) {
        ret = ft_manager_reset_all();
    } else {
        ft_cli_print_help();
        ret = BK_ERR_PARAM;
    }

    snprintf(pcWriteBuffer, xWriteBufferLen, "%s",
             (ret == BK_OK) ? CLI_CMD_RSP_SUCCEED : CLI_CMD_RSP_ERROR);
}

static const struct cli_command s_ft_cli_commands[] = {
    { "ft", "factory test: ft <status|run|bl|sd|audio|cam|bat|wifi|ble|usb|pass|fail|reset>", ft_cli_cmd },
};

int ft_cli_init(void)
{
    int ret = cli_register_commands(s_ft_cli_commands,
                                    (int)(sizeof(s_ft_cli_commands) / sizeof(s_ft_cli_commands[0])));
    if (ret != 0) {
        BK_LOGE(TAG, "cli_register_commands(ft) failed: %d\r\n", ret);
    } else {
        BK_LOGI(TAG, "factory test CLI registered\r\n");
    }
    return ret;
}
