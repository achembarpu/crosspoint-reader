# Publisher-font integration candidate

This isolated topic adapts upstream `c84f63ed` and its checked publisher-font
candidate. It does not yet enable embedded fonts in the reader. Ordinary EPUB
opening does not call the opt-in collector, and the renderer does not use this
metadata yet.

The candidate extends the fork's CSS v23 payload under the existing checked
receipt, full 128-bit generation and CRC. Flag `0x04` identifies the
publisher-aware source-scan format; the existing partial and pending flags
still control completeness. Flag `0x08` additionally indicates a nonempty face
table. With faces, the table precedes the compact style pool: three counts,
length-prefixed exact family names, family/style/base-length/length/weight/path
face records, then bounded ordered family choices. Each style has one additional
byte: bit 7 means the family property is defined; bits 0–6 contain zero for a
generic family, 1–64 for a generation-local family, or 65–127 for an ordered
choice. Generic families stop the list. Rules, choices and faces are published
together, and the loader must resolve choices against actual source
availability. A reader must validate the entire payload and generation before
trusting these indices.

A scan with no supported faces sets only `0x04`. A temporary bounded plan omits
family-only rules and deduplicates equivalent styles when serializing, so the
cached rules have the same size and logical I/O as the previous compact cache.
The live parser is unchanged by that plan, including on write failure; the
caller may continue parsing additional stylesheets. The plan allocates at most
`2 * 256 * sizeof(uint16_t)` bytes, in addition to the existing source-order
array. A complete unflagged v23 or compact v20 cache cannot establish the face
table and is reported as requiring a source rescan when collection is enabled.
Pending and partial caches remain retryable. The EPUB opener still needs to use
that status, preserve the previous generation on failed scans, and pass each
stylesheet's base directory to the streaming collector.

Family and path storage is bounded and fallible. Family indices compare complete
ASCII-case-folded names rather than hashes. Non-ASCII family bytes remain
case-sensitive: differently cased non-ASCII references can fall back to the
reader font because the existing codebase has no complete Unicode case folder.
Face records retain numeric weights from 1 to 1000. The current two-weight
renderer ranks available faces around 400 or 700, preferring the requested
slant and following CSS weight matching order; absence or unsupported font
data advances to the next face, while a transient failure stops selection.
Variable weight ranges, unicode-range subsets and non-normal font-stretch are
not selected until their matching semantics exist. This avoids treating a
restricted or condensed source as a full ordinary face.
The literal stylesheet base and raw CSS URL retain their boundary in each face
record. Decode the URL only, then join, normalize and validate the resulting
EPUB-relative ZIP member before lookup; the table does not authorize an SD
filesystem path. Future reader work
must prevent identity collisions with installed fonts, limit resident font data,
handle protected-entry plaintext sizes and retry memory/I/O failures. A declared
but missing or unsupported face must allow the next choice; transient ZIP, decrypt
or allocation failure must not be cached as a fallback. Section and clipping
layout identities must include the publisher-font mode, CSS generation and the
actual selected source. Old v78/v79 and previous v80 layouts are retained for saved-position
recovery. Future Indic shaping must not accept cached publisher glyphs until its
cold resolver verifies and pins the exact generation-bound source face.

The source-buffer helper limits any face to 2 MiB and the sum of retained
publisher source allocation capacities to 2 MiB. Up to 32 declared faces can
share that budget. It requires 2 MiB of reported free PSRAM to remain after
each allocation, as well as a large enough contiguous block. Protected sources with
unknown plaintext size start at the larger of the hint or 4 KiB and double up
to the cap, releasing one attempt before the next; all limits and read failures remain retryable and
leave a previous buffer intact. These are source-buffer limits, not a limit on
other resident fonts, glyph caches, the layout engine, or the largest free
block after later allocations. The future owner must count every live capacity,
including sources pinned by cached pages, and bound its font variants too.
For the existing 4 KiB ZIP streaming chunks, ordinary deflate also uses two
4 KiB I/O buffers, an approximately 8 KiB inflater state, and a 32 KiB window;
the latter two may use already-claimed build scratch. Protected ZIP/decrypt
allocations and actual coexistence on Picco still need measurement. The 2 MiB
headroom is a conservative guard, not a guarantee of successful later
rendering. An oversized or unavailable source stops layout; it does not silently select a fallback.
The reader must retain the saved position and allow embedded styles to be
disabled, so a failed load cannot strand the user. C3 must compile this path
out along with the vector renderer.

The isolated publisher identity envelope has a version and type followed by an
ordered-source manifest. Unknown envelope types, versions, and manifest
versions are unavailable; they must never be treated as permission to discard
an older section. A future shaped-font or combined payload needs its own
version/type. The manifest records each used family/style outcome as an exact
generation-local face index and SHA-256 plaintext digest, or an explicit
no-face result. A future resolver must repeat the complete ordered
choice before comparing the outcome, so a previously missing earlier face
becoming available invalidates the old layout. Record decoding is bounded and
checks all entries before reporting a changed outcome; short reads, malformed
records, allocation failures and unavailable sources remain retryable. The
writer verifies outcomes before and after staging the manifest. The caller must
bind this manifest to the full 128-bit CSS generation, provide the actual
source hashing and resident/pinned face ownership, and discard any uncommitted
section when verification or publication fails. This codec alone does not
validate or publish sections, and does not enable publisher fonts. Structural
inspection without source resolution is provided only for recovering source
positions from old layouts; it never authorizes drawing those pages.

The isolated chapter-discovery prototype is incremental in at most 1 KiB
chunks and conservatively collects stylesheet and inline family references,
including fallback families and first-letter rules. It skips Expat entirely
when the checked face table is empty. Expat allocations are capped at 64 KiB,
including allocator metadata and simultaneous old/new blocks during growth;
its parser and allocations are freed on completion or failure. Calls are
serialized only around each Expat operation, so a future reader can yield
between chunks. The prepass does not intern transient inline choices. It may
collect families from hidden or overridden elements; that over-collection can
cause a budget failure and must not be mistaken for a missing font.

This discovery code is not connected to the reader. A caller must keep saved
progress and prior section slots untouched on discovery/read failure, allow
users to disable embedded styles, select only proven sources, and complete the
full ordered-source identity and anchored-highlight work before publication.
Prepass Expat state should be released before ZIP source extraction begins; the
existing CSS table, any old pinned sources, chapter state, and other font and
raster caches can coexist and remain outside its 64 KiB budget. Actual device
heap, stack high-water, responsiveness and accessible recovery are unverified.

Host tests cover exact-name hash collisions, bounded storage and allocation
failure, source-relative paths, a checked v23 round trip, malformed references,
old-cache rescan, and receipt rename failures. The scanner remains opt-in: these
tests do not prove reader integration, protected-font behavior, actual SD I/O,
on-device memory or display rendering. Synthetic and one-book operation counts
are recorded in the workspace's `archived-logs/publisher-font-collection-2026-12-01.md`.
