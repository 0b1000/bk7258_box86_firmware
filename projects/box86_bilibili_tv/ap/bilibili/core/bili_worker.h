/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BILI_WORKER_H_
#define BILI_WORKER_H_

#include "bilibili/ui/bili_ui.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Start the single serialized Wi-Fi/API worker. Call after bk_init(). */
int bili_worker_init(void);
int bili_worker_restore_wifi(void);
int bili_worker_on_wifi_scan(void *user_ctx);

/* Copy credentials into a transient queue message; returns immediately. */
int bili_worker_join_wifi(const char *ssid, const char *psk);

/* bili_ui Wi-Fi submit callback. Ignores user_ctx and only enqueues the request. */
int bili_worker_on_wifi_join(void *user_ctx, const char *ssid, const char *psk);

/* bili_ui callbacks: these only copy input and enqueue a message. */
int bili_worker_show_settings(void);
int bili_worker_on_cache(void *user_ctx, unsigned mib, unsigned clear_mask);
int bili_worker_history_slot(bool wifi, bool remove, unsigned slot);
int bili_worker_on_history(void *user_ctx, bool wifi, bool remove, const char *name);
int bili_worker_edit_connection(void *user_ctx, bool wifi, const char *previous,
                                const char *name, const char *password);
int bili_worker_on_server(void *user_ctx, const char *url, const char *token);
int bili_worker_on_usb_disk(void *user_ctx, bool enable);
int bili_worker_on_refresh(void *user_ctx, bili_ui_tab_t tab, int page);
int bili_worker_on_tab_changed(void *user_ctx, bili_ui_tab_t tab);
int bili_worker_on_search(void *user_ctx, const char *keyword, int page, uint32_t request_id);
void bili_worker_on_video_selected(void *user_ctx, bili_ui_tab_t tab,
				  const struct bili_video *video);
int bili_worker_play_bvid(const char *bvid);
int bili_worker_play_mjpeg(const char *url);
int bili_worker_play_file(const char *path);
void bili_worker_on_local_selected(void *user_ctx, const char *name);

#ifdef __cplusplus
}
#endif

#endif /* BILI_WORKER_H_ */
