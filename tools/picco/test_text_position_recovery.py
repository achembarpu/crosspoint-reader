#!/usr/bin/env python3
"""TXT and Markdown cache rebuilds preserve old page-only positions."""

import json
import shutil
import tempfile
from pathlib import Path

import smoke
from progress_fixture import read_saved_progress, seed_legacy_progress
from section_fixture import legacy_section_bytes, published_section


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="text-position-recovery-", dir=smoke.ARTIFACTS))
    enter = ["0:WAIT:Entering activity: Home", "200:TAP:180,345",
             "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
             "0:WAIT:SCREEN:.*sample", "200:TAP:150,140"]
    text = "\n\n".join(f"Paragraph {i}: " + "ordinary reading words and a stable position " * 10
                        for i in range(40))
    for extension in ("txt", "md"):
        fixture = root / f"source.{extension}"
        fixture.write_text(text)
        name = f"source-{extension}"
        smoke.run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*1/[0-9]+", "400:DOWN",
                           "0:WAIT:SCREEN:.*2/[0-9]+", "1000:QUIT"], [], [], fixture,
                           book_name=f"sample.{extension}")
        source_sd = root / name / "sd"
        source_cache, = (source_sd / ".crosspoint").glob("epub_*")
        saved = read_saved_progress(source_cache / "progress.bin")
        if len(saved) != 11 or not int.from_bytes(saved[6:10], "little"):
            raise RuntimeError(f"{extension}: source has no anchored page-two position")
        sd = root / f"repair-{extension}/sd"
        shutil.copytree(source_sd, sd)
        cache, = (sd / ".crosspoint").glob("epub_*")
        current = published_section(cache, 0)
        legacy = legacy_section_bytes(current.read_bytes(), 79)
        for generated in (cache / "sections").glob("0.g*.bin"):
            generated.unlink()
        old = cache / "sections/0.bin"
        old.write_bytes(legacy)
        seed_legacy_progress(cache / "progress.bin", saved[:6])
        bookmark = sd / ".crosspoint/bookmarks/books_sample.json"
        bookmark.parent.mkdir(parents=True, exist_ok=True)
        bookmark.write_text(json.dumps({"bookmarks": [{"summary": "legacy text page", "si": 0,
            "pc": int.from_bytes(saved[4:6], "little"), "pp": 1}]}))
        changed = root / f"changed.{extension}"
        changed.write_text(text + "\n\nExtra trailing text forces a source rebuild.")
        for restart in range(2):
            smoke.run_scenario(root, f"repair-{extension}", enter +
                               ["0:WAIT:SCREEN:.*2/[0-9]+", "1000:QUIT"], [], [], changed,
                               book_name=f"sample.{extension}")
            restored = read_saved_progress(cache / "progress.bin")
            if restored[6:10] != saved[6:10]:
                raise RuntimeError(f"{extension} restart {restart}: text anchor changed")
            if old.read_bytes() != legacy:
                raise RuntimeError(f"{extension} restart {restart}: old layout changed")
    print(f"TXT/Markdown recovery passed; artifacts: {root}")


if __name__ == "__main__":
    main()
