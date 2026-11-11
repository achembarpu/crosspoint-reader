# ZIP footer benchmark

On macOS, run `tools/benchmarks/zip_eocd.sh /path/to/baseline-checkout`.
It compiles each checkout's actual `ZipFile.cpp` with the same `-O3` host
compiler and the same in-memory storage stub, then runs seven alternating
pairs. Output includes source hashes; use medians and inspect the spread.

Each iteration constructs a fresh `ZipFile`, opens a synthetic 2 KiB stored
entry and looks it up. Both no-comment and 100-byte archive-comment cases are
measured. Allocation counts and peak requested bytes are instrumented only for
`malloc` calls in `ZipFile.cpp`; they exclude C++ allocations, allocator
overhead and the additional stack buffer. Byte and call counts describe the
host storage stub, not SD-card sectors. The instrumentation affects both
timings. These results do not measure physical Picco memory or latency.
