# N76E003 / MS51XB9AE port

For the DY-CK400A garage door opener, whose MCU is a Nuvoton [N76E003](https://www.nuvoton.com/products/microcontrollers/8bit-8051-mcus/low-pin-count-8051-series/n76e003/) or its successor [MS51XB9AE](https://www.nuvoton.com/export/resource-files/DS_MS51FB9AE_MS51XB9AE_MS51XB9BE_EN_Rev1.pdf). One build serves both.

> [!WARNING]
> This has never run on a chip. It is written from the datasheets and has only run on the [emulator](../../test/n76e003.py) in this repository. The board's pins come from a photo, and the gate contact's pin is unknown.

## Pins

| What | Pin | In `config.h` | How sure |
| --- | --- | --- | --- |
| Relay | P1.5 (pin 6 of the 20-pin QFN) | `RELAY_*` | Traced from a photo: goes to a 4.7 kΩ resistor, probably the relay driver |
| Gate contact | P1.7 | `CONTACT_PORT`, `CONTACT_BIT` | A placeholder: the pin is unknown |
| Gate open level | high | `CONTACT_OPEN_LEVEL` | A guess |
| UART to the Wi-Fi module | P0.6 (TXD), P0.7 (RXD), 9600 baud | | Traced from a photo |

The relay is on for at most 1 s (`OUTPUT_MAX_ON_MS`), like the press of a button. To try it on a bare N76E003 board, go by the port names, since other packages number the pins differently: an LED on P1.5, a switch from P1.7 to ground, and an ESPHome board on P0.6/P0.7.

## Build

Needs [SDCC](https://sdcc.sourceforge.net/) (tested with 4.5.0) and Python 3.

```sh
./ports/n76e003/build.sh 1.0.0
```

| File in `build/n76e003/` | For |
| --- | --- |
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

The Pi's signals are fixed in the programmer's [source](https://github.com/nikitalita/NuMicro-8051-prog/blob/1093ddfbe65173dd93edfd1894c1e2aeb3c2bcc0/nuvo51icp/rpi.c). J1 holes are counted from the square pad.

| Pi header pin | Signal | J1 hole | Chip pin (QFN20) |
| --- | --- | --- | --- |
| 38 (GPIO20) | DAT | 3, probably | 4, P1.6 |
| 37 (GPIO26) | CLK | 4 | 14, P0.2 |
| 40 (GPIO21) | RST | 5 | 18, P2.0 |
| 39 | GND | ground, probably 2 | 3 |

Before connecting anything:

1. Disconnect the board from the gate opener and from mains.
2. With a multimeter, check that holes 3 to 5 reach the chip pins above, and find the ground hole.
3. Power the board and measure the chip's supply (pin 5). The Pi's pins take 3.3 V at most, so don't connect them to a chip running at 5 V.

Don't connect the Pi's 3.3 V pin to a board that has its own supply.

### Steps, in this order

The first two only read. Do not skip them: the stock firmware cannot be downloaded anywhere.

1. Read the chip's ID and config bytes, and keep the whole output:

   ```sh
   .venv/bin/python -m nuvoprogpy.nuvo51icpy -u
   ```

   The device ID should be `0x3650` (N76E003) or `0x4B21` (MS51XB9AE).

2. Save the stock firmware:

   ```sh
   .venv/bin/python -m nuvoprogpy.nuvo51icpy -r stock.bin
   ```

   If it says the chip is locked, the firmware cannot be saved. Stop here and decide: **every write command of this tool, `-c` alone included, then erases the whole chip without asking.** The saved config file leaves out the reset pin setting, so keep the raw config bytes from step 1 as well.

3. Erase and write:

   ```sh
   .venv/bin/python -m nuvoprogpy.nuvo51icpy -l boot.bin -w aprom.bin -c icp-config.json
   ```

4. Run step 1 again. The config bytes should read `7F FB EF FF 0F`.

5. Disconnect the Pi and power the board. ESPHome should find product `ck400a_io`, version `1.0.0`.

If step 1 finds no chip, check the wiring. A chip with its reset pin disabled is harder to reach. JesseMcL's [flashing script](https://github.com/JesseMcL/GL-C-301W_ESPHome/blob/83a6a3c/mcu/scripts/pi_flash.py) for such a board has you power it up while the tool keeps retrying. None of this is tested here.

## Test

```sh
python3 test/test_n76e003.py
```

It builds the two images and runs them on an emulated chip, playing the Wi-Fi module: relay and its 1 s limit, contact, confirmation, updates (the largest one and one cut off by a power loss), the watchdog and the fallback to the bootloader. About a minute.

The emulator follows the datasheet, so the test cannot find what the datasheet gets wrong or what I read wrong into both. Still untested: a real chip, its flash and UART timing, brown-out, the programming steps above and every pin of the board.

## Where the chip details come from

- [N76E003 datasheet](https://www.nuvoton.com/export/resource-files/DS_N76E003_EN_Rev1.10.pdf), rev 1.10
- [MS51 16K datasheet](https://www.nuvoton.com/export/resource-files/DS_MS51FB9AE_MS51XB9AE_MS51XB9BE_EN_Rev1.pdf), rev 1.03, and [technical reference manual](https://www.nuvoton.com/export/resource-files/TRM_MS51FB9AE_MS51XB9AE_MS51XB9BE_EN_Rev1.03.pdf), rev 1.03

The MS51XB9AE differs in ways the build allows for: 16 KB of flash instead of 18 KB (so 12 KB for the application), 1 KB of XRAM instead of 768 bytes (the build uses the smaller), and another device ID. The registers, flash commands and reset behaviour the port relies on are the same. Its port 3 registers sit elsewhere, so the port uses ports 0 and 1 only.
