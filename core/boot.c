/* Derived from https://github.com/JesseMcL/GL-C-301W_ESPHome (MIT), see LICENSE. */
#include "boot.h"
#include "hal.h"
#include "link.h"
#include "tuya.h"

#define PACKET_SIZE_CODE    0x00    /* 0x0A reply: 256-byte data packets */
#define WAIT_TIMEOUT_MS     15000   /* the app asked for an update, none came */

#if APP_REGION_SIZE % FLASH_PAGE_SIZE
#error "APP_REGION_SIZE must end on a page: the record page starts there"
#endif

enum {
    ST_RESCUE,      /* no valid app, or a failed update: only a 0x0A helps */
    ST_WAIT,        /* asked to update, app still whole */
    ST_READY,       /* 0x0A accepted */
    ST_RECV         /* writing: the app is invalid from here on */
};

static uint8_t  state;
static uint32_t image_size, expected;
static uint16_t idle_ms;

/* ---- image ----------------------------------------------------------- */
static uint16_t crc16(uint16_t crc, uint8_t b)
{
    /* CRC-16/CCITT-FALSE, table-less and byte-wise: small on 8-bit chips */
    uint8_t x = (uint8_t)(crc >> 8) ^ b;

    x ^= x >> 4;
    return (uint16_t)((crc << 8) ^ ((uint16_t)x << 12) ^ ((uint16_t)x << 5) ^ x);
}

static uint32_t flash32(uint32_t a)
{
    return (uint32_t)hal_flash_read(a) | ((uint32_t)hal_flash_read(a + 1) << 8) |
           ((uint32_t)hal_flash_read(a + 2) << 16) | ((uint32_t)hal_flash_read(a + 3) << 24);
}

/* Footer or record at `a`: built for this target, and the CRC matches the
 * code at the start of the app region */
static uint8_t image_ok(uint32_t a)
{
    uint32_t len, i;
    uint16_t crc = 0xFFFF;

    for (i = 0; i < 4; i++)
        if (hal_flash_read(a + FOOTER_OFS_MAGIC + i) != (uint8_t)IMAGE_MAGIC[i])
            return 0;
    len = flash32(a + FOOTER_OFS_LEN);
    if (len == 0 || len > APP_REGION_SIZE - FOOTER_SIZE)
        return 0;
    for (i = 0; i < len; i++)
        crc = crc16(crc, hal_flash_read(i));
    return crc == (hal_flash_read(a + FOOTER_OFS_CRC) |
                   ((uint16_t)hal_flash_read(a + FOOTER_OFS_CRC + 1) << 8));
}

uint8_t boot_app_valid(void)
{
    return image_ok(RECORD_ADDR);
}

/* Start the application, unless its trial is used up */
static void launch(void)
{
    static const uint8_t mark[MARK_SIZE];           /* zeros */
    uint8_t i = 0;

    if (hal_flash_read(CONFIRM_ADDR) == 0xFF) {     /* still on trial */
        while (i < BOOT_TRIES && hal_flash_read(TRY_ADDR + i * MARK_SIZE) != 0xFF)
            i++;
        if (i == BOOT_TRIES) {
            state = ST_RESCUE;                      /* stay in the bootloader */
            return;
        }
        hal_flash_write(TRY_ADDR + i * MARK_SIZE, mark, MARK_SIZE);
    }
    hal_jump_app();
}

/* ---- update ---------------------------------------------------------- */
static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void start(uint32_t size)
{
    if (size <= FOOTER_SIZE || size > APP_REGION_SIZE)
        return;                             /* no reply: the module gives up */
    image_size = size;
    expected = 0;
    idle_ms = 0;
    state = ST_READY;
    link_begin(TCMD_OTA_START, 1);
    link_put(PACKET_SIZE_CODE);
    link_end();
}

static void finish(void)
{
    uint32_t footer = image_size - FOOTER_SIZE;
    uint8_t record[RECORD_SIZE], i;

    /* the length check ties the footer to the end of what was sent */
    if (flash32(footer + FOOTER_OFS_LEN) != footer || !image_ok(footer)) {
        state = ST_RESCUE;
        return;
    }
    for (i = 0; i < RECORD_SIZE; i++)
        record[i] = hal_flash_read(footer + i);
    hal_flash_write(RECORD_ADDR, record, RECORD_SIZE);  /* erased by the first packet */
    if (!boot_app_valid()) {
        state = ST_RESCUE;
        return;
    }
    link_send_empty(TCMD_OTA_DATA);
    launch();               /* on trial: erasing the page cleared the marks */
}

static void data(void)
{
    const uint8_t *p = link_data + 4;
    uint32_t off, page;
    uint16_t n, i;

    if (link_len < 4 || (state != ST_READY && state != ST_RECV))
        return;
    off = be32(link_data);
    n = link_len - 4;

    if (n == 0) {                           /* end: offset = image size */
        if (off == image_size && expected == image_size)
            finish();
        return;
    }
    if (off < expected) {                   /* sent again: already written */
        link_send_empty(TCMD_OTA_DATA);
        return;
    }
    if (off != expected || n > image_size - off)
        return;

    if (state != ST_RECV) {
        hal_flash_erase(RECORD_ADDR);       /* before touching the app */
        state = ST_RECV;
    }
    /* erase every page that starts inside this packet */
    for (page = (off + FLASH_PAGE_SIZE - 1) / FLASH_PAGE_SIZE * FLASH_PAGE_SIZE;
         page < off + n; page += FLASH_PAGE_SIZE)
        hal_flash_erase(page);
    hal_flash_write(off, p, n);
    for (i = 0; i < n; i++) {
        if (hal_flash_read(off + i) != p[i]) {
            state = ST_RESCUE;
            return;
        }
    }
    expected += n;
    link_send_empty(TCMD_OTA_DATA);
}

/* The outputs are off while the bootloader runs. Say so, or the module keeps
 * showing what they were. */
static void report_outputs_off(void)
{
    uint8_t i;

    link_begin(TCMD_DP_REPORT, DP_SIZE * NUM_OUTPUTS);
    for (i = 0; i < NUM_OUTPUTS; i++)
        link_put_dp(DP_OUTPUT_FIRST + i, 0);
    link_end();
}

static void handle_frame(void)
{
    /* version 0.0.0 makes the update entity offer an install */
    if (link_handshake("0.0.0")) {
        /* after a failed update tuya: may never ask for the datapoints */
        if (link_cmd == TCMD_HEARTBEAT)
            report_outputs_off();
        return;
    }
    switch (link_cmd) {
    case TCMD_DP_DELIVER:
    case TCMD_DP_QUERY:
        report_outputs_off();
        break;
    case TCMD_OTA_START:
        if (link_len >= 4)
            start(be32(link_data));
        break;
    case TCMD_OTA_DATA:
        data();
        break;
    default:
        break;
    }
}

/* ---- entry points ---------------------------------------------------- */
void boot_init(uint32_t update_size)
{
    link_reset();
    idle_ms = 0;
    state = boot_app_valid() ? ST_WAIT : ST_RESCUE;
    if (update_size)
        start(update_size);
    else if (state == ST_WAIT)
        launch();
}

void boot_rx(uint8_t b)
{
    if (link_rx(b))
        handle_frame();
}

void boot_tick(void)
{
    link_tick();
    /* asked to update but nothing came: back to the app, if it is whole.
     * Heartbeats don't count, the module keeps sending them. */
    if ((state == ST_WAIT || state == ST_READY) && ++idle_ms == WAIT_TIMEOUT_MS && boot_app_valid())
        launch();
}
