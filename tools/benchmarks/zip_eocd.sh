#!/bin/sh
set -eu
if [ "$#" -ne 1 ]; then echo "Usage: $0 /path/to/baseline" >&2; exit 2; fi
current=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
baseline=$(CDPATH= cd -- "$1" && pwd)
tmp=$(mktemp -d "${TMPDIR:-/tmp}/crosspoint-zip-bench.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
printf 'system: '; uname -srm
printf 'compiler: '; "${CXX:-c++}" --version | head -n 1
for variant in baseline current; do
  if [ "$variant" = baseline ]; then root=$baseline; else root=$current; fi
  printf '%s revision: ' "$variant"; git -C "$root" rev-parse HEAD
  if [ -n "$(git -C "$root" status --porcelain --untracked-files=all)" ]; then
    echo "$variant working tree: dirty"
  else
    echo "$variant working tree: clean"
  fi
  printf '%s source blob: ' "$variant"; git -C "$root" hash-object lib/ZipFile/ZipFile.cpp
  "${CXX:-c++}" -std=c++17 -O3 -ffunction-sections -fdata-sections -Wl,-dead_strip \
    -I"$current/test/zip_file/stubs" -I"$root/lib/ZipFile" -I"$root/lib/Memory" \
    -I"$root/lib/hal" -I"$root/lib/miniz/src" -DZIPFILE_IMPL="\"$root/lib/ZipFile/ZipFile.cpp\"" \
    "$current/tools/benchmarks/zip_eocd.cpp" -o "$tmp/$variant"
done
printf 'benchmark blob: '; git -C "$current" hash-object tools/benchmarks/zip_eocd.cpp
printf 'storage stub blob: '; git -C "$current" hash-object test/zip_file/stubs/HalStorage.h
for n in 1 2 3 4 5 6 7; do
  if [ $((n % 2)) -eq 0 ]; then order="current baseline"; else order="baseline current"; fi
  for variant in $order; do
    printf 'run=%s variant=%s\n' "$n" "$variant"; "$tmp/$variant"
  done
done
