#pragma once

#include <stddef.h>

#include "lvgl.h"

#include "bilibili/api/bili_parse.h"
#include "bilibili/platform/net/bili_wifi_bk.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BILI_UI_TAB_RECOMMEND = 0,
    BILI_UI_TAB_POPULAR = 1,
    BILI_UI_TAB_SEARCH,
    BILI_UI_TAB_LOCAL,
    BILI_UI_TAB_COUNT,
} bili_ui_tab_t;

#define BILI_UI_LOCAL_FILE_MAX 20
#define BILI_UI_LOCAL_NAME_MAX 256
#define BILI_UI_NAV_BUTTON_SIZE 36

typedef struct {
    int (*refresh)(void *user_ctx, bili_ui_tab_t tab, int page);
    int (*tab_changed)(void *user_ctx, bili_ui_tab_t tab);
    int (*search)(void *user_ctx, const char *keyword, int page, uint32_t request_id);
    /** Queue a Wi-Fi join request and return immediately; credentials are valid only during the call. */
    int (*join_wifi)(void *user_ctx, const char *ssid, const char *psk);
    int (*scan_wifi)(void *user_ctx);
    int (*server)(void *user_ctx, const char *url, const char *token);
    int (*history)(void *user_ctx, bool wifi, bool remove, const char *name);
    int (*edit_connection)(void *user_ctx, bool wifi, const char *previous,
                           const char *name, const char *password);
    int (*cache)(void *user_ctx, unsigned mib, unsigned clear_mask);
    int (*usb_disk)(void *user_ctx, bool enable);
    void (*video_selected)(void *user_ctx, bili_ui_tab_t tab, const struct bili_video *video);
    void (*local_selected)(void *user_ctx, const char *name);
    void *user_ctx;
} bili_ui_callbacks_t;

/**
 * Create the home view on the active LVGL screen. Call on the LVGL thread while holding
 * lv_vendor_disp_lock(). Event callbacks run on that thread too; application callbacks should
 * enqueue work and return without doing network or file I/O. The search keyword is valid only
 * during the callback; copy it before using it asynchronously.
 */
void bili_ui_init(const bili_ui_callbacks_t *callbacks);

/* Reflow labels after replacing the UI font. Hold the display lock. */
void bili_ui_refresh_font(void);
void bili_ui_refresh_settings_levels(void);
/* Style a toast label. Delete its timer when deleting the view. */
lv_timer_t *bili_ui_init_toast(lv_obj_t *toast, int32_t max_width);
void bili_ui_show_toast(lv_timer_t *timer, const char *text);
void bili_ui_draw_brightness_icon(lv_event_t *event);
void bili_ui_draw_danmaku_icon(lv_event_t *event);

struct bili_settings;
void bili_ui_set_history(const struct bili_settings *settings);
void bili_ui_set_server(const char *url, const char *token, const char *status);
void bili_ui_set_servers(const char *urls, size_t count);
void bili_ui_set_cache(unsigned mib, const uint32_t kib[3], const char *status);
void bili_ui_set_usb_disk(bool enabled, const char *status);

/* Center a loading spinner on its parent. Hold the display lock. */
lv_obj_t *bili_ui_create_spinner(lv_obj_t *parent);
void bili_ui_set_tab_loading(bili_ui_tab_t tab, bool loading);
void bili_ui_set_wifi_loading(bool loading);
void bili_ui_set_boot_status(const char *status);
/* Show or hide online entry points and select the corresponding starting tab. Hold the display lock. */
void bili_ui_set_online(bool online);

/** Update the Wi-Fi page with the display lock held. */
void bili_ui_set_wifi_status(const char *status);
void bili_ui_set_wifi_networks(const struct bili_wifi_network *networks, size_t count);

/** Show home without resetting its active tab or lists. Call on LVGL thread with display lock held. */
void bili_ui_show_home(void);

/* Request and video-list accessors. Pass NULL to only check the entry. Hold the display lock. */
bool bili_ui_search_is_current(uint32_t request_id);
bool bili_ui_get_video(bili_ui_tab_t tab, uint32_t request_id, size_t index, struct bili_video *video);

/* Record a completed page before replacing its list. Hold the display lock. */
void bili_ui_set_page(bili_ui_tab_t tab, int page, bool has_next);

/** Replace a list and redraw its cards. The view copies at most 20 entries. LVGL-thread only. */
void bili_ui_set_videos(bili_ui_tab_t tab, const struct bili_video *videos, size_t count);

/* Display a snapshot of the TF card root. Hold the display lock. */
void bili_ui_set_local_title(size_t index, const char *title);
void bili_ui_set_local_files(const char names[][BILI_UI_LOCAL_NAME_MAX], size_t count,
                             const char *status);

struct bili_cover;
/* Move the decoded buffer into the card on success. Pass NULL when the cover is unavailable. Hold the display lock. */
void bili_ui_set_video_cover(bili_ui_tab_t tab, size_t index, struct bili_cover *cover);

/* End the pull-to-refresh indicator after the worker finishes. Hold the display lock. */
void bili_ui_finish_refresh(bili_ui_tab_t tab);

/** Show a temporary home notification. LVGL-thread only. */
void bili_ui_set_status(const char *status);

/** Select a tab without animation. LVGL-thread only. */
void bili_ui_select_tab(bili_ui_tab_t tab);

#ifdef __cplusplus
}
#endif
