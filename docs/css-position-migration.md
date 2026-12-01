# CSS and saved-position migration candidate

This candidate binds rebuilt section layouts to the CSS cache that produced them.
The checked CSS v23 cache carries a fresh 128-bit generation. Before publishing
new EPUB metadata, the reader publishes a distinct pending generation. A restart
retries CSS extraction rather than using the previous layout for newly indexed
content. TXT and Markdown use the same generation mechanism. A renderer layout
revision is also checked; changes to rendering metrics must increment it.

Complete and partial v80 sections have a 70-byte header, including a reserved,
zeroed shaped-font identity extension. They occupy two separate slots per
spine item. The old v78/v79 files remain recovery-only, including
partial files. They are never automatically removed by this candidate, even
after progress has been upgraded: legacy page-only bookmarks and clipping
records can still require their layout, and the old records do not contain
sufficient identity to prove that a particular section is no longer needed.
The maximum retained section files is two modern and two legacy slots per spine;
unknown or ambiguous files are retained as well. If no safe modern slot is
available, the reader reports the cache unavailable and keeps saved data.

The reader recovers old page-only progress from an unambiguous v78/v79 layout
or a previous v80 renderer revision and retains source offsets across reflow.
If more than one layout could own a page-only position, it preserves the files
and reports the position unavailable rather than choosing a page. New image bookmarks store the image source
occurrence and chapter identity. Older bookmarks can have a text offset even on
an image-only page, so records without a verified new text or image anchor are
shown as unavailable; they remain stored, rather than navigating to a guessed
page. Legacy clipping text and records remain available in Clippings, but their
page highlights are not painted or deleted when their source location is
unverifiable. New clippings require source anchors.

New bookmarks use a separate path-derived namespace, checked full-path owner
markers, and two snapshots. Hash collisions are rejected by comparing the full
stored book path. The old flattened JSON remains untouched: it is displayed as
an explicitly unverified, read-only record because its name could belong to
another book. It is never navigated, deleted, renamed, or copied into a new
snapshot. A book move is refused while the old or destination flattened name
has unverified legacy artifacts. A checked pending snapshot header allows an
interrupted owned slot to be retired after alias checks and the previous valid
snapshot to reopen with a recovery notice. A torn or unrecognized header is
left untouched; the previous valid snapshot is available read-only with a
warning, and further bookmark writes are refused. CSS publication uses a
checked receipt bound to the exact cache path, fresh generation, and prior CSS
file identity. The staged cache is promoted only after its data and a ready
stamp are synced. Recovery completes or rolls back owned interrupted stages;
short or unrecognized receipts and stage prefixes remain untouched and cause an
unavailable result. Unowned legacy CSS `.tmp` and `.bak` files are ignored for
reads and publishing, preserved, and included in alias checks. Their presence,
or an active receipt, blocks cache clearing and book moves until resolved.
Foreign section artifacts also remain untouched and may block rebuilding. CSS
extraction streams directly from the book, creates no scratch file, and retries
automatically after interruption. A pre-existing legacy `.tmp.css` is left
untouched, including by cache clearing.
Managed replacement invalidates book metadata and CSS; an external modification
that bypasses the project's replacement/invalidating paths is not independently
detected for EPUB files. Font-content identity for shaped glyph caches is a
separate integration dependency; the renderer revision handles a one-time
metrics or codec change but does not detect same-name font replacement.

## Host measurements and limits

On one private, ordinary English book, the extracted CSS totaled 30,626 bytes
in two source stylesheets and produced 343 rules. In a host parser harness, a
warm v20 inspection read 26,310 CSS-cache bytes in 29 `HalFile.read` calls; the
v23 inspection read 26,330 bytes in 31 calls. Neither made a `HalFile.seek`
call in that harness. Hydration read the same respective byte counts in 926
and 928 calls. The validated generation is retained in the parser, so the
reader does not make an additional checksum pass. With styles disabled, the
baseline reader skipped CSS inspection; the candidate performs the same one
26,330-byte checked inspection to establish a safe layout identity. These are
host calls and bytes, not measured physical SD transactions or full reader I/O.

Streaming avoids writing and rereading the 30,626 extracted stylesheet bytes
to the temporary CSS file. A host allocation model of that workload, with two
1 KiB ZIP buffers simulated, measured peak live allocation deltas of 49,152
bytes before and 52,736 bytes with streaming, and 49,152 retained after parse
in both cases. This models allocator behavior rather than a device peak. The
streaming parser allocates two fixed 1 KiB input-work buffers only while parsing;
the ZIP buffers coexist with them. `CssParser` host object size rose from 72
to 96 bytes. Clang host `-O2 -fstack-usage` reported a 2,976-byte frame for the
old file parser and a 352-byte streaming parser frame, plus a 64-byte consumer
frame; inflater and caller frames are additional. These are compiler estimates,
not on-device stack high-water measurements. In a separate host build, the
bookmark snapshot inspector's largest reported frame was 496 bytes; its caller
and storage routines add frames. With the CSS receipt code and host stubs, Clang's `-O2 -fstack-usage`
reported frames of 368 bytes for recovery, 416 for old-cache identification,
400 for stage validation, 272 for ready-stamp handling, and 448 for the
book-namespace scan; these frames can nest with storage and caller frames. The
production checked raw visitors use fixed stack buffers instead of allocating
per-entry names. These are compiler estimates, not device stack high-water
measurements. Device RAM, stack and SD performance remain to be measured on
hardware.

A synthetic host I/O harness republished a 343-rule, 4,120-byte CSS cache with
N section files, N HTML files and N image files in the cache root. For N of 0,
10, 100 and 1,000 it used 17 file opens and 13 checked directory traversals;
visitor counts were 37, 167, 1,337 and 13,037 respectively. The 1,000-each
case read 16,650 CSS/receipt bytes in 77 file reads and wrote 4,203 bytes in
695 writes. Warm inspection used one CSS open and one book-root scan regardless
of N. These are host-level counts, not physical SD transactions or timings.
The checked FAT/exFAT name traversal validates and matches in one sequential
pass; identity traversals validate and then scan sequentially. Neither reopens
each child or resolves every long name. The host simulator uses its native checked iterator and exact host
file identities instead of the simulator's lossy 32-bit cluster mapping.

A separate warm-open comparison used the private English EPUB's actual cache
root, which contained five entries after first reading. A modeled FAT directory
for those names had nine records plus its end marker. The single-pass raw
matcher made ten logical 32-byte directory reads (320 bytes) and one seek. For
the same root plus 5,000 synthetic image entries, the model had 13,909 records
and the matcher made 13,910 logical reads (445,120 bytes) and one seek. The
pre-migration v20 CSS inspection did not traverse the whole root; it made a
cache existence lookup and a CSS-file open, then 29 CSS reads / 26,310 bytes.
The candidate makes those lookups plus one directory open, then 31 CSS reads /
26,330 bytes. Counting the modeled directory reads gives candidate totals of
41 reads / 26,650 bytes for the real cache and 13,941 reads / 471,450 bytes
for the synthetic image-heavy root, excluding the existing path-lookup reads
and the rest of book opening. With styles disabled the baseline skipped CSS
inspection; the candidate performs the same inspection and directory scan.
These are logical calls to the actual matcher against generated FAT records,
not measured device sectors or latency. Actual LFN allocation and the FAT
sector cache affect physical I/O. The former two-pass matcher used twice as
many directory reads and two seeks. With host Clang `-O2 -fno-inline`, its
matcher frame was 480 bytes plus a nested 176-byte validation frame; the
single-pass matcher frame was 512 bytes, with caller and comparison frames
additional in both cases. This is a compiler estimate, not device stack usage.

The scan allows 1,052,656 entries, enough for the four section slots, their
possible interruption artifacts, two HTML files per maximum 16-bit spine, and
root overhead. It refuses excess or unreadable known directories before creating
a receipt. Unknown directories are retained and their contents are skipped.
It compares starting clusters in the affected book cache to reduce damage from
pre-existing filesystem cross-links. It does not scan global bookmarks,
clippings, unknown subdirectories or other card files, and corrupt FAT chains
with distinct starting clusters can still converge later. These checks do not
prove full chain independence. They do not address normal FAT operation. Device
behavior, cost, and recovery after actual power loss require physical testing.

The candidate was tested with the full host suite, allocation and short-write
fault injection, and simulator cases covering CSS source rebuild interruption,
foreign scratch and slot artifacts, v78/v79 complete/partial 4/6/10/11-byte
positions, 27-byte image progress, image bookmarks, legacy clipping, and TXT
and Markdown rebuilds. Simulator results do not establish physical-device
memory, SD behavior, rendering quality or power-loss durability.

Bookmark JSON document allocation failures are detected before publication,
and short writes cannot publish a valid truncated snapshot. The firmware is
built with exceptions disabled: ordinary `std::vector` and `std::string`
allocations in bookmark loading, editing, and UI row construction can still
abort on allocation failure. No successful truncated snapshot is intentionally
published, but graceful low-memory handling is not guaranteed. A termination
while writing a snapshot leaves the prior committed bytes intact; recovery
behavior depends on whether the interrupted slot's checked header is complete.
