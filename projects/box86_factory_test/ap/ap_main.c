#include "bk_private/bk_init.h"
#include <string.h>
#include <components/system.h>
#include <os/os.h>
#include <components/shell_task.h>
#include <modules/pm.h>
#include <driver/pwr_clk.h>
#include "cli.h"
#include "components/media_types.h"
#include "driver/drv_tp.h"
#if CONFIG_LVGL
#include "lvgl.h"
#include "lv_vendor.h"
#endif
#include "ft_common.h"
#include "ft_ui.h"
#include "media_service.h"
#include "components/bk_display.h"
#include "lcd_box86.h"
#include "lcd_backlight.h"
#include "tp_chsc5xxx.h"
#define TAG "box86_ft"

#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)
#define LOGD(...) BK_LOGD(TAG, ##__VA_ARGS__)
#define LOGV(...) BK_LOGV(TAG, ##__VA_ARGS__)

extern void user_app_main(void);
extern void rtos_set_user_app_entry(beken_thread_function_t entry);
extern int bk_cli_init(void);
extern void bk_set_jtag_mode(uint32_t cpu_id, uint32_t group_id);
extern lv_vnd_config_t vendor_config;

bk_display_rgb_ctlr_config_t rgb_ctlr_config = {
    .lcd_device = &lcd_device_box86,
    .clk_pin = -1,
    .cs_pin = -1,
    .sda_pin = -1,
    .rst_pin = -1,
};

bk_err_t ft_lvgl_display_init(void)
{
    lv_vnd_config_t lv_vnd_config = {0};
    bk_lcd_backlight_config_t bl_config = BK_LCD_BACKLIGHT_DEFAULT_PWM_CONFIG(GPIO_7, PWM_ID_1);

    BK_LOG_ON_ERR(bk_lcd_backlight_init(&bl_config));

    lv_vnd_config.width = rgb_ctlr_config.lcd_device->width;
    lv_vnd_config.height = rgb_ctlr_config.lcd_device->height;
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
    bk_display_rgb_new(&lv_vnd_config.handle, &rgb_ctlr_config);
    lv_vendor_init(&lv_vnd_config);
    bk_display_open(lv_vnd_config.handle);

    drv_tp_open(lv_vnd_config.width, lv_vnd_config.height, TP_MIRROR_NONE);

    lv_vendor_disp_lock();
    ft_ui_init();
    lv_refr_now(NULL);
    lv_vendor_disp_unlock();

    lv_vendor_start();
    rtos_delay_milliseconds(100);
    BK_LOG_ON_ERR(bk_lcd_backlight_on());

    return BK_OK;
}

bk_err_t ft_lvgl_display_deinit(void)
{
    BK_LOG_ON_ERR(bk_lcd_backlight_off());
    BK_LOG_ON_ERR(bk_lcd_backlight_deinit());
    bk_display_close(vendor_config.handle);

    drv_tp_close();

    lv_vendor_stop();

    bk_display_delete(vendor_config.handle);

    lv_vendor_deinit();
    return BK_OK;
}

#define FT_AUTO_CAM_TIMEOUT_MS      3000U
#define FT_AUTO_WIFI_TIMEOUT_MS     10000U
#define FT_AUTO_BLE_SCAN_MS         3000U
#define FT_AUTO_BLE_TIMEOUT_MS      6000U
#define FT_AUTO_POLL_INTERVAL_MS    100U

bk_err_t ft_auto_check_run(void)
{
    LOGI("auto check sequence started\r\n");

    (void)ft_display_run_lcd_check();
    (void)ft_power_run_test();
    (void)ft_sdcard_run_test();
    (void)ft_audio_run_loopback_test();

    /* DVP camera probe + first-frame capture, then restore shared I2C1 */
    ft_camera_info_t cam_info = {0};
    bool cam_was_running = (ft_camera_get_info(&cam_info) == BK_OK && cam_info.running);
    if (cam_was_running || ft_camera_start() == BK_OK) {
        uint32_t waited_ms = 0;
        while (waited_ms < FT_AUTO_CAM_TIMEOUT_MS) {
            if (ft_camera_get_info(&cam_info) == BK_OK && cam_info.frame_count > 0) {
                break;
            }
            rtos_delay_milliseconds(FT_AUTO_POLL_INTERVAL_MS);
            waited_ms += FT_AUTO_POLL_INTERVAL_MS;
        }
        if (!cam_was_running) {
            (void)ft_camera_stop();
        }
    }

    /* Wi-Fi async scan with timeout */
    if (ft_wifi_start_scan() == BK_OK) {
        uint32_t waited_ms = 0;
        ft_wifi_info_t wifi_info = {0};
        while (waited_ms < FT_AUTO_WIFI_TIMEOUT_MS) {
            rtos_delay_milliseconds(FT_AUTO_POLL_INTERVAL_MS);
            waited_ms += FT_AUTO_POLL_INTERVAL_MS;
            if (ft_wifi_get_info(&wifi_info) != BK_OK || !wifi_info.scanning) {
                break;
            }
        }
        if (wifi_info.scanning) {
            ft_manager_set_result(FT_ITEM_WIFI, FT_STATE_FAIL, BK_ERR_TIMEOUT,
                                  "Wi-Fi scan timeout (%ums)", (unsigned int)FT_AUTO_WIFI_TIMEOUT_MS);
        }
    }

    /* BLE async scan with timeout */
    if (ft_ble_start_scan(FT_AUTO_BLE_SCAN_MS) == BK_OK) {
        uint32_t waited_ms = 0;
        ft_ble_info_t ble_info = {0};
        while (waited_ms < FT_AUTO_BLE_TIMEOUT_MS) {
            rtos_delay_milliseconds(FT_AUTO_POLL_INTERVAL_MS);
            waited_ms += FT_AUTO_POLL_INTERVAL_MS;
            if (ft_ble_get_info(&ble_info) != BK_OK || !ble_info.scanning) {
                break;
            }
        }
        if (ble_info.scanning) {
            (void)ft_ble_stop_scan();
        }
    }

    (void)ft_usb_run_test();

    ft_ui_notify_update(FT_ITEM_MAX);
    LOGI("auto check sequence finished\r\n");
    return BK_OK;
}

int main(void)
{
    bk_init();

    media_service_init();

    bk_pm_module_vote_psram_ctrl(PM_POWER_PSRAM_MODULE_NAME_LVGL_CODE_RUN, PM_POWER_MODULE_STATE_ON);

    ft_manager_init();

    ft_lvgl_display_init();

    BK_LOG_ON_ERR(ft_display_init());
    BK_LOG_ON_ERR(ft_sdcard_init());
    BK_LOG_ON_ERR(ft_power_init());
    (void)ft_power_sample(NULL);
    BK_LOG_ON_ERR(ft_audio_init());
    BK_LOG_ON_ERR(ft_camera_init());
    BK_LOG_ON_ERR(ft_wireless_init());
    BK_LOG_ON_ERR(ft_usb_init());
    ft_cli_init();

    ft_ui_notify_update(FT_ITEM_MAX);

    return 0;
}
