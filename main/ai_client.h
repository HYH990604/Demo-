#ifndef __AI_CLIENT_H__
#define __AI_CLIENT_H__

#include <stddef.h>
#include "esp_err.h"

// Streaming callback: invoked for every text delta produced by the model.
typedef void (*ai_stream_cb_t)(const char *text, void *ctx);

// Reset the multi-turn conversation history kept on the device.
void ai_client_clear_history(void);

// Attach / query the file id returned by the upload server so the next
// question can reference an uploaded document or image.
void ai_client_set_file_id(const char *file_id);
const char *ai_client_get_file_id(void);

// Blocking (non streaming) request.  `answer` receives a NUL terminated UTF-8
// string.  Returns ESP_OK on success.
esp_err_t ai_client_ask(const char *question, char *answer, size_t answer_size);

// Streaming request.  `on_text` is called with each delta while the answer is
// also accumulated into `answer`.
esp_err_t ai_client_ask_stream(const char *question, char *answer, size_t answer_size,
                               ai_stream_cb_t on_text, void *ctx);

#endif
