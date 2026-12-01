# Checked publisher source extraction draft

This isolated candidate adds a bounded ZIP batch for ordinary unprotected
publisher-font sources. One call holds the storage mutex and one archive handle
from the complete multi-name uniqueness scan through selected member reads.
A callback may inspect the scan and stage selected outputs, but must not publish
them, mutate the archive, retain the session, or use those bytes if the batch
fails. Missing or duplicate names are not read. A failed callback, failed member
read, invalid input, allocation failure, or failed final close fails the batch.
The caller owns cleanup of staged outputs. Protected publisher sources are not
supported: the SDK's protected ZIP lookup and encryption-manifest URI membership
currently compare hashes rather than exact names. This draft changes neither
protected-book behavior nor reader rendering.

Each selected member's central record and exact name, local header and exact
name, flags, method, sizes, bounds, and full uncompressed CRC are checked.
Bit-3 data descriptors and small ZIP64 entries are supported. Entries with
traditional ZIP encryption, unsupported methods or 32-bit-inexpressible
extraction offsets/sizes fail the batch. Aggregate selected uncompressed bytes
are capped at 2 MiB, selected compressed bytes at 4 MiB, and per-read ZIP
chunks at 4 KiB. Deflate must consume its complete declared compressed extent;
trailing bytes, including unread or buffered input, fail the batch. CRC guards accidental
corruption, not an authenticated content identity: a section cache still needs
the full ordered publisher-selection identity and must validate the current
source bytes before exposing pages. The mutex excludes cooperating firmware
storage users, not external modification of a mounted card. USB raw ownership
must be excluded, and detected inconsistency fails closed.

On the 64-bit host, the probe scratch is 3,128 bytes and the staged result array
uses 72 bytes per requested name; the caller's names, output buffers, and ZIP
inflater are additional. For 4 KiB chunks, deflate additionally uses two 4 KiB
I/O buffers, an approximately 8 KiB inflater state, and a 32 KiB window; the
state and window may use existing build scratch. Host Clang `-O2` reports
stack frames of 144 bytes for the batch, 384 for the scan, 560 for selected
member revalidation and 224 for the streaming body, excluding nested callbacks
and storage. These are host estimates, not device heap or stack high-water.

Measured logical host I/O, including the full scan and a CRC check, is recorded
without book contents in the workspace's
`archived-logs/publisher-font-collection-2026-12-01.md`. The caller-side font
selection, resident buffer ownership, exact layout identity, saved-position and
anchored-highlight recovery, and page-turn performance remain unimplemented.
