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
    a = ap.parse_args()

    magic = re.search(r'#define\s+IMAGE_MAGIC\s+"(.{4})"', a.config.read_text()).group(1)
    if len(a.version.encode()) > 15:
        ap.error("version is longer than 15 bytes")
    code = a.code.read_bytes() if a.code else random.Random(a.version).randbytes(5000)
    # magic, length, CRC-16/CCITT-FALSE, padding, version
    footer = struct.pack("<4sIH6x16s", magic.encode(), len(code), binascii.crc_hqx(code, 0xFFFF),
                         a.version.encode())
    image = code + footer
    a.out.write_bytes(image)

    if a.manifest:
        ota = {"path": a.out.name, "md5": hashlib.md5(image).hexdigest(), "size": len(image)}
        a.manifest.write_text(json.dumps({"name": "Tuya MCU I/O", "version": a.version,
                                          "builds": [{"chipFamily": magic, "ota": ota}]}, indent=2) + "\n")


if __name__ == "__main__":
    main()
