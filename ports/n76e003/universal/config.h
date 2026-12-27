/* Any board with an N76E003 or MS51XB9AE: no pin is known until ESPHome sends a
 * map (docs/pin-map.md), and neither image touches one before that. */
#ifndef CONFIG_H
#define CONFIG_H

#include "chip.h"

#define PRODUCT_ID          "n76e003_io"
#define IMAGE_MAGIC         "N76U"
#define NUM_OUTPUTS         MAP_PINS_MAX    /* what the bootloader reports off */

#endif
