#include "box86_display.h"

#include <stdbool.h>
#include <string.h>

#include <FreeRTOS.h>
#include <task.h>
#include <components/bk_display.h>
#include <components/log.h>
#include <driver/aon_rtc.h>
#include <driver/dma2d.h>
#include <os/mem.h>
#include <os/os.h>

#include "frame_buffer.h"
#include "input/box86_input.h"
#include "lcd_backlight.h"
#include "lcd_box86.h"
#include "spinlock.h"

#define TAG "retro_lcd"
#define FRAME_BYTES (BOX86_LCD_WIDTH * BOX86_LCD_HEIGHT * sizeof(uint16_t))
#define OVERLAY_HEIGHT (BOX86_LCD_HEIGHT - BOX86_INPUT_OVERLAY_Y)
#define OVERLAY_BYTES (BOX86_LCD_WIDTH * OVERLAY_HEIGHT * sizeof(uint16_t))
#define FRAME_COUNT 4U
#define DISPLAY_WORKER_STACK_BYTES 2048U
#define DISPLAY_WORKER_NATIVE_PRIO (configMAX_PRIORITIES - 1 - 2)

typedef enum {
    FRAME_FREE = 0,
    FRAME_DRAWING,
    FRAME_PENDING,
    FRAME_IN_FLIGHT,
} frame_state_t;

static bk_display_ctlr_handle_t s_display;
static frame_buffer_t *s_frames[FRAME_COUNT];
static frame_buffer_t *s_overlay_frame;
static frame_state_t s_frame_state[FRAME_COUNT];
static uint32_t s_frame_overlay_gen[FRAME_COUNT];
static uint32_t s_frame_content_seq[FRAME_COUNT];

static SPINLOCK_SECTION volatile spinlock_t s_state_lock = SPIN_LOCK_INIT;
static beken_mutex_t s_draw_lock;
static beken_mutex_t s_dma2d_lock;
static beken_semaphore_t s_dma2d_done;
static beken_semaphore_t s_retire_sem;
static beken_semaphore_t s_wake;
static beken_semaphore_t s_stopped;

static StackType_t s_worker_stack[DISPLAY_WORKER_STACK_BYTES / sizeof(StackType_t)];
static StaticTask_t s_worker_tcb;

static unsigned int s_in_flight;
static int s_pending_idx = -1;
static int s_presented_idx = -1;
static int s_draw_idx = -1;
static unsigned int s_begin_depth;
static bool s_draw_sync_requested;
static uint32_t s_content_seq;
static uint32_t s_overlay_gen = 1;
static uint32_t s_overlay_rendered_gen;
static bool s_idle_overlay_dirty;
static bool s_fullscreen;
static bool s_drawing_active;
static bool s_running;

static inline int active_visible_height(void)
{
    return __atomic_load_n(&s_fullscreen, __ATOMIC_ACQUIRE) ? BOX86_LCD_HEIGHT : BOX86_LCD_VISIBLE_HEIGHT;
}
static bool s_dma2d_ready;
static bool s_async_dma2d_active;
static int64_t s_async_dma2d_t0;

static uint32_t s_stat_submit;
static uint32_t s_stat_flush;
static uint32_t s_stat_retire;
static uint32_t s_stat_replace;
static uint32_t s_stat_dma2d_copy;
static uint32_t s_stat_dma2d_fill;
static uint32_t s_stat_dma2d_us;

static struct {
    int left;
    int top;
    int width;
    int height;
    bool has_border;
} s_vp;
static unsigned int s_vp_dirty_mask;

static struct {
    int x;
    int y;
    int width;
    size_t length;
    size_t offset;
} s_window;

static void dma2d_isr_complete(void *arg)
{
    (void)arg;
    if (s_dma2d_done != NULL)
        rtos_set_semaphore(&s_dma2d_done);
}

static void dma2d_wait_locked(void)
{
    if (rtos_get_semaphore(&s_dma2d_done, 100) != BK_OK) {
        BK_LOGW(TAG, "DMA2D timeout, resetting\r\n");
        bk_dma2d_stop_transfer();
        bk_dma2d_soft_reset();
    }
}

static void dma2d_fill_rect(uint16_t *dst, int dst_stride_px, int x, int y,
                            int width, int height, uint16_t color_le)
{
    if (dst == NULL || width <= 0 || height <= 0)
        return;

    if (!s_dma2d_ready || (width * height) < 64) {
        uint16_t *row = dst + (size_t)y * (size_t)dst_stride_px + x;
        for (int r = 0; r < height; ++r, row += dst_stride_px) {
            for (int c = 0; c < width; ++c)
                row[c] = color_le;
        }
        return;
    }

    dma2d_fill_t fill = {0};
    fill.frameaddr = dst;
    fill.xpos = (uint16_t)x;
    fill.ypos = (uint16_t)y;
    fill.width = (uint16_t)width;
    fill.height = (uint16_t)height;
    fill.frame_xsize = (uint16_t)dst_stride_px;
    fill.frame_ysize = BOX86_LCD_HEIGHT;
    fill.pixel_byte = TWO_BYTES;
    fill.color_format = DMA2D_OUTPUT_RGB565;
    fill.color = color_le;

    rtos_lock_mutex(&s_dma2d_lock);
    int64_t t0 = bk_aon_rtc_get_us();
    dma2d_fill(&fill);
    bk_dma2d_start_transfer();
    dma2d_wait_locked();
    __atomic_fetch_add(&s_stat_dma2d_us, (uint32_t)(bk_aon_rtc_get_us() - t0), __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_stat_dma2d_fill, 1U, __ATOMIC_RELAXED);
    rtos_unlock_mutex(&s_dma2d_lock);
}

static void dma2d_copy_rect(const uint16_t *src, int src_stride_px, int sx, int sy,
                            uint16_t *dst, int dst_stride_px, int dx, int dy,
                            int width, int height)
{
    if (src == NULL || dst == NULL || width <= 0 || height <= 0)
        return;

    if (!s_dma2d_ready || (width * height) < 64) {
        const uint16_t *srow = src + (size_t)sy * (size_t)src_stride_px + sx;
        uint16_t *drow = dst + (size_t)dy * (size_t)dst_stride_px + dx;
        for (int r = 0; r < height; ++r, srow += src_stride_px, drow += dst_stride_px)
            memcpy(drow, srow, (size_t)width * sizeof(uint16_t));
        return;
    }

    dma2d_memcpy_pfc_t op = {0};
    op.mode = DMA2D_M2M;
    op.input_addr = (char *)src;
    op.output_addr = (char *)dst;
    op.src_frame_width = (uint16_t)src_stride_px;
    op.src_frame_height = BOX86_LCD_HEIGHT;
    op.src_frame_xpos = (uint16_t)sx;
    op.src_frame_ypos = (uint16_t)sy;
    op.input_color_mode = DMA2D_INPUT_RGB565;
    op.src_pixel_byte = TWO_BYTES;
    op.dst_frame_width = (uint16_t)dst_stride_px;
    op.dst_frame_height = BOX86_LCD_HEIGHT;
    op.dst_frame_xpos = (uint16_t)dx;
    op.dst_frame_ypos = (uint16_t)dy;
    op.output_color_mode = DMA2D_OUTPUT_RGB565;
    op.dst_pixel_byte = TWO_BYTES;
    op.dma2d_width = (uint16_t)width;
    op.dma2d_height = (uint16_t)height;

    rtos_lock_mutex(&s_dma2d_lock);
    int64_t t0 = bk_aon_rtc_get_us();
    bk_dma2d_memcpy_or_pixel_convert(&op);
    bk_dma2d_start_transfer();
    dma2d_wait_locked();
    __atomic_fetch_add(&s_stat_dma2d_us, (uint32_t)(bk_aon_rtc_get_us() - t0), __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_stat_dma2d_copy, 1U, __ATOMIC_RELAXED);
    rtos_unlock_mutex(&s_dma2d_lock);
}

static frame_buffer_t *allocate_frame(uint32_t bytes, uint16_t width, uint16_t height)
{
    frame_buffer_t *frame = frame_buffer_display_malloc(bytes);
    if (frame != NULL) {
        frame->width = width;
        frame->height = height;
        frame->fmt = PIXEL_FMT_RGB565;
        frame->length = bytes;
    }
    return frame;
}

static bk_err_t retire_frame(void *arg)
{
    uint32_t flags;
    bool wake_worker = false;

    spin_lock_irqsave(&s_state_lock, flags);
    for (unsigned int i = 0; i < FRAME_COUNT; ++i) {
        if (s_frames[i] == arg) {
            if (s_frame_state[i] == FRAME_IN_FLIGHT) {
                s_frame_state[i] = FRAME_FREE;
                if (s_in_flight > 0U)
                    --s_in_flight;
                __atomic_fetch_add(&s_stat_retire, 1U, __ATOMIC_RELAXED);
            }
            if (s_pending_idx >= 0 && s_in_flight < 2U)
                wake_worker = true;
            break;
        }
    }
    spin_unlock_irqrestore(&s_state_lock, flags);

    if (s_retire_sem != NULL)
        rtos_set_semaphore(&s_retire_sem);
    if (wake_worker && __atomic_load_n(&s_running, __ATOMIC_ACQUIRE))
        rtos_set_semaphore(&s_wake);
    return BK_OK;
}

static int take_free_frame(void)
{
    for (;;) {
        uint32_t flags;
        int chosen = -1;

        spin_lock_irqsave(&s_state_lock, flags);
        for (unsigned int i = 0; i < FRAME_COUNT; ++i) {
            if (s_frame_state[i] == FRAME_FREE) {
                if ((int)i != s_presented_idx) {
                    chosen = (int)i;
                    break;
                }
                if (chosen < 0)
                    chosen = (int)i;
            }
        }
        if (chosen >= 0) {
            s_frame_state[chosen] = FRAME_DRAWING;
            spin_unlock_irqrestore(&s_state_lock, flags);
            return chosen;
        }
        spin_unlock_irqrestore(&s_state_lock, flags);

        if (!__atomic_load_n(&s_running, __ATOMIC_ACQUIRE))
            return -1;
        rtos_get_semaphore(&s_retire_sem, 10);
    }
}

static void release_unused_frame(int idx)
{
    if (idx < 0)
        return;

    uint32_t flags;
    spin_lock_irqsave(&s_state_lock, flags);
    if (s_frame_state[idx] == FRAME_DRAWING)
        s_frame_state[idx] = FRAME_FREE;
    spin_unlock_irqrestore(&s_state_lock, flags);
    if (s_retire_sem != NULL)
        rtos_set_semaphore(&s_retire_sem);
}

static void ensure_overlay_synced(int idx)
{
    uint32_t ov_gen = __atomic_load_n(&s_overlay_gen, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&s_fullscreen, __ATOMIC_ACQUIRE)) {
        s_frame_overlay_gen[idx] = ov_gen;
        return;
    }
    if (s_frame_overlay_gen[idx] == ov_gen)
        return;

    if (s_overlay_rendered_gen != ov_gen) {
        box86_input_draw_overlay_region((uint16_t *)s_overlay_frame->frame,
                                        BOX86_LCD_WIDTH, BOX86_INPUT_OVERLAY_Y);
        s_overlay_rendered_gen = ov_gen;
    }

    dma2d_copy_rect((const uint16_t *)s_overlay_frame->frame, BOX86_LCD_WIDTH, 0, 0,
                    (uint16_t *)s_frames[idx]->frame, BOX86_LCD_WIDTH, 0,
                    BOX86_INPUT_OVERLAY_Y, BOX86_LCD_WIDTH, OVERLAY_HEIGHT);
    s_frame_overlay_gen[idx] = ov_gen;
}

static void clear_margins_on_frame(int idx)
{
    int vis_h = active_visible_height();
    int left = s_vp.left;
    int top = s_vp.top;
    int width = s_vp.width;
    int height = s_vp.height;
    if (width <= 0 || height <= 0)
        return;

    if (left < 0) {
        width += left * 2;
        left = 0;
    }
    if (top < 0) {
        height += top * 2;
        top = 0;
    }
    if (left + width > BOX86_LCD_WIDTH)
        width = BOX86_LCD_WIDTH - left;
    if (top + height > vis_h)
        height = vis_h - top;

    uint16_t *dst = (uint16_t *)s_frames[idx]->frame;
    if (s_vp.has_border && s_presented_idx >= 0 && s_presented_idx != idx) {
        const uint16_t *src = (const uint16_t *)s_frames[s_presented_idx]->frame;
        if (top > 0)
            dma2d_copy_rect(src, BOX86_LCD_WIDTH, 0, 0, dst, BOX86_LCD_WIDTH, 0, 0,
                            BOX86_LCD_WIDTH, top);
        if (left > 0)
            dma2d_copy_rect(src, BOX86_LCD_WIDTH, 0, top, dst, BOX86_LCD_WIDTH, 0, top,
                            left, height);
        int right_x = left + width;
        if (right_x < BOX86_LCD_WIDTH)
            dma2d_copy_rect(src, BOX86_LCD_WIDTH, right_x, top, dst, BOX86_LCD_WIDTH,
                            right_x, top, BOX86_LCD_WIDTH - right_x, height);
        int bottom_y = top + height;
        if (bottom_y < vis_h)
            dma2d_copy_rect(src, BOX86_LCD_WIDTH, 0, bottom_y, dst, BOX86_LCD_WIDTH,
                            0, bottom_y, BOX86_LCD_WIDTH, vis_h - bottom_y);
        return;
    }

    if (top > 0)
        dma2d_fill_rect(dst, BOX86_LCD_WIDTH, 0, 0, BOX86_LCD_WIDTH, top, 0);
    if (left > 0)
        dma2d_fill_rect(dst, BOX86_LCD_WIDTH, 0, top, left, height, 0);
    int right_x = left + width;
    if (right_x < BOX86_LCD_WIDTH)
        dma2d_fill_rect(dst, BOX86_LCD_WIDTH, right_x, top, BOX86_LCD_WIDTH - right_x, height, 0);
    int bottom_y = top + height;
    if (bottom_y < vis_h)
        dma2d_fill_rect(dst, BOX86_LCD_WIDTH, 0, bottom_y, BOX86_LCD_WIDTH,
                        vis_h - bottom_y, 0);
}

static void submit_frame(int idx)
{
    uint32_t flags;
    bool flush_now = false;
    int replaced_idx = -1;

    spin_lock_irqsave(&s_state_lock, flags);
    s_presented_idx = idx;
    __atomic_fetch_add(&s_stat_submit, 1U, __ATOMIC_RELAXED);
    if (s_in_flight < 2U && s_pending_idx < 0) {
        s_frame_state[idx] = FRAME_IN_FLIGHT;
        ++s_in_flight;
        flush_now = true;
    } else {
        if (s_pending_idx >= 0) {
            replaced_idx = s_pending_idx;
            s_frame_state[replaced_idx] = FRAME_FREE;
            __atomic_fetch_add(&s_stat_replace, 1U, __ATOMIC_RELAXED);
        }
        s_frame_state[idx] = FRAME_PENDING;
        s_pending_idx = idx;
    }
    spin_unlock_irqrestore(&s_state_lock, flags);

    if (replaced_idx >= 0 && s_retire_sem != NULL)
        rtos_set_semaphore(&s_retire_sem);

    if (flush_now) {
        __atomic_fetch_add(&s_stat_flush, 1U, __ATOMIC_RELAXED);
        bk_err_t result = bk_display_flush(s_display, s_frames[idx], retire_frame);
        if (result != BK_OK) {
            retire_frame(s_frames[idx]);
            BK_LOGW(TAG, "LCD submission failed: %d\r\n", result);
        }
    } else {
        rtos_set_semaphore(&s_wake);
    }
}

static void flush_pending_frame(void)
{
    for (;;) {
        uint32_t flags;
        int idx = -1;

        spin_lock_irqsave(&s_state_lock, flags);
        if (s_pending_idx >= 0 && s_in_flight < 2U) {
            idx = s_pending_idx;
            s_pending_idx = -1;
            s_frame_state[idx] = FRAME_IN_FLIGHT;
            ++s_in_flight;
        }
        spin_unlock_irqrestore(&s_state_lock, flags);

        if (idx < 0)
            break;

        __atomic_fetch_add(&s_stat_flush, 1U, __ATOMIC_RELAXED);
        bk_err_t result = bk_display_flush(s_display, s_frames[idx], retire_frame);
        if (result != BK_OK) {
            retire_frame(s_frames[idx]);
            BK_LOGW(TAG, "LCD pending submission failed: %d\r\n", result);
        }
    }
}

static void display_worker(beken_thread_arg_t arg)
{
    (void)arg;

    while (rtos_get_semaphore(&s_wake, BEKEN_WAIT_FOREVER) == BK_OK &&
           __atomic_load_n(&s_running, __ATOMIC_ACQUIRE)) {
        flush_pending_frame();

        if (!__atomic_exchange_n(&s_idle_overlay_dirty, false, __ATOMIC_ACQ_REL))
            continue;
        if (__atomic_load_n(&s_drawing_active, __ATOMIC_ACQUIRE))
            continue;

        rtos_lock_recursive_mutex(&s_draw_lock);
        if (s_begin_depth == 0U && s_presented_idx >= 0) {
            uint32_t ov_gen = __atomic_load_n(&s_overlay_gen, __ATOMIC_ACQUIRE);
            if (s_frame_overlay_gen[s_presented_idx] != ov_gen) {
                int idx = take_free_frame();
                if (idx >= 0) {
                    dma2d_copy_rect((const uint16_t *)s_frames[s_presented_idx]->frame,
                                    BOX86_LCD_WIDTH, 0, 0,
                                    (uint16_t *)s_frames[idx]->frame,
                                    BOX86_LCD_WIDTH, 0, 0,
                                    BOX86_LCD_WIDTH, active_visible_height());
                    s_frame_content_seq[idx] = ++s_content_seq;
                    ensure_overlay_synced(idx);
                    submit_frame(idx);
                }
            }
        }
        rtos_unlock_recursive_mutex(&s_draw_lock);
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
        s_frame_state[i] = FRAME_FREE;
        s_frame_overlay_gen[i] = 0;
        s_frame_content_seq[i] = 0;
    }
    if (s_overlay_frame != NULL) {
        frame_buffer_display_free(s_overlay_frame);
        s_overlay_frame = NULL;
    }
    s_in_flight = 0;
    s_pending_idx = -1;
    s_presented_idx = -1;
    s_draw_idx = -1;
    s_begin_depth = 0;
    s_content_seq = 0;
    s_overlay_rendered_gen = 0;
    s_vp_dirty_mask = 0;
    s_async_dma2d_active = false;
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
    result = rtos_init_mutex(&s_dma2d_lock);
    if (result != BK_OK)
        goto deinit_draw_lock;
    result = rtos_init_semaphore_ex(&s_dma2d_done, 1, 0);
    if (result != BK_OK)
        goto deinit_dma2d_lock;
    result = rtos_init_semaphore_ex(&s_retire_sem, 1, 0);
    if (result != BK_OK)
        goto deinit_dma2d_done;
    result = rtos_init_semaphore_ex(&s_wake, 1, 0);
    if (result != BK_OK)
        goto deinit_retire_sem;
    result = rtos_init_semaphore_ex(&s_stopped, 1, 0);
    if (result != BK_OK)
        goto deinit_wake;

    BK_LOGI(TAG, "Allocating %u RGB565 buffers (%u bytes each) + overlay cache\r\n",
            FRAME_COUNT, (unsigned)FRAME_BYTES);
    result = BK_ERR_NO_MEM;
    for (unsigned int i = 0; i < FRAME_COUNT; ++i) {
        s_frames[i] = allocate_frame(FRAME_BYTES, BOX86_LCD_WIDTH, BOX86_LCD_HEIGHT);
        if (s_frames[i] == NULL)
            goto free_frames;
        memset(s_frames[i]->frame, 0, FRAME_BYTES);
    }
    s_overlay_frame = allocate_frame(OVERLAY_BYTES, BOX86_LCD_WIDTH, OVERLAY_HEIGHT);
    if (s_overlay_frame == NULL)
        goto free_frames;
    memset(s_overlay_frame->frame, 0, OVERLAY_BYTES);

    if (bk_dma2d_driver_init() == BK_OK) {
        dma2d_driver_transfes_ability(MAX_TRANS_256BYTES);
        bk_dma2d_register_int_callback_isr(DMA2D_TRANS_COMPLETE_ISR, dma2d_isr_complete, NULL);
        bk_dma2d_register_int_callback_isr(DMA2D_TRANS_ERROR_ISR, dma2d_isr_complete, NULL);
        bk_dma2d_register_int_callback_isr(DMA2D_CFG_ERROR_ISR, dma2d_isr_complete, NULL);
        bk_dma2d_int_enable(DMA2D_CFG_ERROR | DMA2D_TRANS_ERROR | DMA2D_TRANS_COMPLETE, 1);
        s_dma2d_ready = true;
    } else {
        BK_LOGW(TAG, "DMA2D init failed, using CPU fallback\r\n");
    }

    BK_LOGI(TAG, "Opening RGB controller\r\n");
    result = bk_display_rgb_new(&s_display, &config);
    if (result != BK_OK)
        goto deinit_dma2d;
    result = bk_display_open(s_display);
    if (result != BK_OK)
        goto delete_display;

    __atomic_store_n(&s_running, true, __ATOMIC_RELEASE);
    TaskHandle_t worker = xTaskCreateStaticPinnedToCore(
        (TaskFunction_t)display_worker, "retro_lcd",
        (uint32_t)(sizeof(s_worker_stack) / sizeof(s_worker_stack[0])),
        NULL, DISPLAY_WORKER_NATIVE_PRIO, s_worker_stack, &s_worker_tcb,
        tskNO_AFFINITY);
    if (worker != NULL) {
        BK_LOGI(TAG, "Zero-copy RGB controller + DMA2D ready\r\n");
        box86_display_invalidate_overlay();
        return BK_OK;
    }

    result = BK_FAIL;
    __atomic_store_n(&s_running, false, __ATOMIC_RELEASE);
    bk_display_close(s_display);
delete_display:
    bk_display_delete(s_display);
deinit_dma2d:
    if (s_dma2d_ready) {
        bk_dma2d_stop_transfer();
        bk_dma2d_int_enable(DMA2D_CFG_ERROR | DMA2D_TRANS_ERROR | DMA2D_TRANS_COMPLETE, 0);
        bk_dma2d_driver_deinit();
        s_dma2d_ready = false;
    }
free_frames:
    s_display = NULL;
    free_display_buffers();
    rtos_deinit_semaphore(&s_stopped);
deinit_wake:
    rtos_deinit_semaphore(&s_wake);
deinit_retire_sem:
    rtos_deinit_semaphore(&s_retire_sem);
deinit_dma2d_done:
    rtos_deinit_semaphore(&s_dma2d_done);
deinit_dma2d_lock:
    rtos_deinit_mutex(&s_dma2d_lock);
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
    rtos_set_semaphore(&s_retire_sem);
    rtos_set_semaphore(&s_wake);
    rtos_get_semaphore(&s_stopped, BEKEN_WAIT_FOREVER);

    bk_lcd_backlight_deinit();
    bk_display_close(s_display);
    bk_display_delete(s_display);
    s_display = NULL;

    if (s_dma2d_ready) {
        bk_dma2d_stop_transfer();
        bk_dma2d_int_enable(DMA2D_CFG_ERROR | DMA2D_TRANS_ERROR | DMA2D_TRANS_COMPLETE, 0);
        bk_dma2d_driver_deinit();
        s_dma2d_ready = false;
    }

    free_display_buffers();
    rtos_deinit_semaphore(&s_stopped);
    rtos_deinit_semaphore(&s_wake);
    rtos_deinit_semaphore(&s_retire_sem);
    rtos_deinit_semaphore(&s_dma2d_done);
    rtos_deinit_mutex(&s_dma2d_lock);
    rtos_deinit_recursive_mutex(&s_draw_lock);
}

uint16_t *box86_display_begin_frame(bool full_viewport)
{
    rtos_lock_recursive_mutex(&s_draw_lock);
    if (s_begin_depth == 0U) {
        __atomic_store_n(&s_drawing_active, true, __ATOMIC_RELEASE);
        s_draw_idx = take_free_frame();
        s_draw_sync_requested = false;
        if (s_draw_idx >= 0) {
            if (!full_viewport) {
                if (s_presented_idx >= 0 && s_presented_idx != s_draw_idx &&
                    s_frame_content_seq[s_draw_idx] != s_content_seq) {
                    dma2d_copy_rect((const uint16_t *)s_frames[s_presented_idx]->frame,
                                    BOX86_LCD_WIDTH, 0, 0,
                                    (uint16_t *)s_frames[s_draw_idx]->frame,
                                    BOX86_LCD_WIDTH, 0, 0,
                                    BOX86_LCD_WIDTH, active_visible_height());
                    s_frame_content_seq[s_draw_idx] = s_content_seq;
                }
            } else if ((s_vp_dirty_mask & (1U << (unsigned)s_draw_idx)) != 0U) {
                clear_margins_on_frame(s_draw_idx);
                s_vp_dirty_mask &= ~(1U << (unsigned)s_draw_idx);
            }
        }
    }
    ++s_begin_depth;
    return (s_draw_idx >= 0) ? (uint16_t *)s_frames[s_draw_idx]->frame : NULL;
}

void box86_display_begin(void)
{
    (void)box86_display_begin_frame(false);
}

uint16_t *box86_display_draw_buffer(void)
{
    return (s_draw_idx >= 0) ? (uint16_t *)s_frames[s_draw_idx]->frame : NULL;
}

void box86_display_set_viewport(int left, int top, int width, int height, bool has_border)
{
    s_vp.left = left;
    s_vp.top = top;
    s_vp.width = width;
    s_vp.height = height;
    s_vp.has_border = has_border;
    unsigned int all = (1U << FRAME_COUNT) - 1U;
    if (s_draw_idx >= 0)
        s_vp_dirty_mask = all & ~(1U << (unsigned)s_draw_idx);
    else
        s_vp_dirty_mask = all;
}

void box86_display_end(void)
{
    if (s_begin_depth > 0U)
        --s_begin_depth;

    if (s_begin_depth == 0U) {
        int idx = s_draw_idx;
        bool present = s_draw_sync_requested;
        s_draw_idx = -1;
        s_draw_sync_requested = false;

        if (idx >= 0) {
            if (present) {
                ensure_overlay_synced(idx);
                s_frame_content_seq[idx] = ++s_content_seq;
                submit_frame(idx);
            } else {
                release_unused_frame(idx);
            }
        }
        __atomic_store_n(&s_drawing_active, false, __ATOMIC_RELEASE);
    }
    rtos_unlock_recursive_mutex(&s_draw_lock);
}

void box86_display_blit_wait(void)
{
    if (!s_async_dma2d_active)
        return;

    dma2d_wait_locked();
    __atomic_fetch_add(&s_stat_dma2d_us, (uint32_t)(bk_aon_rtc_get_us() - s_async_dma2d_t0),
                       __ATOMIC_RELAXED);
    __atomic_fetch_add(&s_stat_dma2d_copy, 1U, __ATOMIC_RELAXED);
    s_async_dma2d_active = false;
    rtos_unlock_mutex(&s_dma2d_lock);
}

void box86_display_blit_strip_async(const uint16_t *src_sram, int src_stride_px,
                                    int dst_x, int dst_y, int width, int height)
{
    if (s_draw_idx < 0 || src_sram == NULL || width <= 0 || height <= 0)
        return;

    box86_display_blit_wait();

    uint16_t *dst = (uint16_t *)s_frames[s_draw_idx]->frame;
    if (!s_dma2d_ready || (width * height) < 64) {
        const uint16_t *srow = src_sram;
        uint16_t *drow = dst + (size_t)dst_y * BOX86_LCD_WIDTH + dst_x;
        for (int r = 0; r < height; ++r, srow += src_stride_px, drow += BOX86_LCD_WIDTH)
            memcpy(drow, srow, (size_t)width * sizeof(uint16_t));
        return;
    }

    dma2d_memcpy_pfc_t op = {0};
    op.mode = DMA2D_M2M;
    op.input_addr = (char *)src_sram;
    op.output_addr = (char *)dst;
    op.src_frame_width = (uint16_t)src_stride_px;
    op.src_frame_height = (uint16_t)height;
    op.src_frame_xpos = 0;
    op.src_frame_ypos = 0;
    op.input_color_mode = DMA2D_INPUT_RGB565;
    op.src_pixel_byte = TWO_BYTES;
    op.dst_frame_width = BOX86_LCD_WIDTH;
    op.dst_frame_height = BOX86_LCD_HEIGHT;
    op.dst_frame_xpos = (uint16_t)dst_x;
    op.dst_frame_ypos = (uint16_t)dst_y;
    op.output_color_mode = DMA2D_OUTPUT_RGB565;
    op.dst_pixel_byte = TWO_BYTES;
    op.dma2d_width = (uint16_t)width;
    op.dma2d_height = (uint16_t)height;

    rtos_lock_mutex(&s_dma2d_lock);
    s_async_dma2d_t0 = bk_aon_rtc_get_us();
    bk_dma2d_memcpy_or_pixel_convert(&op);
    bk_dma2d_start_transfer();
    s_async_dma2d_active = true;
}

void box86_display_clear_rect_le(int x, int y, int width, int height, uint16_t color_le)
{
    if (s_draw_idx < 0 || width <= 0 || height <= 0)
        return;

    if (x < 0) {
        width += x;
        x = 0;
    }
    if (y < 0) {
        height += y;
        y = 0;
    }
    if (x + width > BOX86_LCD_WIDTH)
        width = BOX86_LCD_WIDTH - x;
    if (y + height > BOX86_LCD_HEIGHT)
        height = BOX86_LCD_HEIGHT - y;
    if (width <= 0 || height <= 0)
        return;

    dma2d_fill_rect((uint16_t *)s_frames[s_draw_idx]->frame, BOX86_LCD_WIDTH,
                    x, y, width, height, color_le);
    if (!__atomic_load_n(&s_fullscreen, __ATOMIC_ACQUIRE) && y + height > BOX86_INPUT_OVERLAY_Y)
        s_frame_overlay_gen[s_draw_idx] = 0;
}

void box86_display_write_rect_le(int x, int y, int width, int height, int stride_bytes,
                                 const uint16_t *pixels_le)
{
    if (s_draw_idx < 0 || pixels_le == NULL || width <= 0 || height <= 0)
        return;

    const uint8_t *src_bytes = (const uint8_t *)pixels_le;
    if (x < 0) {
        src_bytes += (size_t)(-x) * sizeof(uint16_t);
        width += x;
        x = 0;
    }
    if (y < 0) {
        src_bytes += (size_t)(-y) * (size_t)stride_bytes;
        height += y;
        y = 0;
    }
    if (x + width > BOX86_LCD_WIDTH)
        width = BOX86_LCD_WIDTH - x;
    if (y + height > BOX86_LCD_HEIGHT)
        height = BOX86_LCD_HEIGHT - y;
    if (width <= 0 || height <= 0)
        return;

    uint16_t *dst_base = (uint16_t *)s_frames[s_draw_idx]->frame +
                         (size_t)y * BOX86_LCD_WIDTH + x;
    size_t row_bytes = (size_t)width * sizeof(uint16_t);
    bool word_aligned = (((uintptr_t)dst_base | (uintptr_t)src_bytes | row_bytes | (size_t)stride_bytes) & 3U) == 0U;

    for (int r = 0; r < height; ++r) {
        uint16_t *dst_row = dst_base + (size_t)r * BOX86_LCD_WIDTH;
        const uint8_t *src_row = src_bytes + (size_t)r * (size_t)stride_bytes;
        if (word_aligned)
            os_memcpy_word((uint32_t *)dst_row, (const uint32_t *)src_row, (uint32_t)row_bytes);
        else
            memcpy(dst_row, src_row, row_bytes);
    }

    if (!__atomic_load_n(&s_fullscreen, __ATOMIC_ACQUIRE) && y + height > BOX86_INPUT_OVERLAY_Y)
        s_frame_overlay_gen[s_draw_idx] = 0;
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
    if (s_draw_idx < 0 || pixels == NULL)
        return;

    uint16_t *canvas = (uint16_t *)s_frames[s_draw_idx]->frame;

    while (count > 0 && s_window.offset < s_window.length) {
        size_t x_offset = s_window.offset % (size_t)s_window.width;
        size_t span = (size_t)s_window.width - x_offset;
        if (span > count)
            span = count;

        int x = s_window.x + (int)x_offset;
        int y = s_window.y + (int)(s_window.offset / (size_t)s_window.width);
        if (y >= 0 && y < BOX86_LCD_HEIGHT) {
            for (size_t i = 0; i < span; ++i, ++x) {
                if (x >= 0 && x < BOX86_LCD_WIDTH)
                    canvas[(size_t)y * BOX86_LCD_WIDTH + x] = __builtin_bswap16(pixels[i]);
            }
            if (!__atomic_load_n(&s_fullscreen, __ATOMIC_ACQUIRE) && y >= BOX86_INPUT_OVERLAY_Y)
                s_frame_overlay_gen[s_draw_idx] = 0;
        }

        s_window.offset += span;
        pixels += span;
        count -= span;
    }
}

void box86_display_refresh(void)
{
    if (!__atomic_load_n(&s_running, __ATOMIC_ACQUIRE))
        return;

    if (s_begin_depth > 0U) {
        s_draw_sync_requested = true;
    } else {
        __atomic_store_n(&s_idle_overlay_dirty, true, __ATOMIC_RELEASE);
        rtos_set_semaphore(&s_wake);
    }
}

void box86_display_invalidate_overlay(void)
{
    __atomic_fetch_add(&s_overlay_gen, 1U, __ATOMIC_RELEASE);
    if (__atomic_load_n(&s_running, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&s_idle_overlay_dirty, true, __ATOMIC_RELEASE);
        rtos_set_semaphore(&s_wake);
    }
}

void box86_display_set_fullscreen(bool fullscreen)
{
    bool prev = __atomic_exchange_n(&s_fullscreen, fullscreen, __ATOMIC_ACQ_REL);
    if (prev == fullscreen)
        return;

    __atomic_store_n(&s_vp_dirty_mask, (1U << FRAME_COUNT) - 1U, __ATOMIC_RELEASE);
    for (unsigned int i = 0; i < FRAME_COUNT; ++i) {
        s_frame_content_seq[i] = 0;
        s_frame_overlay_gen[i] = 0;
    }
    __atomic_fetch_add(&s_overlay_gen, 1U, __ATOMIC_RELEASE);
    if (__atomic_load_n(&s_running, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&s_idle_overlay_dirty, true, __ATOMIC_RELEASE);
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

void box86_display_get_stats(box86_display_stats_t *out)
{
    if (!out)
        return;
    out->submit_count = __atomic_load_n(&s_stat_submit, __ATOMIC_RELAXED);
    out->flush_count = __atomic_load_n(&s_stat_flush, __ATOMIC_RELAXED);
    out->retire_count = __atomic_load_n(&s_stat_retire, __ATOMIC_RELAXED);
    out->replace_count = __atomic_load_n(&s_stat_replace, __ATOMIC_RELAXED);
    out->dma2d_copy_count = __atomic_load_n(&s_stat_dma2d_copy, __ATOMIC_RELAXED);
    out->dma2d_fill_count = __atomic_load_n(&s_stat_dma2d_fill, __ATOMIC_RELAXED);
    out->dma2d_total_us = __atomic_load_n(&s_stat_dma2d_us, __ATOMIC_RELAXED);
    out->in_flight = s_in_flight;
    out->presented_idx = s_presented_idx;
}
