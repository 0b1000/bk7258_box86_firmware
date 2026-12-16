#pragma once

#include <stdint.h>
#include <os/os.h>
#include <driver/drv_tp.h>
#include <driver/tp.h>
#include <driver/tp_types.h>
#include <driver/gpio_types.h>
#include <driver/i2c_types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BSP_TP_CHSC5XXX_I2C_ID      (I2C_ID_1)
#define BSP_TP_CHSC5XXX_INT_GPIO    (GPIO_8)
#define BSP_TP_CHSC5XXX_RST_GPIO    (GPIO_9)
#define BSP_TP_ID_CHSC5XXX          ((tp_sensor_id_t)0x5C)

void box86_touch_bus_lock(void);
void box86_touch_bus_unlock(void);

#ifdef __cplusplus
}
#endif
