#!/usr/bin/env bash
# Exercise the production visitor with the pinned SdFat library on sparse files.
set -euo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd)
sdfat=${SDFAT_SRC:-"$repo/.pio/libdeps/picco/SdFat/src"}
if [[ ! -d "$sdfat/FsLib" ]]; then
  echo "SdFat not found at $sdfat; build Picco first or set SDFAT_SRC" >&2
  exit 1
fi
work=$(mktemp -d "${TMPDIR:-/tmp}/crosspoint-sdfat.XXXXXXXX")
trap 'rm -rf "$work"' EXIT
cat > "$work/shim.h" <<'SHIM'
class __FlashStringHelper;
inline unsigned long millis() { static unsigned long tick = 0; return ++tick; }
SHIM
"${CXX:-c++}" -std=c++17 -O1 -Wno-macro-redefined -UNDEBUG \
  -DENABLE_ARDUINO_FEATURES=0 -DENABLE_ARDUINO_SERIAL=0 -DENABLE_ARDUINO_STRING=0 \
  -DUSE_BLOCK_DEVICE_INTERFACE=1 -DUSE_UTF8_LONG_NAMES=1 -DSPI_DRIVER_SELECT=3 -include "$work/shim.h" \
  -I "$sdfat" -I "$repo/lib/hal" "$repo/test/checked_directory/RealSdFatTest.cpp" \
  "$sdfat"/FsLib/*.cpp "$sdfat"/FatLib/*.cpp "$sdfat"/ExFatLib/*.cpp "$sdfat"/common/*.cpp \
  -o "$work/test"
"$work/test" "$work/fat.img" "$work/exfat.img"
echo 'Pinned SdFat FAT16 and exFAT checked directory tests passed'
