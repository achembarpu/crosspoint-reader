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
