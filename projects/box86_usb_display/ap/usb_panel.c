#include "usb_panel.h"

#include <string.h>

#include <components/bk_display.h>
#include <components/log.h>
#include <os/os.h>
#include "frame_buffer.h"
#include "lcd_backlight.h"
#include "lcd_box86.h"
#include "spinlock.h"
#include "usb_display.h"
#include "usb_osd.h"

#define TAG "usb_panel"
#define USB_PANEL_BUFFER_COUNT 4U
#define USB_PANEL_LINK_ACTIVE 1U
#define USB_PANEL_LINK_GENERATION_STEP 2U
#define USB_PANEL_BUS_SAMPLE_MS 20U
#define USB_PANEL_BUS_TIMEOUT_MS 250U

struct panel_message {
    frame_buffer_t *frame;
    uint32_t generation;
};

static bk_display_ctlr_handle_t s_display;
static beken_queue_t s_ready_frames;
static frame_buffer_t *s_frames[USB_PANEL_BUFFER_COUNT];
static uint8_t s_frame_refs[USB_PANEL_BUFFER_COUNT];
static SPINLOCK_SECTION volatile spinlock_t s_frame_lock = SPIN_LOCK_INIT;
/* The USB event handler writes the active bit and the session generation together. */
static uint32_t s_link_state;

static unsigned int panel_frame_index(const uint8_t *pixels)
{
    for (unsigned int i = 0; i < USB_PANEL_BUFFER_COUNT; ++i) {
        if (s_frames[i]->frame == pixels) {
            return i;
        }
    }
    return USB_PANEL_BUFFER_COUNT;
}

uint8_t *usb_panel_acquire(void)
{
    uint8_t *pixels = NULL;
    uint32_t flags;
    spin_lock_irqsave(&s_frame_lock, flags);
    for (unsigned int i = 0; i < USB_PANEL_BUFFER_COUNT; ++i) {
        if (s_frame_refs[i] == 0U) {
            s_frame_refs[i] = 1;
            pixels = s_frames[i]->frame;
            break;
        }
    }
    spin_unlock_irqrestore(&s_frame_lock, flags);
    return pixels;
}

void usb_panel_release(uint8_t *pixels)
{
    unsigned int i = panel_frame_index(pixels);
    if (i < USB_PANEL_BUFFER_COUNT) {
        uint32_t flags;
        spin_lock_irqsave(&s_frame_lock, flags);
        if (s_frame_refs[i] > 0) {
            --s_frame_refs[i];
        }
        spin_unlock_irqrestore(&s_frame_lock, flags);
    }
}

void usb_panel_submit(uint8_t *pixels)
{
    unsigned int i = panel_frame_index(pixels);
    if (i == USB_PANEL_BUFFER_COUNT) {
        return;
    }
    struct panel_message msg = {
        .frame = s_frames[i],
        .generation = __atomic_load_n(&s_link_state, __ATOMIC_ACQUIRE) & ~USB_PANEL_LINK_ACTIVE,
    };
    if (rtos_push_to_queue(&s_ready_frames, &msg, BEKEN_NO_WAIT) != BK_OK) {
        usb_panel_release(pixels);
    }
}

static bk_err_t panel_frame_retired(void *arg)
{
    const frame_buffer_t *frame = arg;
    usb_panel_release(frame->frame);
    return BK_OK;
}

void usb_panel_refresh(void)
{
    struct panel_message msg = {0};
    rtos_push_to_queue(&s_ready_frames, &msg, BEKEN_NO_WAIT);
}

void usb_panel_set_link_active(bool active)
{
    uint32_t state = __atomic_load_n(&s_link_state, __ATOMIC_RELAXED);
    uint32_t next = (state & ~USB_PANEL_LINK_ACTIVE) | (active ? USB_PANEL_LINK_ACTIVE : 0);
    if (state != next) {
        __atomic_store_n(&s_link_state, next, __ATOMIC_RELEASE);
        usb_panel_refresh();
    }
}

void usb_panel_reset_link(void)
{
    uint32_t state = __atomic_load_n(&s_link_state, __ATOMIC_RELAXED);
    uint32_t next = (state & ~USB_PANEL_LINK_ACTIVE) + USB_PANEL_LINK_GENERATION_STEP;
    __atomic_store_n(&s_link_state, next, __ATOMIC_RELEASE);
    usb_panel_refresh();
}

static bool panel_present(frame_buffer_t *frame)
{
    unsigned int index = panel_frame_index(frame->frame);
    uint32_t flags;
    spin_lock_irqsave(&s_frame_lock, flags);
    ++s_frame_refs[index];
    spin_unlock_irqrestore(&s_frame_lock, flags);

    bk_err_t ret = bk_display_flush(s_display, frame, panel_frame_retired);
    if (ret != BK_OK) {
        usb_panel_release(frame->frame);
        BK_LOGE(TAG, "LCD frame submission failed: %d\n", ret);
    }
    return ret == BK_OK;
}

static void panel_worker(beken_thread_arg_t arg)
{
    (void)arg;
    struct panel_message last_host = {0};
    frame_buffer_t *presented_host = NULL;
    uint32_t presented_state = 0;
    uint32_t sampled_link_state = 0;
    uint32_t last_bus_sample_ms = 0;
    uint32_t last_bus_activity_ms = 0;
    uint16_t last_bus_frame = 0;

    for (;;) {
        struct panel_message msg = {0};
        rtos_pop_from_queue(&s_ready_frames, &msg, 50);
        uint32_t link_state = __atomic_load_n(&s_link_state, __ATOMIC_ACQUIRE);
        uint32_t generation = link_state & ~USB_PANEL_LINK_ACTIVE;
        if (last_host.frame != NULL && last_host.generation != generation) {
            presented_host = NULL;
            usb_panel_release(last_host.frame->frame);
            last_host.frame = NULL;
        }
        if (msg.frame != NULL) {
            if (msg.generation != generation) {
                usb_panel_release(msg.frame->frame);
            } else {
                if (last_host.frame != NULL) {
                    usb_panel_release(last_host.frame->frame);
                }
                last_host = msg;
            }
        }
        uint32_t state = usb_osd_state();
        bool menu_open = (state & USB_OSD_MENU_OPEN) != 0;
        bool link_active = (link_state & USB_PANEL_LINK_ACTIVE) != 0;
        if (link_active) {
            uint32_t now = rtos_get_time();
            bool new_sample = sampled_link_state != link_state;
            if (new_sample || now - last_bus_sample_ms >= USB_PANEL_BUS_SAMPLE_MS) {
                /* The frame number advances with SOFs even when the host sends no pixels.
                 * A physical unplug does not always produce a device interrupt. */
                uint16_t bus_frame = usb_display_bus_frame();
                if (new_sample || bus_frame != last_bus_frame) {
                    last_bus_activity_ms = now;
                    last_bus_frame = bus_frame;
                }
                last_bus_sample_ms = now;
            }
            link_active = now - last_bus_activity_ms < USB_PANEL_BUS_TIMEOUT_MS;
        }
        sampled_link_state = link_state;
        if (!menu_open) {
            state = link_active ? USB_OSD_WAITING_FOR_FRAME : 0;
        }
        if (!menu_open && link_active && last_host.frame != NULL) {
            if (presented_host != last_host.frame &&
                link_state == __atomic_load_n(&s_link_state, __ATOMIC_ACQUIRE) &&
                panel_present(last_host.frame)) {
                presented_host = last_host.frame;
                presented_state = UINT32_MAX;
            }
        } else if (state != presented_state) {
            uint8_t *pixels = usb_panel_acquire();
            if (pixels != NULL) {
                frame_buffer_t *local = s_frames[panel_frame_index(pixels)];
                usb_osd_draw((uint16_t *)pixels, state);
                if (panel_present(local)) {
                    presented_host = NULL;
                    presented_state = state;
                }
                usb_panel_release(pixels);
            }
        }
    }
}

bk_err_t usb_panel_init(void)
{
    if (s_display != NULL) {
        return BK_OK;
    }
    if (lcd_device_box86.width != USB_PANEL_WIDTH ||
        lcd_device_box86.height != USB_PANEL_HEIGHT ||
        lcd_device_box86.src_fmt != PIXEL_FMT_RGB565) {
        return BK_ERR_PARAM;
    }
    const bk_lcd_backlight_config_t backlight =
        BK_LCD_BACKLIGHT_DEFAULT_PWM_CONFIG(GPIO_7, PWM_ID_1);
    bk_display_rgb_ctlr_config_t display_config = {
        .lcd_device = &lcd_device_box86,
        .clk_pin = -1,
        .cs_pin = -1,
        .sda_pin = -1,
        .rst_pin = -1,
    };
    bk_err_t ret = bk_lcd_backlight_init(&backlight);
    if (ret != BK_OK) {
        return ret;
    }

    ret = rtos_init_queue(&s_ready_frames, "usb_lcd_frames",
                          sizeof(struct panel_message), USB_PANEL_BUFFER_COUNT + 1U);
    if (ret != BK_OK) {
        goto deinit_backlight;
    }

    for (unsigned int i = 0; i < USB_PANEL_BUFFER_COUNT; ++i) {
        frame_buffer_t *frame = frame_buffer_display_malloc(USB_PANEL_FRAME_SIZE);
        if (frame == NULL) {
            ret = BK_ERR_NO_MEM;
            goto free_frames;
        }
        frame->width = USB_PANEL_WIDTH;
        frame->height = USB_PANEL_HEIGHT;
        frame->fmt = PIXEL_FMT_RGB565;
        frame->length = USB_PANEL_FRAME_SIZE;
        s_frames[i] = frame;
    }

    ret = bk_display_rgb_new(&s_display, &display_config);
    if (ret != BK_OK) {
        goto free_frames;
    }
    ret = bk_display_open(s_display);
    if (ret != BK_OK) {
        goto delete_display;
    }

    frame_buffer_t *initial_frame = s_frames[0];
    s_frame_refs[0] = 1;
    usb_osd_draw((uint16_t *)initial_frame->frame, 0);
    ret = bk_display_flush(s_display, initial_frame, panel_frame_retired);
    if (ret != BK_OK) {
        goto close_display;
    }
    rtos_delay_milliseconds(100);
    ret = bk_lcd_backlight_on();
    if (ret != BK_OK) {
        goto close_display;
    }

    ret = rtos_create_thread(NULL, BEKEN_DEFAULT_WORKER_PRIORITY,
                             "usb_lcd", panel_worker, 2048, NULL);
    if (ret == BK_OK) {
        return BK_OK;
    }

close_display:
    bk_display_close(s_display);
delete_display:
    bk_display_delete(s_display);
    s_display = NULL;
free_frames:
    for (unsigned int i = 0; i < USB_PANEL_BUFFER_COUNT; ++i) {
        if (s_frames[i] != NULL) {
            frame_buffer_display_free(s_frames[i]);
            s_frames[i] = NULL;
        }
    }
    memset(s_frame_refs, 0, sizeof(s_frame_refs));
    rtos_deinit_queue(&s_ready_frames);
deinit_backlight:
    bk_lcd_backlight_deinit();
    return ret;
}
