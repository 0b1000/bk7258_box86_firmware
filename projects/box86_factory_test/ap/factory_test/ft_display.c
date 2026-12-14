#include "ft_common.h"
#include <string.h>
#include <components/log.h>
#include <os/os.h>
#include "lcd_backlight.h"
#include "tp_chsc5xxx.h"
#include "lvgl.h"
#include "lv_vendor.h"

#define TAG "ft_disp"

#define FT_DISP_DEFAULT_WIDTH   480U
#define FT_DISP_DEFAULT_HEIGHT  480U

extern lv_vnd_config_t vendor_config;

typedef struct {
    bool initialized;
    beken_mutex_t mutex;
    ft_display_info_t info;
    volatile uint32_t raw_tp_events;
} ft_display_ctx_t;

static ft_display_ctx_t s_disp = {0};

static void ft_tp_event_notify_cb(void *arg)
{
    (void)arg;
    s_disp.raw_tp_events++;
}

static uint8_t ft_count_zone_bits(uint8_t mask)
{
    uint8_t cnt = 0;
    for (uint8_t i = 0; i < 4; i++) {
        if (mask & (1U << i)) {
            cnt++;
        }
    }
    return cnt;
}

static lv_indev_t *ft_find_pointer_indev(void)
{
    lv_indev_t *indev = lv_indev_get_next(NULL);
    while (indev != NULL) {
        if (lv_indev_get_type(indev) == LV_INDEV_TYPE_POINTER) {
            return indev;
        }
        indev = lv_indev_get_next(indev);
    }
    return NULL;
}

static void ft_sync_backlight_locked(void)
{
    uint8_t bl = 0;
    s_disp.info.backlight_on = bk_lcd_backlight_is_on();
    if (bk_lcd_backlight_get_brightness(&bl) == BK_OK) {
        s_disp.info.backlight_pct = bl;
    } else {
        s_disp.info.backlight_pct = s_disp.info.backlight_on ? 100U : 0U;
    }
}

static void ft_sync_tp_ready_locked(void)
{
    tp_device_t *tp_dev = bk_tp_get_device();
    bool dev_ok = (tp_dev != NULL && tp_dev->id != TP_ID_UNKNOW);
    bool indev_ok = (ft_find_pointer_indev() != NULL);
    s_disp.info.tp_ready = (dev_ok || indev_ok);
}

bk_err_t ft_display_init(void)
{
    if (s_disp.initialized) {
        return BK_OK;
    }

    if (rtos_init_mutex(&s_disp.mutex) != kNoErr) {
        BK_LOGE(TAG, "init mutex failed\r\n");
        return BK_FAIL;
    }

    rtos_lock_mutex(&s_disp.mutex);
    memset(&s_disp.info, 0, sizeof(s_disp.info));
    s_disp.info.width = (vendor_config.width > 0) ? (uint16_t)vendor_config.width : FT_DISP_DEFAULT_WIDTH;
    s_disp.info.height = (vendor_config.height > 0) ? (uint16_t)vendor_config.height : FT_DISP_DEFAULT_HEIGHT;
    s_disp.info.pattern = FT_LCD_PATTERN_NONE;
    s_disp.info.pattern_active = false;
    ft_sync_backlight_locked();
    ft_sync_tp_ready_locked();
    s_disp.raw_tp_events = 0;
    s_disp.initialized = true;
    rtos_unlock_mutex(&s_disp.mutex);

    drv_tp_reg_touch_event(ft_tp_event_notify_cb, NULL);

    BK_LOGI(TAG, "display init ok (%ux%u, bl=%u%% on=%d, tp_ready=%d)\r\n",
            s_disp.info.width, s_disp.info.height,
            s_disp.info.backlight_pct, s_disp.info.backlight_on,
            s_disp.info.tp_ready);
    return BK_OK;
}

bk_err_t ft_display_set_backlight(uint8_t percent)
{
    if (!s_disp.initialized) {
        return BK_ERR_NOT_INIT;
    }

    if (percent > 100U) {
        percent = 100U;
    }

    bk_err_t ret = BK_OK;
    if (percent == 0U) {
        ret = bk_lcd_backlight_off();
    } else {
        ret = bk_lcd_backlight_set_brightness(percent);
        if (ret == BK_OK && !bk_lcd_backlight_is_on()) {
            ret = bk_lcd_backlight_on();
        }
    }

    if (ret != BK_OK) {
        BK_LOGE(TAG, "set backlight(%u%%) failed: %d\r\n", percent, ret);
        return ret;
    }

    rtos_lock_mutex(&s_disp.mutex);
    ft_sync_backlight_locked();
    rtos_unlock_mutex(&s_disp.mutex);

    BK_LOGI(TAG, "backlight -> %u%% (on=%d)\r\n",
            s_disp.info.backlight_pct, s_disp.info.backlight_on);
    return BK_OK;
}

bk_err_t ft_display_show_pattern(ft_lcd_pattern_t pattern)
{
    if (!s_disp.initialized) {
        return BK_ERR_NOT_INIT;
    }
    if (pattern < FT_LCD_PATTERN_NONE || pattern >= FT_LCD_PATTERN_MAX) {
        return BK_ERR_PARAM;
    }
    if (pattern == FT_LCD_PATTERN_NONE) {
        return ft_display_stop_pattern();
    }

    rtos_lock_mutex(&s_disp.mutex);
    s_disp.info.pattern = pattern;
    s_disp.info.pattern_active = true;
    rtos_unlock_mutex(&s_disp.mutex);

    ft_ui_notify_update(FT_ITEM_LCD_BL);
    BK_LOGI(TAG, "show pattern %d\r\n", (int)pattern);
    return BK_OK;
}

bk_err_t ft_display_stop_pattern(void)
{
    if (!s_disp.initialized) {
        return BK_ERR_NOT_INIT;
    }

    rtos_lock_mutex(&s_disp.mutex);
    s_disp.info.pattern = FT_LCD_PATTERN_NONE;
    s_disp.info.pattern_active = false;
    rtos_unlock_mutex(&s_disp.mutex);

    ft_ui_notify_update(FT_ITEM_LCD_BL);
    BK_LOGI(TAG, "stop pattern\r\n");
    return BK_OK;
}

bk_err_t ft_display_read_touch(bool *pressed, uint16_t *x, uint16_t *y)
{
    if (!s_disp.initialized) {
        return BK_ERR_NOT_INIT;
    }

    bool cur_pressed = false;
    uint16_t cur_x = 0;
    uint16_t cur_y = 0;

    /* Read from LVGL's active pointer indev to avoid stealing points from drv_tp_read(). */
    lv_indev_t *indev = ft_find_pointer_indev();
    if (indev != NULL) {
        lv_point_t pt = {0, 0};
        lv_indev_get_point(indev, &pt);
        cur_pressed = (indev->proc.state == LV_INDEV_STATE_PR);
        cur_x = (pt.x < 0) ? 0U : (uint16_t)pt.x;
        cur_y = (pt.y < 0) ? 0U : (uint16_t)pt.y;
    } else {
        tp_point_infor_t tp_pt = {0};
        if (drv_tp_read(&tp_pt) == kNoErr) {
            cur_pressed = (tp_pt.m_state != 0U);
            cur_x = tp_pt.m_x;
            cur_y = tp_pt.m_y;
        } else {
            rtos_lock_mutex(&s_disp.mutex);
            cur_pressed = s_disp.info.tp_pressed;
            cur_x = s_disp.info.tp_x;
            cur_y = s_disp.info.tp_y;
            rtos_unlock_mutex(&s_disp.mutex);
        }
    }

    bool zone_changed = false;
    uint8_t new_mask = 0;
    uint32_t evt_cnt = 0;

    rtos_lock_mutex(&s_disp.mutex);
    ft_sync_tp_ready_locked();
    uint16_t w = (s_disp.info.width > 0U) ? s_disp.info.width : FT_DISP_DEFAULT_WIDTH;
    uint16_t h = (s_disp.info.height > 0U) ? s_disp.info.height : FT_DISP_DEFAULT_HEIGHT;
    if (cur_x >= w) {
        cur_x = w - 1U;
    }
    if (cur_y >= h) {
        cur_y = h - 1U;
    }

    if (cur_pressed && (!s_disp.info.tp_pressed || cur_x != s_disp.info.tp_x || cur_y != s_disp.info.tp_y)) {
        s_disp.info.tp_event_cnt++;
    }
    if (s_disp.raw_tp_events > s_disp.info.tp_event_cnt) {
        s_disp.info.tp_event_cnt = s_disp.raw_tp_events;
    }

    s_disp.info.tp_pressed = cur_pressed;
    s_disp.info.tp_x = cur_x;
    s_disp.info.tp_y = cur_y;

    if (cur_pressed) {
        uint8_t zone_bit = ((cur_x >= (w / 2U)) ? 1U : 0U) | ((cur_y >= (h / 2U)) ? 2U : 0U);
        uint8_t prev_mask = s_disp.info.tp_zone_mask;
        s_disp.info.tp_zone_mask |= (uint8_t)(1U << zone_bit);
        if (s_disp.info.tp_zone_mask != prev_mask) {
            zone_changed = true;
            new_mask = s_disp.info.tp_zone_mask;
            evt_cnt = s_disp.info.tp_event_cnt;
        }
    }
    rtos_unlock_mutex(&s_disp.mutex);

    if (pressed != NULL) {
        *pressed = cur_pressed;
    }
    if (x != NULL) {
        *x = cur_x;
    }
    if (y != NULL) {
        *y = cur_y;
    }

    if (zone_changed) {
        uint8_t covered = ft_count_zone_bits(new_mask);
        if (new_mask == 0x0FU) {
            ft_manager_set_result(FT_ITEM_TOUCH, FT_STATE_PASS, BK_OK,
                                  "4/4 zones OK (events=%u)", (unsigned int)evt_cnt);
        } else {
            ft_manager_set_result(FT_ITEM_TOUCH, FT_STATE_RUNNING, BK_OK,
                                  "Zones 0x%X (%u/4), last=(%u,%u)",
                                  new_mask, covered, cur_x, cur_y);
        }
    }

    return BK_OK;
}

bk_err_t ft_display_get_info(ft_display_info_t *info)
{
    if (!s_disp.initialized) {
        return BK_ERR_NOT_INIT;
    }
    if (info == NULL) {
        return BK_ERR_PARAM;
    }

    rtos_lock_mutex(&s_disp.mutex);
    ft_sync_backlight_locked();
    ft_sync_tp_ready_locked();
    *info = s_disp.info;
    rtos_unlock_mutex(&s_disp.mutex);

    return BK_OK;
}

bk_err_t ft_display_run_lcd_check(void)
{
    if (!s_disp.initialized) {
        return BK_ERR_NOT_INIT;
    }

    ft_manager_set_result(FT_ITEM_LCD_BL, FT_STATE_RUNNING, BK_OK, "Checking LCD & backlight...");

    if (vendor_config.handle == NULL) {
        ft_manager_set_result(FT_ITEM_LCD_BL, FT_STATE_FAIL, BK_ERR_NOT_INIT,
                              "Display handle is NULL");
        return BK_ERR_NOT_INIT;
    }

    uint8_t orig_bl = 100U;
    bool orig_on = bk_lcd_backlight_is_on();
    if (bk_lcd_backlight_get_brightness(&orig_bl) != BK_OK || orig_bl == 0U) {
        orig_bl = 100U;
    }

    bk_err_t ret = ft_display_set_backlight(50U);
    if (ret != BK_OK) {
        ft_manager_set_result(FT_ITEM_LCD_BL, FT_STATE_FAIL, ret,
                              "Backlight 50%% failed (%d)", ret);
        return ret;
    }
    rtos_delay_milliseconds(150);

    uint8_t target_bl = orig_on ? orig_bl : 100U;
    ret = ft_display_set_backlight(target_bl);
    if (ret != BK_OK || !bk_lcd_backlight_is_on()) {
        if (ret == BK_OK) {
            ret = BK_FAIL;
        }
        ft_manager_set_result(FT_ITEM_LCD_BL, FT_STATE_FAIL, ret,
                              "Backlight restore(%u%%) failed (%d)", target_bl, ret);
        return ret;
    }

    ft_display_info_t info = {0};
    ft_display_get_info(&info);

    ft_manager_set_result(FT_ITEM_LCD_BL, FT_STATE_PASS, BK_OK,
                          "LCD %ux%u OK, BL=%u%%", info.width, info.height, info.backlight_pct);
    return BK_OK;
}

bk_err_t ft_display_run_touch_reset(void)
{
    if (!s_disp.initialized) {
        return BK_ERR_NOT_INIT;
    }

    rtos_lock_mutex(&s_disp.mutex);
    s_disp.info.tp_pressed = false;
    s_disp.info.tp_x = 0;
    s_disp.info.tp_y = 0;
    s_disp.info.tp_event_cnt = 0;
    s_disp.info.tp_zone_mask = 0;
    s_disp.raw_tp_events = 0;
    ft_sync_tp_ready_locked();
    bool ready = s_disp.info.tp_ready;
    rtos_unlock_mutex(&s_disp.mutex);

    if (!ready) {
        ft_manager_set_result(FT_ITEM_TOUCH, FT_STATE_FAIL, BK_ERR_NOT_INIT,
                              "Touch controller not ready");
        return BK_ERR_NOT_INIT;
    }

    ft_manager_set_result(FT_ITEM_TOUCH, FT_STATE_WAIT, BK_OK,
                          "Touch reset, tap 4 quadrants");
    return BK_OK;
}
