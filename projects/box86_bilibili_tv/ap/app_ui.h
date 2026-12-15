#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize the 480x480 LVGL v9 UI.
 *        Start bili_worker_init() first, then call with lv_vendor_disp_lock() held
 *        before the LVGL task starts so event callbacks can enqueue immediately.
 */
void app_ui_init(void);

#ifdef __cplusplus
}
#endif
