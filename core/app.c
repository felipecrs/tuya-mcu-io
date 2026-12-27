/* Derived from https://github.com/JesseMcL/GL-C-301W_ESPHome (MIT), see LICENSE. */
#include "app.h"
#include "boot.h"
#include "config.h"
#include "hal.h"
#include "link.h"
#include "map.h"
#include "tuya.h"

/* shortcut: the debounce counter is one byte. Widen it with the first port that
 * needs a longer debounce. */
#if DEBOUNCE_MS > 254
#error "DEBOUNCE_MS up to 254"
#endif
#if CONFIRM_TIMEOUT_MS < CONFIRM_AFTER_MS + 17000
#error "CONFIRM_TIMEOUT_MS must leave CONFIRM_AFTER_MS plus the module's 15 s heartbeat: add 17000 or more"
#endif

#define FOLLOW_MS       3       /* an output that does not reach its level is released */
#define RELEASED        0xFF    /* in count[], for such an output */

static const char *version;
/* The map in use, and the state of each of its pins (LINK_DATA_MEM: where
 * config.h puts what does not fit an 8051's internal RAM) */
static LINK_DATA_MEM uint8_t map[MAP_SIZE_MAX];
static uint8_t  map_len;
static uint8_t  pins;                   /* how many pins the map has */
static LINK_DATA_MEM uint8_t value[MAP_PINS_MAX];       /* 1 = active */
static LINK_DATA_MEM uint8_t count[MAP_PINS_MAX];       /* ms an input has differed, or an output has not followed */
static LINK_DATA_MEM uint32_t on_ms[MAP_PINS_MAX];
static LINK_DATA_MEM uint32_t max_on[MAP_PINS_MAX];     /* 0 = no limit */
static uint32_t silence_ms;             /* stops at SILENCE_TIMEOUT_MS */
static uint8_t  confirmed;              /* this release is trusted */
static uint8_t  heard;                  /* the module's datapoint query has come */
static uint32_t trial_ms;               /* since the start, then since the query */

/* ---- the pins of the map ---------------------------------------------- */
#define PIN(i)          map[1 + (i) * ENTRY_SIZE]
#define FLAGS(i)        map[2 + (i) * ENTRY_SIZE]

/* The pin level for an output switched on or off */
static uint8_t level(uint8_t i, uint8_t on)
{
    return (FLAGS(i) & MAP_ACTIVE_LOW) ? !on : on;
}

static void set_output(uint8_t i, uint8_t on)
{
    /* a repeated "on" does not extend the maximum on-time */
    if (on && !value[i])
        on_ms[i] = 0;
    value[i] = on;
    count[i] = 0;
    /* on trial, "off" drives nothing: nobody knows yet which level is safe */
    if (!on && map[0] == MAP_TRY) {
        hal_pin_mode(PIN(i), HAL_FLOAT);
        return;
    }
    /* the latch before the mode: the pin never drives the other level */
    hal_pin_write(PIN(i), level(i, on));
    hal_pin_mode(PIN(i), (FLAGS(i) & MAP_PULL) ? HAL_OPEN_DRAIN : HAL_PUSH_PULL);
}

static uint8_t read_input(uint8_t i)
{
    return hal_pin_read(PIN(i)) == ((FLAGS(i) & MAP_ACTIVE_LOW) ? 0 : 1);
}

/* Output n of the map is datapoint DP_OUTPUT_FIRST + n, same for inputs */
static uint8_t dp_of(uint8_t i)
{
    uint8_t j, kind = FLAGS(i) & MAP_OUTPUT;
    uint8_t dp = kind ? DP_OUTPUT_FIRST : DP_INPUT_FIRST;

    for (j = 0; j < i; j++)
        if ((FLAGS(j) & MAP_OUTPUT) == kind)
            dp++;
    return dp;
}

/* Set up the pins of `map`, every output off */
static void apply(void)
{
    uint8_t i, try_it = map[0] == MAP_TRY;

    pins = (uint8_t)(map_len - 1) >> 2;
    for (i = 0; i < pins; i++) {
        count[i] = 0;
        if (FLAGS(i) & MAP_OUTPUT) {
            max_on[i] = (uint32_t)(((uint16_t)map[3 + i * ENTRY_SIZE] << 8) | map[4 + i * ENTRY_SIZE]) * 100;
            if (try_it && (!max_on[i] || max_on[i] > TRY_MAX_ON_MS))
                max_on[i] = TRY_MAX_ON_MS;
            value[i] = 0;
            set_output(i, 0);
        } else {
            hal_pin_mode(PIN(i), (FLAGS(i) & MAP_PULL) ? HAL_PULLUP : HAL_FLOAT);
            value[i] = read_input(i);
        }
    }
}

/* ---- datapoint reports ----------------------------------------------- */
static void report(uint8_t dp, uint8_t v)
{
    link_begin(TCMD_DP_REPORT, DP_SIZE);
    link_put_dp(dp, v);
    link_end();
}

/* The DP_PIN_MAP report up to its `len` bytes of value */
static void begin_map_report(uint8_t len)
{
    link_begin(TCMD_DP_REPORT, (uint16_t)(4 + len));
    link_put(DP_PIN_MAP);
    link_put(DPT_RAW);
    link_put(0);
    link_put(len);
}

static void report_all(void)
{
    uint8_t i;

    if (pins) {
        link_begin(TCMD_DP_REPORT, (uint16_t)(DP_SIZE * pins));
        for (i = 0; i < pins; i++)
            link_put_dp(dp_of(i), value[i]);
        link_end();
    }
    begin_map_report(map_len);
    for (i = 0; i < map_len; i++)
        link_put(map[i]);
    link_end();
}

/* Every output off, and said so, then every pin let go */
static void release(void)
{
    uint8_t i, outputs = 0;

    for (i = 0; i < pins; i++) {
        if (FLAGS(i) & MAP_OUTPUT) {
            outputs++;
            if (count[i] != RELEASED)
                set_output(i, 0);       /* drive it off before letting go */
            value[i] = 0;
        }
        hal_pin_mode(PIN(i), HAL_FLOAT);
    }
    if (!outputs)
        return;
    link_begin(TCMD_DP_REPORT, (uint16_t)(DP_SIZE * outputs));
    for (i = 0; i < pins; i++)
        if (FLAGS(i) & MAP_OUTPUT)
            link_put_dp(dp_of(i), 0);
    link_end();
}

/* A trial over: back to the stored map, or the built-in one */
static void reload(void)
{
    release();
    map_len = map_load(map);
    apply();
}

/* ---- commands from the module ---------------------------------------- */
static void set_map(const LINK_DATA_MEM uint8_t *m, uint16_t len)
{
    uint8_t i, same;

    if (!map_valid(m, len)) {
        begin_map_report(1);
        link_put(MAP_REFUSED);
        link_end();
        return;
    }
    if (m[0] == MAP_TRY && len == 1) {  /* a trial of nothing ends the trial */
        if (map[0] == MAP_TRY)
            reload();
        report_all();
        return;
    }
    same = len == map_len;
    for (i = 0; same && i < map_len; i++)
        same = m[i] == map[i];
    /* Before the first report: the CPU halts while a page erases, and would
     * miss what the module sends once it has its answer */
    if (m[0] == MAP_KEEP)
        map_store(m, (uint8_t)len);
    if (!same) {                        /* sent again: leave the outputs be */
        release();
        for (i = 0; i < len; i++)
            map[i] = m[i];
        map_len = (uint8_t)len;
        apply();
    }
    report_all();
}

/* 1 if there is such an output */
static uint8_t set_dp(uint8_t dp, uint8_t on)
{
    uint8_t i;

    for (i = 0; i < pins; i++) {
        if ((FLAGS(i) & MAP_OUTPUT) && dp_of(i) == dp) {
            set_output(i, on);
            report(dp, value[i]);
            return 1;
        }
    }
    return 0;
}

static void deliver(void)
{
    uint16_t pos = 0, len;
    uint8_t dp, type, handled = 0;

    while (pos + 4 <= link_len) {
        dp = link_data[pos];
        type = link_data[pos + 1];
        len = ((uint16_t)link_data[pos + 2] << 8) | link_data[pos + 3];
        if (len > link_len - pos - 4)
            break;
        if (dp == DP_PIN_MAP && type == DPT_RAW) {
            set_map(link_data + pos + 4, len);
            handled = 1;
        } else if (type == DPT_BOOL && len == 1) {
            handled |= set_dp(dp, link_data[pos + 4] != 0);
        }
        pos += 4 + len;
    }
    /* the module waits for a report after every 0x06 */
    if (!handled)
        report_all();
}

/* Tell the bootloader that this release works */
static void confirm(void)
{
    static const uint8_t mark[MARK_SIZE];           /* zeros */

    if (!confirmed)
        hal_flash_write(CONFIRM_ADDR, mark, MARK_SIZE);
    confirmed = 1;
}

static void start_update(void)
{
    uint32_t size;
    uint8_t i;

    if (link_len < 4)
        return;
    size = ((uint32_t)link_data[0] << 24) | ((uint32_t)link_data[1] << 16) |
           ((uint32_t)link_data[2] << 8) | link_data[3];
    /* don't leave the application for an image the bootloader would refuse */
    if (size <= FOOTER_SIZE || size > APP_REGION_SIZE)
        return;
    for (i = 0; i < pins; i++)
        if (FLAGS(i) & MAP_OUTPUT)
            set_output(i, 0);
    hal_restart(size);                  /* the bootloader sends the reply */
}

static void handle_frame(void)
{
    if (link_handshake(version)) {
        /* tuya: asks for the product when it starts over, and a trial was for
         * the session before */
        if (link_cmd == TCMD_PRODUCT && map[0] == MAP_TRY)
            reload();
        return;
    }
    switch (link_cmd) {
    case TCMD_DP_DELIVER:
        deliver();
        break;
    case TCMD_DP_QUERY:
        report_all();
        /* the last step of the module's init: it hears us and we hear it */
        if (!heard) {
            heard = 1;
            trial_ms = 0;
        }
        break;
    case TCMD_OTA_START:
        start_update();
        break;
    default:
        break;
    }
}

/* ---- entry points ---------------------------------------------------- */
void app_init(const char *fw_version)
{
    version = fw_version;
    link_reset();
    silence_ms = 0;
    confirmed = hal_flash_read(CONFIRM_ADDR) != 0xFF;
    heard = 0;
    trial_ms = 0;
    map_len = map_load(map);
    apply();
}

void app_rx(uint8_t b)
{
    uint8_t was_silent;

    if (!link_rx(b))
        return;
    was_silent = silence_ms >= SILENCE_TIMEOUT_MS;
    silence_ms = 0;
    handle_frame();
    /* still hearing the module a while after its query */
    if (heard && trial_ms >= CONFIRM_AFTER_MS)
        confirm();
    /* the failsafe may have changed outputs while nobody listened */
    if (was_silent)
        report_all();
}

static void tick_output(uint8_t i)
{
    uint8_t want = level(i, value[i]);

    if (value[i] && max_on[i] && ++on_ms[i] >= max_on[i]) {
        set_output(i, 0);
        report(dp_of(i), 0);
        return;
    }
    /* released, off on trial, or open drain not pulling: nothing is driven */
    if (count[i] == RELEASED || (!value[i] && map[0] == MAP_TRY) ||
        ((FLAGS(i) & MAP_PULL) && want))
        return;
    /* something else holds the pin: a wrong map, or a fault on the board */
    if (hal_pin_read(PIN(i)) == want) {
        count[i] = 0;
    } else if (++count[i] >= FOLLOW_MS) {
        hal_pin_mode(PIN(i), HAL_FLOAT);
        count[i] = RELEASED;
        value[i] = 0;
        report(dp_of(i), 0);
    }
}

void app_tick(void)
{
    uint8_t i, raw;

    link_tick();

    /* not trusted in time, since the start or since the query: restarting
     * costs a try */
    if (!confirmed && ++trial_ms == CONFIRM_TIMEOUT_MS)
        hal_restart(0);

    if (silence_ms < SILENCE_TIMEOUT_MS && ++silence_ms == SILENCE_TIMEOUT_MS) {
        if (map[0] == MAP_TRY)
            reload();                   /* the safe states are the stored map's */
        for (i = 0; i < pins; i++) {
            if (!(FLAGS(i) & MAP_OUTPUT))
                continue;
            set_output(i, (FLAGS(i) & MAP_SAFE_ON) != 0);
            report(dp_of(i), value[i]);
        }
    }

    for (i = 0; i < pins; i++) {
        if (FLAGS(i) & MAP_OUTPUT) {
            tick_output(i);
            continue;
        }
        raw = read_input(i);
        if (raw == value[i]) {
            count[i] = 0;
        } else if (++count[i] >= DEBOUNCE_MS) {
            value[i] = raw;
            count[i] = 0;
            report(dp_of(i), raw);
        }
    }
}
