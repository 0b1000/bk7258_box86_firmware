/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BILI_PLAYER_H
#define BILI_PLAYER_H

#include <stdint.h>

struct bili_api_bk;
struct bili_video;

/* Drive the board speaker amplifier off before starting the playback worker. */
int bili_player_audio_init(void);
uint8_t bili_player_get_volume(void);
void bili_player_set_volume(uint8_t volume);

/* Called by the serialized worker. The view may request cancellation. */
int bili_player_stream(struct bili_api_bk *api, const struct bili_video *video, const char *transcoder, const char *token);
/* Pass NULL for files opened directly from TF. */
int bili_player_mjpeg(const char *url, const char *token);
int bili_player_file(const char *path, const struct bili_video *video);

#endif
