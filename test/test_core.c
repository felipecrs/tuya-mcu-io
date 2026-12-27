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
#include "map.h"
#include "tuya.h"

#define FLASH_SIZE (APP_REGION_SIZE + FLASH_PAGE_SIZE)
#define PIN_COUNT  0x18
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
static uint8_t pin_mode[PIN_COUNT], latch[PIN_COUNT];
static uint8_t drove[PIN_COUNT];        /* set to a driving mode, however briefly */
static int outside[PIN_COUNT];          /* the level held from outside, or -1 */
static int jumps, restarts;
static long reads;
static size_t sent_before_erase;
static uint32_t update_size;
static long power = -1;             /* flash operations left; -1 = no limit */
static jmp_buf power_lost;
static long stuck = -1;             /* a flash address that does not program */

void hal_tx(uint8_t b)
{
    CHECK(txn < sizeof tx);
    tx[txn++] = b;
}

uint8_t hal_pin_ok(uint8_t p) { return p < PIN_COUNT && !(p & 0x08) && p != 0x06 && p != 0x07; }
void hal_pin_mode(uint8_t p, uint8_t m)
{
    CHECK(hal_pin_ok(p));
    pin_mode[p] = m;
    if (m == HAL_PUSH_PULL || m == HAL_OPEN_DRAIN)
        drove[p] = 1;
    if (m == HAL_PULLUP)
        latch[p] = 1;
}
void hal_pin_write(uint8_t p, uint8_t level) { CHECK(hal_pin_ok(p)); latch[p] = level; }
uint8_t hal_pin_read(uint8_t p)
{
    if (outside[p] >= 0)
        return (uint8_t)outside[p];
    return pin_mode[p] != HAL_FLOAT && latch[p];
}
/* What the MCU drives: 1 high, 0 low, -1 nothing */
static int drives(uint8_t p)
{
    if (pin_mode[p] == HAL_PUSH_PULL)
        return latch[p];
    return pin_mode[p] == HAL_OPEN_DRAIN && !latch[p] ? 0 : -1;
}
/* As a reset leaves the pins */
static void pins_reset(void)
{
    int p;

    for (p = 0; p < PIN_COUNT; p++) {
        pin_mode[p] = HAL_FLOAT;
        latch[p] = 1;
        outside[p] = -1;
    }
}
void hal_restart(uint32_t size) { update_size = size; restarts++; }
void hal_jump_app(void) { jumps++; }
uint8_t hal_flash_read(uint32_t a) { CHECK(a < FLASH_SIZE); reads++; return flash[a]; }

void hal_flash_erase(uint32_t a)
{
    CHECK(a % FLASH_PAGE_SIZE == 0 && a < FLASH_SIZE);
    sent_before_erase = txn;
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
    pins_reset();
    memset(flash, 0xFF, sizeof flash);
    flash[CONFIRM_ADDR] = 0;
    update_size = 0;
    restarts = 0;
    app_init("1.0.0");
    txn = 0;
}

/* The default map of sim/config.h, as reported */
static const uint8_t default_map[] = {200, DPT_RAW, 0, 17, MAP_KEEP,
    0x00, MAP_OUTPUT, 0, 0,  0x01, MAP_OUTPUT, 0, 30,
    0x02, MAP_OUTPUT | MAP_SAFE_ON, 0, 0,  0x10, 0, 0, 0};

/* The level of output n (from 0) of the default map */
#define GPIO(n)     (drives(n) == 1)
#define CONTACT     outside[0x10]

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
    CHECK(is(1, TCMD_DP_REPORT, default_map, sizeof default_map));
}

static void test_outputs_and_inputs(void)
{
    static const uint8_t both_on[] = {1, DPT_BOOL, 0, 1, 1, 2, DPT_BOOL, 0, 1, 1};

    app_reset();
    send(app_rx, TCMD_DP_DELIVER, both_on, sizeof both_on);     /* two in one frame */
    CHECK(GPIO(0) == 1 && GPIO(1) == 1);
    set_dp(2, 0);
    set_dp(1, 1);
    CHECK(GPIO(0) == 1 && dp_report(1, 1));
    set_dp(1, 0);
    CHECK(GPIO(0) == 0 && dp_report(1, 0));
    set_dp(4, 1);                           /* unknown: still answered */
    CHECK(frame(0, TCMD_DP_REPORT, NULL));

    txn = 0;
    CONTACT = 1;
    app_run(DEBOUNCE_MS - 1);
    CONTACT = 0;                            /* a glitch: counting starts over */
    app_run(1);
    CONTACT = 1;
    app_run(DEBOUNCE_MS - 1);
    CHECK(txn == 0);
    app_run(1);
    CHECK(dp_report(101, 1));

    CONTACT = 1;                            /* already active at start */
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
    CHECK(GPIO(0) == 0 && frame(0, TCMD_DP_REPORT, NULL));
    send(app_rx, TCMD_DP_DELIVER, two_bytes, sizeof two_bytes);
    CHECK(GPIO(0) == 0 && frame(0, TCMD_DP_REPORT, NULL));
    set_dp(1, 1);                           /* leaves a 1 where the value would be */
    send(app_rx, TCMD_DP_DELIVER, cut_short, sizeof cut_short);
    CHECK(GPIO(1) == 0 && frame(0, TCMD_DP_REPORT, NULL));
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
    CHECK(GPIO(1) == 1 && txn == 0);
    app_run(1);
    CHECK(GPIO(1) == 0 && dp_report(2, 0));
    set_dp(2, 1);                           /* a new period */
    app_run(2999);
    CHECK(GPIO(1) == 1);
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
    CHECK(GPIO(0) == 1);
    txn = 0;
    app_run(SILENCE_TIMEOUT_MS - 1);
    CHECK(GPIO(0) == 1 && GPIO(2) == 0 && txn == 0);
    app_run(1);
    CHECK(GPIO(0) == 0 && dp_report(1, 0));
    CHECK(GPIO(2) == 1 && is(2, TCMD_DP_REPORT, "\x03\x01\x00\x01\x01", 5));    /* safe state "on" */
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
    CHECK(txn == 0 && GPIO(0) == 0);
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
    CHECK(restarts == 0 && GPIO(0) == 1);
    send_start(app_rx, 5000);
    CHECK(restarts == 1 && update_size == 5000 && GPIO(0) == 0);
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
    uint8_t data[APP_REGION_SIZE];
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

/* ---- the pin map ------------------------------------------------------ */
static const uint8_t two_pins[] = {MAP_KEEP,
    0x13, MAP_OUTPUT | MAP_ACTIVE_LOW | MAP_PULL, 0, 0,     /* open drain, on = low */
    0x11, MAP_PULL, 0, 0};

static void send_map(const uint8_t *m, uint8_t n)
{
    uint8_t p[4 + 255] = {DP_PIN_MAP, DPT_RAW, 0, n};

    memcpy(p + 4, m, n);
    send(app_rx, TCMD_DP_DELIVER, p, (uint16_t)(4 + n));
}

/* 1 if one of the reports since send() carries this map */
static int reported_map(const uint8_t *m, uint8_t n)
{
    const uint8_t *p;
    uint16_t len;
    int i;

    for (i = 0; (p = frame(i, TCMD_DP_REPORT, &len)); i++)
        if (len == 4 + n && p[0] == DP_PIN_MAP && p[1] == DPT_RAW && !memcmp(p + 4, m, n))
            return 1;
    return 0;
}

/* The MCU starting over with the flash it has */
static void power_cycle(void)
{
    pins_reset();
    app_init("1.0.0");
    txn = 0;
}

static int all_released(void)
{
    uint8_t p;

    for (p = 0; p < PIN_COUNT; p++)
        if (pin_mode[p] != HAL_FLOAT)
            return 0;
    return 1;
}

/* The map page as map.c should leave it */
static void write_record(const uint8_t *m, uint8_t n)
{
    uint8_t *page = flash + MAP_ADDR;
    uint16_t crc;

    memset(page, 0xFF, FLASH_PAGE_SIZE);
    page[0] = n;
    memcpy(page + 1, m, n);
    crc = crc16(page, n + 1u);
    page[1 + n] = (uint8_t)crc;
    page[2 + n] = (uint8_t)(crc >> 8);
}

#define MAP_BYTES(...)  (const uint8_t[]){__VA_ARGS__}, sizeof (const uint8_t[]){__VA_ARGS__}
#define VALID(...)      map_valid(MAP_BYTES(__VA_ARGS__))

static void test_map_validation(void)
{
    static const uint8_t pin[] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x10, 0x11, 0x12};
    uint8_t m[1 + 4 * sizeof pin] = {MAP_KEEP};
    size_t i;

    CHECK(VALID(MAP_KEEP));                             /* no pins */
    CHECK(VALID(MAP_TRY, 0x10, MAP_PULL, 0, 0));
    CHECK(!map_valid(two_pins, 0));
    CHECK(!VALID(MAP_CORRUPT));                         /* only the MCU says these */
    CHECK(!VALID(MAP_REFUSED));
    CHECK(!VALID(MAP_KEEP, 0x00, MAP_OUTPUT, 0));       /* cut short */
    CHECK(!VALID(MAP_KEEP, 0x06, MAP_OUTPUT, 0, 0));    /* the UART */
    CHECK(!VALID(MAP_KEEP, 0x07, 0, 0, 0));
    CHECK(!VALID(MAP_KEEP, 0x08, MAP_OUTPUT, 0, 0));    /* no such pin */
    CHECK(!VALID(MAP_KEEP, 0x25, 0, 0, 0));
    CHECK(!VALID(MAP_KEEP, 0x00, MAP_OUTPUT, 0, 0, 0x00, 0, 0, 0));     /* twice */
    CHECK(!VALID(MAP_KEEP, 0x00, 0x11, 0, 0));          /* unknown flag */
    CHECK(!VALID(MAP_KEEP, 0x00, MAP_SAFE_ON, 0, 0));   /* input with a safe state */
    CHECK(!VALID(MAP_KEEP, 0x00, 0, 0, 1));             /* input with an on-time */

    for (i = 0; i < sizeof pin; i++)
        m[1 + 4 * i] = pin[i];
    CHECK(map_valid(m, 1 + 4 * MAP_PINS_MAX));
    CHECK(!map_valid(m, sizeof m));                     /* one pin too many */
}

static void test_map_set(void)
{
    static const uint8_t old_off[] = {1, DPT_BOOL, 0, 1, 0, 2, DPT_BOOL, 0, 1, 0, 3, DPT_BOOL, 0, 1, 0};

    app_reset();
    set_dp(1, 1);
    send_map(two_pins, sizeof two_pins);
    /* stored before any answer: the CPU halts while a page erases */
    CHECK(sent_before_erase == 0 && flash[MAP_ADDR] == sizeof two_pins);
    /* the old outputs off first, and said so, and every old pin let go */
    CHECK(is(0, TCMD_DP_REPORT, old_off, sizeof old_off));
    CHECK(pin_mode[0x00] == HAL_FLOAT && pin_mode[0x01] == HAL_FLOAT &&
          pin_mode[0x02] == HAL_FLOAT && pin_mode[0x10] == HAL_FLOAT);
    /* then the new ones: the output off, the pulled up input already active */
    CHECK(is(1, TCMD_DP_REPORT, "\x01\x01\x00\x01\x00\x65\x01\x00\x01\x01", 10));
    CHECK(reported_map(two_pins, sizeof two_pins));
    CHECK(pin_mode[0x13] == HAL_OPEN_DRAIN && drives(0x13) == -1 && pin_mode[0x11] == HAL_PULLUP);
    set_dp(1, 1);
    CHECK(drives(0x13) == 0 && dp_report(1, 1));

    flash[MAP_ADDR + 100] = 0;              /* an erase would undo this */
    send_map(two_pins, sizeof two_pins);    /* again: nothing moves, nothing written */
    CHECK(drives(0x13) == 0 && flash[MAP_ADDR + 100] == 0);
    CHECK(reported_map(two_pins, sizeof two_pins));

    power_cycle();                          /* stored */
    CHECK(pin_mode[0x13] == HAL_OPEN_DRAIN && drives(0x13) == -1 && pin_mode[0x00] == HAL_FLOAT);

    send_map((const uint8_t[]){MAP_KEEP}, 1);           /* no pins at all */
    CHECK(all_released() && reported_map((const uint8_t[]){MAP_KEEP}, 1));
    power_cycle();
    CHECK(all_released());
}

static void test_map_refused(void)
{
    static const uint8_t uart[] = {MAP_KEEP, 0x06, MAP_OUTPUT, 0, 0};

    app_reset();
    set_dp(1, 1);
    send_map(uart, sizeof uart);
    CHECK(is(0, TCMD_DP_REPORT, "\xC8\x00\x00\x01\xEE", 5) && !frame(1, TCMD_DP_REPORT, NULL));
    CHECK(GPIO(0) && flash[MAP_ADDR] == 0xFF);
    send_map(uart, 0);
    CHECK(GPIO(0) && flash[MAP_ADDR] == 0xFF);
}

static void test_map_try(void)
{
    static const uint8_t m[] = {MAP_TRY,
        0x03, MAP_OUTPUT | MAP_SAFE_ON, 0, 0,   /* no limit, on when silent */
        0x04, MAP_OUTPUT, 0, 5,                 /* 0.5 s */
        0x05, MAP_OUTPUT, 1, 0};                /* 25.6 s: a trial caps it */

    app_reset();
    send_map(m, sizeof m);
    CHECK(flash[MAP_ADDR] == 0xFF && reported_map(m, sizeof m));       /* not stored */
    CHECK(pin_mode[0x03] == HAL_FLOAT && pin_mode[0x04] == HAL_FLOAT);  /* off drives nothing */
    set_dp(1, 1);
    set_dp(2, 1);
    set_dp(3, 1);
    app_run(499);
    CHECK(drives(0x04) == 1);
    app_run(1);
    CHECK(pin_mode[0x04] == HAL_FLOAT);
    app_run(TRY_MAX_ON_MS - 501);
    CHECK(drives(0x03) == 1);
    app_run(1);
    CHECK(pin_mode[0x03] == HAL_FLOAT && pin_mode[0x05] == HAL_FLOAT);
    set_dp(1, 1);
    set_dp(1, 0);
    CHECK(pin_mode[0x03] == HAL_FLOAT);
    outside[0x03] = 1;                      /* nothing to contend with while off */
    txn = 0;
    app_run(10);
    CHECK(txn == 0);
    set_dp(1, 1);
    CHECK(drives(0x03) == 1);
    app_run(SILENCE_TIMEOUT_MS);            /* off, whatever it asked for */
    CHECK(pin_mode[0x03] == HAL_FLOAT);
    power_cycle();
    CHECK(drives(0x00) == 0 && pin_mode[0x03] == HAL_FLOAT);
}

static void test_map_corrupt(void)
{
    static const uint8_t uart[] = {MAP_KEEP, 0x06, MAP_OUTPUT, 0, 0};
    static const uint8_t trial[] = {MAP_TRY, 0x03, MAP_OUTPUT, 0, 0};
    static const uint8_t corrupt[] = {DP_PIN_MAP, DPT_RAW, 0, 1, MAP_CORRUPT};
    int i;

    for (i = 0; i < 5; i++) {
        app_reset();
        write_record(two_pins, sizeof two_pins);
        if (i == 0)
            flash[MAP_ADDR + 2] ^= 1;                   /* a bit flips */
        else if (i == 1)
            flash[MAP_ADDR] = 0x80;                     /* longer than any map */
        else if (i == 2)
            flash[MAP_ADDR + 1 + sizeof two_pins] ^= 1;     /* the CRC */
        else if (i == 3)
            write_record(trial, sizeof trial);          /* a trial is never stored */
        else
            write_record(uart, sizeof uart);            /* right CRC, wrong pin */
        power_cycle();
        CHECK(all_released());
        send(app_rx, TCMD_DP_QUERY, "", 0);
        CHECK(is(0, TCMD_DP_REPORT, corrupt, sizeof corrupt));
        set_dp(1, 1);
        CHECK(all_released());
    }
    write_record(two_pins, sizeof two_pins);            /* and what a good one is */
    power_cycle();
    CHECK(pin_mode[0x13] == HAL_OPEN_DRAIN);
    send_map(two_pins, sizeof two_pins);
    send(app_rx, TCMD_DP_QUERY, "", 0);
    CHECK(reported_map(two_pins, sizeof two_pins));
}

/* An output that something else holds at the other level */
static void test_map_contention(void)
{
    app_reset();
    set_dp(1, 1);
    outside[0x00] = 0;
    txn = 0;
    app_run(2);
    CHECK(GPIO(0) && txn == 0);
    app_run(1);
    CHECK(pin_mode[0x00] == HAL_FLOAT && dp_report(1, 0));
    txn = 0;
    outside[0x00] = 1;                      /* let go: not looked at again */
    app_run(100);
    CHECK(txn == 0 && pin_mode[0x00] == HAL_FLOAT);
    outside[0x00] = -1;
    set_dp(1, 1);                           /* tried again */
    CHECK(GPIO(0));

    set_dp(1, 0);
    outside[0x00] = 1;                      /* "off" drives too */
    app_run(3);
    CHECK(pin_mode[0x00] == HAL_FLOAT);

    drove[0x00] = 0;
    send_map(two_pins, sizeof two_pins);    /* open drain */
    CHECK(!drove[0x00]);                    /* not driven again on the way out */
    outside[0x13] = 0;
    app_run(10);
    outside[0x13] = 1;
    app_run(10);
    CHECK(pin_mode[0x13] == HAL_OPEN_DRAIN);            /* off: it drives nothing */
    set_dp(1, 1);
    txn = 0;
    app_run(3);
    CHECK(pin_mode[0x13] == HAL_FLOAT && dp_report(1, 0));
}

/* A map longer than one byte of tenths, kept */
static void test_map_long_on_time(void)
{
    static const uint8_t m[] = {MAP_KEEP, 0x03, MAP_OUTPUT, 1, 44};    /* 30 s */

    app_reset();
    send_map(m, sizeof m);
    set_dp(1, 1);
    app_run(29999);
    CHECK(drives(0x03) == 1);
    app_run(1);
    CHECK(drives(0x03) == 0);
}

/* What takes the MCU off a trial: a trial of nothing, or the module starting over */
static void test_map_trial_ends(void)
{
    static const uint8_t trial[] = {MAP_TRY, 0x03, MAP_OUTPUT, 0, 0};

    app_reset();
    set_dp(1, 1);
    send_map(MAP_BYTES(MAP_TRY));           /* not on trial: nothing moves */
    CHECK(GPIO(0) && reported_map(default_map + 4, 17));
    send(app_rx, TCMD_PRODUCT, "", 0);
    CHECK(GPIO(0));

    send_map(trial, sizeof trial);
    set_dp(1, 1);
    send_map(MAP_BYTES(MAP_TRY));
    CHECK(pin_mode[0x03] == HAL_FLOAT && drives(0x00) == 0);
    CHECK(reported_map(default_map + 4, 17));

    send_map(trial, sizeof trial);
    set_dp(1, 1);
    send(app_rx, TCMD_PRODUCT, "", 0);
    CHECK(pin_mode[0x03] == HAL_FLOAT && drives(0x00) == 0);
    send(app_rx, TCMD_DP_QUERY, "", 0);
    CHECK(reported_map(default_map + 4, 17));

    /* silent on trial: the safe states are the stored map's */
    app_reset();
    send_map(MAP_BYTES(MAP_KEEP, 0x04, MAP_OUTPUT | MAP_SAFE_ON, 0, 0));
    send_map(trial, sizeof trial);
    set_dp(1, 1);
    app_run(SILENCE_TIMEOUT_MS);
    CHECK(drives(0x04) == 1 && pin_mode[0x03] == HAL_FLOAT);
}

/* Lose power at every flash operation of storing a map */
static void test_map_power_cut(void)
{
    static const uint8_t other[] = {MAP_KEEP, 0x14, MAP_OUTPUT, 0, 0};
    static const uint8_t corrupt[] = {MAP_CORRUPT};
    volatile long cut;
    volatile int done = 0;

    for (cut = 0; !done; cut++) {
        app_reset();
        send_map(other, sizeof other);
        power = cut;
        if (!setjmp(power_lost)) {
            send_map(two_pins, sizeof two_pins);
            done = 1;                       /* the budget outlasted it */
        }
        power = -1;
        power_cycle();
        send(app_rx, TCMD_DP_QUERY, "", 0);
        /* the new map, the built-in one (blank page) or nothing: never a mix */
        CHECK(reported_map(two_pins, sizeof two_pins) || reported_map(default_map + 4, 17) ||
              (reported_map(corrupt, 1) && all_released()));
        CHECK(!done || reported_map(two_pins, sizeof two_pins));
    }
}

/* The largest image mkimage.py makes leaves the map page alone */
static void test_map_survives_update(void)
{
    static image_t big;

    make_image(&big, MAP_ADDR - FOOTER_SIZE, 3);
    app_reset();
    send_map(two_pins, sizeof two_pins);
    boot_init(big.len);
    CHECK(transfer(&big));
    power_cycle();
    send(app_rx, TCMD_DP_QUERY, "", 0);
    CHECK(reported_map(two_pins, sizeof two_pins));
}

int main(void)
{
    pins_reset();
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
    test_map_validation();
    test_map_set();
    test_map_refused();
    test_map_try();
    test_map_long_on_time();
    test_map_trial_ends();
    test_map_corrupt();
    test_map_contention();
    test_map_power_cut();
    test_map_survives_update();
    printf("core tests passed\n");
    return 0;
}
