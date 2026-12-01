#!/usr/bin/env python3
"""Do not mistake an unrecoverable prior v80 page zero for an empty chapter."""

import shutil
import tempfile
from pathlib import Path

import smoke
from progress_fixture import read_saved_progress, seed_legacy_progress
from section_fixture import published_section
from test_css_progress_recovery import separate_simulated_cluster


def main():
    root = Path(tempfile.mkdtemp(prefix="css-v80-page-zero-", dir=smoke.ARTIFACTS))
    enter = ["0:WAIT:Entering activity: Home", "200:TAP:180,345",
             "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
             "0:WAIT:SCREEN:.*sample", "200:TAP:150,140"]
    smoke.run_scenario(root, "source", enter + ["0:WAIT:SCREEN:.*1/5", "1000:QUIT"], [], [])
    source_sd = root / "source/sd"
    for slot in ("primary", "alternate"):
        name = f"stale-{slot}"
        sd = root / name / "sd"
        shutil.copytree(source_sd, sd)
        cache, = (sd / ".crosspoint").glob("epub_*")
        old = published_section(cache, 0)
        old_bytes = old.read_bytes()
        if not old_bytes or old_bytes[0] != 80:
            raise RuntimeError("fixture did not publish a v80 layout")
        target = cache / "sections" / ("0.g.bin" if slot == "primary" else "0.g.alt.bin")
        if old != target:
            if target.exists():
                raise RuntimeError("unexpected second published slot")
            old.rename(target)
        progress = bytes(4)  # Legacy four-byte spine 0 / page 0.
        seed_legacy_progress(cache / "progress.bin", progress)
        css = cache / "css_rules.cache"
        damaged = bytearray(css.read_bytes())
        damaged[0] = 0xff
        css.write_bytes(damaged)
        separate_simulated_cluster(css, cache, root / name / "inode-fixture")
        smoke.run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*Saved progress needs attention", "1000:QUIT"], [], [])
        if read_saved_progress(cache / "progress.bin") != progress:
            raise RuntimeError(f"{slot}: unrecoverable progress changed")
        if target.read_bytes() != old_bytes:
            raise RuntimeError(f"{slot}: old v80 layout changed")
    print(f"Stale v80 page-zero progress preserved; artifacts: {root}")


if __name__ == "__main__":
    main()
