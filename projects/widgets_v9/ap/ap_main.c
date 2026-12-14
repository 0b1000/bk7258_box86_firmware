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
#include "lv_demo_widgets.h"
#endif
#include "media_service.h"
#include "components/bk_display.h"
#include "lcd_box86.h"
#include "lcd_backlight.h"
#include "tp_chsc5xxx.h"

#define TAG "widgets"

#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)
#define LOGD(...) BK_LOGD(TAG, ##__VA_ARGS__)
#define LOGV(...) BK_LOGV(TAG, ##__VA_ARGS__)

extern void user_app_main(void);
extern void rtos_set_user_app_entry(beken_thread_function_t entry);
extern int bk_cli_init(void);
extern void bk_set_jtag_mode(uint32_t cpu_id, uint32_t group_id);

bk_display_rgb_ctlr_config_t rgb_ctlr_config = {
    .lcd_device = &lcd_device_box86,
    .clk_pin = -1,
    .cs_pin = -1,
    .sda_pin = -1,
    .rst_pin = -1,
};

bk_err_t lvgl_app_widgets_init(void)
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
    lv_demo_widgets();
    lv_refr_now(NULL);
    lv_vendor_disp_unlock();

    lv_vendor_start();
    rtos_delay_milliseconds(100);
    BK_LOG_ON_ERR(bk_lcd_backlight_on());

    return BK_OK;
}

#define CMDS_COUNT  (sizeof(s_widgets_commands) / sizeof(struct cli_command))

void cli_widgets_cmd(char *pcWriteBuffer, int xWriteBufferLen, int argc, char **argv)
{
    LOGD("%s %d\r\n", __func__, __LINE__);
}

static const struct cli_command s_widgets_commands[] =
{
    {"widgets", "widgets", cli_widgets_cmd},
};

int cli_widgets_init(void)
{
    return cli_register_commands(s_widgets_commands, CMDS_COUNT);
}

int main(void)
{
    bk_init();

    media_service_init();

    bk_pm_module_vote_psram_ctrl(PM_POWER_PSRAM_MODULE_NAME_LVGL_CODE_RUN, PM_POWER_MODULE_STATE_ON);

    lvgl_app_widgets_init();

    return 0;
}
