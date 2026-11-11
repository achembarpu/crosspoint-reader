# Unicode normalization benchmark

Run `tools/benchmarks/nfc.sh /path/to/baseline-checkout` from this checkout.
It compiles the actual `Utf8.cpp` from both checkouts with the same host
compiler and `-O3`, then runs seven pairs in alternating order. Set `CXX` to
choose the compiler. Output includes the system, compiler, checkout revisions,
dirty states and source blob hashes. Compare medians and inspect the spread,
not one run.

Each timed operation copies an input word and normalizes the owned copy. The
allocation count and peak bytes cover the normalization call alone, after the
input copy has been created. The benchmark tracks bytes requested through C++
`new`; these numbers exclude allocator overhead and are not physical heap or
ESP32 measurements. Results describe this function and workload, not page-turn
latency. The benchmark runs on a single thread and is not a correctness test.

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
