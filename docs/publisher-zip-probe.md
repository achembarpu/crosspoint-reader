# Checked ZIP member probe

`ZipFile::probeMembers` checks up to 32 normalized exact ZIP member names in one
central-directory traversal. It returns `Found`, `Missing`, or `Ambiguous` per
request, with uncompressed size and CRC for a unique match. A zero-request
call performs no I/O. Invalid requests and unavailable archives leave all
results untouched. Results are published only after directory validation and a
successful archive close. The probe never reads or decrypts member contents;
callers must separately verify extraction, content identity, and protected
plaintext access. A central-directory CRC is not an authenticated identity.

The probe checks single-disk EOCD and ZIP64 end records, central-directory
bounds and entry counts, exact names and duplicate matches. It checks ZIP64
extra fields required by matching entries; unrelated extra payloads are skipped
after their containing record bounds are checked. It rejects member names with
empty, dot or dot-dot components, control bytes or backslashes. Callers must
resolve CSS-relative URLs to normalized ZIP names before probing. Archive
mutation through the storage HAL is excluded during the scan. Device I/O errors,
allocation failures, malformed required records and close failures return
`Unavailable`; none are treated as proof that a font is absent.

A synthetic host benchmark used the production scanner over memory-backed ZIP
files. For five compact entries, one and 32 requests both used one open, four
reads / 312 bytes and two seeks. For 5,000 compact entries they used 1,253 reads
/ 290,022 bytes and two seeks; host CPU time was 47 µs for one request and
128 µs for 32. For 65,536 ZIP64 entries the corresponding counts were 16,389
reads / 3,801,186 bytes / four seeks and 620 µs versus 1,727 µs. A 5,000-entry
case with 200-byte names used 5,003 reads / 1,230,022 bytes / two seeks. With
1 KiB unrelated extra fields it used 5,001 reads / 320,022 bytes / 5,001 seeks;
the scanner skips those payloads after checking record extents. These are host
call counts and timings, not physical SD transactions or device latency.

The scan stores no state proportional to archive size. It uses one fallible,
fixed-size scratch allocation: 1,592 bytes in the measured 64-bit host build,
including 32 staged results and two 256-byte buffers. The caller owns its
request and result arrays. Host Clang `-O2 -fstack-usage` reported a 432-byte
probe frame, plus storage, callback and caller frames. Target ABI, actual heap
usage, stack high-water, SD reads and latency remain unmeasured. CPU work is
bounded by one name-length check per requested name for each entry, plus exact
comparisons only after length and 64-bit hash match; hashes never decide equality.
