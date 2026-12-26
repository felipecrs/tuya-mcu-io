/* Derived from https://github.com/JesseMcL/GL-C-301W_ESPHome (MIT), see LICENSE. */
#include <string.h>

#include "config.h"
#include "hal.h"
#include "link.h"
#include "tuya.h"

/* Longest pause inside a frame. Longer than a slow ESPHome loop pass between
 * two chunks of a frame, shorter than the 300 ms tuya: waits for a reply, so
 * a cut off frame is forgotten before it is sent again. */
#define GAP_MS  200
/* The module sends nothing longer (4-byte offset + 1024 bytes): a bigger
 * length is a corrupted header, so look for the next frame at once. */
#define LEN_MAX 1028

uint8_t  link_cmd;
uint16_t link_len;
LINK_DATA_MEM uint8_t link_data[LINK_RX_MAX];

static uint8_t  state, sum, gap, tx_sum, heartbeat_seen;
static uint16_t idx;

void link_reset(void)
{
    state = 0;
    heartbeat_seen = 0;
}

void link_tick(void)
{
    if (state && ++gap >= GAP_MS)
        state = 0;
}

uint8_t link_rx(uint8_t b)
{
    gap = 0;
    switch (state) {
    case 0:
        if (b == 0x55) {
            sum = b;
            state = 1;
        }
        return 0;
    case 1:
        if (b == 0x55)
            return 0;
        state = b == 0xAA ? 2 : 0;
        break;
    case 2:                                     /* version, ignored */
        state = 3;
        break;
    case 3:
        link_cmd = b;
        state = 4;
        break;
    case 4:
        link_len = (uint16_t)b << 8;
        state = 5;
        break;
    case 5:
        link_len |= b;
        idx = 0;
        state = link_len > LEN_MAX ? 0 : link_len ? 6 : 7;
        break;
    case 6:
        if (idx < LINK_RX_MAX)
            link_data[idx] = b;
        if (++idx == link_len)
            state = 7;
        break;
    default:
        state = 0;
        return b == sum && link_len <= LINK_RX_MAX;
    }
    sum += b;
    return 0;
}

void link_put(uint8_t b)
{
    tx_sum += b;
    hal_tx(b);
}

void link_begin(uint8_t cmd, uint16_t len)
{
    tx_sum = 0;
    link_put(0x55);
    link_put(0xAA);
    link_put(TUYA_MCU_VER);
    link_put(cmd);
    link_put((uint8_t)(len >> 8));
    link_put((uint8_t)len);
}

void link_end(void)
{
    hal_tx(tx_sum);
}

void link_send_empty(uint8_t cmd)
{
    link_begin(cmd, 0);
    link_end();
}

void link_put_dp(uint8_t dp, uint8_t value)
{
    link_put(dp);
    link_put(DPT_BOOL);
    link_put(0);
    link_put(1);
    link_put(value);
}

static void put_str(const char *s)
{
    while (*s)
        link_put((uint8_t)*s++);
}

#define PRODUCT_HEAD "{\"p\":\"" PRODUCT_ID "\",\"v\":\""
#define PRODUCT_TAIL "\",\"m\":0}"

uint8_t link_handshake(const char *version)
{
    switch (link_cmd) {
    case TCMD_HEARTBEAT:
        link_begin(TCMD_HEARTBEAT, 1);
        link_put(heartbeat_seen);               /* 0 once after a reset */
        link_end();
        heartbeat_seen = 1;
        return 1;
    case TCMD_PRODUCT:
        link_begin(TCMD_PRODUCT, (uint16_t)(sizeof(PRODUCT_HEAD PRODUCT_TAIL) - 1 + strlen(version)));
        put_str(PRODUCT_HEAD);
        put_str(version);
        put_str(PRODUCT_TAIL);
        link_end();
        return 1;
    case TCMD_CONF:
        /* Empty: the module reports the network status with 0x03 */
        link_send_empty(TCMD_CONF);
        /* TODO: remove once the oldest supported ESPHome has
         * https://github.com/esphome/esphome/pull/22520 (not in 2026.12.2).
         * Without it tuya: sends the Wi-Fi state only when it changes, so
         * after an MCU restart its init waits forever. This unprompted
         * acknowledgement moves it on. */
        link_send_empty(TCMD_WIFI_STATE);
        return 1;
    case TCMD_WIFI_STATE:
        link_send_empty(TCMD_WIFI_STATE);
        return 1;
    default:
        return 0;
    }
}
