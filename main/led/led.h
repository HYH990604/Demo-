#ifndef __LED_H__
#define __LED_H__

// On-board status LED (GPIO43, active low).
void led_init(void);
void led_on(void);
void led_off(void);

#endif
