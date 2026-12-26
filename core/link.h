/* Serial frames and the init handshake, shared by application and bootloader */
#ifndef LINK_H
#define LINK_H

#include <stdint.h>

/* Largest payload that is kept. An application port can set it to 32; the
 * bootloader needs a whole data packet: 4-byte offset + 256 bytes. */
#ifndef LINK_RX_MAX
#define LINK_RX_MAX 260
#endif

extern uint8_t  link_cmd;
extern uint16_t link_len;
extern uint8_t  link_data[LINK_RX_MAX];

void    link_reset(void);               /* as after power on */
uint8_t link_rx(uint8_t b);             /* 1: link_cmd/len/data hold a frame */
void    link_tick(void);                /* every 1 ms */

void    link_begin(uint8_t cmd, uint16_t len);
void    link_put(uint8_t b);
void    link_end(void);
void    link_send_empty(uint8_t cmd);

/* Answer the frame if it belongs to the init handshake: heartbeat, product
 * information, working mode or Wi-Fi state. */
uint8_t link_handshake(const char *version);

#endif
