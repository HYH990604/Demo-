#ifndef __AI_APP_H__
#define __AI_APP_H__

#include <stdbool.h>

void ai_app_init(void);

// Queue a question for the background AI task.  Returns false when the queue
// is full or the question could not be copied.
bool ai_app_ask(const char *question);

#endif
