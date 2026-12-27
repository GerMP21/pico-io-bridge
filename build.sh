#!/bin/bash
set -e

BASE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PICO_SDK_DIR="$BASE_DIR/pico-sdk"
BUILD_DIR="${BUILD_DIR:-${BASE_DIR}/build}"

if [ ! -e "$PICO_SDK_DIR/lib/tinyusb/src" ]; then
    # Only TinyUSB is needed. The other submodules are large, and with them the SDK also builds tools
    # that don't compile with current compilers.
    git -C "$BASE_DIR" submodule update --init --depth 1 pico-sdk
    git -C "$PICO_SDK_DIR" submodule update --init --depth 1 lib/tinyusb
fi

cmake -B "$BUILD_DIR" -S "$BASE_DIR"
# Only the firmware, in case the other submodules are there
make -C "$BUILD_DIR" -j"$(nproc)" dln2 dln2-rs485 pico-logic

echo "Firmware, in $BUILD_DIR: dln2.uf2, dln2-rs485.uf2 for RS-485 transceivers, and pico-logic.uf2, a logic analyzer"
