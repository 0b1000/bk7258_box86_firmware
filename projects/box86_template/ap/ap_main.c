#include "bk_private/bk_init.h"
#include <stdio.h>
#include <stdlib.h>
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
#include "media_service.h"
#include "components/bk_display.h"
#include "lcd_box86.h"
#include "lcd_backlight.h"
#include "tp_chsc5xxx.h"
#include "app_ui.h"

#define TAG "box86_app"

#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

extern lv_vnd_config_t vendor_config;

static bk_display_rgb_ctlr_config_t s_rgb_ctlr_config = {
    .lcd_device = &lcd_device_box86,
    .clk_pin = -1,
    .cs_pin = -1,
    .sda_pin = -1,
    .rst_pin = -1,
};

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
    if (argc >= 3 && strcmp(argv[1], "bl") == 0) {
        long pct = strtol(argv[2], NULL, 10);
        if (pct < 0) {
            pct = 0;
        } else if (pct > 100) {
            pct = 100;
        }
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
    snprintf(pcWriteBuffer, xWriteBufferLen, "Usage: app [bl <0-100>]\r\n%s", CLI_CMD_RSP_SUCCEED);
}

static const struct cli_command s_app_cli_commands[] = {
    {"app", "template app command: app [bl <0-100>]", app_cli_cmd},
};

static int app_cli_init(void)
{
    return cli_register_commands(s_app_cli_commands,
                                 sizeof(s_app_cli_commands) / sizeof(s_app_cli_commands[0]));
}

int main(void)
{
    bk_init();

    media_service_init();

    bk_pm_module_vote_psram_ctrl(PM_POWER_PSRAM_MODULE_NAME_LVGL_CODE_RUN, PM_POWER_MODULE_STATE_ON);

    if (app_display_init() != BK_OK) {
        LOGE("app_display_init failed\r\n");
    }

    app_cli_init();

    LOGI("box86_template started\r\n");
    return 0;
}
