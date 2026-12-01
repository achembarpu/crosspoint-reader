#!/usr/bin/env python3
"""An ambiguous older bookmark is preserved and visibly unavailable after reflow."""

import json
import re
import shutil
import struct
import tempfile
from pathlib import Path

import smoke
from progress_fixture import read_saved_progress, seed_legacy_progress
from section_fixture import legacy_section_bytes, published_section


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="css-bookmark-recovery-", dir=smoke.ARTIFACTS))
    enter = ["0:WAIT:Entering activity: Home", "200:TAP:180,345",
             "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
             "0:WAIT:SCREEN:.*sample", "200:TAP:150,140"]
    smoke.run_scenario(root, "source", enter + ["0:WAIT:SCREEN:.*1/5", "400:DOWN",
                       "0:WAIT:SCREEN:.*2/5", "1000:QUIT"], [], [])
    source_sd = root / "source/sd"
    source_cache, = (source_sd / ".crosspoint").glob("epub_*")
    saved = read_saved_progress(source_cache / "progress.bin")
    target = int.from_bytes(saved[6:10], "little")
    if not target:
        raise RuntimeError("bookmark fixture has no nonzero source anchor")
    sd = root / "repair/sd"
    shutil.copytree(source_sd, sd)
    cache, = (sd / ".crosspoint").glob("epub_*")
    current = published_section(cache, 0)
    old = legacy_section_bytes(current.read_bytes(), 78)
    for generated in (cache / "sections").glob("0.g*.bin"):
        generated.unlink()
    section = cache / "sections/0.bin"
    section.write_bytes(old)
    seed_legacy_progress(cache / "progress.bin", b"\x00\x00\x00\x00" + saved[4:6] + b"\x00" * 5)
    bookmark = sd / ".crosspoint/bookmarks/books_sample.json"
    bookmark.parent.mkdir(parents=True, exist_ok=True)
    bookmark.write_text(json.dumps({"bookmarks": [{"summary": "legacy page", "si": 0,
                                                     "pc": 5, "pp": 1, "percentage": 0.1, "vo": target}]}))
    (sd / ".crosspoint/settings.json").write_text(json.dumps({"fontSize": 18, "screenMargin": 40}))
    css = cache / "css_rules.cache"
    damaged = bytearray(css.read_bytes())
    damaged[0] = 0xff
    css.write_bytes(damaged)
    steps = enter + ["0:WAIT:SCREEN:.*Short Chapter", "1000:SWIPE:240,790,240,570,300",
                     "1600:TAP:400,740", "0:WAIT:SCREEN:.*More.*Bookmark", "500:ENTER",
                     "0:WAIT:SCREEN:.*legacy page", "1000:ENTER", "2000:QUIT"]
    smoke.run_scenario(root, "repair", steps, [], [])
    log = (root / "repair/simulator.log").read_text()
    if re.search(r"SCREEN:.*(?:Saved progress needs.*attention|Bookmark.*unavailable)", log):
        entries = json.loads(bookmark.read_text())["bookmarks"]
        if not any(item.get("summary") == "legacy page" for item in entries):
            raise RuntimeError("unavailable legacy bookmark was lost")
        print(f"CSS bookmark safely unavailable; artifacts: {root}")
        return
    restored = read_saved_progress(cache / "progress.bin")
    page = int.from_bytes(restored[2:4], "little")
    current = published_section(cache, 0).read_bytes()
    count = struct.unpack_from("<H", current, 48)[0]
    table = struct.unpack_from("<I", current, 57)[0]
    if page >= count or table + count * 4 > len(current):
        raise RuntimeError("cannot inspect recovered section's visible-text table")
    offsets = struct.unpack_from(f"<{count}I", current, table)
    if not (offsets[page] <= target and (page + 1 == count or target < offsets[page + 1])):
        raise RuntimeError(f"bookmark target {target} reopened on page {page} at {offsets[page]}")
    print(f"CSS bookmark recovery passed; artifacts: {root}")


if __name__ == "__main__":
    main()
