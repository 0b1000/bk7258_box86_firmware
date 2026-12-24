#include <string.h>
#include <common/bk_include.h>
#include <os/os.h>
#include <driver/gpio.h>
#include "gpio_driver.h"
#include "lcd_backlight.h"

#if CONFIG_PWM
#include <driver/pwm.h>
#endif

#define TAG "lcd_bl"

#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)
#define LOGD(...) BK_LOGD(TAG, ##__VA_ARGS__)

#define BK_LCD_BL_PWM_CLK_HZ            (CONFIG_XTAL_FREQ)
#define BK_LCD_BL_PWM_MAX_CHAN          (SOC_PWM_UNIT_NUM * SOC_PWM_CHAN_NUM_PER_UNIT)
#define BK_LCD_BL_MIN_PERIOD_CYCLES     (100U)
#define BK_LCD_BL_PWM_PRESCALER         (0U)

typedef struct {
	bool initialized;
	bool is_on;
	bool pwm_running;
	bk_lcd_backlight_mode_t mode;
	gpio_id_t gpio;
	pwm_chan_t pwm_chan;
	uint32_t pwm_freq_hz;
	uint32_t period_cycle;
	uint8_t brightness;
	uint8_t last_nonzero_brightness;
	bool active_high;
} bk_lcd_backlight_ctx_t;

static bk_lcd_backlight_ctx_t s_bl = {0};

static void lcd_bl_drive_gpio(gpio_id_t gpio, bool active, bool active_high)
{
	bool output_high = active ? active_high : !active_high;

	gpio_dev_unmap(gpio);
	BK_LOG_ON_ERR(bk_gpio_enable_output(gpio));
	if (output_high) {
		BK_LOG_ON_ERR(bk_gpio_pull_up(gpio));
		bk_gpio_set_output_high(gpio);
	} else {
		BK_LOG_ON_ERR(bk_gpio_pull_down(gpio));
		bk_gpio_set_output_low(gpio);
	}
}

#if CONFIG_PWM
static bk_err_t lcd_bl_stop_pwm(void)
{
	bk_err_t ret = BK_OK;

	if (s_bl.pwm_running) {
		ret = bk_pwm_stop(s_bl.pwm_chan);
		if (ret != BK_OK) {
			LOGW("bk_pwm_stop(%u) failed: -0x%x\n", s_bl.pwm_chan, -ret);
		}
		bk_err_t deinit_ret = bk_pwm_deinit(s_bl.pwm_chan);
		if (deinit_ret != BK_OK) {
			LOGW("bk_pwm_deinit(%u) failed: -0x%x\n", s_bl.pwm_chan, -deinit_ret);
			if (ret == BK_OK) {
				ret = deinit_ret;
			}
		}
		s_bl.pwm_running = false;
	}

	/* Force GPIO to a defined inactive level after stopping PWM to avoid
	 * pwm_driver's internal pull-up floating the backlight pin. */
	lcd_bl_drive_gpio(s_bl.gpio, false, s_bl.active_high);

	return ret;
}

static uint32_t lcd_bl_calc_duty_cycle(uint8_t brightness)
{
	uint8_t effective_pct = s_bl.active_high ? brightness : (uint8_t)(BK_LCD_BL_BRIGHTNESS_MAX - brightness);

	if (effective_pct == 0U) {
		return 0U;
	}
	if (effective_pct >= BK_LCD_BL_BRIGHTNESS_MAX) {
		return s_bl.period_cycle;
	}

	uint32_t duty = (uint32_t)(((uint64_t)s_bl.period_cycle * effective_pct + 50U) / BK_LCD_BL_BRIGHTNESS_MAX);
	if (duty == 0U) {
		duty = 1U;
	}
	if (duty >= s_bl.period_cycle) {
		duty = s_bl.period_cycle - 1U;
	}
	/* pwm_driver_v1px clamps (period_cycle - duty_cycle) == 1 to 2 */
	if ((s_bl.period_cycle - duty) == 1U && s_bl.period_cycle > 2U) {
		duty = s_bl.period_cycle - 2U;
	}

	return duty;
}

static bk_err_t lcd_bl_apply_pwm(uint8_t brightness)
{
	uint32_t duty_cycle = lcd_bl_calc_duty_cycle(brightness);

	if (!s_bl.pwm_running) {
		pwm_init_config_t pwm_cfg = {
			.period_cycle = s_bl.period_cycle,
			.duty_cycle = duty_cycle,
			.duty2_cycle = 0,
			.duty3_cycle = 0,
			.psc = BK_LCD_BL_PWM_PRESCALER,
		};
		BK_RETURN_ON_ERR(bk_pwm_init(s_bl.pwm_chan, &pwm_cfg));

		bk_err_t ret = bk_pwm_start(s_bl.pwm_chan);
		if (ret != BK_OK) {
			BK_LOG_ON_ERR(bk_pwm_deinit(s_bl.pwm_chan));
			lcd_bl_drive_gpio(s_bl.gpio, false, s_bl.active_high);
			return ret;
		}
		s_bl.pwm_running = true;
		return BK_OK;
	}

	pwm_period_duty_config_t duty_cfg = {
		.period_cycle = s_bl.period_cycle,
		.duty_cycle = duty_cycle,
		.duty2_cycle = 0,
		.duty3_cycle = 0,
		.psc = BK_LCD_BL_PWM_PRESCALER,
	};
	return bk_pwm_set_period_duty(s_bl.pwm_chan, &duty_cfg);
}

static bk_err_t lcd_bl_validate_pwm_params(pwm_chan_t pwm_chan, uint32_t pwm_freq_hz, uint32_t *out_period)
{
	if (pwm_chan >= BK_LCD_BL_PWM_MAX_CHAN) {
		LOGE("invalid pwm chan: %u\n", pwm_chan);
		return BK_ERR_PWM_CHAN_ID;
	}
	if (pwm_freq_hz == 0U || pwm_freq_hz > (BK_LCD_BL_PWM_CLK_HZ / BK_LCD_BL_MIN_PERIOD_CYCLES)) {
		LOGE("invalid pwm freq: %u Hz (clk=%u Hz)\n", pwm_freq_hz, BK_LCD_BL_PWM_CLK_HZ);
		return BK_ERR_PARAM;
	}

	uint32_t period_cycle = BK_LCD_BL_PWM_CLK_HZ / pwm_freq_hz;
	if (period_cycle < BK_LCD_BL_MIN_PERIOD_CYCLES) {
		LOGE("period_cycle too small: %u\n", period_cycle);
		return BK_ERR_PARAM;
	}

	if (out_period) {
		*out_period = period_cycle;
	}
	return BK_OK;
}
#else
static bk_err_t lcd_bl_stop_pwm(void)
{
	s_bl.pwm_running = false;
	lcd_bl_drive_gpio(s_bl.gpio, false, s_bl.active_high);
	return BK_OK;
}

static bk_err_t lcd_bl_apply_pwm(uint8_t brightness)
{
	(void)brightness;
	return BK_ERR_NOT_SUPPORT;
}

static bk_err_t lcd_bl_validate_pwm_params(pwm_chan_t pwm_chan, uint32_t pwm_freq_hz, uint32_t *out_period)
{
	(void)pwm_chan;
	(void)pwm_freq_hz;
	(void)out_period;
	LOGE("PWM mode requires CONFIG_PWM enabled\n");
	return BK_ERR_NOT_SUPPORT;
}
#endif /* CONFIG_PWM */

bk_err_t bk_lcd_backlight_init(const bk_lcd_backlight_config_t *config)
{
	BK_RETURN_ON_NULL(config);

	if (s_bl.initialized) {
		LOGW("backlight already initialized\n");
		return BK_OK;
	}

	if (config->mode != BK_LCD_BL_MODE_PWM && config->mode != BK_LCD_BL_MODE_GPIO) {
		LOGE("invalid mode: %d\n", config->mode);
		return BK_ERR_PARAM;
	}
	if (config->gpio >= SOC_GPIO_NUM) {
		LOGE("invalid gpio: %d\n", config->gpio);
		return BK_ERR_PARAM;
	}
	if (config->default_brightness > BK_LCD_BL_BRIGHTNESS_MAX) {
		LOGE("invalid default brightness: %u\n", config->default_brightness);
		return BK_ERR_PARAM;
	}

	uint32_t period_cycle = 0;
	if (config->mode == BK_LCD_BL_MODE_PWM) {
		BK_RETURN_ON_ERR(lcd_bl_validate_pwm_params(config->pwm_chan, config->pwm_freq_hz, &period_cycle));
#if CONFIG_PWM
		BK_RETURN_ON_ERR(bk_pwm_driver_init());
#endif
	} else if (config->pwm_chan < BK_LCD_BL_PWM_MAX_CHAN) {
		/* Allow optional runtime switch from GPIO to PWM if valid PWM params were supplied */
		uint32_t freq = (config->pwm_freq_hz > 0U) ? config->pwm_freq_hz : BK_LCD_BL_DEFAULT_PWM_FREQ_HZ;
		if (lcd_bl_validate_pwm_params(config->pwm_chan, freq, &period_cycle) != BK_OK) {
			period_cycle = 0;
		}
	}

	memset(&s_bl, 0, sizeof(s_bl));
	s_bl.mode = config->mode;
	s_bl.gpio = config->gpio;
	s_bl.pwm_chan = config->pwm_chan;
	s_bl.pwm_freq_hz = (config->pwm_freq_hz > 0U) ? config->pwm_freq_hz : BK_LCD_BL_DEFAULT_PWM_FREQ_HZ;
	s_bl.period_cycle = period_cycle;
	s_bl.active_high = config->active_high;
	s_bl.brightness = BK_LCD_BL_BRIGHTNESS_MIN;
	s_bl.last_nonzero_brightness = (config->default_brightness > 0U)
									   ? config->default_brightness
									   : BK_LCD_BL_DEFAULT_BRIGHTNESS;
	s_bl.is_on = false;
	s_bl.pwm_running = false;

	lcd_bl_drive_gpio(s_bl.gpio, false, s_bl.active_high);
	s_bl.initialized = true;

	LOGI("init ok: mode=%s gpio=%d pwm_chan=%u freq=%uHz active_high=%d\n",
		 (s_bl.mode == BK_LCD_BL_MODE_PWM) ? "pwm" : "gpio",
		 s_bl.gpio, s_bl.pwm_chan, s_bl.pwm_freq_hz, s_bl.active_high);

	return BK_OK;
}

bk_err_t bk_lcd_backlight_deinit(void)
{
	if (!s_bl.initialized) {
		return BK_OK;
	}

	bk_err_t ret = lcd_bl_stop_pwm();
	memset(&s_bl, 0, sizeof(s_bl));
	return ret;
}

bk_err_t bk_lcd_backlight_set_brightness(uint8_t brightness)
{
	if (!s_bl.initialized) {
		LOGE("backlight not initialized\n");
		return BK_ERR_NOT_INIT;
	}
	if (brightness > BK_LCD_BL_BRIGHTNESS_MAX) {
		LOGE("invalid brightness %u (expected 0..100)\n", brightness);
		return BK_ERR_PARAM;
	}

	if (brightness == BK_LCD_BL_BRIGHTNESS_MIN) {
		if (s_bl.mode == BK_LCD_BL_MODE_PWM) {
			BK_RETURN_ON_ERR(lcd_bl_stop_pwm());
		} else {
			lcd_bl_drive_gpio(s_bl.gpio, false, s_bl.active_high);
		}
		s_bl.brightness = BK_LCD_BL_BRIGHTNESS_MIN;
		s_bl.is_on = false;
		LOGD("backlight off (0%%)\n");
		return BK_OK;
	}

	if (s_bl.mode == BK_LCD_BL_MODE_PWM) {
		BK_RETURN_ON_ERR(lcd_bl_apply_pwm(brightness));
		s_bl.brightness = brightness;
		s_bl.last_nonzero_brightness = brightness;
	} else {
		lcd_bl_drive_gpio(s_bl.gpio, true, s_bl.active_high);
		s_bl.brightness = BK_LCD_BL_BRIGHTNESS_MAX;
	}

	s_bl.is_on = true;
	LOGD("brightness set to %u%% (mode=%s)\n",
		 s_bl.brightness, (s_bl.mode == BK_LCD_BL_MODE_PWM) ? "pwm" : "gpio");

	return BK_OK;
}

bk_err_t bk_lcd_backlight_get_brightness(uint8_t *brightness)
{
	BK_RETURN_ON_NULL(brightness);

	if (!s_bl.initialized) {
		return BK_ERR_NOT_INIT;
	}

	*brightness = s_bl.brightness;
	return BK_OK;
}

bk_err_t bk_lcd_backlight_on(void)
{
	if (!s_bl.initialized) {
		return BK_ERR_NOT_INIT;
	}

	if (s_bl.mode == BK_LCD_BL_MODE_GPIO) {
		return bk_lcd_backlight_set_brightness(BK_LCD_BL_BRIGHTNESS_MAX);
	}

	uint8_t target = (s_bl.last_nonzero_brightness > 0U)
						 ? s_bl.last_nonzero_brightness
						 : BK_LCD_BL_DEFAULT_BRIGHTNESS;
	return bk_lcd_backlight_set_brightness(target);
}

bk_err_t bk_lcd_backlight_off(void)
{
	if (!s_bl.initialized) {
		return BK_ERR_NOT_INIT;
	}

	return bk_lcd_backlight_set_brightness(BK_LCD_BL_BRIGHTNESS_MIN);
}

bool bk_lcd_backlight_is_on(void)
{
	return s_bl.initialized && s_bl.is_on;
}

bk_err_t bk_lcd_backlight_get_mode(bk_lcd_backlight_mode_t *mode)
{
	BK_RETURN_ON_NULL(mode);

	if (!s_bl.initialized) {
		return BK_ERR_NOT_INIT;
	}

	*mode = s_bl.mode;
	return BK_OK;
}

bk_err_t bk_lcd_backlight_set_mode(bk_lcd_backlight_mode_t mode)
{
	if (!s_bl.initialized) {
		return BK_ERR_NOT_INIT;
	}
	if (mode != BK_LCD_BL_MODE_PWM && mode != BK_LCD_BL_MODE_GPIO) {
		return BK_ERR_PARAM;
	}
	if (mode == s_bl.mode) {
		return BK_OK;
	}

	if (mode == BK_LCD_BL_MODE_PWM) {
		uint32_t period_cycle = 0;
		BK_RETURN_ON_ERR(lcd_bl_validate_pwm_params(s_bl.pwm_chan, s_bl.pwm_freq_hz, &period_cycle));
#if CONFIG_PWM
		BK_RETURN_ON_ERR(bk_pwm_driver_init());
#endif
		s_bl.period_cycle = period_cycle;
		s_bl.mode = BK_LCD_BL_MODE_PWM;

		if (s_bl.is_on) {
			uint8_t target = (s_bl.last_nonzero_brightness > 0U)
								 ? s_bl.last_nonzero_brightness
								 : BK_LCD_BL_DEFAULT_BRIGHTNESS;
			return bk_lcd_backlight_set_brightness(target);
		}
		lcd_bl_drive_gpio(s_bl.gpio, false, s_bl.active_high);
		s_bl.brightness = BK_LCD_BL_BRIGHTNESS_MIN;
		return BK_OK;
	}

	/* Switching PWM -> GPIO */
	BK_RETURN_ON_ERR(lcd_bl_stop_pwm());
	s_bl.mode = BK_LCD_BL_MODE_GPIO;

	if (s_bl.is_on) {
		lcd_bl_drive_gpio(s_bl.gpio, true, s_bl.active_high);
		s_bl.brightness = BK_LCD_BL_BRIGHTNESS_MAX;
	} else {
		s_bl.brightness = BK_LCD_BL_BRIGHTNESS_MIN;
	}

	return BK_OK;
}
