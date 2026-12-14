#include "ft_common.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <components/log.h>

#define TAG "ft_mgr"

#define FT_AUTO_THREAD_STACK_SIZE   6144
#define FT_AUTO_THREAD_PRIO         5

typedef struct {
    bool initialized;
    beken_mutex_t mutex;
    beken_thread_t auto_thread;
    volatile bool auto_running;
    volatile bool auto_stop_req;
    ft_item_result_t items[FT_ITEM_MAX];
    ft_state_change_cb_t cb;
    void *cb_user_data;
    ft_auto_check_executor_t auto_executor;
} ft_manager_ctx_t;

static ft_manager_ctx_t s_ft_mgr = {0};

static const char *const s_ft_item_names[FT_ITEM_MAX] = {
    [FT_ITEM_LCD_BL]   = "LCD_BL",
    [FT_ITEM_TOUCH]    = "TOUCH",
    [FT_ITEM_SDCARD]   = "SDCARD",
    [FT_ITEM_AUDIO]    = "AUDIO",
    [FT_ITEM_CAMERA]   = "CAMERA",
    [FT_ITEM_BATTERY]  = "BATTERY",
    [FT_ITEM_WIFI]     = "WIFI",
    [FT_ITEM_BLE]      = "BLE",
    [FT_ITEM_USB_INFO] = "USB_INFO",
};

static const char *const s_ft_state_names[] = {
    [FT_STATE_WAIT]    = "WAIT",
    [FT_STATE_RUNNING] = "RUN",
    [FT_STATE_PASS]    = "PASS",
    [FT_STATE_FAIL]    = "FAIL",
};

const char *ft_item_name(ft_item_t item)
{
    if (item < 0 || item >= FT_ITEM_MAX) {
        return "UNKNOWN";
    }
    return s_ft_item_names[item];
}

const char *ft_state_name(ft_state_t state)
{
    if (state < 0 || state > FT_STATE_FAIL) {
        return "UNKNOWN";
    }
    return s_ft_state_names[state];
}

static void ft_init_items_locked(void)
{
    for (int i = 0; i < FT_ITEM_MAX; i++) {
        memset(&s_ft_mgr.items[i], 0, sizeof(ft_item_result_t));
        s_ft_mgr.items[i].item = (ft_item_t)i;
        s_ft_mgr.items[i].state = FT_STATE_WAIT;
        s_ft_mgr.items[i].err_code = BK_OK;
        snprintf(s_ft_mgr.items[i].detail, FT_DETAIL_STR_MAX_LEN, "Not tested");
    }
}

bk_err_t ft_manager_init(void)
{
    if (s_ft_mgr.initialized) {
        return BK_OK;
    }

    bk_err_t err = rtos_init_mutex(&s_ft_mgr.mutex);
    if (err != kNoErr) {
        BK_LOGE(TAG, "init mutex failed: %d\r\n", err);
        return BK_FAIL;
    }

    rtos_lock_mutex(&s_ft_mgr.mutex);
    ft_init_items_locked();
    s_ft_mgr.auto_running = false;
    s_ft_mgr.auto_stop_req = false;
    s_ft_mgr.auto_thread = NULL;
    s_ft_mgr.initialized = true;
    rtos_unlock_mutex(&s_ft_mgr.mutex);

    BK_LOGI(TAG, "factory test manager initialized (%d items)\r\n", FT_ITEM_MAX);
    return BK_OK;
}

void ft_manager_deinit(void)
{
    if (!s_ft_mgr.initialized) {
        return;
    }

    ft_manager_stop_auto_check();

    rtos_lock_mutex(&s_ft_mgr.mutex);
    s_ft_mgr.initialized = false;
    s_ft_mgr.cb = NULL;
    s_ft_mgr.cb_user_data = NULL;
    s_ft_mgr.auto_executor = NULL;
    rtos_unlock_mutex(&s_ft_mgr.mutex);

    rtos_deinit_mutex(&s_ft_mgr.mutex);
}

bk_err_t ft_manager_set_result(ft_item_t item, ft_state_t state, int32_t err_code, const char *detail_fmt, ...)
{
    if (!s_ft_mgr.initialized) {
        return BK_ERR_NOT_INIT;
    }
    if (item < 0 || item >= FT_ITEM_MAX) {
        return BK_ERR_PARAM;
    }
    if (state < FT_STATE_WAIT || state > FT_STATE_FAIL) {
        return BK_ERR_PARAM;
    }

    char detail_buf[FT_DETAIL_STR_MAX_LEN];
    if (detail_fmt != NULL) {
        va_list args;
        va_start(args, detail_fmt);
        vsnprintf(detail_buf, sizeof(detail_buf), detail_fmt, args);
        va_end(args);
    } else {
        detail_buf[0] = '\0';
    }

    uint32_t now_ms = rtos_get_time();
    ft_item_result_t snapshot;
    ft_state_change_cb_t cb = NULL;
    void *cb_data = NULL;

    rtos_lock_mutex(&s_ft_mgr.mutex);
    ft_item_result_t *rec = &s_ft_mgr.items[item];
    if (state == FT_STATE_RUNNING) {
        rec->start_ms = now_ms;
        rec->duration_ms = 0;
    } else if (state == FT_STATE_WAIT) {
        rec->start_ms = 0;
        rec->duration_ms = 0;
    } else {
        if (rec->start_ms != 0 && now_ms >= rec->start_ms) {
            rec->duration_ms = now_ms - rec->start_ms;
        }
    }
    rec->state = state;
    rec->err_code = err_code;
    if (detail_fmt != NULL) {
        memcpy(rec->detail, detail_buf, sizeof(rec->detail));
        rec->detail[sizeof(rec->detail) - 1] = '\0';
    }
    snapshot = *rec;
    cb = s_ft_mgr.cb;
    cb_data = s_ft_mgr.cb_user_data;
    rtos_unlock_mutex(&s_ft_mgr.mutex);

    BK_LOGI(TAG, "[%s] -> %s (err=%d, %ums): %s\r\n",
            ft_item_name(item), ft_state_name(state), (int)err_code,
            (unsigned int)snapshot.duration_ms, snapshot.detail);

    if (cb != NULL) {
        cb(item, &snapshot, cb_data);
    }
    ft_ui_notify_update(item);

    return BK_OK;
}

bk_err_t ft_manager_get_result(ft_item_t item, ft_item_result_t *out_result)
{
    if (!s_ft_mgr.initialized) {
        return BK_ERR_NOT_INIT;
    }
    if (item < 0 || item >= FT_ITEM_MAX || out_result == NULL) {
        return BK_ERR_PARAM;
    }

    rtos_lock_mutex(&s_ft_mgr.mutex);
    *out_result = s_ft_mgr.items[item];
    rtos_unlock_mutex(&s_ft_mgr.mutex);

    return BK_OK;
}

bk_err_t ft_manager_reset_all(void)
{
    if (!s_ft_mgr.initialized) {
        return BK_ERR_NOT_INIT;
    }

    ft_state_change_cb_t cb = NULL;
    void *cb_data = NULL;
    ft_item_result_t snapshots[FT_ITEM_MAX];

    rtos_lock_mutex(&s_ft_mgr.mutex);
    ft_init_items_locked();
    memcpy(snapshots, s_ft_mgr.items, sizeof(snapshots));
    cb = s_ft_mgr.cb;
    cb_data = s_ft_mgr.cb_user_data;
    rtos_unlock_mutex(&s_ft_mgr.mutex);

    if (cb != NULL) {
        for (int i = 0; i < FT_ITEM_MAX; i++) {
            cb((ft_item_t)i, &snapshots[i], cb_data);
        }
    }
    ft_ui_notify_update(FT_ITEM_MAX);

    return BK_OK;
}

bk_err_t ft_manager_get_summary(ft_summary_t *out_summary)
{
    if (!s_ft_mgr.initialized) {
        return BK_ERR_NOT_INIT;
    }
    if (out_summary == NULL) {
        return BK_ERR_PARAM;
    }

    memset(out_summary, 0, sizeof(*out_summary));
    out_summary->total = FT_ITEM_MAX;

    rtos_lock_mutex(&s_ft_mgr.mutex);
    out_summary->auto_running = s_ft_mgr.auto_running;
    for (int i = 0; i < FT_ITEM_MAX; i++) {
        out_summary->items[i] = s_ft_mgr.items[i];
        switch (s_ft_mgr.items[i].state) {
        case FT_STATE_WAIT:
            out_summary->wait_cnt++;
            break;
        case FT_STATE_RUNNING:
            out_summary->running_cnt++;
            break;
        case FT_STATE_PASS:
            out_summary->pass_cnt++;
            break;
        case FT_STATE_FAIL:
            out_summary->fail_cnt++;
            break;
        default:
            break;
        }
    }
    rtos_unlock_mutex(&s_ft_mgr.mutex);

    return BK_OK;
}

bk_err_t ft_manager_register_callback(ft_state_change_cb_t cb, void *user_data)
{
    if (!s_ft_mgr.initialized) {
        return BK_ERR_NOT_INIT;
    }

    rtos_lock_mutex(&s_ft_mgr.mutex);
    s_ft_mgr.cb = cb;
    s_ft_mgr.cb_user_data = user_data;
    rtos_unlock_mutex(&s_ft_mgr.mutex);

    return BK_OK;
}

void ft_manager_set_auto_executor(ft_auto_check_executor_t executor)
{
    if (!s_ft_mgr.initialized) {
        s_ft_mgr.auto_executor = executor;
        return;
    }

    rtos_lock_mutex(&s_ft_mgr.mutex);
    s_ft_mgr.auto_executor = executor;
    rtos_unlock_mutex(&s_ft_mgr.mutex);
}

__attribute__((weak)) bk_err_t ft_auto_check_run(void)
{
    BK_LOGW(TAG, "ft_auto_check_run weak stub invoked (not implemented yet)\r\n");
    return BK_ERR_NOT_SUPPORT;
}

static void ft_auto_check_thread(beken_thread_arg_t arg)
{
    (void)arg;
    ft_auto_check_executor_t executor = NULL;

    rtos_lock_mutex(&s_ft_mgr.mutex);
    executor = s_ft_mgr.auto_executor;
    rtos_unlock_mutex(&s_ft_mgr.mutex);

    BK_LOGI(TAG, "auto check thread started\r\n");
    if (executor != NULL) {
        executor();
    } else {
        ft_auto_check_run();
    }

    rtos_lock_mutex(&s_ft_mgr.mutex);
    s_ft_mgr.auto_running = false;
    s_ft_mgr.auto_stop_req = false;
    s_ft_mgr.auto_thread = NULL;
    rtos_unlock_mutex(&s_ft_mgr.mutex);

    BK_LOGI(TAG, "auto check thread exited\r\n");
    rtos_delete_thread(NULL);
}

bk_err_t ft_manager_start_auto_check(void)
{
    if (!s_ft_mgr.initialized) {
        return BK_ERR_NOT_INIT;
    }

    rtos_lock_mutex(&s_ft_mgr.mutex);
    if (s_ft_mgr.auto_running) {
        rtos_unlock_mutex(&s_ft_mgr.mutex);
        return BK_ERR_BUSY;
    }
    s_ft_mgr.auto_running = true;
    s_ft_mgr.auto_stop_req = false;
    rtos_unlock_mutex(&s_ft_mgr.mutex);

    bk_err_t err = rtos_create_thread(&s_ft_mgr.auto_thread,
                                      FT_AUTO_THREAD_PRIO,
                                      "ft_auto",
                                      ft_auto_check_thread,
                                      FT_AUTO_THREAD_STACK_SIZE,
                                      NULL);
    if (err != kNoErr) {
        rtos_lock_mutex(&s_ft_mgr.mutex);
        s_ft_mgr.auto_running = false;
        s_ft_mgr.auto_thread = NULL;
        rtos_unlock_mutex(&s_ft_mgr.mutex);
        BK_LOGE(TAG, "create auto check thread failed: %d\r\n", err);
        return BK_FAIL;
    }

    return BK_OK;
}

bk_err_t ft_manager_stop_auto_check(void)
{
    if (!s_ft_mgr.initialized) {
        return BK_ERR_NOT_INIT;
    }

    rtos_lock_mutex(&s_ft_mgr.mutex);
    if (!s_ft_mgr.auto_running) {
        rtos_unlock_mutex(&s_ft_mgr.mutex);
        return BK_OK;
    }
    s_ft_mgr.auto_stop_req = true;
    rtos_unlock_mutex(&s_ft_mgr.mutex);

    uint32_t wait_ms = 0;
    while (s_ft_mgr.auto_running && wait_ms < 2000) {
        rtos_delay_milliseconds(20);
        wait_ms += 20;
    }

    return s_ft_mgr.auto_running ? BK_ERR_TIMEOUT : BK_OK;
}

bool ft_manager_is_auto_running(void)
{
    if (!s_ft_mgr.initialized) {
        return false;
    }

    rtos_lock_mutex(&s_ft_mgr.mutex);
    bool running = s_ft_mgr.auto_running;
    rtos_unlock_mutex(&s_ft_mgr.mutex);
    return running;
}
