/*
 * The MCU on a PC: the real core on a serial device (one end of a pty pair),
 * with its flash in a file, so it survives a power cut (the process dying).
 *
 *   mcu_sim TTY FLASH_FILE [--install IMAGE] [--cut-after BYTES] [--deaf VERSION]
 *
 *   --install    write IMAGE the way a programmer would, then power on
 *   --cut-after  lose power once BYTES of an update are in flash
 *   --deaf       the release with this version never hears the module
 *
 * "pin 10 1" / "pin 10 0" on stdin makes something outside hold P1.0 at that
 * level, "pin 10 z" lets go.
 * Derived from https://github.com/JesseMcL/GL-C-301W_ESPHome (MIT), see LICENSE.
 */
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "app.h"
#include "boot.h"
#include "hal.h"
#include "map.h"

#define FLASH_SIZE (APP_REGION_SIZE + FLASH_PAGE_SIZE)
#define PIN_COUNT  0x18                 /* ports 0 and 1 */

static int tty;
static uint8_t *flash;
static uint8_t pin_mode[PIN_COUNT], latch[PIN_COUNT];
static int8_t outside[PIN_COUNT];       /* the level held from outside, or -1 */
static enum { MODE_BOOT, MODE_APP } mode;
static int jump_pending;
static long restart_pending = -1;       /* the update size, or 0 */
static long cut_after = -1, written;
static const char *deaf_version;
static int deaf;

/* ---- HAL ------------------------------------------------------------- */
void hal_tx(uint8_t b)
{
    if (write(tty, &b, 1) != 1)
        perror("write");
}

uint8_t hal_pin_ok(uint8_t p)
{
    return p < PIN_COUNT && !(p & 0x08) && p != 0x06 && p != 0x07;     /* the UART */
}

/* What the MCU drives on a pin */
static const char *drives(uint8_t p)
{
    if (pin_mode[p] == HAL_PUSH_PULL)
        return latch[p] ? "high" : "low";
    return pin_mode[p] == HAL_OPEN_DRAIN && !latch[p] ? "low" : "released";
}

static void pin_set(uint8_t p, uint8_t mode_, uint8_t level)
{
    const char *before = drives(p);

    pin_mode[p] = mode_;
    latch[p] = level;
    if (strcmp(before, drives(p)))
        printf("pin %02x %s\n", p, drives(p));
}

void hal_pin_mode(uint8_t p, uint8_t m)
{
    pin_set(p, m, m == HAL_PULLUP ? 1 : latch[p]);
}

void hal_pin_write(uint8_t p, uint8_t level)
{
    pin_set(p, pin_mode[p], level != 0);
}

uint8_t hal_pin_read(uint8_t p)
{
    if (outside[p] >= 0)                /* stronger than the MCU */
        return (uint8_t)outside[p];
    return pin_mode[p] != HAL_FLOAT && latch[p];
}

void hal_restart(uint32_t update_size)
{
    restart_pending = update_size;
}

static void check_range(uint32_t a, uint32_t n)
{
    if (a > FLASH_SIZE || n > FLASH_SIZE - a) {
        printf("BUG: flash access at %u\n", (unsigned)a);
        abort();
    }
}

uint8_t hal_flash_read(uint32_t a)
{
    check_range(a, 1);
    return flash[a];
}

void hal_flash_erase(uint32_t a)
{
    check_range(a, FLASH_PAGE_SIZE);
    memset(flash + a, 0xFF, FLASH_PAGE_SIZE);
}

void hal_flash_write(uint32_t a, const uint8_t *p, uint16_t n)
{
    uint16_t i;

    check_range(a, n);
    if (mode == MODE_APP && a == CONFIRM_ADDR)
        printf("APP confirmed by the module\n");
    if (a == MAP_ADDR && mode == MODE_APP)
        printf("MAP stored\n");
    for (i = 0; i < n; i++) {
        flash[a + i] &= p[i];           /* as flash: only an erase sets bits */
        if (a < APP_REGION_SIZE && ++written == cut_after) {
            printf("POWER CUT after %ld bytes\n", written);
            _exit(3);
        }
    }
}

void hal_jump_app(void)
{
    jump_pending = 1;
}

/* ---- what a reset does ----------------------------------------------- */
static void start_app(void)
{
    /* static: the core keeps the pointer */
    static char version[17];
    uint32_t len = 0;
    int i;

    for (i = 3; i >= 0; i--)
        len = (len << 8) | flash[RECORD_ADDR + FOOTER_OFS_LEN + i];
    memcpy(version, flash + len + FOOTER_OFS_VERSION, 16);
    printf("APP %s running\n", version);
    mode = MODE_APP;
    deaf = deaf_version && !strcmp(version, deaf_version);
    app_init(version);
}

/* A reset turns the pins off and runs the bootloader */
static void reset_chip(uint32_t update_size)
{
    uint8_t i;

    for (i = 0; i < PIN_COUNT; i++)
        pin_set(i, HAL_FLOAT, 1);
    mode = MODE_BOOT;
    if (update_size)
        printf("BOOT update requested, %u bytes\n", (unsigned)update_size);
    boot_init(update_size);
    if (!update_size && !jump_pending)
        printf("BOOT %s, waiting for an update\n",
               boot_app_valid() ? "not starting an unproven app" : "no valid app");
}

/* Reset requests from the core take effect here, between two calls into it */
static void run_pending(void)
{
    if (restart_pending >= 0) {
        uint32_t size = (uint32_t)restart_pending;

        restart_pending = -1;
        if (!size)
            printf("APP restarting: the module has not got through\n");
        reset_chip(size);
    }
    if (jump_pending) {
        jump_pending = 0;
        start_app();
    }
}

/* ---- PC side --------------------------------------------------------- */
static void open_flash(const char *path, const char *image)
{
    int fd = open(path, O_RDWR | O_CREAT, 0644);
    off_t old_size;

    if (fd < 0 || (old_size = lseek(fd, 0, SEEK_END)) < 0 || ftruncate(fd, FLASH_SIZE) < 0) {
        perror(path);
        exit(1);
    }
    flash = mmap(NULL, FLASH_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (flash == MAP_FAILED) {
        perror("mmap");
        exit(1);
    }
    close(fd);
    if (old_size != FLASH_SIZE || image)
        memset(flash, 0xFF, FLASH_SIZE);
    if (image) {
        FILE *f = fopen(image, "rb");
        size_t n = f ? fread(flash, 1, APP_REGION_SIZE, f) : 0;

        if (n <= FOOTER_SIZE || fgetc(f) != EOF) {
            fprintf(stderr, "bad image %s\n", image);
            exit(1);
        }
        fclose(f);
        memcpy(flash + RECORD_ADDR, flash + n - FOOTER_SIZE, RECORD_SIZE);
    }
}

static void open_tty(const char *path)
{
    struct termios tio;

    tty = open(path, O_RDWR | O_NOCTTY);
    if (tty < 0 || tcgetattr(tty, &tio) < 0) {
        perror(path);
        exit(1);
    }
    cfmakeraw(&tio);
    tcsetattr(tty, TCSANOW, &tio);
}

static uint32_t now_ms(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

static void command(const char *line)
{
    unsigned p;
    char level;

    if (sscanf(line, "pin %x %c", &p, &level) == 2 && p < PIN_COUNT &&
        (level == '0' || level == '1' || level == 'z')) {
        outside[p] = level == 'z' ? -1 : (int8_t)(level - '0');
    } else {
        printf("unknown command: %s\n", line);
    }
}

int main(int argc, char **argv)
{
    const char *image = NULL;
    struct pollfd fds[2];
    char line[64];
    size_t line_len = 0;
    uint32_t last;
    int a;

    for (a = 3; a + 1 < argc; a += 2) {
        if (!strcmp(argv[a], "--install"))
            image = argv[a + 1];
        else if (!strcmp(argv[a], "--cut-after"))
            cut_after = atol(argv[a + 1]);
        else if (!strcmp(argv[a], "--deaf"))
            deaf_version = argv[a + 1];
        else
            break;
    }
    if (argc < 3 || a != argc) {
        fprintf(stderr, "usage: %s TTY FLASH_FILE [--install IMAGE] [--cut-after BYTES] [--deaf VERSION]\n",
                argv[0]);
        return 2;
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    memset(outside, -1, sizeof outside);
    open_flash(argv[2], image);
    open_tty(argv[1]);
    last = now_ms();
    reset_chip(0);                      /* power on */
    run_pending();

    fds[0].fd = tty;
    fds[1].fd = STDIN_FILENO;
    fds[0].events = fds[1].events = POLLIN;
    for (;;) {
        uint8_t buf[256];
        ssize_t n, i;

        if (poll(fds, 2, 1) < 0) {
            perror("poll");
            return 1;
        }
        if (fds[0].revents) {
            n = read(tty, buf, sizeof buf);
            if (n <= 0)
                return 0;               /* the other end is gone */
            for (i = 0; i < n; i++) {
                if (mode == MODE_BOOT)
                    boot_rx(buf[i]);
                else if (!deaf)
                    app_rx(buf[i]);
                run_pending();
            }
        }
        if (fds[1].revents) {
            char c;

            if (read(STDIN_FILENO, &c, 1) != 1) {
                fds[1].fd = -1;
            } else if (c == '\n') {
                line[line_len] = 0;
                line_len = 0;
                command(line);
            } else if (line_len < sizeof(line) - 1) {
                line[line_len++] = c;
            }
        }
        while (last != now_ms()) {
            last++;
            if (mode == MODE_APP)
                app_tick();
            else
                boot_tick();
            run_pending();
        }
    }
}
