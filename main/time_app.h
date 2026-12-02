#ifndef __TIME_APP_H__
#define __TIME_APP_H__

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void time_app_init(void);

// True once SNTP has delivered the current time.
bool time_app_is_synced(void);

// Block until the clock is synchronised or the timeout expires.
bool time_app_wait_sync(uint32_t timeout_ms);

// Build the "YYYY-MM-DD,星期X" reminder string used in the AI system prompt.
bool time_app_get_reminder(char *buf, size_t size);

#endif
