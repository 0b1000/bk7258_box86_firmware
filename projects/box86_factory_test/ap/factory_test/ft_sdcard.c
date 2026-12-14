#include "ft_common.h"
#include <string.h>
#include <components/log.h>
#include <os/os.h>
#include <os/mem.h>
#include <driver/gpio.h>
#include "gpio_driver.h"
#include "ff.h"
#include "diskio.h"

#define TAG "ft_sd"

#define FT_SD_CD_GPIO           GPIO_6
#define FT_SD_DRIVE_STR         "1:"
#define FT_SD_TEST_FILE_PATH    "1:/ft_sd_test.bin"
#define FT_SD_CHUNK_SIZE        4096U
#define FT_SD_TEST_CHUNKS       16U     /* 64 KB total test payload */
#define FT_SD_TEST_TOTAL_BYTES  (FT_SD_CHUNK_SIZE * FT_SD_TEST_CHUNKS)

typedef struct {
    bool initialized;
    beken_mutex_t mutex;
    ft_sdcard_info_t info;
} ft_sdcard_ctx_t;

static ft_sdcard_ctx_t s_sd = {0};

static void ft_sdcard_config_cd_gpio(void)
{
    gpio_dev_unmap(FT_SD_CD_GPIO);
    BK_LOG_ON_ERR(bk_gpio_disable_output(FT_SD_CD_GPIO));
    BK_LOG_ON_ERR(bk_gpio_enable_input(FT_SD_CD_GPIO));
    BK_LOG_ON_ERR(bk_gpio_enable_pull(FT_SD_CD_GPIO));
    BK_LOG_ON_ERR(bk_gpio_pull_up(FT_SD_CD_GPIO));
}

static void ft_sdcard_fill_pattern(uint8_t *buf, uint32_t len, uint32_t chunk_idx)
{
    uint32_t seed = 0x5A3C0000U ^ (chunk_idx * 0x01010101U);
    for (uint32_t i = 0; i < len; i++) {
        buf[i] = (uint8_t)((seed + i * 17U) ^ (i >> 3));
    }
}

static uint32_t ft_calc_kbps(uint32_t bytes, uint32_t elapsed_ms)
{
    if (elapsed_ms == 0U) {
        elapsed_ms = 1U;
    }
    return (uint32_t)(((uint64_t)bytes * 1000ULL) / ((uint64_t)elapsed_ms * 1024ULL));
}

bk_err_t ft_sdcard_init(void)
{
    if (s_sd.initialized) {
        return BK_OK;
    }

    if (rtos_init_mutex(&s_sd.mutex) != kNoErr) {
        BK_LOGE(TAG, "init mutex failed\r\n");
        return BK_FAIL;
    }

    ft_sdcard_config_cd_gpio();

    rtos_lock_mutex(&s_sd.mutex);
    memset(&s_sd.info, 0, sizeof(s_sd.info));
    s_sd.info.card_inserted = (bk_gpio_get_input(FT_SD_CD_GPIO) == 0);
    s_sd.info.last_err = BK_OK;
    s_sd.initialized = true;
    rtos_unlock_mutex(&s_sd.mutex);

    BK_LOGI(TAG, "sdcard init ok (inserted=%d)\r\n", s_sd.info.card_inserted);
    return BK_OK;
}

bool ft_sdcard_is_inserted(void)
{
    if (!s_sd.initialized) {
        ft_sdcard_config_cd_gpio();
        return (bk_gpio_get_input(FT_SD_CD_GPIO) == 0);
    }

    bool inserted = (bk_gpio_get_input(FT_SD_CD_GPIO) == 0);
    rtos_lock_mutex(&s_sd.mutex);
    s_sd.info.card_inserted = inserted;
    rtos_unlock_mutex(&s_sd.mutex);

    return inserted;
}

bk_err_t ft_sdcard_get_info(ft_sdcard_info_t *info)
{
    if (!s_sd.initialized) {
        return BK_ERR_NOT_INIT;
    }
    if (info == NULL) {
        return BK_ERR_PARAM;
    }

    bool inserted = (bk_gpio_get_input(FT_SD_CD_GPIO) == 0);
    rtos_lock_mutex(&s_sd.mutex);
    s_sd.info.card_inserted = inserted;
    *info = s_sd.info;
    rtos_unlock_mutex(&s_sd.mutex);

    return BK_OK;
}

bk_err_t ft_sdcard_run_test(void)
{
    if (!s_sd.initialized) {
        return BK_ERR_NOT_INIT;
    }

    ft_manager_set_result(FT_ITEM_SDCARD, FT_STATE_RUNNING, BK_OK, "Checking SD card...");

    bool inserted = ft_sdcard_is_inserted();
    if (!inserted) {
        rtos_lock_mutex(&s_sd.mutex);
        s_sd.info.card_inserted = false;
        s_sd.info.mounted = false;
        s_sd.info.rw_verified = false;
        s_sd.info.capacity_mb = 0;
        s_sd.info.free_mb = 0;
        s_sd.info.write_kbps = 0;
        s_sd.info.read_kbps = 0;
        s_sd.info.last_err = BK_ERR_NOT_FOUND;
        rtos_unlock_mutex(&s_sd.mutex);

        ft_manager_set_result(FT_ITEM_SDCARD, FT_STATE_FAIL, BK_ERR_NOT_FOUND,
                              "No SD card (SD_CD GPIO_6 high)");
        return BK_ERR_NOT_FOUND;
    }

    FATFS *fs = (FATFS *)os_malloc(sizeof(FATFS));
    FIL *fp = (FIL *)os_malloc(sizeof(FIL));
    uint8_t *tx_buf = (uint8_t *)os_malloc(FT_SD_CHUNK_SIZE);
    uint8_t *rx_buf = (uint8_t *)os_malloc(FT_SD_CHUNK_SIZE);
    if (fs == NULL || fp == NULL || tx_buf == NULL || rx_buf == NULL) {
        if (fs != NULL) os_free(fs);
        if (fp != NULL) os_free(fp);
        if (tx_buf != NULL) os_free(tx_buf);
        if (rx_buf != NULL) os_free(rx_buf);
        rtos_lock_mutex(&s_sd.mutex);
        s_sd.info.last_err = BK_ERR_NO_MEM;
        rtos_unlock_mutex(&s_sd.mutex);
        ft_manager_set_result(FT_ITEM_SDCARD, FT_STATE_FAIL, BK_ERR_NO_MEM,
                              "Out of memory for SD test");
        return BK_ERR_NO_MEM;
    }
    memset(fs, 0, sizeof(FATFS));
    memset(fp, 0, sizeof(FIL));

    bool file_open = false;
    bool file_created = false;
    bool mounted = false;
    FRESULT fr = FR_OK;
    bk_err_t ret = BK_FAIL;
    uint32_t cap_mb = 0;
    uint32_t free_mb = 0;
    uint32_t write_kbps = 0;
    uint32_t read_kbps = 0;
    bool verified = false;
    char err_msg[FT_DETAIL_STR_MAX_LEN] = {0};

    fr = f_mount(fs, FT_SD_DRIVE_STR, 1);
    if (fr != FR_OK) {
        snprintf(err_msg, sizeof(err_msg), "f_mount failed (fr=%d)", (int)fr);
        goto cleanup;
    }
    mounted = true;

    DWORD free_clust = 0;
    FATFS *pfs = NULL;
    fr = f_getfree(FT_SD_DRIVE_STR, &free_clust, &pfs);
    if (fr != FR_OK || pfs == NULL || pfs->n_fatent < 2U) {
        snprintf(err_msg, sizeof(err_msg), "f_getfree failed (fr=%d)", (int)fr);
        goto cleanup;
    }

#if FF_MAX_SS != FF_MIN_SS
    uint64_t ssize = (uint64_t)pfs->ssize;
#else
    uint64_t ssize = (uint64_t)FF_MIN_SS;
#endif
    uint64_t cluster_bytes = (uint64_t)pfs->csize * ssize;
    uint64_t total_bytes = (uint64_t)(pfs->n_fatent - 2U) * cluster_bytes;
    uint64_t free_bytes = (uint64_t)free_clust * cluster_bytes;
    cap_mb = (uint32_t)(total_bytes / (1024ULL * 1024ULL));
    free_mb = (uint32_t)(free_bytes / (1024ULL * 1024ULL));

    fr = f_open(fp, FT_SD_TEST_FILE_PATH, FA_CREATE_ALWAYS | FA_WRITE);
    if (fr != FR_OK) {
        snprintf(err_msg, sizeof(err_msg), "f_open(write) failed (fr=%d)", (int)fr);
        goto cleanup;
    }
    file_open = true;
    file_created = true;

    uint32_t t0 = rtos_get_time();
    for (uint32_t i = 0; i < FT_SD_TEST_CHUNKS; i++) {
        UINT bw = 0;
        ft_sdcard_fill_pattern(tx_buf, FT_SD_CHUNK_SIZE, i);
        fr = f_write(fp, tx_buf, FT_SD_CHUNK_SIZE, &bw);
        if (fr != FR_OK || bw != FT_SD_CHUNK_SIZE) {
            snprintf(err_msg, sizeof(err_msg), "f_write failed (fr=%d, bw=%u)", (int)fr, (unsigned int)bw);
            goto cleanup;
        }
    }
    fr = f_sync(fp);
    if (fr != FR_OK) {
        snprintf(err_msg, sizeof(err_msg), "f_sync failed (fr=%d)", (int)fr);
        goto cleanup;
    }
    uint32_t write_ms = rtos_get_time() - t0;
    write_kbps = ft_calc_kbps(FT_SD_TEST_TOTAL_BYTES, write_ms);

    f_close(fp);
    file_open = false;

    fr = f_open(fp, FT_SD_TEST_FILE_PATH, FA_OPEN_EXISTING | FA_READ);
    if (fr != FR_OK) {
        snprintf(err_msg, sizeof(err_msg), "f_open(read) failed (fr=%d)", (int)fr);
        goto cleanup;
    }
    file_open = true;

    t0 = rtos_get_time();
    for (uint32_t i = 0; i < FT_SD_TEST_CHUNKS; i++) {
        UINT br = 0;
        ft_sdcard_fill_pattern(tx_buf, FT_SD_CHUNK_SIZE, i);
        fr = f_read(fp, rx_buf, FT_SD_CHUNK_SIZE, &br);
        if (fr != FR_OK || br != FT_SD_CHUNK_SIZE) {
            snprintf(err_msg, sizeof(err_msg), "f_read failed (fr=%d, br=%u)", (int)fr, (unsigned int)br);
            goto cleanup;
        }
        if (memcmp(tx_buf, rx_buf, FT_SD_CHUNK_SIZE) != 0) {
            fr = FR_DISK_ERR;
            snprintf(err_msg, sizeof(err_msg), "Verify mismatch at chunk %u", (unsigned int)i);
            goto cleanup;
        }
    }
    uint32_t read_ms = rtos_get_time() - t0;
    read_kbps = ft_calc_kbps(FT_SD_TEST_TOTAL_BYTES, read_ms);

    f_close(fp);
    file_open = false;

    fr = f_unlink(FT_SD_TEST_FILE_PATH);
    file_created = false;
    if (fr != FR_OK) {
        BK_LOGW(TAG, "f_unlink warning: fr=%d\r\n", (int)fr);
    }

    verified = true;
    ret = BK_OK;

cleanup:
    if (file_open) {
        f_close(fp);
    }
    if (file_created) {
        f_unlink(FT_SD_TEST_FILE_PATH);
    }
    if (mounted) {
        /* Use opt=0 with Beken FatFs f_unmount() to avoid NULL pointer deref in f_mount(NULL, ..., 1). */
        f_unmount(DISK_NUMBER_SDIO_SD, FT_SD_DRIVE_STR, 0);
    }

    os_free(rx_buf);
    os_free(tx_buf);
    os_free(fp);
    os_free(fs);

    rtos_lock_mutex(&s_sd.mutex);
    s_sd.info.card_inserted = inserted;
    s_sd.info.mounted = false;
    s_sd.info.capacity_mb = cap_mb;
    s_sd.info.free_mb = free_mb;
    s_sd.info.rw_verified = verified;
    s_sd.info.write_kbps = write_kbps;
    s_sd.info.read_kbps = read_kbps;
    s_sd.info.last_err = (ret == BK_OK) ? BK_OK : (int32_t)fr;
    rtos_unlock_mutex(&s_sd.mutex);

    if (ret == BK_OK) {
        ft_manager_set_result(FT_ITEM_SDCARD, FT_STATE_PASS, BK_OK,
                              "%uMB (free %uMB) W:%u R:%u KB/s",
                              (unsigned int)cap_mb, (unsigned int)free_mb,
                              (unsigned int)write_kbps, (unsigned int)read_kbps);
    } else {
        ft_manager_set_result(FT_ITEM_SDCARD, FT_STATE_FAIL, (int32_t)fr, "%s", err_msg);
    }

    return ret;
}
