#!/bin/bash
# SPDX-FileCopyrightText: 2026 Raj Sharma
# SPDX-License-Identifier: Apache-2.0
#
# Build alo os for every board, both slots, and merge each pair into the one
# file people install. Bundles go to dist/alo-os-<version>/. It never builds
# the recovery firmware or a bootloader.
#
#   tools/alo/build_release.sh [board@revision ...]

set -euo pipefail
cd "$(dirname "$0")/../.."

version=$(cat ALO_OS_VERSION)
out=dist/alo-os-$version
boards=("$@")
[ ${#boards[@]} -gt 0 ] || boards=(getafix@dvt getafix@dvt2 obelix@pvt obelix@pvt2)
mkdir -p "$out/slots" build/logs

# Both slots get the same boot priority: the bootloader compares it, and one
# built a minute later would win over its twin.
SOURCE_DATE_EPOCH=$(date +%s)
export SOURCE_DATE_EPOCH

for board in "${boards[@]}"; do
  name=${board/@/_}
  for slot in 0 1; do
    dir=build/release_${name}_slot$slot
    log=build/logs/release_${name}_slot$slot.log
    echo "== $board slot $slot"
    {
      pbl -b "$dir" configure --board "$board" -DCONFIG_FIRMWARE_SLOT=$slot \
        -DCONFIG_RELEASE=y pebble/apps/normal
      pbl -b "$dir" build
      pbl -b "$dir" bundle
    } > "$log" 2>&1 || { tail -30 "$log"; exit 1; }
    grep -A3 "^Memory region" "$log" | tail -2
    cp "$dir"/normal_"$name"_*_slot$slot.pbz "$out/slots/"
    cp "$dir/log.dict.json" "$out/slots/${name}_slot${slot}_loghash_dict.json"
    rm -rf "$dir"
  done
  tag=$(basename "$out"/slots/normal_"$name"_v*_slot0.pbz _slot0.pbz)
  python pebble/tools/merge_pbz.py --slot0-pbz "$out/slots/${tag}_slot0.pbz" \
    --slot1-pbz "$out/slots/${tag}_slot1.pbz" --output "$out/$tag.pbz"
done

(cd "$out" && shasum -a 256 *.pbz slots/*.pbz > SHA256SUMS)
ls -l "$out"/*.pbz
