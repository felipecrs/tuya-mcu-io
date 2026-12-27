/* The pin map: which pins are outputs and inputs, and their failsafes. It comes
 * as datapoint DP_PIN_MAP and is kept in its own flash page (docs/pin-map.md).
 * Application only. */
#ifndef MAP_H
#define MAP_H

#include <stdint.h>

#include "config.h"
#include "link.h"

/* First byte of a map: what it is */
#define MAP_CORRUPT     0x00    /* reported: the stored map does not check out */
#define MAP_KEEP        0x01    /* stored in flash, or built in */
/* RAM only; outputs limited to TRY_MAX_ON_MS, and driving only while on. With
 * no pins, at tuya:'s next product query, or when the module goes silent, the
 * stored map is back */
#define MAP_TRY         0x81
#define MAP_REFUSED     0xEE    /* reported: the map just sent was not taken */

/* Then one entry per pin: pin, flags, max on-time (BE16, 0.1 s, 0 = no limit) */
#define ENTRY_SIZE      4
#define MAP_OUTPUT      0x01    /* else an input */
#define MAP_ACTIVE_LOW  0x02
#define MAP_PULL        0x04    /* input: weak pull-up; output: open drain */
#define MAP_SAFE_ON     0x08    /* output: on while the module is silent */

#define MAP_SIZE_MAX    (1 + ENTRY_SIZE * MAP_PINS_MAX)
/* The last page of the app region; images end below it (tools/mkimage.py) */
#define MAP_ADDR        (APP_REGION_SIZE - FLASH_PAGE_SIZE)

#if MAP_SIZE_MAX + 3 > FLASH_PAGE_SIZE || MAP_SIZE_MAX > 254
#error "MAP_PINS_MAX: the map does not fit its flash page"
#endif

uint8_t map_valid(const LINK_DATA_MEM uint8_t *m, uint16_t len);
/* The map to start with; returns its length */
uint8_t map_load(LINK_DATA_MEM uint8_t *m);
void    map_store(const LINK_DATA_MEM uint8_t *m, uint8_t len);

#endif
