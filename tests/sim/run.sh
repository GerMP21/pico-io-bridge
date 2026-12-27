#!/bin/bash
# SPDX-License-Identifier: CC0-1.0
# Runs the compiled firmware in a simulated RP2040, after ./build.sh. It needs Node.js and the network the
# first time. See ../host/README.md.
set -euo pipefail
BUILD_DIR="$(realpath "${BUILD_DIR:-$(dirname "${BASH_SOURCE[0]}")/../../build}")"
cd "$(dirname "${BASH_SOURCE[0]}")"

[ -d node_modules/rp2040js ] || npm ci --ignore-scripts --no-audit --no-fund
if [ ! -e bootrom.mjs ]; then
    # The boot ROM of the RP2040, by Raspberry Pi, under the BSD 3-clause license
    curl -sfL -o bootrom.tmp https://raw.githubusercontent.com/wokwi/rp2040js/9a7aed3e0b9762e7097f9481dd038a42bf0cffaa/demo/bootrom.ts
    echo "99f8a1f813ce3aa9415884de3fb6c5b962d3c6fa0394b05413ad3c7b3c39ec62  bootrom.tmp" | sha256sum --check --quiet
    mv bootrom.tmp bootrom.mjs
fi

# At the same time, and each one's output in order
node i2c.mjs "$BUILD_DIR/dln2.uf2" > i2c.log 2>&1 & i2c=$!
result=0
node logic.mjs "$BUILD_DIR/pico-logic.uf2" || result=1
wait $i2c || result=1
cat i2c.log
rm i2c.log
exit $result
