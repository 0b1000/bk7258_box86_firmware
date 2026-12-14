#include "ft_common.h"

#include <stdio.h>
#include <string.h>
#include <os/os.h>
#include <os/mem.h>
#include <components/log.h>
#include <components/event.h>
#include <components/system.h>
#include <modules/wifi.h>
#include <modules/wifi_types.h>
#include <components/bluetooth/bk_dm_bluetooth.h>
#include <components/bluetooth/bk_ble.h>
#include <components/bluetooth/bk_ble_types.h>
#include <components/bluetooth/bk_dm_gap_ble_types.h>

#define TAG "ft_wireless"

#define FT_BLE_DEFAULT_SCAN_MS      4000
#define FT_BLE_MIN_SCAN_MS          1000
#define FT_BLE_MAX_SCAN_MS          10000
#define FT_BLE_TIMER_MARGIN_MS      800
#define FT_BLE_MAX_SEEN_DEVS        128

typedef enum {
    FT_BLE_IDLE = 0,
    FT_BLE_WAIT_CREATE,
    FT_BLE_WAIT_START,
    FT_BLE_SCANNING
} ft_ble_fsm_t;

typedef struct {
    uint8_t addr[6];
    uint8_t addr_type;
} ft_ble_seen_dev_t;

typedef struct {
    bool initialized;
    beken_mutex_t wifi_mutex;
    beken_mutex_t ble_mutex;

    ft_wifi_info_t wifi_info;
    bool wifi_cb_registered;

    ft_ble_info_t ble_info;
    ft_ble_fsm_t ble_fsm;
    uint8_t ble_actv_idx;
    bool ble_actv_created;
    uint32_t ble_duration_10ms;
    beken2_timer_t ble_timer;
    bool ble_timer_inited;
    ft_ble_seen_dev_t ble_seen[FT_BLE_MAX_SEEN_DEVS];
    uint16_t ble_seen_cnt;
} ft_wireless_ctx_t;

static ft_wireless_ctx_t s_wl = {0};

static void ft_wireless_refresh_wifi_mac(void)
{
    uint8_t mac[6] = {0};
    if (bk_wifi_sta_get_mac(mac) != BK_OK) {
        bk_get_mac(mac, MAC_TYPE_STA);
    }
    rtos_lock_mutex(&s_wl.wifi_mutex);
    memcpy(s_wl.wifi_info.mac, mac, 6);
    rtos_unlock_mutex(&s_wl.wifi_mutex);
}

static void ft_wireless_refresh_ble_mac(void)
{
    uint8_t mac[6] = {0};
    if (bk_bluetooth_get_address(mac) != BT_OK) {
        bk_get_mac(mac, MAC_TYPE_BLUETOOTH);
    }
    rtos_lock_mutex(&s_wl.ble_mutex);
    memcpy(s_wl.ble_info.own_mac, mac, 6);
    rtos_unlock_mutex(&s_wl.ble_mutex);
}

static int ft_wifi_scan_done_cb(void *arg, event_module_t event_module,
                                int event_id, void *event_data)
{
    (void)arg;
    (void)event_module;
    (void)event_id;
    (void)event_data;

    rtos_lock_mutex(&s_wl.wifi_mutex);
    bool expecting = s_wl.wifi_info.scanning;
    rtos_unlock_mutex(&s_wl.wifi_mutex);

    if (!expecting) {
        return BK_OK;
    }

    wifi_scan_result_t scan_result = {0};
    bk_err_t ret = bk_wifi_scan_get_result(&scan_result);

    ft_wifi_ap_t top_aps[FT_WIFI_MAX_TOP_APS];
    memset(top_aps, 0, sizeof(top_aps));
    uint8_t top_cnt = 0;
    uint16_t total_aps = 0;
    int8_t best_rssi = -127;
    char best_ssid[FT_WIFI_SSID_MAX_LEN] = {0};

    if (ret == BK_OK && scan_result.ap_num > 0 && scan_result.aps != NULL) {
        total_aps = (uint16_t)scan_result.ap_num;

        for (int i = 0; i < scan_result.ap_num; i++) {
            const wifi_scan_ap_info_t *ap = &scan_result.aps[i];
            int8_t rssi = (int8_t)ap->rssi;

            int insert_pos = -1;
            for (int j = 0; j < top_cnt; j++) {
                if (rssi > top_aps[j].rssi) {
                    insert_pos = j;
                    break;
                }
            }
            if (insert_pos < 0 && top_cnt < FT_WIFI_MAX_TOP_APS) {
                insert_pos = top_cnt;
            }
            if (insert_pos >= 0) {
                int move_end = (top_cnt < FT_WIFI_MAX_TOP_APS) ? top_cnt : (FT_WIFI_MAX_TOP_APS - 1);
                for (int k = move_end; k > insert_pos; k--) {
                    top_aps[k] = top_aps[k - 1];
                }
                if (top_cnt < FT_WIFI_MAX_TOP_APS) {
                    top_cnt++;
                }
                snprintf(top_aps[insert_pos].ssid, FT_WIFI_SSID_MAX_LEN, "%s",
                         (ap->ssid[0] != '\0') ? ap->ssid : "<hidden>");
                memcpy(top_aps[insert_pos].bssid, ap->bssid, 6);
                top_aps[insert_pos].rssi = rssi;
                top_aps[insert_pos].channel = ap->channel;
                top_aps[insert_pos].security = (uint8_t)ap->security;
            }
        }

        if (top_cnt > 0) {
            best_rssi = top_aps[0].rssi;
            snprintf(best_ssid, sizeof(best_ssid), "%s", top_aps[0].ssid);
        }
    }

    bk_wifi_scan_free_result(&scan_result);

    rtos_lock_mutex(&s_wl.wifi_mutex);
    s_wl.wifi_info.scanning = false;
    s_wl.wifi_info.done = true;
    s_wl.wifi_info.ap_count = total_aps;
    s_wl.wifi_info.top_count = top_cnt;
    memcpy(s_wl.wifi_info.top_aps, top_aps, sizeof(top_aps));
    s_wl.wifi_info.best_rssi = best_rssi;
    memcpy(s_wl.wifi_info.best_ssid, best_ssid, sizeof(best_ssid));
    s_wl.wifi_info.last_err = ret;
    rtos_unlock_mutex(&s_wl.wifi_mutex);

    if (ret == BK_OK && total_aps >= 1) {
        ft_manager_set_result(FT_ITEM_WIFI, FT_STATE_PASS, BK_OK,
                              "Found %u APs (best: %s %ddBm)",
                              (unsigned int)total_aps, best_ssid, (int)best_rssi);
    } else if (ret != BK_OK) {
        ft_manager_set_result(FT_ITEM_WIFI, FT_STATE_FAIL, ret,
                              "Wi-Fi scan result err: %d", ret);
    } else {
        ft_manager_set_result(FT_ITEM_WIFI, FT_STATE_FAIL, BK_ERR_NOT_FOUND,
                              "No Wi-Fi AP found");
    }

    ft_ui_notify_update(FT_ITEM_WIFI);
    BK_LOGI(TAG, "Wi-Fi scan done: %u APs, best=%s (%d dBm), ret=%d\r\n",
            (unsigned int)total_aps, best_ssid, (int)best_rssi, ret);
    return BK_OK;
}

static void ft_ble_parse_adv_name(const uint8_t *adv_data, uint8_t adv_len,
                                  char *out_name, size_t out_cap)
{
    if (adv_data == NULL || adv_len == 0 || out_name == NULL || out_cap == 0) {
        return;
    }

    out_name[0] = '\0';
    uint8_t pos = 0;

    while (pos < adv_len) {
        uint8_t field_len = adv_data[pos];
        if (field_len == 0 || (uint16_t)pos + 1U + (uint16_t)field_len > (uint16_t)adv_len) {
            break;
        }

        uint8_t ad_type = adv_data[pos + 1];
        if ((ad_type == BK_BLE_AD_TYPE_NAME_CMPL || ad_type == BK_BLE_AD_TYPE_NAME_SHORT) &&
            field_len > 1) {
            uint8_t name_len = field_len - 1;
            if (name_len >= out_cap) {
                name_len = (uint8_t)(out_cap - 1);
            }
            memcpy(out_name, &adv_data[pos + 2], name_len);
            out_name[name_len] = '\0';
            if (ad_type == BK_BLE_AD_TYPE_NAME_CMPL) {
                break;
            }
        }

        pos = (uint8_t)(pos + 1U + field_len);
    }
}

static void ft_ble_finalize_scan(bk_err_t err)
{
    uint16_t dev_cnt = 0;
    int8_t best_rssi = -127;
    char best_name[FT_BLE_NAME_MAX_LEN] = {0};
    uint8_t best_addr[6] = {0};
    bool was_scanning = false;

    if (s_wl.ble_timer_inited && rtos_is_oneshot_timer_running(&s_wl.ble_timer)) {
        rtos_stop_oneshot_timer(&s_wl.ble_timer);
    }

    rtos_lock_mutex(&s_wl.ble_mutex);
    if (s_wl.ble_info.scanning) {
        was_scanning = true;
        s_wl.ble_info.scanning = false;
        s_wl.ble_info.done = true;
        s_wl.ble_info.last_err = err;
        s_wl.ble_fsm = FT_BLE_IDLE;
        dev_cnt = s_wl.ble_info.dev_count;
        best_rssi = s_wl.ble_info.best_rssi;
        memcpy(best_name, s_wl.ble_info.best_name, sizeof(best_name));
        memcpy(best_addr, s_wl.ble_info.best_addr, sizeof(best_addr));
    }
    rtos_unlock_mutex(&s_wl.ble_mutex);

    if (!was_scanning) {
        return;
    }

    if (err != BK_OK) {
        ft_manager_set_result(FT_ITEM_BLE, FT_STATE_FAIL, err, "BLE scan error: %d", err);
    } else if (dev_cnt >= 1) {
        if (best_name[0] != '\0') {
            ft_manager_set_result(FT_ITEM_BLE, FT_STATE_PASS, BK_OK,
                                  "Found %u devs (best: %s %ddBm)",
                                  (unsigned int)dev_cnt, best_name, (int)best_rssi);
        } else {
            ft_manager_set_result(FT_ITEM_BLE, FT_STATE_PASS, BK_OK,
                                  "Found %u devs (best: %02X:%02X:%02X:%02X:%02X:%02X %ddBm)",
                                  (unsigned int)dev_cnt,
                                  best_addr[5], best_addr[4], best_addr[3],
                                  best_addr[2], best_addr[1], best_addr[0],
                                  (int)best_rssi);
        }
    } else {
        ft_manager_set_result(FT_ITEM_BLE, FT_STATE_FAIL, BK_ERR_NOT_FOUND, "No BLE device found");
    }

    ft_ui_notify_update(FT_ITEM_BLE);
    BK_LOGI(TAG, "BLE scan done: %u devs, best=%ddBm, err=%d\r\n",
            (unsigned int)dev_cnt, (int)best_rssi, err);
}

static void ft_ble_cmd_cb(ble_cmd_t cmd, ble_cmd_param_t *param);

static void ft_ble_timer_cb(void *larg, void *rarg)
{
    (void)larg;
    (void)rarg;

    rtos_lock_mutex(&s_wl.ble_mutex);
    bool scanning = s_wl.ble_info.scanning;
    ft_ble_fsm_t fsm = s_wl.ble_fsm;
    uint8_t actv_idx = s_wl.ble_actv_idx;
    rtos_unlock_mutex(&s_wl.ble_mutex);

    if (!scanning) {
        return;
    }

    BK_LOGI(TAG, "BLE scan timeout timer triggered (fsm=%d, actv=%u)\r\n", fsm, actv_idx);
    if (fsm == FT_BLE_SCANNING && actv_idx != 0xFFU) {
        bk_ble_stop_scaning(actv_idx, ft_ble_cmd_cb);
    }
    ft_ble_finalize_scan(BK_OK);
}

static void ft_ble_cmd_cb(ble_cmd_t cmd, ble_cmd_param_t *param)
{
    ble_err_t status = (param != NULL) ? param->status : BK_FAIL;

    switch (cmd) {
    case BLE_CREATE_SCAN: {
        uint8_t actv_idx = 0xFFU;
        uint32_t dur_10ms = 0;
        bool should_start = false;

        rtos_lock_mutex(&s_wl.ble_mutex);
        if (s_wl.ble_fsm == FT_BLE_WAIT_CREATE && s_wl.ble_info.scanning) {
            if (status == BK_OK) {
                s_wl.ble_actv_created = true;
                s_wl.ble_fsm = FT_BLE_WAIT_START;
                actv_idx = s_wl.ble_actv_idx;
                dur_10ms = s_wl.ble_duration_10ms;
                should_start = true;
            }
        }
        rtos_unlock_mutex(&s_wl.ble_mutex);

        if (status != BK_OK) {
            BK_LOGE(TAG, "BLE_CREATE_SCAN failed: %d\r\n", status);
            ft_ble_finalize_scan((bk_err_t)status);
        } else if (should_start) {
            ble_err_t ret = bk_ble_start_scaning_ex(actv_idx, 0, (uint16_t)dur_10ms, 0, ft_ble_cmd_cb);
            if (ret != BK_OK) {
                BK_LOGE(TAG, "bk_ble_start_scaning_ex failed: %d\r\n", ret);
                ft_ble_finalize_scan((bk_err_t)ret);
            }
        }
        break;
    }

    case BLE_START_SCAN:
        if (status != BK_OK) {
            BK_LOGE(TAG, "BLE_START_SCAN failed: %d\r\n", status);
            rtos_lock_mutex(&s_wl.ble_mutex);
            s_wl.ble_actv_created = false;
            rtos_unlock_mutex(&s_wl.ble_mutex);
            ft_ble_finalize_scan((bk_err_t)status);
        } else {
            rtos_lock_mutex(&s_wl.ble_mutex);
            if (s_wl.ble_fsm == FT_BLE_WAIT_START && s_wl.ble_info.scanning) {
                s_wl.ble_fsm = FT_BLE_SCANNING;
            }
            rtos_unlock_mutex(&s_wl.ble_mutex);
        }
        break;

    case BLE_STOP_SCAN:
        ft_ble_finalize_scan(BK_OK);
        break;

    default:
        break;
    }
}

static void ft_ble_notice_cb(ble_notice_t notice, void *param)
{
    switch (notice) {
    case BLE_5_REPORT_ADV: {
        if (param == NULL) {
            break;
        }
        const ble_recv_adv_t *rep = (const ble_recv_adv_t *)param;
        char dev_name[FT_BLE_NAME_MAX_LEN] = {0};
        ft_ble_parse_adv_name(rep->data, rep->data_len, dev_name, sizeof(dev_name));

        rtos_lock_mutex(&s_wl.ble_mutex);
        if (s_wl.ble_info.scanning) {
            bool seen = false;
            for (uint16_t i = 0; i < s_wl.ble_seen_cnt; i++) {
                if (s_wl.ble_seen[i].addr_type == rep->adv_addr_type &&
                    memcmp(s_wl.ble_seen[i].addr, rep->adv_addr, 6) == 0) {
                    seen = true;
                    break;
                }
            }

            if (!seen) {
                if (s_wl.ble_seen_cnt < FT_BLE_MAX_SEEN_DEVS) {
                    memcpy(s_wl.ble_seen[s_wl.ble_seen_cnt].addr, rep->adv_addr, 6);
                    s_wl.ble_seen[s_wl.ble_seen_cnt].addr_type = rep->adv_addr_type;
                    s_wl.ble_seen_cnt++;
                }
                s_wl.ble_info.dev_count++;
            }

            bool is_first = (s_wl.ble_info.dev_count == 1 && !seen);
            bool is_stronger = (rep->rssi > s_wl.ble_info.best_rssi);
            bool same_best = (memcmp(s_wl.ble_info.best_addr, rep->adv_addr, 6) == 0);

            if (is_first || is_stronger) {
                s_wl.ble_info.best_rssi = rep->rssi;
                memcpy(s_wl.ble_info.best_addr, rep->adv_addr, 6);
                if (dev_name[0] != '\0') {
                    snprintf(s_wl.ble_info.best_name, FT_BLE_NAME_MAX_LEN, "%s", dev_name);
                } else if (!same_best) {
                    s_wl.ble_info.best_name[0] = '\0';
                }
            } else if (same_best && dev_name[0] != '\0' && s_wl.ble_info.best_name[0] == '\0') {
                snprintf(s_wl.ble_info.best_name, FT_BLE_NAME_MAX_LEN, "%s", dev_name);
            }
        }
        rtos_unlock_mutex(&s_wl.ble_mutex);
        break;
    }

    case BLE_5_SCAN_STOPPED_EVENT:
        ft_ble_finalize_scan(BK_OK);
        break;

    default:
        break;
    }
}

bk_err_t ft_wireless_init(void)
{
    if (s_wl.initialized) {
        return BK_OK;
    }

    if (rtos_init_mutex(&s_wl.wifi_mutex) != kNoErr) {
        BK_LOGE(TAG, "init wifi mutex failed\r\n");
        return BK_FAIL;
    }
    if (rtos_init_mutex(&s_wl.ble_mutex) != kNoErr) {
        rtos_deinit_mutex(&s_wl.wifi_mutex);
        BK_LOGE(TAG, "init ble mutex failed\r\n");
        return BK_FAIL;
    }

    memset(&s_wl.wifi_info, 0, sizeof(s_wl.wifi_info));
    s_wl.wifi_info.best_rssi = -127;

    memset(&s_wl.ble_info, 0, sizeof(s_wl.ble_info));
    s_wl.ble_info.best_rssi = -127;
    s_wl.ble_fsm = FT_BLE_IDLE;
    s_wl.ble_actv_idx = 0xFFU;
    s_wl.ble_actv_created = false;

    bk_err_t ev_ret = bk_event_register_cb(EVENT_MOD_WIFI, EVENT_WIFI_SCAN_DONE,
                                           ft_wifi_scan_done_cb, NULL);
    if (ev_ret == BK_OK || ev_ret == BK_ERR_EVENT_CB_EXIST) {
        s_wl.wifi_cb_registered = true;
    } else {
        BK_LOGW(TAG, "register Wi-Fi scan cb failed: %d\r\n", ev_ret);
    }

    ft_wireless_refresh_wifi_mac();
    ft_wireless_refresh_ble_mac();

    uint8_t tmp_mac[6] = {0};
    if (bk_bluetooth_get_address(tmp_mac) == BT_OK) {
        bk_ble_set_notice_cb(ft_ble_notice_cb);
    }

    s_wl.initialized = true;
    BK_LOGI(TAG, "wireless module initialized\r\n");
    return BK_OK;
}

bk_err_t ft_wifi_start_scan(void)
{
    if (!s_wl.initialized) {
        return BK_ERR_NOT_INIT;
    }

    if (!s_wl.wifi_cb_registered) {
        bk_err_t ev_ret = bk_event_register_cb(EVENT_MOD_WIFI, EVENT_WIFI_SCAN_DONE,
                                               ft_wifi_scan_done_cb, NULL);
        if (ev_ret == BK_OK || ev_ret == BK_ERR_EVENT_CB_EXIST) {
            s_wl.wifi_cb_registered = true;
        }
    }

    ft_wireless_refresh_wifi_mac();

    rtos_lock_mutex(&s_wl.wifi_mutex);
    if (s_wl.wifi_info.scanning) {
        rtos_unlock_mutex(&s_wl.wifi_mutex);
        return BK_ERR_BUSY;
    }
    s_wl.wifi_info.scanning = true;
    s_wl.wifi_info.done = false;
    s_wl.wifi_info.ap_count = 0;
    s_wl.wifi_info.top_count = 0;
    memset(s_wl.wifi_info.top_aps, 0, sizeof(s_wl.wifi_info.top_aps));
    s_wl.wifi_info.best_rssi = -127;
    s_wl.wifi_info.best_ssid[0] = '\0';
    s_wl.wifi_info.last_err = BK_OK;
    rtos_unlock_mutex(&s_wl.wifi_mutex);

    ft_manager_set_result(FT_ITEM_WIFI, FT_STATE_RUNNING, BK_OK, "Scanning Wi-Fi APs...");

    bk_err_t err = bk_wifi_scan_start(NULL);
    if (err != BK_OK) {
        BK_LOGE(TAG, "bk_wifi_scan_start failed: %d\r\n", err);
        rtos_lock_mutex(&s_wl.wifi_mutex);
        s_wl.wifi_info.scanning = false;
        s_wl.wifi_info.done = true;
        s_wl.wifi_info.last_err = err;
        rtos_unlock_mutex(&s_wl.wifi_mutex);

        ft_manager_set_result(FT_ITEM_WIFI, FT_STATE_FAIL, err, "Wi-Fi scan start failed: %d", err);
        ft_ui_notify_update(FT_ITEM_WIFI);
        return err;
    }

    ft_ui_notify_update(FT_ITEM_WIFI);
    return BK_OK;
}

bk_err_t ft_wifi_get_info(ft_wifi_info_t *info)
{
    if (!s_wl.initialized) {
        return BK_ERR_NOT_INIT;
    }
    if (info == NULL) {
        return BK_ERR_PARAM;
    }

    rtos_lock_mutex(&s_wl.wifi_mutex);
    *info = s_wl.wifi_info;
    rtos_unlock_mutex(&s_wl.wifi_mutex);

    return BK_OK;
}

bk_err_t ft_ble_start_scan(uint32_t duration_ms)
{
    if (!s_wl.initialized) {
        return BK_ERR_NOT_INIT;
    }

    uint8_t tmp_mac[6] = {0};
    if (bk_bluetooth_get_address(tmp_mac) != BT_OK) {
        bt_err_t bt_ret = bk_bluetooth_init();
        if (bt_ret != BT_OK) {
            BK_LOGE(TAG, "bk_bluetooth_init failed: %d\r\n", bt_ret);
            ft_manager_set_result(FT_ITEM_BLE, FT_STATE_FAIL, BK_FAIL, "BT init failed: %d", bt_ret);
            ft_ui_notify_update(FT_ITEM_BLE);
            return BK_FAIL;
        }
    }

    ft_wireless_refresh_ble_mac();

    if (duration_ms == 0) {
        duration_ms = FT_BLE_DEFAULT_SCAN_MS;
    } else if (duration_ms < FT_BLE_MIN_SCAN_MS) {
        duration_ms = FT_BLE_MIN_SCAN_MS;
    } else if (duration_ms > FT_BLE_MAX_SCAN_MS) {
        duration_ms = FT_BLE_MAX_SCAN_MS;
    }

    rtos_lock_mutex(&s_wl.ble_mutex);
    if (s_wl.ble_info.scanning) {
        rtos_unlock_mutex(&s_wl.ble_mutex);
        return BK_ERR_BUSY;
    }
    bool need_create = (!s_wl.ble_actv_created || s_wl.ble_actv_idx == 0xFFU);
    if (need_create) {
        uint8_t idx = bk_ble_get_idle_actv_idx_handle();
        if (idx == 0xFFU) {
            rtos_unlock_mutex(&s_wl.ble_mutex);
            ft_manager_set_result(FT_ITEM_BLE, FT_STATE_FAIL, BK_ERR_NO_MEM, "No idle BLE actv");
            ft_ui_notify_update(FT_ITEM_BLE);
            return BK_ERR_NO_MEM;
        }
        s_wl.ble_actv_idx = idx;
    }
    uint8_t actv_idx = s_wl.ble_actv_idx;
    s_wl.ble_info.scanning = true;
    s_wl.ble_info.done = false;
    s_wl.ble_info.dev_count = 0;
    s_wl.ble_info.best_rssi = -127;
    s_wl.ble_info.best_name[0] = '\0';
    memset(s_wl.ble_info.best_addr, 0, sizeof(s_wl.ble_info.best_addr));
    s_wl.ble_info.last_err = BK_OK;
    s_wl.ble_seen_cnt = 0;
    s_wl.ble_fsm = need_create ? FT_BLE_WAIT_CREATE : FT_BLE_WAIT_START;
    s_wl.ble_duration_10ms = duration_ms / 10U;
    uint32_t dur_10ms = s_wl.ble_duration_10ms;
    rtos_unlock_mutex(&s_wl.ble_mutex);

    bk_ble_set_notice_cb(ft_ble_notice_cb);

    ft_manager_set_result(FT_ITEM_BLE, FT_STATE_RUNNING, BK_OK,
                          "Scanning BLE (%ums)...", (unsigned int)duration_ms);

    if (s_wl.ble_timer_inited) {
        if (rtos_is_oneshot_timer_running(&s_wl.ble_timer)) {
            rtos_stop_oneshot_timer(&s_wl.ble_timer);
        }
        rtos_deinit_oneshot_timer(&s_wl.ble_timer);
        s_wl.ble_timer_inited = false;
    }
    if (rtos_init_oneshot_timer(&s_wl.ble_timer, duration_ms + FT_BLE_TIMER_MARGIN_MS,
                                ft_ble_timer_cb, NULL, NULL) == kNoErr) {
        s_wl.ble_timer_inited = true;
        rtos_start_oneshot_timer(&s_wl.ble_timer);
    }

    ble_err_t err = BK_OK;
    if (need_create) {
        ble_scan_param_t scan_param = {0};
        scan_param.own_addr_type = OWN_ADDR_TYPE_PUBLIC_ADDR;
        scan_param.scan_phy = 1; /* LE 1M PHY */
        scan_param.scan_intv = 0x64;
        scan_param.scan_wd = 0x32;
        scan_param.scan_type = ACTIVE_SCANNING;
        scan_param.scan_filter = BASIC_UNFILTER_SCAN_POLICY;
        err = bk_ble_create_scaning(actv_idx, &scan_param, ft_ble_cmd_cb);
        if (err != BK_OK) {
            BK_LOGE(TAG, "bk_ble_create_scaning failed: %d\r\n", err);
            ft_ble_finalize_scan((bk_err_t)err);
            return (bk_err_t)err;
        }
    } else {
        err = bk_ble_start_scaning_ex(actv_idx, 0, (uint16_t)dur_10ms, 0, ft_ble_cmd_cb);
        if (err != BK_OK) {
            BK_LOGE(TAG, "bk_ble_start_scaning_ex failed: %d\r\n", err);
            rtos_lock_mutex(&s_wl.ble_mutex);
            s_wl.ble_actv_created = false;
            rtos_unlock_mutex(&s_wl.ble_mutex);
            ft_ble_finalize_scan((bk_err_t)err);
            return (bk_err_t)err;
        }
    }

    ft_ui_notify_update(FT_ITEM_BLE);
    return BK_OK;
}

bk_err_t ft_ble_stop_scan(void)
{
    if (!s_wl.initialized) {
        return BK_ERR_NOT_INIT;
    }

    rtos_lock_mutex(&s_wl.ble_mutex);
    bool scanning = s_wl.ble_info.scanning;
    ft_ble_fsm_t fsm = s_wl.ble_fsm;
    uint8_t actv_idx = s_wl.ble_actv_idx;
    rtos_unlock_mutex(&s_wl.ble_mutex);

    if (!scanning) {
        return BK_OK;
    }

    if (fsm == FT_BLE_SCANNING && actv_idx != 0xFFU) {
        bk_ble_stop_scaning(actv_idx, ft_ble_cmd_cb);
    }
    ft_ble_finalize_scan(BK_OK);
    return BK_OK;
}

bk_err_t ft_ble_get_info(ft_ble_info_t *info)
{
    if (!s_wl.initialized) {
        return BK_ERR_NOT_INIT;
    }
    if (info == NULL) {
        return BK_ERR_PARAM;
    }

    rtos_lock_mutex(&s_wl.ble_mutex);
    *info = s_wl.ble_info;
    rtos_unlock_mutex(&s_wl.ble_mutex);

    return BK_OK;
}
