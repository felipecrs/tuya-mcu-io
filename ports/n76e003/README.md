# N76E003 / MS51XB9AE port

For the Nuvoton [N76E003](https://www.nuvoton.com/products/microcontrollers/8bit-8051-mcus/low-pin-count-8051-series/n76e003/) and its successor [MS51XB9AE](https://www.nuvoton.com/export/resource-files/DS_MS51FB9AE_MS51XB9AE_MS51XB9BE_EN_Rev1.pdf). One image serves both chips, and there are two builds:

- The DY-CK400A garage door opener's: its [pin map](../../docs/pin-map.md) is built in until ESPHome sends another, and its bootloader holds the relay off.
- The universal one, for any other board: neither image touches a pin until ESPHome sends a map.

> [!WARNING]
> This has run on one DY-CK400A, which has opened and closed its gate twice. Read [what was tested](#tested-on-a-real-board), and check your own board with the motor disconnected (step 6 below) before it drives a gate.

## Pins

| What | Pin | In `config.h` | How sure |
| --- | --- | --- | --- |
| Relay | P1.5 (pin 6) | `RELAY_*` | Verified: **Press** clicks it. The pin goes to R11, a 4.7 kΩ resistor |
| Relay on level | high | `RELAY_ON_LEVEL` | Verified |
| Gate contact | P1.0 (pin 7) | `CONTACT_PORT`, `CONTACT_BIT` | Verified. The pin runs under R6 straight to the sensor connector's square pad |
| Gate open level | high | `CONTACT_OPEN_LEVEL` | Verified on the gate, with its own sensor |
| UART to the Wi-Fi module | P0.6 (TXD), P0.7 (RXD), 9600 baud | | Verified: the module talks to the chip |

A pin map may name P0.0, P0.1, P0.3, P0.4, P0.5, P1.0 to P1.5 and P1.7. Not the UART, the programming pins (P0.2, P1.6), reset (P2.0) or P3.0.

Pin numbers in this file are those of the N76E003**AQ20**. The BQ20 and CQ20 packages number their pins differently (their pin 7 is P1.5), so read the marking on the chip.

The relay is on for at most 1 s (`DEFAULT_PIN_MAP`), like the press of a button. To try it on a bare N76E003 board, go by the port names, since other packages number the pins differently: an LED on P1.5, a switch from P1.0 to ground, and an ESPHome board on P0.6/P0.7. Power both from 3.3 V: P0.6 drives the ESP's input as high as the chip's supply.

## Tested on a real board

One DY-CK400A with an N76E003AQ20, on 2026-12-27. On the bench with the gate motor disconnected, running [the release before the pin map](https://github.com/felipecrs/tuya-mcu-io/commit/adb13bc1a94871c0250edb1a3e9dfacbf2cfa148), these worked:

- Flashing `full-n76e003.bin` onto the read-locked chip with a programmer that restores whole chips, which reported it flashed and verified.
- The contact, with the sensor connector's two pins shorted (Closed) and open (Open). It is reported right after power-up, without waiting for a change.
- A press from Home Assistant: the relay clicked, and datapoint 1 read on, then off 1.17 s later (the limit is 1 s).
- Reading the chip back with the programmer. It matched the flashed file except 16 bytes at `0x2F90`, the chip's own confirm and first-start marks.
- Reading the chip with the board on its own USB supply, only GND, DAT, CLK and RST connected and 3V3 unconnected. It read twice in a row, and the opener stayed online.
- An update over Wi-Fi with `tuya_mcu_dfu`.
- The trial: loose power restarted the chip three times in the first minute, which left it in the bootloader (version `0.0.0`, datapoint 1 off, no datapoint 101). **Install** recovered it.

Then, back on its gate, updated over Wi-Fi twice: to the first build with the pin map ([`e28f060`](https://github.com/felipecrs/tuya-mcu-io/commit/e28f06041ce31cc2a2db67516fca1307bb54503e)), and from that one to [`e85783d`](https://github.com/felipecrs/tuya-mcu-io/commit/e85783dd6b4e2085052db6e01f71c5246537a5dc). On both builds:

- The gate did not move during the update. The first update took about 8 s.
- The chip reported its built-in pin map on datapoint 200.
- One open and one close, watched by the owner: datapoint 1 went on, then off after 0.9 to 1.12 s. Driving the relay did not set off the release of a held pin.
- The gate's sensor followed: Contact went on 0.5 to 0.7 s after the first press, and off about 13 s after the second.

Not tested yet: the universal build, the pin finder, a map stored from ESPHome, a held pin, a week of use, a power cut on the real gate or in the middle of an update, the watchdog, brown-out, the MS51XB9AE, flashing with the board on its own USB supply and the Raspberry Pi steps.

## Build

Needs [SDCC](https://sdcc.sourceforge.net/) (tested with 4.5.0) and Python 3.

```sh
./ports/n76e003/build.sh 1.0.0             # DY-CK400A, into build/n76e003
./ports/n76e003/build.sh 1.0.0 universal   # any board, into build/n76e003-universal
```

| File | For |
| --- | --- |
| `full-n76e003.bin`, `full-ms51.bin` | A programmer that restores whole chips: the bootloader, the application and the config bytes, in one file per chip |
| `boot.bin` | The programmer: the bootloader, in the 4 KB LDROM |
| `aprom.bin` | The programmer: the application and its validity record |
| `icp-config.json` | The programmer: the config bytes |
| `update.bin`, `manifest.json` | Updates over the air with [`tuya_mcu_dfu`](../../esphome/components/tuya_mcu_dfu) |

## Config bytes

`icp-config.json` gives these bytes:

| Byte | Value | Meaning |
| --- | --- | --- |
| CONFIG0 | `7F` | Boot from LDROM after every reset except a software reset; reset pin on; not locked; debugger off |
| CONFIG1 | `FB` | 4 KB LDROM |
| CONFIG2 | `EF` | Brown-out reset at 2.7 V, and no flash writes below it (the chip is specified from 2.4 V, and the default 2.2 V is under that) |
| CONFIG3 | `FF` | Unused |
| CONFIG4 | `0F` | Watchdog resets the chip, and keeps running while the CPU sleeps |

The application reaches the bootloader with a software reset that selects LDROM, and the bootloader starts the application with one that selects APROM. Every other reset lands in the bootloader.

The firmware feeds the watchdog once a millisecond, so a hang or a stopped timer resets the chip. The N76E003 also clears it each time the CPU goes to sleep or wakes (the MS51 manual does not say so). On that chip, a stopped timer, which would disable the relay's 1 s limit, resets it only once the serial line is quiet for 1.6 s.

## The ESPHome side

Change the ESPHome config before you flash the chip. One written for the stock MCU does not work with this firmware. Use [the package](../../README.md#use-it-on-a-dy-ck400a), or change yours:

- Remove `datapoint_query: false`, with the borrowed `tuya` component that provides it. A release is trusted only after the module's datapoint query. Without it the chip gives up after three tries of 90 s and stays in its bootloader, every output off, until the config is fixed and you install again.
- A press is `true` on datapoint 1, and the relay lets go after 1 s. The stock MCU pressed on any write.
- The stock MCU's countdown (datapoint 7) does not exist here.

## Flash it with a programmer that restores whole chips

Such a programmer takes one file holding the whole chip: the flash, then the 5 config bytes. The build writes one per chip, because the N76E003 has 18 KB of flash and the MS51XB9AE 16 KB. Don't give it `aprom.bin`, `boot.bin` or the other chip's file. A programmer may write such a file to the application area only and report success. The chip then runs without the bootloader, and the checks at the end still pass.

First do the three checks under [Wiring](#wiring). Then power the board from its own USB supply and connect only GND, DAT, CLK and RST to J1, leaving 3V3 unconnected. This is tested for reading the chip, not for flashing it. On the one board tried, the programmer's 3V3 powered the board, and the flash went through only once the ground wire was disconnected. Don't copy that: the supply current then returns through the signal wires.

1. Read the chip and note which chip the programmer reports. If it is not locked, save the dump on your computer, because it is the only copy of the stock firmware, and [look at it](#look-at-a-stock-dump) before you erase anything. If it is locked, there is nothing to save, and flashing erases the stock firmware for good. The one DY-CK400A read so far, on 2026-12-27, was locked.
2. Check the pins and levels, as in step 3 below. If `config.h` needs a change, build again. Copy `update.bin` and `manifest.json` to your ESPHome folder.
3. Flash `full-n76e003.bin` or `full-ms51.bin`, the one for your chip.
4. Read the chip again. The config bytes, the last 5 of the dump, must be `7F FB EF FF 0F`.
5. Check the board as in step 6 below.

To go back to the stock firmware, flash the dump you saved. A locked chip leaves you none.

## Flash it from a Raspberry Pi 3B+

The programmer is [NuMicro-8051-prog](https://github.com/nikitalita/NuMicro-8051-prog). It uses the libgpiod 1.x API, so use a Raspberry Pi OS based on Debian Bookworm: Trixie ships libgpiod 2, which it does not compile against.

```sh
sudo apt install build-essential git pigpio libgpiod-dev python3-venv
git clone https://github.com/nikitalita/NuMicro-8051-prog
cd NuMicro-8051-prog
git checkout 1093ddfbe65173dd93edfd1894c1e2aeb3c2bcc0
python3 -m venv .venv
.venv/bin/pip install -e .
```

Copy `boot.bin`, `aprom.bin` and `icp-config.json` into that folder.

### Wiring

The Pi's signals are fixed in the programmer's [source](https://github.com/nikitalita/NuMicro-8051-prog/blob/1093ddfbe65173dd93edfd1894c1e2aeb3c2bcc0/nuvo51icp/rpi.c). J1 holes are counted from the square pad: 1 to 5 are 3V3, GND, DAT, CLK and RST, as a read of a real chip confirmed on 2026-12-27.

| Pi header pin | Signal | J1 hole | Chip pin (AQ20) |
| --- | --- | --- | --- |
| 38 (GPIO20) | DAT | 3 | 4, P1.6 |
| 37 (GPIO26) | CLK | 4 | 14, P0.2 |
| 40 (GPIO21) | RST | 5 | 18, P2.0 |
| 39 | GND | 2 | 3 |

Before connecting anything:

1. Disconnect the board from the gate opener and from mains.
2. With a multimeter, check that holes 2 to 5 reach the chip pins above.
3. Power the board and measure the chip's supply (pin 5). The Pi's pins take 3.3 V at most. If the chip runs at 5 V, stop: DAT, CLK and RST then need level shifting, which this guide does not cover.

Don't connect the Pi's 3.3 V pin to a board that has its own supply.

### Steps, in this order

The first two only read the chip. Do not skip them: the stock firmware cannot be downloaded anywhere.

1. Read the chip's ID and config bytes, and keep the whole output:

   ```sh
   .venv/bin/python -m nuvoprogpy.nuvo51icpy -u
   ```

   The device ID should be `0x00003650` (N76E003) or `0x05004B21` (MS51XB9AE). The one DY-CK400A read so far reported `0x3650`, CID `0xFF` and config `79 FB 7B FF FF`: read-locked (CONFIG0 bit 1 is 0), booting from a 4 KB LDROM.

2. If the chip is not locked, save the stock firmware, twice:

   ```sh
   .venv/bin/python -m nuvoprogpy.nuvo51icpy -r stock-a.bin
   .venv/bin/python -m nuvoprogpy.nuvo51icpy -r stock-b.bin
   cmp stock-a.bin stock-b.bin
   cmp stock-a-ldrom.bin stock-b-ldrom.bin
   ```

   A chip with an LDROM gives two files each time, `stock-a.bin` and `stock-a-ldrom.bin`: keep both. `cmp` prints nothing when the reads match. Copy the files off the Pi, and never read into those names again, because the tool empties the file before it reads. The saved config file leaves out the reset pin setting, so keep the raw config bytes from step 1 as well.

   If the chip is locked, there is nothing to save, and writing to it erases the stock firmware for good. Stop here and decide: **every write command of this tool, `-c` alone included, then erases the whole chip without asking.**

3. Check the pins, in case your board differs from the one tested. With a multimeter, check that the sensor connector's square pad reaches pin 7, and find how pin 6 drives the relay. If `config.h` needs other pins or levels (`RELAY_ON_LEVEL`, `CONTACT_OPEN_LEVEL`), change them, build again, and copy the new files to the Pi and to your ESPHome folder.

4. Erase and write:

   ```sh
   .venv/bin/python -m nuvoprogpy.nuvo51icpy -l boot.bin -w aprom.bin -c icp-config.json
   ```

5. Run step 1 again. The config bytes should read `7F FB EF FF 0F`.

6. Disconnect the Pi, leave the gate motor disconnected, and power the board. ESPHome should find product `ck400a_io`, version `1.0.0`. Work the gate's sensor by hand: Contact must read **Closed** with the sensor as it is when the gate is shut, and **Open** otherwise. If it is the other way round or never changes, fix `config.h` and send the new firmware over the air before going on, or **Close** would open a shut gate. Check that the relay clicks only when you press **Press** and lets go after a second. Then connect the gate. If the version shows `0.0.0` instead, the chip restarted too often before the new firmware was confirmed: press **Install** on **MCU firmware**.

To go back to a stock firmware you saved, run `-w stock-a.bin -l stock-a-ldrom.bin -c stock-a-config.json` (leave `-l` out if you got no LDROM file), then run step 1 again. The saved config file drops some bits, the reset pin setting among them. If the config bytes differ from your first reading, restore with a programmer that takes whole-chip images instead: the file is `stock-a.bin`, then `stock-a-ldrom.bin`, then the 5 config bytes you read first.

If step 1 finds no chip, check the wiring. A chip with its reset pin disabled is harder to reach. JesseMcL's [flashing script](https://github.com/JesseMcL/GL-C-301W_ESPHome/blob/83a6a3c/mcu/scripts/pi_flash.py) for such a board has you power it up while the tool keeps retrying. None of this is tested here.

## Look at a stock dump

[`tools/analyze51.py`](../../tools/analyze51.py) reports how a dumped firmware handles updates: whether there is a bootloader, which serial commands reach it and what erases flash. It only reads the file. Give it the whole-chip dump, or the two files the Raspberry Pi tool saves:

```sh
python3 -I tools/analyze51.py dump.bin
python3 -I tools/analyze51.py stock-a.bin stock-a-ldrom.bin
```

It decodes instructions without running them and misses what it cannot follow, so confirm its answer in a decompiler before you rely on it.

## Test

```sh
python3 test/test_n76e003.py
```

It builds both variants and runs them on an emulated chip, playing the Wi-Fi module: pin maps and their safety rules, relay and its 1 s limit, contact, confirmation, updates (the largest one and one cut off by a power loss), the watchdog and the fallback to the bootloader. About a minute.

The emulator follows the datasheet, so the test cannot find what the datasheet gets wrong or what I read wrong into both. [Tested on a real board](#tested-on-a-real-board) lists what has run on a chip.

## Where the chip details come from

- [N76E003 datasheet](https://www.nuvoton.com/export/resource-files/DS_N76E003_EN_Rev1.10.pdf), rev 1.10
- [MS51 16K datasheet](https://www.nuvoton.com/export/resource-files/DS_MS51FB9AE_MS51XB9AE_MS51XB9BE_EN_Rev1.pdf), rev 1.03, and [technical reference manual](https://www.nuvoton.com/export/resource-files/TRM_MS51FB9AE_MS51XB9AE_MS51XB9BE_EN_Rev1.03.pdf), rev 1.03

The MS51XB9AE differs in ways the build allows for: 16 KB of flash instead of 18 KB (so 12 KB for the application), 1 KB of XRAM instead of 768 bytes (the build uses the smaller), and another device ID. The registers, flash commands and reset behaviour the port relies on are the same. Its port 3 registers sit elsewhere, so the port uses ports 0 and 1 only.
