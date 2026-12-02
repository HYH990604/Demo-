#ifndef __DEEPSEEK_VISION_H__
#define __DEEPSEEK_VISION_H__

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

// Ask the vision model about a JPEG image.
esp_err_t deepseek_vision_ask(const uint8_t *jpeg, size_t jpeg_len, const char *prompt,
                              char *answer, size_t answer_size);

#endif
