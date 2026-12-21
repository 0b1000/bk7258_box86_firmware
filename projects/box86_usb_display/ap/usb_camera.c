#include "usb_camera.h"

#include <components/bk_camera_ctlr.h>
#include <components/cherryusb/usbd_core.h>
#include <components/dvp_camera.h>
#include <components/log.h>
#include <driver/gpio.h>
#include <driver/i2c.h>
#include <os/os.h>
#include "dvp_private.h"
#include "frame_buffer.h"
#include "spinlock.h"
#include "tp_chsc5xxx.h"
#include "usb_osd.h"

#define TAG "usb_camer"
#define CAMERA_POWER_GPIO GPIO_28
#define CAMERA_FRAME_COUNT 3
#define UVC_PROBE_SIZE 26
#define UVC_HEADER_SIZE 2
#define UVC_HEADER_EOF (1U << 1)
#define UVC_HEADER_ERROR (1U << 6)
#define UVC_HEADER_END (1U << 7)
#define PRIVACY_FRAME_INTERVAL_MS ((USB_CAMERA_INTERVAL + 9999U) / 10000U)

extern const uint8_t usb_camera_privacy_start[];
extern const uint8_t usb_camera_privacy_end[];

static beken_semaphore_t s_camera_ready;
static bool s_camera_available;
static SPINLOCK_SECTION volatile spinlock_t s_camera_lock = SPIN_LOCK_INIT;
static frame_buffer_t *s_frames[CAMERA_FRAME_COUNT];
static unsigned int s_free_frames;
static frame_buffer_t *s_ready_frame;
static frame_buffer_t *s_tx_frame;
static const uint8_t *s_tx_data;
static uint32_t s_tx_length;
static uint32_t s_tx_offset;
static uint32_t s_last_frame_ms;
static uint32_t s_last_privacy_ms;
static uint32_t s_generation;
static uint8_t s_fid;
static bool s_camera_selected;
static bool s_streaming;
static bool s_tx_busy;
static bool s_privacy_started;
static uint8_t s_usb_packet[USB_CAMERA_PACKET_SIZE] __attribute__((aligned(4)));

static const struct video_probe_and_commit_controls s_probe = {
    .hintUnion.bmHint = 1,
    .bFormatIndex = 1,
    .bFrameIndex = 1,
    .dwFrameInterval = USB_CAMERA_INTERVAL,
    .dwMaxVideoFrameSize = CONFIG_JPEG_FRAME_SIZE,
    .dwMaxPayloadTransferSize = USB_CAMERA_PACKET_SIZE,
};

_Static_assert(offsetof(struct video_probe_and_commit_controls, dwClockFrequency) == UVC_PROBE_SIZE,
               "UVC 1.0 probe layout");

static void release_frame(frame_buffer_t *frame)
{
    for (unsigned int i = 0; i < CAMERA_FRAME_COUNT; ++i) {
        if (s_frames[i] == frame) {
            s_free_frames |= 1U << i;
            break;
        }
    }
}

static frame_buffer_t *camera_alloc(image_format_t format, uint32_t size)
{
    if (format != IMAGE_MJPEG || size > CONFIG_JPEG_FRAME_SIZE) {
        return NULL;
    }
    uint32_t flags;
    frame_buffer_t *frame = NULL;
    spin_lock_irqsave(&s_camera_lock, flags);
    if (s_free_frames != 0) {
        unsigned int index = __builtin_ctz(s_free_frames);
        s_free_frames &= ~(1U << index);
        frame = s_frames[index];
        frame->length = 0;
    }
    spin_unlock_irqrestore(&s_camera_lock, flags);
    return frame;
}

static void camera_complete(image_format_t format, frame_buffer_t *frame, int status)
{
    if (frame == NULL) {
        return;
    }
    uint32_t flags;
    spin_lock_irqsave(&s_camera_lock, flags);
    uint32_t now = rtos_get_time();
    if (s_streaming && usb_osd_enabled(USB_OSD_CAMERA) && format == IMAGE_MJPEG && status == BK_OK &&
        frame->length >= 4 && frame->length <= CONFIG_JPEG_FRAME_SIZE &&
        (uint32_t)(now - s_last_frame_ms) >= 32) {
        if (s_ready_frame != NULL) {
            release_frame(s_ready_frame);
        }
        s_ready_frame = frame;
        s_last_frame_ms = now;
    } else {
        release_frame(frame);
    }
    spin_unlock_irqrestore(&s_camera_lock, flags);
}

static const bk_dvp_callback_t s_callbacks = {
    .malloc = camera_alloc,
    .complete = camera_complete,
};

static void release_tx_frame(void)
{
    if (s_tx_frame != NULL) {
        release_frame(s_tx_frame);
        s_tx_frame = NULL;
    }
    s_tx_data = NULL;
}

static void camera_send(void)
{
    if (!s_streaming || s_tx_busy) {
        return;
    }
    uint32_t flags;
    spin_lock_irqsave(&s_camera_lock, flags);
    bool enabled = usb_osd_enabled(USB_OSD_CAMERA);
    uint8_t header = UVC_HEADER_END;
    if (enabled) {
        s_privacy_started = false;
    } else {
        if (s_tx_frame != NULL) {
            /* Discard a partial live JPEG at the host before the privacy frame. */
            if (s_tx_offset != 0) {
                header |= UVC_HEADER_ERROR | UVC_HEADER_EOF;
            }
            release_tx_frame();
        }
        if (s_ready_frame != NULL) {
            release_frame(s_ready_frame);
            s_ready_frame = NULL;
        }
    }
    if (s_tx_data == NULL && !(header & UVC_HEADER_ERROR)) {
        if (enabled && s_ready_frame != NULL) {
            s_tx_frame = s_ready_frame;
            s_ready_frame = NULL;
            s_tx_data = s_tx_frame->frame;
            s_tx_length = s_tx_frame->length;
        } else if (!enabled) {
            uint32_t now = rtos_get_time();
            if (!s_privacy_started || now - s_last_privacy_ms >= PRIVACY_FRAME_INTERVAL_MS) {
                s_tx_data = usb_camera_privacy_start;
                s_tx_length = usb_camera_privacy_end - usb_camera_privacy_start;
                s_last_privacy_ms = now;
                s_privacy_started = true;
            }
        }
        if (s_tx_data != NULL) {
            s_tx_offset = 0;
            s_fid ^= 1;
        }
    }
    uint32_t size = 0;
    const uint8_t *src = NULL;
    uint32_t next_offset = 0;
    bool finishing = false;
    uint8_t packet_header = header | s_fid;
    if (s_tx_data != NULL) {
        size = s_tx_length - s_tx_offset;
        if (size > sizeof(s_usb_packet) - UVC_HEADER_SIZE) {
            size = sizeof(s_usb_packet) - UVC_HEADER_SIZE;
        } else {
            packet_header |= UVC_HEADER_EOF;
        }
        src = s_tx_data + s_tx_offset;
        next_offset = s_tx_offset + size;
        finishing = (next_offset == s_tx_length);
    }
    /* Keep s_tx_frame checked out while copying outside the lock; DVP callbacks
     * only touch s_free_frames and s_ready_frame. */
    spin_unlock_irqrestore(&s_camera_lock, flags);

    s_usb_packet[0] = UVC_HEADER_SIZE;
    s_usb_packet[1] = packet_header;
    if (size != 0) {
        memcpy(s_usb_packet + UVC_HEADER_SIZE, src, size);
    }
    int ret = usbd_ep_start_write(USB_CAMERA_EP, s_usb_packet, size + UVC_HEADER_SIZE);

    spin_lock_irqsave(&s_camera_lock, flags);
    if (ret == 0) {
        s_tx_busy = true;
        s_tx_offset = next_offset;
        if (finishing) {
            release_tx_frame();
        }
    }
    spin_unlock_irqrestore(&s_camera_lock, flags);
}

static void camera_in(uint8_t ep, uint32_t size)
{
    (void)ep;
    (void)size;
    s_tx_busy = false;
    camera_send();
}

static void set_stream(bool active)
{
    if (s_camera_ready == NULL || s_streaming == active) {
        return;
    }
    uint32_t flags;
    spin_lock_irqsave(&s_camera_lock, flags);
    s_streaming = active;
    ++s_generation;
    s_last_frame_ms = rtos_get_time() - 32;
    s_privacy_started = false;
    release_tx_frame();
    if (s_ready_frame != NULL) {
        release_frame(s_ready_frame);
        s_ready_frame = NULL;
    }
    spin_unlock_irqrestore(&s_camera_lock, flags);
    rtos_set_semaphore(&s_camera_ready);
    camera_send();
}

static void camera_event(uint8_t event, void *arg)
{
    const struct usb_interface_descriptor *intf = arg;
    switch (event) {
    case USBD_EVENT_RESET:
    case USBD_EVENT_DISCONNECTED:
    case USBD_EVENT_CONFIGURED:
        s_camera_selected = false;
        s_tx_busy = false;
        set_stream(false);
        break;
    case USBD_EVENT_SUSPEND:
        set_stream(false);
        break;
    case USBD_EVENT_RESUME:
        set_stream(s_camera_selected);
        break;
    case USBD_EVENT_SET_INTERFACE:
        if (intf != NULL && intf->bInterfaceNumber == USB_CAMERA_STREAM_INTERFACE) {
            s_camera_selected = intf->bAlternateSetting == 1;
            if (!s_camera_selected) {
                s_tx_busy = false;
            }
            set_stream(s_camera_selected);
        }
        break;
    default:
        break;
    }
}

static int camera_control(struct usb_setup_packet *setup, uint8_t **data, uint32_t *len)
{
    if (setup->wIndex != USB_CAMERA_CONTROL_INTERFACE ||
        setup->wValue != (VIDEO_VC_REQUEST_ERROR_CODE_CONTROL << 8)) {
        return -1;
    }
    if (setup->bRequest == VIDEO_REQUEST_GET_CUR || setup->bRequest == VIDEO_REQUEST_GET_INFO) {
        (*data)[0] = setup->bRequest == VIDEO_REQUEST_GET_INFO ? 1 : 0;
        *len = 1;
        return 0;
    }
    return -1;
}

static int camera_stream_control(struct usb_setup_packet *setup, uint8_t **data, uint32_t *len)
{
    if (setup->wIndex != USB_CAMERA_STREAM_INTERFACE ||
        (setup->wValue != (VIDEO_VS_PROBE_CONTROL << 8) &&
         setup->wValue != (VIDEO_VS_COMMIT_CONTROL << 8))) {
        return -1;
    }
    switch (setup->bRequest) {
    case VIDEO_REQUEST_SET_CUR:
        // There is one advertised format and interval. Some UVC 1.1 hosts use a longer request.
        return setup->wLength >= UVC_PROBE_SIZE &&
               ((*data)[2] <= 1 && (*data)[3] <= 1) ? 0 : -1;
    case VIDEO_REQUEST_GET_CUR:
    case VIDEO_REQUEST_GET_MIN:
    case VIDEO_REQUEST_GET_MAX:
    case VIDEO_REQUEST_GET_DEF:
        *data = (uint8_t *)&s_probe;
        *len = UVC_PROBE_SIZE;
        return 0;
    case VIDEO_REQUEST_GET_RES:
        memset(*data, 0, UVC_PROBE_SIZE);
        *len = UVC_PROBE_SIZE;
        return 0;
    case VIDEO_REQUEST_GET_INFO:
        (*data)[0] = 3;
        *len = 1;
        return 0;
    case VIDEO_REQUEST_GET_LEN:
        (*data)[0] = UVC_PROBE_SIZE;
        (*data)[1] = 0;
        *len = 2;
        return 0;
    default:
        return -1;
    }
}

static struct usbd_interface s_camera_control = { .class_interface_handler = camera_control };
static struct usbd_interface s_camera_stream = {
    .class_interface_handler = camera_stream_control,
    .notify_handler = camera_event,
};
static struct usbd_endpoint s_camera_in = { .ep_addr = USB_CAMERA_EP, .ep_cb = camera_in };

void usb_camera_register(void)
{
    usbd_add_interface(&s_camera_control);
    usbd_add_interface(&s_camera_stream);
    usbd_add_endpoint(&s_camera_in);
}

static void restore_touch_bus(void)
{
    const i2c_config_t cfg = { .baud_rate = I2C_BAUD_RATE_400KHZ, .addr_mode = I2C_ADDR_MODE_7BIT };
    BK_LOG_ON_ERR(bk_i2c_init(BSP_TP_CHSC5XXX_I2C_ID, &cfg));
}

static const bk_dvp_config_t s_dvp_config = {
    .i2c_config = { .id = I2C_ID_1, .scl_pin = 0, .sda_pin = 1, .baud_rate = I2C_BAUD_RATE_400KHZ },
    .reset_pin = GPIO_50,
    .pwdn_pin = 0xff,
    .io_config = {
        .data_width = SENSOR_BITS_WIDTH_8BIT,
        .data_pin = {32, 33, 34, 35, 36, 37, 38, 39},
        .vsync_pin = 31, .hsync_pin = 30, .xclk_pin = 27, .pclk_pin = 29,
    },
    .clk_source = MCLK_24M,
    .img_format = IMAGE_MJPEG,
    .width = USB_CAMERA_WIDTH,
    .height = USB_CAMERA_HEIGHT,
    .fps = FPS30,
};

static const dvp_sensor_config_t *camera_detect(bk_dvp_config_t *cfg)
{
    bk_gpio_set_output_high(CAMERA_POWER_GPIO);
    rtos_delay_milliseconds(20);
    box86_touch_bus_lock();
    return bk_dvp_detect(cfg);
}

static void camera_end_probe(bk_dvp_config_t *cfg)
{
#ifndef CONFIG_GPIO_DEFAULT_SET_SUPPORT
    dvp_camera_io_deinit(&cfg->io_config);
#else
    (void)cfg;
#endif
    dvp_camera_mclk_disable();
    bk_gpio_set_output_low(CAMERA_POWER_GPIO);
    restore_touch_bus();
    box86_touch_bus_unlock();
}

static bk_camera_ctlr_handle_t camera_open(void)
{
    bk_dvp_ctlr_config_t cfg = { .config = s_dvp_config, .cbs = &s_callbacks };

    bk_camera_ctlr_handle_t handle = NULL;
    const dvp_sensor_config_t *sensor = camera_detect(&cfg.config);
    if (sensor != NULL && (sensor->ppi_cap & PPI_CAP_1280X720)) {
        cfg.config.clk_source = sensor->clk;
        if (!(sensor->fps_cap & FPS30)) {
            cfg.config.fps = sensor->def_fps;
        }
        if (bk_camera_dvp_ctlr_new(&handle, &cfg) == AVDK_ERR_OK &&
            bk_camera_open(handle) == AVDK_ERR_OK) {
            box86_touch_bus_unlock();
            BK_LOGI(TAG, "Camera started: %s %ux%u MJPEG\r\n", sensor->name, USB_CAMERA_WIDTH, USB_CAMERA_HEIGHT);
            return handle;
        }
        if (handle != NULL) {
            bk_camera_delete(handle);
        }
    }
    camera_end_probe(&cfg.config);
    BK_LOGE(TAG, "Camera open failed, sensor=%s\r\n", sensor != NULL ? sensor->name : "none");
    return NULL;
}

static void camera_worker(beken_thread_arg_t arg)
{
    (void)arg;
    bk_camera_ctlr_handle_t handle = NULL;
    uint32_t opened = 0;
    for (;;) {
        uint32_t flags;
        spin_lock_irqsave(&s_camera_lock, flags);
        bool active = s_streaming && usb_osd_enabled(USB_OSD_CAMERA);
        uint32_t generation = s_generation;
        spin_unlock_irqrestore(&s_camera_lock, flags);
        if (handle != NULL && (!active || generation != opened)) {
            box86_touch_bus_lock();
            bk_camera_close(handle);
            bk_camera_delete(handle);
            restore_touch_bus();
            box86_touch_bus_unlock();
            bk_gpio_set_output_low(CAMERA_POWER_GPIO);
            handle = NULL;
        }
        if (active && handle == NULL) {
            handle = camera_open();
            opened = generation;
        }
        rtos_get_semaphore(&s_camera_ready, active && handle == NULL ? 1000 : 50);
    }
}

bool usb_camera_available(void)
{
    return __atomic_load_n(&s_camera_available, __ATOMIC_ACQUIRE);
}

bk_err_t usb_camera_init(void)
{
    BK_RETURN_ON_ERR(bk_gpio_enable_output(CAMERA_POWER_GPIO));
    BK_RETURN_ON_ERR(bk_gpio_set_output_low(CAMERA_POWER_GPIO));

    bk_dvp_config_t cfg = s_dvp_config;
    const dvp_sensor_config_t *sensor = camera_detect(&cfg);
    camera_end_probe(&cfg);
    if (sensor == NULL || !(sensor->ppi_cap & PPI_CAP_1280X720)) {
        BK_LOGI(TAG, "No supported camera detected\r\n");
        return BK_OK;
    }

    BK_RETURN_ON_ERR(rtos_init_semaphore(&s_camera_ready, 1));
    bk_err_t ret = BK_ERR_NO_MEM;
    for (unsigned int i = 0; i < CAMERA_FRAME_COUNT; ++i) {
        s_frames[i] = frame_buffer_encode_malloc(CONFIG_JPEG_FRAME_SIZE);
        if (s_frames[i] == NULL) {
            goto failed;
        }
        s_free_frames |= 1U << i;
    }
    ret = rtos_create_thread(NULL, BEKEN_DEFAULT_WORKER_PRIORITY, "usb_camera", camera_worker, 3072, NULL);
    if (ret == BK_OK) {
        __atomic_store_n(&s_camera_available, true, __ATOMIC_RELEASE);
        return BK_OK;
    }
failed:
    for (unsigned int i = 0; i < CAMERA_FRAME_COUNT; ++i) {
        if (s_frames[i] != NULL) {
            frame_buffer_encode_free(s_frames[i]);
            s_frames[i] = NULL;
        }
    }
    s_free_frames = 0;
    rtos_deinit_semaphore(&s_camera_ready);
    return ret;
}
