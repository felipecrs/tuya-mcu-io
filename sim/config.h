/* Build configuration of the simulated MCU. Every chip port has its own. */
#ifndef CONFIG_H
#define CONFIG_H

#define PRODUCT_ID          "tuya_io_sim"
/* 4 characters: the bootloader rejects images built for another target */
#define IMAGE_MAGIC         "TSIM"

#define NUM_OUTPUTS         3       /* what the bootloader reports off */
#define MAP_PINS_MAX        8
#define TRY_MAX_ON_MS       2000
/* The pin map until another is sent: three outputs (the second with 3 s at
 * most, the third on while the module is silent) and an input */
#define DEFAULT_PIN_MAP     { MAP_KEEP, \
    0x00, MAP_OUTPUT, 0, 0, \
    0x01, MAP_OUTPUT, 0, 30, \
    0x02, MAP_OUTPUT | MAP_SAFE_ON, 0, 0, \
    0x10, 0, 0, 0 }
/* The module sends a heartbeat every 15 s */
#define SILENCE_TIMEOUT_MS  35000

#define DEBOUNCE_MS         20

/* A new release is trusted once it still hears the module CONFIRM_AFTER_MS after
 * the datapoint query. It restarts if CONFIRM_TIMEOUT_MS passes first, counted
 * from the start and again from the query, and after a few such starts the
 * bootloader keeps it out. A real device can allow more, say 60000 and 90000. */
#define CONFIRM_TIMEOUT_MS  20000
#define CONFIRM_AFTER_MS    3000

/* Flash for the image; the next page holds the validity record. The region's
 * last page holds the pin map */
#define APP_REGION_SIZE     16384
#define FLASH_PAGE_SIZE     1024

#endif
