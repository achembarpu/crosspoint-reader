#!/usr/bin/env python3
"""An image bookmark identifies the same source occurrence after reflow and restart."""

import json
import re
import struct
import tempfile
from pathlib import Path

import smoke
from bookmark_fixture import owned_bookmark
from progress_fixture import read_saved_progress
from test_image_reflow import make_fixture


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="image-bookmark-recovery-", dir=smoke.ARTIFACTS))
    fixture = root / "images.epub"
    make_fixture(fixture)
    enter = ["0:WAIT:Entering activity: Home", "200:TAP:180,345",
             "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
             "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
             "0:WAIT:SCREEN:.*[0-9]+/[0-9]+"]
    steps = enter + [f"{n * 500}:DOWN" for n in range(1, 10)] + [
        "5500:SWIPE:240,790,240,570,300", "6500:TAP:400,740",
        "0:WAIT:SCREEN:.*More.*Toggle Bookmark", "500:ENTER",
        "0:WAIT:SCREEN:.*Bookmark Added", "1000:QUIT"]
    smoke.run_scenario(root, "reading", steps, [], [], fixture)
    sd = root / "reading/sd"
    cache, = (sd / ".crosspoint").glob("epub_*")
    original = read_saved_progress(cache / "progress.bin")
    if len(original) != 27:
        raise RuntimeError("bookmark fixture did not land on an image page")
    base = owned_bookmark(sd, "/books/sample.epub")
    if not (base.parent / (base.name + ".owner")).is_file():
        raise RuntimeError("bookmark owner marker is missing")
    snapshots = [p for p in (Path(str(base) + ".0"), Path(str(base) + ".1")) if p.is_file()]
    if not snapshots:
        raise RuntimeError("bookmark snapshot is missing")
    raw = snapshots[-1].read_bytes()
    if raw[:4] != b"BKS2" or len(raw) != 36 + struct.unpack_from("<I", raw, 24)[0]:
        raise RuntimeError("invalid bookmark snapshot")
    records = json.loads(raw[36:])["bookmarks"]
    if len(records) != 1 or any(records[0].get(key) != int.from_bytes(original[pos:pos + 4], "little")
                                for key, pos in (("io", 11), ("ii", 15), ("ic", 19), ("iz", 23))):
        raise RuntimeError("bookmark image identity does not match saved progress")
    offset = int.from_bytes(original[11:15], "little")
    occurrence = int.from_bytes(original[15:19], "little")
    # Move away, reopen with a different layout and regenerated CSS, and use
    # the actual bookmark menu rather than trusting its old page number.
    smoke.run_scenario(root, "reading", enter + ["500:UP", "1000:QUIT"], [], [], fixture)
    (sd / ".crosspoint/settings.json").write_text(json.dumps({"fontSize": 18, "screenMargin": 40}))
    css = cache / "css_rules.cache"
    damaged = bytearray(css.read_bytes())
    damaged[0] = 0xff
    css.write_bytes(damaged)
    steps = enter + ["500:SWIPE:240,790,240,570,300", "1100:TAP:400,740",
                     "0:WAIT:SCREEN:.*More.*Bookmarks", "500:ENTER",
                     "0:WAIT:Entering activity: EpubReaderBookmarks", "500:ENTER",
                     rf"0:WAIT:Rendering image at .*img_0_x{offset}_{occurrence}\.", "1200:QUIT"]
    smoke.run_scenario(root, "reading", steps, [], [], fixture)
    restored = read_saved_progress(cache / "progress.bin")
    if len(restored) != 27 or restored[10:] != original[10:]:
        raise RuntimeError("bookmark navigation selected a different image occurrence")
    smoke.run_scenario(root, "reading", enter + [
        rf"0:WAIT:Rendering image at .*img_0_x{offset}_{occurrence}\.", "1000:QUIT"], [], [], fixture)
    if read_saved_progress(cache / "progress.bin")[10:] != original[10:]:
        raise RuntimeError("image bookmark identity changed after restart")
    print(f"Image bookmark recovery passed; artifacts: {root}")


if __name__ == "__main__":
    main()
