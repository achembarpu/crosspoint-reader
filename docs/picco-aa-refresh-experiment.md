# Picco anti-aliased page-turn experiment

Status: **prototype, do not ship**. The reader's text anti-aliasing must stay
on. This branch tests whether a single four-tone refresh can make cached EPUB
text pages faster than the current black-and-white refresh followed by a
grayscale overlay. The prototype has not been installed or measured on the
Picco. Its waveform may be slower, flash more, or produce different gray tones
or ghosting.

The implementation is commit `2a4992a957166b8ab4c5bd211b8615b2dd98948f`, on
`experiment/picco-aa-single-pass`, based on `c9be79bd`. It uses FreeInk SDK
`c4e54f46d77242b4fb84aa043a422ff55f7346de`. The prototype remains separate
from normal firmware; later work must not assume it is a validated fix.

## Baseline measurements

On 2026-11-14, one Picco read one EPUB with USB diagnostics and page-turn
tracing enabled. The test used six backward and six forward turns from a
starting page, first with text anti-aliasing on and then with it off. The
setting and starting page were restored. All 24 traced turns completed without
reported input replacement. The running image hash and panel variant were not
independently identified.

| Median, 12 turns per mode | Anti-aliasing on | Anti-aliasing off |
| --- | ---: | ---: |
| Render duration | 1,147.1 ms | 693.6 ms |
| Time inside display calls | 1,076.6 ms | 652.7 ms |

In the six matched forward turns, neither mode reported foreground page drawing.
Their paired median render saving with anti-aliasing off was 434.9 ms: the
mode medians were 1,130.7 and 695.7 ms. The paired median display-call saving
was 425.0 ms. The backward runs had different cache behavior and are a weaker
comparison. The mode order was not alternated, and refresh cadence and panel
temperature were not controlled. This small sample does not measure physical
ink settling, display quality or power; display-call time includes transfers
and waits and overlaps render time.

A further 12-turn run with anti-aliasing on recorded five uncached render logs.
Four showed a 655–656 ms B/W display stage and one showed 732 ms; all five
showed 361 ms for the gray display stage. Two matched cached revisits saved
33 and 52 ms of render time, but cache and refresh differences prevent a
general estimate. The display stages are the more promising target.

An illustration made from the same synthetic simulator page shows gray edge
pixels smoothing letters with anti-aliasing; without it, edges appear harder
and more stepped. The Picco diagnostics framebuffer is only black and white,
so neither it nor the simulator establishes how the physical grays look.

Book-free measurements and the simulator illustration are local workspace
artifacts, not repository fixtures: `archived-logs/picco-aa-page-turns/`,
`archived-logs/picco-aa-single-pass-study/`, and
`artifacts/picco/antialiasing-comparison-simulator.png` under the Picco
workspace root. Do not commit private books, device screenshots, filenames or
raw serial logs.

## Related Xteink measurements

An [X3 CrossPoint benchmark](https://github.com/crosspoint-reader/crosspoint-reader/pull/3652)
reported a 1,160 ms median English page render with anti-aliasing, including
586 ms for its B/W display stage and 229 ms for its gray display stage. Its
scheduling change improved the tested English median by 1% and the Korean
median by 12.8%; that change is already in this branch's history. The X3's
controller and workloads differ from the Picco.

An [X4 display study](https://explorink.com/hardware/xteink-x4/) measured a
500 ms fast waveform and a 1,684 ms clean waveform; its windowed fast update
took the same waveform time as a whole-screen fast update. Those figures
exclude framebuffer transfer and rendering. The SDK also has an opt-in X4
fast-DU shortcut, with a stated roughly 85 ms saving and warnings about
ghosting and panel variation. It is not enabled for Picco. Neither X4 result
establishes the speed or safety of a Picco waveform.

## Prototype behavior and limits

[`EpubReaderActivity.cpp`](../src/activities/reader/EpubReaderActivity.cpp)
contains the marked prototype. For an eligible cached, text-only Picco page
with anti-aliasing enabled, no pending clean refresh, and a supported combined
absolute grayscale mode, it converts the cached B/W base and overlay masks to
two absolute grayscale planes. It then uses the existing absolute image path
and restores the B/W framebuffer. Other pages retain the existing reader path.
The simulator explicitly enables the conversion for its mock display; it does
not model the device waveform.

The conversion borrows the existing cached planes and allocates a temporary
48,000-byte PSRAM buffer for the B/W base. Allocation failure leaves the
normal path in place. This cost is additional to the existing page cache and
driver buffers; its peak, largest-block impact, lifetime and power cost have
not been measured on device. The SSD2677 absolute image path forces a clean
next B/W refresh. Therefore measure the transition from a cached prototype
page to an uncached page as well as repeated cached turns. Do not assume one
activation means a faster turn or that the image waveform is suitable for text.

The tested Picco's non-tiled reader logs are consistent with the SSD2677 path,
but do not prove the controller identity. Identify the actual controller and
panel before interpreting hardware results. The SDK has multiple Picco panel
variants; an optimization for one is not automatically valid for the others.

## Reproduce the simulator checks

With the Picco simulator configured as described in
[local development](picco-local-development.md):

```sh
mise run build-sim
.venv/bin/python tools/picco/compare_aa_single_pass.py
```

The helper uses only the repository's synthetic EPUB fixture and isolated
temporary SD cards. It compares initial and revisited pages with AA enabled in
all four orientations, checks the prototype marker, and checks that a
monochrome revisit is unchanged and does not enter the prototype. It removes
its temporary files. `XPOINT_TEST_SIMULATOR` can point to a separately built
simulator executable. These are pixel-composition checks, not physical
waveform or timing tests.

The original experiment passed those comparisons, the Picco display-driver
host models, formatting, and a Picco firmware build. The resulting ESP32-S3
application image had a valid checksum and validation hash. A local copy is
`artifacts/picco-experiments/PROTOTYPE-aa-single-pass-2a4992a95716.bin`, with
SHA-256 `2e0e68c2b96a819f3382822a6bbd52357598ddda732baaab788227ccd02506e2`.
It is not the normal `latest` image. Preserve its matching install manifest.

The diagnostics test suite had one pre-existing failure on both this branch
and the unmodified integration checkout: `test_picco_trace_guard.py` uses a
`FakeEnv` without the `Depends` method required by the build script. With the
build-script import path configured, 20 of its 21 tests passed. Do not treat
the full suite as passing until that test is repaired.

## Next physical experiment

1. Identify the device, live firmware, panel/controller, saved reading
   position, original settings, known-good app image and recovery procedure.
   Preserve the SD and flash backups. Review the
   [Picco recovery procedure](picco-backup-recovery.md) and obtain separate
   authorization before installing or restoring an app image; never use
   `pio run -e picco -t upload`.
2. With AA on, compare baseline and prototype builds over the same text-only
   pages and settings. Alternate the order, collect multiple warm cached and
   uncached turns separately, and include scheduled clean refreshes and the
   first B/W page after an absolute page. Record cache hits, render and display
   durations, internal and PSRAM free/largest blocks, and stack high-water.
   Use [page-turn tracing](picco-diagnostics.md#page-turn-tracing); its timing
   is not input-to-visible-page timing.
3. Have the device owner compare legibility, contrast, gray edges, ghosting and
   flashes on the glass over a sustained reading session. Check image pages,
   manual and scheduled clean refreshes, inverted mode, all orientations,
   sleep/wake and transitions back to normal rendering. Consider temperature
   and power effects before drawing a conclusion. Restore the known-good app,
   original settings and reading position after the authorized test.

If the candidate is slower or degrades display quality, discard it and retain
the measurements. If it helps, design and validate a production path rather
than treating the cached-page experiment as complete.
