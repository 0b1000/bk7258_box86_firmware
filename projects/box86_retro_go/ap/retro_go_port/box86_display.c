#include "box86_display.h"

#include <stdbool.h>
#include <string.h>

#include <components/bk_display.h>
#include <components/log.h>
#include <os/os.h>

#include "frame_buffer.h"
#include "input/box86_input.h"
#include "lcd_backlight.h"
#include "lcd_box86.h"

#define TAG "retro_lcd"
#define FRAME_BYTES (BOX86_LCD_WIDTH * BOX86_LCD_HEIGHT * sizeof(uint16_t))
#define FRAME_COUNT 2U

static bk_display_ctlr_handle_t s_display;
static frame_buffer_t *s_canvas;
static frame_buffer_t *s_frames[FRAME_COUNT];
static beken_mutex_t s_draw_lock;
static beken_semaphore_t s_wake;
static beken_semaphore_t s_stopped;
static unsigned int s_busy;
static bool s_dirty;
static bool s_running;
static struct {
    int x;
    int y;
    int width;
    size_t length;
    size_t offset;
} s_window;

static frame_buffer_t *allocate_frame(void)
{
    frame_buffer_t *frame = frame_buffer_display_malloc(FRAME_BYTES);
    if (frame != NULL) {
        frame->width = BOX86_LCD_WIDTH;
        frame->height = BOX86_LCD_HEIGHT;
        frame->fmt = PIXEL_FMT_RGB565;
        frame->length = FRAME_BYTES;
    }
    return frame;
}

static bk_err_t retire_frame(void *arg)
{
    for (unsigned int i = 0; i < FRAME_COUNT; ++i) {
        if (s_frames[i] == arg) {
            __atomic_fetch_and(&s_busy, ~(1U << i), __ATOMIC_RELEASE);
            if (__atomic_load_n(&s_running, __ATOMIC_ACQUIRE))
                rtos_set_semaphore(&s_wake);
            break;
        }
    }
    return BK_OK;
}

static frame_buffer_t *take_free_frame(void)
{
    unsigned int busy = __atomic_load_n(&s_busy, __ATOMIC_ACQUIRE);

    // Only the display worker reserves frames. The SDK callback releases them.
    for (unsigned int i = 0; i < FRAME_COUNT; ++i) {
        unsigned int bit = 1U << i;
        if ((busy & bit) == 0U) {
            __atomic_fetch_or(&s_busy, bit, __ATOMIC_RELAXED);
            return s_frames[i];
        }
    }
    return NULL;
}

static void display_worker(beken_thread_arg_t arg)
{
    (void)arg;

    while (rtos_get_semaphore(&s_wake, BEKEN_WAIT_FOREVER) == BK_OK &&
           __atomic_load_n(&s_running, __ATOMIC_ACQUIRE)) {
        if (!__atomic_exchange_n(&s_dirty, false, __ATOMIC_ACQ_REL))
            continue;

        frame_buffer_t *frame = take_free_frame();
        if (frame == NULL) {
            // A return from the LCD driver wakes the worker to try the newest canvas.
            __atomic_store_n(&s_dirty, true, __ATOMIC_RELEASE);
            continue;
        }

        box86_display_begin();
        memcpy(frame->frame, s_canvas->frame, FRAME_BYTES);
        box86_display_end();
        box86_input_draw_overlay((uint16_t *)frame->frame, BOX86_LCD_WIDTH);
        bk_err_t result = bk_display_flush(s_display, frame, retire_frame);
        if (result != BK_OK) {
            retire_frame(frame);
            BK_LOGW(TAG, "LCD submission failed: %d\r\n", result);
        }
    }

    rtos_set_semaphore(&s_stopped);
    rtos_delete_thread(NULL);
}

static void free_display_buffers(void)
{
    for (unsigned int i = 0; i < FRAME_COUNT; ++i) {
        if (s_frames[i] != NULL) {
            frame_buffer_display_free(s_frames[i]);
            s_frames[i] = NULL;
        }
    }
    if (s_canvas != NULL) {
        frame_buffer_display_free(s_canvas);
        s_canvas = NULL;
    }
    s_busy = 0;
}

bk_err_t box86_display_init(void)
{
    if (s_display != NULL)
        return BK_OK;

    const bk_lcd_backlight_config_t backlight =
        BK_LCD_BACKLIGHT_DEFAULT_PWM_CONFIG(GPIO_7, PWM_ID_1);
    bk_display_rgb_ctlr_config_t config = {
        .lcd_device = &lcd_device_box86,
        .clk_pin = -1,
        .cs_pin = -1,
        .sda_pin = -1,
        .rst_pin = -1,
    };

    bk_err_t result = bk_lcd_backlight_init(&backlight);
    if (result != BK_OK)
        return result;

    result = rtos_init_recursive_mutex(&s_draw_lock);
    if (result != BK_OK)
        goto deinit_backlight;
    result = rtos_init_semaphore_ex(&s_wake, 1, 0);
    if (result != BK_OK)
        goto deinit_draw_lock;
    result = rtos_init_semaphore_ex(&s_stopped, 1, 0);
    if (result != BK_OK)
        goto deinit_wake;

    BK_LOGI(TAG, "Allocating %u RGB565 buffers (%u bytes each)\r\n",
            FRAME_COUNT + 1U, (unsigned)FRAME_BYTES);
    result = BK_ERR_NO_MEM;
    s_canvas = allocate_frame();
    if (s_canvas == NULL)
        goto free_frames;
    memset(s_canvas->frame, 0, FRAME_BYTES);
    for (unsigned int i = 0; i < FRAME_COUNT; ++i) {
        s_frames[i] = allocate_frame();
        if (s_frames[i] == NULL)
            goto free_frames;
    }

    BK_LOGI(TAG, "Opening RGB controller\r\n");
    result = bk_display_rgb_new(&s_display, &config);
    if (result != BK_OK)
        goto free_frames;
    result = bk_display_open(s_display);
    if (result != BK_OK)
        goto delete_display;

    __atomic_store_n(&s_running, true, __ATOMIC_RELEASE);
    result = rtos_create_thread(NULL, BEKEN_DEFAULT_WORKER_PRIORITY, "retro_lcd",
                                display_worker, 2048, 0);
    if (result == BK_OK) {
        BK_LOGI(TAG, "RGB controller and display worker ready\r\n");
        box86_display_refresh();
        return BK_OK;
    }

    __atomic_store_n(&s_running, false, __ATOMIC_RELEASE);
    bk_display_close(s_display);
delete_display:
    bk_display_delete(s_display);
free_frames:
    s_display = NULL;
    free_display_buffers();
    rtos_deinit_semaphore(&s_stopped);
deinit_wake:
    rtos_deinit_semaphore(&s_wake);
deinit_draw_lock:
    rtos_deinit_recursive_mutex(&s_draw_lock);
deinit_backlight:
    bk_lcd_backlight_deinit();
    BK_LOGE(TAG, "LCD initialization failed: %d\r\n", result);
    return result;
}

void box86_display_deinit(void)
{
    if (s_display == NULL)
        return;

    __atomic_store_n(&s_running, false, __ATOMIC_RELEASE);
    rtos_set_semaphore(&s_wake);
    rtos_get_semaphore(&s_stopped, BEKEN_WAIT_FOREVER);

    bk_lcd_backlight_deinit();
    bk_display_close(s_display);
    bk_display_delete(s_display);
    s_display = NULL;
    free_display_buffers();
    rtos_deinit_semaphore(&s_stopped);
    rtos_deinit_semaphore(&s_wake);
    rtos_deinit_recursive_mutex(&s_draw_lock);
}

void box86_display_begin(void)
{
    rtos_lock_recursive_mutex(&s_draw_lock);
}

void box86_display_end(void)
{
    rtos_unlock_recursive_mutex(&s_draw_lock);
}

void box86_display_set_window(int x, int y, int width, int height)
{
    s_window.x = x;
    s_window.y = y;
    s_window.width = width;
    s_window.length = width > 0 && height > 0 ? (size_t)width * height : 0;
    s_window.offset = 0;
}

void box86_display_write_be(const uint16_t *pixels, size_t count)
{
    uint16_t *canvas = (uint16_t *)s_canvas->frame;

    while (count > 0 && s_window.offset < s_window.length) {
        size_t x_offset = s_window.offset % (size_t)s_window.width;
        size_t span = (size_t)s_window.width - x_offset;
        if (span > count)
            span = count;

        int x = s_window.x + (int)x_offset;
        int y = s_window.y + (int)(s_window.offset / (size_t)s_window.width);
        if (y >= 0 && y < BOX86_LCD_HEIGHT) {
            // The upstream LCD driver supplies network-order RGB565 words.
            for (size_t i = 0; i < span; ++i, ++x) {
                if (x >= 0 && x < BOX86_LCD_WIDTH)
                    canvas[(size_t)y * BOX86_LCD_WIDTH + x] = __builtin_bswap16(pixels[i]);
            }
        }

        s_window.offset += span;
        pixels += span;
        count -= span;
    }
}

void box86_display_refresh(void)
{
    if (__atomic_load_n(&s_running, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&s_dirty, true, __ATOMIC_RELEASE);
        rtos_set_semaphore(&s_wake);
    }
}

void box86_display_set_backlight(int percent)
{
    if (percent <= 0) {
        bk_lcd_backlight_off();
        return;
    }
    if (percent > 100)
        percent = 100;
    bk_lcd_backlight_set_brightness((uint8_t)percent);
    if (!bk_lcd_backlight_is_on())
        bk_lcd_backlight_on();
}
