#include "bilibili/platform/storage/bili_settings_store.h"
/* SPDX-License-Identifier: Apache-2.0 */
#include "bili_player.h"
#include "bili_danmaku_loader.h"
#include "bili_mp4.h"
#include "bili_video_ca.h"
#include "decoder/bili_h264.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include <bk_posix.h>
/* VFS and FatFs expose different directory types under the same name. */
#define DIR FATFS_DIR
#include <ff.h>
#undef DIR
#include <components/log.h>
#include <components/bk_jpeg_decode/bk_jpeg_decode_hw.h>
#include <driver/gpio.h>
#include <modules/aacdec.h>
#include <audio_play.h>
#include <lv_vendor.h>
#include <os/mem.h>
#include <os/os.h>

#include "bilibili/api/bili_api_bk.h"
#include "bilibili/platform/storage/bili_cache.h"
#include "bilibili/ui/bili_player_view.h"

#ifndef ECANCELED
#define ECANCELED 140
#endif

#define TAG "bili_player"
#define VIDEO_TEMP BILI_SD_PATH "/.bili-video.part"
#define VIDEO_DOWNLOAD_MAX_BYTES (32U * 1024U * 1024U)
#define VIDEO_TIMEOUT_MS 60000
#define VIDEO_READ_BYTES  (16U * 1024U)
#define INDEX_PAGE_BYTES  1024U
#define INDEX_PAGE_COUNT  8U
#define AUDIO_AHEAD_MS       120U
#define VIDEO_DISPLAY_LAG_MS  90U
#define VIDEO_RESYNC_LAG_MS  350U
#define AUDIO_PA_GPIO      GPIO_5
/* The SDK programs the JPEG DMA read limit to the sample length plus 2048. */
#define JPEG_DMA_PADDING    2048U
#define JPEG_DMA_ALIGNMENT  32U
#define LAN_MJPEG_WIDTH     480U
#define LAN_MJPEG_HEIGHT    272U
#define LAN_MJPEG_FPS        15U
#define LAN_AUDIO_RATE       48000U
#define LAN_AUDIO_SAMPLES    (LAN_AUDIO_RATE / LAN_MJPEG_FPS)
#define LAN_AUDIO_BYTES      (LAN_AUDIO_SAMPLES * sizeof(int16_t))
#define LAN_AUDIO_LEAD_MS    150U
#define LAN_VIDEO_LAG_MS     85U
#define LAN_MJPEG_MAX_FRAME (256U * 1024U)
#define LAN_MJPEG_TIMEOUT_MS 5000
#define NO_SEEK              UINT32_MAX
/* Preserve the opening level while mapping the previous 60% position to full scale. */
#define DEFAULT_VOLUME       95U
#define MAX_PLAYBACK_GAIN    38U

/* The SDK VFS maps /sd0 to FatFs volume 1. Use the native API for 64-bit seeks. */
#define VIDEO_FAT_VOLUME "1:"

struct playback_audio {
	struct bili_mp4 *track;
	HAACDecoder decoder;
	audio_play_t *sink;
	struct bili_mp4_sample sample;
	uint32_t rate;
	uint32_t frames;
	uint32_t end_ms;
	uint8_t channels;
	uint8_t volume;
	bool pending;
	bool eof;
	uint8_t coded[2 * AAC_MAINBUF_SIZE];
	int16_t pcm[2 * AAC_MAX_NCHANS * AAC_MAX_NSAMPS];
};

struct playback {
	atomic_bool stopped;
	atomic_bool pause_requested;
	atomic_uint seek_ms;
	uint32_t duration_ms;
	uint32_t progress_ms;
	uint32_t start_position_ms;
	bool preroll;
	uint32_t started_ms;
	uint32_t frames;
	uint32_t dropped;
	uint32_t skipped;
	uint32_t resyncs;
	uint16_t *pixels[2];
	unsigned int next_buffer;
	struct playback_audio *audio;
	struct bili_dm_loader *danmaku;
	struct bili_dm_segment *dm_segment;
	struct bili_dm_segment *dm_next_segment;
	uint32_t dm_tick_ms;
	bool dm_logged;
	bool title_updated;
};

struct download {
	struct playback *player;
	int fd;
	size_t bytes;
	size_t expected;
};

struct index_page {
	uint64_t offset;
	size_t valid;
	uint8_t data[INDEX_PAGE_BYTES];
};

struct video_file {
	struct playback *player;
	FIL index_file;
	FIL sample_file;
	FIL audio_file;
	struct index_page pages[INDEX_PAGE_COUNT];
	unsigned int next_page;
};

static bool stopped(const struct playback *player)
{
	return atomic_load_explicit(&player->stopped, memory_order_relaxed);
}

static void stop_playback(void *ctx)
{
	struct playback *player = ctx;
	atomic_store_explicit(&player->stopped, true, memory_order_relaxed);
}

static atomic_uint playback_volume = DEFAULT_VOLUME;

uint8_t bili_player_get_volume(void)
{
	return (uint8_t)atomic_load(&playback_volume);
}

void bili_player_set_volume(uint8_t volume)
{
	atomic_store(&playback_volume, volume);
}


static void request_pause(void *ctx, bool paused)
{
	struct playback *player = ctx;
	atomic_store(&player->pause_requested, paused);
}

static void request_seek(void *ctx, uint32_t position_ms)
{
	struct playback *player = ctx;
	atomic_store(&player->seek_ms, position_ms);
}

static void request_volume(void *ctx, uint8_t percent)
{
	(void)ctx;
	bili_player_set_volume(percent);
}

static void set_status(const char *status)
{
	lv_vendor_disp_lock();
	bili_player_view_set_status(status);
	lv_vendor_disp_unlock();
}

static void show_buffering(void)
{
	lv_vendor_disp_lock();
	bili_player_view_set_buffering(true);
	lv_vendor_disp_unlock();
}

static int write_video(void *ctx, const uint8_t *data, size_t len)
{
	struct download *download = ctx;
	if (stopped(download->player)) {
		return -ECANCELED;
	}
	if (len > VIDEO_DOWNLOAD_MAX_BYTES - download->bytes ||
	    (download->expected && len > download->expected - download->bytes)) {
		return -EFBIG;
	}
	if (write(download->fd, data, len) != (ssize_t)len) {
		return -EIO;
	}
	download->bytes += len;
	return 0;
}

static int download_video(struct playback *player, const struct bili_api_bk *api,
			  const struct bili_stream *stream, struct download *download)
{
	struct bili_http_bk_opts opts = api->http;
	struct bili_http_bk_result result;
	if (strncmp(stream->url, "https://", 8) != 0) {
		return -EACCES;
	}
	if (stream->size > VIDEO_DOWNLOAD_MAX_BYTES) {
		return -EFBIG;
	}
	opts.timeout_ms = VIDEO_TIMEOUT_MS;
	opts.ca_pem = bili_video_ca_pem;
	opts.headers = api->extra_headers;
	opts.range_start = -1;
	download->player = player;
	download->expected = (size_t)stream->size;
	download->fd = open(VIDEO_TEMP, O_RDWR | O_CREAT | O_TRUNC);
	if (download->fd < 0) {
		return -EIO;
	}
	int ret = bili_http_bk_get(stream->url, &opts, write_video, download, &result);
	if (ret != 0) {
		BK_LOGW(TAG, "Video download failed: HTTP %d, %u bytes, error %d\r\n",
			result.status, (unsigned)download->bytes, ret);
		return ret;
	}
	if (result.status != 200 || download->bytes == 0 ||
	    (download->expected && download->bytes != download->expected)) {
		BK_LOGW(TAG, "Video download incomplete: HTTP %d, %u/%u bytes\r\n",
			result.status, (unsigned)download->bytes, (unsigned)download->expected);
		return -EBADMSG;
	}
	return fsync(download->fd) == 0 ? 0 : -EIO;
}

static int read_file(struct playback *player, FIL *file, uint64_t offset, void *buffer, size_t len)
{
	if (stopped(player)) {
		return -ECANCELED;
	}
	if (offset > f_size(file) || len > f_size(file) - offset ||
	    (f_tell(file) != offset && f_lseek(file, offset) != FR_OK)) {
		return -EIO;
	}

	uint8_t *out = buffer;
	while (len != 0) {
		if (stopped(player)) {
			return -ECANCELED;
		}
		UINT chunk = len > VIDEO_READ_BYTES ? VIDEO_READ_BYTES : len;
		UINT count;
		if (f_read(file, out, chunk, &count) != FR_OK || count != chunk) {
			return -EIO;
		}
		out += count;
		len -= count;
	}
	return 0;
}

static int read_index(void *ctx, uint64_t offset, void *buffer, size_t len)
{
	struct video_file *video = ctx;
	if (stopped(video->player)) {
		return -ECANCELED;
	}
	uint8_t *out = buffer;
	while (len != 0) {
		uint64_t start = offset & ~(uint64_t)(INDEX_PAGE_BYTES - 1U);
		struct index_page *page = NULL;
		for (size_t i = 0; i < INDEX_PAGE_COUNT; i++) {
			if (video->pages[i].valid != 0 && video->pages[i].offset == start) {
				page = &video->pages[i];
				break;
			}
		}
		if (page == NULL) {
			page = &video->pages[video->next_page++ % INDEX_PAGE_COUNT];
			page->valid = 0;
			uint64_t available = f_size(&video->index_file) - start;
			size_t count = available > INDEX_PAGE_BYTES ? INDEX_PAGE_BYTES : (size_t)available;
			int ret = read_file(video->player, &video->index_file, start, page->data, count);
			if (ret != 0) {
				return ret;
			}
			page->offset = start;
			page->valid = count;
		}
		size_t within = (size_t)(offset - start);
		size_t count = page->valid - within;
		if (count > len) {
			count = len;
		}
		memcpy(out, page->data + within, count);
		out += count;
		offset += count;
		len -= count;
	}
	return 0;
}

static int read_sample(void *ctx, uint64_t offset, void *buffer, size_t len)
{
	struct video_file *video = ctx;
	return read_file(video->player, &video->sample_file, offset, buffer, len);
}

static int read_audio(void *ctx, uint64_t offset, void *buffer, size_t len)
{
	struct video_file *video = ctx;
	return read_file(video->player, &video->audio_file, offset, buffer, len);
}

static bool amplifier_on;

static void set_amplifier(bool enabled)
{
	if (enabled == amplifier_on) {
		return;
	}
	bk_err_t ret = enabled ? bk_gpio_set_output_high(AUDIO_PA_GPIO) :
				 bk_gpio_set_output_low(AUDIO_PA_GPIO);
	if (ret == BK_OK) {
		amplifier_on = enabled;
		BK_LOGI(TAG, "Speaker amplifier %s\r\n", enabled ? "on" : "off");
	} else {
		BK_LOGW(TAG, "Speaker amplifier GPIO error %d\r\n", ret);
	}
}

int bili_player_audio_init(void)
{
	bk_err_t ret = bk_gpio_set_output_low(AUDIO_PA_GPIO);
	if (ret == BK_OK) {
		ret = bk_gpio_enable_output(AUDIO_PA_GPIO);
	}
	if (ret == BK_OK) {
		BK_LOGI(TAG, "Speaker amplifier off at startup\r\n");
	}
	return ret;
}

static uint32_t buffered_audio_end(const struct playback_audio *audio)
{
	/* Allow the DAC's DMA buffers and final queued PCM to finish. */
	return audio->end_ms + 3U * AAC_MAX_NSAMPS * 1000U / audio->rate;
}

static void update_amplifier(const struct playback *player)
{
	const struct playback_audio *audio = player->audio;
	set_amplifier(audio != NULL && audio->sink != NULL && audio->frames != 0 &&
		      audio->volume != 0 && !player->preroll && !stopped(player) &&
		      !atomic_load(&player->pause_requested) &&
		      atomic_load(&player->seek_ms) == NO_SEEK &&
		      rtos_get_time() - player->started_ms < buffered_audio_end(audio));
}

static void audio_close(struct playback *player)
{
	set_amplifier(false);
	struct playback_audio *audio = player->audio;
	if (audio == NULL) {
		return;
	}
	if (audio->sink != NULL) {
		bk_err_t ret = audio_play_destroy(audio->sink);
		if (ret != BK_OK) {
			BK_LOGW(TAG, "Speaker close error %d\r\n", ret);
		}
	}
	if (audio->decoder != NULL) {
		AACFreeDecoder(audio->decoder);
	}
	BK_LOGI(TAG, "%s submitted %u blocks\r\n", audio->track != NULL ? "AAC" : "LAN PCM",
		(unsigned)audio->frames);
	bili_mp4_close(audio->track);
	psram_free(audio);
	player->audio = NULL;
}

static void audio_open(struct playback *player, const struct bili_mp4_reader *reader,
		       uint32_t position_ms)
{
	if (reader == NULL) {
		return;
	}
	struct bili_mp4 *track;
	int ret = bili_mp4_open_audio(reader, &track);
	if (ret != 0) {
		if (ret != -EOPNOTSUPP) {
			BK_LOGW(TAG, "AAC track open error %d\r\n", ret);
		}
		return;
	}
	struct playback_audio *audio = psram_malloc(sizeof(*audio));
	if (audio == NULL) {
		bili_mp4_close(track);
		return;
	}
	memset(audio, 0, sizeof(*audio));
	audio->track = track;
	player->audio = audio;

	const struct bili_mp4_audio_info *info = bili_mp4_get_audio_info(track);
	audio->rate = info->sample_rate;
	audio->channels = info->channels;
	AACSetMemType(AAC_MEM_TYPE_PSRAM);
	audio->decoder = AACInitDecoder();
	AACFrameInfo config = {
		.nChans = info->channels,
		.sampRateCore = (int)info->sample_rate,
		.profile = AAC_PROFILE_LC,
	};
	if (audio->decoder == NULL || AACSetRawBlockParams(audio->decoder, 0, &config) != 0) {
		BK_LOGW(TAG, "AAC decoder initialization failed\r\n");
		audio_close(player);
		return;
	}
	if (position_ms != 0) {
		int64_t actual_pts;
		if (bili_mp4_seek(track, (int64_t)position_ms - 50, &actual_pts) != 0) {
			audio_close(player);
		}
	}
}

static int audio_gain(unsigned int volume)
{
	if (volume > 100U) {
		volume = 100U;
	}
	return (int)((volume * MAX_PLAYBACK_GAIN + 50U) / 100U);
}

static void apply_volume(struct playback *player)
{
	struct playback_audio *audio = player->audio;
	unsigned int volume = bili_player_get_volume();
	if (audio == NULL || audio->sink == NULL || audio->volume == volume) {
		return;
	}
	if (audio_play_set_volume(audio->sink, audio_gain(volume)) == BK_OK) {
		audio_play_control(audio->sink, volume ? AUDIO_PLAY_UNMUTE : AUDIO_PLAY_MUTE);
		audio->volume = volume;
	}
}

static void update_danmaku_at(struct playback *player, uint32_t clock)
{
	uint32_t now = rtos_get_time();
	if (player->danmaku == NULL || player->frames == 0 || player->preroll ||
	    now - player->dm_tick_ms < 45U) {
		return;
	}
	player->dm_tick_ms = now;
	uint32_t index = clock / BILI_DM_SEGMENT_MS + 1;
	struct bili_dm_segment *ready = bili_dm_take(player->danmaku);
	if (ready != NULL) {
		if (ready->index == index || ready->index == index + 1) {
			bili_dm_free(player->dm_next_segment);
			player->dm_next_segment = ready;
		} else {
			bili_dm_free(ready);
		}
	}
	if (player->dm_segment != NULL && player->dm_segment->index != index) {
		bili_dm_free(player->dm_segment);
		player->dm_segment = NULL;
	}
	if (player->dm_next_segment != NULL && player->dm_next_segment->index == index) {
		bili_dm_free(player->dm_segment);
		player->dm_segment = player->dm_next_segment;
		player->dm_next_segment = NULL;
	}
	if (player->dm_next_segment != NULL && player->dm_next_segment->index != index + 1) {
		bili_dm_free(player->dm_next_segment);
		player->dm_next_segment = NULL;
	}
	uint32_t boundary = index * BILI_DM_SEGMENT_MS;
	uint32_t wanted = player->dm_segment != NULL && boundary < player->duration_ms &&
			  boundary - clock <= 5000U ? index + 1 : index;
	bili_dm_request(player->danmaku, wanted);

	const char *title = player->title_updated ? NULL : bili_dm_title(player->danmaku);
	lv_vendor_disp_lock();
	if (title != NULL) {
		bili_player_view_set_title(title);
		player->title_updated = true;
	}
	unsigned shown = bili_player_view_danmaku_tick(player->dm_segment, clock);
	lv_vendor_disp_unlock();
	if (title != NULL) {
		BK_LOGI(TAG, "Playback title: %s\r\n", title);
	}
	if (shown != 0 && !player->dm_logged) {
		player->dm_logged = true;
		BK_LOGI(TAG, "Danmaku displayed at %u ms\r\n", (unsigned)clock);
	}
}

static void update_danmaku(struct playback *player)
{
	update_danmaku_at(player, rtos_get_time() - player->started_ms);
}

static int playback_checkpoint(struct playback *player)
{
	bool paused = false;
	uint32_t pause_at = 0;
	int ret = 0;
	for (;;) {
		if (stopped(player)) {
			ret = -ECANCELED;
			break;
		}
		if (atomic_load(&player->seek_ms) != NO_SEEK) {
			ret = -EAGAIN;
			break;
		}
		apply_volume(player);
		if (player->preroll || !atomic_load(&player->pause_requested)) {
			break;
		}
		if (!paused) {
			paused = true;
			pause_at = rtos_get_time();
			set_amplifier(false);
			if (player->audio != NULL && player->audio->sink != NULL &&
			    audio_play_control(player->audio->sink, AUDIO_PLAY_PAUSE) != BK_OK) {
				audio_close(player);
			}
		}
		rtos_delay_milliseconds(10);
	}
	if (paused && ret == 0) {
		if (player->audio != NULL && player->audio->sink != NULL &&
		    audio_play_control(player->audio->sink, AUDIO_PLAY_RESUME) != BK_OK) {
			audio_close(player);
		}
		player->started_ms += rtos_get_time() - pause_at;
	}
	update_amplifier(player);
	if (ret == 0) {
		update_danmaku(player);
	}
	return ret;
}

static int audio_submit(struct playback *player, unsigned samples)
{
	struct playback_audio *audio = player->audio;
	if (audio->sink == NULL) {
		audio_play_cfg_t config = DEFAULT_AUDIO_PLAY_CONFIG();
		config.sampRate = audio->rate;
		audio->volume = bili_player_get_volume();
		config.volume = audio_gain(audio->volume);
		config.frame_size = AAC_MAX_NSAMPS * sizeof(audio->pcm[0]);
		config.pool_size = config.frame_size * 12;
		audio->sink = audio_play_create(AUDIO_PLAY_ONBOARD_SPEAKER, &config);
		if (audio->sink == NULL || audio_play_open(audio->sink) != BK_OK) {
			return -EIO;
		}
		if (audio->volume == 0) {
			audio_play_control(audio->sink, AUDIO_PLAY_MUTE);
		}
		BK_LOGI(TAG, "%s %u Hz, %u channels, speaker mono\r\n",
			audio->track != NULL ? "AAC-LC" : "LAN PCM",
			(unsigned)audio->rate, (unsigned)audio->channels);
	}
	if (audio->channels == 2) {
		for (unsigned i = 0; i < samples; i++) {
			audio->pcm[i] = (audio->pcm[2 * i] + audio->pcm[2 * i + 1]) / 2;
		}
	}
	unsigned bytes = samples * sizeof(audio->pcm[0]);
	return audio_play_write_data(audio->sink, (char *)audio->pcm, bytes) == (int)bytes ?
		0 : -EIO;
}

static void audio_pump(struct playback *player)
{
	struct playback_audio *audio = player->audio;
	if (audio == NULL || audio->eof || player->preroll) {
		return;
	}

	for (unsigned i = 0; i < 12 && !stopped(player); i++) {
		int ret = 1;
		if (!audio->pending) {
			ret = bili_mp4_next(audio->track, audio->coded, sizeof(audio->coded),
					   &audio->sample);
			if (ret == 0) {
				audio->eof = true;
				return;
			}
			if (ret < 0) {
				BK_LOGW(TAG, "AAC sample error %d\r\n", ret);
				audio_close(player);
				return;
			}
			audio->pending = true;
		}
		uint32_t clock = rtos_get_time() - player->started_ms;
		uint32_t duration = (AAC_MAX_NSAMPS * 1000U + audio->rate - 1) / audio->rate;
		if (audio->sample.pts_ms > (int64_t)clock + AUDIO_AHEAD_MS) {
			return;
		}
		audio->pending = false;

		unsigned char *input = audio->coded;
		int bytes = (int)audio->sample.size;
		ret = AACDecode(audio->decoder, &input, &bytes, audio->pcm);
		if (ret != 0) {
			BK_LOGW(TAG, "AAC decode error %d\r\n", ret);
			audio_close(player);
			return;
		}
		AACFrameInfo frame;
		AACGetLastFrameInfo(audio->decoder, &frame);
		if (frame.nChans != audio->channels || frame.sampRateOut != (int)audio->rate ||
		    frame.bitsPerSample != 16 || frame.outputSamps != AAC_MAX_NSAMPS * audio->channels) {
			BK_LOGW(TAG, "Unsupported AAC output format\r\n");
			audio_close(player);
			return;
		}
		if (audio->sample.pts_ms < player->start_position_ms) {
			continue;
		}
		uint32_t pts = (uint32_t)audio->sample.pts_ms;
		/* Rebase after a decoder stall so the speaker and video do not drift apart. */
		if (clock > pts && clock - pts > AUDIO_AHEAD_MS) {
			player->started_ms += clock - pts;
		}
		if (audio_submit(player, AAC_MAX_NSAMPS) != 0) {
			BK_LOGW(TAG, "Speaker write failed\r\n");
			audio_close(player);
			return;
		}
		audio->frames++;
		audio->end_ms = pts + duration;
		update_amplifier(player);
	}
}

static int audio_drain(struct playback *player, uint32_t video_end_ms)
{
	struct playback_audio *audio = player->audio;
	while (audio != NULL && audio->sink != NULL) {
		int ret = playback_checkpoint(player);
		if (ret != 0) {
			return ret;
		}
		audio = player->audio;
		if (audio == NULL) {
			break;
		}
		uint32_t elapsed = rtos_get_time() - player->started_ms;
		if (!audio->eof && elapsed < video_end_ms) {
			audio_pump(player);
			audio = player->audio;
		} else if (elapsed >= buffered_audio_end(audio)) {
			break;
		}
		rtos_delay_milliseconds(10);
	}
	return 0;
}

static unsigned int clamp_color(int value)
{
	if (value < 0) {
		return 0;
	}
	return value > 255 ? 255U : (unsigned int)value;
}

static void convert_frame(uint16_t *pixels, const struct bili_h264_frame *frame)
{
	for (unsigned int row = 0; row < frame->height; row++) {
		const uint8_t *luma = frame->y + row * frame->y_stride;
		const uint8_t *u = frame->u + (row / 2) * frame->uv_stride;
		const uint8_t *v = frame->v + (row / 2) * frame->uv_stride;
		for (unsigned int col = 0; col < frame->width; col++) {
			int y = 298 * (luma[col] - 16);
			int cb = u[col / 2] - 128;
			int cr = v[col / 2] - 128;
			unsigned int red = clamp_color((y + 409 * cr + 128) >> 8);
			unsigned int green = clamp_color((y - 100 * cb - 208 * cr + 128) >> 8);
			unsigned int blue = clamp_color((y + 516 * cb + 128) >> 8);
			*pixels++ = (uint16_t)(((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3));
		}
	}
}

static bool video_late(const struct playback *player, uint32_t pts, uint32_t tolerance)
{
	const struct playback_audio *audio = player->audio;
	uint32_t elapsed = rtos_get_time() - player->started_ms;
	return !player->preroll && audio != NULL && audio->sink != NULL && (!audio->eof || pts < audio->end_ms) &&
		elapsed > pts && elapsed - pts > tolerance;
}

static uint16_t rgb565(unsigned int red, unsigned int green, unsigned int blue)
{
	return (uint16_t)(((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3));
}

static void convert_jpeg_frame(uint16_t *out, const uint8_t *packed, size_t pixels)
{
	/* BK7258 JPEG DMA stores each pair in memory as Cr, Y1, Cb, Y0. */
	for (size_t i = 0; i < pixels; i += 2, packed += 4) {
		int cr = packed[0] - 128;
		int cb = packed[2] - 128;
		int y0 = packed[3];
		int y1 = packed[1];
		int red = (359 * cr + 128) >> 8;
		int green = (-88 * cb - 183 * cr + 128) >> 8;
		int blue = (454 * cb + 128) >> 8;
		*out++ = rgb565(clamp_color(y0 + red), clamp_color(y0 + green),
			clamp_color(y0 + blue));
		*out++ = rgb565(clamp_color(y1 + red), clamp_color(y1 + green),
			clamp_color(y1 + blue));
	}
}

static int submit_pixels(struct playback *player, uint32_t width, uint32_t height,
			 uint32_t position, bool first_after_seek)
{
	uint16_t *pixels = player->pixels[player->next_buffer];
	player->preroll = false;
	lv_vendor_disp_lock();
	int ret = bili_player_view_present(pixels, width, height, width * sizeof(*pixels));
	if (ret == 0) {
		if (player->frames == 0 || first_after_seek) {
			bili_player_view_set_status("");
		}
		if (player->duration_ms != 0 &&
		    (player->frames == 0 || first_after_seek || position - player->progress_ms >= 250U)) {
			player->progress_ms = position;
			bili_player_view_set_progress(position);
		}
	}
	lv_vendor_disp_unlock();
	if (ret == 0) {
		player->next_buffer ^= 1U;
		player->frames++;
	}
	rtos_delay_milliseconds(1);
	return ret;
}

static int show_pixels(struct playback *player, uint32_t target_ms, uint32_t width, uint32_t height)
{
	if (player->preroll && target_ms < player->start_position_ms) {
		return 0;
	}
	bool first_after_seek = player->preroll;
	for (;;) {
		int ret = playback_checkpoint(player);
		if (ret != 0) {
			return ret;
		}
		if (first_after_seek) {
			player->started_ms = rtos_get_time() - target_ms;
			break;
		}
		audio_pump(player);
		uint32_t elapsed = rtos_get_time() - player->started_ms;
		if (elapsed >= target_ms) {
			break;
		}
		uint32_t wait = target_ms - elapsed;
		rtos_delay_milliseconds(wait > 20 ? 20 : wait);
	}
	return submit_pixels(player, width, height, rtos_get_time() - player->started_ms,
			     first_after_seek);
}

static int present_frame(struct playback *player, const struct bili_h264_frame *frame,
			 uint32_t target_ms, uint32_t width, uint32_t height)
{
	if (frame->width != width || frame->height != height) {
		return -EOPNOTSUPP;
	}
	audio_pump(player);
	if (player->frames != 0 && video_late(player, target_ms, VIDEO_DISPLAY_LAG_MS)) {
		player->dropped++;
		rtos_delay_milliseconds(1);
		return 0;
	}
	convert_frame(player->pixels[player->next_buffer], frame);
	return show_pixels(player, target_ms, width, height);
}

/* Synchronous decoding leaves both buffers owned by the player. */
static bk_err_t jpeg_input_done(frame_buffer_t *input)
{
	(void)input;
	return BK_OK;
}

static bk_err_t jpeg_output_done(uint32_t format, uint32_t result, frame_buffer_t *output)
{
	output->fmt = format;
	return result;
}

static bool jpeg_header_matches(const uint8_t *data, size_t size, uint32_t width, uint32_t height)
{
	if (size < 4 || data[0] != 0xff || data[1] != 0xd8) {
		return false;
	}
	bool have_frame = false;
	for (size_t pos = 2; size - pos >= 4;) {
		const uint8_t *segment = data + pos;
		size_t length = (segment[2] << 8) | segment[3];
		if (segment[0] != 0xff || length < 2 || length > size - pos - 2) {
			return false;
		}
		if (segment[1] == 0xda) {
			return have_frame && length < size - pos - 2;
		}
		if (segment[1] == 0xc0) {
			if (have_frame || length != 17 || segment[4] != 8 ||
			    ((uint32_t)segment[5] << 8 | segment[6]) != height ||
			    ((uint32_t)segment[7] << 8 | segment[8]) != width ||
			    segment[9] != 3 || segment[11] != 0x21 ||
			    segment[14] != 0x11 || segment[17] != 0x11) {
				return false;
			}
			have_frame = true;
		}
		pos += length + 2;
	}
	return false;
}

static int decode_jpeg(bk_jpeg_decode_hw_handle_t decoder, frame_buffer_t *output,
		       uint8_t *data, size_t size, uint16_t *pixels, uint32_t width, uint32_t height)
{
	if (!jpeg_header_matches(data, size, width, height)) {
		return -EOPNOTSUPP;
	}
	frame_buffer_t input = {
		.frame = data,
		.size = size,
		.length = size,
		.fmt = PIXEL_FMT_JPEG,
	};
	if (bk_jpeg_decode_hw_decode(decoder, &input, output) != BK_OK) {
		return -EBADMSG;
	}
	convert_jpeg_frame(pixels, output->frame, width * height);
	return 0;
}

struct jpeg_decoder {
	bk_jpeg_decode_hw_handle_t handle;
	frame_buffer_t output;
	void *storage;
	bool opened;
};

static int allocate_pixels(struct playback *player, size_t bytes)
{
	for (unsigned i = 0; i < 2; i++) {
		if (player->pixels[i] == NULL) {
			player->pixels[i] = psram_malloc(bytes);
			if (player->pixels[i] == NULL) {
				return -ENOMEM;
			}
		}
	}
	return 0;
}

static uint8_t *jpeg_aligned(void *data)
{
	const uintptr_t mask = JPEG_DMA_ALIGNMENT - 1U;
	return (uint8_t *)(((uintptr_t)data + mask) & ~mask);
}

static int open_jpeg(struct jpeg_decoder *decoder, size_t bytes)
{
	/* Keep DMA scratch space independent of display buffers and cached covers. */
	decoder->storage = psram_malloc(bytes + JPEG_DMA_ALIGNMENT - 1U);
	if (decoder->storage == NULL) {
		BK_LOGW(TAG, "JPEG output allocation failed: %u bytes\r\n", (unsigned)bytes);
		return -ENOMEM;
	}
	decoder->output.frame = jpeg_aligned(decoder->storage);
	decoder->output.size = bytes;
	bk_jpeg_decode_hw_config_t config = {
		.decode_cbs = {
			.in_complete = jpeg_input_done,
			.out_complete = jpeg_output_done,
		},
	};
	if (bk_hardware_jpeg_decode_new(&decoder->handle, &config) != BK_OK ||
	    bk_jpeg_decode_hw_open(decoder->handle) != BK_OK) {
		return -EIO;
	}
	decoder->opened = true;
	return 0;
}

static void close_jpeg(struct jpeg_decoder *decoder)
{
	if (decoder->opened) {
		bk_jpeg_decode_hw_close(decoder->handle);
	}
	if (decoder->handle != NULL) {
		bk_jpeg_decode_hw_delete(decoder->handle);
	}
	psram_free(decoder->storage);
}

static int decode_video(struct playback *player, const struct bili_mp4_reader *reader,
			const struct bili_mp4_reader *audio_reader, uint32_t position_ms)
{
	struct bili_mp4 *mp4 = NULL;
	struct bili_h264 *decoder = NULL;
	struct jpeg_decoder jpeg = {0};
	uint8_t *data = NULL;
	size_t capacity = 0;
	int ret = bili_mp4_open(reader, &mp4);
	if (ret != 0) {
		goto cleanup;
	}
	const struct bili_mp4_info *info = bili_mp4_get_info(mp4);
	if (info->width == 0 || info->height == 0 || info->width > 640 || info->height > 480) {
		ret = -EOPNOTSUPP;
		goto cleanup;
	}
	bool mjpeg = info->codec == BILI_MP4_MJPEG;
	if (mjpeg && info->width % 32 != 0) {
		ret = -EOPNOTSUPP;
		goto cleanup;
	}
	size_t frame_bytes = info->width * info->height * sizeof(uint16_t);
	ret = allocate_pixels(player, frame_bytes);
	if (ret != 0) {
		goto cleanup;
	}
	ret = mjpeg ? open_jpeg(&jpeg, frame_bytes) : bili_h264_open(&decoder);
	if (ret != 0) {
		goto cleanup;
	}
	BK_LOGI(TAG, "Playing %ux%u %s, %u samples\r\n", (unsigned)info->width,
		(unsigned)info->height, mjpeg ? "hardware MJPEG" : "AVC",
		(unsigned)info->sample_count);
	struct bili_mp4_sample first;
	ret = bili_mp4_next(mp4, NULL, 0, &first);
	if (ret != -ENOBUFS) {
		ret = ret == 0 ? -EBADMSG : ret;
		goto cleanup;
	}
	int64_t first_pts = first.pts_ms;
	player->duration_ms = info->duration_ms > INT32_MAX ? INT32_MAX : (uint32_t)info->duration_ms;
	bool can_resync = bili_mp4_enable_video_resync(mp4);
	bool seekable = mjpeg || can_resync;
	if (position_ms != 0 && seekable) {
		uint32_t last_target = player->duration_ms > 100U ? player->duration_ms - 100U : 0;
		if (position_ms > last_target) {
			position_ms = last_target;
		}
		int64_t actual_pts;
		ret = bili_mp4_seek(mp4, first_pts + position_ms, &actual_pts);
		if (ret != 0) {
			goto cleanup;
		}
		if (mjpeg && actual_pts >= first_pts) {
			position_ms = (uint32_t)(actual_pts - first_pts);
		}
		BK_LOGI(TAG, "Seek to %u ms, sync at %lld ms\r\n", (unsigned)position_ms,
			(long long)(actual_pts - first_pts));
	}
	player->start_position_ms = position_ms;
	player->preroll = position_ms != 0 || player->frames != 0;
	audio_open(player, audio_reader, position_ms);
	lv_vendor_disp_lock();
	bili_player_view_set_media(player->duration_ms, seekable, player->audio != NULL);
	bili_player_view_set_progress(position_ms);
	bili_player_view_reset_danmaku();
	lv_vendor_disp_unlock();
	bool seeking_sync = false;
	uint32_t last_video_pts = position_ms;
	player->started_ms = rtos_get_time() - position_ms;
	uint32_t picture = 0;
	/* Baseline pictures are returned in decode order. Keep timing for delayed pictures. */
	uint32_t timestamps[16] = {0};
	for (;;) {
		ret = playback_checkpoint(player);
		if (ret != 0) {
			goto cleanup;
		}
		struct bili_mp4_sample sample;
		ret = bili_mp4_next(mp4, data, capacity, &sample);
		if (ret == -ENOBUFS && sample.size > capacity && sample.size <= BILI_MP4_MAX_SAMPLE_SIZE) {
			psram_free(data);
			data = psram_malloc(sample.size + (mjpeg ? JPEG_DMA_PADDING : 0));
			if (data == NULL) {
				ret = -ENOMEM;
				goto cleanup;
			}
			capacity = sample.size;
			continue;
		}
		if (ret <= 0) {
			break;
		}
		uint64_t elapsed = sample.pts_ms > first_pts ?
			(uint64_t)sample.pts_ms - (uint64_t)first_pts : 0;
		if (elapsed > INT32_MAX) {
			ret = -EOVERFLOW;
			goto cleanup;
		}
		last_video_pts = (uint32_t)elapsed;
		audio_pump(player);
		if (mjpeg) {
			picture++;
			if (player->frames != 0 && video_late(player, last_video_pts, VIDEO_DISPLAY_LAG_MS)) {
				player->skipped++;
				rtos_delay_milliseconds(1);
				continue;
			}
			memset(data + sample.size, 0, JPEG_DMA_PADDING);
			ret = decode_jpeg(jpeg.handle, &jpeg.output, data, sample.size,
					  player->pixels[player->next_buffer], info->width, info->height);
			if (ret == 0) {
				ret = show_pixels(player, last_video_pts, info->width, info->height);
			}
			if (ret != 0) {
				goto cleanup;
			}
			continue;
		}
		if (can_resync && player->frames != 0 &&
		    video_late(player, last_video_pts, VIDEO_RESYNC_LAG_MS)) {
			seeking_sync = true;
		}
		if (seeking_sync) {
			if (!sample.keyframe || video_late(player, last_video_pts, VIDEO_RESYNC_LAG_MS)) {
				player->skipped++;
				rtos_delay_milliseconds(1);
				continue;
			}
			bili_h264_close(decoder);
			decoder = NULL;
			ret = bili_h264_open(&decoder);
			if (ret != 0) {
				goto cleanup;
			}
			player->resyncs++;
			seeking_sync = false;
		}
		timestamps[picture % 16U] = last_video_pts;
		unsigned int zero_consumed = 0;
		for (size_t offset = 0; offset < sample.size && !stopped(player);) {
			struct bili_h264_frame frame;
			size_t consumed = 0;
			ret = bili_h264_decode(decoder, data + offset, sample.size - offset,
					       picture, &consumed, &frame);
			if (ret < 0) {
				goto cleanup;
			}
			if (consumed > sample.size - offset ||
			    (consumed == 0 && (ret == 0 || ++zero_consumed > 3))) {
				ret = -EBADMSG;
				goto cleanup;
			}
			if (consumed != 0) {
				zero_consumed = 0;
			}
			offset += consumed;
			if (ret == 1) {
				ret = present_frame(player, &frame, timestamps[frame.picture_id % 16U],
						    info->width, info->height);
				if (ret != 0) {
					goto cleanup;
				}
			}
		}
		audio_pump(player);
		picture++;
	}
	while (ret == 0 && !stopped(player) && !seeking_sync && !mjpeg) {
		struct bili_h264_frame frame;
		ret = bili_h264_flush(decoder, &frame);
		if (ret != 1) {
			break;
		}
		ret = present_frame(player, &frame, timestamps[frame.picture_id % 16U],
				    info->width, info->height);
	}
	if (stopped(player)) {
		ret = -ECANCELED;
	} else if (ret == 0 && player->frames == 0) {
		ret = -EBADMSG;
	}
	if (ret == 0) {
		ret = audio_drain(player, last_video_pts);
	}
cleanup:
	audio_close(player);
	if (player->dropped || player->skipped) {
		BK_LOGI(TAG, "AV sync: %u frames not drawn, %u samples skipped, %u decoder restarts\r\n",
			(unsigned)player->dropped, (unsigned)player->skipped, (unsigned)player->resyncs);
	}
	psram_free(data);
	bili_h264_close(decoder);
	close_jpeg(&jpeg);
	bili_mp4_close(mp4);
	return ret;
}

static int play_sd_file(struct playback *player, const char *path)
{
	if (strncmp(path, BILI_SD_PATH "/", sizeof(BILI_SD_PATH)) != 0) {
		return -EINVAL;
	}
	/* Leave room for the native drive prefix and the existing CLI path limit. */
	char native_path[260];
	int length = snprintf(native_path, sizeof(native_path), VIDEO_FAT_VOLUME "%s",
			      path + sizeof(BILI_SD_PATH) - 1);
	if (length < 0 || (size_t)length >= sizeof(native_path)) {
		return -EINVAL;
	}
	struct video_file *video = psram_malloc(sizeof(*video));
	if (video == NULL) {
		return -ENOMEM;
	}
	memset(video, 0, sizeof(*video));
	video->player = player;

	int ret = -EIO;
	FRESULT result = f_open(&video->index_file, native_path, FA_READ);
	if (result == FR_NO_FILE || result == FR_NO_PATH) {
		ret = -ENOENT;
	}
	if (result == FR_OK) {
		if (f_open(&video->sample_file, native_path, FA_READ) == FR_OK) {
			const struct bili_mp4_reader reader = {
				.ctx = video,
				.size = f_size(&video->index_file),
				.read_at = read_index,
				.read_sample_at = read_sample,
			};
			BK_LOGI(TAG, "TF video bytes: %llu\r\n", (unsigned long long)reader.size);
			struct bili_mp4_reader audio_reader = reader;
			audio_reader.read_sample_at = read_audio;
			bool have_audio_file = f_open(&video->audio_file, native_path, FA_READ) == FR_OK;
			if (reader.size == 0) {
				ret = -EBADMSG;
			} else {
				uint32_t position = 0;
				do {
					ret = decode_video(player, &reader,
						have_audio_file ? &audio_reader : NULL, position);
					if (ret == -EAGAIN) {
						position = atomic_exchange(&player->seek_ms, NO_SEEK);
					}
				} while (ret == -EAGAIN && !stopped(player));
				if (stopped(player)) {
					ret = -ECANCELED;
				}
			}
			if (have_audio_file) {
				f_close(&video->audio_file);
			}
			f_close(&video->sample_file);
		}
		f_close(&video->index_file);
	}
	psram_free(video);
	return ret;
}

static int open_view(struct playback *player, const char *title)
{
	static const struct bili_player_controls controls = {
		.stop = stop_playback,
		.pause = request_pause,
		.seek = request_seek,
		.volume = request_volume,
	};
	uint8_t volume = bili_player_get_volume();
	atomic_init(&player->seek_ms, NO_SEEK);
	lv_vendor_disp_lock();
	int ret = bili_player_view_open(title, &controls, player, volume);
	lv_vendor_disp_unlock();
	return ret;
}

static void start_danmaku(struct playback *player, const char *bvid, uint64_t cid, bool lookup_title)
{
	player->danmaku = bili_dm_start(bvid, cid, lookup_title);
	if (player->danmaku != NULL) {
		lv_vendor_disp_lock();
		bili_player_view_enable_danmaku(true);
		lv_vendor_disp_unlock();
	}
}

static int finish(struct playback *player, int ret)
{
	lv_vendor_disp_lock();
	bili_player_view_reset_danmaku();
	bili_player_view_enable_danmaku(false);
	if (ret == 0) {
		bili_player_view_set_progress(player->duration_ms);
	}
	bili_player_view_set_media(0, false, false);
	lv_vendor_disp_unlock();
	bili_dm_stop(player->danmaku);
	bili_dm_free(player->dm_segment);
	bili_dm_free(player->dm_next_segment);
	if (ret != -ECANCELED) {
		char status[64];
		if (ret == 0) {
			set_status("播放结束");
		} else if (ret == -EOPNOTSUPP) {
			set_status("暂不支持此视频格式");
		} else if (ret == -E2BIG) {
			set_status("视频超过 32 兆字节下载上限");
		} else if (ret == -EFBIG) {
			set_status("视频索引或单帧过大");
		} else if (ret == -EACCES) {
			set_status("请检查服务器密码");
		} else if (ret == -ENODEV) {
			set_status("请插入可读取的存储卡");
		} else {
			snprintf(status, sizeof(status), "播放失败（%d）", ret);
			set_status(status);
		}
	}
	if (player->dropped != 0) {
		BK_LOGI(TAG, "Late video frames skipped: %u\r\n", (unsigned)player->dropped);
	}
	BK_LOGI(TAG, "Playback result %d, %u frames in %u ms\r\n", ret,
		(unsigned)player->frames,
		player->frames ? (unsigned)(rtos_get_time() - player->started_ms) : 0);
	/* Keep the last frame or error visible for a bounded time, or exit via Back. */
	uint32_t end = rtos_get_time();
	while (!stopped(player) && rtos_get_time() - end < 3500U) {
		rtos_delay_milliseconds(20);
	}
	lv_vendor_disp_lock();
	bili_player_view_close();
	lv_vendor_disp_unlock();
	psram_free(player->pixels[0]);
	psram_free(player->pixels[1]);
	return ret;
}

enum lan_part { LAN_SIGNATURE, LAN_MEDIA, LAN_LENGTH, LAN_JPEG };

struct lan_mjpeg {
	struct playback *player;
	struct jpeg_decoder jpeg;
	uint8_t *frame;
	uint32_t start_ms;
	uint32_t frames;
	uint32_t audio_through;
	bool has_audio;
	bool rebase;
};

static uint32_t lan_u32(const uint8_t *bytes)
{
	return (uint32_t)bytes[0] << 24 | (uint32_t)bytes[1] << 16 |
	       (uint32_t)bytes[2] << 8 | bytes[3];
}

static uint32_t lan_pts(const struct lan_mjpeg *stream, uint32_t frame)
{
	return stream->start_ms + (uint32_t)((uint64_t)frame * 1000U / LAN_MJPEG_FPS);
}

static uint32_t lan_position(const struct lan_mjpeg *stream)
{
	return lan_pts(stream, stream->frames);
}

static int lan_checkpoint(const struct playback *player)
{
	if (stopped(player)) {
		return -ECANCELED;
	}
	if (atomic_load(&player->seek_ms) != NO_SEEK ||
	    (player->duration_ms != 0 && atomic_load(&player->pause_requested))) {
		return -EAGAIN;
	}
	return 0;
}

static int lan_media(struct lan_mjpeg *stream, uint32_t duration, uint32_t rate)
{
	struct playback *player = stream->player;
	if (duration > INT32_MAX || (rate != 0 && rate != LAN_AUDIO_RATE)) {
		return -EBADMSG;
	}
	if (rate != 0) {
		player->audio = psram_malloc(sizeof(*player->audio));
		if (player->audio == NULL) {
			return -ENOMEM;
		}
		memset(player->audio, 0, sizeof(*player->audio));
		player->audio->rate = rate;
		player->audio->channels = 1;
		player->audio->eof = true;
		stream->has_audio = true;
	}
	player->duration_ms = duration;
	lv_vendor_disp_lock();
	if (duration != 0) {
		bili_player_view_set_media(duration, true, stream->has_audio);
		bili_player_view_set_progress(lan_position(stream));
	} else {
		bili_player_view_set_stream(stream->has_audio);
	}
	lv_vendor_disp_unlock();
	BK_LOGI(TAG, "LAN media: duration %u ms, start %u ms, PCM %u Hz\r\n",
		(unsigned)duration, (unsigned)stream->start_ms, (unsigned)rate);
	return 0;
}

#define LAN_SEGMENT_FRAMES   (3U * LAN_MJPEG_FPS)
#define LAN_QUEUE_FRAMES     (2U * LAN_SEGMENT_FRAMES)
#define LAN_QUEUE_BYTES      (2U * 1024U * 1024U)
#define LAN_CACHE_RESERVE    (1024U * 1024U)
#define LAN_TEMP            BILI_CACHE_VIDEO_DIR "/.part"

struct lan_packet {
	uint32_t jpeg_bytes;
	uint8_t data[];
};

struct lan_disk_header {
	uint32_t magic;
	uint32_t duration;
	uint32_t rate;
};

#define LAN_DISK_MAGIC 0x324d4a42U /* BJM2 */

struct lan_input {
	const char *url;
	const char *token;
	const char *source;
	const char *bvid;
	uint64_t cid;
	uint32_t declared_duration;
	uint32_t index;
	uint32_t duration;
	uint32_t rate;
	struct lan_packet *packets[LAN_QUEUE_FRAMES];
	atomic_uint head;
	atomic_uint tail;
	atomic_uint bytes;
	atomic_bool media_ready;
	atomic_bool stopped;
	atomic_bool done;
	beken_semaphore_t joined;
	int result;
	int status;
	bool disk_enabled;
	int disk_fd;
	uint32_t disk_count;
	size_t disk_reserved;
	size_t disk_bytes;
	enum lan_part part;
	uint8_t header[8];
	size_t used;
	struct lan_packet *packet;
	bool ended;
};

static bool lan_input_stopped(void *ctx)
{
	struct lan_input *in = ctx;
	return atomic_load(&in->stopped);
}

static unsigned lan_count(const struct lan_input *in)
{
	unsigned tail = atomic_load(&in->tail);
	return atomic_load(&in->head) - tail;
}

static size_t lan_packet_bytes(const struct lan_input *in, uint32_t jpeg)
{
	return jpeg + (in->rate != 0 ? LAN_AUDIO_BYTES : 0);
}

static struct lan_packet *lan_get_packet(struct lan_input *in, uint32_t jpeg)
{
	size_t size = sizeof(struct lan_packet) + lan_packet_bytes(in, jpeg);
	bool refill = false;
	while (!lan_input_stopped(in)) {
		unsigned count = lan_count(in);
		unsigned bytes = atomic_load(&in->bytes);
		if (count >= LAN_QUEUE_FRAMES || bytes + size > LAN_QUEUE_BYTES) {
			refill = true;
		}
		if (!refill || (count <= LAN_SEGMENT_FRAMES && bytes <= LAN_QUEUE_BYTES / 2)) {
			struct lan_packet *packet = psram_malloc(size);
			if (packet != NULL) {
				packet->jpeg_bytes = jpeg;
			}
			return packet;
		}
		rtos_delay_milliseconds(10);
	}
	return NULL;
}

static void lan_push(struct lan_input *in, struct lan_packet *packet)
{
	unsigned head = atomic_load(&in->head);
	in->packets[head % LAN_QUEUE_FRAMES] = packet;
	atomic_fetch_add(&in->bytes, sizeof(*packet) + lan_packet_bytes(in, packet->jpeg_bytes));
	atomic_store(&in->head, head + 1);
	in->index++;
}

static struct lan_packet *lan_pop(struct lan_input *in)
{
	unsigned tail = atomic_load(&in->tail);
	if (tail == atomic_load(&in->head)) {
		return NULL;
	}
	struct lan_packet *packet = in->packets[tail % LAN_QUEUE_FRAMES];
	atomic_store(&in->tail, tail + 1);
	return packet;
}

static void lan_free_packet(struct lan_input *in, struct lan_packet *packet)
{
	size_t bytes = sizeof(*packet) + lan_packet_bytes(in, packet->jpeg_bytes);
	psram_free(packet);
	atomic_fetch_sub(&in->bytes, bytes);
}

static bool lan_cache_path(const struct lan_input *in, uint32_t index, char path[80])
{
	if (!in->disk_enabled || in->bvid == NULL) {
		return false;
	}
	int n = snprintf(path, 80, BILI_CACHE_VIDEO_DIR "/%s-%llu-%u.mjc", in->bvid,
			 (unsigned long long)in->cid, (unsigned)(index / LAN_SEGMENT_FRAMES));
	return n > 0 && n < 80;
}

static bool lan_disk_io(int fd, void *buffer, size_t size, bool writing)
{
	uint8_t *bytes = buffer;
	while (size != 0) {
		size_t piece = size < 16384U ? size : 16384U;
		ssize_t n = writing ? write(fd, bytes, piece) : read(fd, bytes, piece);
		if (n <= 0) {
			return false;
		}
		bytes += n;
		size -= n;
	}
	return true;
}

static int lan_input_media(struct lan_input *in, uint32_t duration, uint32_t rate)
{
	if (duration > INT32_MAX || (rate != 0 && rate != LAN_AUDIO_RATE)) {
		return -EBADMSG;
	}
	if (atomic_load(&in->media_ready)) {
		return duration == in->duration && rate == in->rate ? 0 : -EBADMSG;
	}
	in->duration = duration;
	in->rate = rate;
	atomic_store(&in->media_ready, true);
	return 0;
}

static void lan_cache_close(struct lan_input *in, bool complete, bool eof)
{
	if (in->disk_fd < 0) {
		return;
	}
	uint32_t zero = 0;
	bool clean = complete && (!eof || lan_disk_io(in->disk_fd, &zero, sizeof(zero), true)) &&
		     fsync(in->disk_fd) == 0;
	if (close(in->disk_fd) != 0) {
		clean = false;
	}
	in->disk_fd = -1;
	char path[80];
	if (clean && in->disk_count != 0 &&
	    lan_cache_path(in, in->index - in->disk_count, path)) {
		(void)bili_cache_publish(LAN_TEMP, path, in->disk_reserved);
	} else {
		bili_cache_release(in->disk_reserved);
	}
	(void)unlink(LAN_TEMP);
	in->disk_count = 0;
	in->disk_reserved = 0;
	in->disk_bytes = 0;
}

static void lan_cache_add(struct lan_input *in, struct lan_packet *packet)
{
	if (!in->disk_enabled) {
		return;
	}
	if (in->disk_fd < 0) {
		if (in->index % LAN_SEGMENT_FRAMES != 0) {
			return;
		}
		if (bili_cache_reserve(LAN_CACHE_RESERVE) != 0) {
			return;
		}
		in->disk_reserved = LAN_CACHE_RESERVE;
		in->disk_fd = open(LAN_TEMP, O_CREAT | O_TRUNC | O_WRONLY);
		if (in->disk_fd < 0) {
			bili_cache_release(in->disk_reserved);
			in->disk_reserved = 0;
			in->disk_enabled = false;
			return;
		}
		struct lan_disk_header header = {LAN_DISK_MAGIC, in->duration, in->rate};
		if (!lan_disk_io(in->disk_fd, &header, sizeof(header), true)) {
			lan_cache_close(in, false, false);
			return;
		}
		in->disk_bytes = sizeof(header);
	}
	size_t size = sizeof(packet->jpeg_bytes) + lan_packet_bytes(in, packet->jpeg_bytes);
	if (in->disk_bytes + size + sizeof(uint32_t) > in->disk_reserved) {
		if (bili_cache_reserve(LAN_CACHE_RESERVE) != 0) {
			lan_cache_close(in, false, false);
			return;
		}
		in->disk_reserved += LAN_CACHE_RESERVE;
	}
	if (!lan_disk_io(in->disk_fd, packet, size, true)) {
		lan_cache_close(in, false, false);
		return;
	}
	in->disk_bytes += size;
	in->disk_count++;
}

/* Reads only complete cached segments. A zero length is saved at a verified EOF. */
static bool lan_cache_read(struct lan_input *in)
{
	char path[80];
	if (!lan_cache_path(in, in->index, path) || !bili_cache_pin(path)) {
		return false;
	}
	int fd = open(path, O_RDONLY);
	if (fd < 0) {
		bili_cache_unpin(path);
		return false;
	}
	struct lan_disk_header header;
	uint32_t requested = in->index;
	bool valid = lan_disk_io(fd, &header, sizeof(header), false) &&
		     header.magic == LAN_DISK_MAGIC &&
		     lan_input_media(in, header.duration, header.rate) == 0;
	unsigned skip = requested % LAN_SEGMENT_FRAMES;
	for (unsigned i = 0; valid && i < LAN_SEGMENT_FRAMES && !lan_input_stopped(in); i++) {
		uint32_t jpeg;
		if (!lan_disk_io(fd, &jpeg, sizeof(jpeg), false) || jpeg > LAN_MJPEG_MAX_FRAME) {
			break;
		}
		if (jpeg == 0) {
			in->ended = true;
			break;
		}
		size_t bytes = lan_packet_bytes(in, jpeg);
		if (i < skip) {
			if (lseek(fd, bytes, SEEK_CUR) < 0) {
				break;
			}
			continue;
		}
		struct lan_packet *packet = lan_get_packet(in, jpeg);
		if (packet == NULL || !lan_disk_io(fd, packet->data, bytes, false)) {
			psram_free(packet);
			break;
		}
		lan_push(in, packet);
	}
	close(fd);
	bili_cache_unpin(path);
	if (in->index != requested) {
		BK_LOGI(TAG, "LAN TF hit: %u frames at %u ms\r\n", (unsigned)(in->index - requested),
			(unsigned)((uint64_t)requested * 1000U / LAN_MJPEG_FPS));
	}
	return in->ended || (in->index != requested && in->index % LAN_SEGMENT_FRAMES == 0);
}

static int read_lan_mjpeg(void *ctx, const uint8_t *data, size_t len)
{
	struct lan_input *in = ctx;
	while (len != 0) {
		if (lan_input_stopped(in)) {
			return -ECANCELED;
		}
		if (in->ended) {
			return -EBADMSG;
		}
		uint8_t *out = in->header;
		size_t size = in->part == LAN_MEDIA ? 8U : 4U;
		if (in->part == LAN_JPEG) {
			out = in->packet->data;
			size = lan_packet_bytes(in, in->packet->jpeg_bytes);
		}
		size_t piece = size - in->used;
		piece = piece < len ? piece : len;
		memcpy(out + in->used, data, piece);
		in->used += piece;
		len -= piece;
		data += piece;
		if (in->used < size) {
			continue;
		}
		in->used = 0;
		int ret = 0;
		switch (in->part) {
		case LAN_SIGNATURE:
			if (memcmp(in->header, "BJM2", 4) == 0) {
				in->part = LAN_MEDIA;
			} else if (in->index == 0 && memcmp(in->header, "BJM1", 4) == 0) {
				in->part = LAN_LENGTH;
				ret = lan_input_media(in, 0, 0);
			} else {
				return -EBADMSG;
			}
			break;
		case LAN_MEDIA:
			ret = lan_input_media(in, lan_u32(in->header), lan_u32(in->header + 4));
			in->part = LAN_LENGTH;
			break;
		case LAN_LENGTH: {
			uint32_t jpeg = lan_u32(in->header);
			if (jpeg > LAN_MJPEG_MAX_FRAME) {
				return -EFBIG;
			}
			if (jpeg == 0) {
				in->ended = true;
				break;
			}
			in->packet = lan_get_packet(in, jpeg);
			if (in->packet == NULL) {
				return lan_input_stopped(in) ? -ECANCELED : -ENOMEM;
			}
			in->part = LAN_JPEG;
			break;
		}
		case LAN_JPEG:
			lan_cache_add(in, in->packet);
			lan_push(in, in->packet);
			in->packet = NULL;
			if (in->disk_count == LAN_SEGMENT_FRAMES) {
				lan_cache_close(in, true, false);
			}
			in->part = LAN_LENGTH;
			break;
		default:
			return -EBADMSG;
		}
		if (ret != 0) {
			return ret;
		}
	}
	return 0;
}

static void lan_input_thread(beken_thread_arg_t arg)
{
	struct lan_input *in = arg;
	while (!lan_input_stopped(in) && !in->ended && lan_cache_read(in)) {
	}
	int ret = 0;
	uint32_t start = (uint32_t)((uint64_t)in->index * 1000U / LAN_MJPEG_FPS);
	if (atomic_load(&in->media_ready) && in->duration != 0 && start >= in->duration) {
		in->ended = true;
	}
	if (!in->ended && !lan_input_stopped(in)) {
		char endpoint[320];
		int len = snprintf(endpoint, sizeof(endpoint), "%s%cstart=%u&duration=%u", in->url,
				   strchr(in->url, '?') == NULL ? '?' : '&',
				   (unsigned)start, (unsigned)in->declared_duration);
		if (len >= 0 && (size_t)len < sizeof(endpoint) && in->source != NULL && in->bvid != NULL) {
			int extra = snprintf(endpoint + len, sizeof(endpoint) - (size_t)len, "&bvid=%s&cid=%llu",
					     in->bvid, (unsigned long long)in->cid);
			len = extra < 0 ? extra : len + extra;
		}
		if (len < 0 || (size_t)len >= sizeof(endpoint)) {
			ret = -EINVAL;
		} else {
			char headers[BILI_SERVER_TOKEN_MAX + 25] = "";
			if (in->token[0] != '\0') {
				snprintf(headers, sizeof(headers), "Authorization: Bearer %s\r\n", in->token);
			}
			const struct bili_http_bk_opts opts = {
				.headers = headers,
				.range_start = -1,
				.timeout_ms = in->source == NULL ? LAN_MJPEG_TIMEOUT_MS : 15000,
				.idle_timeout = true,
				.cancelled = lan_input_stopped,
				.cancel_ctx = in,
			};
			struct bili_http_bk_result result = {0};
			ret = in->source == NULL ?
			      bili_http_bk_get(endpoint, &opts, read_lan_mjpeg, in, &result) :
			      bili_http_bk_post_text(endpoint, &opts, in->source, read_lan_mjpeg, in, &result);
			in->status = result.status;
			if (result.status == 401 || result.status == 403) {
				ret = -EACCES;
			}
			if (ret == 0 && (result.status != 200 || !in->ended)) {
				ret = -EBADMSG;
			}
		}
	}
	lan_cache_close(in, ret == 0 && in->ended, true);
	psram_free(in->packet);
	in->result = ret;
	atomic_store(&in->done, true);
	rtos_set_semaphore(&in->joined);
	rtos_delete_thread(NULL);
}

static int lan_pump_audio(struct lan_mjpeg *stream, const struct lan_input *in,
			  const struct lan_packet *current, uint32_t clock)
{
	struct playback *player = stream->player;
	if (!stream->has_audio) {
		return 0;
	}
	apply_volume(player);
	unsigned tail = atomic_load(&in->tail);
	unsigned count = atomic_load(&in->head) - tail;
	while (lan_pts(stream, stream->audio_through) <= clock + LAN_AUDIO_LEAD_MS) {
		unsigned ahead = stream->audio_through - stream->frames;
		if (ahead > count) {
			break;
		}
		const struct lan_packet *packet = ahead != 0 ?
			in->packets[(tail + ahead - 1U) % LAN_QUEUE_FRAMES] : current;
		memcpy(player->audio->pcm, packet->data + packet->jpeg_bytes, LAN_AUDIO_BYTES);
		int ret = audio_submit(player, LAN_AUDIO_SAMPLES);
		if (ret != 0) {
			return ret;
		}
		player->audio->frames++;
		player->audio->end_ms = lan_pts(stream, ++stream->audio_through);
	}
	return 0;
}

static int submit_lan_jpeg(struct lan_mjpeg *stream, const struct lan_input *in,
			   const struct lan_packet *packet)
{
	struct playback *player = stream->player;
	size_t size = packet->jpeg_bytes;
	uint32_t pts = lan_position(stream);
	if (size < 4 || packet->data[size - 2] != 0xff || packet->data[size - 1] != 0xd9) {
		return -EBADMSG;
	}
	if (atomic_load(&player->pause_requested)) {
		if (player->duration_ms != 0) {
			return -EAGAIN;
		}
		set_amplifier(false);
		stream->audio_through = ++stream->frames;
		stream->rebase = true;
		return 0;
	}

	bool first = stream->rebase;
	if (first) {
		stream->audio_through = stream->frames;
	}
	uint32_t clock = first ? pts : rtos_get_time() - player->started_ms;
	int ret = lan_pump_audio(stream, in, packet, clock);
	if (ret != 0) {
		return ret;
	}
	/* Only start or restart a clock when the buffer is primed. A late decode
	 * must not move the playback timeline back under the audio or subtitles. */
	if (first) {
		player->started_ms = rtos_get_time() - pts;
	}
	update_amplifier(player);

	if (clock > pts && clock - pts > LAN_VIDEO_LAG_MS) {
		player->dropped++;
		update_danmaku_at(player, pts);
		stream->frames++;
		return 0;
	}
	memcpy(stream->frame, packet->data, size);
	memset(stream->frame + size, 0, JPEG_DMA_PADDING);
	ret = decode_jpeg(stream->jpeg.handle, &stream->jpeg.output, stream->frame, size,
			  player->pixels[player->next_buffer], LAN_MJPEG_WIDTH, LAN_MJPEG_HEIGHT);
	if (ret != 0) {
		return ret;
	}
	for (;;) {
		ret = lan_checkpoint(player);
		if (ret != 0) {
			return ret;
		}
		clock = rtos_get_time() - player->started_ms;
		ret = lan_pump_audio(stream, in, packet, clock);
		if (ret != 0 || clock >= pts) {
			break;
		}
		uint32_t wait = pts - clock;
		rtos_delay_milliseconds(wait > 10U ? 10U : wait);
	}
	if (ret != 0) {
		return ret;
	}
	update_danmaku_at(player, pts);
	ret = submit_pixels(player, LAN_MJPEG_WIDTH, LAN_MJPEG_HEIGHT, pts, first);
	if (ret == 0) {
		if (first) {
			BK_LOGI(TAG, "LAN MJPEG frame displayed at %u ms\r\n", (unsigned)pts);
		}
		stream->frames++;
		stream->rebase = false;
	}
	return ret;
}

static int play_lan_buffer(struct lan_mjpeg *stream, struct lan_input *in)
{
	struct playback *player = stream->player;
	bool buffering = true;
	while (true) {
		int ret = lan_checkpoint(player);
		if (ret != 0) {
			return ret;
		}
		unsigned count = lan_count(in);
		bool done = atomic_load(&in->done);
		if (count == 0 && done) {
			/* Recheck the queue after acquiring the final publication. */
			if (lan_count(in) != 0) {
				continue;
			}
			return stream->frames != 0 ? audio_drain(player, lan_position(stream)) : -EBADMSG;
		}
		if (count == 0 && !buffering) {
			buffering = true;
			audio_close(player);
			show_buffering();
			BK_LOGI(TAG, "LAN buffer underrun at %u ms\r\n", (unsigned)lan_position(stream));
		}
		if (buffering) {
			if (count == 0 || (!done && count < LAN_SEGMENT_FRAMES &&
					  atomic_load(&in->bytes) < LAN_QUEUE_BYTES / 2)) {
				rtos_delay_milliseconds(10);
				continue;
			}
			ret = lan_media(stream, in->duration, in->rate);
			if (ret != 0) {
				return ret;
			}
			buffering = false;
			stream->rebase = true;
			BK_LOGI(TAG, "LAN buffer ready: %u frames\r\n", count);
		}
		struct lan_packet *packet = lan_pop(in);
		ret = submit_lan_jpeg(stream, in, packet);
		lan_free_packet(in, packet);
		if (ret != 0) {
			return ret;
		}
	}
}

static int receive_mjpeg(struct playback *player, const char *url, const char *token, const char *source,
			 uint32_t duration, const char *bvid, uint64_t cid)
{
	struct lan_mjpeg stream = {.player = player};
	size_t frame_bytes = LAN_MJPEG_WIDTH * LAN_MJPEG_HEIGHT * sizeof(uint16_t);
	void *input = psram_malloc(LAN_MJPEG_MAX_FRAME + JPEG_DMA_PADDING + JPEG_DMA_ALIGNMENT - 1U);
	int ret = input == NULL ? -ENOMEM : allocate_pixels(player, frame_bytes);
	if (ret == 0) {
		ret = open_jpeg(&stream.jpeg, frame_bytes);
	}
	if (ret == 0) {
		stream.frame = jpeg_aligned(input);
	}
	bool disk_enabled = bvid != NULL && bili_sd_mount() == 0 && bili_cache_directory() == 0;
	if (disk_enabled) {
		(void)unlink(LAN_TEMP);
	}
	unsigned busy_retries = 0;
	uint32_t position = 0;
	while (ret == 0 && !stopped(player)) {
		uint32_t target = atomic_exchange(&player->seek_ms, NO_SEEK);
		if (target != NO_SEEK) {
			uint32_t end = player->duration_ms;
			position = end > 100U && target >= end - 100U ? end - 100U : target;
			lv_vendor_disp_lock();
			bili_player_view_reset_danmaku();
			lv_vendor_disp_unlock();
		}
		if (atomic_load(&player->pause_requested)) {
			rtos_delay_milliseconds(10);
			continue;
		}
		uint32_t index = (uint32_t)(((uint64_t)position * LAN_MJPEG_FPS + 500U) / 1000U);
		stream.start_ms = (uint32_t)((uint64_t)index * 1000U / LAN_MJPEG_FPS);
		stream.frames = 0;
		struct lan_input in = {
			.url = url, .token = token, .source = source, .bvid = bvid, .cid = cid, .declared_duration = duration,
			.index = index, .disk_enabled = disk_enabled, .disk_fd = -1,
		};
		if (rtos_init_semaphore_ex(&in.joined, 1, 0) != BK_OK) {
			ret = -ENOMEM;
			break;
		}
		if (rtos_create_thread(NULL, BEKEN_APPLICATION_PRIORITY, "bili_lan", lan_input_thread,
				       6144, &in) != BK_OK) {
			rtos_deinit_semaphore(&in.joined);
			ret = -ENOMEM;
			break;
		}
		show_buffering();
		ret = play_lan_buffer(&stream, &in);
		atomic_store(&in.stopped, true);
		rtos_get_semaphore(&in.joined, BEKEN_WAIT_FOREVER);
		rtos_deinit_semaphore(&in.joined);
		struct lan_packet *packet;
		while ((packet = lan_pop(&in)) != NULL) {
			lan_free_packet(&in, packet);
		}
		audio_close(player);
		if (ret == -EAGAIN && !stopped(player)) {
			position = lan_position(&stream);
			busy_retries = 0;
			ret = 0;
			continue;
		}
		if (in.status == 503 && busy_retries++ < 5U) {
			position = lan_position(&stream);
			rtos_delay_milliseconds(200);
			ret = 0;
			continue;
		}
		if ((ret == 0 || ret == -EBADMSG) && in.result != 0) {
			ret = in.result;
		}
		BK_LOGI(TAG, "LAN MJPEG HTTP %d, result %d\r\n", in.status, ret);
		break;
	}
	close_jpeg(&stream.jpeg);
	psram_free(input);
	return stopped(player) ? -ECANCELED : ret;
}

int bili_player_mjpeg(const char *url, const char *token)
{
	struct playback player = {0};
	int ret = open_view(&player, "局域网视频");
	if (ret != 0) {
		return ret;
	}
	ret = receive_mjpeg(&player, url, token, NULL, 0, NULL, 0);
	return finish(&player, ret);
}

int bili_player_stream(struct bili_api_bk *api, const struct bili_video *video, const char *transcoder, const char *token)
{
	struct playback player = {0};
	struct bili_stream stream;
	struct download download = {.fd = -1};
	int ret = open_view(&player, video->title);
	if (ret != 0) {
		return ret;
	}
	ret = transcoder == NULL ? bili_sd_mount() : 0;
	if (ret == 0) {
		ret = bili_api_bk_stream(api, video, &stream);
	}
	if (stopped(&player)) {
		ret = -ECANCELED;
	}
	if (ret == 0 && transcoder != NULL) {
		start_danmaku(&player, video->bvid, stream.cid, false);
		ret = receive_mjpeg(&player, transcoder, token, stream.url, stream.length_ms, video->bvid, stream.cid);
		return finish(&player, ret);
	}
	if (ret == 0) {
		ret = download_video(&player, api, &stream, &download);
		if (ret == -EFBIG) {
			ret = -E2BIG;
		}
	}
	if (download.fd >= 0) {
		if (close(download.fd) != 0 && ret == 0) {
			ret = -EIO;
		}
		if (ret == 0) {
			start_danmaku(&player, video->bvid, stream.cid, false);
			ret = play_sd_file(&player, VIDEO_TEMP);
		}
		(void)unlink(VIDEO_TEMP);
	}
	return finish(&player, ret);
}

int bili_player_file(const char *path, const struct bili_video *video)
{
	struct playback player = {0};
	const char *name = strrchr(path, '/');
	name = name != NULL ? name + 1 : path;
	const char *title = video != NULL && video->title[0] != '\0' ? video->title : name;
	int ret = open_view(&player, title);
	if (ret != 0) {
		return ret;
	}
	ret = bili_sd_mount();
	if (ret == 0) {
		char bvid[13];
		bool lookup_title = video == NULL || video->title[0] == '\0' ||
				    strcmp(video->title, video->bvid) == 0;
		start_danmaku(&player, video != NULL ? video->bvid : bili_filename_bvid(name, bvid),
			      video != NULL ? video->cid : 0, lookup_title);
		ret = play_sd_file(&player, path);
	}
	return finish(&player, ret);
}
