# Clipping storage and recovery

Clipping text is user data. Version 5 stores a 32-bit text length and a fresh
128-bit transaction token. Existing versions 1–4 remain readable. Saving
streams old text through a 128-byte buffer, including legacy text longer than
4 KiB. New selections and full-text display remain limited to 4 KiB; sync is
unavailable when any saved clipping exceeds that limit. The reader reports the
limitation, and the original text remains on storage.

A save uses a path-bound, checksummed receipt and a token-bearing stage under
`/.crosspoint/clippings/.transactions/<book-hash>/`. It syncs the receipt,
stage ownership header, completed stage and ready stamp before renaming the
old file and publishing the stage. Recovery checks the receipt, token, sizes,
checksums and known clipping sidecars. It either restores the verified old
file or keeps the verified published file. Newly created empty transaction
directories are removed after cleanup; pre-existing or orphaned empty
directories are preserved. Book move and deletion refuse unresolved transaction
state. Legacy `.tmp` and `.bak` files are not treated as owned by this
protocol; a backup without its live file is unavailable and is left in place.

A torn initial receipt, a torn stage ownership header, an incomplete ready
stamp, unreadable metadata, a token or path mismatch, or an unrecognized file
in the transaction directory makes clippings unavailable instead of guessing.
Those files are not removed automatically. The same applies if a supported
file cannot be inspected within the signed 32-bit storage-length interface.
Preserve the entire clipping directory before attempting external recovery.
Known sidecars are checked for matching first clusters before replacement or
removal. That is a conservative check for already-corrupt cross-links, not a
proof that FAT chains with different starts never converge; unrelated files
outside the checked namespace are not scanned. The storage lock excludes other
firmware tasks, not an external device mutating a mounted card.

Host measurements on ten 1,000-byte clippings: reopening read 1,631 bytes in
179 reads, versus 1,615 bytes in 178 reads before the transaction change.
Adding a clipping read 45,142 bytes in 225 reads and wrote 11,858 bytes, versus
10,000 bytes in 80 reads and 11,777 bytes written before. These are host-model
file operations, not physical SD measurements. A normal open checks the small
transaction directory; if it has never existed, the checked absence lookup
scans the clipping directory once. The existing clipping directory is not
created merely by opening an unannotated book. Target stack high-water and
physical SD timing have not been measured. Host Clang frame estimates were
288 bytes for the save function, 272 bytes for publication, 224 bytes for the
identity comparison and 496 bytes for the checked peer-name preparation;
these are individual frames, not target-device measurements.
