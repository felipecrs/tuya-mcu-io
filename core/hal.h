/* What a chip port provides, besides config.h. The simulator is one port.
 *
 * The core is not reentrant: call app_rx() and app_tick() (boot_rx() and
 * boot_tick()) from one context. A UART interrupt only buffers bytes, and has
 * to go on doing so while hal_tx() blocks. */
#ifndef HAL_H
#define HAL_H

#include <stdint.h>

/* Both images. Flash addresses are offsets into the app region; the page at
 * APP_REGION_SIZE holds the validity record, where the application only ever
 * writes its confirmation mark. */
void    hal_tx(uint8_t b);
uint8_t hal_flash_read(uint32_t addr);
/* `data` may be unaligned, and `len` odd for the last packet */
void    hal_flash_write(uint32_t addr, const uint8_t *data, uint16_t len);

/* Application */
void    hal_output_write(uint8_t i, uint8_t on);
uint8_t hal_input_read(uint8_t i);                  /* 1 = active */
/* Reset the chip and have boot_init() get `update_size`: 0 is a plain restart.
 * Every reset has to run the bootloader, this one and the watchdog's included,
 * or the starts of a new application on trial go uncounted. */
void    hal_restart(uint32_t update_size);

/* Bootloader */
void    hal_flash_erase(uint32_t addr);             /* the page starting here */
/* Let hal_tx() finish first: the last acknowledgement comes right before */
void    hal_jump_app(void);

#endif
