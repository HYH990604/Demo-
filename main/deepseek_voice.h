#ifndef __DEEPSEEK_VOICE_H__
#define __DEEPSEEK_VOICE_H__

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

// True when an API key is configured.
bool deepseek_voice_configured(void);

// Speech recognition: 16-bit mono PCM -> UTF-8 text.
esp_err_t deepseek_asr(const int16_t *pcm, size_t samples, char *text, size_t text_size);

// Text to speech: streams PCM to the speaker.  Returns ESP_OK when the whole
// clip was played.
esp_err_t deepseek_tts_speak(const char *text);

#endif
