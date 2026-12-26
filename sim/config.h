/* Build configuration of the simulated MCU. Every chip port has its own. */
#ifndef CONFIG_H
#define CONFIG_H

#define PRODUCT_ID          "tuya_io_sim"
/* 4 characters: the bootloader rejects images built for another target */
#define IMAGE_MAGIC         "TSIM"

/* Pin map. Output n (from 1) is datapoint n, input n is datapoint 100 + n */
#define NUM_OUTPUTS         3
#define NUM_INPUTS          1

/* Failsafes, per output */
#define OUTPUT_MAX_ON_MS    {0, 3000, 0}    /* 0 = no limit */
#define OUTPUT_SAFE_STATE   {0, 0, 1}       /* set when the module goes silent */
/* The module sends a heartbeat every 15 s */
#define SILENCE_TIMEOUT_MS  35000

#define DEBOUNCE_MS         20

/* A new release restarts if the module has not got through to it within
 * CONFIRM_TIMEOUT_MS, longer than the module's 15 s heartbeat, and after a few
 * such starts the bootloader keeps it out. Once through, it is trusted if it
 * still hears the module CONFIRM_AFTER_MS later. A real device can allow more
 * for both, say a minute. */
#define CONFIRM_TIMEOUT_MS  20000
#define CONFIRM_AFTER_MS    3000

/* Flash for the image; the next page holds the validity record */
#define APP_REGION_SIZE     16384
#define FLASH_PAGE_SIZE     1024

#endif
