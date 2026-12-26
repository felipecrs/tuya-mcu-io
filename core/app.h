/* The application: datapoints for the pins, and the failsafes */
#ifndef APP_H
#define APP_H

#include <stdint.h>

void app_init(const char *version);     /* all outputs off */
void app_rx(uint8_t b);
void app_tick(void);                    /* every 1 ms */

#endif
