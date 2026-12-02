#ifndef __DEEPSEEK_OCR_H__
#define __DEEPSEEK_OCR_H__

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

// Recognise the text contained in a JPEG image.
esp_err_t deepseek_ocr_image(const uint8_t *image, size_t image_len,
                             char *text, size_t text_size);

#endif
