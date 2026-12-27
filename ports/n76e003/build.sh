#!/usr/bin/env bash
# Build the N76E003 / MS51XB9AE images into build/n76e003:
#
#   ./ports/n76e003/build.sh VERSION
#
# full-n76e003.bin and full-ms51.bin (the whole chip), or boot.bin (LDROM),
# aprom.bin (APROM) and icp-config.json, are for a programmer; update.bin and
# manifest.json are what tuya_mcu_dfu installs over the air.
# Needs sdcc and python3 (Debian/Ubuntu: apt install sdcc python3).
set -euo pipefail
cd "$(dirname "$0")/../.."

VERSION=${1:?usage: build.sh VERSION}
[[ $VERSION =~ ^[0-9A-Za-z._+-]{1,15}$ ]] || { echo "bad version: $VERSION" >&2; exit 1; }
PORT=ports/n76e003
OUT=build/n76e003
# the last 8 bytes of XRAM carry the application's request to the bootloader
MEM="-mmcs51 --model-small --iram-size 256 --xram-size 0x2F8"

image() {   # NAME CORE_SOURCE CODE_SIZE FLAG
    local name=$1 core=$2 size=$3 flag=$4 src rel rels=()

    mkdir -p "$OUT/$name"
    for src in "$PORT/port.c" core/link.c "core/$core"; do   # main() first
        rel=$OUT/$name/$(basename "$src" .c).rel
        sdcc $MEM --opt-code-size "$flag" "-I$PORT" -Icore -c "$src" -o "$rel"
        rels+=("$rel")
    done
    sdcc $MEM --code-size "$size" "${rels[@]}" -o "$OUT/$name/$name.ihx"
    makebin -p "$OUT/$name/$name.ihx" "$OUT/$name.bin"
    if (($(wc -c < "$OUT/$name.bin") > size)); then
        echo "$name is larger than $size bytes" >&2
        exit 1
    fi
}

image boot boot.c 4096 -DBOOTLOADER
image app app.c 0x2F60 "-DFW_VERSION=\"$VERSION\""
python3 tools/mkimage.py "$PORT/config.h" "$VERSION" "$OUT/update.bin" \
    --code "$OUT/app.bin" --manifest "$OUT/manifest.json" --programmer "$OUT/aprom.bin"
cp "$PORT/icp-config.json" "$OUT/"
# Whole-chip images, for programmers that restore full dumps: the APROM, the
# 4 KB LDROM, then CONFIG0..4 as icp-config.json means them (README)
python3 - "$OUT" <<'PY'
import pathlib
import sys

out = pathlib.Path(sys.argv[1])
aprom, boot = (out / "aprom.bin").read_bytes(), (out / "boot.bin").read_bytes()
for name, kb in (("full-n76e003.bin", 18), ("full-ms51.bin", 16)):
    flash = aprom.ljust((kb - 4) * 1024, b"\xff") + boot.ljust(4096, b"\xff")
    (out / name).write_bytes(flash + bytes.fromhex("7ffbefff0f"))
PY
wc -c "$OUT/boot.bin" "$OUT/app.bin" "$OUT/update.bin" "$OUT/aprom.bin" "$OUT"/full-*.bin
