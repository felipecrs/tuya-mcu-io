/*
 * The chip-independent core on a PC, with a fake HAL and a tick per simulated
 * millisecond. Uses sim/config.h.
 * Frame helpers after https://github.com/JesseMcL/GL-C-301W_ESPHome (MIT), see LICENSE.
 */
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "boot.h"
#include "hal.h"
#include "tuya.h"

#define FLASH_SIZE (APP_REGION_SIZE + FLASH_PAGE_SIZE)
#define CHECK(c) \
    do { \
        if (!(c)) { \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
            exit(1); \
        } \
    } while (0)

/* ---- fake HAL -------------------------------------------------------- */
static uint8_t tx[4096];
static size_t txn;
static uint8_t flash[FLASH_SIZE];
static uint8_t gpio[NUM_OUTPUTS], pins[NUM_INPUTS];
static int jumps, restarts;
static long reads;
static uint32_t update_size;
static long power = -1;             /* flash operations left; -1 = no limit */
static jmp_buf power_lost;
static long stuck = -1;             /* a flash address that does not program */

void hal_tx(uint8_t b)
{
    CHECK(txn < sizeof tx);
    tx[txn++] = b;
}

void hal_output_write(uint8_t i, uint8_t on) { gpio[i] = on; }
uint8_t hal_input_read(uint8_t i) { return pins[i]; }
void hal_restart(uint32_t size) { update_size = size; restarts++; }
void hal_jump_app(void) { jumps++; }
uint8_t hal_flash_read(uint32_t a) { CHECK(a < FLASH_SIZE); reads++; return flash[a]; }

void hal_flash_erase(uint32_t a)
{
    CHECK(a % FLASH_PAGE_SIZE == 0 && a < FLASH_SIZE);
    if (power == 0) {
        memset(flash + a, 0xFF, FLASH_PAGE_SIZE / 2);   /* cut mid erase */
        longjmp(power_lost, 1);
    }
    if (power > 0)
        power--;
    memset(flash + a, 0xFF, FLASH_PAGE_SIZE);
}

void hal_flash_write(uint32_t a, const uint8_t *p, uint16_t n)
{
    uint16_t i;

    CHECK(a + n <= FLASH_SIZE);
    for (i = 0; i < n; i++) {
        if (power == 0)
            longjmp(power_lost, 1);
        if (power > 0)
            power--;
        if ((long)(a + i) != stuck)
            flash[a + i] &= p[i];
    }
}

/* ---- frames ---------------------------------------------------------- */
typedef void (*rx_fn)(uint8_t);

/* module -> MCU, as tuya: sends it (version 0) */
static void send(rx_fn rx, uint8_t cmd, const void *data, uint16_t n)
{
    uint8_t head[6] = {0x55, 0xAA, 0x00, cmd, (uint8_t)(n >> 8), (uint8_t)n};
    const uint8_t *p = data;
    uint8_t sum = 0;
    uint16_t i;

    txn = 0;
    for (i = 0; i < 6; i++) {
        sum += head[i];
        rx(head[i]);
    }
    for (i = 0; i < n; i++) {
        sum += p[i];
        rx(p[i]);
    }
    rx(sum);
}

/* The n-th MCU -> module frame since the last send(), checked. NULL if none */
static const uint8_t *frame(int n, uint8_t cmd, uint16_t *len)
{
    size_t pos = 0;

    while (pos + 7 <= txn) {
        uint16_t l = (uint16_t)((tx[pos + 4] << 8) | tx[pos + 5]);
        uint8_t sum = 0;
        size_t i;

        CHECK(tx[pos] == 0x55 && tx[pos + 1] == 0xAA && tx[pos + 2] == TUYA_MCU_VER);
        CHECK(pos + 7 + l <= txn);
        for (i = 0; i < 6u + l; i++)
            sum += tx[pos + i];
        CHECK(sum == tx[pos + 6 + l]);
        if (n-- == 0) {
            if (tx[pos + 3] != cmd)
                return NULL;
            if (len)
                *len = l;
            return tx + pos + 6;
        }
        pos += 7 + l;
    }
    return NULL;
}

/* 1 if frame n is exactly this */
static int is(int n, uint8_t cmd, const void *data, uint16_t len)
{
    uint16_t l = 0;
    const uint8_t *p = frame(n, cmd, &l);

    return p && l == len && !memcmp(p, data, len);
}

/* ---- application ----------------------------------------------------- */
static void app_run(uint32_t ms)
{
    while (ms--)
        app_tick();
}

static void set_dp(uint8_t dp, uint8_t on)
{
    uint8_t p[5] = {dp, DPT_BOOL, 0, 1, on};

    send(app_rx, TCMD_DP_DELIVER, p, sizeof p);
}

static void heartbeat(void)
{
    send(app_rx, TCMD_HEARTBEAT, "", 0);
}

static int dp_report(uint8_t dp, uint8_t on)
{
    uint8_t p[5] = {dp, DPT_BOOL, 0, 1, on};

    return is(0, TCMD_DP_REPORT, p, sizeof p);
}

/* a release that is past its trial */
static void app_reset(void)
{
    memset(pins, 0, sizeof pins);
    memset(flash, 0xFF, sizeof flash);
    flash[CONFIRM_ADDR] = 0;
    update_size = 0;
    restarts = 0;
    app_init("1.0.0");
    txn = 0;
}

static void test_handshake(void)
{
    static const uint8_t all_off[] = {1, 1, 0, 1, 0, 2, 1, 0, 1, 0, 3, 1, 0, 1, 0, 101, 1, 0, 1, 0};
    const char *product = "{\"p\":\"tuya_io_sim\",\"v\":\"1.0.0\",\"m\":0}";

    app_reset();
    heartbeat();
    CHECK(is(0, TCMD_HEARTBEAT, "\x00", 1));
    heartbeat();
    CHECK(is(0, TCMD_HEARTBEAT, "\x01", 1));
    send(app_rx, TCMD_PRODUCT, "", 0);
    CHECK(is(0, TCMD_PRODUCT, product, (uint16_t)strlen(product)));
    send(app_rx, TCMD_CONF, "", 0);
    CHECK(is(0, TCMD_CONF, "", 0) && is(1, TCMD_WIFI_STATE, "", 0));
    send(app_rx, TCMD_WIFI_STATE, "\x04", 1);
    CHECK(is(0, TCMD_WIFI_STATE, "", 0));
    send(app_rx, TCMD_DP_QUERY, "", 0);
    CHECK(is(0, TCMD_DP_REPORT, all_off, sizeof all_off));
}

static void test_outputs_and_inputs(void)
{
    static const uint8_t both_on[] = {1, DPT_BOOL, 0, 1, 1, 2, DPT_BOOL, 0, 1, 1};

    app_reset();
    send(app_rx, TCMD_DP_DELIVER, both_on, sizeof both_on);     /* two in one frame */
    CHECK(gpio[0] == 1 && gpio[1] == 1);
    set_dp(2, 0);
    set_dp(1, 1);
    CHECK(gpio[0] == 1 && dp_report(1, 1));
    set_dp(1, 0);
    CHECK(gpio[0] == 0 && dp_report(1, 0));
    set_dp(NUM_OUTPUTS + 1, 1);             /* unknown: still answered */
    CHECK(frame(0, TCMD_DP_REPORT, NULL));

    txn = 0;
    pins[0] = 1;
    app_run(DEBOUNCE_MS - 1);
    pins[0] = 0;                            /* a glitch: counting starts over */
    app_run(1);
    pins[0] = 1;
    app_run(DEBOUNCE_MS - 1);
    CHECK(txn == 0);
    app_run(1);
    CHECK(dp_report(101, 1));

    pins[0] = 1;                            /* already active at start */
    app_init("1.0.0");
    send(app_rx, TCMD_DP_QUERY, "", 0);
    CHECK(frame(0, TCMD_DP_REPORT, NULL) && frame(0, TCMD_DP_REPORT, NULL)[19] == 1);
}

/* 0x06 records that must change nothing */
static void test_bad_datapoints(void)
{
    static const uint8_t value_type[] = {1, 0x02, 0, 4, 0, 0, 0, 1};
    static const uint8_t two_bytes[] = {1, DPT_BOOL, 0, 2, 1, 1};
    static const uint8_t cut_short[] = {2, DPT_BOOL, 0, 1};
    static const uint8_t huge_len[] = {1, DPT_BOOL, 0xFF, 0xFC, 1};

    app_reset();
    send(app_rx, TCMD_DP_DELIVER, value_type, sizeof value_type);
    CHECK(gpio[0] == 0 && frame(0, TCMD_DP_REPORT, NULL));
    send(app_rx, TCMD_DP_DELIVER, two_bytes, sizeof two_bytes);
    CHECK(gpio[0] == 0 && frame(0, TCMD_DP_REPORT, NULL));
    set_dp(1, 1);                           /* leaves a 1 where the value would be */
    send(app_rx, TCMD_DP_DELIVER, cut_short, sizeof cut_short);
    CHECK(gpio[1] == 0 && frame(0, TCMD_DP_REPORT, NULL));
    send(app_rx, TCMD_DP_DELIVER, huge_len, sizeof huge_len);
    CHECK(frame(0, TCMD_DP_REPORT, NULL));
}

static void test_max_on_time(void)
{
    app_reset();
    set_dp(2, 1);
    app_run(2000);
    set_dp(2, 1);                           /* must not extend it */
    txn = 0;
    app_run(999);
    CHECK(gpio[1] == 1 && txn == 0);
    app_run(1);
    CHECK(gpio[1] == 0 && dp_report(2, 0));
    set_dp(2, 1);                           /* a new period */
    app_run(2999);
    CHECK(gpio[1] == 1);
}

static void test_silent_module(void)
{
    int i;

    app_reset();
    set_dp(1, 1);
    for (i = 0; i < 10; i++) {              /* heartbeats keep it on */
        app_run(15000);
        heartbeat();
    }
    CHECK(gpio[0] == 1);
    txn = 0;
    app_run(SILENCE_TIMEOUT_MS - 1);
    CHECK(gpio[0] == 1 && gpio[2] == 0 && txn == 0);
    app_run(1);
    CHECK(gpio[0] == 0 && dp_report(1, 0));
    CHECK(gpio[2] == 1 && is(2, TCMD_DP_REPORT, "\x03\x01\x00\x01\x01", 5));    /* safe state "on" */
    txn = 0;
    app_run(100000);
    CHECK(txn == 0);                        /* applied once */
    heartbeat();                            /* back: tell it everything */
    CHECK(frame(0, TCMD_HEARTBEAT, NULL) && frame(1, TCMD_DP_REPORT, NULL));
}

static void test_bad_input(void)
{
    static const uint8_t bad_sum[] = {0x55, 0xAA, 0, 0, 0, 0, 0x00};
    static const uint8_t cut_off[] = {0x55, 0xAA, 0, TCMD_DP_DELIVER, 0, 5, 1, 1};
    static const uint8_t bad_len[] = {0x55, 0xAA, 0, 0, 0xFF, 0xFF};
    static const uint8_t big[600] = {1, DPT_BOOL, 0, 1, 1};     /* "output 1 on", then padding */
    size_t i;

    app_reset();
    for (i = 0; i < sizeof bad_sum; i++)
        app_rx(bad_sum[i]);
    CHECK(txn == 0);
    for (i = 0; i < sizeof cut_off; i++)
        app_rx(cut_off[i]);
    app_run(200);
    heartbeat();
    CHECK(frame(0, TCMD_HEARTBEAT, NULL));
    for (i = 0; i < sizeof bad_len; i++)
        app_rx(bad_len[i]);
    heartbeat();
    CHECK(frame(0, TCMD_HEARTBEAT, NULL));
    send(app_rx, TCMD_DP_DELIVER, big, sizeof big);     /* too long to keep */
    CHECK(txn == 0 && gpio[0] == 0);
    heartbeat();
    CHECK(frame(0, TCMD_HEARTBEAT, NULL));

    app_rx(0x55);                           /* a stray 55 before a frame */
    heartbeat();
    CHECK(frame(0, TCMD_HEARTBEAT, NULL));

    txn = 0;                                /* slow, but never a long pause */
    for (i = 0; i < 7; i++) {
        app_rx("\x55\xAA\x00\x00\x00\x00\xFF"[i]);
        app_run(150);
    }
    CHECK(frame(0, TCMD_HEARTBEAT, NULL));
}

static void send_start(rx_fn rx, uint32_t size)
{
    uint8_t p[4] = {(uint8_t)(size >> 24), (uint8_t)(size >> 16), (uint8_t)(size >> 8), (uint8_t)size};

    send(rx, TCMD_OTA_START, p, sizeof p);
}

static void test_app_starts_update(void)
{
    app_reset();
    set_dp(1, 1);
    send_start(app_rx, 0);
    send_start(app_rx, FOOTER_SIZE);
    send_start(app_rx, APP_REGION_SIZE + 1);
    send(app_rx, TCMD_OTA_DATA, "\x00\x00\x13\x88", 4);    /* ignored, but leaves 5000 behind */
    send(app_rx, TCMD_OTA_START, "\x00\x00", 2);             /* too short to hold a size */
    CHECK(restarts == 0 && gpio[0] == 1);
    send_start(app_rx, 5000);
    CHECK(restarts == 1 && update_size == 5000 && gpio[0] == 0);
}

/* A new release restarts until the module gets through. It is trusted once it
 * still hears the module a while after that. */
static void test_app_trial(void)
{
    app_reset();
    flash[CONFIRM_ADDR] = 0xFF;             /* not proven yet */
    app_init("1.0.0");
    app_run(CONFIRM_TIMEOUT_MS - 1);
    heartbeat();                            /* none of these prove both directions */
    send(app_rx, TCMD_PRODUCT, "", 0);
    send(app_rx, TCMD_CONF, "", 0);
    set_dp(1, 1);
    CHECK(restarts == 0 && flash[CONFIRM_ADDR] == 0xFF);
    app_run(1);
    CHECK(restarts == 1 && update_size == 0);

    app_init("1.0.0");
    restarts = 0;
    send(app_rx, TCMD_DP_QUERY, "", 0);
    app_run(CONFIRM_TIMEOUT_MS - 1);
    CHECK(restarts == 0 && flash[CONFIRM_ADDR] == 0xFF);    /* time alone proves nothing */
    app_run(1);
    CHECK(restarts == 1);                   /* deaf after the query */

    app_init("1.0.0");
    restarts = 0;
    app_run(CONFIRM_AFTER_MS);
    send(app_rx, TCMD_DP_QUERY, "", 0);     /* the wait starts here, not at the start */
    app_run(CONFIRM_AFTER_MS - 1);
    heartbeat();                            /* too soon */
    CHECK(flash[CONFIRM_ADDR] == 0xFF);
    send(app_rx, TCMD_DP_QUERY, "", 0);     /* asking again doesn't start over */
    app_run(1);
    heartbeat();
    CHECK(flash[CONFIRM_ADDR] == 0);
    flash[CONFIRM_ADDR] = 0xFF;             /* written once, never again */
    heartbeat();
    CHECK(flash[CONFIRM_ADDR] == 0xFF);
    flash[CONFIRM_ADDR] = 0;
    app_init("1.0.0");                      /* remembered across a restart */
    app_run(3 * CONFIRM_TIMEOUT_MS);
    CHECK(restarts == 0);
}

/* ---- bootloader ------------------------------------------------------ */
typedef struct {
    uint8_t data[8192];
    uint32_t len;
} image_t;

static image_t old_img, new_img;

/* bit by bit, to check the bootloader's byte-wise version against */
static uint16_t crc16(const uint8_t *p, uint32_t n)
{
    uint16_t crc = 0xFFFF;
    int i;

    while (n--) {
        crc ^= (uint16_t)(*p++ << 8);
        for (i = 0; i < 8; i++)
            crc = (uint16_t)(crc & 0x8000 ? (crc << 1) ^ 0x1021 : crc << 1);
    }
    return crc;
}

static void make_image(image_t *img, uint32_t code, uint32_t seed)
{
    uint8_t *f = img->data + code;
    uint16_t crc;
    uint32_t i;

    for (i = 0; i < code; i++)
        img->data[i] = (uint8_t)((i * 31 + seed) ^ (i >> 7));
    crc = crc16(img->data, code);
    memset(f, 0, FOOTER_SIZE);
    memcpy(f + FOOTER_OFS_MAGIC, IMAGE_MAGIC, 4);
    for (i = 0; i < 4; i++)
        f[FOOTER_OFS_LEN + i] = (uint8_t)(code >> (8 * i));
    f[FOOTER_OFS_CRC] = (uint8_t)crc;
    f[FOOTER_OFS_CRC + 1] = (uint8_t)(crc >> 8);
    img->len = code + FOOTER_SIZE;
}

static void install(const image_t *img)
{
    memset(flash, 0xFF, sizeof flash);
    memcpy(flash, img->data, img->len);
    memcpy(flash + RECORD_ADDR, img->data + img->len - FOOTER_SIZE, RECORD_SIZE);
}

static int flash_holds(const image_t *img)
{
    return !memcmp(flash, img->data, img->len);
}

static void boot_run(uint32_t ms)
{
    while (ms--)
        boot_tick();
}

/* the report a bootloader sends: every output off */
static int outputs_off(int n)
{
    static const uint8_t off[] = {1, 1, 0, 1, 0, 2, 1, 0, 1, 0, 3, 1, 0, 1, 0};

    return is(n, TCMD_DP_REPORT, off, sizeof off);
}

/* 0x0B; returns 1 if acknowledged */
static int packet(const image_t *img, uint32_t off, uint32_t n)
{
    static uint8_t p[4 + 256];

    p[0] = (uint8_t)(off >> 24);
    p[1] = (uint8_t)(off >> 16);
    p[2] = (uint8_t)(off >> 8);
    p[3] = (uint8_t)off;
    memcpy(p + 4, img->data + off, n);
    send(boot_rx, TCMD_OTA_DATA, p, (uint16_t)(4 + n));
    return is(0, TCMD_OTA_DATA, "", 0);
}

static void packets(const image_t *img, uint32_t from, uint32_t to)
{
    uint32_t off;

    for (off = from; off < to; off += 256)
        CHECK(packet(img, off, to - off < 256 ? to - off : 256));
}

/* A whole update as the module sends it. 1 if the end was acknowledged */
static int transfer(const image_t *img)
{
    send_start(boot_rx, img->len);
    CHECK(is(0, TCMD_OTA_START, "\x00", 1));
    packets(img, 0, img->len);
    return packet(img, img->len, 0);
}

static void test_boot_power_on(void)
{
    const char *product = "{\"p\":\"tuya_io_sim\",\"v\":\"0.0.0\",\"m\":0}";

    install(&old_img);
    jumps = 0;
    boot_init(0);
    CHECK(jumps == 1);

    memset(flash, 0xFF, sizeof flash);
    jumps = 0;
    boot_init(0);
    send(boot_rx, TCMD_HEARTBEAT, "", 0);
    CHECK(is(0, TCMD_HEARTBEAT, "\x00", 1) && outputs_off(1));
    send(boot_rx, TCMD_PRODUCT, "", 0);
    CHECK(is(0, TCMD_PRODUCT, product, (uint16_t)strlen(product)));
    send(boot_rx, TCMD_DP_QUERY, "", 0);
    CHECK(outputs_off(0));
    send(boot_rx, TCMD_DP_DELIVER, "\x01\x01\x00\x01\x01", 5);
    CHECK(outputs_off(0));
    boot_run(100000);
    CHECK(jumps == 0);
}

static void test_boot_update(void)
{
    install(&old_img);
    jumps = 0;
    txn = 0;
    boot_init(new_img.len);                 /* handed over by the app */
    CHECK(is(0, TCMD_OTA_START, "\x00", 1) && boot_app_valid());
    CHECK(packet(&new_img, 0, 256) && !boot_app_valid());
    send(boot_rx, TCMD_OTA_DATA, "\x00\x00", 2);      /* too short to hold an offset */
    CHECK(txn == 0);
    CHECK(packet(&new_img, 0, 256));        /* sent again: acknowledged */
    CHECK(!packet(&new_img, 512, 256));     /* a gap: ignored */
    CHECK(!packet(&new_img, new_img.len, 0));   /* too early to end */
    packets(&new_img, 256, new_img.len);
    CHECK(!packet(&new_img, 0, 0));         /* no data, but not at the end */
    CHECK(!boot_app_valid() && jumps == 0); /* only the end frame marks it */
    CHECK(packet(&new_img, new_img.len, 0));
    CHECK(jumps == 1 && boot_app_valid() && flash_holds(&new_img));
}

static void test_boot_rejects(void)
{
    static image_t bad;
    int i;

    for (i = 0; i < 3; i++) {
        bad = new_img;
        if (i == 0)
            bad.data[100] ^= 1;                                     /* CRC */
        else if (i == 1)
            bad.data[bad.len - FOOTER_SIZE + FOOTER_OFS_MAGIC] = 'X';   /* target */
        else {
            /* a footer that is right for a shorter image than was sent */
            uint8_t *f = bad.data + bad.len - FOOTER_SIZE;
            uint32_t len = bad.len - FOOTER_SIZE - 4;
            uint16_t crc = crc16(bad.data, len);

            f[FOOTER_OFS_LEN] = (uint8_t)len;
            f[FOOTER_OFS_LEN + 1] = (uint8_t)(len >> 8);
            f[FOOTER_OFS_CRC] = (uint8_t)crc;
            f[FOOTER_OFS_CRC + 1] = (uint8_t)(crc >> 8);
        }
        install(&old_img);
        jumps = 0;
        boot_init(0);
        jumps = 0;
        CHECK(!transfer(&bad) && jumps == 0 && !boot_app_valid());
        boot_init(0);
        CHECK(jumps == 0);                  /* stays in the bootloader */
        CHECK(transfer(&new_img) && jumps == 1 && boot_app_valid());
    }
}

static void test_boot_wait_timeout(void)
{
    install(&old_img);
    jumps = 0;
    boot_init(new_img.len);
    boot_run(10000);
    send(boot_rx, TCMD_HEARTBEAT, "", 0);   /* must not postpone it */
    boot_run(4999);
    CHECK(jumps == 0);
    boot_run(1);
    CHECK(jumps == 1 && boot_app_valid() && flash_holds(&old_img));

    jumps = 0;
    boot_init(new_img.len);
    boot_run(10000);
    send_start(boot_rx, new_img.len);       /* asked again: wait again */
    boot_run(14999);
    CHECK(jumps == 0);

    boot_init(APP_REGION_SIZE + 1);         /* a size it refuses: back to the app */
    boot_run(15000);
    CHECK(jumps == 1);
}

static void test_boot_bad_requests(void)
{
    int i;

    memset(flash, 0xFF, sizeof flash);
    boot_init(0);
    CHECK(!packet(&new_img, 0, 256));       /* no 0x0A yet */
    send_start(boot_rx, FOOTER_SIZE);
    CHECK(txn == 0);
    send_start(boot_rx, APP_REGION_SIZE + 1);
    CHECK(txn == 0);
    send_start(boot_rx, 200);
    CHECK(!packet(&new_img, 0, 256));       /* more than announced */
    for (i = 0; i < FLASH_SIZE; i++)
        CHECK(flash[i] == 0xFF);
    jumps = 0;
    boot_run(20000);                        /* no data: nothing to go back to */
    CHECK(jumps == 0);
}

/* A record with an impossible length must not be followed */
static void test_boot_bad_record(void)
{
    install(&old_img);
    flash[RECORD_ADDR + FOOTER_OFS_LEN + 3] = 0xFF;
    CHECK(!boot_app_valid());
    memset(flash + RECORD_ADDR + FOOTER_OFS_LEN, 0, 4);
    memset(flash + RECORD_ADDR + FOOTER_OFS_CRC, 0xFF, 2);      /* CRC of nothing */
    CHECK(!boot_app_valid());
}

/* Flash that does not take a byte: in the image, then in the record */
static void test_boot_flash_fault(void)
{
    install(&old_img);
    jumps = 0;
    boot_init(new_img.len);
    stuck = 10;
    CHECK(!packet(&new_img, 0, 256));
    stuck = -1;
    CHECK(!packet(&new_img, 0, 256));       /* only a new 0x0A helps */

    send_start(boot_rx, new_img.len);
    packets(&new_img, 0, new_img.len);
    stuck = RECORD_ADDR;
    CHECK(!packet(&new_img, new_img.len, 0) && jumps == 0);
    stuck = -1;
    CHECK(transfer(&new_img) && jumps == 1 && boot_app_valid());
}

/* Packets that straddle a flash page, as on chips with pages under 256 bytes */
static void test_boot_uneven_packets(void)
{
    uint32_t off, n;

    install(&old_img);
    boot_init(new_img.len);
    for (off = 0; off < new_img.len; off += n) {
        n = new_img.len - off < 200 ? new_img.len - off : 200;
        CHECK(packet(&new_img, off, n));
    }
    CHECK(packet(&new_img, new_img.len, 0) && flash_holds(&new_img));
}

/* 1 if power on starts the application */
static int starts(void)
{
    jumps = 0;
    boot_init(0);
    return jumps;
}

static void test_boot_trial(void)
{
    const char *product = "{\"p\":\"tuya_io_sim\",\"v\":\"0.0.0\",\"m\":0}";
    int i;

    install(&old_img);                      /* programmed, never proven */
    for (i = 0; i < BOOT_TRIES; i++)
        CHECK(starts());
    CHECK(!starts() && !starts());          /* kept out, power cycle after power cycle */
    reads = 0;
    boot_run(100000);                       /* and no checking it over again */
    CHECK(reads == 0);
    send(boot_rx, TCMD_PRODUCT, "", 0);
    CHECK(is(0, TCMD_PRODUCT, product, (uint16_t)strlen(product)));
    send_start(boot_rx, new_img.len);
    boot_run(20000);                        /* no data: the timeout must not revive it */
    CHECK(jumps == 0);

    CHECK(transfer(&new_img) && jumps == 1);    /* a new release, a new trial */
    for (i = 1; i < BOOT_TRIES; i++)
        CHECK(starts());
    CHECK(!starts());

    install(&old_img);
    flash[CONFIRM_ADDR] = 0;                /* as the application writes it */
    for (i = 0; i < 3 * BOOT_TRIES; i++)
        CHECK(starts());
    CHECK(flash[TRY_ADDR] == 0xFF);         /* no flash writes once proven */
    CHECK(transfer(&new_img) && flash[CONFIRM_ADDR] == 0xFF);
}

/* Lose power at every single flash operation of an update */
static void test_boot_power_cut(void)
{
    volatile long cut, rescued = 0;
    volatile int done = 0;

    for (cut = 0; !done; cut++) {
        install(&old_img);
        jumps = 0;
        boot_init(new_img.len);
        power = cut;
        if (!setjmp(power_lost)) {
            CHECK(transfer(&new_img));
            done = 1;                       /* the budget outlasted it */
        }
        power = -1;
        jumps = 0;
        boot_init(0);
        if (jumps) {                        /* only ever a whole image */
            CHECK(flash_holds(&old_img) || flash_holds(&new_img));
        } else {
            CHECK(!boot_app_valid());
            CHECK(transfer(&new_img) && jumps == 1 && flash_holds(&new_img));
            rescued++;
        }
    }
    printf("power cut at %ld points: bootloader kept and retry ok %ld\n", cut, rescued);
    CHECK(rescued > (long)new_img.len);
}

int main(void)
{
    make_image(&old_img, 2500, 1);
    make_image(&new_img, 3001, 2);
    test_handshake();
    test_outputs_and_inputs();
    test_bad_datapoints();
    test_max_on_time();
    test_silent_module();
    test_bad_input();
    test_app_starts_update();
    test_app_trial();
    test_boot_power_on();
    test_boot_update();
    test_boot_rejects();
    test_boot_wait_timeout();
    test_boot_bad_requests();
    test_boot_bad_record();
    test_boot_flash_fault();
    test_boot_uneven_packets();
    test_boot_trial();
    test_boot_power_cut();
    printf("core tests passed\n");
    return 0;
}
