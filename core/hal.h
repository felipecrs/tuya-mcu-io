/* What a chip port provides, besides config.h. The simulator is one port.
 *
 * The core is not reentrant: call app_rx() and app_tick() (boot_rx() and
 * boot_tick()) from one context. A UART interrupt only buffers bytes, and has
 * to go on doing so while hal_tx() blocks. */
#ifndef HAL_H
#define HAL_H

#include <stdint.h>

/* Both images */
void hal_tx(uint8_t b);

/* Application */
void    hal_output_write(uint8_t i, uint8_t on);
uint8_t hal_input_read(uint8_t i);                  /* 1 = active */
/* Restart into the bootloader and hand it `size` for boot_init() */
void    hal_start_update(uint32_t size);

/* Bootloader. Addresses are offsets into the app region; the page at
 * APP_REGION_SIZE holds the validity record. */
uint8_t hal_flash_read(uint32_t addr);
void    hal_flash_erase(uint32_t addr);             /* the page starting here */
/* `data` may be unaligned, and `len` odd for the last packet */
void    hal_flash_write(uint32_t addr, const uint8_t *data, uint16_t len);
/* Let hal_tx() finish first: the last acknowledgement comes right before */
void    hal_jump_app(void);

#endif
