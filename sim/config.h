/* Build configuration of the simulated MCU. Every chip port has its own. */
#ifndef CONFIG_H
#define CONFIG_H

#define PRODUCT_ID          "tuya_io_sim"
/* 4 characters: the bootloader rejects images built for another target */
#define IMAGE_MAGIC         "TSIM"

/* Pin map. Output n is datapoint 1 + n - 1, input n is 101 + n - 1 */
#define NUM_OUTPUTS         2
#define NUM_INPUTS          1

/* Failsafes, per output */
#define OUTPUT_MAX_ON_MS    {0, 3000}   /* 0 = no limit */
#define OUTPUT_SAFE_STATE   {0, 0}      /* set when the module goes silent */
/* The module sends a heartbeat every 15 s */
#define SILENCE_TIMEOUT_MS  35000

#define DEBOUNCE_MS         20

/* Flash for the image; the next page holds the validity record */
#define APP_REGION_SIZE     16384
#define FLASH_PAGE_SIZE     1024

#endif
