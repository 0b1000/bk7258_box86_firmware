#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize the 480x480 LVGL v8 template UI.
 *        Must be called with lv_vendor_disp_lock() held before lv_vendor_start().
 */
void app_ui_init(void);

#ifdef __cplusplus
}
#endif
