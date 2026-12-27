/* DY-CK400A garage door opener: Nuvoton N76E003AQ20 or MS51XB9AE, one build
 * for both. */
#ifndef CONFIG_H
#define CONFIG_H

#define PRODUCT_ID          "ck400a_io"
#define IMAGE_MAGIC         "CK4A"

/* ---- Pins. NOT VERIFIED on a board: change them here. --------------------
 * Ports 0 and 1 only. Not P0.2, P1.6 (programming), P0.6, P0.7 (UART). */
/* Traced from a photo: P1.5 (pin 6 of the 20-pin QFN) goes to a 4.7 k
 * resistor, probably the relay driver */
#define RELAY_PORT          1
#define RELAY_BIT           5
#define RELAY_ON_LEVEL      1
/* Traced from a photo, not checked with a meter: P1.0 (pin 7 of the
 * N76E003AQ20) runs straight to the sensor connector's square pad */
#define CONTACT_PORT        1
#define CONTACT_BIT         0
#define CONTACT_OPEN_LEVEL  1       /* pin level while the gate is open (DP 101 = 1) */
/* ------------------------------------------------------------------------- */

#define NUM_OUTPUTS         1
#define NUM_INPUTS          1
#define OUTPUT_MAX_ON_MS    {1000}  /* the relay presses the gate's button */
#define OUTPUT_SAFE_STATE   {0}
#define SILENCE_TIMEOUT_MS  35000
#define DEBOUNCE_MS         20
#define CONFIRM_TIMEOUT_MS  90000
#define CONFIRM_AFTER_MS    60000

/* The MS51XB9AE has 12 KB of APROM beside a 4 KB LDROM (the N76E003 14 KB);
 * the last page holds the validity record */
#define APP_REGION_SIZE     0x2F80
#define FLASH_PAGE_SIZE     128
#define LINK_DATA_MEM       __xdata

#endif
