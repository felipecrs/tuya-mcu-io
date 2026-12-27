#!/usr/bin/env python3
"""ESPHome (host platform) <-> pty <-> simulated MCU, driven over the native
API as Home Assistant drives it. Run by test.sh.

  e2e.py ESPHOME_PROGRAM                  the whole scenario
  e2e.py --empty-map ESPHOME_PROGRAM      one built with an empty pin_map
  e2e.py --old-mcu TTY                    an MCU without the pin map, for the scenario
"""
import asyncio
import os
import re
import subprocess
import sys
import time
from pathlib import Path

from aioesphomeapi import APIClient, UpdateCommand

BUILD = Path(__file__).resolve().parent.parent / "build"
ESP_TTY = "/tmp/tuya-mcu-io-esp"    # uart_port in esphome/host.yaml
MCU_TTY = "/tmp/tuya-mcu-io-mcu"
FLASH = BUILD / "flash.bin"


class Process:
    """A child process whose output lines can be awaited"""

    def __init__(self, tag, show):
        self.tag, self.show = tag, show
        self.lines, self.seen = [], 0
        self.new = asyncio.Event()

    async def start(self, *args, log=None):
        self.proc = await asyncio.create_subprocess_exec(
            *args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        self.log = open(log, "w") if log else None
        self.reader = asyncio.create_task(self._read())
        return self

    async def _read(self):
        async for raw in self.proc.stdout:
            line = re.sub(r"\x1b\[[0-9;]*m", "", raw.decode(errors="replace")).rstrip()
            self.lines.append(line)
            if self.log:
                print(line, file=self.log, flush=True)
            if re.search(self.show, line):
                print(f"  {self.tag} | {line}", flush=True)
            self.new.set()

    async def expect(self, pattern, timeout=10):
        """Wait for a line matching pattern, after the last one expected"""
        async with asyncio.timeout(timeout):
            while True:
                while self.seen < len(self.lines):
                    self.seen += 1
                    if re.search(pattern, self.lines[self.seen - 1]):
                        return
                self.new.clear()
                await self.new.wait()

    def send(self, line):
        self.proc.stdin.write(f"{line}\n".encode())

    async def kill(self):
        if self.proc.returncode is None:
            self.proc.kill()
        await self.proc.wait()
        await self.reader


class Home:
    """What Home Assistant sees"""

    def __init__(self):
        self.client = APIClient("127.0.0.1", 6053)
        self.history = {}           # key -> states, oldest first
        self.new = asyncio.Event()

    async def connect(self):
        async with asyncio.timeout(20):
            while True:
                try:
                    await self.client.connect(login=True, log_errors=False)
                    break
                except Exception:   # not listening yet
                    await asyncio.sleep(0.2)
        entities, _ = await self.client.list_entities_services()
        self.keys = {e.name: e.key for e in entities}
        self.client.subscribe_states(self._on_state)

    def _on_state(self, state):
        self.history.setdefault(state.key, []).append(state)
        self.new.set()

    def mark(self, name):
        return len(self.history.get(self.keys[name], []))

    async def wait(self, name, wanted, timeout=10, since=None):
        """The current state, or with `since` any state after that mark, is wanted"""
        key = self.keys[name]
        async with asyncio.timeout(timeout):
            while True:
                states = self.history.get(key, [])
                for state in states[-1:] if since is None else states[since:]:
                    if wanted(state):
                        return state
                self.new.clear()
                await self.new.wait()

    def switch(self, name, on):
        self.client.switch_command(self.keys[name], on)

    def install(self):
        self.client.update_command(self.keys["MCU firmware"], UpdateCommand.INSTALL)

    def select(self, name, option):
        self.client.select_command(self.keys[name], option)


def is_on(state):
    return state.state


def is_off(state):
    return not state.state


def installed(version):
    return lambda s: s.current_version == version and not s.in_progress


def step(text):
    print(f"\n== {text}", flush=True)


async def mcu(*args):
    return await Process("mcu", r".").start(str(BUILD / "mcu_sim"), MCU_TTY, str(FLASH), *args)


async def esphome(program, log):
    return await Process("esp", r"\[[IWE]\]\[tuya_mcu_dfu|MCU restarted").start(program, log=BUILD / log)


def old_mcu(tty):
    """A Tuya MCU without the pin map, stock or an earlier release of this
    firmware: datapoint 1 is its relay, and datapoint 200 means nothing to it"""
    fd = os.open(tty, os.O_RDWR | os.O_NOCTTY)
    data = bytearray()

    def send(cmd, payload=b""):
        frame = bytes([0x55, 0xAA, 0x03, cmd, 0, len(payload)]) + payload
        os.write(fd, frame + bytes([sum(frame) % 256]))

    while True:
        data += os.read(fd, 256)
        while len(data) > 6 and len(data) >= 7 + (data[4] << 8 | data[5]):
            end = 6 + (data[4] << 8 | data[5])
            cmd, payload = data[3], bytes(data[6:end])
            del data[:end + 1]
            if cmd == 0x00:
                send(0x00, b"\x01")
            elif cmd == 0x01:
                send(0x01, b'{"p":"ck400a_io","v":"1.0.0","m":0}')
            elif cmd == 0x02:
                send(0x02)
                send(0x03)
            elif cmd == 0x03:
                send(0x03)
            elif cmd == 0x06:
                print(f"deliver {payload.hex()}", flush=True)
            if cmd in (0x06, 0x08):                     # datapoints 1 and 101, off
                send(0x07, bytes([1, 1, 0, 1, 0]))
                send(0x07, bytes([101, 1, 0, 1, 1]))


async def empty_map(program, processes):
    """pin-map.yaml with an empty pin_map, as dy-ck400a.yaml leaves it"""
    step("an empty pin_map is not sent: the MCU keeps its own map")
    FLASH.unlink(missing_ok=True)
    sim = processes["sim"] = await mcu("--install", str(BUILD / "app-1.0.0.bin"))
    await sim.expect("APP 1.0.0 running")
    sim.send("pin 10 1")                                # so that a report shows
    home = Home()
    processes["esp"] = await esphome(program, "esphome-empty-map.log")
    await home.connect()
    await home.wait("Input 1", is_on, 30)               # the MCU has reported
    await asyncio.sleep(3)                              # time to answer it
    assert "MAP stored" not in sim.lines
    assert not any("released" in line for line in sim.lines)
    print("  nothing stored, no pin let go")


async def scenario(program, processes):
    home = Home()
    old = str(BUILD / "app-1.0.0.bin")

    step("MCU flashed with 1.0.0, ESPHome connects")
    FLASH.unlink(missing_ok=True)
    sim = processes["sim"] = await mcu("--install", old)
    await sim.expect("APP 1.0.0 running")
    esp = processes["esp"] = await esphome(program, "esphome.log")
    await home.connect()
    state = await home.wait("MCU firmware", installed("1.0.0"), 30)
    print(f"  update entity: installed {state.current_version}, latest {state.latest_version}")
    assert state.latest_version == "1.1.0"

    step("ESPHome sends its pin_map, which has a fourth output, and the MCU keeps it")
    await sim.expect("MAP stored")
    await home.wait("Output 4", is_off)
    home.switch("Output 4", True)
    await sim.expect("pin 13 low")
    await home.wait("Output 4", is_on)
    home.switch("Output 4", False)
    await sim.expect("pin 13 released")

    step("switch output 1 on, then off")
    home.switch("Output 1", True)
    await sim.expect("pin 00 high")
    await home.wait("Output 1", is_on)
    home.switch("Output 1", False)
    await sim.expect("pin 00 low")
    await home.wait("Output 1", is_off)

    step("input 1 changes on the MCU")
    sim.send("pin 10 1")
    await home.wait("Input 1", is_on)
    print("  binary sensor: on")
    sim.send("pin 10 0")
    await home.wait("Input 1", is_off)
    print("  binary sensor: off")

    step("output 2 has a maximum on-time of 3 s")
    mark = home.mark("Output 2")
    home.switch("Output 2", True)
    await sim.expect("pin 01 high")
    start = time.monotonic()
    await sim.expect("pin 01 low", 6)
    elapsed = time.monotonic() - start
    await home.wait("Output 2", is_on, since=mark)
    await home.wait("Output 2", is_off)
    print(f"  off by itself after {elapsed:.1f} s, and the switch shows off")
    assert 2.5 < elapsed < 4

    step("the pin finder reads P1.2, drives it each way, and goes back to pin_map")

    async def finder(name, option, shown):
        mark = home.mark("Pin state")
        home.select(name, option)
        await home.wait("Pin state", lambda s: s.state == shown, since=mark)

    await finder("Pin", "P1.2", "Low")                  # floating
    await finder("Pin mode", "Input with pull-up", "High")
    sim.send("pin 12 0")
    await home.wait("Pin state", lambda s: s.state == "Low")
    sim.send("pin 12 z")
    await home.wait("Pin state", lambda s: s.state == "High")
    for option, level in (("Output low", "low"), ("Output high", "high")):
        await finder("Pin mode", option, f"Driven {level}")
        await sim.expect(f"pin 12 {level}")
        start = time.monotonic()
        await sim.expect("pin 12 released", 4)
        elapsed = time.monotonic() - start
        assert elapsed < 2
        await home.wait("Pin mode", lambda s: s.state == "Input")
        print(f"  driven {level} for {elapsed:.1f} s, then an input again")
    sim.send("pin 12 0")                                # something holds it
    await finder("Pin mode", "Output high", "Held low by the board")
    await sim.expect("pin 12 released")
    print("  held by the board: the MCU let go at once, and the finder says so")
    sim.send("pin 12 z")
    await finder("Pin", "None", "No pin")
    await sim.expect("pin 00 low")                      # the outputs of pin_map again
    await home.wait("Input 1", is_off, 20)
    assert sim.lines.count("MAP stored") == 1           # a trial is not stored

    step("ESPHome restarts while a pin is picked")
    await finder("Pin", "P1.2", "Low")
    await sim.expect("pin 00 released")
    await esp.kill()
    await home.client.disconnect(force=True)
    esp = processes["esp"] = await esphome(program, "esphome-restarted.log")
    home = Home()
    await home.connect()
    await sim.expect("pin 00 low", 30)                  # the stored map again
    await home.wait("Input 1", is_off, 20)
    await home.wait("Output 1", is_off, 20)
    print("  the MCU is back on its stored map")

    step("the MCU restarts on its own, as after a watchdog reset")
    home.switch("Output 1", True)
    await sim.expect("pin 00 high")
    await home.wait("Output 1", is_on)
    await sim.kill()
    sim = processes["sim"] = await mcu()                # same flash
    await sim.expect("APP 1.0.0 running")
    # tuya: notices at its next heartbeat and asks for the datapoints again
    await home.wait("Output 1", is_off, 20)
    print("  the switch shows off again")

    step("install 1.1.0 from the update entity")
    home.install()
    await sim.expect("BOOT update requested")
    await sim.expect("APP 1.1.0 running", 30)
    await home.wait("MCU firmware", installed("1.1.0"), 70)
    print("  update entity: installed 1.1.0")
    await sim.expect("APP confirmed", 25)           # on its first start
    assert not any("APP restarting" in line for line in sim.lines)
    assert "MAP stored" not in sim.lines            # kept over the restart and the update

    step("back to 1.0.0, then lose power halfway through the update")
    await sim.kill()
    sim = processes["sim"] = await mcu("--install", old, "--cut-after", "2500")
    # tuya: notices the restart at its next heartbeat, within 15 s
    await home.wait("MCU firmware", installed("1.0.0"), 40)
    home.switch("Output 1", True)
    await sim.expect("pin 00 high")
    await home.wait("Output 1", is_on)
    mark = home.mark("MCU firmware")
    home.install()
    await sim.expect("POWER CUT", 20)
    assert await sim.proc.wait() == 3
    sim = processes["sim"] = await mcu()                # same flash
    await sim.expect("BOOT no valid app")
    await home.wait("MCU firmware", lambda s: s.in_progress, since=mark)
    await home.wait("MCU firmware", lambda s: not s.in_progress, 60)
    await home.wait("Output 1", is_off, 20)
    assert not any(line.startswith("APP ") for line in sim.lines)
    print("  update failed; the MCU is still in its bootloader, and the switch shows off")

    step("press install again")
    home.install()
    await sim.expect("APP 1.1.0 running", 40)
    await home.wait("MCU firmware", installed("1.1.0"), 70)
    print("  update entity: installed 1.1.0")
    await sim.expect("APP confirmed", 25)
    assert not any("APP restarting" in line for line in sim.lines)
    home.switch("Output 1", True)
    await sim.expect("pin 00 high", 20)

    step("a release that never hears the module: the bootloader takes over by itself")
    await sim.kill()
    sim = processes["sim"] = await mcu("--install", old, "--deaf", "1.1.0")
    await sim.expect("APP confirmed", 40)           # tuya: notices the swap at its next heartbeat
    await home.wait("MCU firmware", installed("1.0.0"), 40)
    await home.wait("Output 1", is_off, 20)         # tuya: has read its datapoints too
    mark = home.mark("MCU firmware")
    home.install()
    await sim.expect("APP 1.1.0 running", 30)
    start = time.monotonic()
    await sim.expect("BOOT not starting an unproven app", 80)
    print(f"  in the bootloader after {time.monotonic() - start:.0f} s, without a power cycle")
    await home.wait("MCU firmware", lambda s: s.in_progress, since=mark)
    await home.wait("MCU firmware", lambda s: not s.in_progress, 40)
    assert sum(line.startswith("APP 1.1.0 running") for line in sim.lines) == 3

    step("power cycle, then install a release that works")
    await sim.kill()
    sim = processes["sim"] = await mcu()            # same flash, and nothing deaf
    await sim.expect("BOOT not starting an unproven app")
    home.install()
    await sim.expect("APP 1.1.0 running", 40)
    await sim.expect("APP confirmed", 40)
    await home.wait("MCU firmware", installed("1.1.0"), 70)
    print("  update entity: installed 1.1.0, confirmed by the module")
    # a write made before tuya: reads the datapoints again is compared with a stale value
    await home.wait("Output 1", is_off, 20)
    home.switch("Output 1", True)
    await sim.expect("pin 00 high", 20)

    step("ESPHome dies with output 1 on")
    await esp.kill()
    start = time.monotonic()
    await sim.expect("pin 00 low", 45)
    elapsed = time.monotonic() - start
    # 35 s after the last frame, which was at most one heartbeat (15 s) earlier
    print(f"  safe state after {elapsed:.0f} s")
    assert 18 < elapsed < 40
    await sim.expect("pin 02 high", 5)              # its safe state is "on"

    step("an MCU without the pin map: the finder never drives datapoint 1")
    await sim.kill()
    await home.client.disconnect(force=True)
    sim = processes["sim"] = await Process("mcu", r"deliver").start(
        sys.executable, __file__, "--old-mcu", MCU_TTY)
    processes["esp"] = await esphome(program, "esphome-old-mcu.log")
    home = Home()
    await home.connect()
    await home.wait("Input 1", is_on, 30)           # this MCU's, so it has reported
    await asyncio.sleep(2)                          # the switches restore their state first
    seen = len(sim.lines)
    home.select("Pin", "P1.3")
    home.select("Pin mode", "Output high")
    await asyncio.sleep(3)
    sent = sim.lines[seen:]
    assert "deliver c8000005811301000a" in sent     # the trial reached it
    assert not any(line.startswith("deliver 01") for line in sent)
    print("  it ignores the trial, and nothing switched datapoint 1")


async def main(run, program):
    links = [Path(ESP_TTY), Path(MCU_TTY)]
    for link in links:
        link.unlink(missing_ok=True)
    socat = subprocess.Popen(["socat", *(f"pty,raw,echo=0,link={link}" for link in links)])
    held, processes = [], {}
    try:
        while not all(link.exists() for link in links):
            await asyncio.sleep(0.05)
        # hold both ends open: socat quits when one closes, and both sides restart
        held = [os.open(link, os.O_RDWR | os.O_NOCTTY) for link in links]
        await run(program, processes)
        print("\nPASS")
    except BaseException:
        for name, process in processes.items():
            print(f"\n--- last output of {name}")
            print("\n".join(process.lines[-40:]))
        print("\nFAIL")
        raise
    finally:
        for process in processes.values():
            await process.kill()
        for fd in held:
            os.close(fd)
        socat.kill()


if __name__ == "__main__":
    if sys.argv[1] == "--old-mcu":
        old_mcu(sys.argv[2])
    elif sys.argv[1] == "--empty-map":
        asyncio.run(main(empty_map, sys.argv[2]))
    else:
        asyncio.run(main(scenario, sys.argv[1]))
