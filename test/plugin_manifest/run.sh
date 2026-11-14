#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
build_dir=$(mktemp -d "${TMPDIR:-/tmp}/crosspoint-plugin-manifest.XXXXXX")
trap 'rm -rf "$build_dir"' EXIT
json_dir="${ARDUINOJSON_DIR:-.pio/libdeps/picco/ArduinoJson/src}"
c++ -std=c++20 -Wall -Wextra -Werror -fno-exceptions \
  -I"$json_dir" -Itest/plugin_manifest -Ilib/Memory -Isrc/network test/plugin_manifest/PluginManifestTest.cpp \
  -o "$build_dir/PluginManifestTest"
"$build_dir/PluginManifestTest"
