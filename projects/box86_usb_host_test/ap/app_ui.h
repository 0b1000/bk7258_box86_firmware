#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char state[48];
    char dev_info[96];
    char msc_info[96];
    char regs_info[96];
    uint32_t state_color;
} usb_host_ui_snapshot_t;

void app_ui_init(void);
void app_ui_update_snapshot(const usb_host_ui_snapshot_t *snap);

#ifdef __cplusplus
}
#endif
