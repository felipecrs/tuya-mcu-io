/*
 * Tuya serial protocol (MCU side) and the datapoints this firmware exposes.
 * Derived from https://github.com/JesseMcL/GL-C-301W_ESPHome (MIT), see LICENSE.
 *
 * Frame: 55 AA | version | command | length (BE16) | data | sum of all bytes
 */
#ifndef TUYA_H
#define TUYA_H

#define TUYA_MCU_VER        0x03    /* also: the module sends 4-byte offsets */

#define TCMD_HEARTBEAT      0x00
#define TCMD_PRODUCT        0x01
#define TCMD_CONF           0x02
#define TCMD_WIFI_STATE     0x03
#define TCMD_DP_DELIVER     0x06
#define TCMD_DP_REPORT      0x07
#define TCMD_DP_QUERY       0x08
#define TCMD_OTA_START      0x0A
#define TCMD_OTA_DATA       0x0B

#define DPT_RAW             0x00
#define DPT_BOOL            0x01

/* Output n (from 0) is datapoint DP_OUTPUT_FIRST + n, same for inputs */
#define DP_OUTPUT_FIRST     1
#define DP_INPUT_FIRST      101
#define DP_PIN_MAP          200     /* raw, see map.h */

#endif
