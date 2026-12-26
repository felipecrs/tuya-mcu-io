/*
 * The bootloader: takes an update over serial (0x0A / 0x0B) and runs the
 * application only if its CRC checks out.
 */
#ifndef BOOT_H
#define BOOT_H

#include <stdint.h>

#include "config.h"

/* An image is the application binary followed by this footer (little-endian),
 * written by tools/mkimage.py. */
#define FOOTER_SIZE         32
#define FOOTER_OFS_MAGIC    0       /* char[4], IMAGE_MAGIC of the target */
#define FOOTER_OFS_LEN      4       /* uint32, bytes before the footer */
#define FOOTER_OFS_CRC      8       /* uint16, CRC-16/CCITT-FALSE of them */
#define FOOTER_OFS_VERSION  16      /* char[16], NUL padded */

/* The validity record is a copy of the start of the footer, in its own page
 * after the app region. Only the bootloader (or a programmer) writes it. */
#define RECORD_SIZE         12
#define RECORD_ADDR         APP_REGION_SIZE

uint8_t boot_app_valid(void);
/* update_size: from the application's 0x0A, or 0 after power on or reset,
 * which starts a valid application right away. */
void boot_init(uint32_t update_size);
void boot_rx(uint8_t b);
void boot_tick(void);               /* every 1 ms */

#endif
