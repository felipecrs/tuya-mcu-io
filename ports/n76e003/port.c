/*
 * The Nuvoton N76E003 / MS51XB9AE (1T 8051) port, for SDCC. One file for both
 * images: with -DBOOTLOADER it is the LDROM one, without it the application.
 *
 * Registers, bits and sequences are from the N76E003 datasheet (rev 1.10) and
 * checked against the MS51 16K series technical reference manual (rev 1.03).
 * The split of work between the two images follows
 * https://github.com/JesseMcL/GL-C-301W_ESPHome (MIT), see LICENSE.
 */
#include <stdint.h>

#include "config.h"
#include "hal.h"
#ifdef BOOTLOADER
#include "boot.h"
#else
#include "app.h"
#endif

/* ---- registers: all on SFR page 0, so SFRS keeps its reset value ------- */
__sfr __at (0x80) P0;
__sfr __at (0x87) PCON;
__sfr __at (0x89) TMOD;
__sfr __at (0x8A) TL0;
__sfr __at (0x8C) TH0;
__sfr __at (0x90) P1;
__sfr __at (0x98) SCON;
__sfr __at (0x99) SBUF;
__sfr __at (0x9F) CHPCON;       /* TA protected */
__sfr __at (0xA4) IAPTRG;       /* TA protected */
__sfr __at (0xA5) IAPUEN;       /* TA protected */
__sfr __at (0xA6) IAPAL;
__sfr __at (0xA7) IAPAH;
__sfr __at (0xAA) WDCON;        /* TA protected */
__sfr __at (0xAE) IAPFD;
__sfr __at (0xAF) IAPCN;
__sfr __at (0xB1) P0M1;
__sfr __at (0xB2) P0M2;
__sfr __at (0xB3) P1M1;
__sfr __at (0xB4) P1M2;
__sfr __at (0xC4) T3CON;
__sfr __at (0xC5) RL3;
__sfr __at (0xC6) RH3;
__sfr __at (0xC7) TA;
__sbit __at (0x8C) TR0;
__sbit __at (0x98) RI;
__sbit __at (0x99) TI;
__sbit __at (0xA9) ET0;
__sbit __at (0xAC) ES;
__sbit __at (0xAF) EA;

#define PCON_IDL        0x01
#define PCON_SMOD       0x80
#define CHPCON_IAPEN    0x01
#define CHPCON_BS       0x02    /* boot from LDROM */
#define CHPCON_SWRST    0x80
#define IAPUEN_APUEN    0x01    /* APROM may be written */

/* A protected register takes a write only right after this. Interrupts off. */
#define TA_OPEN()       do { TA = 0xAA; TA = 0x55; } while (0)

#define IAP_READ        0x00
#define IAP_PROGRAM     0x21
#define IAP_ERASE       0x22

/* 65536 - 16 MHz / 16 / 9600 = 0xFF98 from Timer 3: 9615 baud (+0.2 %) */
#define BAUD_RELOAD     0xFF98
/* 65536 - 16 MHz / 12 / 1000 = 0xFACB: Timer 0 overflows every 1 ms */
#define TICK_RELOAD     0xFACB

/* ---- pins -------------------------------------------------------------- */
#if RELAY_PORT > 1 || CONTACT_PORT > 1
#error "the pins have to be on port 0 or 1"
#endif
#define PIN_ID(port, bit)   ((port) * 8 + (bit))
#define TAKEN(p)            ((p) == PIN_ID(0, 2) || (p) == PIN_ID(1, 6) || \
                             (p) == PIN_ID(0, 6) || (p) == PIN_ID(0, 7))
#if TAKEN(PIN_ID(RELAY_PORT, RELAY_BIT)) || TAKEN(PIN_ID(CONTACT_PORT, CONTACT_BIT)) || \
    PIN_ID(RELAY_PORT, RELAY_BIT) == PIN_ID(CONTACT_PORT, CONTACT_BIT)
#error "relay or contact on a programming or UART pin, or both on one pin"
#endif

#define LATCH_(n)       P##n
#define LATCH(n)        LATCH_(n)
#define MODE_(n, m)     P##n##m
#define MODE(n, m)      MODE_(n, m)
#define RELAY_MASK      (1 << RELAY_BIT)
#define CONTACT_MASK    (1 << CONTACT_BIT)

/* "|=" and "&=" on a port are read-modify-write: they keep the latches */
static void relay(uint8_t on)
{
    if (on ? RELAY_ON_LEVEL : !RELAY_ON_LEVEL)
        LATCH(RELAY_PORT) |= RELAY_MASK;
    else
        LATCH(RELAY_PORT) &= (uint8_t)~RELAY_MASK;
}

/* ---- UART and clock ---------------------------------------------------- */
#define RXQ_SIZE        64      /* a power of two */

static __xdata uint8_t rxq[RXQ_SIZE];
static volatile uint8_t rx_head, rx_tail;
static volatile uint8_t ticks;  /* free running, 1 per ms */
static volatile __bit tx_busy;

void uart0_isr(void) __interrupt (4)
{
    uint8_t next;

    if (RI) {
        RI = 0;
        next = (rx_head + 1) & (RXQ_SIZE - 1);
        if (next != rx_tail) {
            rxq[rx_head] = SBUF;
            rx_head = next;
        }
    }
    if (TI) {
        TI = 0;
        tx_busy = 0;
    }
}

void timer0_isr(void) __interrupt (1)
{
    TH0 = TICK_RELOAD >> 8;
    TL0 = TICK_RELOAD & 0xFF;
    ticks++;
}

void hal_tx(uint8_t b)
{
    tx_busy = 1;
    SBUF = b;
    while (tx_busy)
        ;
}

/* Before a reset: let the last stop bit leave the pin */
static void drain_uart(void)
{
    uint8_t start = ticks;

    while ((uint8_t)(ticks - start) < 2)
        ;
}

/* ---- flash ------------------------------------------------------------- */
/* The CPU halts while the flash works (a page erase takes 5 ms). APROM writes
 * are allowed only while the one command runs. */
static uint8_t iap(uint8_t cmd, uint16_t addr, uint8_t data)
{
    __bit ea = EA;

    EA = 0;
    TA_OPEN();
    CHPCON |= CHPCON_IAPEN;
    TA_OPEN();
    IAPUEN |= IAPUEN_APUEN;
    IAPCN = cmd;
    IAPAH = (uint8_t)(addr >> 8);
    IAPAL = (uint8_t)addr;
    IAPFD = data;
    TA_OPEN();
    IAPTRG |= 0x01;                     /* IAPGO */
    data = IAPFD;
    TA_OPEN();
    IAPUEN &= (uint8_t)~IAPUEN_APUEN;
    TA_OPEN();
    CHPCON &= (uint8_t)~CHPCON_IAPEN;
    EA = ea;
    return data;
}

static void wdt_feed(void)
{
    EA = 0;
    TA_OPEN();
    WDCON |= 0x40;                      /* WDCLR */
    EA = 1;
}

/* The region starts at APROM 0, so a region offset is the flash address */
uint8_t hal_flash_read(uint32_t addr)
{
    return iap(IAP_READ, (uint16_t)addr, 0xFF);
}

void hal_flash_write(uint32_t addr, const uint8_t *data, uint16_t len)
{
    uint16_t a = (uint16_t)addr;

    while (len--)
        iap(IAP_PROGRAM, a++, *data++);
}

/* ---- the two images ---------------------------------------------------- */
/* The application's request to the bootloader, in XRAM the linker leaves
 * alone (--xram-size 0x2F8). A software reset keeps the RAM. The complement
 * tells a request from whatever is there after power on. */
__xdata __at (0x2F8) volatile uint32_t handoff_size;
__xdata __at (0x2FC) volatile uint32_t handoff_check;

#ifdef BOOTLOADER

void hal_flash_erase(uint32_t addr)
{
    iap(IAP_ERASE, (uint16_t)addr, 0xFF);
}

void hal_jump_app(void)
{
    drain_uart();
    EA = 0;
    TA_OPEN();
    CHPCON &= (uint8_t)~CHPCON_BS;      /* boot from APROM */
    TA_OPEN();
    CHPCON |= CHPCON_SWRST;
    for (;;)
        ;
}

static uint32_t handoff_take(void)
{
    uint32_t size = handoff_size;

    if (handoff_check != ~size)
        size = 0;
    handoff_check = handoff_size;       /* spent */
    return size;
}

#define core_rx     boot_rx
#define core_tick   boot_tick

#else

void hal_output_write(uint8_t i, uint8_t on)
{
    (void)i;                            /* there is one */
    relay(on);
}

uint8_t hal_input_read(uint8_t i)
{
    (void)i;
    /* Keep the "?:": SDCC 4.5.0 compiles ((x & 0x80) != 0) == 1 to 0 */
    return (LATCH(CONTACT_PORT) & CONTACT_MASK) ? CONTACT_OPEN_LEVEL : !CONTACT_OPEN_LEVEL;
}

void hal_restart(uint32_t update_size)
{
    handoff_size = update_size;
    handoff_check = ~update_size;
    drain_uart();
    EA = 0;
    TA_OPEN();
    CHPCON |= CHPCON_BS;                /* boot from LDROM */
    TA_OPEN();
    CHPCON |= CHPCON_SWRST;
    for (;;)
        ;
}

#define core_rx     app_rx
#define core_tick   app_tick

#endif

/* ---- start ------------------------------------------------------------- */
/* After a reset every pin is input only (high impedance) */
static void chip_init(void)
{
    /* the latch first: it resets to 1, which may energize the relay */
    relay(0);
    MODE(RELAY_PORT, M1) &= (uint8_t)~RELAY_MASK;       /* push-pull */
    MODE(RELAY_PORT, M2) |= RELAY_MASK;

    /* quasi-bidirectional with the latch at 1: only a weak pull-up, harmless
     * if the placeholder pin turns out to be driven by something else */
    MODE(CONTACT_PORT, M1) &= (uint8_t)~CONTACT_MASK;
    MODE(CONTACT_PORT, M2) &= (uint8_t)~CONTACT_MASK;
    LATCH(CONTACT_PORT) |= CONTACT_MASK;

    P0 |= 0xC0;                         /* both UART latches must be 1 */
    P0M1 &= (uint8_t)~0xC0;             /* P0.7 RXD quasi-bidirectional */
    P0M2 = (P0M2 | 0x40) & 0x7F;        /* P0.6 TXD push-pull */
    SCON = 0x50;                        /* 8N1, receive on */
    PCON |= PCON_SMOD;
    T3CON = 0x20;                       /* Timer 3 clocks UART0, undivided */
    RL3 = BAUD_RELOAD & 0xFF;
    RH3 = BAUD_RELOAD >> 8;
    T3CON = 0x28;                       /* and run */

    TMOD = 0x01;                        /* Timer 0: 16 bit, clock / 12 */
    TH0 = TICK_RELOAD >> 8;
    TL0 = TICK_RELOAD & 0xFF;
    TR0 = 1;
    ET0 = 1;
    ES = 1;

    TA_OPEN();
    WDCON |= 0x07;                      /* 1.6 s, if CONFIG4 enables it */
    EA = 1;
}

void main(void)
{
    uint8_t done = 0, idle;

    chip_init();
#ifdef BOOTLOADER
    wdt_feed();
    boot_init(handoff_take());
#else
    app_init(FW_VERSION);
#endif
    for (;;) {
        /* one byte and one tick per turn, so neither starves the other */
        idle = 1;
        if (rx_head != rx_tail) {
            core_rx(rxq[rx_tail]);
            rx_tail = (rx_tail + 1) & (RXQ_SIZE - 1);
            idle = 0;
        }
        if (ticks != done) {
            done++;
            core_tick();
            wdt_feed();                 /* only here: a stopped tick ends the feeding */
            idle = 0;
        }
        /* Sleep until the next interrupt. The N76E003 also clears the watchdog
         * going in and coming out (its datasheet 11.1), so there a stopped
         * tick resets it only once the UART is quiet too */
        if (idle)
            PCON |= PCON_IDL;
    }
}
