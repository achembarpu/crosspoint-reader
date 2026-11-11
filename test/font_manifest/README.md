# Font manifest test

After building the Picco environment, run `mise run test-font-manifest`. The
optional argument to `test/font_manifest/run.sh` is a manifest to compare with
the previous whole-document parsing behavior and measure on the host.

The catalog tables and string arena use checked fixed-size allocations; the test
injects allocation failures and checks the reader's read/seek failure handling.
This does not make the complete activity allocation-failure-safe: the base URL,
download URL and status text still use `std::string`, and the network transport
also allocates. Their allocation failures can still abort a no-exceptions build.
The host allocation counts exclude the catalog tables, device allocator overhead
and TLS, and are not measurements of Picco RAM.
