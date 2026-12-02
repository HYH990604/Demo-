#ifndef __WEATHER_APP_H__
#define __WEATHER_APP_H__

void weather_app_init(void);

// Kick off an asynchronous weather query; the result is delivered through the
// ui_weather_*() callbacks.
void weather_app_request(void);

#endif
