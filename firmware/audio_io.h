#ifndef AUDIO_IO_H
#define AUDIO_IO_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void audio_io_init(void);
void audio_set_volume(uint8_t vol);
uint8_t audio_get_volume(void);
size_t audio_read_mic(int16_t *dst, size_t samples);
void audio_play_reset(void);
bool audio_queue_wav_or_pcm(const uint8_t *data, size_t len);
void audio_play_finish(void);
bool audio_is_playing(void);
float audio_playback_level(void);
uint32_t audio_playback_played_samples(void);
uint32_t audio_playback_queued_samples(void);
uint32_t audio_playback_underruns(void);

#ifdef __cplusplus
}
#endif

#endif
