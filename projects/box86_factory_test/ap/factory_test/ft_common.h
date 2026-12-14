#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <common/bk_include.h>
#include <common/bk_err.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FT_DETAIL_STR_MAX_LEN   96
#define FT_WIFI_MAX_TOP_APS     5
#define FT_WIFI_SSID_MAX_LEN    33
#define FT_BLE_NAME_MAX_LEN     32
#define FT_SENSOR_NAME_MAX_LEN  32
#define FT_CHG_STATUS_MAX_LEN   24

/**
 * @brief Factory test item identifiers (9 items total)
 */
typedef enum {
    FT_ITEM_LCD_BL = 0,
    FT_ITEM_TOUCH,
    FT_ITEM_SDCARD,
    FT_ITEM_AUDIO,
    FT_ITEM_CAMERA,
    FT_ITEM_BATTERY,
    FT_ITEM_WIFI,
    FT_ITEM_BLE,
    FT_ITEM_USB_INFO,
    FT_ITEM_MAX
} ft_item_t;

/**
 * @brief Factory test execution state
 */
typedef enum {
    FT_STATE_WAIT = 0,
    FT_STATE_RUNNING,
    FT_STATE_PASS,
    FT_STATE_FAIL
} ft_state_t;

/**
 * @brief Single test item result record
 */
typedef struct {
    ft_item_t item;
    ft_state_t state;
    int32_t err_code;
    uint32_t start_ms;
    uint32_t duration_ms;
    char detail[FT_DETAIL_STR_MAX_LEN];
} ft_item_result_t;

/**
 * @brief Aggregated summary of all test items
 */
typedef struct {
    uint8_t total;
    uint8_t wait_cnt;
    uint8_t running_cnt;
    uint8_t pass_cnt;
    uint8_t fail_cnt;
    bool auto_running;
    ft_item_result_t items[FT_ITEM_MAX];
} ft_summary_t;

/**
 * @brief Callback invoked when any item result changes (called without holding manager mutex)
 */
typedef void (*ft_state_change_cb_t)(ft_item_t item, const ft_item_result_t *result, void *user_data);

/**
 * @brief Custom auto-check runner function type
 */
typedef bk_err_t (*ft_auto_check_executor_t)(void);

/* ============================================================================
 * 1. Factory Test State Manager (ft_manager.c)
 * ========================================================================== */

bk_err_t ft_manager_init(void);
void ft_manager_deinit(void);

const char *ft_item_name(ft_item_t item);
const char *ft_state_name(ft_state_t state);

bk_err_t ft_manager_set_result(ft_item_t item, ft_state_t state, int32_t err_code, const char *detail_fmt, ...);
bk_err_t ft_manager_get_result(ft_item_t item, ft_item_result_t *out_result);
bk_err_t ft_manager_reset_all(void);
bk_err_t ft_manager_get_summary(ft_summary_t *out_summary);

bk_err_t ft_manager_register_callback(ft_state_change_cb_t cb, void *user_data);
void ft_manager_set_auto_executor(ft_auto_check_executor_t executor);

bk_err_t ft_manager_start_auto_check(void);
bk_err_t ft_manager_stop_auto_check(void);
bool ft_manager_is_auto_running(void);

/**
 * @brief Weak hook called by the auto-check worker thread if no executor is registered.
 *        Stage 4 may implement this directly or register via ft_manager_set_auto_executor().
 */
bk_err_t ft_auto_check_run(void);

/* ============================================================================
 * 2. Display & Touch Module (ft_display)
 * ========================================================================== */

typedef enum {
    FT_LCD_PATTERN_NONE = 0,
    FT_LCD_PATTERN_COLORBAR,
    FT_LCD_PATTERN_RED,
    FT_LCD_PATTERN_GREEN,
    FT_LCD_PATTERN_BLUE,
    FT_LCD_PATTERN_WHITE,
    FT_LCD_PATTERN_BLACK,
    FT_LCD_PATTERN_MAX
} ft_lcd_pattern_t;

typedef struct {
    uint16_t width;
    uint16_t height;
    uint8_t backlight_pct;
    bool backlight_on;
    ft_lcd_pattern_t pattern;
    bool pattern_active;
    bool tp_ready;
    bool tp_pressed;
    uint16_t tp_x;
    uint16_t tp_y;
    uint32_t tp_event_cnt;
    uint8_t tp_zone_mask; /* Bitmask for touched corners/zones (bits 0..3) */
} ft_display_info_t;

bk_err_t ft_display_init(void);
bk_err_t ft_display_set_backlight(uint8_t percent);
bk_err_t ft_display_show_pattern(ft_lcd_pattern_t pattern);
bk_err_t ft_display_stop_pattern(void);
bk_err_t ft_display_read_touch(bool *pressed, uint16_t *x, uint16_t *y);
bk_err_t ft_display_get_info(ft_display_info_t *info);
bk_err_t ft_display_run_lcd_check(void);
bk_err_t ft_display_run_touch_reset(void);

/* ============================================================================
 * 3. SD Card Module (ft_sdcard)
 * ========================================================================== */

typedef struct {
    bool card_inserted;     /* SD_CD pin detected state */
    bool mounted;
    uint32_t capacity_mb;
    uint32_t free_mb;
    bool rw_verified;
    uint32_t write_kbps;
    uint32_t read_kbps;
    int32_t last_err;
} ft_sdcard_info_t;

bk_err_t ft_sdcard_init(void);
bool ft_sdcard_is_inserted(void);
bk_err_t ft_sdcard_run_test(void);
bk_err_t ft_sdcard_get_info(ft_sdcard_info_t *info);

/* ============================================================================
 * 4. Audio Module (ft_audio)
 * ========================================================================== */

typedef enum {
    FT_AUDIO_IDLE = 0,
    FT_AUDIO_PLAYING_TONE,
    FT_AUDIO_RECORDING,
    FT_AUDIO_PLAYING_RECORD
} ft_audio_state_t;

typedef struct {
    ft_audio_state_t state;
    uint32_t sample_rate;
    uint8_t volume_pct;
    uint32_t record_duration_ms;
    uint32_t recorded_bytes;
    int16_t peak_amp;
    uint16_t rms_amp;
    bool tone_done;
    bool record_done;
    bool playback_done;
    int32_t last_err;
} ft_audio_info_t;

bk_err_t ft_audio_init(void);
bk_err_t ft_audio_set_volume(uint8_t percent);
bk_err_t ft_audio_play_tone(uint32_t freq_hz, uint32_t duration_ms);
bk_err_t ft_audio_start_record(uint32_t duration_ms);
bk_err_t ft_audio_play_recorded(void);
bk_err_t ft_audio_stop(void);
bk_err_t ft_audio_run_loopback_test(void);
bk_err_t ft_audio_get_info(ft_audio_info_t *info);

/* ============================================================================
 * 5. Camera Module (ft_camera)
 * ========================================================================== */

typedef struct {
    bool running;
    bool mirror_h;
    char sensor_name[FT_SENSOR_NAME_MAX_LEN];
    uint16_t width;
    uint16_t height;
    uint32_t frame_count;
    uint32_t err_count;
    uint16_t fps_x10;
    int32_t last_err;
} ft_camera_info_t;

bk_err_t ft_camera_init(void);
bk_err_t ft_camera_start(void);
bk_err_t ft_camera_stop(void);
bk_err_t ft_camera_set_mirror(bool mirror_h);
bk_err_t ft_camera_get_mirror(bool *mirror_h);
bk_err_t ft_camera_get_info(ft_camera_info_t *info);
bk_err_t ft_camera_copy_preview_rgb565(uint16_t *dst_buf, uint16_t dst_w, uint16_t dst_h, uint32_t *out_frame_id);

/* ============================================================================
 * 6. Power / Battery ADC Module (ft_power)
 * ========================================================================== */

typedef struct {
    uint16_t adc_raw;
    uint32_t adc_pin_mv;    /* Measured voltage at ADC_14 pin (mV) */
    uint32_t vbat_mv;       /* Converted VBAT voltage (mV) */
    uint8_t stby_level;     /* BAT_STBY GPIO logic level (0/1) */
    uint8_t chrg_level;     /* BAT_CHRG GPIO logic level (0/1) */
    char chg_status[FT_CHG_STATUS_MAX_LEN];
    bool valid;
    int32_t last_err;
} ft_power_info_t;

bk_err_t ft_power_init(void);
bk_err_t ft_power_sample(ft_power_info_t *out_info);
bk_err_t ft_power_get_info(ft_power_info_t *info);
bk_err_t ft_power_run_test(void);

/* ============================================================================
 * 7. Wireless (Wi-Fi & BLE) Module (ft_wireless)
 * ========================================================================== */

typedef struct {
    char ssid[FT_WIFI_SSID_MAX_LEN];
    uint8_t bssid[6];
    int8_t rssi;
    uint8_t channel;
    uint8_t security;
} ft_wifi_ap_t;

typedef struct {
    bool scanning;
    bool done;
    uint16_t ap_count;
    uint8_t top_count;
    ft_wifi_ap_t top_aps[FT_WIFI_MAX_TOP_APS];
    int8_t best_rssi;
    char best_ssid[FT_WIFI_SSID_MAX_LEN];
    uint8_t mac[6];
    int32_t last_err;
} ft_wifi_info_t;

typedef struct {
    bool scanning;
    bool done;
    uint16_t dev_count;
    int8_t best_rssi;
    char best_name[FT_BLE_NAME_MAX_LEN];
    uint8_t best_addr[6];
    uint8_t own_mac[6];
    int32_t last_err;
} ft_ble_info_t;

bk_err_t ft_wireless_init(void);
bk_err_t ft_wifi_start_scan(void);
bk_err_t ft_wifi_get_info(ft_wifi_info_t *info);
bk_err_t ft_ble_start_scan(uint32_t duration_ms);
bk_err_t ft_ble_stop_scan(void);
bk_err_t ft_ble_get_info(ft_ble_info_t *info);

/* ============================================================================
 * 8. USB / System Info & CLI Module (ft_usb_cli)
 * ========================================================================== */

typedef struct {
    bool usb_inited;
    bool usb_enumerated;
    uint32_t hid_tx_cnt;
    uint32_t free_heap;
    uint32_t min_free_heap;
    uint32_t free_psram;
    uint32_t total_psram;
    uint32_t uptime_ms;
    char fw_version[32];
    uint8_t wifi_mac[6];
    uint8_t ble_mac[6];
} ft_sys_info_t;

bk_err_t ft_usb_init(void);
bk_err_t ft_usb_deinit(void);
bool ft_usb_is_enumerated(void);
bk_err_t ft_usb_send_hid_test_report(void);
bk_err_t ft_sys_get_info(ft_sys_info_t *info);
bk_err_t ft_usb_run_test(void);
int ft_cli_init(void);

/* ============================================================================
 * 9. LVGL UI Entry Module (ft_ui)
 * ========================================================================== */

void ft_ui_init(void);
void ft_ui_notify_update(ft_item_t item);

#ifdef __cplusplus
}
#endif
