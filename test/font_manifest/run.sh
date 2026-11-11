#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
build_dir=$(mktemp -d "${TMPDIR:-/tmp}/crosspoint-font-manifest.XXXXXX")
trap 'rm -rf "$build_dir"' EXIT
json_dir="${ARDUINOJSON_DIR:-.pio/libdeps/picco/ArduinoJson/src}"
c++ -std=c++20 -Wall -Wextra -Werror -fno-exceptions \
  -I"$json_dir" -Ilib/FontManifest -Ilib/Memory \
  -Ifreeink-sdk/libs/network/JsonSax/include \
  test/font_manifest/FontManifestTest.cpp \
  freeink-sdk/libs/network/JsonSax/src/StreamingJsonParser.cpp \
  -o "$build_dir/FontManifestTest"
"$build_dir/FontManifestTest" "$@"
