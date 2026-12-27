/* What every N76E003 / MS51XB9AE build shares. The flash layout has to be the
 * same in all of them: an update over the air never changes the bootloader. */
#ifndef CHIP_H
#define CHIP_H

#define SILENCE_TIMEOUT_MS  35000
#define DEBOUNCE_MS         20
#define CONFIRM_TIMEOUT_MS  90000
#define CONFIRM_AFTER_MS    60000
#define MAP_PINS_MAX        12      /* every pin a map may claim (port.c) */
#define TRY_MAX_ON_MS       2000    /* an output of a map on trial */

/* The MS51XB9AE has 12 KB of APROM beside a 4 KB LDROM (the N76E003 14 KB). The
 * region's last page holds the pin map, the page after it the validity record */
#define APP_REGION_SIZE     0x2F80
#define FLASH_PAGE_SIZE     128
#define LINK_DATA_MEM       __xdata

#endif
