#!/usr/bin/env python3
"""An image position and its legacy layout survive CSS cache repair and restart."""

import json
import shutil
import tempfile
import zipfile
from pathlib import Path

from PIL import Image, ImageChops

import smoke
from progress_fixture import read_saved_progress, seed_legacy_progress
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
    # A previous v80 renderer revision may still own a page-only image position.
    # Recover its source anchor before replacing either modern layout slot.
    for progress_size in (None, 4, 6, 11):
        label = f"v80-page-only-{progress_size}" if progress_size else "v80-anchored"
        modern_sd = root / label / "sd"
        shutil.copytree(source_sd, modern_sd)
        modern_cache, = (modern_sd / ".crosspoint").glob("epub_*")
        old_modern = bytearray(legacy_section_bytes(published_section(modern_cache, 0).read_bytes(), 80))
        old_modern[38] = 1
        for generated in (modern_cache / "sections").glob("0.g*.bin"):
            generated.unlink()
        original = modern_cache / "sections/0.g.bin"
        original.write_bytes(old_modern)
        if progress_size:
            position = saved[:10] + b"\x02" if progress_size == 11 else saved[:progress_size]
            seed_legacy_progress(modern_cache / "progress.bin", position)
        for restart in range(2):
            smoke.run_scenario(root, label, enter + ["1000:SHOT:{output}/after.bmp", "1400:QUIT"], [], [], fixture)
            restored = read_saved_progress(modern_cache / "progress.bin")
            if len(restored) != 27 or restored[10:] != saved[10:]:
                raise RuntimeError(f"{label}, restart {restart}: image source identity changed")
            after = Image.open(root / label / "after.bmp").convert("1").crop((60, 14, 420, 614))
            if ImageChops.difference(before, after).getbbox():
                raise RuntimeError(f"{label}, restart {restart}: recovered image differs")
            if not original.exists() or original.read_bytes() != old_modern:
                raise RuntimeError(f"{label}, restart {restart}: previous v80 layout was changed")
    # A page-zero image with two possible v80 owners must not fall through
    # to the fresh-chapter shortcut when the prior layout is ambiguous.
    first_image = root / "image-first.epub"
    with zipfile.ZipFile(fixture) as source, zipfile.ZipFile(first_image, "w", zipfile.ZIP_DEFLATED) as output:
        for item in source.infolist():
            data = source.read(item.filename)
            if item.filename == "OEBPS/chapter0.xhtml":
                data = data.replace(b"<body>", b'<body><div><img src="image0.png" alt=""/></div>', 1)
            output.writestr(item, data)
    smoke.run_scenario(root, "image-first-source", enter + ["1000:QUIT"], [], [], first_image)
    first_sd = root / "image-first-source/sd"
    first_cache, = (first_sd / ".crosspoint").glob("epub_*")
    first_saved = read_saved_progress(first_cache / "progress.bin")
    if len(first_saved) != 27 or first_saved[2:4] != b"\0\0":
        raise RuntimeError("first-image fixture did not save an image on page zero")
    ambiguous_sd = root / "v80-image-zero-ambiguous/sd"
    shutil.copytree(first_sd, ambiguous_sd)
    ambiguous_cache, = (ambiguous_sd / ".crosspoint").glob("epub_*")
    image_layout = bytearray(legacy_section_bytes(published_section(ambiguous_cache, 0).read_bytes(), 80))
    image_layout[38] = 1
    for generated in (ambiguous_cache / "sections").glob("0.g*.bin"):
        generated.unlink()
    primary = ambiguous_cache / "sections/0.g.bin"
    peer = ambiguous_cache / "sections/0.g.alt.bin"
    primary.write_bytes(image_layout)
    peer.write_bytes(image_layout)
    page_only = first_saved[:6]
    seed_legacy_progress(ambiguous_cache / "progress.bin", page_only)
    smoke.run_scenario(root, "v80-image-zero-ambiguous",
                       enter[:-1] + ["0:WAIT:SCREEN:.*Saved progress needs.*attention", "1000:QUIT"], [], [], first_image)
    if read_saved_progress(ambiguous_cache / "progress.bin") != page_only:
        raise RuntimeError("ambiguous page-zero image progress changed")
    if primary.read_bytes() != image_layout or peer.read_bytes() != image_layout:
        raise RuntimeError("ambiguous page-zero image layouts changed")
    print(f"CSS image recovery passed; artifacts: {root}")


if __name__ == "__main__":
    main()
