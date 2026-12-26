/* Derived from https://github.com/JesseMcL/GL-C-301W_ESPHome (MIT), see LICENSE. */
#include "app.h"
#include "boot.h"
#include "config.h"
#include "hal.h"
#include "link.h"
#include "tuya.h"

/* shortcut: a port without inputs or without outputs does not build, and the
 * debounce counter is one byte. Lift these with the first port that needs it. */
#if NUM_OUTPUTS < 1 || NUM_INPUTS < 1 || DEBOUNCE_MS > 255
#error "needs at least one output, one input, and DEBOUNCE_MS up to 255"
#endif
#if CONFIRM_TIMEOUT_MS < CONFIRM_AFTER_MS + 17000
#error "CONFIRM_TIMEOUT_MS must leave CONFIRM_AFTER_MS plus the module's 15 s heartbeat: add 17000 or more"
#endif

static const uint32_t max_on_ms[] = OUTPUT_MAX_ON_MS;
static const uint8_t safe_state[] = OUTPUT_SAFE_STATE;
/* A short list would be filled with zeros, leaving an output without a limit:
 * these stop the build unless both have NUM_OUTPUTS entries */
typedef char max_on_is_complete[sizeof max_on_ms / sizeof *max_on_ms == NUM_OUTPUTS ? 1 : -1];
typedef char safe_state_is_complete[sizeof safe_state == NUM_OUTPUTS ? 1 : -1];

static const char *version;
static uint8_t  outputs[NUM_OUTPUTS];
static uint32_t on_ms[NUM_OUTPUTS];
static uint8_t  inputs[NUM_INPUTS];
static uint8_t  bounce_ms[NUM_INPUTS];
static uint32_t silence_ms;             /* stops at SILENCE_TIMEOUT_MS */
static uint8_t  confirmed;              /* this release is trusted */
static uint8_t  heard;                  /* the module's datapoint query has come */
static uint32_t trial_ms;               /* since the start, then since the query */

static void set_output(uint8_t i, uint8_t on)
{
    /* a repeated "on" does not extend the maximum on-time */
    if (on && !outputs[i])
        on_ms[i] = 0;
    outputs[i] = on;
    hal_output_write(i, on);
}

/* ---- datapoint reports ----------------------------------------------- */
static void report(uint8_t dp, uint8_t value)
{
    link_begin(TCMD_DP_REPORT, DP_SIZE);
    link_put_dp(dp, value);
    link_end();
}

static void report_all(void)
{
    uint8_t i;

    link_begin(TCMD_DP_REPORT, DP_SIZE * (NUM_OUTPUTS + NUM_INPUTS));
    for (i = 0; i < NUM_OUTPUTS; i++)
        link_put_dp(DP_OUTPUT_FIRST + i, outputs[i]);
    for (i = 0; i < NUM_INPUTS; i++)
        link_put_dp(DP_INPUT_FIRST + i, inputs[i]);
    link_end();
}

/* ---- commands from the module ---------------------------------------- */
static void deliver(void)
{
    uint16_t pos = 0, len;
    uint8_t i, handled = 0;

    while (pos + 4 <= link_len) {
        len = ((uint16_t)link_data[pos + 2] << 8) | link_data[pos + 3];
        if (len > link_len - pos - 4)
            break;
        i = (uint8_t)(link_data[pos] - DP_OUTPUT_FIRST);
        if (i < NUM_OUTPUTS && link_data[pos + 1] == DPT_BOOL && len == 1) {
            set_output(i, link_data[pos + 4] != 0);
            report(DP_OUTPUT_FIRST + i, outputs[i]);
            handled = 1;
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
    for (i = 0; i < NUM_OUTPUTS; i++)
        set_output(i, 0);
    hal_restart(size);                  /* the bootloader sends the reply */
}

static void handle_frame(void)
{
    if (link_handshake(version))
        return;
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
    uint8_t i;

    version = fw_version;
    link_reset();
    silence_ms = 0;
    confirmed = hal_flash_read(CONFIRM_ADDR) != 0xFF;
    heard = 0;
    trial_ms = 0;
    for (i = 0; i < NUM_OUTPUTS; i++)
        set_output(i, 0);
    for (i = 0; i < NUM_INPUTS; i++) {
        inputs[i] = hal_input_read(i);
        bounce_ms[i] = 0;
    }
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

void app_tick(void)
{
    uint8_t i, raw;

    link_tick();

    /* not trusted in time, since the start or since the query: restarting
     * costs a try */
    if (!confirmed && ++trial_ms == CONFIRM_TIMEOUT_MS)
        hal_restart(0);

    if (silence_ms < SILENCE_TIMEOUT_MS && ++silence_ms == SILENCE_TIMEOUT_MS) {
        for (i = 0; i < NUM_OUTPUTS; i++) {
            set_output(i, safe_state[i]);
            report(DP_OUTPUT_FIRST + i, outputs[i]);
        }
    }

    for (i = 0; i < NUM_OUTPUTS; i++) {
        if (outputs[i] && max_on_ms[i] && ++on_ms[i] >= max_on_ms[i]) {
            set_output(i, 0);
            report(DP_OUTPUT_FIRST + i, 0);
        }
    }

    for (i = 0; i < NUM_INPUTS; i++) {
        raw = hal_input_read(i);
        if (raw == inputs[i]) {
            bounce_ms[i] = 0;
        } else if (++bounce_ms[i] >= DEBOUNCE_MS) {
            inputs[i] = raw;
            bounce_ms[i] = 0;
            report(DP_INPUT_FIRST + i, raw);
        }
    }
}
