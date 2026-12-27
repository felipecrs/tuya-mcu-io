#!/usr/bin/env python3
"""Make an MCU image (application + footer, see core/boot.h).

  mkimage.py CONFIG_H VERSION OUT.bin [--code app.bin] [--manifest manifest.json]

Without --code the application is filler, which is all the simulator needs.
--manifest also writes the release manifest that tuya_mcu_dfu reads.
"""
import argparse
import binascii
import hashlib
import json
import random
import re
import struct
from pathlib import Path


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("config", type=Path, help="the target's config.h (IMAGE_MAGIC)")
    ap.add_argument("version")
    ap.add_argument("out", type=Path)
    ap.add_argument("--code", type=Path)
    ap.add_argument("--manifest", type=Path)
    ap.add_argument("--programmer", type=Path, help="write the flash as a programmer needs it: with the record")
    a = ap.parse_args()

    config = a.config.read_text()

    def define(name, value):
        found = re.search(rf"#define\s+{name}\s+{value}", config)
        if not found:
            ap.error(f"{a.config}: no #define {name} with a plain value")
        return found.group(1)

    number = r"(0x[0-9a-fA-F]+|\d+)[uUlL]*\s"
    magic = define("IMAGE_MAGIC", r'"(.{4})"')
    region = int(define("APP_REGION_SIZE", number), 0)
    # the region's last page is the pin map's (core/map.h): an update leaves it
    room = region - int(define("FLASH_PAGE_SIZE", number), 0)
    if len(a.version.encode()) > 15:
        ap.error("version is longer than 15 bytes")
    code = a.code.read_bytes() if a.code else random.Random(a.version).randbytes(5000)
    # magic, length, CRC-16/CCITT-FALSE, padding, version
    footer = struct.pack("<4sIH6x16s", magic.encode(), len(code), binascii.crc_hqx(code, 0xFFFF),
                         a.version.encode())
    image = code + footer
    if len(image) > room:
        ap.error(f"the image is {len(image)} bytes, there is room for {room}")
    a.out.write_bytes(image)
    if a.programmer:
        # the record (core/boot.h: the footer's first 12 bytes) in the page after the region
        a.programmer.write_bytes(image.ljust(region, b"\xff") + footer[:12])

    if a.manifest:
        ota = {"path": a.out.name, "md5": hashlib.md5(image).hexdigest(), "size": len(image)}
        a.manifest.write_text(json.dumps({"name": "Tuya MCU I/O", "version": a.version,
                                          "builds": [{"chipFamily": magic, "ota": ota}]}, indent=2) + "\n")


if __name__ == "__main__":
    main()
