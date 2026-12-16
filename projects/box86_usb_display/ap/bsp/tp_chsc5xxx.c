#include "tp_chsc5xxx.h"
#include "usb_osd.h"

#include <string.h>
#include <common/bk_include.h>
#include <os/os.h>
#include <os/mem.h>
#include <driver/gpio.h>
#include <driver/gpio_types.h>
#include <driver/i2c.h>
#include <driver/int.h>
#include "gpio_driver.h"

#define TAG "tp_chsc5xxx"

#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGD(...) BK_LOGD(TAG, ##__VA_ARGS__)
#define LOGV(...) BK_LOGV(TAG, ##__VA_ARGS__)

/* I2C address: 7-bit 0x2E (8-bit write 0x5C, 8-bit read 0x5D) */
#define CHSC5XXX_I2C_ADDR            (0x2E)
#define CHSC5XXX_I2C_TIMEOUT_MS      (2000U)

/* Touch point definitions */
#define CHSC5XXX_MAX_TOUCH_NUM       (10U)
/* The OSD uses four local contacts while the host HID interface stays single-touch. */
#define CHSC5XXX_TRACKED_POINTS      (5U)
#define CHSC5XXX_HEADER_SIZE         (2U)
#define CHSC5XXX_POINT_INFO_SIZE     (5U)
#define CHSC5XXX_ALIGN_4(len)        (((len) + 3U) & ~3U)
#define CHSC5XXX_MAX_READ_SIZE       CHSC5XXX_ALIGN_4(CHSC5XXX_HEADER_SIZE + CHSC5XXX_MAX_TOUCH_NUM * CHSC5XXX_POINT_INFO_SIZE)

/* Config block definitions at 0x20000080 (16 bytes, 4-byte aligned) */
#define CHSC5XXX_CFG_BLOCK_SIZE      (16U)
#define CHSC5XXX_CFG_OFF_IC_TYPE     (0U)
#define CHSC5XXX_CFG_OFF_VER         (1U)
#define CHSC5XXX_CFG_OFF_PROJ_ID_L   (2U)
#define CHSC5XXX_CFG_OFF_PROJ_ID_H   (3U)
#define CHSC5XXX_CFG_OFF_VENDOR_ID   (4U)
#define CHSC5XXX_CFG_OFF_LCD_X_L     (6U)
#define CHSC5XXX_CFG_OFF_LCD_X_H     (7U)
#define CHSC5XXX_CFG_OFF_LCD_Y_L     (8U)
#define CHSC5XXX_CFG_OFF_LCD_Y_H     (9U)
#define CHSC5XXX_CFG_OFF_FINGER_NUM  (14U)

/* Touch point payload offsets */
#define CHSC5XXX_PT_OFF_X_L          (0U)
#define CHSC5XXX_PT_OFF_Y_L          (1U)
#define CHSC5XXX_PT_OFF_WIDTH        (2U)
#define CHSC5XXX_PT_OFF_XY_H         (3U)
#define CHSC5XXX_PT_OFF_FLAG_ID      (4U)

/* 32-bit register / RAM addresses (big-endian on wire) */
#define CHSC5XXX_TOUCH_DATA_ADDR     (0x2000002CUL)
#define CHSC5XXX_IC_TYPE_ADDR        (0x20000080UL)

/* Event types at 0x2000002C */
#define CHSC5XXX_EVENT_NORMAL        (0xFFU)

/* Touch point event flags (BIT[7:4] of byte +4) & invalid ID */
#define CHSC5XXX_TOUCH_DOWN          (0x00U)
#define CHSC5XXX_TOUCH_UP            (0x04U)
#define CHSC5XXX_TOUCH_CONTACT       (0x08U)
#define CHSC5XXX_TOUCH_ID_NONE       (0x0FU)

/* Supported IC type IDs at 0x20000080 */
#define CHSC5XXX_IC_CHSC5472         (0x00U)
#define CHSC5XXX_IC_CHSC5448         (0x01U)
#define CHSC5XXX_IC_CHSC5448A        (0x02U)
#define CHSC5XXX_IC_CHSC5460         (0x03U)
#define CHSC5XXX_IC_CHSC5468         (0x04U)
#define CHSC5XXX_IC_CHSC5432         (0x05U)
#define CHSC5XXX_IC_CHSC5816         (0x10U)
#define CHSC5XXX_IC_CHSC1716         (0x11U)

/* Task parameters */
#define TP_THREAD_PRIORITY           (4)
#define TP_THREAD_STACK_SIZE         (2048)
#define TP_DEFAULT_POLL_INTERVAL_MS  (20U)
#define TP_IDLE_POLL_MAX_COUNT       (10U)
#define TP_MOVE_NOTIFY_INTERVAL_MS   (5U)

/* Point ring buffer */
typedef struct {
	tp_point_infor_t items[TP_DATA_QUEUE_MAX_SIZE];
	uint16_t head;
	uint16_t tail;
	uint16_t count;
	beken_mutex_t mutex;
} bsp_tp_queue_t;

static bsp_tp_queue_t s_queue = {0};
static beken_semaphore_t s_tp_sema = NULL;
static beken_thread_t s_tp_thread = NULL;
static volatile bool s_tp_running = false;
static volatile bool s_tp_task_alive = false;

static tp_device_t s_tp_device = {0};
static tp_touch_event_notify s_event_notify_func = NULL;
static void *s_event_notify_arg = NULL;
static int s_tp_hor_size = 480;
static int s_tp_ver_size = 480;
static tp_mirror_type_t s_tp_mirror = TP_MIRROR_NONE;

static uint8_t s_read_buff[CHSC5XXX_MAX_READ_SIZE];
static bool s_touch_active = false;
static tp_data_t s_last_point = {0};

void box86_touch_bus_lock(void)
{
	if (s_queue.mutex != NULL) {
		rtos_lock_mutex(&s_queue.mutex);
	}
}

void box86_touch_bus_unlock(void)
{
	if (s_queue.mutex != NULL) {
		rtos_unlock_mutex(&s_queue.mutex);
	}
}

static bk_err_t chsc5xxx_i2c_read_uint32(uint8_t dev_addr, uint32_t reg, uint8_t *buff, uint16_t len)
{
	if ((buff == NULL) || (len == 0U)) {
		return BK_ERR_PARAM;
	}

	uint8_t addr_buf[4] = {
		(uint8_t)((reg >> 24) & 0xFFU),
		(uint8_t)((reg >> 16) & 0xFFU),
		(uint8_t)((reg >> 8) & 0xFFU),
		(uint8_t)(reg & 0xFFU),
	};

	box86_touch_bus_lock();
	bk_err_t ret = bk_i2c_master_write(BSP_TP_CHSC5XXX_I2C_ID, dev_addr,
	                                   addr_buf, sizeof(addr_buf),
	                                   CHSC5XXX_I2C_TIMEOUT_MS);
	if (ret == BK_OK) {
		ret = bk_i2c_master_read(BSP_TP_CHSC5XXX_I2C_ID, dev_addr,
		                         buff, len, CHSC5XXX_I2C_TIMEOUT_MS);
	}
	box86_touch_bus_unlock();
	return ret;
}

static bool chsc5xxx_is_valid_ic_type(uint8_t ic_type)
{
	switch (ic_type) {
	case CHSC5XXX_IC_CHSC5472:
	case CHSC5XXX_IC_CHSC5448:
	case CHSC5XXX_IC_CHSC5448A:
	case CHSC5XXX_IC_CHSC5460:
	case CHSC5XXX_IC_CHSC5468:
	case CHSC5XXX_IC_CHSC5432:
	case CHSC5XXX_IC_CHSC5816:
	case CHSC5XXX_IC_CHSC1716:
		return true;
	default:
		return false;
	}
}

static bool chsc5xxx_read_chip_info(uint8_t *info, size_t len)
{
	bk_err_t ret = chsc5xxx_i2c_read_uint32(CHSC5XXX_I2C_ADDR, CHSC5XXX_IC_TYPE_ADDR,
	                                        info, (uint16_t)len);
	if (ret != BK_OK) {
		LOGE("%s: read chip info fail (ret=%d)\r\n", __func__, ret);
		return false;
	}

	uint8_t ic_type = info[CHSC5XXX_CFG_OFF_IC_TYPE];
	uint8_t finger  = info[CHSC5XXX_CFG_OFF_FINGER_NUM];

	if (!chsc5xxx_is_valid_ic_type(ic_type)) {
		LOGW("%s: invalid ic_type=0x%02X\r\n", __func__, ic_type);
		return false;
	}

	if ((finger == 0U) || (finger > CHSC5XXX_MAX_TOUCH_NUM)) {
		LOGW("%s: invalid finger=%u (ic_type=0x%02X)\r\n", __func__, finger, ic_type);
		return false;
	}

	return true;
}

static void chsc5xxx_parse_points(const uint8_t *raw_buf, tp_data_t *out_data, uint8_t touch_num)
{
	uint32_t now = rtos_get_time();

	for (uint8_t i = 0; i < touch_num; i++) {
		const uint8_t *pt = &raw_buf[CHSC5XXX_HEADER_SIZE + i * CHSC5XXX_POINT_INFO_SIZE];
		uint8_t flag_id    = pt[CHSC5XXX_PT_OFF_FLAG_ID];
		uint8_t event_flag = (flag_id >> 4) & 0x0FU;
		uint8_t track_id   = flag_id & 0x0FU;

		if (track_id == CHSC5XXX_TOUCH_ID_NONE) {
			os_memset(&out_data[i], 0x00, sizeof(tp_data_t));
			out_data[i].event = TP_EVENT_TYPE_NONE;
			continue;
		}

		uint16_t input_x = ((uint16_t)(pt[CHSC5XXX_PT_OFF_XY_H] & 0x0FU) << 8) | (uint16_t)pt[CHSC5XXX_PT_OFF_X_L];
		uint16_t input_y = ((uint16_t)(pt[CHSC5XXX_PT_OFF_XY_H] & 0xF0U) << 4) | (uint16_t)pt[CHSC5XXX_PT_OFF_Y_L];

		if (event_flag == CHSC5XXX_TOUCH_DOWN) {
			out_data[i].event = TP_EVENT_TYPE_DOWN;
		} else if (event_flag == CHSC5XXX_TOUCH_UP) {
			out_data[i].event = TP_EVENT_TYPE_UP;
		} else if (event_flag == CHSC5XXX_TOUCH_CONTACT) {
			out_data[i].event = TP_EVENT_TYPE_MOVE;
		} else {
			out_data[i].event = TP_EVENT_TYPE_NONE;
		}

		out_data[i].timestamp    = now;
		out_data[i].width        = pt[CHSC5XXX_PT_OFF_WIDTH];
		out_data[i].x_coordinate = input_x;
		out_data[i].y_coordinate = input_y;
		out_data[i].track_id     = track_id;
	}
}

static void chsc5xxx_synthesize_up(tp_data_t *pt_out)
{
	*pt_out = s_last_point;
	pt_out->event = TP_EVENT_TYPE_UP;
	pt_out->timestamp = rtos_get_time();
	s_touch_active = false;
	LOGV("%s: synthesized UP id=%u x=%u y=%u\r\n",
	     __func__, pt_out->track_id, pt_out->x_coordinate, pt_out->y_coordinate);
}

static bk_err_t chsc5xxx_read_tp_info(uint8_t max_num, tp_data_t *pt_out)
{
	if ((pt_out == NULL) || (max_num == 0U)) {
		return BK_ERR_PARAM;
	}

	uint8_t points_to_read = (max_num > CHSC5XXX_MAX_TOUCH_NUM) ? CHSC5XXX_MAX_TOUCH_NUM : max_num;
	uint16_t raw_len = (uint16_t)(CHSC5XXX_HEADER_SIZE + points_to_read * CHSC5XXX_POINT_INFO_SIZE);
	uint16_t read_len = (uint16_t)CHSC5XXX_ALIGN_4(raw_len);
	if (read_len > sizeof(s_read_buff)) {
		return BK_ERR_PARAM;
	}

	os_memset(s_read_buff, 0x00, read_len);
	bk_err_t ret = chsc5xxx_i2c_read_uint32(CHSC5XXX_I2C_ADDR, CHSC5XXX_TOUCH_DATA_ADDR,
	                                        s_read_buff, read_len);
	if (ret != BK_OK) {
		return ret;
	}

	os_memset(pt_out, 0x00, max_num * sizeof(tp_data_t));

	uint8_t event_type = s_read_buff[0];
	if (event_type != CHSC5XXX_EVENT_NORMAL) {
		LOGV("%s: unknown event_type=0x%02X\r\n", __func__, event_type);
		if (s_touch_active) {
			chsc5xxx_synthesize_up(&pt_out[0]);
		}
		return BK_OK;
	}

	uint8_t finger_num = s_read_buff[1] & 0x0FU;
	if (finger_num > points_to_read) {
		finger_num = points_to_read;
	}

	if (finger_num == 0U) {
		if (s_touch_active) {
			chsc5xxx_synthesize_up(&pt_out[0]);
		}
		return BK_OK;
	}

	chsc5xxx_parse_points(s_read_buff, pt_out, finger_num);

	bool has_active = false;
	bool has_up = false;
	for (uint8_t i = 0; i < finger_num; i++) {
		if ((pt_out[i].event == TP_EVENT_TYPE_DOWN) || (pt_out[i].event == TP_EVENT_TYPE_MOVE)) {
			if (!has_active) {
				s_last_point = pt_out[i];
			}
			has_active = true;
		} else if (pt_out[i].event == TP_EVENT_TYPE_UP) {
			has_up = true;
		}
	}

	if (has_active) {
		s_touch_active = true;
	} else if (has_up) {
		s_touch_active = false;
	} else if (s_touch_active) {
		chsc5xxx_synthesize_up(&pt_out[0]);
	}

	return BK_OK;
}

static void tp_emit_point(const tp_data_t *tp_data)
{
	static uint32_t s_last_move_ts = 0;

	if (tp_data->event == TP_EVENT_TYPE_DOWN) {
		s_last_move_ts = tp_data->timestamp;
		drv_tp_write(tp_data->x_coordinate, tp_data->y_coordinate, 1U);
	} else if (tp_data->event == TP_EVENT_TYPE_MOVE) {
		if ((tp_data->timestamp - s_last_move_ts) >= TP_MOVE_NOTIFY_INTERVAL_MS) {
			s_last_move_ts = tp_data->timestamp;
			drv_tp_write(tp_data->x_coordinate, tp_data->y_coordinate, 1U);
		}
	} else if (tp_data->event == TP_EVENT_TYPE_UP) {
		drv_tp_write(tp_data->x_coordinate, tp_data->y_coordinate, 0U);
	}

	if (s_event_notify_func != NULL) {
		s_event_notify_func(s_event_notify_arg);
	}
}

static void tp_handle_points(tp_data_t *tp_data, bool *touch_active, uint8_t *idle_poll_cnt)
{
	bool has_active_point = false;
	bool has_up_point = false;
	bool consumed = usb_osd_touch_frame(tp_data, CHSC5XXX_TRACKED_POINTS);

	for (uint8_t i = 0; i < CHSC5XXX_TRACKED_POINTS; i++) {
		if ((tp_data[i].event == TP_EVENT_TYPE_DOWN) || (tp_data[i].event == TP_EVENT_TYPE_MOVE)) {
			has_active_point = true;
		} else if (tp_data[i].event == TP_EVENT_TYPE_UP) {
			has_up_point = true;
		}
		if (!consumed) {
			tp_emit_point(&tp_data[i]);
		}
	}

	if (has_active_point) {
		*touch_active = true;
		*idle_poll_cnt = 0;
	} else if (has_up_point) {
		*touch_active = false;
		*idle_poll_cnt = 0;
	} else if (*touch_active) {
		(*idle_poll_cnt)++;
		if (*idle_poll_cnt >= TP_IDLE_POLL_MAX_COUNT) {
			*touch_active = false;
			*idle_poll_cnt = 0;
		}
	}
}

static bool tp_is_int_active(void)
{
	int level = bk_gpio_get_input(BSP_TP_CHSC5XXX_INT_GPIO);

	if ((s_tp_device.int_type == TP_INT_TYPE_RISING_EDGE) ||
	    (s_tp_device.int_type == TP_INT_TYPE_HIGH_LEVEL)) {
		return (level != 0);
	}

	return (level == 0);
}

static void tp_int_gpio_isr(gpio_id_t id)
{
	(void)id;
	if (s_tp_running && (s_tp_sema != NULL)) {
		bk_gpio_disable_interrupt(BSP_TP_CHSC5XXX_INT_GPIO);
		rtos_set_semaphore(&s_tp_sema);
	}
}

static bk_err_t tp_gpio_reset_init(void)
{
	gpio_config_t mode = {0};

	/* Hold INT high while asserting active-low reset */
	BK_LOG_ON_ERR(gpio_dev_unmap(BSP_TP_CHSC5XXX_INT_GPIO));
	mode.io_mode = GPIO_OUTPUT_ENABLE;
	mode.pull_mode = GPIO_PULL_DISABLE;
	BK_LOG_ON_ERR(bk_gpio_set_config(BSP_TP_CHSC5XXX_INT_GPIO, &mode));
	BK_LOG_ON_ERR(bk_gpio_set_output_high(BSP_TP_CHSC5XXX_INT_GPIO));

	BK_LOG_ON_ERR(gpio_dev_unmap(BSP_TP_CHSC5XXX_RST_GPIO));
	mode.io_mode = GPIO_OUTPUT_ENABLE;
	mode.pull_mode = GPIO_PULL_DISABLE;
	BK_LOG_ON_ERR(bk_gpio_set_config(BSP_TP_CHSC5XXX_RST_GPIO, &mode));
	BK_LOG_ON_ERR(bk_gpio_set_output_low(BSP_TP_CHSC5XXX_RST_GPIO));
	rtos_delay_milliseconds(5);
	BK_LOG_ON_ERR(bk_gpio_set_output_high(BSP_TP_CHSC5XXX_RST_GPIO));

	return BK_OK;
}

static bk_err_t tp_i2c_init(void)
{
	i2c_config_t i2c_config = {
		.baud_rate = I2C_BAUD_RATE_100KHZ,
		.addr_mode = I2C_ADDR_MODE_7BIT,
	};

	bk_err_t ret = bk_i2c_init(BSP_TP_CHSC5XXX_I2C_ID, &i2c_config);
	if (ret != BK_OK) {
		LOGE("%s: I2C%d init fail (ret=%d)\r\n", __func__, BSP_TP_CHSC5XXX_I2C_ID, ret);
	}
	return ret;
}

static bk_err_t tp_int_init(tp_int_type_t int_type_cfg)
{
	gpio_config_t mode = {0};
	gpio_int_type_t int_type = GPIO_INT_TYPE_FALLING_EDGE;

	BK_LOG_ON_ERR(gpio_dev_unmap(BSP_TP_CHSC5XXX_INT_GPIO));
	mode.io_mode = GPIO_INPUT_ENABLE;
	if ((int_type_cfg == TP_INT_TYPE_FALLING_EDGE) || (int_type_cfg == TP_INT_TYPE_LOW_LEVEL)) {
		mode.pull_mode = GPIO_PULL_UP_EN;
	} else {
		mode.pull_mode = GPIO_PULL_DISABLE;
	}
	BK_LOG_ON_ERR(bk_gpio_set_config(BSP_TP_CHSC5XXX_INT_GPIO, &mode));

	switch (int_type_cfg) {
	case TP_INT_TYPE_RISING_EDGE:
		int_type = GPIO_INT_TYPE_RISING_EDGE;
		break;
	case TP_INT_TYPE_LOW_LEVEL:
		int_type = GPIO_INT_TYPE_LOW_LEVEL;
		break;
	case TP_INT_TYPE_HIGH_LEVEL:
		int_type = GPIO_INT_TYPE_HIGH_LEVEL;
		break;
	case TP_INT_TYPE_FALLING_EDGE:
	default:
		int_type = GPIO_INT_TYPE_FALLING_EDGE;
		break;
	}

	BK_LOG_ON_ERR(bk_gpio_register_isr(BSP_TP_CHSC5XXX_INT_GPIO, tp_int_gpio_isr));
	BK_LOG_ON_ERR(bk_gpio_set_interrupt_type(BSP_TP_CHSC5XXX_INT_GPIO, int_type));
	BK_LOG_ON_ERR(bk_gpio_enable_interrupt(BSP_TP_CHSC5XXX_INT_GPIO));

	return BK_OK;
}

static void tp_process_task(beken_thread_arg_t arg)
{
	(void)arg;
	tp_data_t tp_data[CHSC5XXX_TRACKED_POINTS];
	bool touch_active = false;
	uint8_t idle_poll_cnt = 0;

	s_tp_task_alive = true;

	while (s_tp_running) {
		uint32_t wait_ms = BEKEN_NEVER_TIMEOUT;
		if (s_tp_running && (touch_active || tp_is_int_active())) {
			wait_ms = (s_tp_device.refresh_rate > 0U) ? s_tp_device.refresh_rate : TP_DEFAULT_POLL_INTERVAL_MS;
		}

		int ret = rtos_get_semaphore(&s_tp_sema, wait_ms);
		if (!s_tp_running) {
			break;
		}
		if ((ret != kNoErr) && (ret != kTimeoutErr)) {
			LOGE("%s: get sema fail (ret=%d)\r\n", __func__, ret);
			continue;
		}

		os_memset(tp_data, 0x00, sizeof(tp_data));
		bk_err_t read_ret = chsc5xxx_read_tp_info(CHSC5XXX_TRACKED_POINTS, tp_data);
		if (read_ret == BK_ERR_I2C_ID_NOT_INIT) {
			/* Shared I2C1 may be temporarily deinitialized by DVP camera; stay alive */
			if (s_touch_active) {
				chsc5xxx_synthesize_up(&tp_data[0]);
				tp_emit_point(&tp_data[0]);
			}
			touch_active = false;
			idle_poll_cnt = 0;
		} else if (read_ret != BK_OK) {
			LOGE("%s: read tp info fail (ret=%d)\r\n", __func__, read_ret);
			touch_active = false;
			idle_poll_cnt = 0;
		} else {
			tp_handle_points(tp_data, &touch_active, &idle_poll_cnt);
		}

		if (s_tp_running) {
			BK_LOG_ON_ERR(bk_gpio_enable_interrupt(BSP_TP_CHSC5XXX_INT_GPIO));
		}
	}

	s_tp_task_alive = false;
	s_tp_thread = NULL;
	rtos_delete_thread(NULL);
}

int drv_tp_open(int hor_size, int ver_size, tp_mirror_type_t tp_mirror)
{
	if ((hor_size <= 0) || (ver_size <= 0)) {
		return kGeneralErr;
	}
	if (s_tp_running) {
		LOGW("%s: already opened\r\n", __func__);
		return kNoErr;
	}

	os_memset(&s_queue, 0x00, sizeof(s_queue));
	if (rtos_init_mutex(&s_queue.mutex) != kNoErr) {
		LOGE("%s: init queue mutex fail\r\n", __func__);
		return kGeneralErr;
	}

	s_tp_hor_size = hor_size;
	s_tp_ver_size = ver_size;
	s_tp_mirror = tp_mirror;
	s_touch_active = false;
	os_memset(&s_last_point, 0x00, sizeof(s_last_point));
	os_memset(&s_tp_device, 0x00, sizeof(s_tp_device));

	tp_gpio_reset_init();
	if (tp_i2c_init() != BK_OK) {
		goto err_exit;
	}

	/* Wait for CHSC5xxx reset recovery */
	rtos_delay_milliseconds(100);

	uint8_t info[CHSC5XXX_CFG_BLOCK_SIZE] = {0};
	if (!chsc5xxx_read_chip_info(info, sizeof(info))) {
		LOGE("%s: chsc5xxx probe failed\r\n", __func__);
		goto err_exit;
	}

	uint8_t ic_type   = info[CHSC5XXX_CFG_OFF_IC_TYPE];
	uint8_t cfg_ver   = info[CHSC5XXX_CFG_OFF_VER];
	uint16_t proj_id  = ((uint16_t)info[CHSC5XXX_CFG_OFF_PROJ_ID_H] << 8) | info[CHSC5XXX_CFG_OFF_PROJ_ID_L];
	uint8_t vendor_id = info[CHSC5XXX_CFG_OFF_VENDOR_ID];
	uint16_t lcd_x    = ((uint16_t)info[CHSC5XXX_CFG_OFF_LCD_X_H] << 8) | info[CHSC5XXX_CFG_OFF_LCD_X_L];
	uint16_t lcd_y    = ((uint16_t)info[CHSC5XXX_CFG_OFF_LCD_Y_H] << 8) | info[CHSC5XXX_CFG_OFF_LCD_Y_L];
	uint8_t finger    = info[CHSC5XXX_CFG_OFF_FINGER_NUM];

	LOGI("%s: ic=0x%02X, cfg_ver=0x%02X, proj_id=0x%04X, vendor=0x%02X, lcd=%ux%u, finger=%u\r\n",
	     __func__, ic_type, cfg_ver, proj_id, vendor_id, lcd_x, lcd_y, finger);

	if ((lcd_x != (uint16_t)hor_size) || (lcd_y != (uint16_t)ver_size)) {
		LOGW("%s: firmware lcd=%ux%u differs from config=%dx%d\r\n",
		     __func__, lcd_x, lcd_y, hor_size, ver_size);
	}

	if (rtos_init_semaphore_ex(&s_tp_sema, 1, 0) != kNoErr) {
		LOGE("%s: init sema fail\r\n", __func__);
		goto err_exit;
	}

	s_tp_device.name = "chsc5xxx";
	s_tp_device.id = BSP_TP_ID_CHSC5XXX;
	s_tp_device.ppi = ((uint32_t)hor_size << 16) | (uint32_t)ver_size;
	s_tp_device.int_type = TP_INT_TYPE_FALLING_EDGE;
	s_tp_device.refresh_rate = TP_DEFAULT_POLL_INTERVAL_MS;
	s_tp_device.tp_num = CHSC5XXX_TRACKED_POINTS;

	s_tp_running = true;
	if (tp_int_init(s_tp_device.int_type) != BK_OK) {
		LOGE("%s: int init fail\r\n", __func__);
		s_tp_running = false;
		goto err_exit;
	}

	if (rtos_create_thread(&s_tp_thread, TP_THREAD_PRIORITY, "tp",
	                       (beken_thread_function_t)tp_process_task,
	                       TP_THREAD_STACK_SIZE, (beken_thread_arg_t)0) != kNoErr) {
		LOGE("%s: create thread fail\r\n", __func__);
		s_tp_running = false;
		bk_gpio_disable_interrupt(BSP_TP_CHSC5XXX_INT_GPIO);
		goto err_exit;
	}

	LOGI("chsc5xxx ready (I2C%d, INT=GPIO_%d, RST=GPIO_%d)\r\n",
	     BSP_TP_CHSC5XXX_I2C_ID, BSP_TP_CHSC5XXX_INT_GPIO, BSP_TP_CHSC5XXX_RST_GPIO);
	return kNoErr;

err_exit:
	os_memset(&s_tp_device, 0x00, sizeof(s_tp_device));
	if (s_tp_sema != NULL) {
		rtos_deinit_semaphore(&s_tp_sema);
		s_tp_sema = NULL;
	}
	if (s_queue.mutex != NULL) {
		rtos_deinit_mutex(&s_queue.mutex);
		s_queue.mutex = NULL;
	}
	return kGeneralErr;
}

int drv_tp_close(void)
{
	s_tp_running = false;
	bk_gpio_disable_interrupt(BSP_TP_CHSC5XXX_INT_GPIO);

	if (s_tp_sema != NULL) {
		rtos_set_semaphore(&s_tp_sema);
	}

	for (uint32_t wait = 0; s_tp_task_alive && (wait < 200U); wait += 10U) {
		rtos_delay_milliseconds(10);
	}

	if (s_tp_thread != NULL) {
		rtos_delete_thread(&s_tp_thread);
		s_tp_thread = NULL;
	}

	if (s_tp_sema != NULL) {
		rtos_deinit_semaphore(&s_tp_sema);
		s_tp_sema = NULL;
	}

	if (s_queue.mutex != NULL) {
		rtos_deinit_mutex(&s_queue.mutex);
		s_queue.mutex = NULL;
	}

	s_touch_active = false;
	os_memset(&s_last_point, 0x00, sizeof(s_last_point));
	os_memset(&s_tp_device, 0x00, sizeof(s_tp_device));
	return kNoErr;
}

int drv_tp_read(tp_point_infor_t *point)
{
	if ((point == NULL) || (s_queue.mutex == NULL)) {
		return kGeneralErr;
	}

	rtos_lock_mutex(&s_queue.mutex);
	if (s_queue.count == 0U) {
		rtos_unlock_mutex(&s_queue.mutex);
		return kGeneralErr;
	}

	*point = s_queue.items[s_queue.head];
	s_queue.head = (uint16_t)((s_queue.head + 1U) % TP_DATA_QUEUE_MAX_SIZE);
	s_queue.count--;
	point->m_need_continue = (s_queue.count > 0U) ? 1U : 0U;
	rtos_unlock_mutex(&s_queue.mutex);

	return kNoErr;
}

int drv_tp_write(uint16_t x, uint16_t y, uint16_t state)
{
	if (s_queue.mutex == NULL) {
		return kGeneralErr;
	}

	uint16_t mapped_x = x;
	uint16_t mapped_y = y;

	if (mapped_x >= (uint16_t)s_tp_hor_size) {
		mapped_x = (uint16_t)(s_tp_hor_size - 1);
	}
	if (mapped_y >= (uint16_t)s_tp_ver_size) {
		mapped_y = (uint16_t)(s_tp_ver_size - 1);
	}

	if (s_tp_mirror == TP_MIRROR_X_COORD) {
		mapped_x = (uint16_t)(s_tp_hor_size - mapped_x - 1);
	} else if (s_tp_mirror == TP_MIRROR_Y_COORD) {
		mapped_y = (uint16_t)(s_tp_ver_size - mapped_y - 1);
	} else if (s_tp_mirror == TP_MIRROR_X_Y_COORD) {
		mapped_x = (uint16_t)(s_tp_hor_size - mapped_x - 1);
		mapped_y = (uint16_t)(s_tp_ver_size - mapped_y - 1);
	}

	rtos_lock_mutex(&s_queue.mutex);
	if (s_queue.count < TP_DATA_QUEUE_MAX_SIZE) {
		tp_point_infor_t *dst = &s_queue.items[s_queue.tail];
		dst->m_x = mapped_x;
		dst->m_y = mapped_y;
		dst->m_state = state;
		dst->m_need_continue = 0;
		s_queue.tail = (uint16_t)((s_queue.tail + 1U) % TP_DATA_QUEUE_MAX_SIZE);
		s_queue.count++;
	} else {
		LOGW("%s: tp queue full\r\n", __func__);
	}
	rtos_unlock_mutex(&s_queue.mutex);

	return kNoErr;
}

void drv_tp_reg_touch_event(tp_touch_event_notify event_notify_func, void *arg)
{
	s_event_notify_func = event_notify_func;
	s_event_notify_arg = arg;
}

tp_device_t *bk_tp_get_device(void)
{
	return &s_tp_device;
}
