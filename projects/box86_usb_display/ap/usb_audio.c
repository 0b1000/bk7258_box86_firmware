#include "usb_audio.h"

#include <audio_play.h>
#include <audio_record.h>
#include <stdio.h>
#include "FreeRTOS.h"
#include <components/bk_audio/audio_pipeline/ringbuf.h>
#include <components/cherryusb/usbd_core.h>
#include <components/log.h>
#include <driver/gpio.h>
#include <os/os.h>
#include "cli.h"
#include "spinlock.h"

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
    if (!s_streaming) {
        return;
    }

    if (length != 0 && length <= sizeof(s_usb_packet) && length % 4 == 0) {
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
    usbd_ep_start_read(ep, s_usb_packet, sizeof(s_usb_packet));
}

static void mic_send(void)
{
    if (!s_mic_active || s_mic_busy) {
        return;
    }
    uint32_t flags;
    spin_lock_irqsave(&s_lock, flags);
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
        audio_set_stream(false);
        mic_set_stream(false);
        break;
    case USBD_EVENT_SET_INTERFACE:
        if (intf == NULL) {
            break;
        }
        if (intf->bInterfaceNumber == USB_MIC_INTERFACE) {
            s_mic_selected = intf->bAlternateSetting == 1;
            mic_set_stream(s_mic_selected);
            break;
        }
        if (intf->bInterfaceNumber != USB_AUDIO_STREAM_INTERFACE) {
            break;
        }
        s_stream_selected = intf->bAlternateSetting == 1;
        audio_set_stream(s_stream_selected &&
                         usbd_ep_start_read(USB_AUDIO_OUT_EP, s_usb_packet, sizeof(s_usb_packet)) == 0);
        break;
    case USBD_EVENT_RESUME:
        mic_set_stream(s_mic_selected);
        audio_set_stream(s_stream_selected &&
                         usbd_ep_start_read(USB_AUDIO_OUT_EP, s_usb_packet, sizeof(s_usb_packet)) == 0);
        break;
    default:
        break;
    }
}

static int audio_feature_control(struct usb_setup_packet *setup, uint8_t **data, uint32_t *len)
{
    if (HI_BYTE(setup->wIndex) != USB_AUDIO_FEATURE_UNIT || LO_BYTE(setup->wValue) != 0) {
        return -1;
    }
    uint32_t flags;
    if (HI_BYTE(setup->wValue) == AUDIO_FU_CONTROL_MUTE && setup->wLength == 1) {
        spin_lock_irqsave(&s_lock, flags);
        if (setup->bRequest == AUDIO_REQUEST_SET_CUR) {
            s_mute = (*data)[0] != 0;
        }
        (*data)[0] = s_mute;
        spin_unlock_irqrestore(&s_lock, flags);
        *len = 1;
        return setup->bRequest == AUDIO_REQUEST_SET_CUR || setup->bRequest == AUDIO_REQUEST_GET_CUR ? 0 : -1;
    }
    if (HI_BYTE(setup->wValue) != AUDIO_FU_CONTROL_VOLUME || setup->wLength != 2) {
        return -1;
    }

    int16_t volume;
    switch (setup->bRequest) {
    case AUDIO_REQUEST_SET_CUR:
        volume = read_sample(*data);
        if (volume < AUDIO_VOLUME_MIN || volume > 0) {
            return -1;
        }
        spin_lock_irqsave(&s_lock, flags);
        s_volume = volume;
        spin_unlock_irqrestore(&s_lock, flags);
        return 0;
    case AUDIO_REQUEST_GET_CUR:
        spin_lock_irqsave(&s_lock, flags);
        volume = s_volume;
        spin_unlock_irqrestore(&s_lock, flags);
        break;
    case AUDIO_REQUEST_GET_MIN:
        volume = AUDIO_VOLUME_MIN;
        break;
    case AUDIO_REQUEST_GET_MAX:
        volume = 0;
        break;
    case AUDIO_REQUEST_GET_RES:
        volume = 256;
        break;
    default:
        return -1;
    }
    (*data)[0] = (uint8_t)volume;
    (*data)[1] = (uint16_t)volume >> 8;
    *len = 2;
    return 0;
}

int usb_audio_ep_control(struct usb_setup_packet *setup, uint8_t **data, uint32_t *len)
{
    if ((setup->wIndex != USB_AUDIO_OUT_EP && setup->wIndex != USB_MIC_IN_EP) ||
        setup->wValue != (AUDIO_EP_CONTROL_SAMPLING_FEQ << 8) ||
        setup->wLength != 3) {
        return -1;
    }
    switch (setup->bRequest) {
    case AUDIO_REQUEST_SET_CUR:
        return (*data)[0] == (USB_AUDIO_RATE & 0xff) && (*data)[1] == (USB_AUDIO_RATE >> 8) &&
               (*data)[2] == 0 ? 0 : -1;
    case AUDIO_REQUEST_GET_CUR:
    case AUDIO_REQUEST_GET_MIN:
    case AUDIO_REQUEST_GET_MAX:
        (*data)[0] = USB_AUDIO_RATE & 0xff;
        (*data)[1] = USB_AUDIO_RATE >> 8;
        (*data)[2] = 0;
        *len = 3;
        return 0;
    case AUDIO_REQUEST_GET_RES:
        memset(*data, 0, 3);
        *len = 3;
        return 0;
    default:
        return -1;
    }
}

static struct usbd_interface s_audio_control = {
    .class_interface_handler = audio_feature_control,
};

static struct usbd_interface s_audio_stream = {
    .notify_handler = audio_event,
};

static struct usbd_interface s_mic_interface;
static struct usbd_endpoint s_mic_in = { .ep_addr = USB_MIC_IN_EP, .ep_cb = mic_in };

static struct usbd_endpoint s_audio_out = {
    .ep_addr = USB_AUDIO_OUT_EP,
    .ep_cb = audio_out,
};

void usb_audio_register(void)
{
    usbd_add_interface(&s_audio_control);
    usbd_add_interface(&s_audio_stream);
    usbd_add_interface(&s_mic_interface);
    usbd_add_endpoint(&s_audio_out);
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
        bool active = s_mic_active;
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
            rtos_get_semaphore(&s_mic_ready, BEKEN_WAIT_FOREVER);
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
            if (s_mic_active && generation == s_mic_generation) {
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

static const struct cli_command s_audio_status = {
    "usb_audio", "Show USB audio playback status", audio_status,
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
        bool active = s_streaming;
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
            rtos_get_semaphore(&s_ready, speaker == NULL ? BEKEN_WAIT_FOREVER : 5);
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
            for (unsigned int i = 0; i < AUDIO_FRAME_SAMPLES; ++i) {
                uint16_t input = frame[i] < 0 ? -frame[i] : frame[i];
                if (input > input_peak) {
                    input_peak = input;
                }
                frame[i] = mute ? 0 : frame[i] * gain / AUDIO_GAIN_ONE;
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
        cli_register_commands(&s_audio_status, 1);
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
