#!/bin/sh
# Compare the same host fixture and compiler flags against two firmware trees.
set -eu
if [ "$#" -ne 2 ]; then echo "usage: $0 BASELINE_REPO CANDIDATE_REPO" >&2; exit 2; fi
bench_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
baseline=$(CDPATH= cd -- "$1" && pwd)
candidate=$(CDPATH= cd -- "$2" && pwd)
build_root="$candidate/.cache/ruby-layout-bench"
iterations=${ITERATIONS:-4000}
scenarios=${SCENARIOS:-'plain mixed dense short short-mixed cjk cjk-mixed'}
printf 'system: '; uname -srm
printf 'compiler: '; "${CXX:-c++}" --version | head -n 1
for variant in baseline candidate; do
  if [ "$variant" = baseline ]; then repo=$baseline; else repo=$candidate; fi
  printf '%s revision: ' "$variant"; git -C "$repo" rev-parse HEAD
  if [ -n "$(git -C "$repo" status --porcelain --untracked-files=all)" ]; then
    echo "$variant working tree: dirty"
  else
    echo "$variant working tree: clean"
  fi
  for source in lib/Epub/Epub/ParsedText.cpp lib/Epub/Epub/blocks/TextBlock.cpp; do
    printf '%s %s blob: ' "$variant" "$source"; git -C "$repo" hash-object "$source"
  done
  cmake -S "$bench_dir" -B "$build_root/$variant" -DCMAKE_BUILD_TYPE=Release -DREPO_ROOT="$repo" >/dev/null
  cmake --build "$build_root/$variant" -j 4 >/dev/null
done
printf 'benchmark blob: '; git -C "$candidate" hash-object tools/bench/ruby-layout/benchmark.cpp
for scenario in $scenarios; do
  for run in 1 2 3 4 5 6 7; do
    # Alternate ordering to reduce systematic warm-up and clock effects.
    if [ $((run % 2)) -eq 1 ]; then order='baseline candidate'; else order='candidate baseline'; fi
    for variant in $order; do
      result=$("$build_root/$variant/ruby-layout" "$scenario" "$iterations")
      printf '%s,run=%s,%s\n' "$variant" "$run" "$result"
      checksum=${result##*checksum=}
      if [ "$variant" = baseline ]; then baseline_checksum=$checksum; else candidate_checksum=$checksum; fi
    done
    if [ "$baseline_checksum" != "$candidate_checksum" ]; then
      echo "Output checksum differs for $scenario, run $run" >&2
      exit 1
    fi
  done
done
