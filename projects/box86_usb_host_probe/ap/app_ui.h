#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    APP_PAGE_PROBE = 0,
    APP_PAGE_MSC,
    APP_PAGE_GAMEPAD,
    APP_PAGE_COUNT
} app_page_t;

#define MAX_PROBE_INTFS 4
#define MAX_MSC_ENTRIES 16

typedef struct {
    uint8_t cls;
    uint8_t sub;
    uint8_t proto;
    uint8_t eps;
    uint8_t ep_in;
    uint8_t ep_out;
    char drv[12];
} usb_probe_intf_t;

typedef struct {
    bool usb_open;
    bool connected;
    bool is_msc;
    bool is_gamepad;
    uint8_t port;
    uint8_t addr;
    uint8_t speed;
    uint8_t dev_cls;
    uint8_t dev_sub;
    uint8_t dev_proto;
    uint16_t vid;
    uint16_t pid;
    uint16_t bcd_usb;
    uint8_t num_if;
    usb_probe_intf_t intfs[MAX_PROBE_INTFS];

    uint8_t faddr;
    uint8_t power;
    uint8_t ie;
    uint8_t devctl;
    uint16_t frame;
    uint32_t gstat;
    uint32_t cfg;
} usb_probe_info_t;

typedef struct {
    char name[40];
    uint32_t size;
    bool is_dir;
} usb_msc_entry_t;

typedef struct {
    bool ready;
    bool probed;
    uint16_t vid;
    uint16_t pid;
    uint8_t speed;
    uint32_t blocks;
    uint16_t block_size;
    uint32_t cap_mb;
    int sec0_ret;
    uint8_t sig0;
    uint8_t sig1;
    int fatfs_mount_ret;
    int fatfs_dir_ret;
    uint8_t entry_count;
    usb_msc_entry_t entries[MAX_MSC_ENTRIES];
} usb_msc_info_t;

void app_ui_init(void);
void app_ui_update_probe(const usb_probe_info_t *info);
void app_ui_update_msc(const usb_msc_info_t *info);
void app_ui_request_page(app_page_t page);

#ifdef __cplusplus
}
#endif
