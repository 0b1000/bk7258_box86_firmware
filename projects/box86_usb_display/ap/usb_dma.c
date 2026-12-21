/* SPDX-License-Identifier: Apache-2.0 */

#include "usb_dma.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <common/bk_include.h>
#include <driver/int.h>
#include "armstar.h"

#define USB_DMA_EP_OUT          0x02U
#define USB_DMA_EP_IDX          2U
#define USB_DMA_CHN_IDX         2U
#define USB_DMA_MIN_SIZE        64U
#define USB_DMA_INTR_BIT        (1U << (USB_DMA_CHN_IDX - 1U))
#define USB_DMA_EP_MASK         (1U << USB_DMA_EP_IDX)
#define CACHE_LINE_SIZE         32U
#define PSRAM_BASE_ADDR         0x60000000U
#define PSRAM_END_ADDR          0x61000000U

#define HWREGB(x) (*((volatile uint8_t *)(uintptr_t)(x)))
#define HWREGH(x) (*((volatile uint16_t *)(uintptr_t)(x)))
#define HWREG(x)  (*((volatile uint32_t *)(uintptr_t)(x)))

#define MUSB_BASE               SOC_USB_REG_BASE
#define MUSB_INTRRXE_OFFSET     0x08U
#define MUSB_INDEX_OFFSET       0x0eU
#define MUSB_RXCSRL_OFFSET      0x16U
#define MUSB_RXCOUNT_OFFSET     0x18U
#define MUSB_FIFO_BASE(ep)      (MUSB_BASE + 0x20U + 4U * (ep))
#define MUSB_RXCSRL_RXRDY       (1U << 0)

#define MUSB_DMA_INTR_OFFSET    0x200U
#define MUSB_DMA_CNTL(chn)      (MUSB_BASE + MUSB_DMA_INTR_OFFSET + 0x4U + 0x10U * ((chn) - 1U))
#define MUSB_DMA_ADDR(chn)      (MUSB_BASE + MUSB_DMA_INTR_OFFSET + 0x8U + 0x10U * ((chn) - 1U))
#define MUSB_DMA_COUNT(chn)     (MUSB_BASE + MUSB_DMA_INTR_OFFSET + 0xcU + 0x10U * ((chn) - 1U))

#define USB_DMACTL_ENABLE       (1U << 0)
#define USB_DMACTL_IE           (1U << 3)
#define USB_DMACTL_EP_SHIFT     4U
#define USB_DMACTL_BRSTM_INC8   (2U << 9)

extern void USBD_IRQHandler(void);
extern int __real_usbd_ep_start_read(uint8_t ep, uint8_t *data, uint32_t data_len);

static void (*s_ep2_cb)(uint8_t ep, uint32_t nbytes);
static bool s_dma_installed;
static bool s_dma_active;
static uint8_t *s_dma_buf;
static uint32_t s_dma_total;
static uint32_t s_dma_received;
static uint16_t s_dma_in_flight;
static uint16_t s_ep2_mps = 64U;

static bool is_psram_addr(const void *ptr)
{
    uintptr_t addr = (uintptr_t)ptr;
    return addr >= PSRAM_BASE_ADDR && addr < PSRAM_END_ADDR;
}

static void cache_flush_range(void *addr, uint32_t len)
{
    if (len == 0U || !is_psram_addr(addr)) {
        return;
    }
    uintptr_t start = ((uintptr_t)addr) & ~(CACHE_LINE_SIZE - 1U);
    uintptr_t end = (((uintptr_t)addr) + len + CACHE_LINE_SIZE - 1U) & ~(CACHE_LINE_SIZE - 1U);
    SCB_CleanInvalidateDCache_by_Addr((void *)start, (int32_t)(end - start));
}

static void cache_invalidate_range(void *addr, uint32_t len)
{
    if (len == 0U || !is_psram_addr(addr)) {
        return;
    }
    uintptr_t start = ((uintptr_t)addr) & ~(CACHE_LINE_SIZE - 1U);
    uintptr_t end = (((uintptr_t)addr) + len + CACHE_LINE_SIZE - 1U) & ~(CACHE_LINE_SIZE - 1U);
    SCB_InvalidateDCache_by_Addr((void *)start, (int32_t)(end - start));
}

static void pio_read_ep2(uint8_t *dst, uint16_t len)
{
    uint32_t *dst32 = (uint32_t *)dst;
    uint32_t count32 = len >> 2;
    uint32_t count8 = len & 3U;

    if ((((uintptr_t)dst) & 3U) == 0U) {
        while (count32-- != 0U) {
            *dst32++ = HWREG(MUSB_FIFO_BASE(USB_DMA_EP_IDX));
        }
        dst = (uint8_t *)dst32;
        while (count8-- != 0U) {
            *dst++ = HWREGB(MUSB_FIFO_BASE(USB_DMA_EP_IDX));
        }
    } else {
        while (len-- != 0U) {
            *dst++ = HWREGB(MUSB_FIFO_BASE(USB_DMA_EP_IDX));
        }
    }
}

void usb_dma_abort(void)
{
    HWREGH(MUSB_DMA_CNTL(USB_DMA_CHN_IDX)) = 0U;
    s_dma_active = false;
    s_dma_in_flight = 0U;
    s_dma_buf = NULL;
    s_dma_total = 0U;
    s_dma_received = 0U;
}

void usb_dma_set_mps(uint16_t mps)
{
    s_ep2_mps = mps;
}

int __wrap_usbd_ep_start_read(uint8_t ep, uint8_t *data, uint32_t data_len)
{
    if (!s_dma_installed || ep != USB_DMA_EP_OUT || data == NULL ||
        data_len <= USB_DMA_MIN_SIZE || (((uintptr_t)data) & 3U) != 0U) {
        if (ep == USB_DMA_EP_OUT && s_dma_installed) {
            s_dma_active = false;
            s_dma_in_flight = 0U;
        }
        return __real_usbd_ep_start_read(ep, data, data_len);
    }

    /* Flush any leading/trailing shared cache line before DMA takes ownership. */
    if (is_psram_addr(data)) {
        uintptr_t start = (uintptr_t)data;
        if ((start & (CACHE_LINE_SIZE - 1U)) != 0U) {
            cache_flush_range(data, 1U);
        }
        uintptr_t end = start + data_len;
        if ((end & (CACHE_LINE_SIZE - 1U)) != 0U) {
            cache_flush_range(data + data_len - 1U, 1U);
        }
    }

    s_dma_buf = data;
    s_dma_total = data_len;
    s_dma_received = 0U;
    s_dma_in_flight = 0U;
    s_dma_active = true;

    HWREGH(MUSB_BASE + MUSB_INTRRXE_OFFSET) |= USB_DMA_EP_MASK;
    return 0;
}

static void usb_dma_complete_transfer(uint32_t received)
{
    void (*cb)(uint8_t, uint32_t) = s_ep2_cb;
    s_dma_active = false;
    s_dma_in_flight = 0U;
    HWREGH(MUSB_BASE + MUSB_INTRRXE_OFFSET) &= ~USB_DMA_EP_MASK;
    if (cb != NULL) {
        cb(USB_DMA_EP_OUT, received);
    }
}

static void usb_dma_kick_or_finish(void)
{
    uint8_t old_ep = HWREGB(MUSB_BASE + MUSB_INDEX_OFFSET);
    HWREGB(MUSB_BASE + MUSB_INDEX_OFFSET) = USB_DMA_EP_IDX;

    if (s_dma_active && s_dma_in_flight == 0U &&
        (HWREGB(MUSB_BASE + MUSB_RXCSRL_OFFSET) & MUSB_RXCSRL_RXRDY)) {
        uint16_t count = HWREGH(MUSB_BASE + MUSB_RXCOUNT_OFFSET);
        uint32_t remaining = s_dma_total - s_dma_received;
        if (count > remaining) {
            count = (uint16_t)remaining;
        }
        uint8_t *dst = s_dma_buf + s_dma_received;

        if (count > USB_DMA_MIN_SIZE && (((uintptr_t)dst) & 3U) == 0U) {
            s_dma_in_flight = count;
            HWREG(MUSB_DMA_ADDR(USB_DMA_CHN_IDX)) = (uint32_t)(uintptr_t)dst;
            HWREG(MUSB_DMA_COUNT(USB_DMA_CHN_IDX)) = count;
            HWREGH(MUSB_DMA_CNTL(USB_DMA_CHN_IDX)) =
                USB_DMACTL_ENABLE | USB_DMACTL_IE |
                (USB_DMA_EP_IDX << USB_DMACTL_EP_SHIFT) | USB_DMACTL_BRSTM_INC8;
        } else {
            pio_read_ep2(dst, count);
            HWREGB(MUSB_BASE + MUSB_RXCSRL_OFFSET) &= ~MUSB_RXCSRL_RXRDY;
            s_dma_received += count;
            if (count < s_ep2_mps || s_dma_received >= s_dma_total) {
                uint32_t done = s_dma_received;
                HWREGB(MUSB_BASE + MUSB_INDEX_OFFSET) = old_ep;
                usb_dma_complete_transfer(done);
                return;
            }
        }
    }

    HWREGB(MUSB_BASE + MUSB_INDEX_OFFSET) = old_ep;
}

static void usb_dma_irq_handler(void)
{
    uint8_t dmais = HWREGB(MUSB_BASE + MUSB_DMA_INTR_OFFSET);
    if ((dmais & USB_DMA_INTR_BIT) != 0U && s_dma_active && s_dma_in_flight != 0U) {
        uint8_t old_ep = HWREGB(MUSB_BASE + MUSB_INDEX_OFFSET);
        HWREGB(MUSB_BASE + MUSB_INDEX_OFFSET) = USB_DMA_EP_IDX;
        HWREGB(MUSB_BASE + MUSB_RXCSRL_OFFSET) &= ~MUSB_RXCSRL_RXRDY;
        HWREGB(MUSB_BASE + MUSB_INDEX_OFFSET) = old_ep;

        uint16_t count = s_dma_in_flight;
        cache_invalidate_range(s_dma_buf + s_dma_received, count);
        s_dma_received += count;
        s_dma_in_flight = 0U;

        if (count < s_ep2_mps || s_dma_received >= s_dma_total) {
            usb_dma_complete_transfer(s_dma_received);
        }
    }

    if (s_dma_active && s_dma_in_flight == 0U) {
        usb_dma_kick_or_finish();
    }

    /* Hide EP2 RX from the SDK's PIO handler while DMA owns it. */
    uint16_t saved_rxe = HWREGH(MUSB_BASE + MUSB_INTRRXE_OFFSET);
    if (s_dma_active) {
        HWREGH(MUSB_BASE + MUSB_INTRRXE_OFFSET) = saved_rxe & ~USB_DMA_EP_MASK;
    }

    USBD_IRQHandler();

    if (s_dma_active && s_dma_in_flight == 0U) {
        HWREGH(MUSB_BASE + MUSB_INTRRXE_OFFSET) |= USB_DMA_EP_MASK;
    }
}

bk_err_t usb_dma_init(void (*ep2_out_cb)(uint8_t ep, uint32_t nbytes))
{
    s_ep2_cb = ep2_out_cb;
    usb_dma_abort();
    bk_err_t ret = bk_int_isr_register(INT_SRC_USB, usb_dma_irq_handler, NULL);
    if (ret == BK_OK) {
        s_dma_installed = true;
    }
    return ret;
}
