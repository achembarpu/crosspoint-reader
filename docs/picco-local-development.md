# Local Picco development

This setup builds the Picco firmware and runs its firmware code in the native
desktop simulator. The baseline was established on Apple Silicon macOS with
CrossPoint `fd4dbe41b165a028e4c3258a22c553eb27033a08` and its pinned recursive
FreeInk SDK submodules. The simulator is pinned by `tools/picco/setup.py` to
`84c3421da6f707d6ebe919b3fafca7387ff06464`, plus the local Picco profile-test
patch. Updating either checkout requires rechecking their compatibility.

## First-time setup

Install mise, uv, CMake, Xcode command-line tools and SDL2 (`sdl2-config` must
be on `PATH`). On macOS, Homebrew can supply the missing host tools. Then, in
this checkout:

```sh
mise trust
mise install
mise run setup
```

Setup creates `.venv` with pioarduino and clang-format, keeps PlatformIO
packages in `.cache/platformio`, and clones the simulator next to this checkout
if it is missing. It also pins the nested PlatformIO environment used by C3
hybrid builds to the same version without clearing its existing SDK files.
Installing the pin can adjust its Python dependencies. It refuses an
unexpected simulator revision or a different existing `platformio.local.ini`;
inspect those rather than overwriting local work. It writes the upstream macOS
simulator sample to that ignored local file with paths adjusted to the sibling
checkout. Run setup and PlatformIO through mise so both use the same core
directory. On the upstream simulator revision, setup also applies the tracked
test patch to `tests/picco-input.cpp` after checking for conflicting edits.
Alternatively it accepts the local simulator fix commit recorded by setup.
Do not run two PlatformIO builds in this checkout simultaneously:
PlatformIO manages a shared build directory and configuration checksum.

## Iteration

```sh
mise run build-picco    # real ESP32-S3 binary, no upload
mise run build-picco-dev # build and archive a traceable app image (clean checkout)
mise run build-sim      # native Picco simulator
mise run sim            # interactive SDL window; T toggles the slide switch
mise run test-sim       # rebuild, then isolated headless scenarios
mise run test-picco-drivers # simulator profile and SDK driver models
mise run test-host      # upstream CMake/CTest suite
```

The firmware binary is `.pio/build/picco/firmware.bin`. The development artifact
command requires clean source and pinned initialized submodules, rebuilds the
application, then stores the image and its SHA-256, commit, submodules and local
configuration hash in `../artifacts/picco/`. `latest.json` points to the most
recent successful build; older images remain available. The development build's
Settings header shows its short Git commit. The metadata records the local
and effective configuration hashes and PlatformIO version, but does not
guarantee reproducibility.

The Picco has one app slot and cannot use the SD or Wi-Fi firmware updater.
Upstream issue #4248 reports that `pio run -e picco -t upload` can overwrite
the stock bootloader and NVS. Never use it. The Picco app image is intended for
the [CrossPoint web flasher](https://crosspointreader.com/#flash-tools) using
the Picco application-only update path. [Issue #4248](https://github.com/crosspoint-reader/crosspoint-reader/issues/4248)
confirms that the app-only web flasher is unaffected by the PlatformIO upload
bug. Preserve a stock full-flash backup and verify the device and selected mode
before any separately authorized flash. Neither these artifacts nor the
simulator establish hardware safety.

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

In a restricted macOS sandbox, `mise` may need its state directory redirected
to a writable location and `MISE_TRUSTED_CONFIG_PATHS` set for this checkout.
The installed Xcode compiler can be placed ahead of the system compiler shims
on `PATH` to avoid slow or blocked `xcrun` cache access. `mise run setup` creates
local `gcc` and `g++` aliases when Xcode is in its standard location.
