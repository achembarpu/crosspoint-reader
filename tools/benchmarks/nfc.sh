#!/bin/sh
# Compare actual production source from two checkouts with identical flags.
set -eu
if [ "$#" -ne 1 ]; then
  echo "Usage: $0 /absolute/path/to/baseline-checkout" >&2
  exit 2
fi
current=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
baseline=$(CDPATH= cd -- "$1" && pwd)
printf 'system: '; uname -srm
printf 'compiler: '; "${CXX:-c++}" --version | head -n 1
for tree in "$baseline" "$current"; do
  printf 'checkout: %s\nrevision: ' "$tree"
  git -C "$tree" rev-parse HEAD
  if [ -n "$(git -C "$tree" status --porcelain --untracked-files=all)" ]; then
    echo 'working tree: dirty'
  else
    echo 'working tree: clean'
  fi
  printf 'Utf8.cpp blob: '; git -C "$tree" hash-object lib/Utf8/Utf8.cpp
  printf 'Utf8.h blob: '; git -C "$tree" hash-object lib/Utf8/Utf8.h
done
printf 'benchmark blob: '; git -C "$current" hash-object tools/benchmarks/nfc.cpp
tmp=$(mktemp -d "${TMPDIR:-/tmp}/crosspoint-nfc-bench.XXXXXXXX")
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
for variant in baseline current; do
  if [ "$variant" = baseline ]; then source_root=$baseline; else source_root=$current; fi
  "${CXX:-c++}" -std=c++17 -O3 -I"$source_root/lib/Utf8" \
    "$current/tools/benchmarks/nfc.cpp" "$source_root/lib/Utf8/Utf8.cpp" -o "$tmp/$variant"
done
for n in 1 2 3 4 5 6 7; do
  if [ $((n % 2)) -eq 0 ]; then order="current baseline"; else order="baseline current"; fi
  for variant in $order; do
    printf 'run=%s variant=%s\n' "$n" "$variant"
    "$tmp/$variant"
  done
done
