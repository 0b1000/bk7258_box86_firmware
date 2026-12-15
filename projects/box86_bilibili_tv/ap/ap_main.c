#include "bk_private/bk_init.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <components/system.h>
#include <os/mem.h>
#include <os/os.h>
#include <components/shell_task.h>
#include <modules/pm.h>
#include <driver/pwr_clk.h>
#include <components/app_time_intf.h>
#include "cli.h"
#include "components/media_types.h"
#include "driver/drv_tp.h"
#if CONFIG_LVGL
#include "lvgl.h"
#include "lv_vendor.h"
#include "src/draw/lv_draw_buf_private.h"
#endif
#include "media_service.h"
#include "components/bk_display.h"
#include "lcd_box86.h"
#include "lcd_backlight.h"
#include "tp_chsc5xxx.h"
#include "app_ui.h"
#include "bilibili/core/bili_worker.h"
#include "bilibili/platform/media/bili_player.h"
#include "bilibili/ui/bili_ui.h"
#include "bilibili/ui/bili_danmaku_view.h"
#include "bilibili/platform/storage/bili_cache.h"

#define TAG "box86_app"

/* The SDK TJPGD header parser needs a 4 KiB workspace on the LVGL task stack. */
#define BILI_LVGL_STACK_SIZE (12U * 1024U)

#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

void *bili_lvgl_pool;

static bk_display_rgb_ctlr_config_t s_rgb_ctlr_config = {
    .lcd_device = &lcd_device_box86,
    .clk_pin = -1,
    .cs_pin = -1,
    .sda_pin = -1,
    .rst_pin = -1,
};

static void *app_draw_buf_alloc(size_t size, lv_color_format_t color_format)
{
    (void)color_format;
    return lv_malloc(size + LV_DRAW_BUF_ALIGN - 1U);
}

static void app_lvgl_task(beken_thread_arg_t arg)
{
    (void)arg;

    for (;;) {
        lv_vendor_disp_lock();
        uint32_t sleep_ms = lv_timer_handler();
        lv_vendor_disp_unlock();

#if CONFIG_LVGL_TASK_SLEEP_TIME_CUSTOMIZE
        sleep_ms = CONFIG_LVGL_TASK_SLEEP_TIME;
#else
        if (sleep_ms > 500) {
            sleep_ms = 500;
        } else if (sleep_ms < 4) {
            sleep_ms = 4;
        }
#endif
        rtos_delay_milliseconds(sleep_ms);
    }
}

static bk_err_t app_display_init(void)
{
    lv_vnd_config_t lv_vnd_config = {0};
    bk_lcd_backlight_config_t bl_config = BK_LCD_BACKLIGHT_DEFAULT_PWM_CONFIG(GPIO_7, PWM_ID_1);

    BK_LOG_ON_ERR(bk_lcd_backlight_init(&bl_config));

    lv_vnd_config.width = s_rgb_ctlr_config.lcd_device->width;
    lv_vnd_config.height = s_rgb_ctlr_config.lcd_device->height;
    lv_vnd_config.render_mode = RENDER_DIRECT_MODE;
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
    bili_lvgl_pool = psram_malloc(LV_MEM_SIZE);
    if (bili_lvgl_pool == NULL) {
        LOGE("LVGL PSRAM pool allocation failed\r\n");
        return BK_ERR_NO_MEM;
    }
    bk_err_t ret = lv_vendor_init(&lv_vnd_config);
    if (ret != BK_OK) {
        psram_free(bili_lvgl_pool);
        bili_lvgl_pool = NULL;
        return ret;
    }
    /* The SDK's default allocator can fall back to the system PSRAM heap.
     * Use the LVGL pool for these buffers so its existing lv_free matches. */
    lv_draw_buf_get_handlers()->buf_malloc_cb = app_draw_buf_alloc;
    lv_draw_buf_get_font_handlers()->buf_malloc_cb = app_draw_buf_alloc;
    lv_draw_buf_get_image_handlers()->buf_malloc_cb = app_draw_buf_alloc;
    bk_display_open(lv_vnd_config.handle);

    drv_tp_open(lv_vnd_config.width, lv_vnd_config.height, TP_MIRROR_NONE);

    lv_vendor_disp_lock();
    /* The worker blocks on its queue until the UI exists. Initial LVGL callbacks can
     * therefore safely enqueue messages before the display thread is started. */
    int worker_ret = bili_worker_init();
    app_ui_init();
    if (worker_ret != 0) {
        bili_ui_set_status("网络服务不可用");
    }
    lv_refr_now(NULL);
    lv_vendor_disp_unlock();

    ret = rtos_create_sram_thread(NULL, CONFIG_LVGL_TASK_PRIORITY, "lvgl",
                                          app_lvgl_task, BILI_LVGL_STACK_SIZE, 0);
    if (ret != BK_OK) {
        LOGE("LVGL task creation failed: %d\r\n", ret);
        return ret;
    }
    rtos_delay_milliseconds(100);
    BK_LOG_ON_ERR(bk_lcd_backlight_on());
    return BK_OK;
}

static bool parse_setting(const char *text, long minimum, long maximum, long *value)
{
    char *end;
    errno = 0;
    long parsed = strtol(text, &end, 10);
    if (end == text || *end != '\0' || errno == ERANGE || parsed < minimum || parsed > maximum) {
        return false;
    }
    *value = parsed;
    return true;
}

static void refresh_setting_sliders(void)
{
    if (lv_is_initialized()) {
        lv_vendor_disp_lock();
        bili_ui_refresh_settings_levels();
        lv_vendor_disp_unlock();
    }
}

static void app_cli_cmd(char *pcWriteBuffer, int xWriteBufferLen, int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "config") == 0) {
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s",
                 bili_worker_show_settings() == 0 ? CLI_CMD_RSP_SUCCEED : CLI_CMD_RSP_ERROR);
        return;
    }

    if (argc == 3 && strcmp(argv[1], "scan") == 0) {
        int ret = -1;
        if (strcmp(argv[2], "wifi") == 0) {
            ret = bili_worker_on_wifi_scan(NULL);
        } else if (strcmp(argv[2], "server") == 0) {
            ret = bili_worker_on_server(NULL, NULL, NULL);
        }
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s", ret == 0 ? CLI_CMD_RSP_SUCCEED : CLI_CMD_RSP_ERROR);
        return;
    }

    if (argc >= 2 && strcmp(argv[1], "server") == 0) {
        int ret = -1;
        if (argc == 4) {
            ret = bili_worker_on_server(NULL, argv[2], argv[3]);
        } else if (argc == 3 && strcmp(argv[2], "off") == 0) {
            ret = bili_worker_on_server(NULL, "", "");
        }
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s", ret == 0 ? CLI_CMD_RSP_SUCCEED : CLI_CMD_RSP_ERROR);
        return;
    }

    if (argc == 5 && strcmp(argv[1], "history") == 0) {
        long slot;
        bool wifi = strcmp(argv[2], "wifi") == 0;
        bool remove = strcmp(argv[3], "delete") == 0;
        int ret = -1;
        if ((wifi || strcmp(argv[2], "server") == 0) && (remove || strcmp(argv[3], "use") == 0) &&
            parse_setting(argv[4], 1, 255, &slot)) {
            ret = bili_worker_history_slot(wifi, remove, (unsigned)slot);
        }
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s", ret == 0 ? CLI_CMD_RSP_SUCCEED : CLI_CMD_RSP_ERROR);
        return;
    }

    if (argc == 3 && (strcmp(argv[1], "volume") == 0 || strcmp(argv[1], "density") == 0 ||
                      strcmp(argv[1], "opacity") == 0)) {
        long level;
        bool is_density = strcmp(argv[1], "density") == 0;
        bool valid = parse_setting(argv[2], is_density ? 25 : 0, 100, &level);
        if (valid) {
            if (is_density) {
                bili_dm_set_density((uint8_t)level);
            } else if (strcmp(argv[1], "opacity") == 0) {
                bili_dm_set_opacity((uint8_t)level);
            } else {
                bili_player_set_volume((uint8_t)level);
            }
            refresh_setting_sliders();
        }
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s", valid ? CLI_CMD_RSP_SUCCEED : CLI_CMD_RSP_ERROR);
        return;
    }

    if (argc >= 2 && strcmp(argv[1], "cache") == 0) {
        unsigned clear = 0;
        long mib = 0;
        bool valid = argc == 2 || (argc == 3 && parse_setting(argv[2], 1, 512, &mib));
        if ((argc == 3 || argc == 4) && strcmp(argv[2], "clear") == 0) {
            const char *kind = argc == 4 ? argv[3] : "all";
            clear = strcmp(kind, "cover") == 0 ? BILI_CACHE_COVER :
                    strcmp(kind, "danmaku") == 0 ? BILI_CACHE_DANMAKU :
                    strcmp(kind, "video") == 0 ? BILI_CACHE_VIDEO :
                    strcmp(kind, "all") == 0 ? BILI_CACHE_ALL : 0;
            valid = clear != 0;
        }
        int ret = valid ? bili_worker_on_cache(NULL, (unsigned)mib, clear) : -1;
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s", ret == 0 ? CLI_CMD_RSP_SUCCEED : CLI_CMD_RSP_ERROR);
        return;
    }

    if (argc == 3 && strcmp(argv[1], "usb") == 0) {
        bool enable = strcmp(argv[2], "on") == 0;
        int ret = enable || strcmp(argv[2], "off") == 0 ?
            bili_worker_on_usb_disk(NULL, enable) : -1;
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s",
                 ret == 0 ? CLI_CMD_RSP_SUCCEED : CLI_CMD_RSP_ERROR);
        return;
    }

    if (argc == 3 && strcmp(argv[1], "stream") == 0) {
        int ret = bili_worker_play_mjpeg(argv[2]);
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s",
                 ret == 0 ? CLI_CMD_RSP_SUCCEED : CLI_CMD_RSP_ERROR);
        return;
    }

    if (argc == 3 && strcmp(argv[1], "play") == 0) {
        int ret = argv[2][0] == '/' ? bili_worker_play_file(argv[2]) :
            bili_worker_play_bvid(argv[2]);
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s",
                 ret == 0 ? CLI_CMD_RSP_SUCCEED : CLI_CMD_RSP_ERROR);
        return;
    }

    if (argc == 3 && strcmp(argv[1], "tab") == 0) {
        bili_ui_tab_t tab;
        if (strcmp(argv[2], "popular") == 0) {
            tab = BILI_UI_TAB_POPULAR;
        } else if (strcmp(argv[2], "recommend") == 0) {
            tab = BILI_UI_TAB_RECOMMEND;
        } else if (strcmp(argv[2], "local") == 0) {
            tab = BILI_UI_TAB_LOCAL;
        } else {
            snprintf(pcWriteBuffer, xWriteBufferLen, "%s", CLI_CMD_RSP_ERROR);
            return;
        }
        if (!lv_is_initialized()) {
            snprintf(pcWriteBuffer, xWriteBufferLen, "%s", CLI_CMD_RSP_ERROR);
            return;
        }
        lv_vendor_disp_lock();
        bili_ui_select_tab(tab);
        lv_vendor_disp_unlock();
        bili_worker_on_tab_changed(NULL, tab);
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s", CLI_CMD_RSP_SUCCEED);
        return;
    }

    if (argc >= 2 && strcmp(argv[1], "wifi") == 0) {
        if (argc != 3 && argc != 4) {
            snprintf(pcWriteBuffer, xWriteBufferLen, "Usage: app wifi <ssid> [psk]\r\n%s",
                     CLI_CMD_RSP_ERROR);
            return;
        }
        int ret = bili_worker_join_wifi(argv[2], argc == 4 ? argv[3] : "");
        /* The password is copied into the transient worker message and is never echoed. */
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s",
                 ret == 0 ? "Wi-Fi request queued\r\nCMDRSP:OK\r\n" : CLI_CMD_RSP_ERROR);
        return;
    }

    if (argc == 3 && strcmp(argv[1], "bl") == 0) {
        long pct;
        if (!parse_setting(argv[2], 0, 100, &pct)) {
            snprintf(pcWriteBuffer, xWriteBufferLen, "%s", CLI_CMD_RSP_ERROR);
            return;
        }
        if (pct > 0 && pct < 10) {
            pct = 10;
        }
        bk_err_t ret = (pct == 0) ? bk_lcd_backlight_off() : bk_lcd_backlight_set_brightness((uint8_t)pct);
        if (ret == BK_OK && pct > 0 && !bk_lcd_backlight_is_on()) {
            ret = bk_lcd_backlight_on();
        }
        if (ret == BK_OK) {
            refresh_setting_sliders();
        }
        snprintf(pcWriteBuffer, xWriteBufferLen, "%s",
                 (ret == BK_OK) ? CLI_CMD_RSP_SUCCEED : CLI_CMD_RSP_ERROR);
        return;
    }

    LOGI("heap free=%u min=%u psram free=%u\r\n",
         (unsigned int)rtos_get_free_heap_size(),
         (unsigned int)rtos_get_minimum_free_heap_size(),
         (unsigned int)rtos_get_psram_free_heap_size());
    snprintf(pcWriteBuffer, xWriteBufferLen,
             "app config | bl <0-100> | volume <0-100> | density <25-100> | opacity <0-100> | wifi <ssid> [psk] | server <url> <password> | server off | scan <wifi|server> | history <wifi|server> <use|delete> <slot> | cache [1-512|clear [cover|danmaku|video|all]] | usb <on|off> | tab <recommend|popular|local> | play <BVid|path> | stream <url>\r\n%s",
             CLI_CMD_RSP_SUCCEED);
}

static const struct cli_command s_app_cli_commands[] = {
    {"app", "BOX86 controls. Run app for commands.", app_cli_cmd},
};

static int app_cli_init(void)
{
    return cli_register_commands(s_app_cli_commands,
                                 sizeof(s_app_cli_commands) / sizeof(s_app_cli_commands[0]));
}

int main(void)
{
    /* The SDK NTP task stores its configured timezone-adjusted value in the RTC.
     * Set the offset before bk_init() starts that task; keep RTC/time() in UTC for
     * WBI signatures and X.509 validity checks. */
    app_time_timezone_set(0);

    bk_init();
    BK_LOG_ON_ERR(bili_player_audio_init());

    media_service_init();

    bk_pm_module_vote_psram_ctrl(PM_POWER_PSRAM_MODULE_NAME_LVGL_CODE_RUN, PM_POWER_MODULE_STATE_ON);

    if (app_display_init() != BK_OK) {
        LOGE("app_display_init failed\r\n");
    }

    app_cli_init();

    LOGI("box86_bilibili_tv started\r\n");
    return 0;
}
