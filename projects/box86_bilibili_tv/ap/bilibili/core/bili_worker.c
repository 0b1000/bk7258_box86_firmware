/* SPDX-License-Identifier: Apache-2.0 */
#include "bili_worker.h"

#include <bk_posix.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include <components/bk_display.h>
#include <components/log.h>
#include <lv_vendor.h>
#include "lcd_backlight.h"
#include <modules/wifi_types.h>
#include <os/os.h>
#include <mbedtls/platform_util.h>

#include "bilibili/api/bili_api_bk.h"
#include "bilibili/core/bili_ca_globalsign_r46.h"
#include "bilibili/platform/media/bili_cover_decode.h"
#include "bilibili/platform/media/bili_player.h"
#include "bilibili/platform/net/bili_http_bk.h"
#include "bilibili/platform/net/bili_wifi_bk.h"
#include "bilibili/platform/storage/bili_cache.h"
#include "bilibili/platform/storage/bili_cover_store.h"
#include "bilibili/platform/storage/bili_sd.h"
#include "bilibili/platform/storage/bili_usb_disk.h"
#include "bilibili/platform/storage/bili_settings_store.h"
#include "bilibili/ui/bili_font.h"
#include "bilibili/ui/bili_ui.h"
#include "bilibili/ui/bili_danmaku_view.h"

#define BILI_WORKER_QUEUE_DEPTH       8U
#define BILI_LOCAL_PATH_MAX          (sizeof(BILI_SD_PATH) + BILI_UI_LOCAL_NAME_MAX)
#define BILI_WORKER_STACK_SIZE        (12U * 1024U)
#define BILI_WORKER_WIFI_TIMEOUT_MS   20000U
#define BILI_WORKER_NTP_TIMEOUT_MS    120000U
#define BILI_WORKER_NTP_POLL_MS       250U
#define BILI_WORKER_VIDEO_MAX         20
#define BILI_WORKER_FIRST_SCREEN_COVERS 4U
#define BILI_WORKER_COVER_TIMEOUT_MS  5000
#define BILI_WORKER_VALID_EPOCH       ((time_t)1577836800) /* 2020-01-01 UTC */
#define BILI_WORKER_API_HEADERS \
	"User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 " \
	"(KHTML, like Gecko) Chrome/124.0 Safari/537.36\r\n" \
	"Referer: https://www.bilibili.com/\r\n"

#define BILI_WORKER_TAG "bili_worker"
#define WORKER_LOGE(...) BK_LOGE(BILI_WORKER_TAG, ##__VA_ARGS__)
#define WORKER_LOGI(...) BK_LOGI(BILI_WORKER_TAG, ##__VA_ARGS__)

typedef enum {
	BILI_WORKER_MSG_FETCH_TAB,
	BILI_WORKER_MSG_REFRESH_TAB,
	BILI_WORKER_MSG_SEARCH,
	BILI_WORKER_MSG_JOIN_WIFI,
	BILI_WORKER_MSG_RESTORE_WIFI,
	BILI_WORKER_MSG_SCAN_WIFI,
	BILI_WORKER_MSG_SET_SERVER,
	BILI_WORKER_MSG_SCAN_SERVER,
	BILI_WORKER_MSG_HISTORY,
	BILI_WORKER_MSG_EDIT_CONNECTION,
	BILI_WORKER_MSG_SHOW_SETTINGS,
	BILI_WORKER_MSG_SET_CACHE,
	BILI_WORKER_MSG_USB_DISK,
	BILI_WORKER_MSG_PLAY_VIDEO,
	BILI_WORKER_MSG_PLAY_FILE,
	BILI_WORKER_MSG_PLAY_MJPEG,
} bili_worker_msg_type_t;

struct bili_worker_msg {
	bili_worker_msg_type_t type;
	bili_ui_tab_t tab;
	uint32_t search_id;
	int page;
	bool history_wifi;
	bool history_remove;
	uint8_t history_slot;
	uint8_t cache_clear;
	char token[BILI_SERVER_TOKEN_MAX + 1];
	union {
		struct {
			char previous[BILI_SERVER_URL_MAX];
			char name[BILI_SERVER_URL_MAX];
		} connection;
		bool enable;
		unsigned cache_mib;
		char keyword[96];
		char server[BILI_SERVER_URL_MAX];
		char path[BILI_LOCAL_PATH_MAX];
		struct bili_wifi_credentials credentials;
		struct bili_video video;
	};
};

static beken_queue_t s_queue;
static beken_thread_t s_thread;
static bool s_queue_ready;
static struct bili_api_bk s_api;
static bool s_api_ready;
static struct bili_settings s_settings;
static bool s_settings_dirty;
static bool s_settings_started;
/* Only the serialized worker accesses this output buffer. Keep it off the task stack. */
static struct bili_video s_videos[BILI_WORKER_VIDEO_MAX];
static char s_local_names[BILI_UI_LOCAL_FILE_MAX][BILI_UI_LOCAL_NAME_MAX];
static struct {
	char title[sizeof(((struct bili_video *)0)->title)];
	uint64_t cid;
} s_local_details[BILI_UI_LOCAL_FILE_MAX];
static bool s_local_scanned;
static size_t s_local_count;
static size_t s_local_title_next;

struct cover_load_stats {
	int attempted;
	int hits;
	int saved;
	int ready;
};

struct cover_load {
	uint32_t id;
	size_t next;
	size_t count;
	struct cover_load_stats stats;
};

static struct cover_load s_cover_loads[BILI_UI_TAB_LOCAL];

static void secure_zero(void *ptr, size_t len)
{
	volatile unsigned char *p = (volatile unsigned char *)ptr;
	while (len-- != 0) {
		*p++ = 0;
	}
}

static int enqueue_message(struct bili_worker_msg *msg)
{
	if (!s_queue_ready) {
		return -ENODEV;
	}
	return rtos_push_to_queue(&s_queue, msg, BEKEN_NO_WAIT) == BK_OK ? 0 : -EAGAIN;
}

static void ui_set_status(const char *status)
{
	lv_vendor_disp_lock();
	bili_ui_set_status(status);
	lv_vendor_disp_unlock();
}

static void show_home(void)
{
	lv_vendor_disp_lock();
	bili_ui_show_home();
	lv_vendor_disp_unlock();
}

static bool epoch_is_valid(time_t epoch)
{
	return epoch >= BILI_WORKER_VALID_EPOCH;
}

static int64_t api_time_now(void *ctx)
{
	(void)ctx;
	return (int64_t)time(NULL);
}

static int wait_for_epoch(void)
{
	uint32_t started = rtos_get_time();

	while ((uint32_t)(rtos_get_time() - started) < BILI_WORKER_NTP_TIMEOUT_MS) {
		if (bili_wifi_bk_state() != BILI_WIFI_CONNECTED) {
			return -ENETUNREACH;
		}
		if (epoch_is_valid(time(NULL))) {
			return 0;
		}
		rtos_delay_milliseconds(BILI_WORKER_NTP_POLL_MS);
	}
	return -ETIMEDOUT;
}

static int api_init_if_needed(void)
{
	struct bili_api_bk_config config = {
		.http = {
			.headers = BILI_WORKER_API_HEADERS,
			.timeout_ms = 15000,
			.verify_tls = true,
			.ca_pem = bili_ca_globalsign_r46_pem,
		},
		.time_now = api_time_now,
		.time_ctx = NULL,
		.allow_plain_cdn = false,
	};

	if (s_api_ready) {
		return 0;
	}
	/* WBI signing and TLS certificate validation both read the UTC RTC through time(). */
	int ret = bili_api_bk_init(&s_api, &config);
	if (ret == 0) {
		s_api_ready = true;
		WORKER_LOGI("Bilibili API client ready\r\n");
	} else {
		WORKER_LOGE("API client initialization failed: %d\r\n", ret);
	}
	return ret;
}

static int network_ready(const char **error)
{
	int ret;

	if (bili_wifi_bk_state() != BILI_WIFI_CONNECTED) {
		*error = "请在设置里连接无线网络";
		return -ENETUNREACH;
	}
	ret = wait_for_epoch();
	if (ret != 0) {
		WORKER_LOGE("UTC time unavailable: %d\r\n", ret);
		*error = ret == -ETIMEDOUT ? "时间同步失败" : "无线网络已断开";
		return ret;
	}
	ret = api_init_if_needed();
	if (ret != 0) {
		WORKER_LOGE("API client initialization failed: %d\r\n", ret);
		*error = "视频服务初始化失败";
		return ret;
	}
	return 0;
}

static void finish_tab_error(bili_ui_tab_t tab, uint32_t search_id, const char *error)
{
	lv_vendor_disp_lock();
	if (search_id == 0 || bili_ui_search_is_current(search_id)) {
		bili_ui_set_tab_loading(tab, false);
		bili_ui_set_status(error);
	}
	lv_vendor_disp_unlock();
}

static void format_api_error(char *out, size_t size, const char *action, int error)
{
	snprintf(out, size, "%s失败（%d）", action, error);
}

static int fetch_cover(const struct bili_video *video, char *path, size_t path_size)
{
	static const struct bili_http_bk_opts cover_http = {
		.headers = BILI_WORKER_API_HEADERS,
		.range_start = -1,
		.timeout_ms = BILI_WORKER_COVER_TIMEOUT_MS,
		.verify_tls = true,
		.ca_pem = bili_ca_globalsign_r46_pem,
	};
	struct bili_cover_store_writer writer = {0};
	struct bili_http_bk_result result = {0};
	char url[256];
	int ret;

	ret = bili_cover_url(video->cover, BILI_COVER_WIDTH, BILI_COVER_HEIGHT, url, sizeof(url));
	if (ret < 0) {
		return ret;
	}
	ret = bili_cover_store_begin(&writer, video->bvid);
	if (ret == -EEXIST) {
		return bili_cover_store_lookup(video->bvid, path, path_size);
	}
	if (ret != 0) {
		return ret;
	}
	ret = bili_http_bk_get(url, &cover_http, bili_cover_store_body_cb, &writer, &result);
	if (ret == 0 && result.status >= 200 && result.status < 300) {
		ret = bili_cover_store_commit(&writer);
		if (ret == 0) {
			return bili_cover_store_lookup(video->bvid, path, path_size);
		}
	}
	bili_cover_store_abort(&writer);
	return ret != 0 ? ret : -EIO;
}

static bool search_current(uint32_t id)
{
	lv_vendor_disp_lock();
	bool current = bili_ui_search_is_current(id);
	lv_vendor_disp_unlock();
	return current;
}

static int decode_cover(bili_ui_tab_t tab, const char *path, struct bili_cover *cover)
{
	/* Prefer the display pool for feeds and keep the search covers in the heap. */
	int ret = bili_cover_decode(path, cover, tab != BILI_UI_TAB_SEARCH);
	if (ret == -EBADMSG && unlink(path) == 0) {
		return -ENOENT;
	}
	return ret;
}

static void load_video_cover(bili_ui_tab_t tab, size_t index, const struct bili_video *video,
			     uint32_t search_id, struct cover_load_stats *stats)
{
	char path[BILI_COVER_STORE_PATH_MAX];
	struct bili_cover cover = {0};
	int ret = bili_cover_store_lookup(video->bvid, path, sizeof(path));
	if (ret == 0) {
		ret = decode_cover(tab, path, &cover);
		stats->hits += ret == 0;
	}
	if (ret == -ENOENT && video->cover[0] != '\0') {
		stats->attempted++;
		ret = fetch_cover(video, path, sizeof(path));
		if (ret == -ETIMEDOUT) {
			stats->attempted++;
			ret = fetch_cover(video, path, sizeof(path));
		}
		if (ret == 0) {
			stats->saved++;
			ret = decode_cover(tab, path, &cover);
		}
	}
	if (ret != 0) {
		WORKER_LOGE("Cover %s failed: %d\r\n", video->bvid, ret);
	}
	lv_vendor_disp_lock();
	if (bili_ui_get_video(tab, search_id, index, NULL)) {
		bili_ui_set_video_cover(tab, index, ret == 0 ? &cover : NULL);
	}
	lv_vendor_disp_unlock();
	stats->ready += ret == 0 && cover.pixels == NULL;
	bili_cover_release(&cover);
}

static bool prepare_cover_cache(bili_ui_tab_t tab, size_t count, uint32_t search_id)
{
	if (count == 0) {
		return false;
	}
	int ret = bili_cover_store_init();
	if (ret == 0) {
		return true;
	}
	WORKER_LOGE("Cover cache unavailable: %d\r\n", ret);
	lv_vendor_disp_lock();
	if (bili_ui_get_video(tab, search_id, 0, NULL)) {
		for (size_t i = 0; i < count; i++) {
			bili_ui_set_video_cover(tab, i, NULL);
		}
	}
	lv_vendor_disp_unlock();
	return false;
}

/* Between covers the worker can service playback, scrolling and new searches. */
static void load_next_cover(bili_ui_tab_t tab)
{
	struct cover_load *load = &s_cover_loads[tab];
	struct bili_video video;
	size_t index = load->next;
	lv_vendor_disp_lock();
	bool current = bili_ui_get_video(tab, load->id, index, &video);
	lv_vendor_disp_unlock();
	if (!current) {
		load->next = load->count;
		return;
	}
	load_video_cover(tab, index, &video, load->id, &load->stats);
	if (++load->next == load->count) {
		const struct cover_load_stats *stats = &load->stats;
		WORKER_LOGI("Covers tab %u: %d/%u ready, %d hits, %d/%d saved\r\n",
			    (unsigned)tab, stats->ready, (unsigned)load->count,
			    stats->hits, stats->saved, stats->attempted);
	}
}

static void queue_tab_covers(bili_ui_tab_t tab, size_t count, uint32_t id, bool startup)
{
	struct cover_load *load = &s_cover_loads[tab];
	*load = (struct cover_load){.id = id};
	if (prepare_cover_cache(tab, count, id)) {
		load->count = count;
	}
	if (startup) {
		size_t first = load->count < BILI_WORKER_FIRST_SCREEN_COVERS ?
			       load->count : BILI_WORKER_FIRST_SCREEN_COVERS;
		while (load->next < first) {
			load_next_cover(tab);
		}
		WORKER_LOGI("Startup first screen: %d/%u covers ready\r\n",
			    load->stats.ready, (unsigned)first);
		show_home();
	}
}

static bili_ui_tab_t pending_cover_tab(void)
{
	for (unsigned i = BILI_UI_TAB_LOCAL; i > 0; i--) {
		const struct cover_load *load = &s_cover_loads[i - 1];
		if (load->next < load->count) {
			return (bili_ui_tab_t)(i - 1);
		}
	}
	return BILI_UI_TAB_LOCAL;
}

static bool local_video_path(const char *name, char path[BILI_LOCAL_PATH_MAX])
{
	size_t len = strnlen(name, BILI_UI_LOCAL_NAME_MAX);
	if (len <= 4 || len == BILI_UI_LOCAL_NAME_MAX ||
	    (strcasecmp(name + len - 4, ".mp4") != 0 &&
	     strcasecmp(name + len - 4, ".mov") != 0)) {
		return false;
	}
	snprintf(path, BILI_LOCAL_PATH_MAX, BILI_SD_PATH "/%s", name);
	struct stat st;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static bool find_local_video(const char *bvid, char path[BILI_LOCAL_PATH_MAX])
{
	if (bvid[0] == '\0' || bili_sd_mount() != 0) {
		return false;
	}
	DIR *dir = opendir(BILI_SD_PATH);
	if (dir == NULL) {
		return false;
	}
	bool found = false;
	struct dirent *entry;
	while ((entry = readdir(dir)) != NULL) {
		if (strstr(entry->d_name, bvid) != NULL && local_video_path(entry->d_name, path)) {
			found = true;
			break;
		}
	}
	closedir(dir);
	return found;
}

static void scan_local_files(int page)
{
	char status[72] = "请插入可读取的存储卡";
	if (bili_usb_disk_enabled()) {
		snprintf(status, sizeof(status), "存储卡正在与电脑共享");
	}
	size_t count = 0;
	size_t skip = (size_t)(page - 1) * BILI_UI_LOCAL_FILE_MAX;
	bool limited = false;
	DIR *dir = bili_sd_mount() == 0 ? opendir(BILI_SD_PATH) : NULL;
	if (dir != NULL) {
		struct dirent *entry;
		while ((entry = readdir(dir)) != NULL) {
			char path[BILI_LOCAL_PATH_MAX];
			if (!local_video_path(entry->d_name, path)) {
				continue;
			}
			if (skip != 0) {
				skip--;
				continue;
			}
			if (count == BILI_UI_LOCAL_FILE_MAX) {
				limited = true;
				break;
			}
			strcpy(s_local_names[count++], entry->d_name);
		}
		closedir(dir);
		if (count == 0) {
			snprintf(status, sizeof(status), "请将视频放在存储卡根目录");
		} else {
			snprintf(status, sizeof(status), "本页有 %u 个视频", (unsigned)count);
		}
	}
	lv_vendor_disp_lock();
	bili_ui_set_page(BILI_UI_TAB_LOCAL, page, limited);
	bili_ui_set_local_files(s_local_names, count, status);
	lv_vendor_disp_unlock();
	s_local_count = count;
	s_local_title_next = 0;
	memset(s_local_details, 0, sizeof(s_local_details));
	s_local_scanned = true;
	WORKER_LOGI("Local: %u videos\r\n", (unsigned)count);
}

static void start_local_home(const char *error)
{
	lv_vendor_disp_lock();
	bili_ui_set_boot_status("正在读取本地视频");
	bili_ui_set_online(false);
	lv_vendor_disp_unlock();
	scan_local_files(1);
	show_home();
	if (error != NULL) {
		ui_set_status(error);
	}
}

static void resolve_next_local_title(void)
{
	if (s_local_title_next >= s_local_count || bili_wifi_bk_state() != BILI_WIFI_CONNECTED ||
	    time(NULL) < BILI_WORKER_VALID_EPOCH || api_init_if_needed() != 0) {
		return;
	}
	size_t index = s_local_title_next++;
	char bvid[13];
	if (bili_filename_bvid(s_local_names[index], bvid) == NULL) {
		return;
	}
	char *title = s_local_details[index].title;
	int saved_timeout = s_api.http.timeout_ms;
	s_api.http.timeout_ms = 2500;
	int ret = bili_api_bk_view_title(&s_api, bvid, title, sizeof(s_local_details[index].title),
					 &s_local_details[index].cid);
	s_api.http.timeout_ms = saved_timeout;
	if (ret == 0) {
		lv_vendor_disp_lock();
		bili_ui_set_local_title(index, title);
		lv_vendor_disp_unlock();
		WORKER_LOGI("Local title resolved: %s\r\n", bvid);
	} else {
		title[0] = '\0';
	}
}

static void play_local_file(const char *path)
{
	const char *name = path + sizeof(BILI_SD_PATH);
	for (size_t i = 0; i < s_local_count; i++) {
		if (s_local_details[i].title[0] == '\0' || strcmp(name, s_local_names[i]) != 0) {
			continue;
		}
		struct bili_video video = {.cid = s_local_details[i].cid};
		if (bili_filename_bvid(name, video.bvid) != NULL) {
			memcpy(video.title, s_local_details[i].title, sizeof(video.title));
			WORKER_LOGI("Using local title: %s\r\n", video.bvid);
			(void)bili_player_file(path, &video);
			return;
		}
	}
	(void)bili_player_file(path, NULL);
}

typedef enum {
	TAB_OPEN,
	TAB_REFRESH,
	TAB_STARTUP,
} tab_load_mode_t;

static void fetch_tab(bili_ui_tab_t tab, tab_load_mode_t mode, int page)
{
	char status[96];
	const char *error;
	const char *name;
	const char *log_name;
	int count, ret;

	if (tab >= BILI_UI_TAB_COUNT || tab == BILI_UI_TAB_SEARCH) {
		return;
	}
	if (mode == TAB_OPEN) {
		lv_vendor_disp_lock();
		bili_ui_set_tab_loading(tab, true);
		lv_vendor_disp_unlock();
	}
	if (tab == BILI_UI_TAB_LOCAL) {
		scan_local_files(page);
		return;
	}
	name = tab == BILI_UI_TAB_POPULAR ? "热门" : "推荐";
	log_name = tab == BILI_UI_TAB_POPULAR ? "Popular" : "Recommendations";
	ret = network_ready(&error);
	if (ret != 0) {
		if (mode == TAB_STARTUP) {
			start_local_home(error);
			return;
		}
		finish_tab_error(tab, 0, error);
		return;
	}
	if (tab == BILI_UI_TAB_POPULAR) {
		count = bili_api_bk_popular(&s_api, page, s_videos, BILI_WORKER_VIDEO_MAX);
	} else {
		count = bili_api_bk_feed(&s_api, page, s_videos, BILI_WORKER_VIDEO_MAX);
	}
	if (count < 0) {
		WORKER_LOGE("%s request failed: %d (server code %d)\r\n", log_name, count,
			    bili_api_bk_last_server_code(&s_api));
		format_api_error(status, sizeof(status), name, count);
		if (mode == TAB_STARTUP) {
			show_home();
		}
		finish_tab_error(tab, 0, status);
		return;
	}
	lv_vendor_disp_lock();
	bili_ui_set_page(tab, page, count == BILI_WORKER_VIDEO_MAX);
	bili_ui_set_videos(tab, s_videos, (size_t)count);
	if (mode != TAB_STARTUP) {
		snprintf(status, sizeof(status), "%s已加载 %d 条视频", name, count);
		bili_ui_set_status(status);
	}
	lv_vendor_disp_unlock();
	WORKER_LOGI("%s: %d videos\r\n", log_name, count);
	queue_tab_covers(tab, (size_t)count, 0, mode == TAB_STARTUP);
}

static void search_videos(const char *keyword, int page, uint32_t id)
{
	char status[128];
	const char *error;
	int pages = 0;
	int count;
	int ret;

	if (!search_current(id)) {
		return;
	}
	ret = network_ready(&error);
	if (ret != 0) {
		finish_tab_error(BILI_UI_TAB_SEARCH, id, error);
		return;
	}
	count = bili_api_bk_search(&s_api, keyword, page, s_videos,
				  BILI_WORKER_VIDEO_MAX, &pages);
	if (count < 0) {
		WORKER_LOGE("Search request failed: %d (server code %d)\r\n", count,
			    bili_api_bk_last_server_code(&s_api));
		format_api_error(status, sizeof(status), "搜索", count);
		finish_tab_error(BILI_UI_TAB_SEARCH, id, status);
		return;
	}
	lv_vendor_disp_lock();
	if (!bili_ui_search_is_current(id)) {
		lv_vendor_disp_unlock();
		return;
	}
	bili_ui_set_page(BILI_UI_TAB_SEARCH, page, pages > 0 ? page < pages : count == BILI_WORKER_VIDEO_MAX);
	bili_ui_set_videos(BILI_UI_TAB_SEARCH, s_videos, (size_t)count);
	if (pages > 0) {
		snprintf(status, sizeof(status), "找到 %d 条视频（第 %d 页，共 %d 页）", count, page, pages);
	} else {
		snprintf(status, sizeof(status), "找到 %d 条视频", count);
	}
	bili_ui_set_status(status);
	lv_vendor_disp_unlock();
	queue_tab_covers(BILI_UI_TAB_SEARCH, (size_t)count, id, false);
}

static void scan_wifi(void)
{
	struct bili_wifi_network networks[BILI_WIFI_SCAN_MAX];
	lv_vendor_disp_lock();
	bili_ui_set_wifi_loading(true);
	bili_ui_set_wifi_status("正在扫描…");
	lv_vendor_disp_unlock();
	int count = bili_wifi_bk_scan(networks);
	char status[80];
	if (count < 0) {
		format_api_error(status, sizeof(status), "扫描网络", count);
	} else if (count == 0) {
		snprintf(status, sizeof(status), "未找到网络，可手动输入名称");
	} else {
		snprintf(status, sizeof(status), "找到 %d 个网络，请选择", count);
	}
	lv_vendor_disp_lock();
	bili_ui_set_wifi_networks(networks, count > 0 ? (size_t)count : 0);
	bili_ui_set_wifi_status(status);
	lv_vendor_disp_unlock();
	WORKER_LOGI("Wi-Fi scan result: %d\r\n", count);
	for (int i = 0; i < count; i++) {
		WORKER_LOGI("Wi-Fi: %s (%d)%s\r\n", networks[i].ssid, networks[i].rssi,
			    networks[i].secured ? " secured" : "");
	}
}

static void save_settings(void)
{
	if (!s_settings_started) {
		return;
	}
	uint8_t brightness = s_settings.brightness;
	(void)bk_lcd_backlight_get_brightness(&brightness);
	uint8_t volume = bili_player_get_volume();
	uint8_t density = bili_dm_get_density();
	uint8_t opacity = bili_dm_get_opacity();
	s_settings_dirty |= brightness != s_settings.brightness || volume != s_settings.volume ||
			    density != s_settings.danmaku_density || opacity != s_settings.danmaku_opacity;
	s_settings.danmaku_opacity = opacity;
	s_settings.danmaku_density = density;
	s_settings.brightness = brightness;
	s_settings.volume = volume;
	if (s_settings_dirty && bili_settings_save(&s_settings) == 0) {
		s_settings_dirty = false;
		WORKER_LOGI("Settings saved to TF card\r\n");
	}
}

static void restore_settings(void)
{
	unsigned cache = 0;
	if (bili_settings_load(&s_settings) == 0) {
		(void)bk_lcd_backlight_set_brightness(s_settings.brightness);
		bili_player_set_volume(s_settings.volume);
		bili_dm_set_density(s_settings.danmaku_density);
		bili_dm_set_opacity(s_settings.danmaku_opacity);
		cache = s_settings.cache_mib_le[0] | ((unsigned)s_settings.cache_mib_le[1] << 8);
		WORKER_LOGI("Settings restored from TF card\r\n");
	} else {
		s_settings.brightness = BK_LCD_BL_DEFAULT_BRIGHTNESS;
		(void)bk_lcd_backlight_get_brightness(&s_settings.brightness);
		s_settings.volume = bili_player_get_volume();
		s_settings.danmaku_density = bili_dm_get_density();
		s_settings.danmaku_opacity = bili_dm_get_opacity();
	}
	bili_cache_set_limit_mib(cache);
	lv_vendor_disp_lock();
	bili_ui_set_server(s_settings.server, s_settings.server_token, "");
	bili_ui_set_history(&s_settings);
	lv_vendor_disp_unlock();
	s_settings_started = true;
}

static size_t find_wifi_history(const char *name)
{
	for (size_t i = 0; i < BILI_HISTORY_MAX; i++) {
		if (strcmp(s_settings.wifi_history[i].ssid, name) == 0) {
			return i;
		}
	}
	return BILI_HISTORY_MAX;
}

static size_t find_server_history(const char *url)
{
	for (size_t i = 0; i < BILI_HISTORY_MAX; i++) {
		if (strcmp(s_settings.server_history[i], url) == 0) {
			return i;
		}
	}
	return BILI_HISTORY_MAX;
}

static void remember_wifi(const struct bili_wifi_credentials *wifi)
{
	size_t i = find_wifi_history(wifi->ssid);
	struct bili_wifi_credentials *history = s_settings.wifi_history;
	if (i == 0 && strcmp(history[0].psk, wifi->psk) == 0) {
		return;
	}
	if (i == BILI_HISTORY_MAX) {
		i--;
	}
	memmove(&history[1], &history[0], i * sizeof(history[0]));
	history[0] = *wifi;
	s_settings_dirty = true;
}

static void remember_server(const char *url, const char *token)
{
	size_t i = find_server_history(url);
	if (i == 0 && strcmp(s_settings.server_tokens[0], token) == 0) {
		return;
	}
	if (i == BILI_HISTORY_MAX) {
		i--;
	}
	memmove(s_settings.server_history[1], s_settings.server_history[0], i * BILI_SERVER_URL_MAX);
	memmove(s_settings.server_tokens[1], s_settings.server_tokens[0], i * sizeof(s_settings.server_tokens[0]));
	snprintf(s_settings.server_history[0], BILI_SERVER_URL_MAX, "%s", url);
	snprintf(s_settings.server_tokens[0], sizeof(s_settings.server_tokens[0]), "%s", token);
	s_settings_dirty = true;
}

static int server_authenticate(const char *url, const char *token)
{
	if (bili_wifi_bk_state() != BILI_WIFI_CONNECTED) {
		return -ENETUNREACH;
	}
	char headers[BILI_SERVER_TOKEN_MAX + 25];
	snprintf(headers, sizeof(headers), "Authorization: Bearer %s\r\n", token);
	const struct bili_http_bk_opts opts = {.range_start = -1, .timeout_ms = 2000, .headers = headers};
	struct bili_http_bk_result result = {0};
	int ret = bili_http_bk_get(url, &opts, NULL, NULL, &result);
	secure_zero(headers, sizeof(headers));
	if (result.status == 401 || result.status == 403) {
		return -EACCES;
	}
	return ret != 0 ? ret : (result.status == 204 ? 0 : -EIO);
}

static void update_server(const char *url, const char *token)
{
	char endpoint[BILI_SERVER_URL_MAX];
	snprintf(endpoint, sizeof(endpoint), "%s", url);
	if (endpoint[0] != '\0' && strchr(endpoint + 7, '/') == NULL) {
		strcat(endpoint, "/bilibili");
	}
	if (endpoint[0] != '\0') {
		int ret = server_authenticate(endpoint, token);
		if (ret != 0) {
			lv_vendor_disp_lock();
			bili_ui_set_server(NULL, NULL, ret == -EACCES ? "密码错误" : "无法连接转码服务");
			lv_vendor_disp_unlock();
			return;
		}
	}
	snprintf(s_settings.server, sizeof(s_settings.server), "%s", endpoint);
	snprintf(s_settings.server_token, sizeof(s_settings.server_token), "%s", endpoint[0] ? token : "");
	if (endpoint[0] != '\0') {
		remember_server(s_settings.server, s_settings.server_token);
	}
	s_settings_dirty = true;
	save_settings();
	lv_vendor_disp_lock();
	bili_ui_set_server(s_settings.server, s_settings.server_token,
			   s_settings_dirty ? "已应用，等待存储卡保存" : "已保存");
	bili_ui_set_history(&s_settings);
	lv_vendor_disp_unlock();
}

static void handle_wifi_join(struct bili_wifi_credentials *credentials,
			     bool from_card)
{
	char status[96];
	int ret;

	lv_vendor_disp_lock();
	if (from_card) {
		bili_ui_set_boot_status("正在连接无线网络");
	} else {
		bili_ui_set_wifi_loading(true);
		bili_ui_set_wifi_status("正在连接…");
	}
	lv_vendor_disp_unlock();
	ret = bili_wifi_bk_join(credentials->ssid, credentials->psk, BILI_WORKER_WIFI_TIMEOUT_MS);
	if (ret != 0) {
		format_api_error(status, sizeof(status), "连接网络", ret);
		mbedtls_platform_zeroize(credentials, sizeof(*credentials));
		if (from_card) {
			start_local_home(status);
			return;
		}
		lv_vendor_disp_lock();
		bili_ui_set_wifi_loading(false);
		bili_ui_set_wifi_status(status);
		lv_vendor_disp_unlock();
		return;
	}
	if (!from_card) {
		s_settings.wifi = *credentials;
		s_settings_dirty = true;
	} else {
		WORKER_LOGI("Connected using TF card Wi-Fi configuration\r\n");
	}
	remember_wifi(credentials);
	save_settings();
	mbedtls_platform_zeroize(credentials, sizeof(*credentials));
	lv_vendor_disp_lock();
	bili_ui_set_history(&s_settings);
	bili_ui_set_online(true);
	if (from_card) {
		bili_ui_set_boot_status("正在加载首页");
	} else {
		bili_ui_set_wifi_loading(false);
		bili_ui_set_wifi_status("已连接");
	}
	lv_vendor_disp_unlock();
	fetch_tab(BILI_UI_TAB_RECOMMEND, from_card ? TAB_STARTUP : TAB_OPEN, 1);

}


static void remove_history(bool wifi, size_t index)
{
	size_t remaining = BILI_HISTORY_MAX - index - 1;
	if (wifi) {
		struct bili_wifi_credentials *history = s_settings.wifi_history;
		memmove(history + index, history + index + 1, remaining * sizeof(history[0]));
		secure_zero(&history[BILI_HISTORY_MAX - 1], sizeof(history[0]));
	} else {
		char (*history)[BILI_SERVER_URL_MAX] = s_settings.server_history;
		char (*tokens)[BILI_SERVER_TOKEN_MAX + 1] = s_settings.server_tokens;
		memmove(history + index, history + index + 1, remaining * sizeof(history[0]));
		memmove(tokens + index, tokens + index + 1, remaining * sizeof(tokens[0]));
		memset(history[BILI_HISTORY_MAX - 1], 0, sizeof(history[0]));
		secure_zero(tokens[BILI_HISTORY_MAX - 1], sizeof(tokens[0]));
	}
}

static void publish_history(bool wifi, const char *status, bool disconnected)
{
	s_settings_dirty = true;
	save_settings();
	if (s_settings_dirty) {
		status = "已应用，等待存储卡保存";
	}
	lv_vendor_disp_lock();
	if (disconnected) {
		bili_ui_set_online(false);
	}
	if (!wifi) {
		bili_ui_set_server(s_settings.server, s_settings.server_token, status);
	}
	bili_ui_set_history(&s_settings);
	if (wifi) {
		bili_ui_set_wifi_status(status);
	}
	lv_vendor_disp_unlock();
}

static void edit_connection(struct bili_worker_msg *msg)
{
	bool wifi = msg->history_wifi;
	const char *previous = msg->connection.previous;
	char *name = msg->connection.name;
	size_t index = wifi ? find_wifi_history(previous) : find_server_history(previous);
	const char *error = NULL;
	if (index >= BILI_HISTORY_MAX) {
		error = "记录已变更";
	}
	if (!wifi && strchr(name + 7, '/') == NULL) {
		strcat(name, "/bilibili");
	}
	bool active_server = !wifi && strcmp(s_settings.server, previous) == 0;
	if (error == NULL && active_server) {
		int ret = server_authenticate(name, msg->token);
		if (ret != 0) {
			error = ret == -EACCES ? "密码错误" :
				(ret == -ENETUNREACH ? "请先连接无线网络" : "无法连接转码服务");
		}
	}
	if (error != NULL) {
		lv_vendor_disp_lock();
		if (wifi) {
			bili_ui_set_wifi_status(error);
		} else {
			bili_ui_set_server(NULL, NULL, error);
		}
		lv_vendor_disp_unlock();
		return;
	}
	remove_history(wifi, index);
	bool disconnected = false;
	if (wifi) {
		struct bili_wifi_credentials credentials;
		snprintf(credentials.ssid, sizeof(credentials.ssid), "%s", name);
		snprintf(credentials.psk, sizeof(credentials.psk), "%s", msg->token);
		if (strcmp(s_settings.wifi.ssid, previous) == 0) {
			s_settings.wifi = credentials;
			if (strcmp(name, previous) != 0) {
				disconnected = bili_wifi_bk_disconnect() == 0;
			}
		}
		remember_wifi(&credentials);
		secure_zero(&credentials, sizeof(credentials));
	} else {
		if (active_server) {
			snprintf(s_settings.server, sizeof(s_settings.server), "%s", name);
			snprintf(s_settings.server_token, sizeof(s_settings.server_token), "%s", msg->token);
		}
		remember_server(name, msg->token);
	}
	publish_history(wifi, "已保存", disconnected);
}

static void handle_history(const struct bili_worker_msg *msg)
{
	const char *name = msg->server;
	if (msg->history_slot != 0) {
		size_t slot = msg->history_slot - 1U;
		name = msg->history_wifi ? s_settings.wifi_history[slot].ssid : s_settings.server_history[slot];
		if (name[0] == '\0') {
			WORKER_LOGE("History entry is empty\r\n");
			return;
		}
	}
	size_t index = msg->history_wifi ? find_wifi_history(name) : find_server_history(name);
	if (index >= BILI_HISTORY_MAX) {
		return;
	}
	if (!msg->history_remove) {
		if (msg->history_wifi) {
			struct bili_wifi_credentials wifi = s_settings.wifi_history[index];
			handle_wifi_join(&wifi, false);
		} else {
			update_server(name, s_settings.server_tokens[index]);
		}
		return;
	}

	bool disconnected = false;
	if (msg->history_wifi) {
		if (strcmp(name, s_settings.wifi.ssid) == 0) {
			disconnected = bili_wifi_bk_disconnect() == 0;
			mbedtls_platform_zeroize(&s_settings.wifi, sizeof(s_settings.wifi));
		}
	} else {
		if (strcmp(name, s_settings.server) == 0) {
			s_settings.server[0] = '\0';
			secure_zero(s_settings.server_token, sizeof(s_settings.server_token));
		}
	}
	remove_history(msg->history_wifi, index);
	publish_history(msg->history_wifi, "已删除", disconnected);
}

static void print_settings(void)
{
	uint8_t brightness = 0;
	(void)bk_lcd_backlight_get_brightness(&brightness);
	WORKER_LOGI("Brightness=%u Volume=%u Danmaku=%u Opacity=%u USB=%s\r\n",
		    (unsigned)brightness, (unsigned)bili_player_get_volume(),
		    (unsigned)bili_dm_get_density(), (unsigned)bili_dm_get_opacity(), bili_usb_disk_enabled() ? "on" : "off");
	const char *ssid = bili_wifi_bk_state() == BILI_WIFI_CONNECTED ?
			   bili_wifi_bk_current_ssid() : "";
	WORKER_LOGI("Wi-Fi: %s, saved: %s\r\n", ssid, s_settings.wifi.ssid);
	WORKER_LOGI("Server: %s, cache=%u MiB\r\n", s_settings.server, bili_cache_get_limit_mib());
	for (size_t i = 0; i < BILI_HISTORY_MAX; i++) {
		if (s_settings.wifi_history[i].ssid[0] != '\0') {
			WORKER_LOGI("Wi-Fi history %u: %s\r\n", (unsigned)i + 1, s_settings.wifi_history[i].ssid);
		}
		if (s_settings.server_history[i][0] != '\0') {
			WORKER_LOGI("Server history %u: %s\r\n", (unsigned)i + 1, s_settings.server_history[i]);
		}
	}
}

static void worker_thread(void *arg)
{
	struct bili_worker_msg msg;
	(void)arg;

	for (;;) {
		save_settings();
		bili_ui_tab_t cover_tab = pending_cover_tab();
		uint32_t timeout = s_settings_started ? 1000 : BEKEN_WAIT_FOREVER;
		if (cover_tab != BILI_UI_TAB_LOCAL || (s_local_title_next < s_local_count &&
		    bili_wifi_bk_state() == BILI_WIFI_CONNECTED && time(NULL) >= BILI_WORKER_VALID_EPOCH)) {
			timeout = BEKEN_NO_WAIT;
		}
		if (rtos_pop_from_queue(&s_queue, &msg, timeout) != BK_OK) {
			if (cover_tab != BILI_UI_TAB_LOCAL) {
				load_next_cover(cover_tab);
			} else {
				resolve_next_local_title();
			}
			continue;
		}
		switch (msg.type) {
		case BILI_WORKER_MSG_FETCH_TAB:
			if (msg.tab != BILI_UI_TAB_LOCAL || !s_local_scanned) {
				fetch_tab(msg.tab, TAB_OPEN, 1);
			}
			break;
		case BILI_WORKER_MSG_REFRESH_TAB:
			fetch_tab(msg.tab, TAB_REFRESH, msg.page);
			lv_vendor_disp_lock();
			bili_ui_finish_refresh(msg.tab);
			lv_vendor_disp_unlock();
			break;
		case BILI_WORKER_MSG_SEARCH:
			search_videos(msg.keyword, msg.page, msg.search_id);
			break;
		case BILI_WORKER_MSG_JOIN_WIFI:
			handle_wifi_join(&msg.credentials, false);
			break;
		case BILI_WORKER_MSG_RESTORE_WIFI:
			bili_font_load();
			lv_vendor_disp_lock();
			bili_ui_set_boot_status("正在读取设置");
			lv_vendor_disp_unlock();
			restore_settings();
			if (s_settings.wifi.ssid[0] != '\0') {
				msg.credentials = s_settings.wifi;
				handle_wifi_join(&msg.credentials, true);
			} else {
				start_local_home(NULL);
			}
			break;
		case BILI_WORKER_MSG_SCAN_WIFI:
			scan_wifi();
			break;
		case BILI_WORKER_MSG_SET_SERVER:
			update_server(msg.server, msg.token);
			break;
		case BILI_WORKER_MSG_SCAN_SERVER: {
			char urls[BILI_SERVER_SCAN_MAX][BILI_SERVER_URL_MAX] = {0};
			int count = bili_wifi_bk_state() == BILI_WIFI_CONNECTED ?
				bili_http_bk_discover_servers(urls[0], sizeof(urls[0]), BILI_SERVER_SCAN_MAX) : -ENETUNREACH;
			for (int i = 0; i < count; i++) {
				WORKER_LOGI("Server found: %s\r\n", urls[i]);
			}
			lv_vendor_disp_lock();
			bili_ui_set_servers(urls[0], count > 0 ? (size_t)count : 0);
			bili_ui_set_server(NULL, NULL, count > 0 ? "请选择服务" :
				    (count == -ENETUNREACH ? "请先连接无线网络" : "未找到服务"));
			lv_vendor_disp_unlock();
			break;
		}
		case BILI_WORKER_MSG_HISTORY:
			handle_history(&msg);
			break;
		case BILI_WORKER_MSG_EDIT_CONNECTION:
			edit_connection(&msg);
			break;
		case BILI_WORKER_MSG_SHOW_SETTINGS:
			print_settings();
			break;
		case BILI_WORKER_MSG_SET_CACHE: {
			if (msg.cache_mib != 0) {
				s_settings.cache_mib_le[0] = msg.cache_mib;
				s_settings.cache_mib_le[1] = msg.cache_mib >> 8;
				bili_cache_set_limit_mib(msg.cache_mib);
				s_settings_dirty = true;
				save_settings();
			}
			uint32_t kib[3] = {0};
			int ret = bili_cache_usage(msg.cache_clear, kib);
			unsigned mib = bili_cache_get_limit_mib();
			const char *status = "读取完成";
			if (ret != 0) {
				if (bili_usb_disk_enabled()) {
					status = "请先关闭共享存储";
				} else if (ret == -ENODEV) {
					status = "请插入存储卡";
				} else if (ret == -EBUSY) {
					status = "缓存正在使用";
				} else {
					status = "读取存储卡失败";
				}
			} else if (msg.cache_clear) {
				status = "已清理";
			} else if (msg.cache_mib != 0) {
				status = s_settings_dirty ? "已应用，等待存储卡保存" : "已保存";
			}
			lv_vendor_disp_lock();
			bili_ui_set_cache(mib, ret == 0 ? kib : NULL, status);
			lv_vendor_disp_unlock();
			if (ret == 0) {
				WORKER_LOGI("Cache: covers=%u KiB danmaku=%u KiB video=%u KiB limit=%u MiB\r\n",
					    (unsigned)kib[0], (unsigned)kib[1], (unsigned)kib[2], mib);
			} else {
				WORKER_LOGE("Cache operation failed: %d\r\n", ret);
			}
			break;
		}
		case BILI_WORKER_MSG_USB_DISK: {
			int ret = bili_usb_disk_set_enabled(msg.enable);
			bool enabled = bili_usb_disk_enabled();
			if (!enabled) {
				bili_font_load();
				if (bili_sd_mount() == 0) {
					bili_cache_prepare();
				}
			}
			char status[48];
			const char *notice = enabled ? "共享存储已开启" : "共享存储已关闭";
			if (ret != 0) {
				snprintf(status, sizeof(status), "共享切换失败（%d）", ret);
				notice = status;
			}
			lv_vendor_disp_lock();
			bili_ui_set_usb_disk(enabled, notice);
			lv_vendor_disp_unlock();
			WORKER_LOGI("USB storage %s (%d)\r\n", enabled ? "on" : "off", ret);
			break;
		}
		case BILI_WORKER_MSG_PLAY_VIDEO: {
			char path[BILI_LOCAL_PATH_MAX];
			const char *error;
			if (find_local_video(msg.video.bvid, path)) {
				WORKER_LOGI("Playing TF file for %s: %s\r\n", msg.video.bvid, path);
				(void)bili_player_file(path, &msg.video);
			} else if (network_ready(&error) == 0) {
				const char *server = s_settings.server[0] != '\0' ? s_settings.server : NULL;
				(void)bili_player_stream(&s_api, &msg.video, server, s_settings.server_token);
			} else {
				ui_set_status(error);
			}
			break;
		}
		case BILI_WORKER_MSG_PLAY_MJPEG: {
			const char *origin = s_settings.server[0] ? strchr(s_settings.server + 7, '/') : NULL;
			size_t length = origin != NULL ? (size_t)(origin - s_settings.server + 1) : 0;
			const char *token = length != 0 && strncmp(msg.path, s_settings.server, length) == 0 ?
					    s_settings.server_token : "";
			(void)bili_player_mjpeg(msg.path, token);
			break;
		}
		case BILI_WORKER_MSG_PLAY_FILE:
			play_local_file(msg.path);
			break;
		default:
			break;
		}
		secure_zero(&msg, sizeof(msg));
	}
}

int bili_worker_init(void)
{
	bk_err_t ret;
	bili_cache_init();

	if (s_queue_ready) {
		return 0;
	}
	if (bili_wifi_bk_init() != 0) {
		return -EIO;
	}
	ret = rtos_init_queue(&s_queue, "bili_cmd", sizeof(struct bili_worker_msg),
			      BILI_WORKER_QUEUE_DEPTH);
	if (ret != BK_OK) {
		return -ENOMEM;
	}
	s_queue_ready = true;
	ret = rtos_create_thread(&s_thread, BEKEN_APPLICATION_PRIORITY, "bili_worker",
				 worker_thread, BILI_WORKER_STACK_SIZE, NULL);
	if (ret != BK_OK) {
		s_queue_ready = false;
		(void)rtos_deinit_queue(&s_queue);
		return -EIO;
	}
	return 0;
}

int bili_worker_join_wifi(const char *ssid, const char *psk)
{
	struct bili_worker_msg msg = {0};
	size_t ssid_len, psk_len;
	int ret;

	if (ssid == NULL || psk == NULL) {
		return -EINVAL;
	}
	ssid_len = strlen(ssid);
	psk_len = strlen(psk);
	if (ssid_len == 0 || ssid_len >= sizeof(msg.credentials.ssid) ||
	    psk_len >= sizeof(msg.credentials.psk)) {
		return -EINVAL;
	}
	if (psk_len != 0 && psk_len < 8) {
		return -EINVAL;
	}
	msg.type = BILI_WORKER_MSG_JOIN_WIFI;
	memcpy(msg.credentials.ssid, ssid, ssid_len + 1);
	memcpy(msg.credentials.psk, psk, psk_len + 1);
	ret = enqueue_message(&msg);
	secure_zero(&msg, sizeof(msg));
	return ret;
}

int bili_worker_restore_wifi(void)
{
	struct bili_worker_msg msg = {.type = BILI_WORKER_MSG_RESTORE_WIFI};
	return enqueue_message(&msg);
}

int bili_worker_on_wifi_scan(void *user_ctx)
{
	(void)user_ctx;
	struct bili_worker_msg msg = {.type = BILI_WORKER_MSG_SCAN_WIFI};
	return enqueue_message(&msg);
}

int bili_worker_on_wifi_join(void *user_ctx, const char *ssid, const char *psk)
{
	(void)user_ctx;
	return bili_worker_join_wifi(ssid, psk);
}

int bili_worker_on_cache(void *user_ctx, unsigned mib, unsigned clear_mask)
{
	(void)user_ctx;
	struct bili_worker_msg msg = {
		.type = BILI_WORKER_MSG_SET_CACHE, .cache_mib = mib, .cache_clear = clear_mask,
	};
	return mib <= 512 && clear_mask <= BILI_CACHE_ALL ? enqueue_message(&msg) : -EINVAL;
}

int bili_worker_show_settings(void)
{
	struct bili_worker_msg msg = {.type = BILI_WORKER_MSG_SHOW_SETTINGS};
	return enqueue_message(&msg);
}

int bili_worker_history_slot(bool wifi, bool remove, unsigned slot)
{
	if (slot == 0 || slot > BILI_HISTORY_MAX) {
		return -EINVAL;
	}
	struct bili_worker_msg msg = {
		.type = BILI_WORKER_MSG_HISTORY, .history_wifi = wifi,
		.history_remove = remove, .history_slot = slot,
	};
	return enqueue_message(&msg);
}

int bili_worker_on_history(void *user_ctx, bool wifi, bool remove, const char *name)
{
	(void)user_ctx;
	struct bili_worker_msg msg = {
		.type = BILI_WORKER_MSG_HISTORY, .history_wifi = wifi, .history_remove = remove,
	};
	if (name == NULL || name[0] == '\0' || strlen(name) >= sizeof(msg.server)) {
		return -EINVAL;
	}
	snprintf(msg.server, sizeof(msg.server), "%s", name);
	return enqueue_message(&msg);
}

int bili_worker_on_server(void *user_ctx, const char *url, const char *token)
{
	(void)user_ctx;
	struct bili_worker_msg msg = {.type = BILI_WORKER_MSG_SCAN_SERVER};
	if (url != NULL) {
		if (token == NULL || !bili_settings_valid_token(token) ||
		    (url[0] != '\0' && token[0] == '\0') || !bili_settings_valid_server(url) ||
		    (strlen(url) + sizeof("/bilibili") > sizeof(msg.server) && strchr(url + 7, '/') == NULL)) {
			return -EINVAL;
		}
		msg.type = BILI_WORKER_MSG_SET_SERVER;
		snprintf(msg.server, sizeof(msg.server), "%s", url);
		snprintf(msg.token, sizeof(msg.token), "%s", token);
	}
	int ret = enqueue_message(&msg);
	secure_zero(&msg, sizeof(msg));
	return ret;
}

int bili_worker_edit_connection(void *user_ctx, bool wifi, const char *previous,
                                const char *name, const char *password)
{
	(void)user_ctx;
	struct bili_worker_msg msg = {.type = BILI_WORKER_MSG_EDIT_CONNECTION, .history_wifi = wifi};
	size_t len = strlen(name);
	size_t pass_len = strlen(password);
	if (previous[0] == '\0' || strlen(previous) >= sizeof(msg.connection.previous) ||
	    len == 0 ||
	    pass_len >= sizeof(msg.token)) {
		return -EINVAL;
	}
	if (wifi ? (len >= sizeof(msg.credentials.ssid) || (pass_len != 0 && pass_len < 8)) :
	    (pass_len == 0 || !bili_settings_valid_token(password) || !bili_settings_valid_server(name) ||
	     (len + sizeof("/bilibili") > sizeof(msg.connection.name) && strchr(name + 7, '/') == NULL))) {
		return -EINVAL;
	}
	snprintf(msg.connection.previous, sizeof(msg.connection.previous), "%s", previous);
	snprintf(msg.connection.name, sizeof(msg.connection.name), "%s", name);
	snprintf(msg.token, sizeof(msg.token), "%s", password);
	int ret = enqueue_message(&msg);
	secure_zero(&msg, sizeof(msg));
	return ret;
}

int bili_worker_on_usb_disk(void *user_ctx, bool enable)
{
	(void)user_ctx;
	struct bili_worker_msg msg = {.type = BILI_WORKER_MSG_USB_DISK, .enable = enable};
	return enqueue_message(&msg);
}

int bili_worker_on_refresh(void *user_ctx, bili_ui_tab_t tab, int page)
{
	(void)user_ctx;
	struct bili_worker_msg msg = {.type = BILI_WORKER_MSG_REFRESH_TAB, .tab = tab, .page = page};
	return enqueue_message(&msg);
}

int bili_worker_on_tab_changed(void *user_ctx, bili_ui_tab_t tab)
{
	struct bili_worker_msg msg = {0};
	(void)user_ctx;
	msg.type = BILI_WORKER_MSG_FETCH_TAB;
	msg.tab = tab;
	int ret = enqueue_message(&msg);
	secure_zero(&msg, sizeof(msg));
	return ret;
}

int bili_worker_on_search(void *user_ctx, const char *keyword, int page, uint32_t request_id)
{
	struct bili_worker_msg msg = {.type = BILI_WORKER_MSG_SEARCH, .search_id = request_id, .page = page};
	(void)user_ctx;
	if (keyword == NULL || keyword[0] == '\0') {
		return -EINVAL;
	}
	size_t len = strlen(keyword);
	if (len >= sizeof(msg.keyword)) {
		return -EINVAL;
	}
	memcpy(msg.keyword, keyword, len + 1);
	int ret = enqueue_message(&msg);
	secure_zero(&msg, sizeof(msg));
	return ret;
}

void bili_worker_on_video_selected(void *user_ctx, bili_ui_tab_t tab,
				  const struct bili_video *video)
{
	(void)user_ctx;
	(void)tab;
	struct bili_worker_msg msg = {.type = BILI_WORKER_MSG_PLAY_VIDEO, .video = *video};
	if (enqueue_message(&msg) != 0) {
		bili_ui_set_status("暂时无法开始播放");
	}
}

int bili_worker_play_bvid(const char *bvid)
{
	struct bili_worker_msg msg = {.type = BILI_WORKER_MSG_PLAY_VIDEO};
	if (strncmp(bvid, "BV", 2) != 0 || strlen(bvid) != 12 ||
	    strspn(bvid, "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz") != 12) {
		return -EINVAL;
	}
	memcpy(msg.video.bvid, bvid, 13);
	memcpy(msg.video.title, bvid, 13);
	return enqueue_message(&msg);
}

int bili_worker_play_mjpeg(const char *url)
{
	struct bili_worker_msg msg = {.type = BILI_WORKER_MSG_PLAY_MJPEG};
	if (url == NULL || strncmp(url, "http://", 7) != 0 || url[7] == '\0') {
		return -EINVAL;
	}
	int len = snprintf(msg.path, sizeof(msg.path), "%s", url);
	if (len < 0 || (size_t)len >= sizeof(msg.path)) {
		return -EINVAL;
	}
	return enqueue_message(&msg);
}

int bili_worker_play_file(const char *path)
{
	struct bili_worker_msg msg = {.type = BILI_WORKER_MSG_PLAY_FILE};
	if (path == NULL || strncmp(path, BILI_SD_PATH "/", sizeof(BILI_SD_PATH)) != 0) {
		return -EINVAL;
	}
	int len = snprintf(msg.path, sizeof(msg.path), "%s", path);
	if (len < 0 || (size_t)len >= sizeof(msg.path)) {
		return -EINVAL;
	}
	return enqueue_message(&msg);
}

void bili_worker_on_local_selected(void *user_ctx, const char *name)
{
	(void)user_ctx;
	char path[BILI_LOCAL_PATH_MAX];
	int len = snprintf(path, sizeof(path), BILI_SD_PATH "/%s", name);
	if (len < 0 || (size_t)len >= sizeof(path) || bili_worker_play_file(path) != 0) {
		bili_ui_set_status("暂时无法开始播放");
	}
}

