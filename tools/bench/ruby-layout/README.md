# EPUB line layout benchmark

This host-only benchmark compiles the production `ParsedText`, `TextBlock`, BiDi,
UTF-8 and related sources from each checkout with the existing deterministic test
renderer and dependencies. It measures line layout of a 100-word Latin paragraph,
a 20-word Latin paragraph, and a 100-token CJK paragraph, with or without ruby;
`dense` places annotations throughout the Latin paragraph. Each sample lays out
4,000 independently constructed paragraphs by default; the runner alternates
baseline and candidate order for seven samples per scenario. Set `ITERATIONS`
and `SCENARIOS` to control the run. Compare medians and the checksum.

```sh
./tools/bench/ruby-layout/run.sh ../crosspoint .
ITERATIONS=40000 SCENARIOS='short cjk plain dense' ./tools/bench/ruby-layout/run.sh ../crosspoint .
```

Pass a baseline checkout whose production layout files and test stubs are at the
intended baseline revision. Both builds use the same compiler and CMake Release
flags, but separate build directories under the candidate checkout's `.cache`.
The runner records the compiler, system, revisions, working-tree status and
source hashes. Use `TMPDIR` and `SDKROOT` as required by the local toolchain.

The timing is thread CPU time spent inside `layoutAndExtractLines`, measured
with `CLOCK_THREAD_CPUTIME_ID`; setup and input construction are outside it.
The allocator shim tracks requested bytes and ordinary C++ `new` allocations,
including nothrow `new`, during layout. Peak extra bytes are the largest live C++
allocation total above the start of layout, not cumulative allocation volume.
It does not track C or over-aligned allocations, allocator overhead, fragmentation,
PSRAM, hardware rendering, or whole-book behavior. These synthetic renderer metrics
are not device timings or real heap measurements. The input checksum helps
catch gross output changes; the functional tests check output details. Run when
the host is otherwise idle, and treat small timing differences as inconclusive
when repeated runs disagree.
