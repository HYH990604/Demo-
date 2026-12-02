#ifndef __TOOL_APP_H__
#define __TOOL_APP_H__

#include <stdbool.h>

typedef struct {
    bool handled;     // the text matched a local command
    bool speak;       // the reply should be spoken through TTS
    bool photo;       // the reply asks the UI to take a photo
    char reply[192];  // human readable answer
} tool_result_t;

// Try to handle `text` locally (volume, timer, ...).  When handled is false the
// caller should forward the text to the cloud model.
tool_result_t tool_app_try_handle(const char *text);

#endif
