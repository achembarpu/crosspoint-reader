#!/usr/bin/env python3
"""Check Lyra Home progress and missing-progress rendering in the Picco simulator."""

import json
import re
import shutil
import struct
import tempfile
from pathlib import Path

from progress_fixture import seed_legacy_progress
from smoke import ARTIFACTS, run_scenario
from test_spine_resume import make_book


def main() -> None:
    ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="lyra-home-progress-", dir=ARTIFACTS))
    fixture = root / "book.epub"
    make_book(fixture)

    # Build genuine metadata with the existing reader, then clone its SD card.
    run_scenario(root, "seed", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*BODY.*TOKEN", "400:QUIT",
    ], [], [], fixture)
    seed_sd = root / "seed/sd"
    cache_dirs = list((seed_sd / ".crosspoint").glob("epub_*"))
    if len(cache_dirs) != 1:
        raise RuntimeError(f"expected one EPUB cache, got {cache_dirs}")
    cache_name = cache_dirs[0].name

    title = "A notably long book title that wraps across several lines while leaving room for progress"
    recent = {"books": [{"path": "/books/sample.epub", "title": title, "author": "QzAuth", "coverBmpPath": ""}]}
    # Home returns to portrait after reading; both persisted reader orientations
    # are included to catch a stale orientation on re-entry.
    for orientation in (0, 1):
        for kind in ("missing", "zero", "partial", "complete"):
            name = f"{kind}-orientation-{orientation}"
            sd = root / name / "sd"
            shutil.copytree(seed_sd, sd)
            config = sd / ".crosspoint"
            (config / "settings.json").write_text(json.dumps({"uiTheme": 1, "orientation": orientation}))
            (config / "recent.json").write_text(json.dumps(recent))
            progress = config / cache_name / "progress.bin"
            for path in (progress, progress.with_name("progress.0"), progress.with_name("progress.1")):
                path.unlink(missing_ok=True)
            if kind != "missing":
                values = {"zero": (0, 0, 10), "partial": (0, 5, 10), "complete": (2, 0, 0)}[kind]
                seed_legacy_progress(progress, struct.pack("<HHH", *values))
            before = {p.name: p.read_bytes() for p in progress.parent.glob("progress.*") if p.is_file()}
            run_scenario(root, name, [
                "0:WAIT:Entering activity: Home", "0:WAIT:SCREEN:.*QzAuth",
                "400:SHOT:{output}/home.bmp", "600:QUIT",
            ], [], ["home.bmp"], fixture)
            after = {p.name: p.read_bytes() for p in progress.parent.glob("progress.*") if p.is_file()}
            if before != after:
                raise RuntimeError(f"{name}: Home changed saved progress; artifacts: {root / name}")
            lines = [line for line in (root / name / "simulator.log").read_text().splitlines()
                     if line.startswith("[SIM] SCREEN:") and "QzAuth" in line]
            if not lines:
                raise RuntimeError(f"{name}: book details absent; artifacts: {root / name}")
            if "notably" not in lines[-1]:
                raise RuntimeError(f"{name}: long title missing: {lines[-1]}")
            # Battery percentage, if shown, precedes the book details.
            suffix = lines[-1].split("QzAuth", 1)[1]
            match = re.match(r"\s*\|\s*(\d{1,3})%\s*(?:\||$)", suffix)
            if kind == "missing":
                if match:
                    raise RuntimeError(f"{name}: unexpected progress indicator: {lines[-1]}")
            elif not match:
                raise RuntimeError(f"{name}: missing progress indicator: {lines[-1]}")
            else:
                value = int(match.group(1))
                if (kind == "zero" and value != 0 or kind == "partial" and not 0 < value < 100 or
                        kind == "complete" and value != 100):
                    raise RuntimeError(f"{name}: unexpected progress {value}")

    # A missing recent book must not get a progress label or crash the theme.
    name = "no-recent-book"
    sd = root / name / "sd"
    shutil.copytree(seed_sd, sd)
    config = sd / ".crosspoint"
    (config / "settings.json").write_text(json.dumps({"uiTheme": 1}))
    (config / "recent.json").write_text(json.dumps({"books": []}))
    run_scenario(root, name, ["0:WAIT:Entering activity: Home", "400:SHOT:{output}/home.bmp", "600:QUIT"],
                 [], ["home.bmp"], fixture)
    log = (root / name / "simulator.log").read_text()
    if "QzAuth" in log or "No open book" not in log:
        raise RuntimeError(f"{name}: empty Home state is wrong; artifacts: {root / name}")


if __name__ == "__main__":
    main()
