#!/usr/bin/env python3
"""An image position and its legacy layout survive CSS cache repair and restart."""

import json
import shutil
import tempfile
from pathlib import Path

from PIL import Image, ImageChops

import smoke
from progress_fixture import read_saved_progress
from section_fixture import legacy_section_bytes, published_section
from test_image_reflow import make_fixture


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="css-image-recovery-", dir=smoke.ARTIFACTS))
    fixture = root / "images.epub"
    make_fixture(fixture)
    enter = ["0:WAIT:Entering activity: Home", "200:TAP:180,345",
             "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
             "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
             "0:WAIT:SCREEN:.*[0-9]+/[0-9]+"]
    steps = enter + [f"{n * 500}:DOWN" for n in range(1, 10)]
    smoke.run_scenario(root, "source", steps + ["5500:SHOT:{output}/before.bmp", "6000:QUIT"], [], [], fixture)
    source_sd = root / "source/sd"
    source_cache, = (source_sd / ".crosspoint").glob("epub_*")
    saved = read_saved_progress(source_cache / "progress.bin")
    if len(saved) != 27:
        raise RuntimeError("fixture did not produce an anchored image position")
    sd = root / "repair/sd"
    shutil.copytree(source_sd, sd)
    cache, = (sd / ".crosspoint").glob("epub_*")
    current = published_section(cache, 0)
    old = legacy_section_bytes(current.read_bytes(), 78)
    for generated in (cache / "sections").glob("0.g*.bin"):
        generated.unlink()
    section = cache / "sections/0.bin"
    section.write_bytes(old)
    # The current image is anchored, but this older bookmark still needs the
    # page-only layout. Image pages can share a visible-text offset.
    bookmark = sd / ".crosspoint/bookmarks/books_sample.json"
    bookmark.parent.mkdir(parents=True, exist_ok=True)
    bookmark.write_text(json.dumps({"bookmarks": [{"summary": "image page", "si": 0,
        "pc": int.from_bytes(saved[4:6], "little"), "pp": int.from_bytes(saved[2:4], "little") }]}))
    css = cache / "css_rules.cache"
    damaged = bytearray(css.read_bytes())
    damaged[0] = 0xff
    css.write_bytes(damaged)
    before = Image.open(root / "source/before.bmp").convert("1").crop((60, 14, 420, 614))
    for i in range(2):
        smoke.run_scenario(root, "repair", enter + ["1000:SHOT:{output}/after.bmp", "1400:QUIT"], [], [], fixture)
        restored = read_saved_progress(cache / "progress.bin")
        if len(restored) != 27 or restored[10:] != saved[10:]:
            raise RuntimeError(f"restart {i}: saved image identity changed")
        after = Image.open(root / "repair/after.bmp").convert("1").crop((60, 14, 420, 614))
        if ImageChops.difference(before, after).getbbox():
            raise RuntimeError(f"restart {i}: recovered image differs")
        if not section.exists() or section.read_bytes() != old:
            raise RuntimeError(f"restart {i}: legacy layout was removed or overwritten")
    print(f"CSS image recovery passed; artifacts: {root}")


if __name__ == "__main__":
    main()
