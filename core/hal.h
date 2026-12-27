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
void    hal_flash_erase(uint32_t addr);             /* the page starting here */

/* Application. A pin is (port << 4) | bit: 0x15 is P1.5. Every pin is high
 * impedance after a reset. */
#define HAL_FLOAT           0       /* input, high impedance */
#define HAL_PULLUP          1       /* input, weak pull-up */
#define HAL_PUSH_PULL       2       /* output, drives both levels */
#define HAL_OPEN_DRAIN      3       /* output, only pulls low */
/* May the pin map claim it? Never the serial, programming or reset pins. */
uint8_t hal_pin_ok(uint8_t pin);
void    hal_pin_mode(uint8_t pin, uint8_t mode);
void    hal_pin_write(uint8_t pin, uint8_t level);  /* what an output mode drives */
uint8_t hal_pin_read(uint8_t pin);                  /* the level on the pin, 0 or 1 */
/* Reset the chip and have boot_init() get `update_size`: 0 is a plain restart.
 * Every reset has to run the bootloader, this one and the watchdog's included,
 * or the starts of a new application on trial go uncounted. */
void    hal_restart(uint32_t update_size);

/* Bootloader */
/* Let hal_tx() finish first: the last acknowledgement comes right before */
void    hal_jump_app(void);

#endif
