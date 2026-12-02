#ifndef __TIMER_APP_H__
#define __TIMER_APP_H__

#include <stdbool.h>
#include <stdint.h>

void timer_app_init(void);

// Start a countdown.  Returns false when a timer is already running.
bool timer_app_start(uint32_t seconds, const char *label);
void timer_app_cancel(void);
bool timer_app_is_active(void);

#endif
