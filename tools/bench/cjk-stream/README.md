# CJK word tokenization benchmark

Builds production `ParsedText`, `CjkBreaks` and related source in two checkouts
with the same compiler, release flags and deterministic test renderer. Each
iteration creates a new paragraph, times and tracks the C++ allocations made
by a single `addWord`, then lays it out outside the timed section to compute a
checksum. Cases include one 60-character CJK word, mixed script and
punctuation, a short CJK word, Latin and a Hangul word with no break opportunities.
The runner alternates execution order
for seven samples and checks matching checksums. Functional tests check exact
tokenization and layout, which the checksum cannot establish by itself.

```sh
ITERATIONS=10000 ./tools/bench/cjk-stream/run.sh ../crosspoint .
```

Thread CPU time is not device timing. The allocation shim counts ordinary C++
`new` allocations and requested bytes, but excludes allocator overhead, C or
over-aligned allocations, fragmentation, stack and PSRAM. Peak extra requested
bytes is the highest live C++ allocation total above the start of `addWord`.
Inputs are synthetic and individual words are not whole-book workloads.
Run when the host is idle and report ranges as well as medians; small differences
with overlapping ranges are inconclusive.
