#ifndef __VOICE_ASSISTANT_H__
#define __VOICE_ASSISTANT_H__

#include <stdbool.h>

void voice_assistant_init(void);

// Push-to-talk.  begin() starts recording, end() stops it and runs the
// ASR -> AI -> TTS pipeline.
bool voice_assistant_begin(void);
void voice_assistant_end(void);

// Abort recording or an in-flight pipeline.
void voice_assistant_abort(void);
bool voice_assistant_is_recording(void);

// Capture one frame and send it to the vision / OCR model.
bool voice_assistant_vision(void);
bool voice_assistant_ocr(void);

#endif
