/* DY-CK400A garage door opener: Nuvoton N76E003AQ20 or MS51XB9AE, one build
 * for both. */
#ifndef CONFIG_H
#define CONFIG_H

#include "chip.h"

#define PRODUCT_ID          "ck400a_io"
#define IMAGE_MAGIC         "CK4A"

/* ---- Pins, verified on one DY-CK400A (README): change them here. ---------
 * Ports 0 and 1 only. Not P0.2, P1.6 (programming), P0.6, P0.7 (UART).
 * The bootloader holds the relay off with them; the application takes them as
 * its pin map until ESPHome sends another. */
/* P1.5 (pin 6 of the N76E003AQ20) drives the relay through a 4.7 k resistor */
#define RELAY_PORT          1
#define RELAY_BIT           5
#define RELAY_ON_LEVEL      1
/* P1.0 (pin 7) runs straight to the sensor connector's square pad */
#define CONTACT_PORT        1
#define CONTACT_BIT         0
#define CONTACT_OPEN_LEVEL  1       /* pin level while the gate is open (DP 101 = 1) */
/* ------------------------------------------------------------------------- */

#define NUM_OUTPUTS         1       /* what the bootloader reports off */

/* core/map.h: the relay presses the gate's button, so 1 s at most (10 tenths) */
#define DEFAULT_PIN_MAP     { MAP_KEEP, \
    (RELAY_PORT << 4) | RELAY_BIT, MAP_OUTPUT | (RELAY_ON_LEVEL ? 0 : MAP_ACTIVE_LOW), 0, 10, \
    (CONTACT_PORT << 4) | CONTACT_BIT, MAP_PULL | (CONTACT_OPEN_LEVEL ? 0 : MAP_ACTIVE_LOW), 0, 0 }

#endif
