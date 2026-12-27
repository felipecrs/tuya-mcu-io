#!/usr/bin/env bash
# The one command: core tests, then ESPHome (host platform) against the
# simulated MCU. On Linux: ./test.sh. On Windows, a login shell so that uv is
# found: wsl --exec bash -lc ./test.sh
# Needs gcc, socat, uv and the OpenSSL headers (libssl-dev).
set -euo pipefail
cd "$(dirname "$0")"

# The newest release the whole test has passed on. ESPHOME_SPEC replaces it with
# any pip requirement (CI passes the latest release and the dev branch)
ESPHOME=${ESPHOME_SPEC:-esphome==${ESPHOME_VERSION:-2026.12.2}}
# ESPHome's build tree, on the Linux filesystem: far faster than /mnt/...
export ESPHOME_DATA_DIR=${ESPHOME_DATA_DIR:-$HOME/.cache/tuya-mcu-io}
CFLAGS="-std=c99 -Wall -Wextra -Werror -pedantic -O2 -Icore -Isim"

echo "== core tests"
mkdir -p build
gcc $CFLAGS -g -fsanitize=address,undefined -fno-sanitize-recover=all \
  test/test_core.c core/*.c -o build/test_core
build/test_core

echo "== build the simulated MCU, its images and ESPHome ($ESPHOME)"
gcc $CFLAGS -D_DEFAULT_SOURCE sim/sim.c core/*.c -o build/mcu_sim
python3 tools/mkimage.py sim/config.h 1.0.0 build/app-1.0.0.bin
python3 tools/mkimage.py sim/config.h 1.1.0 build/app-1.1.0.bin --manifest build/manifest.json
compile() {                             # any -s KEY VALUE for host.yaml
  uvx --from "$ESPHOME" esphome "$@" compile esphome/host.yaml > build/compile.log 2>&1 ||
    { tail -30 build/compile.log; exit 1; }
}
e2e() {
  uv run -q --no-project --with "$ESPHOME" python test/e2e.py "$@" \
    "$ESPHOME_DATA_DIR/build/tuya-mcu-io-host/.pioenvs/tuya-mcu-io-host/program"
}

compile
e2e
compile -s pin_map ""                   # as dy-ck400a.yaml leaves it
e2e --empty-map
