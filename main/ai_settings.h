#ifndef __AI_SETTINGS_H__
#define __AI_SETTINGS_H__

#include <stdbool.h>

typedef struct {
    bool web_search;
    bool ocr;
    bool file_input;
} ai_settings_t;

void ai_settings_init(void);
const ai_settings_t *ai_settings_get(void);
void ai_settings_save(void);

void ai_settings_set_web_search(bool enabled);
void ai_settings_set_ocr(bool enabled);
void ai_settings_set_file_input(bool enabled);

#endif
