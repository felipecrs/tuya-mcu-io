# Tuya MCU I/O firmware

> [!WARNING]
> This firmware has run on one real device, a DY-CK400A, which has opened and closed its gate once. It has not been through a week of use. See [what was tested](ports/n76e003/README.md#tested-on-a-real-board): the universal build, the pin finder and the latest changes have not run on a chip. Everything else has only run on a PC, against a simulated MCU and an emulator.

Many [Tuya](https://developer.tuya.com/) devices keep their logic in a second chip, the MCU, which the Wi-Fi module only talks to over serial. With [ESPHome](https://esphome.io/) on the module you get whatever that MCU chooses to expose. This firmware reduces the MCU to inputs, outputs and failsafes, so every behaviour is written in ESPHome and MCU updates go over the air.

## What the MCU does

- Outputs and inputs are boolean datapoints of [Tuya's serial protocol](https://developer.tuya.com/en/docs/iot/tuya-cloud-universal-serial-port-access-protocol?id=K9hhi0xxtn9cb) (output n is DP n, input n is DP 100+n), so ESPHome's [`tuya`](https://esphome.io/components/tuya/) switches and binary sensors work unchanged.
- Which pin is which is a [pin map](docs/pin-map.md) that ESPHome sends and the MCU keeps, so a pin changes without rebuilding the firmware.
- Failsafes, per output in the pin map: a maximum on-time, and whether it is on while the module is silent. The MCU enforces both.
- Updates: the bootloader takes Tuya's `0x0A`/`0x0B` upgrade commands and marks the application valid only after its CRC matches. An update cut off after its first data leaves the MCU in the bootloader, which reports every output off and waits for a retry. Cut off earlier, the old application runs again. ESPHome sends the image with the [`tuya_mcu_dfu`](https://github.com/JesseMcL/esphome_tuya_mcu_dfu) update entity.
- Recovery: a new release is on trial until it proves itself. The module's datapoint query has to reach it, which takes both serial directions working, and it has to be still hearing the module `CONFIRM_AFTER_MS` later. If it isn't trusted within `CONFIRM_TIMEOUT_MS`, counted from the start and again from the query, the application restarts. Each start of a release on trial counts, and after three the bootloader keeps it out and waits for an update. This is meant to let you replace a release that is deaf or mute, or that hangs or crashes under the watchdog during its trial, without a programmer. The end-to-end test shows it for a deaf release, in the simulator. On the DY-CK400A, loose power restarted the chip three times in the first minute, which left it in the bootloader, and **Install** recovered it.

## Use it on a DY-CK400A

The DY-CK400A garage door opener is the one device with a chip port so far. Read the warning above first, and don't operate the gate from ESPHome or Home Assistant while you do this.

1. Read the chip, and save its stock firmware if it isn't read-locked. The one read so far was locked, and flashing then erases the stock firmware for good. The relay and contact pins and levels in `config.h` work on the one board tested. [ports/n76e003](ports/n76e003/) has the steps.
2. Build the MCU firmware and copy `manifest.json` and `update.bin` from `build/n76e003/` into your ESPHome config folder. ESPHome builds that image into the module's firmware, so after a change to `config.h`, build with a new version number, copy both files and install again.
3. Install this config on the opener's Wi-Fi module. It includes [`dy-ck400a.yaml`](dy-ck400a.yaml) as an ESPHome [package](https://esphome.io/components/packages/):

   ```yaml
   substitutions:
     name: gate
     friendly_name: Gate

   packages:
     board: github://felipecrs/tuya-mcu-io/dy-ck400a.yaml@master

   wifi:
     ssid: !secret wifi_ssid
     password: !secret wifi_password

   api:
     encryption:
       key: !secret api_encryption_key

   ota:
     - id: !extend ota_esphome
       encryption:
   ```

4. Flash the MCU with a programmer, as the port's README describes. Don't press **Install** on **MCU firmware** before that: what the stock firmware does with an update has not been tried.

You get a garage door cover, a **Press** button, the **Contact** sensor and the **MCU firmware** update. **Press** does nothing until the MCU has reported, which the stock firmware does only when the contact changes. The contact reads "open" until the gate is shut, so a second **Close** while it closes presses again and stops the gate. If you go back to the stock MCU firmware, put your old ESPHome config back too.

The relay and the contact are in the MCU firmware itself (`config.h`), so an opener that already runs this firmware needs nothing new after an update. To change them without rebuilding, set `pin_map` ([how](docs/pin-map.md)).

The package needs ESPHome 2026.12 or newer and sets no password or key. Keep the `api` and `ota` lines, or anyone on your network can operate the gate and replace the firmware. If the firmware on the module now has no [API encryption](https://esphome.io/components/api/) or is older than ESPHome 2026.9.0, ESPHome refuses the first over-the-air install: leave the `ota` lines out that one time. There is no fallback access point, so add [`wifi.ap`](https://esphome.io/components/wifi/#access-point-mode) with a password and [`captive_portal`](https://esphome.io/components/captive_portal/) if you want one.

## Use it on another board

For any board whose second chip is an N76E003 or MS51XB9AE. The universal build has only run on the emulator.

1. Build it with `./ports/n76e003/build.sh 1.0.0 universal`, and flash the chip from `build/n76e003-universal/` as the [port's README](ports/n76e003/) describes. Its images touch no pin until a map says so.
2. Read [what a wrong map can do](docs/pin-map.md#what-a-wrong-map-can-do), and disconnect what the board drives.
3. Copy `manifest.json` and `update.bin` into your ESPHome config folder, and install a config like this one on the Wi-Fi module. The `esp8266` and `uart` lines are for a TYWE1S module:

   ```yaml
   packages:
     universal: github://felipecrs/tuya-mcu-io/universal.yaml@master
     finder: github://felipecrs/tuya-mcu-io/pin-finder.yaml@master

   esp8266:
     board: esp_wroom_02

   uart:
     tx_pin: GPIO15
     rx_pin: GPIO13
     baud_rate: 9600

   wifi:
     ssid: !secret wifi_ssid
     password: !secret wifi_password
   ```

4. [Find the pins](docs/pin-map.md#finding-the-pins-of-a-board) on the module's web page, `http://tuya-mcu.local/`. Then write them in `pin_map`, add the entities and remove `finder`. A relay on P1.5 that may stay on for 1 s and a contact on P1.0:

   ```yaml
   substitutions:
     pin_map: "0x15, 0x01, 0, 10, 0x10, 0x04, 0, 0"

   switch:
     - platform: tuya
       name: Relay
       switch_datapoint: 1

   binary_sensor:
     - platform: tuya
       name: Contact
       sensor_datapoint: 101
   ```

Add [API encryption](https://esphome.io/components/api/) and an [OTA password](https://esphome.io/components/ota/esphome/): the package sets neither.

## Run the test

Needs Linux (on Windows, [WSL](https://learn.microsoft.com/en-us/windows/wsl/)) with [GCC](https://gcc.gnu.org/), [socat](http://www.dest-unreach.org/socat/), [uv](https://docs.astral.sh/uv/) and the [OpenSSL](https://www.openssl.org/) headers (`libssl-dev`).

```sh
./test.sh
```

It tests the core in C, then builds ESPHome for its [`host` platform](https://esphome.io/components/host/), which talks to the simulated MCU over a pseudo-terminal. The test drives ESPHome over its native API, as [Home Assistant](https://www.home-assistant.io/) would: it sends a pin map, switches outputs, reads an input change, runs the pin finder, lets the failsafes act, installs an update, cuts power halfway through another one and installs it again, then installs a release that never hears the module and waits for the bootloader to take it back.

## ESPHome version

The update entity needs ESPHome 2026.12 or newer, and `test.sh` uses 2026.12.2. [CI](.github/workflows/ci.yml) also runs it and builds both packages daily with the latest ESPHome release and the `dev` branch. `tuya_mcu_dfu` doesn't build there as published, because [esphome#22291](https://github.com/esphome/esphome/pull/22291) split the `tuya` component, so this repository carries [a patched copy](esphome/components/tuya_mcu_dfu/) until upstream does.

## Porting to a chip

A port provides a `config.h` (see `sim/config.h`) and the functions in `core/hal.h`, which also says how to call the core. The application is `app.c` + `map.c` + `link.c`, the bootloader `boot.c` + `link.c`. The port also has to:

- run the bootloader after every reset, so the starts of a release on trial are counted
- enable the watchdog; without it, getting rid of a release that hangs during its trial takes a few power cycles
- leave the outputs off while the chip is in reset and in the bootloader
- report the same version to `app_init()` as `tools/mkimage.py` writes in the image footer

[`ports/n76e003`](ports/n76e003/) is one such port, for the DY-CK400A garage door opener and for any other board with that chip, with its own build, flashing steps and test. The core also compiles with GCC, with [SDCC](https://sdcc.sourceforge.net/) for [STM8](https://en.wikipedia.org/wiki/STM8), and for [Cortex-M0](https://en.wikipedia.org/wiki/ARM_Cortex-M). Of these, only the N76E003 build has run on a real chip.

An 8051 port has to use SDCC's small memory model, with `#define LINK_DATA_MEM __xdata` in `config.h`. The N76E003 bootloader then takes 3.5 KB of the 4 KB its [Nuvoton](https://www.nuvoton.com/) chip can give it (the LDROM). In the large model it doesn't fit.

## Known limits

- After an update is cut off, ESPHome keeps showing the old version until it restarts, although the MCU is in its bootloader. Install still works.
- A release that passes its trial is trusted from then on. If it hangs later, or works except that it ignores `0x0A`, replacing it takes a programmer.
- A release that the module never gets through to, for example because ESPHome isn't running yet, ends up in the bootloader after three timeouts with every output off. Install it again once the module is there.
- While the MCU is in its bootloader no safe state applies, not even "on". The DY-CK400A's bootloader holds the relay off and reports only datapoint 1 off. The universal bootloader knows no pins and leaves them all floating, so the board's own resistors decide what a relay does.
- An image built for another target replaces the application before the bootloader rejects it. `chip_family` in the ESPHome config makes ESPHome refuse the wrong manifest first.
- Images are checked for corruption and for the target they were built for. They are not signed.

## Credits

Parts of the core and the simulator come from JesseMcL's [GL-C-301W_ESPHome](https://github.com/JesseMcL/GL-C-301W_ESPHome). Updates are sent by their [esphome_tuya_mcu_dfu](https://github.com/JesseMcL/esphome_tuya_mcu_dfu), of which [a patched copy](esphome/components/tuya_mcu_dfu/) is included. Both are [MIT](LICENSE) licensed.
