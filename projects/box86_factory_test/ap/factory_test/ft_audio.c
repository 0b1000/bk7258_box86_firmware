#include "ft_common.h"

#include <string.h>
#include <os/os.h>
#include <os/mem.h>
#include <components/log.h>
#include <driver/gpio.h>
#include <audio_play.h>
#include <audio_record.h>

#define TAG "ft_audio"

#define FT_AUDIO_PA_GPIO            GPIO_5
#define FT_AUDIO_PA_SETTLE_MS       15
#define FT_AUDIO_SAMPLE_RATE        16000
#define FT_AUDIO_CHANNELS           1
#define FT_AUDIO_BITS               16
#define FT_AUDIO_BYTES_PER_SAMPLE   2
#define FT_AUDIO_FRAME_SAMPLES      320     /* 20 ms @ 16 kHz */
#define FT_AUDIO_FRAME_BYTES        (FT_AUDIO_FRAME_SAMPLES * FT_AUDIO_BYTES_PER_SAMPLE) /* 640 B */
#define FT_AUDIO_POOL_BYTES         (FT_AUDIO_FRAME_BYTES * 4)
#define FT_AUDIO_DEF_TONE_FREQ_HZ   1000
#define FT_AUDIO_DEF_TONE_MS        1200
#define FT_AUDIO_DEF_REC_MS         2000
#define FT_AUDIO_MAX_REC_MS         4000
#define FT_AUDIO_TRANSIENT_SKIP_MS  40
#define FT_AUDIO_LOOP_SETTLE_MS     160
#define FT_AUDIO_PLAY_DRAIN_MS      50
#define FT_AUDIO_VALID_PEAK_MIN     25
#define FT_AUDIO_LOOP_PEAK_MIN      200
#define FT_AUDIO_LOOP_RMS_MIN       50U
#define FT_AUDIO_LOOP_TONE_PCT_MIN  5U
#define FT_AUDIO_SPK_VOLUME_MAX     0x3f
#define FT_AUDIO_DEF_VOL_PCT        71U     /* Maps to default DAC gain 0x2d (45/63) */
#define FT_AUDIO_MIC_GAIN           0x2d
#define FT_AUDIO_TASK_STACK         4096
#define FT_AUDIO_TASK_PRIO          5

typedef enum {
    FT_AUDIO_TASK_NONE = 0,
    FT_AUDIO_TASK_TONE,
    FT_AUDIO_TASK_RECORD,
    FT_AUDIO_TASK_PLAY_RECORD
} ft_audio_task_op_t;

typedef struct {
    ft_audio_task_op_t op;
    uint32_t freq_hz;
    uint32_t duration_ms;
} ft_audio_task_req_t;

typedef struct {
    bool initialized;
    beken_mutex_t mutex;
    volatile bool worker_running;
    volatile bool stop_req;
    ft_audio_info_t info;
    audio_play_t *active_play;
    uint8_t *rec_buf;
    uint32_t rec_buf_cap;
} ft_audio_ctx_t;

static ft_audio_ctx_t s_audio = {0};

/* 256-point Q15 sine lookup table (peak = 16000 to avoid DAC saturation) */
static const int16_t s_sine_lut[256] = {
        0,    393,    785,   1177,   1568,   1958,   2347,   2735,
     3121,   3505,   3887,   4267,   4644,   5019,   5390,   5758,
     6123,   6484,   6841,   7194,   7543,   7887,   8226,   8561,
     8890,   9214,   9532,   9845,  10151,  10452,  10746,  11034,
    11315,  11589,  11856,  12116,  12369,  12614,  12852,  13082,
    13304,  13518,  13724,  13922,  14111,  14292,  14464,  14628,
    14783,  14929,  15066,  15194,  15313,  15422,  15523,  15614,
    15695,  15768,  15830,  15883,  15927,  15961,  15985,  16000,
    16005,  16000,  15985,  15961,  15927,  15883,  15830,  15768,
    15695,  15614,  15523,  15422,  15313,  15194,  15066,  14929,
    14783,  14628,  14464,  14292,  14111,  13922,  13724,  13518,
    13304,  13082,  12852,  12614,  12369,  12116,  11856,  11589,
    11315,  11034,  10746,  10452,  10151,   9845,   9532,   9214,
     8890,   8561,   8226,   7887,   7543,   7194,   6841,   6484,
     6123,   5758,   5390,   5019,   4644,   4267,   3887,   3505,
     3121,   2735,   2347,   1958,   1568,   1177,    785,    393,
        0,   -393,   -785,  -1177,  -1568,  -1958,  -2347,  -2735,
    -3121,  -3505,  -3887,  -4267,  -4644,  -5019,  -5390,  -5758,
    -6123,  -6484,  -6841,  -7194,  -7543,  -7887,  -8226,  -8561,
    -8890,  -9214,  -9532,  -9845, -10151, -10452, -10746, -11034,
   -11315, -11589, -11856, -12116, -12369, -12614, -12852, -13082,
   -13304, -13518, -13724, -13922, -14111, -14292, -14464, -14628,
   -14783, -14929, -15066, -15194, -15313, -15422, -15523, -15614,
   -15695, -15768, -15830, -15883, -15927, -15961, -15985, -16000,
   -16005, -16000, -15985, -15961, -15927, -15883, -15830, -15768,
   -15695, -15614, -15523, -15422, -15313, -15194, -15066, -14929,
   -14783, -14628, -14464, -14292, -14111, -13922, -13724, -13518,
   -13304, -13082, -12852, -12614, -12369, -12116, -11856, -11589,
   -11315, -11034, -10746, -10452, -10151,  -9845,  -9532,  -9214,
    -8890,  -8561,  -8226,  -7887,  -7543,  -7194,  -6841,  -6484,
    -6123,  -5758,  -5390,  -5019,  -4644,  -4267,  -3887,  -3505,
    -3121,  -2735,  -2347,  -1958,  -1568,  -1177,   -785,   -393
};

static uint16_t ft_isqrt64(uint64_t val)
{
    uint64_t res = 0;
    uint64_t bit = (uint64_t)1 << 62;

    while (bit > val) {
        bit >>= 2;
    }
    while (bit != 0) {
        if (val >= res + bit) {
            val -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return (res > 65535U) ? 65535U : (uint16_t)res;
}

static void ft_audio_pa_set(bool enable)
{
    if (enable) {
        bk_gpio_set_output_high(FT_AUDIO_PA_GPIO);
        rtos_delay_milliseconds(FT_AUDIO_PA_SETTLE_MS);
    } else {
        bk_gpio_set_output_low(FT_AUDIO_PA_GPIO);
    }
}

static void ft_audio_set_state(ft_audio_state_t state, int32_t last_err)
{
    rtos_lock_mutex(&s_audio.mutex);
    s_audio.info.state = state;
    s_audio.info.last_err = last_err;
    rtos_unlock_mutex(&s_audio.mutex);
    ft_ui_notify_update(FT_ITEM_AUDIO);
}

static int ft_audio_pct_to_gain(uint8_t pct)
{
    if (pct == 0U) {
        return 0;
    }
    if (pct >= 100U) {
        return FT_AUDIO_SPK_VOLUME_MAX;
    }
    int gain = (int)(((uint32_t)pct * (uint32_t)FT_AUDIO_SPK_VOLUME_MAX + 50U) / 100U);
    if (gain > FT_AUDIO_SPK_VOLUME_MAX) {
        gain = FT_AUDIO_SPK_VOLUME_MAX;
    }
    return gain;
}

static audio_play_t *ft_audio_open_speaker(void)
{
    uint8_t vol_pct = FT_AUDIO_DEF_VOL_PCT;
    rtos_lock_mutex(&s_audio.mutex);
    vol_pct = s_audio.info.volume_pct;
    rtos_unlock_mutex(&s_audio.mutex);

    audio_play_cfg_t cfg = DEFAULT_AUDIO_PLAY_CONFIG();
    cfg.port = 0;
    cfg.nChans = FT_AUDIO_CHANNELS;
    cfg.sampRate = FT_AUDIO_SAMPLE_RATE;
    cfg.bitsPerSample = FT_AUDIO_BITS;
    cfg.volume = ft_audio_pct_to_gain(vol_pct);
    cfg.play_mode = AUDIO_PLAY_MODE_DIFFEN;
    cfg.frame_size = FT_AUDIO_FRAME_BYTES;
    cfg.pool_size = FT_AUDIO_POOL_BYTES;

    audio_play_t *play = audio_play_create(AUDIO_PLAY_ONBOARD_SPEAKER, &cfg);
    if (play == NULL) {
        BK_LOGE(TAG, "audio_play_create failed\r\n");
        return NULL;
    }

    if (audio_play_open(play) != BK_OK) {
        BK_LOGE(TAG, "audio_play_open failed\r\n");
        audio_play_destroy(play);
        return NULL;
    }

    rtos_lock_mutex(&s_audio.mutex);
    s_audio.active_play = play;
    rtos_unlock_mutex(&s_audio.mutex);

    return play;
}

static void ft_audio_close_speaker(audio_play_t *play, bool flush_silence)
{
    rtos_lock_mutex(&s_audio.mutex);
    if (s_audio.active_play == play) {
        s_audio.active_play = NULL;
    }
    rtos_unlock_mutex(&s_audio.mutex);

    if (play != NULL) {
        if (flush_silence) {
            int16_t silence[FT_AUDIO_FRAME_SAMPLES] = {0};
            audio_play_write_data(play, (char *)silence, sizeof(silence));
            rtos_delay_milliseconds(FT_AUDIO_PLAY_DRAIN_MS);
        }
        audio_play_close(play);
        audio_play_destroy(play);
    }
    ft_audio_pa_set(false);
}

static void ft_audio_calc_pcm_stats(const int16_t *samples, uint32_t sample_count,
                                    int16_t *out_peak, uint16_t *out_rms)
{
    if (samples == NULL || sample_count == 0) {
        *out_peak = 0;
        *out_rms = 0;
        return;
    }

    /* Skip initial ADC bias turn-on transient when buffer is long enough */
    uint32_t skip = (FT_AUDIO_SAMPLE_RATE / 1000) * FT_AUDIO_TRANSIENT_SKIP_MS;
    if (sample_count > skip + FT_AUDIO_FRAME_SAMPLES) {
        samples += skip;
        sample_count -= skip;
    }

    int64_t sum = 0;
    for (uint32_t i = 0; i < sample_count; i++) {
        sum += samples[i];
    }
    int32_t dc_offset = (int32_t)(sum / (int64_t)sample_count);

    int32_t max_abs = 0;
    uint64_t sum_sq = 0;
    for (uint32_t i = 0; i < sample_count; i++) {
        int32_t diff = (int32_t)samples[i] - dc_offset;
        int32_t abs_v = (diff < 0) ? -diff : diff;
        if (abs_v > max_abs) {
            max_abs = abs_v;
        }
        sum_sq += (uint64_t)((int64_t)diff * (int64_t)diff);
    }

    if (max_abs > 32767) {
        max_abs = 32767;
    }
    *out_peak = (int16_t)max_abs;
    *out_rms = ft_isqrt64(sum_sq / sample_count);
}

/* Exact 1 kHz energy ratio (%) at 16 kHz sample rate (16 samples per period) */
static uint16_t ft_audio_calc_1khz_ratio_pct(const int16_t *samples, uint32_t sample_count)
{
    static const int32_t k_cos_q14[16] = {
         16384,  15137,  11585,   6270,      0,  -6270, -11585, -15137,
        -16384, -15137, -11585,  -6270,      0,   6270,  11585,  15137
    };
    static const int32_t k_sin_q14[16] = {
             0,   6270,  11585,  15137,  16384,  15137,  11585,   6270,
             0,  -6270, -11585, -15137, -16384, -15137, -11585,  -6270
    };

    uint32_t skip = (FT_AUDIO_SAMPLE_RATE / 1000U) * FT_AUDIO_LOOP_SETTLE_MS;
    if (sample_count <= skip + 64U) {
        return 0U;
    }
    samples += skip;
    sample_count -= skip;
    sample_count &= ~15U;
    if (sample_count == 0U) {
        return 0U;
    }

    int64_t sum = 0;
    for (uint32_t i = 0; i < sample_count; i++) {
        sum += samples[i];
    }
    int32_t dc = (int32_t)(sum / (int64_t)sample_count);

    int64_t cos_acc = 0;
    int64_t sin_acc = 0;
    uint64_t sum_sq = 0;
    for (uint32_t i = 0; i < sample_count; i++) {
        int32_t x = (int32_t)samples[i] - dc;
        uint32_t phase = i & 15U;
        cos_acc += (int64_t)x * k_cos_q14[phase];
        sin_acc += (int64_t)x * k_sin_q14[phase];
        sum_sq += (uint64_t)((int64_t)x * (int64_t)x);
    }
    if (sum_sq == 0ULL) {
        return 0U;
    }

    int64_t c = cos_acc >> 14;
    int64_t s = sin_acc >> 14;
    uint64_t tone_energy_x_n = (2ULL * (uint64_t)(c * c + s * s)) / sample_count;
    uint64_t pct = (tone_energy_x_n * 100ULL) / sum_sq;
    return (pct > 100ULL) ? 100U : (uint16_t)pct;
}

static bk_err_t ft_audio_exec_play_tone(uint32_t freq_hz, uint32_t duration_ms)
{
    if (freq_hz == 0) {
        freq_hz = FT_AUDIO_DEF_TONE_FREQ_HZ;
    }
    if (duration_ms == 0) {
        duration_ms = FT_AUDIO_DEF_TONE_MS;
    }

    rtos_lock_mutex(&s_audio.mutex);
    s_audio.info.state = FT_AUDIO_PLAYING_TONE;
    s_audio.info.tone_done = false;
    s_audio.info.last_err = BK_OK;
    rtos_unlock_mutex(&s_audio.mutex);
    ft_ui_notify_update(FT_ITEM_AUDIO);

    ft_audio_pa_set(true);

    audio_play_t *play = ft_audio_open_speaker();
    if (play == NULL) {
        ft_audio_pa_set(false);
        ft_audio_set_state(FT_AUDIO_IDLE, BK_FAIL);
        return BK_FAIL;
    }

    uint32_t total_frames = (duration_ms + 19U) / 20U;
    uint32_t phase = 0;
    uint32_t phase_inc = (uint32_t)(((uint64_t)freq_hz << 32) / FT_AUDIO_SAMPLE_RATE);
    int16_t frame_buf[FT_AUDIO_FRAME_SAMPLES];
    bk_err_t ret = BK_OK;

    for (uint32_t f = 0; f < total_frames; f++) {
        if (s_audio.stop_req) {
            ret = BK_OK;
            break;
        }

        for (uint32_t i = 0; i < FT_AUDIO_FRAME_SAMPLES; i++) {
            frame_buf[i] = s_sine_lut[phase >> 24];
            phase += phase_inc;
        }

        /* onboard_speaker_play_write returns bytes written (> 0) on success, BK_FAIL (< 0) on error */
        int w_ret = audio_play_write_data(play, (char *)frame_buf, FT_AUDIO_FRAME_BYTES);
        if (w_ret < 0) {
            BK_LOGE(TAG, "audio_play_write_data failed: %d\r\n", w_ret);
            ret = BK_FAIL;
            break;
        }
    }

    ft_audio_close_speaker(play, (ret == BK_OK && !s_audio.stop_req));

    rtos_lock_mutex(&s_audio.mutex);
    s_audio.info.state = FT_AUDIO_IDLE;
    s_audio.info.tone_done = (ret == BK_OK && !s_audio.stop_req);
    s_audio.info.last_err = ret;
    rtos_unlock_mutex(&s_audio.mutex);
    ft_ui_notify_update(FT_ITEM_AUDIO);

    BK_LOGI(TAG, "play tone %uHz %ums done, ret=%d\r\n",
            (unsigned int)freq_hz, (unsigned int)duration_ms, ret);
    return ret;
}

static bk_err_t ft_audio_ensure_rec_buffer(uint32_t need_bytes)
{
    if (s_audio.rec_buf != NULL && s_audio.rec_buf_cap >= need_bytes) {
        return BK_OK;
    }

    if (s_audio.rec_buf != NULL) {
        psram_free(s_audio.rec_buf);
        s_audio.rec_buf = NULL;
        s_audio.rec_buf_cap = 0;
    }

    s_audio.rec_buf = (uint8_t *)psram_malloc(need_bytes);
    if (s_audio.rec_buf == NULL) {
        BK_LOGE(TAG, "psram_malloc(%u) failed\r\n", (unsigned int)need_bytes);
        return BK_ERR_NO_MEM;
    }

    s_audio.rec_buf_cap = need_bytes;
    return BK_OK;
}

static bk_err_t ft_audio_exec_record(uint32_t duration_ms)
{
    if (duration_ms == 0) {
        duration_ms = FT_AUDIO_DEF_REC_MS;
    }
    if (duration_ms > FT_AUDIO_MAX_REC_MS) {
        duration_ms = FT_AUDIO_MAX_REC_MS;
    }

    uint32_t total_frames = (duration_ms + 19U) / 20U;
    uint32_t target_bytes = total_frames * FT_AUDIO_FRAME_BYTES;

    /* Mute PA during recording to prevent acoustic feedback / noise */
    ft_audio_pa_set(false);

    bk_err_t ret = ft_audio_ensure_rec_buffer(target_bytes);
    if (ret != BK_OK) {
        ft_audio_set_state(FT_AUDIO_IDLE, ret);
        return ret;
    }
    memset(s_audio.rec_buf, 0, target_bytes);

    rtos_lock_mutex(&s_audio.mutex);
    s_audio.info.state = FT_AUDIO_RECORDING;
    s_audio.info.record_duration_ms = duration_ms;
    s_audio.info.recorded_bytes = 0;
    s_audio.info.peak_amp = 0;
    s_audio.info.rms_amp = 0;
    s_audio.info.record_done = false;
    s_audio.info.last_err = BK_OK;
    rtos_unlock_mutex(&s_audio.mutex);
    ft_ui_notify_update(FT_ITEM_AUDIO);

    audio_record_cfg_t cfg = DEFAULT_AUDIO_RECORD_CONFIG();
    cfg.port = 0;
    cfg.nChans = FT_AUDIO_CHANNELS;
    cfg.sampRate = FT_AUDIO_SAMPLE_RATE;
    cfg.bitsPerSample = FT_AUDIO_BITS;
    cfg.adc_gain = FT_AUDIO_MIC_GAIN;
    cfg.mic_mode = AUDIO_MIC_MODE_DIFFEN;
    cfg.frame_size = FT_AUDIO_FRAME_BYTES;
    cfg.pool_size = FT_AUDIO_POOL_BYTES;

    audio_record_t *rec = audio_record_create(AUDIO_RECORD_ONBOARD_MIC, &cfg);
    if (rec == NULL) {
        BK_LOGE(TAG, "audio_record_create failed\r\n");
        ft_audio_set_state(FT_AUDIO_IDLE, BK_FAIL);
        return BK_FAIL;
    }

    if (audio_record_open(rec) != BK_OK) {
        BK_LOGE(TAG, "audio_record_open failed\r\n");
        audio_record_destroy(rec);
        ft_audio_set_state(FT_AUDIO_IDLE, BK_FAIL);
        return BK_FAIL;
    }

    uint32_t offset = 0;
    while (offset < target_bytes && !s_audio.stop_req) {
        uint32_t chunk = target_bytes - offset;
        if (chunk > FT_AUDIO_FRAME_BYTES) {
            chunk = FT_AUDIO_FRAME_BYTES;
        }
        int r_len = audio_record_read_data(rec, (char *)(s_audio.rec_buf + offset), chunk);
        if (r_len <= 0) {
            BK_LOGE(TAG, "audio_record_read_data failed: %d\r\n", r_len);
            ret = BK_FAIL;
            break;
        }
        offset += (uint32_t)r_len;
    }

    audio_record_close(rec);
    audio_record_destroy(rec);
    ft_audio_pa_set(false);

    int16_t peak = 0;
    uint16_t rms = 0;
    if (offset >= FT_AUDIO_BYTES_PER_SAMPLE) {
        ft_audio_calc_pcm_stats((const int16_t *)s_audio.rec_buf,
                                offset / FT_AUDIO_BYTES_PER_SAMPLE, &peak, &rms);
    }

    rtos_lock_mutex(&s_audio.mutex);
    s_audio.info.state = FT_AUDIO_IDLE;
    s_audio.info.recorded_bytes = offset;
    s_audio.info.peak_amp = peak;
    s_audio.info.rms_amp = rms;
    s_audio.info.record_done = (ret == BK_OK && !s_audio.stop_req && offset > 0);
    s_audio.info.last_err = ret;
    rtos_unlock_mutex(&s_audio.mutex);
    ft_ui_notify_update(FT_ITEM_AUDIO);

    BK_LOGI(TAG, "record %u bytes (%ums) done: peak=%d, rms=%u, ret=%d\r\n",
            (unsigned int)offset, (unsigned int)duration_ms, peak, (unsigned int)rms, ret);
    return ret;
}

static bk_err_t ft_audio_exec_play_recorded(void)
{
    uint32_t total_bytes = 0;
    rtos_lock_mutex(&s_audio.mutex);
    total_bytes = s_audio.info.recorded_bytes;
    if (s_audio.rec_buf == NULL || total_bytes == 0) {
        s_audio.info.last_err = BK_ERR_STATE;
        rtos_unlock_mutex(&s_audio.mutex);
        return BK_ERR_STATE;
    }
    s_audio.info.state = FT_AUDIO_PLAYING_RECORD;
    s_audio.info.playback_done = false;
    s_audio.info.last_err = BK_OK;
    rtos_unlock_mutex(&s_audio.mutex);
    ft_ui_notify_update(FT_ITEM_AUDIO);

    ft_audio_pa_set(true);

    audio_play_t *play = ft_audio_open_speaker();
    if (play == NULL) {
        ft_audio_pa_set(false);
        ft_audio_set_state(FT_AUDIO_IDLE, BK_FAIL);
        return BK_FAIL;
    }

    bk_err_t ret = BK_OK;
    uint32_t offset = 0;
    uint8_t pad_buf[FT_AUDIO_FRAME_BYTES];

    while (offset < total_bytes && !s_audio.stop_req) {
        uint32_t chunk = total_bytes - offset;
        char *src_ptr = (char *)(s_audio.rec_buf + offset);
        uint32_t write_len = FT_AUDIO_FRAME_BYTES;

        if (chunk < FT_AUDIO_FRAME_BYTES) {
            memset(pad_buf, 0, sizeof(pad_buf));
            memcpy(pad_buf, src_ptr, chunk);
            src_ptr = (char *)pad_buf;
            offset += chunk;
        } else {
            offset += FT_AUDIO_FRAME_BYTES;
        }

        int w_ret = audio_play_write_data(play, src_ptr, write_len);
        if (w_ret < 0) {
            BK_LOGE(TAG, "playback write failed: %d\r\n", w_ret);
            ret = BK_FAIL;
            break;
        }
    }

    ft_audio_close_speaker(play, (ret == BK_OK && !s_audio.stop_req));

    rtos_lock_mutex(&s_audio.mutex);
    s_audio.info.state = FT_AUDIO_IDLE;
    s_audio.info.playback_done = (ret == BK_OK && !s_audio.stop_req);
    s_audio.info.last_err = ret;
    rtos_unlock_mutex(&s_audio.mutex);
    ft_ui_notify_update(FT_ITEM_AUDIO);

    BK_LOGI(TAG, "playback recorded %u bytes done, ret=%d\r\n", (unsigned int)total_bytes, ret);
    return ret;
}

static void ft_audio_worker_thread(beken_thread_arg_t arg)
{
    ft_audio_task_req_t *req = (ft_audio_task_req_t *)arg;
    ft_audio_task_req_t local_req = *req;
    os_free(req);

    switch (local_req.op) {
    case FT_AUDIO_TASK_TONE:
        ft_audio_exec_play_tone(local_req.freq_hz, local_req.duration_ms);
        break;
    case FT_AUDIO_TASK_RECORD:
        ft_audio_exec_record(local_req.duration_ms);
        break;
    case FT_AUDIO_TASK_PLAY_RECORD:
        ft_audio_exec_play_recorded();
        break;
    default:
        break;
    }

    ft_audio_pa_set(false);
    s_audio.worker_running = false;
    rtos_delete_thread(NULL);
}

static bk_err_t ft_audio_launch_async(ft_audio_task_op_t op, uint32_t freq_hz, uint32_t duration_ms)
{
    if (!s_audio.initialized) {
        return BK_ERR_NOT_INIT;
    }

    ft_audio_stop();

    ft_audio_task_req_t *req = (ft_audio_task_req_t *)os_malloc(sizeof(ft_audio_task_req_t));
    if (req == NULL) {
        return BK_ERR_NO_MEM;
    }
    req->op = op;
    req->freq_hz = freq_hz;
    req->duration_ms = duration_ms;

    s_audio.stop_req = false;
    s_audio.worker_running = true;

    beken_thread_t tid = NULL;
    bk_err_t err = rtos_create_thread(&tid, FT_AUDIO_TASK_PRIO, "ft_audio",
                                      ft_audio_worker_thread, FT_AUDIO_TASK_STACK,
                                      (beken_thread_arg_t)req);
    if (err != kNoErr) {
        s_audio.worker_running = false;
        os_free(req);
        BK_LOGE(TAG, "create ft_audio thread failed: %d\r\n", err);
        return BK_FAIL;
    }

    return BK_OK;
}

bk_err_t ft_audio_init(void)
{
    if (s_audio.initialized) {
        return BK_OK;
    }

    if (rtos_init_mutex(&s_audio.mutex) != kNoErr) {
        BK_LOGE(TAG, "init mutex failed\r\n");
        return BK_FAIL;
    }

    bk_gpio_disable_input(FT_AUDIO_PA_GPIO);
    bk_gpio_enable_output(FT_AUDIO_PA_GPIO);
    bk_gpio_set_output_low(FT_AUDIO_PA_GPIO);

    rtos_lock_mutex(&s_audio.mutex);
    memset(&s_audio.info, 0, sizeof(s_audio.info));
    s_audio.info.state = FT_AUDIO_IDLE;
    s_audio.info.sample_rate = FT_AUDIO_SAMPLE_RATE;
    s_audio.info.volume_pct = FT_AUDIO_DEF_VOL_PCT;
    s_audio.active_play = NULL;
    s_audio.worker_running = false;
    s_audio.stop_req = false;
    s_audio.rec_buf = NULL;
    s_audio.rec_buf_cap = 0;
    s_audio.initialized = true;
    rtos_unlock_mutex(&s_audio.mutex);

    BK_LOGI(TAG, "audio module initialized (PA_EN=GPIO_%d, %dHz, vol=%u%%)\r\n",
            FT_AUDIO_PA_GPIO, FT_AUDIO_SAMPLE_RATE, FT_AUDIO_DEF_VOL_PCT);
    return BK_OK;
}

bk_err_t ft_audio_set_volume(uint8_t percent)
{
    if (!s_audio.initialized) {
        return BK_ERR_NOT_INIT;
    }
    if (percent > 100U) {
        percent = 100U;
    }

    audio_play_t *play = NULL;
    rtos_lock_mutex(&s_audio.mutex);
    s_audio.info.volume_pct = percent;
    play = s_audio.active_play;
    rtos_unlock_mutex(&s_audio.mutex);

    bk_err_t ret = BK_OK;
    if (play != NULL) {
        ret = audio_play_set_volume(play, ft_audio_pct_to_gain(percent));
    }

    ft_ui_notify_update(FT_ITEM_AUDIO);
    BK_LOGI(TAG, "audio volume -> %u%% (gain=0x%02x, ret=%d)\r\n",
            (unsigned int)percent, ft_audio_pct_to_gain(percent), ret);
    return ret;
}

bk_err_t ft_audio_play_tone(uint32_t freq_hz, uint32_t duration_ms)
{
    return ft_audio_launch_async(FT_AUDIO_TASK_TONE, freq_hz, duration_ms);
}

bk_err_t ft_audio_start_record(uint32_t duration_ms)
{
    return ft_audio_launch_async(FT_AUDIO_TASK_RECORD, 0, duration_ms);
}

bk_err_t ft_audio_play_recorded(void)
{
    if (!s_audio.initialized) {
        return BK_ERR_NOT_INIT;
    }

    rtos_lock_mutex(&s_audio.mutex);
    bool has_data = (s_audio.rec_buf != NULL && s_audio.info.recorded_bytes > 0);
    rtos_unlock_mutex(&s_audio.mutex);
    if (!has_data) {
        return BK_ERR_STATE;
    }

    return ft_audio_launch_async(FT_AUDIO_TASK_PLAY_RECORD, 0, 0);
}

bk_err_t ft_audio_stop(void)
{
    if (!s_audio.initialized) {
        return BK_ERR_NOT_INIT;
    }

    s_audio.stop_req = true;
    ft_audio_pa_set(false);

    uint32_t wait_ms = 0;
    while (s_audio.worker_running && wait_ms < 2000) {
        rtos_delay_milliseconds(10);
        wait_ms += 10;
    }

    ft_audio_pa_set(false);

    rtos_lock_mutex(&s_audio.mutex);
    s_audio.info.state = FT_AUDIO_IDLE;
    rtos_unlock_mutex(&s_audio.mutex);
    ft_ui_notify_update(FT_ITEM_AUDIO);

    return s_audio.worker_running ? BK_ERR_TIMEOUT : BK_OK;
}

typedef struct {
    audio_play_t *play;
    uint32_t freq_hz;
    uint32_t total_frames;
    beken_semaphore_t done_sem;
    bk_err_t ret;
} ft_audio_loop_play_ctx_t;

static void ft_audio_loop_play_thread(beken_thread_arg_t arg)
{
    ft_audio_loop_play_ctx_t *ctx = (ft_audio_loop_play_ctx_t *)arg;
    uint32_t phase = 0;
    uint32_t phase_inc = (uint32_t)(((uint64_t)ctx->freq_hz << 32) / FT_AUDIO_SAMPLE_RATE);
    int16_t frame_buf[FT_AUDIO_FRAME_SAMPLES];

    ctx->ret = BK_OK;
    for (uint32_t f = 0; f < ctx->total_frames; f++) {
        if (s_audio.stop_req) {
            break;
        }
        for (uint32_t i = 0; i < FT_AUDIO_FRAME_SAMPLES; i++) {
            frame_buf[i] = s_sine_lut[phase >> 24];
            phase += phase_inc;
        }
        if (audio_play_write_data(ctx->play, (char *)frame_buf, FT_AUDIO_FRAME_BYTES) < 0) {
            ctx->ret = BK_FAIL;
            break;
        }
    }

    rtos_set_semaphore(&ctx->done_sem);
    rtos_delete_thread(NULL);
}

bk_err_t ft_audio_run_loopback_test(void)
{
    if (!s_audio.initialized) {
        return BK_ERR_NOT_INIT;
    }

    ft_audio_stop();
    s_audio.stop_req = false;

    const uint32_t duration_ms = 1200U;
    uint32_t total_frames = (duration_ms + 19U) / 20U;
    uint32_t target_bytes = total_frames * FT_AUDIO_FRAME_BYTES;

    bk_err_t ret = ft_audio_ensure_rec_buffer(target_bytes);
    if (ret != BK_OK) {
        ft_manager_set_result(FT_ITEM_AUDIO, FT_STATE_FAIL, ret, "Audio OOM (%d)", ret);
        ft_ui_notify_update(FT_ITEM_AUDIO);
        return ret;
    }
    memset(s_audio.rec_buf, 0, target_bytes);

    ft_manager_set_result(FT_ITEM_AUDIO, FT_STATE_RUNNING, BK_OK, "Loopback: playing & recording...");

    rtos_lock_mutex(&s_audio.mutex);
    s_audio.info.state = FT_AUDIO_RECORDING;
    s_audio.info.record_duration_ms = duration_ms;
    s_audio.info.recorded_bytes = 0;
    s_audio.info.peak_amp = 0;
    s_audio.info.rms_amp = 0;
    s_audio.info.tone_done = false;
    s_audio.info.record_done = false;
    s_audio.info.last_err = BK_OK;
    rtos_unlock_mutex(&s_audio.mutex);
    ft_ui_notify_update(FT_ITEM_AUDIO);

    audio_record_cfg_t rec_cfg = DEFAULT_AUDIO_RECORD_CONFIG();
    rec_cfg.port = 0;
    rec_cfg.nChans = FT_AUDIO_CHANNELS;
    rec_cfg.sampRate = FT_AUDIO_SAMPLE_RATE;
    rec_cfg.bitsPerSample = FT_AUDIO_BITS;
    rec_cfg.adc_gain = FT_AUDIO_MIC_GAIN;
    rec_cfg.mic_mode = AUDIO_MIC_MODE_DIFFEN;
    rec_cfg.frame_size = FT_AUDIO_FRAME_BYTES;
    rec_cfg.pool_size = FT_AUDIO_POOL_BYTES;

    audio_record_t *rec = audio_record_create(AUDIO_RECORD_ONBOARD_MIC, &rec_cfg);
    if (rec == NULL || audio_record_open(rec) != BK_OK) {
        if (rec != NULL) {
            audio_record_destroy(rec);
        }
        ft_audio_set_state(FT_AUDIO_IDLE, BK_FAIL);
        ft_manager_set_result(FT_ITEM_AUDIO, FT_STATE_FAIL, BK_FAIL, "Mic open failed");
        ft_ui_notify_update(FT_ITEM_AUDIO);
        return BK_FAIL;
    }

    ft_audio_pa_set(true);
    audio_play_t *play = ft_audio_open_speaker();
    if (play == NULL) {
        ft_audio_pa_set(false);
        audio_record_close(rec);
        audio_record_destroy(rec);
        ft_audio_set_state(FT_AUDIO_IDLE, BK_FAIL);
        ft_manager_set_result(FT_ITEM_AUDIO, FT_STATE_FAIL, BK_FAIL, "Speaker open failed");
        ft_ui_notify_update(FT_ITEM_AUDIO);
        return BK_FAIL;
    }

    ft_audio_loop_play_ctx_t play_ctx = {
        .play = play,
        .freq_hz = FT_AUDIO_DEF_TONE_FREQ_HZ,
        .total_frames = total_frames,
        .done_sem = NULL,
        .ret = BK_OK,
    };
    if (rtos_init_semaphore(&play_ctx.done_sem, 1) != kNoErr) {
        ft_audio_close_speaker(play, false);
        audio_record_close(rec);
        audio_record_destroy(rec);
        ft_audio_set_state(FT_AUDIO_IDLE, BK_FAIL);
        ft_manager_set_result(FT_ITEM_AUDIO, FT_STATE_FAIL, BK_FAIL, "Audio sem failed");
        ft_ui_notify_update(FT_ITEM_AUDIO);
        return BK_FAIL;
    }

    beken_thread_t play_tid = NULL;
    if (rtos_create_thread(&play_tid, FT_AUDIO_TASK_PRIO, "ft_aud_lp",
                           ft_audio_loop_play_thread, FT_AUDIO_TASK_STACK,
                           (beken_thread_arg_t)&play_ctx) != kNoErr) {
        rtos_deinit_semaphore(&play_ctx.done_sem);
        ft_audio_close_speaker(play, false);
        audio_record_close(rec);
        audio_record_destroy(rec);
        ft_audio_set_state(FT_AUDIO_IDLE, BK_FAIL);
        ft_manager_set_result(FT_ITEM_AUDIO, FT_STATE_FAIL, BK_FAIL, "Audio thread failed");
        ft_ui_notify_update(FT_ITEM_AUDIO);
        return BK_FAIL;
    }

    uint32_t offset = 0;
    while (offset < target_bytes && !s_audio.stop_req) {
        uint32_t chunk = target_bytes - offset;
        if (chunk > FT_AUDIO_FRAME_BYTES) {
            chunk = FT_AUDIO_FRAME_BYTES;
        }
        int r_len = audio_record_read_data(rec, (char *)(s_audio.rec_buf + offset), chunk);
        if (r_len <= 0) {
            BK_LOGE(TAG, "loopback audio_record_read_data failed: %d\r\n", r_len);
            ret = BK_FAIL;
            break;
        }
        offset += (uint32_t)r_len;
    }

    rtos_get_semaphore(&play_ctx.done_sem, BEKEN_WAIT_FOREVER);
    rtos_deinit_semaphore(&play_ctx.done_sem);

    /* Close speaker before mic so aud_adc_deinit does not disable shared audio clock mid-play */
    ft_audio_close_speaker(play, (play_ctx.ret == BK_OK && !s_audio.stop_req));
    audio_record_close(rec);
    audio_record_destroy(rec);

    if (ret == BK_OK && play_ctx.ret != BK_OK) {
        ret = play_ctx.ret;
    }

    int16_t peak = 0;
    uint16_t rms = 0;
    uint16_t tone_pct = 0;
    if (offset >= FT_AUDIO_BYTES_PER_SAMPLE) {
        uint32_t sample_cnt = offset / FT_AUDIO_BYTES_PER_SAMPLE;
        ft_audio_calc_pcm_stats((const int16_t *)s_audio.rec_buf, sample_cnt, &peak, &rms);
        tone_pct = ft_audio_calc_1khz_ratio_pct((const int16_t *)s_audio.rec_buf, sample_cnt);
    }

    rtos_lock_mutex(&s_audio.mutex);
    s_audio.info.state = FT_AUDIO_IDLE;
    s_audio.info.recorded_bytes = offset;
    s_audio.info.peak_amp = peak;
    s_audio.info.rms_amp = rms;
    s_audio.info.tone_done = (play_ctx.ret == BK_OK && !s_audio.stop_req);
    s_audio.info.record_done = (ret == BK_OK && !s_audio.stop_req && offset > 0);
    s_audio.info.last_err = ret;
    rtos_unlock_mutex(&s_audio.mutex);
    ft_ui_notify_update(FT_ITEM_AUDIO);

    BK_LOGI(TAG, "loopback done: %u bytes, peak=%d, rms=%u, 1kHz=%u%%, ret=%d\r\n",
            (unsigned int)offset, (int)peak, (unsigned int)rms, (unsigned int)tone_pct, ret);

    if (ret != BK_OK) {
        ft_manager_set_result(FT_ITEM_AUDIO, FT_STATE_FAIL, ret, "Audio loopback err (%d)", ret);
        return ret;
    }

    if (offset > 0 && peak >= FT_AUDIO_LOOP_PEAK_MIN &&
        rms >= FT_AUDIO_LOOP_RMS_MIN && tone_pct >= FT_AUDIO_LOOP_TONE_PCT_MIN) {
        ft_manager_set_result(FT_ITEM_AUDIO, FT_STATE_PASS, BK_OK,
                              "Loop OK: peak=%d rms=%u 1kHz=%u%%",
                              (int)peak, (unsigned int)rms, (unsigned int)tone_pct);
        return BK_OK;
    }

    ft_manager_set_result(FT_ITEM_AUDIO, FT_STATE_FAIL, BK_FAIL,
                          "Loop weak/mismatch (peak=%d rms=%u 1kHz=%u%%)",
                          (int)peak, (unsigned int)rms, (unsigned int)tone_pct);
    return BK_FAIL;
}

bk_err_t ft_audio_get_info(ft_audio_info_t *info)
{
    if (!s_audio.initialized) {
        return BK_ERR_NOT_INIT;
    }
    if (info == NULL) {
        return BK_ERR_PARAM;
    }

    rtos_lock_mutex(&s_audio.mutex);
    *info = s_audio.info;
    rtos_unlock_mutex(&s_audio.mutex);

    return BK_OK;
}
