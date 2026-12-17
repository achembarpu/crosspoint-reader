# Local Picco development

This setup builds the Picco firmware and runs its firmware code in the native
desktop simulator. The baseline was established on Apple Silicon macOS with
CrossPoint `fd4dbe41b165a028e4c3258a22c553eb27033a08` and its pinned recursive
FreeInk SDK submodules. The Picco setup uses the
[CrossPoint simulator fork](https://github.com/achembarpu/crosspoint-simulator)
at `c2ade93cdc60e213ff75b455d99b2fee1fca4445`, published on
`test/picco-profile`. Updating either checkout requires rechecking compatibility.

The silent-restart power-gesture handling adapts upstream commit `867a1210`
by gkaindl and Uri Tauber. Sleep-event selection of a sole saved Wi-Fi network
adapts part of upstream commit `589522ec` by Justin Mitchell. The fork retains
its own recovery, plugin-event and saved-position safeguards.

## Reconciling upstream changes

Use whichever implementation best serves the Picco. Take the upstream
version, keep the fork's version, or combine them according to correctness,
resource use, and maintenance cost. Remove the superseded path and verify
the behavior on the current toolchain and device.

This is a single-user fork. Preserve the active device's reading positions,
bookmarks, annotations, credentials, and files. Let derived caches rebuild
automatically. Keep legacy readers or recovery code only while current user
data depends on them, and use Git for ordinary source recovery.

## First-time setup

Install mise, uv, CMake, Xcode command-line tools and SDL2 (`sdl2-config` must
be on `PATH`). On macOS, Homebrew can supply the missing host tools. In a
fresh workspace, clone the firmware with its recursive submodules and run setup.

```sh
git clone --recurse-submodules --branch dev/picco https://github.com/achembarpu/crosspoint-reader.git crosspoint-dev
cd crosspoint-dev
mise trust
mise install
mise run setup
```

When the sibling `crosspoint-simulator` is absent, setup clones the simulator
fork and checks out the pinned commit in detached HEAD. An existing sibling
checkout can use `test/picco-profile` or detached HEAD at that commit.
Setup creates `.venv` with pioarduino and clang-format and keeps PlatformIO
packages in `.cache/platformio`. It also pins the nested PlatformIO environment used by C3
hybrid builds to the same version without clearing its existing SDK files.
Installing the pin can adjust its Python dependencies. It refuses an
unexpected simulator revision or a different existing `platformio.local.ini`;
inspect those rather than overwriting local work. It writes the upstream macOS
simulator sample to that ignored local file with paths adjusted to the sibling
checkout. Run setup and PlatformIO through mise so both use the same core
directory. On macOS, `mise run build-sim` supplies the selected macOS SDK
path to PlatformIO's native compiler when `SDKROOT` is unset.
Do not run two PlatformIO builds in this checkout simultaneously:
PlatformIO manages a shared build directory and configuration checksum.

## Iteration

```sh
mise run build-picco    # real ESP32-S3 binary, no upload
mise run build-sim      # native Picco simulator
mise run sim            # interactive SDL window; T toggles the slide switch
mise run test-sim       # rebuild, then isolated headless scenarios
mise run test-guide-cover # exercise EPUB guide-cover selection in the simulator
mise run test-spine-resume # verify saved EPUB positions and first-open behavior
mise run test-image-reflow # verify image positions through layout changes
mise run test-picco-drivers # simulator profile and SDK driver models
mise run test-picco-diagnostics # diagnostic protocol, controls and analysis
mise run test-picco-image-version # image descriptor revision and dirty-state checks
mise run test-picco-developer-web # developer settings web API and save failure
mise run test-picco-upload # fake uploader and nonexistent port only
mise run test-host      # upstream and Picco host regression tests
```

The application binary is `.pio/build/picco/firmware.bin`. PlatformIO also
produces `firmware.factory.bin`; do not flash that misleading factory artifact
to Picco. The guard blocks the `erase` and `erase_upload` targets, but it is not
a general guard for every flashing command. Do not use
`pio run -e picco -t upload`: [issue #4248](https://github.com/crosspoint-reader/crosspoint-reader/issues/4248)
reports that it can overwrite the vendor bootloader and part of NVS. The
app-only web flasher is not affected by that issue. Picco cannot use the
firmware's SD or Wi-Fi updater. Preserve a stock flash backup and verify the
selected device and mode before separately authorized flashing.

The ESP-IDF image descriptor reports the CrossPoint version and the first 12
characters of the Git commit; `-dirty` means the checkout had local changes at
build time, including changes in the FreeInk SDK checkout. This is separate from
the version displayed in CrossPoint. Picco builds require Git and readable
firmware and SDK commits, and check the descriptor before writing their install
manifest.

While reading an EPUB on Picco, swipe up from the bottom edge for the reader
menu. Its Contents, Text, and More panels provide chapter navigation, live
text settings, and book actions. The center tap also opens the reader menu
when reader touch controls are enabled. Swipe down from the top for quick
settings; its Home icon returns to the home screen. Either edge gesture
replaces the other sheet when it is open. Most other screens still use the
bottom-edge swipe for Home. XTC books use a simpler menu for their supported
actions because their pages cannot be reflowed.

For an explicitly authorized app-only install over native USB Serial/JTAG, use:

```sh
.venv/bin/python tools/picco/install.py --port /dev/cu.usbmodem21101 .pio/build/picco/firmware.bin
```

Use the actual Picco port and a Picco application image. Keep the generated
`.bin.picco.json` build manifest next to the image when copying it. The installer
checks the image, build configuration, device revision, flash security,
capacity, and stock partition table. Picco builds verify the prebuilt USB and
PSRAM settings, the pinned framework configuration fingerprint, and that the
framework remains unchanged during the build. A framework upgrade must update
the verified fingerprint in the build check and installer together. The
installer writes only the app partition through the ROM bootloader without
compression or the RAM helper. It requires esptool's full-image hash
verification before requesting a separate watchdog reboot. The ROM transfer is
slower; on this Picco one 5.6 MB image took about a minute. Save reading
progress first; these checks do not measure battery charge or prove runtime
behavior. A failure can leave the device in download mode or with an incomplete
app; preserve the recovery and backup data and inspect the error before trying
again.

`test-sim` uses a fresh simulated SD card per scenario, a repository EPUB fixture, simulator HTTP routes
that reject unmatched requests, log-synchronized input and a bounded timeout. It
checks book opening, a page turn and saved progress, plus settings navigation and
the slide switch. Each run prints its artifact directory under
`.cache/picco-tests/`, including logs, SD state and BMP/PNG screenshots. These
files may include simulated book and settings data; remove a run when no longer
needed. The interactive simulator instead uses `fs_` by default; preserve that
directory if it contains work you care about.

The host simulator checks firmware behavior, not actual panel refresh, touch
calibration, physical memory limits, SDMMC, USB, charging or power behavior.
Those need hardware testing. The simulator profile and SDK driver tests exercise
their host models rather than the physical device.

For opt-in USB control, screenshots, traces and live resource samples on a Picco
running this firmware, see [Picco USB diagnostics](picco-diagnostics.md).

LCP downloads require a destination with no existing book, sidecars, or saved
reading state. Use another download folder when the destination is occupied;
renewals cannot replace a book in place. After unlocking, both the EPUB and its
device-wrapped key are staged privately before either public file is installed.
An interruption during publication is retried at startup. If the card or any
copy cannot be verified, the recovery screen blocks reading; retain all copies
and inspect its `/.crosspoint/.lcp/` folder and `INFO.TXT` before resetting.
Installation can temporarily need about three times the downloaded book size
in free SD space. A failed or cancelled passphrase prompt happens before the
book is saved and can be retried normally.

If the reader reports that saved progress needs attention, first retry after
checking the SD card. If the error persists, back up the book and its entire
`/.crosspoint/epub_<hash>/` (EPUB/TXT) or `/.crosspoint/xtc_<hash>/` (XTC)
cache directory before inspecting it. Preserve both
`progress.bin` and `progress.bin.tmp` when present: a temporary file may be the
only recoverable position, but its presence alone does not prove it is complete.
Do not delete or promote either file without inspecting the backup and recovery
context. A metadata-cache error can also be a temporary SD failure; retry before
clearing any cached book data. If indexing still fails, check the original EPUB:
a missing or unreadable chapter can prevent indexing rather than producing an
incomplete cache.

Text and image positions use extended progress records that older firmware
cannot read. Back up the whole book cache before downgrading. When an older
progress record is first updated, a checked `progress.legacy.<number>` copy is
kept in the book cache; do not delete it during recovery. KOReader sync also
backs up the prior position before replacing it. Syncing an image XPath is
temporarily unavailable because it cannot yet identify a specific image safely.
If the saved image cannot be found, enable images or restore the original EPUB and retry. Old records do
not identify individual images, so if the original section cache is missing
or belongs to another book the exact image may no longer be recoverable.

In a restricted macOS sandbox, `mise` may need its state directory redirected
to a writable location and `MISE_TRUSTED_CONFIG_PATHS` set for this checkout.
The installed Xcode compiler can be placed ahead of the system compiler shims
on `PATH` to avoid slow or blocked `xcrun` cache access. `mise run setup` creates
local `gcc` and `g++` aliases when Xcode is in its standard location.

For the read-only backup procedure and current recovery limits, see
[Picco backup and recovery](picco-backup-recovery.md).
