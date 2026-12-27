#include "map.h"
#include "hal.h"

/* In flash: length, the map, CRC-16/CCITT-FALSE of both (low byte first). A
 * length of 0xFF is a blank page. */

#ifdef DEFAULT_PIN_MAP
static const uint8_t default_map[] = DEFAULT_PIN_MAP;
#endif

/* As in boot.c, which keeps its own so that its binary does not change */
static uint16_t crc16(uint16_t crc, uint8_t b)
{
    uint8_t x = (uint8_t)(crc >> 8) ^ b;

    x ^= x >> 4;
    return (uint16_t)((crc << 8) ^ ((uint16_t)x << 12) ^ ((uint16_t)x << 5) ^ x);
}

uint8_t map_valid(const LINK_DATA_MEM uint8_t *m, uint16_t len)
{
    uint8_t i, j, flags;

    if (len == 0 || len > MAP_SIZE_MAX || (len - 1) % ENTRY_SIZE)
        return 0;
    if (m[0] != MAP_KEEP && m[0] != MAP_TRY)
        return 0;
    for (i = 1; i < len; i += ENTRY_SIZE) {
        flags = m[i + 1];
        if (!hal_pin_ok(m[i]) || flags > (MAP_OUTPUT | MAP_ACTIVE_LOW | MAP_PULL | MAP_SAFE_ON))
            return 0;
        if (!(flags & MAP_OUTPUT) && ((flags & MAP_SAFE_ON) || m[i + 2] || m[i + 3]))
            return 0;
        for (j = 1; j < i; j += ENTRY_SIZE)
            if (m[j] == m[i])
                return 0;
    }
    return 1;
}

uint8_t map_load(LINK_DATA_MEM uint8_t *m)
{
    uint8_t len = hal_flash_read(MAP_ADDR), i;
    uint16_t crc;

    if (len == 0xFF) {                      /* nothing stored */
#ifdef DEFAULT_PIN_MAP
        for (i = 0; i < sizeof default_map; i++)
            m[i] = default_map[i];
        if (map_valid(m, sizeof default_map))
            return sizeof default_map;
#else
        m[0] = MAP_KEEP;
        return 1;
#endif
    } else if (len <= MAP_SIZE_MAX) {
        crc = crc16(0xFFFF, len);
        for (i = 0; i < len; i++) {
            m[i] = hal_flash_read(MAP_ADDR + 1 + i);
            crc = crc16(crc, m[i]);
        }
        if (hal_flash_read(MAP_ADDR + 1 + len) == (uint8_t)crc &&
            hal_flash_read(MAP_ADDR + 2 + len) == (uint8_t)(crc >> 8) &&
            map_valid(m, len) && m[0] == MAP_KEEP)
            return len;
    }
    m[0] = MAP_CORRUPT;
    return 1;
}

static void put(uint8_t at, uint8_t b)
{
    hal_flash_write(MAP_ADDR + at, &b, 1);
}

void map_store(const LINK_DATA_MEM uint8_t *m, uint8_t len)
{
    uint8_t i, same = hal_flash_read(MAP_ADDR) == len;
    uint16_t crc = crc16(0xFFFF, len);

    for (i = 0; i < len; i++) {
        crc = crc16(crc, m[i]);
        if (hal_flash_read(MAP_ADDR + 1 + i) != m[i])
            same = 0;
    }
    if (same && hal_flash_read(MAP_ADDR + 1 + len) == (uint8_t)crc &&
        hal_flash_read(MAP_ADDR + 2 + len) == (uint8_t)(crc >> 8))
        return;                             /* flash wears out */
    hal_flash_erase(MAP_ADDR);
    /* the length first, the CRC last: a write cut short never checks out */
    put(0, len);
    for (i = 0; i < len; i++)
        put(1 + i, m[i]);
    put(1 + len, (uint8_t)crc);
    put(2 + len, (uint8_t)(crc >> 8));
}
