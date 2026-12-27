#!/usr/bin/env python3
"""The N76E003 / MS51XB9AE binaries on the emulator of n76e003.py.

  python3 test/test_n76e003.py        (needs sdcc; simulated time, a few minutes)

The test plays the Wi-Fi module: it speaks the serial protocol to the chip,
moves the contact and watches the relay pin and the flash.
"""
import hashlib
import json
import re
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from n76e003 import MS, PowerCut, Chip  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build" / "n76e003"
UNIVERSAL = ROOT / "build" / "n76e003-universal"
REGION = 0x2F80
CONFIRM = REGION + 16
MAP = REGION - 128                      # the pin map's page
# The DY-CK400A bootloader on devices, which updates never change. SDCC 4.5.0
BOOT_SHA256 = "11c96892e840aead98cc999396213ebb51dfacb2fbe704718919d1717030e74d"

CONFIG_H = (ROOT / "ports/n76e003/config.h").read_text()
CHIP_H = (ROOT / "ports/n76e003/chip.h").read_text()
ICP = json.loads((ROOT / "ports/n76e003/icp-config.json").read_text())


def setting(name):
    """A number from the port's config.h, so that moving a pin moves the test"""
    return int(re.search(rf"#define\s+{name}\s+(\d+)", CONFIG_H).group(1))


RELAY = setting("RELAY_PORT"), setting("RELAY_BIT"), setting("RELAY_ON_LEVEL")
CONTACT = setting("CONTACT_PORT"), setting("CONTACT_BIT")
OPEN = setting("CONTACT_OPEN_LEVEL")

HEARTBEAT, PRODUCT, CONF, WIFI, DELIVER, REPORT, QUERY, OTA_START, OTA_DATA = 0, 1, 2, 3, 6, 7, 8, 10, 11
# core/map.h
KEEP, TRY, CORRUPT, REFUSED = 0x01, 0x81, 0x00, 0xEE
OUT, LOW, PULL, SAFE = 1, 2, 4, 8
DEFAULT = (KEEP, RELAY[0] << 4 | RELAY[1], OUT | (0 if RELAY[2] else LOW), 0, 10,
           CONTACT[0] << 4 | CONTACT[1], PULL | (0 if OPEN else LOW), 0, 0)


def map_dp(*m):
    """The pin map datapoint"""
    return bytes([200, 0, 0, len(m), *m])


class Module:
    """The other end of the UART"""

    def __init__(self, chip):
        self.chip, self.pos = chip, 0

    def send(self, cmd, data=b""):
        frame = bytes([0x55, 0xAA, 0, cmd, len(data) >> 8, len(data) & 0xFF]) + data
        self.chip.rx_queue += frame + bytes([sum(frame) & 0xFF])

    def frames(self):
        """The whole frames the chip has sent since the last call"""
        out, tx = [], self.chip.tx
        while len(tx) - self.pos >= 7:
            head = tx[self.pos:self.pos + 6]
            assert head[:3] == b"\x55\xaa\x03", f"not a frame: {bytes(tx[self.pos:]).hex()}"
            end = self.pos + 7 + (head[4] << 8 | head[5])
            if len(tx) < end:
                break
            assert sum(tx[self.pos:end - 1]) & 0xFF == tx[end - 1], "bad checksum"
            out.append((head[3], bytes(tx[self.pos + 6:end - 1])))
            self.pos = end
        return out

    def expect(self, cmd, ms=2000):
        """Run until the chip sends this command; its data"""
        seen = []
        for _ in range(int(ms // 5)):
            self.chip.run(5)
            for got, data in self.frames():
                if got == cmd:
                    return data
                seen.append((got, data.hex()))
        raise AssertionError(f"no frame {cmd:#x} within {ms} ms, got {seen}")

    def ask(self, cmd, data=b"", reply=None, ms=2000):
        self.send(cmd, data)
        return self.expect(cmd if reply is None else reply, ms)

    def version(self):
        return self.ask(PRODUCT).decode().split('"v":"')[1].split('"')[0]

    def reports(self, cmd, data=b""):
        """Send; the datapoint reports up to the pin map's, which comes last"""
        self.send(cmd, data)
        out = []
        while not out or out[-1][0] != 200:
            out.append(self.expect(REPORT))
        return out

    def set_map(self, *m):
        return self.reports(DELIVER, map_dp(*m))

    def hello(self):
        """The module's init, as ESPHome's tuya: does it"""
        self.ask(HEARTBEAT)
        version = self.version()
        self.ask(CONF)
        self.send(WIFI, b"\x04")
        self.reports(QUERY)
        return version

    def live(self, ms):
        """Time passes, with heartbeats; what the chip sent"""
        out = []
        while ms > 0:
            self.send(HEARTBEAT)
            step = min(ms, 15000)
            self.chip.run(step)
            out += self.frames()
            ms -= step
        return out

    def update(self, image):
        assert self.ask(OTA_START, len(image).to_bytes(4, "big"), ms=3000) == b"\x00"
        for off in range(0, len(image), 256):
            self.ask(OTA_DATA, off.to_bytes(4, "big") + image[off:off + 256], ms=3000)
        self.ask(OTA_DATA, len(image).to_bytes(4, "big"), ms=3000)
        self.chip.run(1500)             # the new application's start


def dp(n, value):
    return bytes([n, 1, 0, 1, value])


def relay_on_times(chip):
    """(start, length) in ms of each time the relay pin could drive"""
    log = chip.relay_log
    return [(t, log[i + 1][0] - t if i + 1 < len(log) else None) for i, (t, on) in enumerate(log) if on]


def build(version, *variant):
    done = subprocess.run(["bash", str(ROOT / "ports/n76e003/build.sh"), version, *variant],
                          capture_output=True, text=True)
    if done.returncode:
        sys.exit(done.stdout + done.stderr)


def mkimage(version, code):
    """tools/mkimage.py on an update image with this code; the finished process"""
    path, config = BUILD / f"code-{version}.bin", BUILD / "config-and-chip.h"
    path.write_bytes(code)
    config.write_text(CONFIG_H + CHIP_H)
    return subprocess.run([sys.executable, str(ROOT / "tools/mkimage.py"), str(config), version,
                           str(BUILD / f"update-{version}.bin"), "--code", str(path)],
                          capture_output=True, text=True)


def image(version, code):
    """An update image with this code"""
    done = mkimage(version, code)
    assert done.returncode == 0, done.stdout + done.stderr
    return (BUILD / f"update-{version}.bin").read_bytes()


def analyze(*args):
    """What tools/analyze51.py prints, run in the build folder"""
    done = subprocess.run([sys.executable, "-I", str(ROOT / "tools/analyze51.py"), *args],
                          cwd=BUILD, capture_output=True, text=True)
    assert done.returncode == 0, done.stdout + done.stderr
    return done.stdout


def step(text):
    print(f"== {text}", flush=True)


def main():
    step("the config bytes are the ones the emulator stands for")
    # the whole file, because build.sh writes its bytes into the whole-chip images:
    # change one and the bytes there and below must follow
    assert ICP == {"lock": False, "boot_from_ldrom": True, "ldrom_size": 4096, "OCD_enable": False,
                   "brownout_detect": True, "brownout_reset": True, "brownout_voltage": 2.7,
                   "brownout_inhibits_IAP": True, "WDT_enable": True, "WDT_keep_active": True}

    step("build 1.1.0, then 1.0.0")
    build("1.1.0")
    new = (BUILD / "update.bin").read_bytes()
    build("1.0.0")
    boot, factory = (BUILD / "boot.bin").read_bytes(), (BUILD / "aprom.bin").read_bytes()
    step("the DY-CK400A bootloader is byte for byte the one on devices")
    assert hashlib.sha256(boot).hexdigest() == BOOT_SHA256, "an update over the air cannot change it"
    step("the whole-chip images hold the same: APROM, 4 KB LDROM, config bytes")
    for name, kb in (("full-n76e003.bin", 18), ("full-ms51.bin", 16)):
        full, ldrom = (BUILD / name).read_bytes(), (kb - 4) * 1024
        assert len(full) == kb * 1024 + 5, name
        assert full[:ldrom] == factory.ljust(ldrom, b"\xff"), name
        assert full[ldrom:-5] == boot.ljust(4096, b"\xff"), name
        # what nuvoprogpy makes of icp-config.json; the README explains each byte
        assert full[-5:] == bytes.fromhex("7ffbefff0f"), name
    step("tools/analyze51.py reads these images as they are, from two files or one dump")
    assert analyze("--selftest") == "selftest ok\n"
    two, one = analyze("aprom.bin", "boot.bin"), analyze("full-n76e003.bin")
    assert "programmer dump: config 7f fb ef ff 0f, not locked, LDROM 4 KB" in one
    assert two.split("==== verdict")[1] == one.split("==== verdict")[1]
    assert "LDROM not given" in analyze("aprom.bin")
    blank = BUILD / "blank.bin"
    for config, locked in (("7ffbefff0f", False), ("7dfbefff0f", True)):    # CONFIG0 bit 1: lock
        blank.write_bytes(b"\xff" * (18 << 10) + bytes.fromhex(config))
        out = analyze("blank.bin")
        assert "nothing to analyse" in out and ("LOCKED" in out) == locked, out
    assert "LDROM: handles 0x0a and 0x0b" in one and "LDROM holds a serial bootloader" in one
    assert "command 0x0a MCU UPDATE start   -> reset into LDROM" in two
    chips = []

    def fresh(aprom=factory):
        chip = Chip(boot, aprom, relay=RELAY)
        chip.external[CONTACT] = 1 - OPEN   # gate closed
        chips.append(chip)
        return chip, Module(chip)

    step("power on a freshly programmed chip")
    chip, module = fresh()
    chip.run(1000)
    assert [(cause, bank) for _, cause, bank in chip.resets] == [("power on", "boot"), ("software", "app")]
    assert module.hello() == "1.0.0"
    assert b'"p":"ck400a_io"' in module.ask(PRODUCT)
    # a chip that never got a map drives and reads what the release before it did
    assert module.reports(QUERY) == [dp(1, 0) + dp(101, 0), map_dp(*DEFAULT)]
    assert chip.input_only(0, 2) and chip.input_only(1, 6), "the programming pins are left alone"
    assert relay_on_times(chip) == [], "the relay stayed off through both starts"
    assert chip.touched == {RELAY[:2], CONTACT} and chip.flash[MAP] == 0xFF

    step("the contact opens and closes")
    for level, is_open in ((OPEN, 1), (1 - OPEN, 0)):
        chip.external[CONTACT] = level
        assert module.expect(REPORT, 100) == dp(101, is_open)

    step("switch the relay on: it goes off after 1000 ms")
    assert module.ask(DELIVER, dp(1, 1), reply=REPORT) == dp(1, 1)
    assert module.expect(REPORT, 1500) == dp(1, 0)
    (start, length), = relay_on_times(chip)
    print(f"   on for {length:.1f} ms")
    assert 990 <= length <= 1010

    step("the release is confirmed 60 s after the module's datapoint query")
    assert chip.flash[CONFIRM] == 0xFF
    module.live(45_000)
    assert chip.flash[CONFIRM] == 0xFF
    module.live(30_000)
    assert chip.flash[CONFIRM] == 0x00

    step("an update that does not fit is refused")
    resets = len(chip.resets)
    module.send(OTA_START, (REGION + 1).to_bytes(4, "big"))
    chip.run(500)
    assert len(chip.resets) == resets and module.version() == "1.0.0"

    step("update to 1.1.0 over the serial line, the relay on as it starts")
    module.ask(DELIVER, dp(1, 1), reply=REPORT)
    module.update(new)
    assert module.hello() == "1.1.0"
    assert len(relay_on_times(chip)) == 2 and relay_on_times(chip)[-1][1] < 100, "switched off for the update"
    assert chip.rx_lost == 0

    step("a watchdog reset afterwards just starts the application again")
    chip.sfr[0xA8 - 0x80] &= ~0x02          # stop the 1 ms interrupt: nothing feeds the dog
    chip.run(3000)
    assert [(c, b) for _, c, b in chip.resets[-2:]] == [("watchdog", "boot"), ("software", "app")]
    assert module.hello() == "1.1.0"

    step("the module's frames arrive during the flash writes of an update")
    chip, module = fresh()
    chip.run(1000)
    module.ask(OTA_START, len(new).to_bytes(4, "big"), ms=3000)
    module.send(OTA_DATA, (0).to_bytes(4, "big") + new[:256])
    module.send(HEARTBEAT)                  # right behind the packet: eaten by the erase
    module.expect(OTA_DATA)
    print(f"   {chip.rx_lost} bytes of the heartbeat lost, the chip goes on")
    chip.run(500)
    for off in range(256, len(new), 256):
        module.ask(OTA_DATA, off.to_bytes(4, "big") + new[off:off + 256])
    module.ask(OTA_DATA, len(new).to_bytes(4, "big"))
    chip.run(1500)
    assert module.hello() == "1.1.0"

    step("power cut in the middle of an update")
    chip, module = fresh()
    chip.run(1000)
    chip.cut_after = len(new) // 2
    try:
        module.update(new)
        raise AssertionError("the power was not cut")
    except PowerCut:
        chip.power_cycle()
    module.pos = len(chip.tx)
    chip.run(20_000)
    assert chip.resets[-1][1:] == ("power on", "boot"), "stays in the bootloader"
    module.pos = len(chip.tx)
    assert module.version() == "0.0.0"
    assert module.ask(HEARTBEAT) in (b"\x00", b"\x01")
    assert module.expect(REPORT) == dp(1, 0)
    module.update(new)
    assert module.hello() == "1.1.0"
    assert relay_on_times(chip) == []

    step("the largest update the chip takes, with a map stored: the map survives")
    code = (BUILD / "app.bin").read_bytes()
    big = image("9.9.9", code + bytes(i & 0xFF for i in range(MAP - 32 - len(code))))
    assert len(big) == MAP
    assert mkimage("9.9.8", code + bytes(MAP - 31 - len(code))).returncode != 0, "one byte more is refused"
    chip, module = fresh()
    chip.run(1000)
    other = (KEEP, 0x13, OUT, 0, 0, 0x11, PULL, 0, 0)
    assert module.set_map(*other)[-1] == map_dp(*other)
    chip.wdt_worst = 0
    module.update(big)
    assert chip.resets[-1][1:] == ("software", "app") and module.hello() == "1.0.0"
    assert module.reports(QUERY)[-1] == map_dp(*other)
    print(f"   longest time without feeding the watchdog: {chip.wdt_worst / MS:.0f} ms (it bites after 1213 ms)")
    assert chip.wdt_worst < 900 * MS

    step("a release the module never hears: back to the bootloader after 90 s")
    chip, module = fresh()
    chip.run(1000)
    chip.run(92_000)
    assert [(c, b) for _, c, b in chip.resets[2:]] == [("software", "boot"), ("software", "app")]
    assert chip.flash[CONFIRM] == 0xFF

    step("a map over the wire: the old pins are let go, the new ones work, stored")
    chip, module = fresh()
    chip.run(1000)
    module.hello()
    module.ask(DELIVER, dp(1, 1), reply=REPORT)
    assert chip.drives(*RELAY[:2]) == RELAY[2]
    #   P1.3 open drain, on = low; P0.4 push-pull, on while silent; P1.1 a button
    new_map = (KEEP, 0x13, OUT | LOW | PULL, 0, 0, 0x04, OUT | SAFE, 0, 0, 0x11, PULL | LOW, 0, 0)
    assert module.set_map(*new_map) == [dp(1, 0), dp(1, 0) + dp(2, 0) + dp(101, 0), map_dp(*new_map)]
    assert chip.input_only(*RELAY[:2]) and chip.input_only(*CONTACT), "the old pins are let go"
    assert chip.drives(1, 3) is None and chip.drives(0, 4) == 0
    assert module.ask(DELIVER, dp(1, 1), reply=REPORT) == dp(1, 1) and chip.drives(1, 3) == 0
    assert module.ask(DELIVER, dp(2, 1), reply=REPORT) == dp(2, 1) and chip.drives(0, 4) == 1
    chip.external[1, 1] = 0
    assert module.expect(REPORT, 100) == dp(101, 1)
    stored = bytes(chip.flash[MAP:MAP + 128])
    assert stored[0] == len(new_map) and stored[1:1 + len(new_map)] == bytes(new_map)
    chip.power_cycle()
    module.pos = len(chip.tx)
    chip.run(1000)
    assert module.hello() == "1.0.0" and module.reports(QUERY)[-1] == map_dp(*new_map)
    assert chip.drives(1, 3) is None and chip.drives(0, 4) == 0 and chip.input_only(*RELAY[:2])

    step("the module goes silent: each output takes its safe state")
    module.ask(DELIVER, dp(1, 1), reply=REPORT)
    chip.run(36_000)
    assert chip.drives(1, 3) is None and chip.drives(0, 4) == 1
    module.live(500)                        # heard again: take the reports it sends

    step("a map with a UART, programming or reset pin is refused, the one in use stays")
    for pin in (0x02, 0x06, 0x07, 0x16, 0x20, 0x30):
        module.send(DELIVER, map_dp(KEEP, pin, OUT, 0, 0))
        assert module.expect(REPORT) == map_dp(REFUSED), hex(pin)
    assert bytes(chip.flash[MAP:MAP + 128]) == stored and module.reports(QUERY)[-1] == map_dp(*new_map)
    assert not chip.touched & {(0, 2), (1, 6)}

    step("a map on trial: not stored, and no output on for more than 2 s")
    module.set_map(TRY, 0x17, OUT, 0, 0)
    assert bytes(chip.flash[MAP:MAP + 128]) == stored
    assert chip.input_only(1, 7), "off drives nothing on trial"
    module.ask(DELIVER, dp(1, 1), reply=REPORT)
    start = chip.now
    assert module.expect(REPORT, 3000) == dp(1, 0) and chip.input_only(1, 7)
    print(f"   off after {(chip.now - start) / MS:.0f} ms")
    assert 1900 <= (chip.now - start) / MS <= 2100

    step("something else holds an output at the other level: it is let go")
    module.set_map(*DEFAULT)
    module.ask(DELIVER, dp(1, 1), reply=REPORT)
    chip.forced[RELAY[:2]] = 1 - RELAY[2]
    assert module.expect(REPORT, 100) == dp(1, 0)
    assert chip.input_only(*RELAY[:2])
    del chip.forced[RELAY[:2]]

    step("a stored map that does not check out: nothing is driven")
    chip.flash[MAP + 2] ^= 1
    chip.power_cycle()
    module.pos = len(chip.tx)
    chip.run(1000)
    module.hello()
    assert module.reports(QUERY) == [map_dp(CORRUPT)]
    module.send(DELIVER, dp(1, 1))
    assert module.expect(REPORT) == map_dp(CORRUPT)
    assert all(chip.input_only(p, b) for p in (0, 1) for b in range(8) if (p, b) not in ((0, 6), (0, 7)))

    step("the universal build: neither image touches a pin until a map says so")
    build("1.0.0", "universal")
    chip = Chip((UNIVERSAL / "boot.bin").read_bytes(), (UNIVERSAL / "aprom.bin").read_bytes(), relay=RELAY)
    chips.append(chip)
    module = Module(chip)
    chip.run(1000)
    assert module.hello() == "1.0.0" and b'"p":"n76e003_io"' in module.ask(PRODUCT)
    assert module.reports(QUERY) == [map_dp(KEEP)]
    module.send(DELIVER, dp(1, 1))
    assert module.expect(REPORT) == map_dp(KEEP)
    module.update((UNIVERSAL / "update.bin").read_bytes())      # the bootloader too
    assert module.hello() == "1.0.0"
    assert chip.touched == set(), chip.touched
    one = (KEEP, 0x13, OUT, 0, 0)
    assert module.set_map(*one) == [dp(1, 0), map_dp(*one)]
    assert chip.touched == {(1, 3)}

    bites = [c for chip in chips for _, c, _ in chip.resets if c == "watchdog"]
    assert len(bites) == 1, "only the one provoked"
    print(f"\nPASS (the stack pointer got to {max(c.sp_max for c in chips):#04x}; IRAM ends at 0xff)")


if __name__ == "__main__":
    main()
