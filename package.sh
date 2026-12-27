#!/bin/bash
# SPDX-License-Identifier: CC0-1.0
# Puts what a release has in dist/, after ./build.sh. With a tag, such as v0.13 or v0.13-rc.1, it first
# checks that everything has that version.
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"
BUILD_DIR="${BUILD_DIR:-build}"
TAG="${1:-}"

fail() { echo "package.sh: $*" >&2; exit 1; }

# 0x0014 is 0.14
bcd=$(sed -nE 's/^#define FIRMWARE_VERSION 0x([0-9]{4})$/\1/p' version.h)
[[ $bcd =~ ^[0-9]{4}$ ]] || fail "the version was not found"
version="$((10#${bcd:0:2})).${bcd:2:2}"

for module in pico-spi pico-i2c; do
    grep -qx "PACKAGE_VERSION=\"$version\"" "linux/$module/dkms.conf" || fail "$module/dkms.conf doesn't have version $version"
done
notes=$(awk -v title="## $version" '/^## /{found = $0 == title; next} found' CHANGELOG.md)
[ -n "$notes" ] || fail "CHANGELOG.md has no version $version"

if [ -n "$TAG" ]; then
    [[ $TAG =~ ^v([0-9]+\.[0-9]+)(-rc\.[0-9]+)?$ ]] || fail "$TAG is not like v0.13 or v0.13-rc.1"
    [ "${BASH_REMATCH[1]}" = "$version" ] || fail "$TAG doesn't match the firmware, which is $version"
    if [ -z "${BASH_REMATCH[2]}" ] && grep -q "^Not released yet" <<< "$notes"; then
        fail "CHANGELOG.md still says that $version is not released. Use $TAG-rc.1, or update it"
    fi
fi

name="pico-usb-io-board-${TAG:-v$version}"
rm -rf dist
mkdir dist
cp "$BUILD_DIR/dln2.uf2" "dist/$name.uf2"
cp "$BUILD_DIR/dln2-rs485.uf2" "dist/$name-rs485.uf2"
cp "$BUILD_DIR/pico-logic.uf2" "dist/$name-logic.uf2"
cp linux/60-pico-usb-io-board.rules dist/
for module in pico-spi pico-i2c; do
    tar -czf "dist/$module-$version.tar.gz" --owner=0 --group=0 --transform "s,^linux/$module,$module-$version," \
        "linux/$module/"{"$module.c",Makefile,dkms.conf}
done
(cd dist && sha256sum -- * > SHA256SUMS)
echo "$notes" > dist-notes.md
ls -l dist
