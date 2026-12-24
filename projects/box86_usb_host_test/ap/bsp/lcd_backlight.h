#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <common/bk_err.h>
#include <driver/gpio_types.h>
#include <driver/pwm_types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BK_LCD_BL_DEFAULT_PWM_FREQ_HZ       (20000U)
#define BK_LCD_BL_BRIGHTNESS_MIN            (0U)
#define BK_LCD_BL_BRIGHTNESS_MAX            (100U)
#define BK_LCD_BL_DEFAULT_BRIGHTNESS        (100U)
#define BK_LCD_BL_PWM_CHAN_INVALID          ((pwm_chan_t)0xFFU)

typedef enum {
	BK_LCD_BL_MODE_PWM = 0, /**< Hardware PWM dimming (0~100%) */
	BK_LCD_BL_MODE_GPIO,    /**< Pure GPIO on/off control */
} bk_lcd_backlight_mode_t;

typedef struct {
	bk_lcd_backlight_mode_t mode;   /**< Control mode: PWM or GPIO */
	gpio_id_t gpio;                 /**< GPIO pin connected to the backlight control input */
	pwm_chan_t pwm_chan;            /**< Hardware PWM channel mapped to @p gpio (PWM mode) */
	uint32_t pwm_freq_hz;           /**< PWM carrier frequency in Hz (PWM mode) */
	uint8_t default_brightness;     /**< Default brightness (1..100%) restored on bk_lcd_backlight_on() */
	bool active_high;               /**< true: high level enables backlight; false: active-low */
} bk_lcd_backlight_config_t;

#define BK_LCD_BACKLIGHT_DEFAULT_PWM_CONFIG(bl_gpio, bl_pwm_chan) { \
	.mode = BK_LCD_BL_MODE_PWM, \
	.gpio = (bl_gpio), \
	.pwm_chan = (bl_pwm_chan), \
	.pwm_freq_hz = BK_LCD_BL_DEFAULT_PWM_FREQ_HZ, \
	.default_brightness = BK_LCD_BL_DEFAULT_BRIGHTNESS, \
	.active_high = true, \
}

#define BK_LCD_BACKLIGHT_DEFAULT_GPIO_CONFIG(bl_gpio) { \
	.mode = BK_LCD_BL_MODE_GPIO, \
	.gpio = (bl_gpio), \
	.pwm_chan = BK_LCD_BL_PWM_CHAN_INVALID, \
	.pwm_freq_hz = BK_LCD_BL_DEFAULT_PWM_FREQ_HZ, \
	.default_brightness = BK_LCD_BL_DEFAULT_BRIGHTNESS, \
	.active_high = true, \
}

bk_err_t bk_lcd_backlight_init(const bk_lcd_backlight_config_t *config);
bk_err_t bk_lcd_backlight_deinit(void);
bk_err_t bk_lcd_backlight_set_brightness(uint8_t brightness);
bk_err_t bk_lcd_backlight_get_brightness(uint8_t *brightness);
bk_err_t bk_lcd_backlight_on(void);
bk_err_t bk_lcd_backlight_off(void);
bool bk_lcd_backlight_is_on(void);
bk_err_t bk_lcd_backlight_get_mode(bk_lcd_backlight_mode_t *mode);
bk_err_t bk_lcd_backlight_set_mode(bk_lcd_backlight_mode_t mode);

#ifdef __cplusplus
}
#endif
