#include "ft_common.h"
#include <string.h>
#include <components/log.h>
#include <os/os.h>
#include <driver/adc.h>
#include <driver/gpio.h>
#include "gpio_driver.h"

#define TAG "ft_pwr"

#define FT_PWR_ADC_CHAN         ADC_14      /* GPIO_12, mapped on CP side */
#define FT_PWR_STBY_GPIO        GPIO_54     /* TP4057 STDBY#, active low */
#define FT_PWR_CHRG_GPIO        GPIO_55     /* TP4057 CHRG#, active low */
#define FT_PWR_SAMPLE_COUNT     8U
#define FT_PWR_ADC_TIMEOUT_MS   1000U
#define FT_PWR_VBAT_MIN_MV      2000U
#define FT_PWR_VBAT_MAX_MV      5000U

typedef struct {
    bool initialized;
    beken_mutex_t mutex;
    ft_power_info_t info;
} ft_power_ctx_t;

static ft_power_ctx_t s_pwr = {0};

static void ft_power_config_chg_gpios(void)
{
    const gpio_id_t pins[2] = { FT_PWR_STBY_GPIO, FT_PWR_CHRG_GPIO };
    for (size_t i = 0; i < 2; i++) {
        gpio_dev_unmap(pins[i]);
        BK_LOG_ON_ERR(bk_gpio_disable_output(pins[i]));
        BK_LOG_ON_ERR(bk_gpio_enable_input(pins[i]));
        BK_LOG_ON_ERR(bk_gpio_enable_pull(pins[i]));
        BK_LOG_ON_ERR(bk_gpio_pull_up(pins[i]));
    }
}

static const char *ft_power_decode_chg_status(uint8_t stby_lvl, uint8_t chrg_lvl)
{
    if (chrg_lvl == 0U && stby_lvl == 1U) {
        return "Charging";
    }
    if (chrg_lvl == 1U && stby_lvl == 0U) {
        return "Charge Full";
    }
    if (chrg_lvl == 1U && stby_lvl == 1U) {
        return "Battery Only";
    }
    return "Fault";
}

bk_err_t ft_power_init(void)
{
    if (s_pwr.initialized) {
        return BK_OK;
    }

    if (rtos_init_mutex(&s_pwr.mutex) != kNoErr) {
        BK_LOGE(TAG, "init mutex failed\r\n");
        return BK_FAIL;
    }

    ft_power_config_chg_gpios();

    rtos_lock_mutex(&s_pwr.mutex);
    memset(&s_pwr.info, 0, sizeof(s_pwr.info));
    s_pwr.info.stby_level = bk_gpio_get_input(FT_PWR_STBY_GPIO) ? 1U : 0U;
    s_pwr.info.chrg_level = bk_gpio_get_input(FT_PWR_CHRG_GPIO) ? 1U : 0U;
    snprintf(s_pwr.info.chg_status, sizeof(s_pwr.info.chg_status), "%s",
             ft_power_decode_chg_status(s_pwr.info.stby_level, s_pwr.info.chrg_level));
    s_pwr.info.valid = false;
    s_pwr.info.last_err = BK_OK;
    s_pwr.initialized = true;
    rtos_unlock_mutex(&s_pwr.mutex);

    BK_LOGI(TAG, "power init ok (STBY=%u CHRG=%u -> %s)\r\n",
            s_pwr.info.stby_level, s_pwr.info.chrg_level, s_pwr.info.chg_status);
    return BK_OK;
}

bk_err_t ft_power_sample(ft_power_info_t *out_info)
{
    if (!s_pwr.initialized) {
        return BK_ERR_NOT_INIT;
    }

    uint8_t stby_lvl = bk_gpio_get_input(FT_PWR_STBY_GPIO) ? 1U : 0U;
    uint8_t chrg_lvl = bk_gpio_get_input(FT_PWR_CHRG_GPIO) ? 1U : 0U;
    const char *status_str = ft_power_decode_chg_status(stby_lvl, chrg_lvl);

    bool acquired = false;
    bool chan_inited = false;
    bool started = false;
    bk_err_t ret = BK_OK;
    uint32_t raw_sum = 0;
    uint32_t valid_cnt = 0;
    uint16_t avg_raw = 0;
    uint32_t pin_mv = 0;
    uint32_t vbat_mv = 0;

    ret = bk_adc_acquire();
    if (ret != BK_OK) {
        BK_LOGE(TAG, "bk_adc_acquire failed: %d\r\n", ret);
        goto cleanup;
    }
    acquired = true;

    ret = bk_adc_init(FT_PWR_ADC_CHAN);
    if (ret != BK_OK) {
        BK_LOGE(TAG, "bk_adc_init(ADC_%d) failed: %d\r\n", FT_PWR_ADC_CHAN, ret);
        goto cleanup;
    }
    chan_inited = true;

    adc_config_t adc_cfg;
    memset(&adc_cfg, 0, sizeof(adc_cfg));
    adc_cfg.chan = FT_PWR_ADC_CHAN;
    adc_cfg.adc_mode = ADC_CONTINUOUS_MODE;
    adc_cfg.src_clk = ADC_SCLK_XTAL_26M;
    adc_cfg.clk = 0x30A0C5U;
    adc_cfg.saturate_mode = ADC_SATURATE_MODE_3;
    adc_cfg.steady_ctrl = 7U;
    adc_cfg.adc_filter = 0U;
    adc_cfg.sample_rate = 0U;
    adc_cfg.is_open = 0U;
    adc_cfg.vol_div = ADC_VOL_DIV_NONE;

    ret = bk_adc_set_config(&adc_cfg);
    if (ret != BK_OK) {
        BK_LOGE(TAG, "bk_adc_set_config failed: %d\r\n", ret);
        goto cleanup;
    }

    ret = bk_adc_enable_bypass_clalibration();
    if (ret != BK_OK) {
        BK_LOGW(TAG, "bk_adc_enable_bypass_clalibration failed: %d\r\n", ret);
    }

    ret = bk_adc_start();
    if (ret != BK_OK) {
        BK_LOGE(TAG, "bk_adc_start failed: %d\r\n", ret);
        goto cleanup;
    }
    started = true;

    for (uint32_t i = 0; i < FT_PWR_SAMPLE_COUNT; i++) {
        uint16_t sample = 0;
        bk_err_t rd_ret = bk_adc_read(&sample, FT_PWR_ADC_TIMEOUT_MS);
        if (rd_ret == BK_OK) {
            raw_sum += sample;
            valid_cnt++;
        } else {
            BK_LOGW(TAG, "bk_adc_read[%u] failed: %d\r\n", (unsigned int)i, rd_ret);
            ret = rd_ret;
            break;
        }
    }

    if (valid_cnt == 0U) {
        if (ret == BK_OK) {
            ret = BK_FAIL;
        }
        goto cleanup;
    }

    avg_raw = (uint16_t)(raw_sum / valid_cnt);
    /* bk_adc_data_calculate() returns calibrated pin voltage in mV across IPC. */
    pin_mv = (uint32_t)bk_adc_data_calculate(avg_raw, FT_PWR_ADC_CHAN);
    /* External hardware uses a 1:1 resistor divider on GPIO_12 (ADC_14). */
    vbat_mv = pin_mv * 2U;
    ret = BK_OK;

cleanup:
    if (started) {
        BK_LOG_ON_ERR(bk_adc_stop());
    }
    if (chan_inited) {
        /* Do NOT call bk_adc_chan_deinit_gpio(ADC_14), which would break CP GPIO_12 mux. */
        BK_LOG_ON_ERR(bk_adc_deinit(FT_PWR_ADC_CHAN));
    }
    if (acquired) {
        BK_LOG_ON_ERR(bk_adc_release());
    }

    rtos_lock_mutex(&s_pwr.mutex);
    s_pwr.info.stby_level = stby_lvl;
    s_pwr.info.chrg_level = chrg_lvl;
    snprintf(s_pwr.info.chg_status, sizeof(s_pwr.info.chg_status), "%s", status_str);
    s_pwr.info.last_err = ret;
    if (ret == BK_OK) {
        s_pwr.info.adc_raw = avg_raw;
        s_pwr.info.adc_pin_mv = pin_mv;
        s_pwr.info.vbat_mv = vbat_mv;
        s_pwr.info.valid = true;
    } else {
        s_pwr.info.valid = false;
    }
    if (out_info != NULL) {
        *out_info = s_pwr.info;
    }
    rtos_unlock_mutex(&s_pwr.mutex);

    return ret;
}

bk_err_t ft_power_get_info(ft_power_info_t *info)
{
    if (!s_pwr.initialized) {
        return BK_ERR_NOT_INIT;
    }
    if (info == NULL) {
        return BK_ERR_PARAM;
    }

    rtos_lock_mutex(&s_pwr.mutex);
    s_pwr.info.stby_level = bk_gpio_get_input(FT_PWR_STBY_GPIO) ? 1U : 0U;
    s_pwr.info.chrg_level = bk_gpio_get_input(FT_PWR_CHRG_GPIO) ? 1U : 0U;
    snprintf(s_pwr.info.chg_status, sizeof(s_pwr.info.chg_status), "%s",
             ft_power_decode_chg_status(s_pwr.info.stby_level, s_pwr.info.chrg_level));
    *info = s_pwr.info;
    rtos_unlock_mutex(&s_pwr.mutex);

    return BK_OK;
}

bk_err_t ft_power_run_test(void)
{
    if (!s_pwr.initialized) {
        return BK_ERR_NOT_INIT;
    }

    ft_manager_set_result(FT_ITEM_BATTERY, FT_STATE_RUNNING, BK_OK, "Sampling VBAT & charger...");

    ft_power_info_t info = {0};
    bk_err_t ret = ft_power_sample(&info);
    if (ret != BK_OK || !info.valid) {
        ft_manager_set_result(FT_ITEM_BATTERY, FT_STATE_FAIL, ret,
                              "ADC_14 sample failed (%d)", ret);
        return (ret != BK_OK) ? ret : BK_FAIL;
    }

    if (strcmp(info.chg_status, "Fault") == 0) {
        ft_manager_set_result(FT_ITEM_BATTERY, FT_STATE_FAIL, BK_FAIL,
                              "Charger fault (STBY=0,CHRG=0) VBAT=%umV",
                              (unsigned int)info.vbat_mv);
        return BK_FAIL;
    }

    if (info.vbat_mv < FT_PWR_VBAT_MIN_MV || info.vbat_mv > FT_PWR_VBAT_MAX_MV) {
        ft_manager_set_result(FT_ITEM_BATTERY, FT_STATE_FAIL, BK_ERR_PARAM,
                              "VBAT=%umV out of range (%s)",
                              (unsigned int)info.vbat_mv, info.chg_status);
        return BK_ERR_PARAM;
    }

    ft_manager_set_result(FT_ITEM_BATTERY, FT_STATE_PASS, BK_OK,
                          "VBAT=%umV (pin=%umV), %s",
                          (unsigned int)info.vbat_mv,
                          (unsigned int)info.adc_pin_mv,
                          info.chg_status);
    return BK_OK;
}
