#include "ft_common.h"

#include <string.h>
#include <os/os.h>
#include <os/mem.h>
#include <components/log.h>
#include <driver/gpio.h>
#include <driver/i2c.h>
#include <components/bk_camera_ctlr.h>
#include <components/dvp_camera.h>
#include <frame_buffer.h>

#define TAG "ft_cam"

#define FT_CAM_POWER_GPIO           GPIO_28     /* DVP_EN: active high (2V8 & 1V8 LDO) */
#define FT_CAM_RST_GPIO             GPIO_50     /* DVP_RST */
#define FT_CAM_PWDN_GPIO            0xFF        /* Hardware pulled low by R31 */
#define FT_CAM_I2C_ID               I2C_ID_1    /* Shared with CHSC5xxx touch on GPIO_0/GPIO_1 */
#define FT_CAM_I2C_SCL_GPIO         0
#define FT_CAM_I2C_SDA_GPIO         1
#define FT_CAM_I2C_BAUD             I2C_BAUD_RATE_100KHZ
#define FT_CAM_POWER_STABLE_MS      20
#define FT_CAM_PREVIEW_MAX_W        320
#define FT_CAM_PREVIEW_MAX_H        240
#define FT_CAM_MAX_ACTIVE_FRAMES    4

typedef struct {
    bool initialized;
    beken_mutex_t info_mutex;
    beken_mutex_t preview_mutex;
    bk_camera_ctlr_handle_t ctlr;
    volatile bool running;
    volatile int32_t active_frames;

    uint16_t *preview_buf;
    uint16_t preview_w;
    uint16_t preview_h;
    uint32_t preview_frame_id;
    bool preview_valid;
    bool mirror_h;

    uint32_t fps_win_start_ms;
    uint32_t fps_win_frames;
    uint32_t last_ui_notify_ms;

    ft_camera_info_t info;
} ft_camera_ctx_t;

static ft_camera_ctx_t s_cam = {0};

/*
 * Note on shared I2C1 (GPIO_0/GPIO_1) coexistence with CHSC5xxx touch controller:
 * bk_dvp_close() -> dvp_camera_deinit() unconditionally calls bk_i2c_deinit(I2C_ID_1),
 * which disables I2C1 clock/interrupts and destroys its semaphores.
 * Re-initializing I2C_ID_1 with 100kHz right after camera close (or open failure)
 * restores touch functionality.
 */
static void ft_camera_restore_shared_i2c1(void)
{
    i2c_config_t i2c_cfg = {
        .baud_rate = FT_CAM_I2C_BAUD,
        .addr_mode = I2C_ADDR_MODE_7BIT,
    };
    bk_err_t ret = bk_i2c_init(FT_CAM_I2C_ID, &i2c_cfg);
    if (ret != BK_OK) {
        BK_LOGW(TAG, "restore shared I2C1 failed: %d\r\n", ret);
    }
}

static void ft_camera_power_set(bool on)
{
    if (on) {
        bk_gpio_set_output_high(FT_CAM_POWER_GPIO);
        rtos_delay_milliseconds(FT_CAM_POWER_STABLE_MS);
    } else {
        bk_gpio_set_output_low(FT_CAM_POWER_GPIO);
    }
}

static inline uint16_t ft_yuv_to_rgb565(uint8_t y, uint8_t u, uint8_t v)
{
    /* Full-range BT.601 YUV->RGB matching DVP sensors and BK7258 SDK libscale */
    int c = (int)y;
    int d = (int)u - 128;
    int e = (int)v - 128;

    int r = c + ((359 * e + 128) >> 8);
    int g = c - ((88 * d + 183 * e + 128) >> 8);
    int b = c + ((454 * d + 128) >> 8);

    if (r < 0) {
        r = 0;
    } else if (r > 255) {
        r = 255;
    }
    if (g < 0) {
        g = 0;
    } else if (g > 255) {
        g = 255;
    }
    if (b < 0) {
        b = 0;
    } else if (b > 255) {
        b = 255;
    }

    return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

static void ft_camera_convert_yuv422_to_rgb565(const uint8_t *src, pixel_format_t fmt,
                                               uint16_t src_w, uint16_t src_h,
                                               uint16_t *dst, uint16_t dst_w, uint16_t dst_h,
                                               bool mirror_h)
{
    uint32_t src_stride = (uint32_t)src_w * 2U;

    for (uint16_t dy = 0; dy < dst_h; dy++) {
        uint16_t sy = (uint16_t)(((uint32_t)dy * src_h) / dst_h);
        const uint8_t *row = src + (uint32_t)sy * src_stride;
        uint16_t *dst_row = dst + (uint32_t)dy * dst_w;

        for (uint16_t dx = 0; dx < dst_w; dx++) {
            uint16_t sx = (uint16_t)(((uint32_t)dx * src_w) / dst_w);
            const uint8_t *p = row + (uint32_t)(sx & ~1U) * 2U;
            bool odd = (sx & 1U) != 0;
            uint8_t y, u, v;

            switch (fmt) {
            case PIXEL_FMT_UYVY:
                /* BK7258 yuv_buf packs H->L (U Y0 V Y1) -> LE memory [Y1, V, Y0, U] */
                y = odd ? p[0] : p[2];
                u = p[3];
                v = p[1];
                break;
            case PIXEL_FMT_YYUV:
                /* BK7258 yuv_buf packs H->L (Y0 Y1 U V) -> LE memory [V, U, Y1, Y0] */
                y = odd ? p[2] : p[3];
                u = p[1];
                v = p[0];
                break;
            case PIXEL_FMT_UVYY:
                /* BK7258 yuv_buf packs H->L (U V Y0 Y1) -> LE memory [Y1, Y0, V, U] */
                y = odd ? p[0] : p[1];
                u = p[3];
                v = p[2];
                break;
            case PIXEL_FMT_VYUY:
                y = odd ? p[3] : p[1];
                u = p[2];
                v = p[0];
                break;
            case PIXEL_FMT_YUYV:
            default:
                /* BK7258 yuv_buf packs H->L (Y0 U Y1 V) -> LE memory [V, Y1, U, Y0] */
                y = odd ? p[1] : p[3];
                u = p[2];
                v = p[0];
                break;
            }

            uint16_t out_x = mirror_h ? (dst_w - 1U - dx) : dx;
            dst_row[out_x] = ft_yuv_to_rgb565(y, u, v);
        }
    }
}

static void ft_camera_select_resolution(const dvp_sensor_config_t *sensor,
                                        uint16_t *out_w, uint16_t *out_h)
{
    if (sensor->ppi_cap & PPI_CAP_640X480) {
        *out_w = 640;
        *out_h = 480;
    } else if (sensor->ppi_cap & PPI_CAP_480X480) {
        *out_w = 480;
        *out_h = 480;
    } else if (sensor->ppi_cap & PPI_CAP_320X240) {
        *out_w = 320;
        *out_h = 240;
    } else {
        uint16_t w = ppi_to_pixel_x(sensor->def_ppi);
        uint16_t h = ppi_to_pixel_y(sensor->def_ppi);
        if (w == 0 || h == 0) {
            /* Guard against SDK sensors (e.g. gc0308) with invalid def_ppi */
            if (sensor->ppi_cap & PPI_CAP_1280X720) {
                w = 1280;
                h = 720;
            } else {
                w = 640;
                h = 480;
            }
        }
        *out_w = w;
        *out_h = h;
    }
}

static void ft_camera_compute_preview_dims(uint16_t src_w, uint16_t src_h,
                                           uint16_t *out_pw, uint16_t *out_ph)
{
    uint16_t pw = src_w;
    uint16_t ph = src_h;

    if (pw > FT_CAM_PREVIEW_MAX_W || ph > FT_CAM_PREVIEW_MAX_H) {
        /* Preserve aspect ratio within FT_CAM_PREVIEW_MAX_W x FT_CAM_PREVIEW_MAX_H */
        if ((uint32_t)src_w * FT_CAM_PREVIEW_MAX_H >= (uint32_t)src_h * FT_CAM_PREVIEW_MAX_W) {
            pw = FT_CAM_PREVIEW_MAX_W;
            ph = (uint16_t)(((uint32_t)src_h * FT_CAM_PREVIEW_MAX_W) / src_w);
        } else {
            ph = FT_CAM_PREVIEW_MAX_H;
            pw = (uint16_t)(((uint32_t)src_w * FT_CAM_PREVIEW_MAX_H) / src_h);
        }
    }

    if (pw == 0) {
        pw = 1;
    }
    if (ph == 0) {
        ph = 1;
    }
    *out_pw = pw;
    *out_ph = ph;
}

static frame_buffer_t *ft_camera_dvp_malloc(image_format_t format, uint32_t size)
{
    (void)format;
    if (!s_cam.running) {
        return NULL;
    }

    uint32_t int_mask = rtos_enter_critical();
    if (s_cam.active_frames >= FT_CAM_MAX_ACTIVE_FRAMES) {
        rtos_exit_critical(int_mask);
        return NULL;
    }
    s_cam.active_frames++;
    rtos_exit_critical(int_mask);

    frame_buffer_t *frame = frame_buffer_display_malloc(size);
    if (frame == NULL) {
        int_mask = rtos_enter_critical();
        if (s_cam.active_frames > 0) {
            s_cam.active_frames--;
        }
        rtos_exit_critical(int_mask);
        return NULL;
    }

    return frame;
}

static void ft_camera_dvp_free(frame_buffer_t *frame)
{
    if (frame == NULL) {
        return;
    }

    frame_buffer_display_free(frame);

    uint32_t int_mask = rtos_enter_critical();
    if (s_cam.active_frames > 0) {
        s_cam.active_frames--;
    }
    rtos_exit_critical(int_mask);
}

static void ft_camera_dvp_complete(image_format_t format, frame_buffer_t *frame, int result)
{
    if (frame == NULL) {
        return;
    }

    if (result != 0 || !s_cam.running || format != IMAGE_YUV ||
        frame->frame == NULL || frame->width == 0 || frame->height == 0) {
        if (s_cam.running) {
            rtos_lock_mutex(&s_cam.info_mutex);
            s_cam.info.err_count++;
            s_cam.info.last_err = (result != 0) ? result : BK_FAIL;
            rtos_unlock_mutex(&s_cam.info_mutex);
        }
        ft_camera_dvp_free(frame);
        return;
    }

    rtos_lock_mutex(&s_cam.preview_mutex);
    if (s_cam.preview_buf != NULL && s_cam.preview_w > 0 && s_cam.preview_h > 0) {
        ft_camera_convert_yuv422_to_rgb565(frame->frame, frame->fmt,
                                           frame->width, frame->height,
                                           s_cam.preview_buf, s_cam.preview_w, s_cam.preview_h,
                                           s_cam.mirror_h);
        s_cam.preview_frame_id++;
        s_cam.preview_valid = true;
    }
    rtos_unlock_mutex(&s_cam.preview_mutex);

    ft_camera_dvp_free(frame);

    uint32_t now_ms = rtos_get_time();
    bool first_frame = false;
    bool notify_ui = false;
    char sensor_copy[FT_SENSOR_NAME_MAX_LEN];
    uint16_t width_copy = 0;
    uint16_t height_copy = 0;

    rtos_lock_mutex(&s_cam.info_mutex);
    s_cam.info.frame_count++;
    if (s_cam.info.frame_count == 1) {
        first_frame = true;
        s_cam.fps_win_start_ms = now_ms;
        s_cam.fps_win_frames = 1;
        s_cam.last_ui_notify_ms = now_ms;
        memcpy(sensor_copy, s_cam.info.sensor_name, sizeof(sensor_copy));
        width_copy = s_cam.info.width;
        height_copy = s_cam.info.height;
    } else {
        s_cam.fps_win_frames++;
        uint32_t elapsed = now_ms - s_cam.fps_win_start_ms;
        if (elapsed >= 1000) {
            s_cam.info.fps_x10 = (uint16_t)((s_cam.fps_win_frames * 10000UL) / elapsed);
            s_cam.fps_win_start_ms = now_ms;
            s_cam.fps_win_frames = 0;
        }
        if (now_ms - s_cam.last_ui_notify_ms >= 500) {
            s_cam.last_ui_notify_ms = now_ms;
            notify_ui = true;
        }
    }
    rtos_unlock_mutex(&s_cam.info_mutex);

    if (first_frame) {
        ft_manager_set_result(FT_ITEM_CAMERA, FT_STATE_PASS, BK_OK,
                              "%s %ux%u OK", sensor_copy, width_copy, height_copy);
        ft_ui_notify_update(FT_ITEM_CAMERA);
    } else if (notify_ui) {
        ft_ui_notify_update(FT_ITEM_CAMERA);
    }
}

static const bk_dvp_callback_t s_ft_dvp_cbs = {
    .malloc = ft_camera_dvp_malloc,
    .complete = ft_camera_dvp_complete,
};

static void ft_camera_fill_default_cfg(bk_dvp_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->i2c_config.id = FT_CAM_I2C_ID;
    cfg->i2c_config.scl_pin = FT_CAM_I2C_SCL_GPIO;
    cfg->i2c_config.sda_pin = FT_CAM_I2C_SDA_GPIO;
    cfg->i2c_config.baud_rate = FT_CAM_I2C_BAUD;
    cfg->i2c_config.flags = 0;
    cfg->reset_pin = FT_CAM_RST_GPIO;
    cfg->pwdn_pin = FT_CAM_PWDN_GPIO;
    cfg->io_config.data_width = SENSOR_BITS_WIDTH_8BIT;
    cfg->io_config.data_pin[0] = 32;
    cfg->io_config.data_pin[1] = 33;
    cfg->io_config.data_pin[2] = 34;
    cfg->io_config.data_pin[3] = 35;
    cfg->io_config.data_pin[4] = 36;
    cfg->io_config.data_pin[5] = 37;
    cfg->io_config.data_pin[6] = 38;
    cfg->io_config.data_pin[7] = 39;
    cfg->io_config.vsync_pin = 31;
    cfg->io_config.hsync_pin = 30;
    cfg->io_config.xclk_pin = 27;
    cfg->io_config.pclk_pin = 29;
    cfg->clk_source = MCLK_24M;
    cfg->img_format = IMAGE_YUV;
    cfg->width = 640;
    cfg->height = 480;
    cfg->fps = FPS25;
}

bk_err_t ft_camera_init(void)
{
    if (s_cam.initialized) {
        return BK_OK;
    }

    if (rtos_init_mutex(&s_cam.info_mutex) != kNoErr) {
        BK_LOGE(TAG, "init info mutex failed\r\n");
        return BK_FAIL;
    }
    if (rtos_init_mutex(&s_cam.preview_mutex) != kNoErr) {
        rtos_deinit_mutex(&s_cam.info_mutex);
        BK_LOGE(TAG, "init preview mutex failed\r\n");
        return BK_FAIL;
    }

    bk_gpio_disable_input(FT_CAM_POWER_GPIO);
    bk_gpio_enable_output(FT_CAM_POWER_GPIO);
    bk_gpio_set_output_low(FT_CAM_POWER_GPIO);

    rtos_lock_mutex(&s_cam.info_mutex);
    memset(&s_cam.info, 0, sizeof(s_cam.info));
    snprintf(s_cam.info.sensor_name, sizeof(s_cam.info.sensor_name), "None");
    s_cam.info.mirror_h = false;
    s_cam.running = false;
    s_cam.ctlr = NULL;
    s_cam.active_frames = 0;
    s_cam.preview_buf = NULL;
    s_cam.preview_valid = false;
    s_cam.preview_frame_id = 0;
    s_cam.mirror_h = false;
    s_cam.initialized = true;
    rtos_unlock_mutex(&s_cam.info_mutex);

    BK_LOGI(TAG, "camera module initialized (DVP_EN=GPIO_%d, RST=GPIO_%d)\r\n",
            FT_CAM_POWER_GPIO, FT_CAM_RST_GPIO);
    return BK_OK;
}

bk_err_t ft_camera_start(void)
{
    if (!s_cam.initialized) {
        return BK_ERR_NOT_INIT;
    }

    rtos_lock_mutex(&s_cam.info_mutex);
    bool already_running = s_cam.running;
    rtos_unlock_mutex(&s_cam.info_mutex);
    if (already_running) {
        return BK_OK;
    }

    ft_manager_set_result(FT_ITEM_CAMERA, FT_STATE_RUNNING, BK_OK, "Probing DVP camera...");

    ft_camera_power_set(true);

    bk_dvp_ctlr_config_t ctlr_cfg = {0};
    ft_camera_fill_default_cfg(&ctlr_cfg.config);
    ctlr_cfg.cbs = &s_ft_dvp_cbs;

    const dvp_sensor_config_t *sensor = bk_dvp_detect(&ctlr_cfg.config);
    if (sensor == NULL) {
        BK_LOGE(TAG, "bk_dvp_detect failed: no DVP sensor found\r\n");
        ft_camera_power_set(false);
        ft_camera_restore_shared_i2c1();

        rtos_lock_mutex(&s_cam.info_mutex);
        snprintf(s_cam.info.sensor_name, sizeof(s_cam.info.sensor_name), "NotFound");
        s_cam.info.last_err = BK_ERR_NOT_FOUND;
        rtos_unlock_mutex(&s_cam.info_mutex);

        ft_manager_set_result(FT_ITEM_CAMERA, FT_STATE_FAIL, BK_ERR_NOT_FOUND, "No DVP sensor found");
        ft_ui_notify_update(FT_ITEM_CAMERA);
        return BK_ERR_NOT_FOUND;
    }

    uint16_t cam_w = 0, cam_h = 0;
    ft_camera_select_resolution(sensor, &cam_w, &cam_h);

    ctlr_cfg.config.width = cam_w;
    ctlr_cfg.config.height = cam_h;
    ctlr_cfg.config.clk_source = sensor->clk;
    ctlr_cfg.config.fps = (sensor->def_fps != FPS0) ? sensor->def_fps : FPS25;
    ctlr_cfg.config.img_format = IMAGE_YUV;

    uint16_t pw = 0, ph = 0;
    ft_camera_compute_preview_dims(cam_w, cam_h, &pw, &ph);
    uint32_t preview_bytes = (uint32_t)pw * (uint32_t)ph * sizeof(uint16_t);

    uint16_t *pbuf = (uint16_t *)psram_malloc(preview_bytes);
    if (pbuf == NULL) {
        BK_LOGE(TAG, "psram_malloc(%u) preview buf failed\r\n", (unsigned int)preview_bytes);
        ft_camera_power_set(false);
        ft_camera_restore_shared_i2c1();
        ft_manager_set_result(FT_ITEM_CAMERA, FT_STATE_FAIL, BK_ERR_NO_MEM, "Preview OOM");
        ft_ui_notify_update(FT_ITEM_CAMERA);
        return BK_ERR_NO_MEM;
    }
    memset(pbuf, 0, preview_bytes);

    rtos_lock_mutex(&s_cam.preview_mutex);
    s_cam.preview_buf = pbuf;
    s_cam.preview_w = pw;
    s_cam.preview_h = ph;
    s_cam.preview_frame_id = 0;
    s_cam.preview_valid = false;
    rtos_unlock_mutex(&s_cam.preview_mutex);

    rtos_lock_mutex(&s_cam.info_mutex);
    snprintf(s_cam.info.sensor_name, sizeof(s_cam.info.sensor_name), "%s",
             (sensor->name != NULL) ? sensor->name : "DVP");
    s_cam.info.width = cam_w;
    s_cam.info.height = cam_h;
    s_cam.info.frame_count = 0;
    s_cam.info.err_count = 0;
    s_cam.info.fps_x10 = 0;
    s_cam.info.last_err = BK_OK;
    s_cam.info.running = true;
    s_cam.fps_win_start_ms = rtos_get_time();
    s_cam.fps_win_frames = 0;
    s_cam.last_ui_notify_ms = 0;
    s_cam.active_frames = 0;
    s_cam.running = true;
    rtos_unlock_mutex(&s_cam.info_mutex);

    avdk_err_t err = bk_camera_dvp_ctlr_new(&s_cam.ctlr, &ctlr_cfg);
    if (err != AVDK_ERR_OK || s_cam.ctlr == NULL) {
        BK_LOGE(TAG, "bk_camera_dvp_ctlr_new failed: %d\r\n", err);
        goto fail_cleanup;
    }

    err = bk_camera_open(s_cam.ctlr);
    if (err != AVDK_ERR_OK) {
        BK_LOGE(TAG, "bk_camera_open failed: %d\r\n", err);
        bk_camera_delete(s_cam.ctlr);
        s_cam.ctlr = NULL;
        /* bk_dvp_open error path calls dvp_camera_deinit -> bk_i2c_deinit(1) */
        ft_camera_restore_shared_i2c1();
        goto fail_cleanup;
    }

    BK_LOGI(TAG, "camera started: %s %ux%u (preview %ux%u)\r\n",
            s_cam.info.sensor_name, cam_w, cam_h, pw, ph);
    ft_ui_notify_update(FT_ITEM_CAMERA);
    return BK_OK;

fail_cleanup:
    s_cam.running = false;
    rtos_lock_mutex(&s_cam.info_mutex);
    s_cam.info.running = false;
    s_cam.info.last_err = err;
    rtos_unlock_mutex(&s_cam.info_mutex);

    rtos_lock_mutex(&s_cam.preview_mutex);
    if (s_cam.preview_buf != NULL) {
        psram_free(s_cam.preview_buf);
        s_cam.preview_buf = NULL;
    }
    s_cam.preview_w = 0;
    s_cam.preview_h = 0;
    s_cam.preview_valid = false;
    rtos_unlock_mutex(&s_cam.preview_mutex);

    ft_camera_power_set(false);
    ft_manager_set_result(FT_ITEM_CAMERA, FT_STATE_FAIL, (bk_err_t)err, "Camera open failed (%d)", err);
    ft_ui_notify_update(FT_ITEM_CAMERA);
    return (err != AVDK_ERR_OK) ? (bk_err_t)err : BK_FAIL;
}

bk_err_t ft_camera_stop(void)
{
    if (!s_cam.initialized) {
        return BK_ERR_NOT_INIT;
    }

    s_cam.running = false;

    if (s_cam.ctlr != NULL) {
        bk_camera_close(s_cam.ctlr);
        bk_camera_delete(s_cam.ctlr);
        s_cam.ctlr = NULL;
        /* bk_dvp_close() deinitializes I2C1 which is shared with CHSC5xxx touch */
        ft_camera_restore_shared_i2c1();
    }

    rtos_lock_mutex(&s_cam.preview_mutex);
    if (s_cam.preview_buf != NULL) {
        psram_free(s_cam.preview_buf);
        s_cam.preview_buf = NULL;
    }
    s_cam.preview_w = 0;
    s_cam.preview_h = 0;
    s_cam.preview_valid = false;
    s_cam.preview_frame_id = 0;
    rtos_unlock_mutex(&s_cam.preview_mutex);

    ft_camera_power_set(false);

    uint32_t frames = 0;
    rtos_lock_mutex(&s_cam.info_mutex);
    s_cam.info.running = false;
    frames = s_cam.info.frame_count;
    rtos_unlock_mutex(&s_cam.info_mutex);

    ft_item_result_t cur;
    if (ft_manager_get_result(FT_ITEM_CAMERA, &cur) == BK_OK && cur.state == FT_STATE_RUNNING) {
        if (frames > 0) {
            ft_manager_set_result(FT_ITEM_CAMERA, FT_STATE_PASS, BK_OK,
                                  "%s %ux%u (%u frames)",
                                  s_cam.info.sensor_name, s_cam.info.width,
                                  s_cam.info.height, (unsigned int)frames);
        } else {
            ft_manager_set_result(FT_ITEM_CAMERA, FT_STATE_FAIL, BK_ERR_TIMEOUT,
                                  "No camera frames captured");
        }
    }

    ft_ui_notify_update(FT_ITEM_CAMERA);
    BK_LOGI(TAG, "camera stopped (frames=%u)\r\n", (unsigned int)frames);
    return BK_OK;
}

bk_err_t ft_camera_set_mirror(bool mirror_h)
{
    if (!s_cam.initialized) {
        return BK_ERR_NOT_INIT;
    }

    rtos_lock_mutex(&s_cam.preview_mutex);
    bool changed = (s_cam.mirror_h != mirror_h);
    s_cam.mirror_h = mirror_h;
    if (changed && s_cam.preview_valid && s_cam.preview_buf != NULL &&
        s_cam.preview_w > 1 && s_cam.preview_h > 0) {
        /* Flip existing preview buffer horizontally in-place for immediate UI feedback */
        for (uint16_t dy = 0; dy < s_cam.preview_h; dy++) {
            uint16_t *row = s_cam.preview_buf + (uint32_t)dy * s_cam.preview_w;
            for (uint16_t dx = 0; dx < s_cam.preview_w / 2U; dx++) {
                uint16_t tmp = row[dx];
                row[dx] = row[s_cam.preview_w - 1U - dx];
                row[s_cam.preview_w - 1U - dx] = tmp;
            }
        }
        s_cam.preview_frame_id++;
    }
    rtos_unlock_mutex(&s_cam.preview_mutex);

    rtos_lock_mutex(&s_cam.info_mutex);
    s_cam.info.mirror_h = mirror_h;
    rtos_unlock_mutex(&s_cam.info_mutex);

    ft_ui_notify_update(FT_ITEM_CAMERA);
    BK_LOGI(TAG, "camera mirror_h=%d\r\n", mirror_h ? 1 : 0);
    return BK_OK;
}

bk_err_t ft_camera_get_mirror(bool *mirror_h)
{
    if (!s_cam.initialized) {
        return BK_ERR_NOT_INIT;
    }
    if (mirror_h == NULL) {
        return BK_ERR_PARAM;
    }

    rtos_lock_mutex(&s_cam.preview_mutex);
    *mirror_h = s_cam.mirror_h;
    rtos_unlock_mutex(&s_cam.preview_mutex);

    return BK_OK;
}

bk_err_t ft_camera_get_info(ft_camera_info_t *info)
{
    if (!s_cam.initialized) {
        return BK_ERR_NOT_INIT;
    }
    if (info == NULL) {
        return BK_ERR_PARAM;
    }

    rtos_lock_mutex(&s_cam.info_mutex);
    *info = s_cam.info;
    rtos_unlock_mutex(&s_cam.info_mutex);

    return BK_OK;
}

bk_err_t ft_camera_copy_preview_rgb565(uint16_t *dst_buf, uint16_t dst_w, uint16_t dst_h, uint32_t *out_frame_id)
{
    if (!s_cam.initialized) {
        return BK_ERR_NOT_INIT;
    }
    if (dst_buf == NULL || dst_w == 0 || dst_h == 0) {
        return BK_ERR_PARAM;
    }

    bk_err_t ret = BK_ERR_NOT_FOUND;

    rtos_lock_mutex(&s_cam.preview_mutex);
    if (s_cam.preview_valid && s_cam.preview_buf != NULL && s_cam.preview_w > 0 && s_cam.preview_h > 0) {
        if (dst_w == s_cam.preview_w && dst_h == s_cam.preview_h) {
            memcpy(dst_buf, s_cam.preview_buf, (size_t)dst_w * dst_h * sizeof(uint16_t));
        } else {
            for (uint16_t dy = 0; dy < dst_h; dy++) {
                uint16_t sy = (uint16_t)(((uint32_t)dy * s_cam.preview_h) / dst_h);
                const uint16_t *src_row = s_cam.preview_buf + (uint32_t)sy * s_cam.preview_w;
                uint16_t *dst_row = dst_buf + (uint32_t)dy * dst_w;
                for (uint16_t dx = 0; dx < dst_w; dx++) {
                    uint16_t sx = (uint16_t)(((uint32_t)dx * s_cam.preview_w) / dst_w);
                    dst_row[dx] = src_row[sx];
                }
            }
        }
        if (out_frame_id != NULL) {
            *out_frame_id = s_cam.preview_frame_id;
        }
        ret = BK_OK;
    }
    rtos_unlock_mutex(&s_cam.preview_mutex);

    return ret;
}
