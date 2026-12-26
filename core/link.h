/* Serial frames and the init handshake, shared by application and bootloader */
#ifndef LINK_H
#define LINK_H

#include <stdint.h>

#include "config.h"

/* Largest payload that is kept: a data packet, 4-byte offset + 256 bytes */
#define LINK_RX_MAX 260

extern uint8_t  link_cmd;
extern uint16_t link_len;
/* The one large buffer. config.h can say where it goes, e.g.
 * #define LINK_DATA_MEM __xdata for SDCC's small 8051 model. */
#ifndef LINK_DATA_MEM
#define LINK_DATA_MEM
#endif
extern LINK_DATA_MEM uint8_t link_data[LINK_RX_MAX];

void    link_reset(void);               /* as after power on */
uint8_t link_rx(uint8_t b);             /* 1: link_cmd/len/data hold a frame */
void    link_tick(void);                /* every 1 ms */

void    link_begin(uint8_t cmd, uint16_t len);
void    link_put(uint8_t b);
void    link_end(void);
void    link_send_empty(uint8_t cmd);

/* A boolean datapoint takes DP_SIZE bytes of a 0x07 report */
#define DP_SIZE 5
void    link_put_dp(uint8_t dp, uint8_t value);

/* Answer the frame if it belongs to the init handshake: heartbeat, product
 * information, working mode or Wi-Fi state. */
uint8_t link_handshake(const char *version);

#endif
