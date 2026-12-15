#include "app_ui.h"

#include "bilibili/core/bili_worker.h"
#include "bilibili/ui/bili_ui.h"

#include "lvgl.h"


void app_ui_init(void)
{
    const bili_ui_callbacks_t callbacks = {
        .refresh = bili_worker_on_refresh,
        .tab_changed = bili_worker_on_tab_changed,
        .search = bili_worker_on_search,
        .join_wifi = bili_worker_on_wifi_join,
        .scan_wifi = bili_worker_on_wifi_scan,
        .server = bili_worker_on_server,
        .history = bili_worker_on_history,
        .edit_connection = bili_worker_edit_connection,
        .cache = bili_worker_on_cache,
        .usb_disk = bili_worker_on_usb_disk,
        .video_selected = bili_worker_on_video_selected,
        .local_selected = bili_worker_on_local_selected,
        .user_ctx = NULL,
    };

    bili_ui_init(&callbacks);
    if (bili_worker_restore_wifi() != 0) {
        bili_ui_set_online(false);
        bili_ui_show_home();
        bili_ui_set_status("无法启动无线网络");
    }
}
