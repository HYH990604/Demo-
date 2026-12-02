#ifndef __AUDIO_APP_H__
#define __AUDIO_APP_H__

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void audio_app_init(void);

// Playback volume, 0..100.
void audio_app_set_volume(int volume);
int audio_app_get_volume(void);
void audio_app_save_volume(void);

// Stop any playback in progress (also aborts a running test).
void audio_app_stop(void);
void audio_app_beep(void);

// Microphone capture.  audio_app_record_stop() returns a PSRAM buffer that the
// caller owns and must free().
bool audio_app_record_start(void);
int16_t *audio_app_record_stop(size_t *samples);

// Streaming playback helpers used by the TTS pipeline.
void audio_app_set_tx_rate(uint32_t sample_rate);
bool audio_app_stream_begin(uint32_t sample_rate);
bool audio_app_stream_write(const int16_t *pcm, size_t samples);
void audio_app_stream_end(void);

bool audio_app_play_mono_rate(const int16_t *pcm, size_t samples, uint32_t sample_rate);
bool audio_app_play_mono(const int16_t *pcm, size_t samples);

// Play the built-in test melody.
bool audio_app_start_test(void);

#endif
