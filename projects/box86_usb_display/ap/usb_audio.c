#include "usb_audio.h"

#include <audio_play.h>
#include <audio_record.h>
#include <stdio.h>
#include "FreeRTOS.h"
#include <components/bk_audio/audio_pipeline/ringbuf.h>
#include <components/cherryusb/usbd_core.h>
#include <components/log.h>
#include <components/usb.h>
#include <driver/gpio.h>
#include <os/os.h>
#include "cli.h"
#include "spinlock.h"
#include "usb_osd.h"
#include "usb_panel.h"

#define TAG "usb_audio"
#define SPEAKER_PA_GPIO GPIO_5
#define SPEAKER_PA_SETTLE_MS 15
#define AUDIO_FRAME_SAMPLES (USB_AUDIO_RATE / 100)
#define AUDIO_RING_SAMPLES 4096U
#define AUDIO_PREROLL_SAMPLES (3 * AUDIO_FRAME_SAMPLES)
#define AUDIO_VOLUME_MIN (-64 * 256)
#define AUDIO_VOLUME_INITIAL (-12 * 256)
#define AUDIO_GAIN_ONE 32768
#define AUDIO_GAIN_MINUS_1_DB 29205
#define AUDIO_WRITE_TIMEOUT_MS 150
#define AUDIO_RX_CONFIG_TIMEOUT_MS 8
#define AUDIO_RX_TIMEOUT_MS 100
#define MUSB_INTRRX_OFFSET 0x04
#define MUSB_INTRRXE_OFFSET 0x08
#define MUSB_FRAME_OFFSET 0x0c
#define MUSB_INDEX_OFFSET 0x0e
#define MUSB_RXMAXP_OFFSET 0x14
#define MUSB_RXCSR_OFFSET 0x16
#define MUSB_RXCOUNT_OFFSET 0x18
#define MUSB_RXFIFOSZ_OFFSET 0x63
#define MUSB_RXFIFOADD_OFFSET 0x66
#define MUSB_LPM_OFFSET 0x362
#define MUSB_RXCSR_PACKET_READY (1U << 0)
#define MUSB_RXCSR_FLUSH (1U << 4)
#define MUSB_RXCSR_CLEAR_TOGGLE (1U << 7)
#define MUSB_RXCSRH_ISO (1U << 6)
#define AUDIO_RX_IRQ (1U << USB_AUDIO_OUT_EP)

static uint8_t s_usb_packet[USB_AUDIO_PACKET_SIZE] __attribute__((aligned(4)));
static int16_t s_ring[AUDIO_RING_SAMPLES];
static beken_semaphore_t s_ready;
static beken_thread_t s_worker;
static SPINLOCK_SECTION volatile spinlock_t s_lock = SPIN_LOCK_INIT;
static uint32_t s_head;
static uint32_t s_tail;
static uint32_t s_generation;
static uint32_t s_written;
static uint32_t s_write_failures;
static uint32_t s_raw_packets;
static uint32_t s_raw_bytes;
static uint32_t s_raw_empty;
static uint32_t s_raw_invalid;
static uint32_t s_raw_last_length;
static uint32_t s_rx_arm_errors;
static uint32_t s_rx_recoveries;
static bool s_rx_rearm_requested;
static struct {
    uint16_t frame;
    uint16_t max_packet;
    uint16_t fifo_address;
    uint16_t count;
    uint16_t irq_enable;
    uint16_t csr;
    uint8_t fifo_size;
    uint8_t address;
    uint8_t power;
    uint8_t lpm;
} s_rx_hw;
static uint16_t s_input_peak;
static uint16_t s_output_peak;
static int16_t s_volume = AUDIO_VOLUME_INITIAL;
static bool s_mute;
static bool s_streaming;
static bool s_stream_selected;
static beken_mutex_t s_audio_hardware;
static beken_semaphore_t s_mic_ready;
static beken_thread_t s_mic_worker;
static bool s_mic_selected;
static bool s_mic_active;
static uint32_t s_mic_generation;
static uint32_t s_mic_head;
static uint32_t s_mic_tail;
static int16_t s_mic_ring[2048];
static int16_t s_mic_packet[USB_MIC_PACKET_SIZE / 2] __attribute__((aligned(4)));
static bool s_mic_buffered;
static bool s_mic_busy;
static bool s_status_ready;
static bool s_status_busy;
static uint8_t s_status_pending;
static uint8_t s_status_packet[USB_AUDIO_STATUS_SIZE] __attribute__((aligned(4)));

void __real_usbd_event_ep_out_complete_handler(uint8_t ep, uint32_t nbytes);
void __wrap_usbd_event_ep_out_complete_handler(uint8_t ep, uint32_t nbytes)
{
    /* A speaker OUT read is exactly one maximum-size packet. Count it after
     * the controller drains its FIFO and before CherryUSB calls audio_out(). */
    if (ep == USB_AUDIO_OUT_EP) {
        uint32_t flags;
        spin_lock_irqsave(&s_lock, flags);
        ++s_raw_packets;
        s_raw_bytes += nbytes;
        s_raw_empty += nbytes == 0;
        s_raw_invalid += nbytes > sizeof(s_usb_packet) || nbytes % 4 != 0;
        s_raw_last_length = nbytes;
        spin_unlock_irqrestore(&s_lock, flags);
    }
    __real_usbd_event_ep_out_complete_handler(ep, nbytes);
}

/* Map the endpoint's -64..0 dB range to the Windows volume taper. */
static const int16_t s_volume_steps[] = {
    -16384, -14403, -13096, -12120, -11340, -10691, -10134, -9648, -9215, -8826,
    -8472, -8148, -7849, -7571, -7311, -7068, -6839, -6623, -6418, -6224,
    -6038, -5862, -5692, -5530, -5375, -5225, -5081, -4942, -4808, -4678,
    -4553, -4431, -4313, -4199, -4087, -3979, -3874, -3772, -3672, -3575,
    -3480, -3387, -3297, -3208, -3122, -3037, -2954, -2873, -2794, -2716,
    -2640, -2565, -2492, -2420, -2349, -2279, -2211, -2144, -2078, -2013,
    -1949, -1887, -1825, -1764, -1704, -1645, -1587, -1530, -1474, -1418,
    -1363, -1309, -1256, -1203, -1151, -1100, -1050, -1000, -951, -902,
    -854, -806, -760, -713, -667, -622, -578, -533, -490, -446,
    -404, -361, -319, -278, -237, -197, -156, -117, -77, -39,
    0,
};

int __real_rb_write(ringbuf_handle_t ring, char *data, int len, TickType_t timeout);
int __wrap_rb_write(ringbuf_handle_t ring, char *data, int len, TickType_t timeout)
{
    if (timeout == BEKEN_WAIT_FOREVER && rtos_is_current_thread(&s_worker)) {
        timeout = BK_MS_TO_TICKS(AUDIO_WRITE_TIMEOUT_MS);
    }
    return __real_rb_write(ring, data, len, timeout);
}

int __real_rb_read(ringbuf_handle_t ring, char *data, int len, TickType_t timeout);
int __wrap_rb_read(ringbuf_handle_t ring, char *data, int len, TickType_t timeout)
{
    if (timeout == BEKEN_WAIT_FOREVER && rtos_is_current_thread(&s_mic_worker)) {
        timeout = BK_MS_TO_TICKS(AUDIO_WRITE_TIMEOUT_MS);
    }
    return __real_rb_read(ring, data, len, timeout);
}

static int16_t read_sample(const uint8_t *bytes)
{
    return (int16_t)((uint16_t)bytes[0] | (uint16_t)bytes[1] << 8);
}

/* The MUSB ISR and the AP core 0 poll both access these registers with local
 * interrupts masked. Leave the SDK's FIFO allocation intact. */
static void audio_flush_out(bool reconfigure)
{
    volatile uint16_t *rx_enable = (volatile uint16_t *)(SOC_USB_REG_BASE + MUSB_INTRRXE_OFFSET);
    volatile uint16_t *rx_status = (volatile uint16_t *)(SOC_USB_REG_BASE + MUSB_INTRRX_OFFSET);
    volatile uint8_t *index = (volatile uint8_t *)(SOC_USB_REG_BASE + MUSB_INDEX_OFFSET);
    volatile uint8_t *rx_csr = (volatile uint8_t *)(SOC_USB_REG_BASE + MUSB_RXCSR_OFFSET);
    uint8_t previous_index = *index;

    *rx_enable &= ~AUDIO_RX_IRQ;
    *rx_status = AUDIO_RX_IRQ;
    *index = USB_AUDIO_OUT_EP;
    *rx_csr = MUSB_RXCSR_FLUSH | MUSB_RXCSR_CLEAR_TOGGLE;
    if (reconfigure) {
        *(volatile uint16_t *)(SOC_USB_REG_BASE + MUSB_RXMAXP_OFFSET) = sizeof(s_usb_packet);
        *(rx_csr + 1) = MUSB_RXCSRH_ISO;
    }
    *index = previous_index;
}

static void audio_arm_out(void)
{
    if (usbd_ep_start_read(USB_AUDIO_OUT_EP, s_usb_packet, sizeof(s_usb_packet)) != 0) {
        uint32_t flags;
        spin_lock_irqsave(&s_lock, flags);
        ++s_rx_arm_errors;
        spin_unlock_irqrestore(&s_lock, flags);
    }
}

static void audio_check_out(uint32_t now)
{
    static uint32_t last_packets;
    static uint32_t last_check;
    static uint32_t last_progress;
    static bool was_ready;
    static bool rearmed;
    uint32_t flags;
    spin_lock_irqsave(&s_lock, flags);
    bool rearm_requested = s_rx_rearm_requested;
    s_rx_rearm_requested = false;
    spin_unlock_irqrestore(&s_lock, flags);

    if (!s_streaming || (!rearm_requested && s_raw_packets != last_packets)) {
        last_packets = s_raw_packets;
        last_check = now;
        last_progress = now;
        was_ready = false;
        rearmed = false;
        return;
    }
    if (!rearm_requested && now - last_check < AUDIO_RX_CONFIG_TIMEOUT_MS) {
        return;
    }
    last_check = now;

    volatile const uint16_t *rx_enable = (volatile const uint16_t *)(SOC_USB_REG_BASE + MUSB_INTRRXE_OFFSET);
    volatile uint8_t *index = (volatile uint8_t *)(SOC_USB_REG_BASE + MUSB_INDEX_OFFSET);
    uint8_t previous_index = *index;
    *index = USB_AUDIO_OUT_EP;
    volatile const uint8_t *rx_csr = (volatile const uint8_t *)(SOC_USB_REG_BASE + MUSB_RXCSR_OFFSET);
    uint8_t csr_low = rx_csr[0];
    uint8_t csr_high = rx_csr[1];
    bool packet_ready = (csr_low & MUSB_RXCSR_PACKET_READY) != 0;
    bool config_lost = (csr_high & MUSB_RXCSRH_ISO) == 0 || !(*rx_enable & AUDIO_RX_IRQ);
    bool stalled = now - last_progress >= AUDIO_RX_TIMEOUT_MS;
    bool recover = rearm_requested || (!rearmed && (config_lost || stalled));
    if (!recover && !stalled) {
        *index = previous_index;
        return;
    }
    spin_lock_irqsave(&s_lock, flags);
    s_rx_hw.frame = *(volatile const uint16_t *)(SOC_USB_REG_BASE + MUSB_FRAME_OFFSET);
    s_rx_hw.max_packet = *(volatile const uint16_t *)(SOC_USB_REG_BASE + MUSB_RXMAXP_OFFSET);
    s_rx_hw.fifo_address = *(volatile const uint16_t *)(SOC_USB_REG_BASE + MUSB_RXFIFOADD_OFFSET);
    s_rx_hw.count = *(volatile const uint16_t *)(SOC_USB_REG_BASE + MUSB_RXCOUNT_OFFSET);
    s_rx_hw.irq_enable = *rx_enable;
    s_rx_hw.csr = ((uint16_t)csr_high << 8) | csr_low;
    s_rx_hw.fifo_size = *(volatile const uint8_t *)(SOC_USB_REG_BASE + MUSB_RXFIFOSZ_OFFSET);
    s_rx_hw.address = *(volatile const uint8_t *)SOC_USB_REG_BASE;
    s_rx_hw.power = *(volatile const uint8_t *)(SOC_USB_REG_BASE + 1);
    s_rx_hw.lpm = *(volatile const uint8_t *)(SOC_USB_REG_BASE + MUSB_LPM_OFFSET);
    spin_unlock_irqrestore(&s_lock, flags);
    *index = previous_index;

    /* Recover the lost ISO setting immediately. If the host went idle with
     * the interface still selected, rearm only once until packets resume. */
    if (recover || (packet_ready && was_ready)) {
        spin_lock_irqsave(&s_lock, flags);
        ++s_rx_recoveries;
        spin_unlock_irqrestore(&s_lock, flags);
        audio_flush_out(true);
        audio_arm_out();
        rearmed = true;
        packet_ready = false;
    }
    was_ready = packet_ready;
}

static void audio_set_stream(bool streaming)
{
    uint32_t flags;
    spin_lock_irqsave(&s_lock, flags);
    s_streaming = streaming;
    s_generation++;
    s_tail = s_head;
    spin_unlock_irqrestore(&s_lock, flags);
    rtos_set_semaphore(&s_ready);
}

static void audio_out(uint8_t ep, uint32_t length)
{
    (void)ep;
    if (!s_streaming) {
        return;
    }

    if (usb_osd_enabled(USB_OSD_SPEAKER) &&
        length != 0 && length <= sizeof(s_usb_packet) && length % 4 == 0) {
        uint32_t flags;
        uint32_t samples = length / 4;
        spin_lock_irqsave(&s_lock, flags);
        uint32_t available = s_head - s_tail;
        if (samples <= AUDIO_RING_SAMPLES - available) {
            for (uint32_t i = 0; i < length; i += 4) {
                int32_t left = read_sample(s_usb_packet + i);
                int32_t right = read_sample(s_usb_packet + i + 2);
                s_ring[s_head++ % AUDIO_RING_SAMPLES] = (left + right) / 2;
            }
        }
        bool ready = available < AUDIO_PREROLL_SAMPLES && s_head - s_tail >= AUDIO_PREROLL_SAMPLES;
        spin_unlock_irqrestore(&s_lock, flags);
        if (ready) {
            rtos_set_semaphore(&s_ready);
        }
    }
    audio_arm_out();
}

static void mic_send(void)
{
    if (!s_mic_active || s_mic_busy) {
        return;
    }
    uint32_t flags;
    spin_lock_irqsave(&s_lock, flags);
    if (!usb_osd_enabled(USB_OSD_MICROPHONE)) {
        s_mic_tail = s_mic_head;
    }
    unsigned int available = s_mic_head - s_mic_tail;
    unsigned int count = USB_AUDIO_RATE / 1000;
    if (available >= AUDIO_FRAME_SAMPLES) {
        s_mic_buffered = true;
    }
    if (s_mic_buffered && available >= count - 1) {
        if (available > AUDIO_FRAME_SAMPLES * 2) {
            ++count;
        } else if (available < AUDIO_FRAME_SAMPLES / 2) {
            --count;
        }
        for (unsigned int i = 0; i < count; ++i) {
            s_mic_packet[i] = s_mic_ring[s_mic_tail++ % ARRAY_SIZE(s_mic_ring)];
        }
    } else {
        s_mic_buffered = false;
        memset(s_mic_packet, 0, count * sizeof(int16_t));
    }
    spin_unlock_irqrestore(&s_lock, flags);
    s_mic_busy = usbd_ep_start_write(USB_MIC_IN_EP, (const uint8_t *)s_mic_packet,
                                   count * sizeof(int16_t)) == 0;
}

static void mic_in(uint8_t ep, uint32_t length)
{
    (void)ep;
    (void)length;
    s_mic_busy = false;
    mic_send();
}

static void mic_set_stream(bool active)
{
    if (s_mic_ready == NULL || s_mic_active == active) {
        return;
    }
    uint32_t flags;
    spin_lock_irqsave(&s_lock, flags);
    s_mic_active = active;
    s_mic_tail = s_mic_head;
    s_mic_buffered = false;
    ++s_mic_generation;
    spin_unlock_irqrestore(&s_lock, flags);
    rtos_set_semaphore(&s_mic_ready);
    mic_send();
}

static void audio_event(uint8_t event, void *arg)
{
    if (event == USBD_EVENT_RESET || event == USBD_EVENT_DISCONNECTED) {
        s_mic_busy = false;
        s_status_ready = false;
        s_status_busy = false;
    } else if (event == USBD_EVENT_CONFIGURED || event == USBD_EVENT_RESUME) {
        s_status_ready = usb_device_is_configured();
    } else if (event == USBD_EVENT_SUSPEND) {
        s_status_ready = false;
    }
    if (s_ready == NULL) {
        return;
    }

    const struct usb_interface_descriptor *intf = arg;
    switch (event) {
    case USBD_EVENT_RESET:
    case USBD_EVENT_DISCONNECTED:
    case USBD_EVENT_CONFIGURED:
        s_stream_selected = false;
        audio_set_stream(false);
        s_mic_selected = false;
        mic_set_stream(false);
        break;
    case USBD_EVENT_SUSPEND:
        if (s_stream_selected) {
            audio_flush_out(false);
        }
        audio_set_stream(false);
        mic_set_stream(false);
        break;
    case USBD_EVENT_SET_INTERFACE:
        if (intf == NULL) {
            break;
        }
        if (intf->bInterfaceNumber == USB_MIC_INTERFACE) {
            s_mic_selected = intf->bAlternateSetting == 1;
            if (!s_mic_selected) {
                s_mic_busy = false;
            }
            mic_set_stream(s_mic_selected);
            break;
        }
        if (intf->bInterfaceNumber != USB_AUDIO_STREAM_INTERFACE) {
            break;
        }
        if (s_stream_selected || intf->bAlternateSetting == 1) {
            audio_flush_out(intf->bAlternateSetting == 1);
        }
        s_stream_selected = intf->bAlternateSetting == 1;
        audio_set_stream(s_stream_selected);
        if (s_stream_selected) {
            audio_arm_out();
        }
        break;
    case USBD_EVENT_RESUME:
        mic_set_stream(s_mic_selected);
        audio_set_stream(s_stream_selected);
        if (s_stream_selected) {
            audio_flush_out(true);
            audio_arm_out();
        }
        break;
    default:
        break;
    }
}

static void refresh_volume_display(void)
{
    if (usb_osd_is_open()) {
        usb_panel_refresh();
    }
}

unsigned int usb_audio_volume_percent(void)
{
    uint32_t flags;
    spin_lock_irqsave(&s_lock, flags);
    int volume = s_volume;
    bool mute = s_mute;
    spin_unlock_irqrestore(&s_lock, flags);
    if (mute) {
        return 0;
    }
    unsigned int low = 0;
    unsigned int high = ARRAY_SIZE(s_volume_steps) - 1;
    while (high - low > 1) {
        unsigned int mid = (low + high) / 2;
        if (volume < s_volume_steps[mid]) {
            high = mid;
        } else {
            low = mid;
        }
    }
    return volume - s_volume_steps[low] <= s_volume_steps[high] - volume ? low : high;
}

void usb_audio_set_volume_percent(unsigned int percent)
{
    if (percent >= ARRAY_SIZE(s_volume_steps)) {
        return;
    }
    uint32_t flags;
    bool changed = false;
    spin_lock_irqsave(&s_lock, flags);
    if (s_volume != s_volume_steps[percent]) {
        s_volume = s_volume_steps[percent];
        s_status_pending |= 1U << AUDIO_FU_CONTROL_VOLUME;
        changed = true;
    }
    if (s_mute != (percent == 0)) {
        s_mute = percent == 0;
        s_status_pending |= 1U << AUDIO_FU_CONTROL_MUTE;
        changed = true;
    }
    spin_unlock_irqrestore(&s_lock, flags);
    if (changed) {
        refresh_volume_display();
    }
}

void usb_audio_poll(void)
{
    uint32_t now = rtos_get_time();
    uint32_t irq = rtos_disable_int();
    audio_check_out(now);
    if (s_status_ready && !s_status_busy) {
        uint32_t flags;
        spin_lock_irqsave(&s_lock, flags);
        if (s_status_pending != 0) {
            uint8_t selector = __builtin_ctz(s_status_pending);
            s_status_packet[0] = 0;  /* Interface control. */
            s_status_packet[1] = AUDIO_REQUEST_CUR;
            s_status_packet[2] = 0;  /* Master channel. */
            s_status_packet[3] = selector;
            s_status_packet[4] = USB_AUDIO_CONTROL_INTERFACE;
            s_status_packet[5] = USB_AUDIO_FEATURE_UNIT;
            if (usbd_ep_start_write(USB_AUDIO_STATUS_EP, s_status_packet, sizeof(s_status_packet)) == 0) {
                s_status_pending &= ~(1U << selector);
                s_status_busy = true;
            }
        }
        spin_unlock_irqrestore(&s_lock, flags);
    }
    rtos_enable_int(irq);
}

static void audio_status_complete(uint8_t ep, uint32_t length)
{
    (void)ep;
    (void)length;
    s_status_busy = false;
}

static int audio_clock_control(struct usb_setup_packet *setup, uint8_t **data, uint32_t *len)
{
    static const uint8_t rate[] = { DBVAL(USB_AUDIO_RATE) };
    static const uint8_t range[] = { WBVAL(1), DBVAL(USB_AUDIO_RATE), DBVAL(USB_AUDIO_RATE), DBVAL(0) };
    if (!(setup->bmRequestType & USB_REQUEST_DIR_MASK) || LO_BYTE(setup->wValue) != 0) {
        return -1;
    }
    switch (HI_BYTE(setup->wValue)) {
    case AUDIO_CS_CONTROL_SAM_FREQ:
        if (setup->bRequest == AUDIO_REQUEST_CUR) {
            *data = (uint8_t *)rate;
            *len = sizeof(rate);
            return 0;
        }
        if (setup->bRequest == AUDIO_REQUEST_RANGE) {
            *data = (uint8_t *)range;
            *len = sizeof(range);
            return 0;
        }
        break;
    case AUDIO_CS_CONTROL_CLOCK_VALID:
        if (setup->bRequest == AUDIO_REQUEST_CUR) {
            (*data)[0] = 1;
            *len = 1;
            return 0;
        }
        break;
    default:
        break;
    }
    return -1;
}

static int audio_feature_control(struct usb_setup_packet *setup, uint8_t **data, uint32_t *len)
{
    if (HI_BYTE(setup->wIndex) == USB_AUDIO_CLOCK_SOURCE) {
        return audio_clock_control(setup, data, len);
    }
    if (HI_BYTE(setup->wIndex) != USB_AUDIO_FEATURE_UNIT || LO_BYTE(setup->wValue) != 0) {
        return -1;
    }

    uint8_t selector = HI_BYTE(setup->wValue);
    bool input = (setup->bmRequestType & USB_REQUEST_DIR_MASK) != 0;
    if (selector == AUDIO_FU_CONTROL_VOLUME && input && setup->bRequest == AUDIO_REQUEST_RANGE) {
        static const uint8_t range[] = { WBVAL(1), WBVAL(AUDIO_VOLUME_MIN), WBVAL(0), WBVAL(1) };
        *data = (uint8_t *)range;
        *len = sizeof(range);
        return 0;
    }
    if (setup->bRequest != AUDIO_REQUEST_CUR) {
        return -1;
    }

    uint32_t flags;
    switch (selector) {
    case AUDIO_FU_CONTROL_MUTE:
        if (setup->wLength != 1) {
            return -1;
        }
        spin_lock_irqsave(&s_lock, flags);
        if (input) {
            (*data)[0] = s_mute;
            *len = 1;
        } else {
            s_mute = (*data)[0] != 0;
        }
        spin_unlock_irqrestore(&s_lock, flags);
        break;
    case AUDIO_FU_CONTROL_VOLUME: {
        if (setup->wLength != 2) {
            return -1;
        }
        if (!input) {
            int16_t volume = read_sample(*data);
            if (volume < AUDIO_VOLUME_MIN || volume > 0) {
                return -1;
            }
            spin_lock_irqsave(&s_lock, flags);
            s_volume = volume;
            spin_unlock_irqrestore(&s_lock, flags);
        } else {
            spin_lock_irqsave(&s_lock, flags);
            int16_t volume = s_volume;
            spin_unlock_irqrestore(&s_lock, flags);
            (*data)[0] = (uint8_t)volume;
            (*data)[1] = (uint16_t)volume >> 8;
            *len = 2;
        }
        break;
    }
    default:
        return -1;
    }
    if (!input) {
        refresh_volume_display();
    }
    return 0;
}

static struct usbd_interface s_audio_control = {
    .class_interface_handler = audio_feature_control,
};

static struct usbd_interface s_audio_stream = {
    .notify_handler = audio_event,
};

/* The SDK dispatches UAC1 endpoint requests through interface 0. */
int usb_mic_ep_control(struct usb_setup_packet *setup, uint8_t **data, uint32_t *len)
{
    static const uint8_t rate[] = { USB_AUDIO_RATE & 0xff, (USB_AUDIO_RATE >> 8) & 0xff, USB_AUDIO_RATE >> 16 };
    if (setup->wIndex != USB_MIC_IN_EP ||
        setup->wValue != (AUDIO_EP_CONTROL_SAMPLING_FEQ << 8) ||
        setup->wLength != sizeof(rate)) {
        return -1;
    }
    switch (setup->bRequest) {
    case AUDIO_REQUEST_SET_CUR:
        return memcmp(*data, rate, sizeof(rate)) == 0 ? 0 : -1;
    case AUDIO_REQUEST_GET_CUR:
    case AUDIO_REQUEST_GET_MIN:
    case AUDIO_REQUEST_GET_MAX:
        *data = (uint8_t *)rate;
        *len = sizeof(rate);
        return 0;
    case AUDIO_REQUEST_GET_RES:
        memset(*data, 0, sizeof(rate));
        *len = sizeof(rate);
        return 0;
    default:
        return -1;
    }
}

static struct usbd_interface s_mic_control;
static struct usbd_interface s_mic_interface;
static struct usbd_endpoint s_mic_in = { .ep_addr = USB_MIC_IN_EP, .ep_cb = mic_in };

static struct usbd_endpoint s_audio_status_ep = {
    .ep_addr = USB_AUDIO_STATUS_EP, .ep_cb = audio_status_complete,
};

static struct usbd_endpoint s_audio_out = {
    .ep_addr = USB_AUDIO_OUT_EP,
    .ep_cb = audio_out,
};

void usb_audio_register(void)
{
    usbd_add_interface(&s_audio_control);
    usbd_add_interface(&s_audio_stream);
    usbd_add_interface(&s_mic_control);
    usbd_add_interface(&s_mic_interface);
    usbd_add_endpoint(&s_audio_out);
    usbd_add_endpoint(&s_audio_status_ep);
    usbd_add_endpoint(&s_mic_in);
}

static audio_play_t *open_speaker(void)
{
    audio_play_cfg_t config = DEFAULT_AUDIO_PLAY_CONFIG();
    config.sampRate = USB_AUDIO_RATE;
    config.frame_size = AUDIO_FRAME_SAMPLES * sizeof(int16_t);
    config.pool_size = 3 * config.frame_size;
    rtos_lock_mutex(&s_audio_hardware);
    audio_play_t *speaker = audio_play_create(AUDIO_PLAY_ONBOARD_SPEAKER, &config);
    if (speaker != NULL && audio_play_open(speaker) != BK_OK) {
        audio_play_destroy(speaker);
        speaker = NULL;
    }
    rtos_unlock_mutex(&s_audio_hardware);
    if (speaker != NULL) {
        bk_gpio_set_output_high(SPEAKER_PA_GPIO);
        rtos_delay_milliseconds(SPEAKER_PA_SETTLE_MS);
    }
    return speaker;
}

static bool close_speaker(audio_play_t *speaker)
{
    bk_gpio_set_output_low(SPEAKER_PA_GPIO);
    rtos_lock_mutex(&s_audio_hardware);
    bk_err_t ret = audio_play_close(speaker);
    rtos_unlock_mutex(&s_audio_hardware);
    if (ret != BK_OK) {
        return false;
    }
    audio_play_destroy(speaker);
    return true;
}

static void mic_worker(beken_thread_arg_t arg)
{
    (void)arg;
    int16_t frame[AUDIO_FRAME_SAMPLES];
    audio_record_t *mic = NULL;
    uint32_t opened = 0;

    for (;;) {
        uint32_t flags;
        spin_lock_irqsave(&s_lock, flags);
        bool active = s_mic_active && usb_osd_enabled(USB_OSD_MICROPHONE);
        uint32_t generation = s_mic_generation;
        spin_unlock_irqrestore(&s_lock, flags);

        if (mic != NULL && (!active || opened != generation)) {
            rtos_lock_mutex(&s_audio_hardware);
            bk_err_t ret = audio_record_close(mic);
            rtos_unlock_mutex(&s_audio_hardware);
            if (ret != BK_OK) {
                rtos_delay_milliseconds(100);
                continue;
            }
            audio_record_destroy(mic);
            mic = NULL;
        }
        if (!active) {
            rtos_get_semaphore(&s_mic_ready, 50);
        } else if (mic == NULL) {
            audio_record_cfg_t cfg = DEFAULT_AUDIO_RECORD_CONFIG();
            cfg.sampRate = USB_AUDIO_RATE;
            cfg.nChans = 1;
            cfg.adc_gain = 0x2d;
            cfg.mic_mode = AUDIO_MIC_MODE_DIFFEN;
            cfg.frame_size = sizeof(frame);
            cfg.pool_size = 3 * sizeof(frame);
            rtos_lock_mutex(&s_audio_hardware);
            mic = audio_record_create(AUDIO_RECORD_ONBOARD_MIC, &cfg);
            if (mic != NULL && audio_record_open(mic) != BK_OK) {
                audio_record_destroy(mic);
                mic = NULL;
            }
            rtos_unlock_mutex(&s_audio_hardware);
            opened = generation;
            if (mic == NULL) {
                BK_LOGE(TAG, "Microphone open failed\r\n");
                rtos_delay_milliseconds(250);
            } else {
                BK_LOGI(TAG, "USB microphone started at 48 kHz\r\n");
            }
        } else {
            int bytes = audio_record_read_data(mic, (char *)frame, sizeof(frame));
            if (bytes <= 0) {
                opened = generation - 1;
                continue;
            }
            unsigned int count = (unsigned int)bytes / sizeof(int16_t);
            spin_lock_irqsave(&s_lock, flags);
            if (s_mic_active && usb_osd_enabled(USB_OSD_MICROPHONE) &&
                generation == s_mic_generation) {
                unsigned int free = ARRAY_SIZE(s_mic_ring) - (s_mic_head - s_mic_tail);
                if (count > free) {
                    s_mic_tail += count - free;
                }
                for (unsigned int i = 0; i < count; ++i) {
                    s_mic_ring[s_mic_head++ % ARRAY_SIZE(s_mic_ring)] = frame[i];
                }
            }
            spin_unlock_irqrestore(&s_lock, flags);
        }
    }
}

static void audio_status(char *out, int size, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    uint32_t flags;
    spin_lock_irqsave(&s_lock, flags);
    uint32_t received = s_head;
    uint32_t buffered = s_head - s_tail;
    uint32_t written = s_written;
    uint32_t failures = s_write_failures;
    unsigned int input_peak = s_input_peak;
    unsigned int output_peak = s_output_peak;
    bool active = s_streaming;
    bool mute = s_mute;
    int volume = s_volume;
    spin_unlock_irqrestore(&s_lock, flags);
    snprintf(out, size, "active=%u mute=%u volume256=%d rx=%lu buffer=%lu dac=%lu errors=%lu peak=%u/%u\r\n",
             active, mute, volume, (unsigned long)received, (unsigned long)buffered,
             (unsigned long)written, (unsigned long)failures, input_peak, output_peak);
}

static void audio_rx_status(char *out, int size, int argc, char **argv)
{
    (void)argc;
    (void)argv;
    uint32_t flags;
    spin_lock_irqsave(&s_lock, flags);
    uint32_t packets = s_raw_packets;
    uint32_t bytes = s_raw_bytes;
    uint32_t empty = s_raw_empty;
    uint32_t invalid = s_raw_invalid;
    uint32_t last = s_raw_last_length;
    uint32_t arm_errors = s_rx_arm_errors;
    uint32_t recoveries = s_rx_recoveries;
    spin_unlock_irqrestore(&s_lock, flags);
    snprintf(out, size, "OUT 0x04 packets=%lu bytes=%lu empty=%lu invalid=%lu last=%lu arm_errors=%lu recoveries=%lu\r\n",
             (unsigned long)packets, (unsigned long)bytes, (unsigned long)empty,
             (unsigned long)invalid, (unsigned long)last, (unsigned long)arm_errors,
             (unsigned long)recoveries);
}

static void audio_rx_hw_status(char *out, int size, int argc, char **argv)
{
    (void)argv;
    uint32_t flags;
    spin_lock_irqsave(&s_lock, flags);
    if (argc == 2) {
        s_rx_rearm_requested = true;
    }
    snprintf(out, size, "frame=%u maxp=%u csr=%04x count=%u rxie=%04x fifo=%u/%u addr=%u power=%02x lpm=%02x\r\n",
             s_rx_hw.frame, s_rx_hw.max_packet, s_rx_hw.csr, s_rx_hw.count, s_rx_hw.irq_enable,
             s_rx_hw.fifo_address, s_rx_hw.fifo_size, s_rx_hw.address, s_rx_hw.power, s_rx_hw.lpm);
    spin_unlock_irqrestore(&s_lock, flags);
}

static const struct cli_command s_audio_commands[] = {
    { "usb_audio", "Show USB audio playback status", audio_status },
    { "usb_audio_rx", "Show USB audio OUT packets before parsing", audio_rx_status },
    { "usb_audio_hw", "Show USB audio RX hardware state [rearm]", audio_rx_hw_status },
};

static void audio_worker(beken_thread_arg_t arg)
{
    (void)arg;
    audio_play_t *speaker = NULL;
    uint32_t generation = 0;
    int16_t frame[AUDIO_FRAME_SAMPLES];
    int16_t applied_volume = 1;
    int32_t gain = 0;

    for (;;) {
        uint32_t flags;
        spin_lock_irqsave(&s_lock, flags);
        uint32_t stream = s_generation;
        bool speaker_enabled = usb_osd_enabled(USB_OSD_SPEAKER);
        bool active = s_streaming && speaker_enabled;
        if (!speaker_enabled) {
            s_tail = s_head;
        }
        uint32_t available = s_head - s_tail;
        int16_t volume = s_volume;
        bool mute = s_mute;
        if (active && speaker != NULL && stream == generation && available >= AUDIO_FRAME_SAMPLES) {
            /* Discard one extra sample when the DAC clock falls behind USB. */
            if (available > AUDIO_PREROLL_SAMPLES + AUDIO_FRAME_SAMPLES) {
                ++s_tail;
            }
            for (unsigned int i = 0; i < AUDIO_FRAME_SAMPLES; ++i) {
                frame[i] = s_ring[s_tail++ % AUDIO_RING_SAMPLES];
            }
        }
        spin_unlock_irqrestore(&s_lock, flags);

        if (speaker != NULL && (!active || stream != generation)) {
            if (close_speaker(speaker)) {
                speaker = NULL;
            } else {
                rtos_delay_milliseconds(50);
                continue;
            }
        }

        if (!active || available < (speaker == NULL ? AUDIO_PREROLL_SAMPLES : AUDIO_FRAME_SAMPLES)) {
            rtos_get_semaphore(&s_ready, speaker == NULL ? 50 : 5);
        } else if (speaker == NULL) {
            speaker = open_speaker();
            generation = stream;
            if (speaker == NULL) {
                BK_LOGE(TAG, "Speaker open failed\r\n");
                rtos_delay_milliseconds(250);
            } else {
                BK_LOGI(TAG, "USB playback started at 48 kHz\r\n");
            }
        } else {
            uint16_t input_peak = 0;
            uint16_t output_peak = 0;
            if (volume != applied_volume) {
                gain = AUDIO_GAIN_ONE;
                for (int db = 0; db > volume; db -= 256) {
                    gain = gain * AUDIO_GAIN_MINUS_1_DB / AUDIO_GAIN_ONE;
                }
                applied_volume = volume;
            }
            int32_t local_gain = mute ? 0 : gain;
            for (unsigned int i = 0; i < AUDIO_FRAME_SAMPLES; ++i) {
                uint16_t input = frame[i] < 0 ? -frame[i] : frame[i];
                if (input > input_peak) {
                    input_peak = input;
                }
                frame[i] = frame[i] * local_gain / AUDIO_GAIN_ONE;
                uint16_t output = frame[i] < 0 ? -frame[i] : frame[i];
                if (output > output_peak) {
                    output_peak = output;
                }
            }
            bk_err_t count = audio_play_write_data(speaker, (char *)frame, sizeof(frame));
            spin_lock_irqsave(&s_lock, flags);
            s_input_peak = input_peak;
            s_output_peak = output_peak;
            if (count < 0) {
                ++s_write_failures;
            } else {
                s_written += (uint32_t)count / sizeof(int16_t);
            }
            spin_unlock_irqrestore(&s_lock, flags);
            if (count < 0) {
                BK_LOGW(TAG, "Speaker write timed out, reopening DAC\r\n");
                if (close_speaker(speaker)) {
                    speaker = NULL;
                }
                rtos_delay_milliseconds(50);
            }
        }
    }
}

bk_err_t usb_audio_init(void)
{
    BK_RETURN_ON_ERR(bk_gpio_disable_input(SPEAKER_PA_GPIO));
    BK_RETURN_ON_ERR(bk_gpio_enable_output(SPEAKER_PA_GPIO));
    BK_RETURN_ON_ERR(bk_gpio_set_output_low(SPEAKER_PA_GPIO));
    BK_RETURN_ON_ERR(rtos_init_mutex(&s_audio_hardware));
    BK_RETURN_ON_ERR(rtos_init_semaphore(&s_ready, 1));
    bk_err_t ret = rtos_create_thread(&s_worker, BEKEN_DEFAULT_WORKER_PRIORITY, "usb_audio",
                                      audio_worker, 3072, NULL);
    if (ret != BK_OK) {
        rtos_deinit_semaphore(&s_ready);
    } else {
        cli_register_commands(s_audio_commands, ARRAY_SIZE(s_audio_commands));
        ret = rtos_init_semaphore(&s_mic_ready, 1);
        if (ret == BK_OK) {
            ret = rtos_create_thread(&s_mic_worker, BEKEN_DEFAULT_WORKER_PRIORITY, "usb_mic",
                                     mic_worker, 3072, NULL);
            if (ret != BK_OK) {
                rtos_deinit_semaphore(&s_mic_ready);
            }
        }
    }
    return ret;
}
