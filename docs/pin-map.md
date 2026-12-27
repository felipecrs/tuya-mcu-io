# The pin map

One firmware runs on any board with the chip. ESPHome sends it a map of which pins are outputs and inputs, with their failsafes, and the MCU keeps that map in flash.

## Sending it

The map is datapoint 200, type raw, on [Tuya's serial protocol](https://developer.tuya.com/en/docs/iot/tuya-cloud-universal-serial-port-access-protocol?id=K9hhi0xxtn9cb), so ESPHome's [`tuya`](https://esphome.io/components/tuya/) component carries it as it is, with no component of our own. [`pin-map.yaml`](../pin-map.yaml) sends `pin_map` whenever the MCU reports another map, unless that is the pin finder's trial. An empty `pin_map` sends nothing, so the MCU keeps the map it has. The DY-CK400A package leaves it empty, so that build's own pins, from `config.h`, stay in charge.

The first byte says what follows:

| Byte | Direction | Meaning |
| --- | --- | --- |
| `0x01` | both | A map to keep. Sent: store it. Reported: the stored or built-in map in use |
| `0x81` | both | A map to try: held in RAM. Sent alone, it ends the trial |
| `0x00` | report | The stored map is corrupt, nothing is driven |
| `0xEE` | report | The map just sent was refused, the one in use did not change |

Then four bytes per pin:

| Byte | Content |
| --- | --- |
| pin | `0x<port><bit>`: `0x15` is P1.5 |
| flags | `0x01` output (else input), `0x02` active low, `0x04` pull-up on an input or open drain on an output, `0x08` on while the module is silent |
| max on-time | two bytes, high first, in 0.1 s. `0` is no limit. Zero for inputs |

The n-th output in the map is datapoint n, the n-th input datapoint 100 + n. So a relay on P1.5 that may stay on for 1 s, and a contact on P1.0 with a pull-up, are `01 15 01 00 0A 10 04 00 00`.

A trial ends, and the stored map is back, when the MCU restarts, gets `81` alone, or is asked for its product, which ESPHome does when it starts.

## Storing it

The map has its own flash page, the last one of the app region: `len | map | CRC-16`. An update only erases the pages its image covers, and `mkimage.py` keeps images below that page, so the map survives updates. It is written only when it differs from the stored one (the flash is good for 100,000 erases).

| The page holds | The MCU uses |
| --- | --- |
| nothing (first byte `0xFF`) | the built-in map if the build has one (DY-CK400A), else nothing |
| a valid map | that map |
| anything else | nothing, and reports `0x00` |

A stored map wins over the built-in one. Once ESPHome has sent a `pin_map`, change the pins there: a change to `config.h` no longer reaches them.

A map is valid if it has the right length, names each pin once, names only pins the port allows, sets no unknown flag, and gives inputs no on-time and no safe state. Stored maps also have to match their CRC.

## Safety rules, all on the MCU

1. Only pins in a valid map are configured. The rest stay as reset leaves them: high impedance.
2. A map cannot name the UART (P0.6, P0.7), the programming pins (P0.2, P1.6), the reset pin (P2.0) or P3.0.
3. A new map first switches every output off and lets go of all pins.
4. Every output has its own maximum on-time, and its state while the module is silent (35 s).
5. A map on trial is limited to 2 s per output. Its outputs drive their pin only while on, and are off while the module is silent.
6. An output pin that reads the other level for 3 ms while the MCU drives it is released and reported off. A load that keeps the pin from reaching its level does that too, such as a transistor's base wired to it without a resistor.

## What a wrong map can do

The [N76E003 datasheet](https://www.nuvoton.com/export/resource-files/DS_N76E003_EN_Rev1.10.pdf) allows 15 mA into a pin and 100 mA into all of them, and says the circuit has to hold them to that, because the chip doesn't. The [MS51XB9AE datasheet](https://www.nuvoton.com/export/resource-files/DS_MS51FB9AE_MS51XB9AE_MS51XB9BE_EN_Rev1.pdf) puts the absolute maximum at 22 mA into a pin and 10 mA out of it.

| The map says | The pin is really | What happens |
| --- | --- | --- |
| output | a button to ground, or another chip's output | A short whenever the two disagree. Rule 6 lets go after 3 ms if the other side wins. It cannot see a driver that the MCU overpowers |
| output | a relay, a motor driver, a gate button | It switches, for as long as the maximum on-time. The MCU can't know what is safe to switch |
| output | the Wi-Fi module's enable, reset or power | The module goes off. From a stored map, that is for good: nothing can send another one, and you flash the chip by wire again. On trial it is back after 1 s, so try a pin before you write it into `pin_map` |
| input, with or without pull-up | anything | Nothing. The pull-up is weak |

So disconnect whatever the board drives before you try pins on it.

The map doesn't cover the bootloader. The DY-CK400A build's drives P1.5 low and pulls P1.0 up at every reset, whatever the map says, and reports only datapoint 1 off while it waits for an update. So don't flash that build on another board. The universal build's bootloader touches no pin.

## Finding the pins of a board

[`pin-finder.yaml`](../pin-finder.yaml) puts three controls on the module's web page, so this works without Home Assistant. It tries one pin at a time, as a map on trial with that pin alone. It is modelled on the pin scanner of [ESPHome-Kickstart](https://github.com/libretiny-eu/esphome-kickstart), which does the same for the pins of a Wi-Fi module.

| Control | What it does |
| --- | --- |
| **Pin** | The pin under test. Picking another lets go of the one before. **None** brings the stored map back |
| **Pin mode** | **Input**, **Input with pull-up**, **Output high** (push-pull) or **Output low** (open drain, it only ever pulls to ground) |
| **Pin state** | **High** or **Low** for an input, **Driven high** or **Driven low** while an output is on. **Held low by the board** (or high) when something else wins and the MCU lets go |

An output is on for 1 s, then **Pin mode** goes back to **Input**. A pin that something else holds keeps its mode, so that **Pin state** can say so: pick **Input** to read it. The MCU enforces the limit: on trial no output stays on for more than 2 s, and the pin is let go when it is off. While a pin is picked, your own entities on datapoints 1 and 101 show that pin. On firmware without the pin map it drives nothing, because it switches datapoint 1 on only after the MCU reports the trial back.

Watch a pin with the pull-up before you drive it. A pin that reads low then is held by something, so don't drive it high. **Output high** is the riskier of the two, because it sources current.

The web page has no password, and it serves every entity of the device, not only the finder's. While it is there, anyone on your network can drive pins, switch your outputs (a gate relay too) or start an MCU update, even with [API encryption](https://esphome.io/components/api/#configuration-variables), which covers only the native API. Remove the finder once `pin_map` is written, or add [`auth`](https://esphome.io/components/web_server/) to `web_server:` in your config.

Later ideas, not built: an adopt button through [`dashboard_import`](https://esphome.io/guides/creators/), and adding this finder to ESPHome-Kickstart, its long-term home.
