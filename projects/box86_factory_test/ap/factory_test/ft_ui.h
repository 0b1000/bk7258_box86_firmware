#pragma once

#include "ft_common.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize and create the 480x480 LVGL v8 factory test UI.
 *        Must be called with LVGL display lock held before lv_vendor_start().
 */
void ft_ui_init(void);

/**
 * @brief Thread-safe notification from any worker thread or callback.
 *        Only sets bits in an atomic/critical-section protected dirty mask;
 *        never calls LVGL APIs directly.
 *
 * @param item Test item index, or FT_ITEM_MAX to mark all items + summary dirty.
 */
void ft_ui_notify_update(ft_item_t item);

#ifdef __cplusplus
}
#endif
