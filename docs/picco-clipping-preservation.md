# Oversized legacy clipping text

Older version-1 clipping files can contain text longer than the current 4 KiB
selection limit. If one is found, the reader keeps its full length and original
file, displays a notice, and makes the book's clipping store read-only. Adding,
deleting and syncing clippings for that book are unavailable until a lossless
upgrade is available. Other, normally sized clipping text remains readable.
The long clipping cannot be opened in full on the device; its list preview
reads at most 4,160 source bytes, including long runs of leading whitespace.

This safeguard does not convert the file or change its on-disk format. Keep
all clipping files and sidecars in a backup. Earlier builds may truncate the
long text when they rewrite the file. Normal-size stores and existing book and
folder moves keep their existing behavior.
