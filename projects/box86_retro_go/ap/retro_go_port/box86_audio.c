#include <stddef.h>
#include <stdint.h>

#include <common/bk_err.h>
#include <FreeRTOS.h>
#include <task.h>
#include <audio_play.h>
#include <components/log.h>
#include <driver/gpio.h>

#include "rg_audio.h"

#define TAG "retro_audio"
#define PA_GPIO GPIO_5
#define MAX_DAC_GAIN 0x3f
#define PCM_CHUNK_SAMPLES 256
/* Keep audio DMA drain above Retro-Go, display, touch, and USB gamepad tasks. */
#define SPEAKER_TASK_NATIVE_PRIO (configMAX_PRIORITIES - 1 - 1)

static audio_play_t *s_speaker;
static int s_volume = 50;
static bool s_muted;

static int dac_gain(void)
{
    return (s_volume * MAX_DAC_GAIN + 50) / 100;
}

static bool speaker_init(int device, int sample_rate)
{
    if (device != 0 || sample_rate <= 0 || sample_rate > 48000 || s_speaker != NULL)
        return false;

    audio_play_cfg_t config = DEFAULT_AUDIO_PLAY_CONFIG();
    config.port = 0;
    config.nChans = 1;
    config.sampRate = sample_rate;
    config.bitsPerSample = 16;
    config.volume = dac_gain();
    config.play_mode = AUDIO_PLAY_MODE_DIFFEN;
    // The SDK playback thread drains an internal, bounded ring into DAC DMA.
    config.frame_size = ((sample_rate / 100 + 1) & ~1) * sizeof(int16_t);
    config.pool_size = config.frame_size * 6;

    bk_gpio_disable_input(PA_GPIO);
    bk_gpio_enable_output(PA_GPIO);
    bk_gpio_set_output_low(PA_GPIO);

    audio_play_t *speaker = audio_play_create(AUDIO_PLAY_ONBOARD_SPEAKER, &config);
    if (speaker == NULL) {
        BK_LOGE(TAG, "Could not allocate the speaker backend\r\n");
        return false;
    }
    bk_err_t result = audio_play_open(speaker);
    if (result != BK_OK) {
        BK_LOGE(TAG, "Speaker open failed at %d Hz: %d\r\n", sample_rate, result);
        audio_play_destroy(speaker);
        return false;
    }

    TaskHandle_t spk_task = xTaskGetHandle("spk_data_rd");
    if (spk_task != NULL)
        vTaskPrioritySet(spk_task, SPEAKER_TASK_NATIVE_PRIO);

    s_speaker = speaker;
    if (!s_muted && s_volume > 0)
        bk_gpio_set_output_high(PA_GPIO);
    BK_LOGI(TAG, "Board speaker ready at %d Hz, 16-bit mono\r\n", sample_rate);
    return true;
}

static bool speaker_deinit(void)
{
    if (s_speaker == NULL)
        return true;

    bk_gpio_set_output_low(PA_GPIO);
    audio_play_t *speaker = s_speaker;
    s_speaker = NULL;
    return audio_play_destroy(speaker) == BK_OK;
}

static bool speaker_submit(const rg_audio_frame_t *frames, size_t count)
{
    if (s_speaker == NULL)
        return false;

    int16_t mono[PCM_CHUNK_SAMPLES];
    while (count > 0) {
        size_t samples = count < PCM_CHUNK_SAMPLES ? count : PCM_CHUNK_SAMPLES;
        for (size_t i = 0; i < samples; ++i)
            mono[i] = (int16_t)(((int32_t)frames[i].left + frames[i].right) / 2);

        // Blocking on the speaker ring provides the native Retro-Go core pacing.
        // Its DMA reader supplies silence when the producer has nothing queued.
        bk_err_t result = audio_play_write_data(s_speaker, (char *)mono,
                                                  samples * sizeof(mono[0]));
        if (result != (bk_err_t)(samples * sizeof(mono[0]))) {
            BK_LOGW(TAG, "Speaker PCM write failed: %d\r\n", result);
            return false;
        }
        frames += samples;
        count -= samples;
    }
    return true;
}

static void update_pa(void)
{
    if (s_speaker != NULL && !s_muted && s_volume > 0)
        bk_gpio_set_output_high(PA_GPIO);
    else
        bk_gpio_set_output_low(PA_GPIO);
}

static bool speaker_set_mute(bool muted)
{
    s_muted = muted;
    update_pa();
    return true;
}

static bool speaker_set_volume(int percent)
{
    s_volume = percent < 0 ? 0 : (percent > 100 ? 100 : percent);
    update_pa();
    return s_speaker != NULL && audio_play_set_volume(s_speaker, dac_gain()) == BK_OK;
}

const rg_audio_driver_t rg_audio_driver_box86 = {
    .name = "box86",
    .init = speaker_init,
    .deinit = speaker_deinit,
    .submit = speaker_submit,
    .set_mute = speaker_set_mute,
    .set_volume = speaker_set_volume,
};
