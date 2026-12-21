#include <bk_private/bk_init.h>
#include <components/log.h>
#include <driver/pwr_clk.h>
#include <modules/pm.h>

#include "media_service.h"
#include "usb_audio.h"
#include "usb_camera.h"
#include "usb_display.h"
#include "usb_osd.h"
#include "usb_panel.h"
#include "usb_touch.h"

#define TAG "usb_display"

int main(void)
{
    bk_init();
    bk_err_t ret = media_service_init();
    if (ret != BK_OK) {
        BK_LOGE(TAG, "Media service init failed: %d\r\n", ret);
        return ret;
    }

    ret = bk_pm_module_vote_psram_ctrl(PM_POWER_PSRAM_MODULE_NAME_MEDIA, PM_POWER_MODULE_STATE_ON);
    if (ret != BK_OK) {
        BK_LOGE(TAG, "PSRAM power vote failed: %d\r\n", ret);
        return ret;
    }

    ret = usb_panel_init();
    if (ret != BK_OK) {
        BK_LOGE(TAG, "Panel init failed: %d\r\n", ret);
        return ret;
    }

    ret = usb_osd_init();
    if (ret != BK_OK) {
        BK_LOGE(TAG, "OSD init failed: %d\r\n", ret);
        return ret;
    }

    ret = usb_touch_init();
    if (ret != BK_OK) {
        BK_LOGE(TAG, "Touch init failed: %d\r\n", ret);
    }

    ret = usb_audio_init();
    if (ret != BK_OK) {
        BK_LOGE(TAG, "USB audio init failed: %d\r\n", ret);
    }

    ret = usb_camera_init();
    if (ret != BK_OK) {
        BK_LOGE(TAG, "USB camera init failed: %d\r\n", ret);
    }

    ret = usb_display_init();
    if (ret != BK_OK) {
        BK_LOGE(TAG, "USB display init failed: %d\r\n", ret);
        return ret;
    }

    /* usb_dc_low_level_init votes 120 MHz; keep USB PIO at full clock. */
    bk_pm_module_vote_cpu_freq(PM_DEV_ID_USB_1, PM_CPU_FRQ_480M);

    BK_LOGI(TAG, "Box86 USB display ready\r\n");
    return BK_OK;
}
