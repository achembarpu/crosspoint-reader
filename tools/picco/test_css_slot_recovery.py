#!/usr/bin/env python3
"""Unknown section slots are preserved when no safe output slot is available."""

import shutil
import struct
import tempfile
from pathlib import Path

import smoke
from progress_fixture import read_saved_progress, seed_legacy_progress
from section_fixture import legacy_section_bytes, published_section


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="css-slot-recovery-", dir=smoke.ARTIFACTS))
    enter = ["0:WAIT:Entering activity: Home", "200:TAP:180,345",
             "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
             "0:WAIT:SCREEN:.*sample", "200:TAP:150,140"]
    smoke.run_scenario(root, "source", enter + ["0:WAIT:SCREEN:.*1/5", "400:DOWN",
                       "0:WAIT:SCREEN:.*2/5", "1000:QUIT"], [], [])
    source_sd = root / "source/sd"
    source_cache, = (source_sd / ".crosspoint").glob("epub_*")
    saved = read_saved_progress(source_cache / "progress.bin")
    sd = root / "repair/sd"
    shutil.copytree(source_sd, sd)
    cache, = (sd / ".crosspoint").glob("epub_*")
    current = published_section(cache, 0)
    legacy = legacy_section_bytes(current.read_bytes(), 79)
    for generated in (cache / "sections").glob("0.g*.bin"):
        generated.unlink()
    old = cache / "sections/0.bin"
    old.write_bytes(legacy)
    first = cache / "sections/0.g2.bin"
    second = cache / "sections/0.g2.alt.bin"
    first.write_bytes(b"unknown primary recovery data")
    second.write_bytes(b"unknown alternate recovery data")
    seed_legacy_progress(cache / "progress.bin", saved[:6])
    css = cache / "css_rules.cache"
    damaged = bytearray(css.read_bytes())
    damaged[0] = 0xff
    css.write_bytes(damaged)
    last_progress = None
    for restart in range(2):
        smoke.run_scenario(root, "repair", enter + [
            "0:WAIT:SCREEN:.*(?:Reading cache unavailable|Cannot open file)", "1000:QUIT"], [], [])
        log = (root / "repair/simulator.log").read_text()
        progress = read_saved_progress(cache / "progress.bin")
        if "No safely reusable section slot" in log:
            if progress[6:10] != saved[6:10]:
                raise RuntimeError(f"restart {restart}: recovered source position changed")
        elif "Failed to load EPUB" not in log or progress != saved[:6]:
            raise RuntimeError(f"restart {restart}: CSS failure did not preserve old progress")
        if last_progress is not None and progress != last_progress:
            raise RuntimeError(f"restart {restart}: saved progress changed on retry")
        last_progress = progress
        if old.read_bytes() != legacy or first.read_bytes() != b"unknown primary recovery data" or \
                second.read_bytes() != b"unknown alternate recovery data":
            raise RuntimeError(f"restart {restart}: recovery data was removed or overwritten")
    for suffix in (".part", ".bak"):
        name = "foreign-" + suffix[1:]
        sd = root / name / "sd"
        shutil.copytree(source_sd, sd)
        cache, = (sd / ".crosspoint").glob("epub_*")
        artifact = cache / ("sections/0.g2.bin" + suffix)
        artifact.write_bytes(b"foreign section recovery artifact")
        css = cache / "css_rules.cache"
        damaged = bytearray(css.read_bytes())
        damaged[0] = 0xff
        css.write_bytes(damaged)
        # A foreign section artifact can prevent CSS transaction cleanup
        # before the reader reaches section setup, yielding the file-open dialog.
        smoke.run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*(?:Reading cache unavailable|Cannot open file)",
                                                "1000:QUIT"], [], [])
        if artifact.read_bytes() != b"foreign section recovery artifact":
            raise RuntimeError(f"foreign {suffix} was removed or adopted")
    # A partial in either slot cannot be selected when its peer is present
    # but too short to identify; the peer may own a complete saved layout.
    for partial_primary in (True, False):
        name = f"partial-peer-{int(partial_primary)}"
        sd = root / name / "sd"
        shutil.copytree(source_sd, sd)
        cache, = (sd / ".crosspoint").glob("epub_*")
        original = published_section(cache, 0).read_bytes()
        for generated in (cache / "sections").glob("0.g*.bin"):
            generated.unlink()
        partial = bytearray(original)
        partial[0] = 199
        partial.extend(struct.pack("<II", 1, 1))
        first = cache / "sections/0.g2.bin"
        second = cache / "sections/0.g2.alt.bin"
        partial_path, unreadable_path = (first, second) if partial_primary else (second, first)
        partial_path.write_bytes(partial)
        unreadable_path.write_bytes(bytes([83]))
        prior = read_saved_progress(cache / "progress.bin")
        smoke.run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*(?:Reading cache unavailable|Page load error)", "1000:QUIT"], [], [])
        if partial_path.read_bytes() != partial or unreadable_path.read_bytes() != bytes([83]):
            raise RuntimeError(f"{name}: ambiguous peer was changed")
        if read_saved_progress(cache / "progress.bin") != prior:
            raise RuntimeError(f"{name}: saved progress changed")
    print(f"No-safe-slot recovery passed; artifacts: {root}")


if __name__ == "__main__":
    main()
