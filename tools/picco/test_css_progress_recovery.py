#!/usr/bin/env python3
"""Keep page-only positions readable when CSS cache repair repaginates a book."""

import json
import shutil
import struct
import tempfile
from pathlib import Path

from PIL import Image, ImageChops

from progress_fixture import read_saved_progress, seed_legacy_progress
from section_fixture import SECTION_VERSION, legacy_section_bytes, published_section
from smoke import ARTIFACTS, run_scenario


def separate_simulated_cluster(css: Path, cache: Path, scratch: Path) -> None:
    # The simulator represents a FAT cluster as inode | 2, which can make
    # unrelated host files look cross-linked. Keep this recovery fixture's
    # CSS allocation distinct so it exercises repagination rather than that
    # conservative false-positive path.
    occupied = {path.stat().st_ino | 2 for path in cache.rglob("*") if path.is_file() and path != css}
    occupied.update(path.stat().st_ino | 2 for path in cache.parent.iterdir() if path.is_file())
    for directory in ("bookmarks", "bookmarks-owned", "clippings"):
        global_dir = cache.parent / directory
        if global_dir.is_dir():
            occupied.update(path.stat().st_ino | 2 for path in global_dir.rglob("*") if path.is_file())
    scratch.mkdir(parents=True, exist_ok=True)
    payload = css.read_bytes()
    for i in range(64):
        candidate = scratch / f"candidate-{i}"
        candidate.write_bytes(payload)
        inode = candidate.stat().st_ino
        if (inode | 2) not in occupied and inode % 4 in (2, 3):
            css.rename(scratch / "original-css")
            candidate.rename(css)
            return
    raise RuntimeError("could not establish distinct simulator allocation identities")


def main() -> None:
    ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="css-progress-recovery-", dir=ARTIFACTS))
    enter = ["0:WAIT:Entering activity: Home", "200:TAP:180,345",
             "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
             "0:WAIT:SCREEN:.*sample", "200:TAP:150,140"]
    run_scenario(root, "source", enter + ["0:WAIT:SCREEN:.*1/5", "400:DOWN",
                 "0:WAIT:SCREEN:.*2/5", "600:SHOT:{output}/before.bmp", "1000:QUIT"], [], [])
    source_sd = root / "source/sd"
    source_cache, = (source_sd / ".crosspoint").glob("epub_*")
    saved = read_saved_progress(source_cache / "progress.bin")
    section_bytes = published_section(source_cache, 0).read_bytes()
    if not section_bytes or section_bytes[0] != SECTION_VERSION:
        raise RuntimeError("source did not produce the current section version")
    before = Image.open(root / "source/before.bmp").convert("1").crop((0, 0, 480, 760))

    for version, partial in ((78, False), (79, False), (78, True), (79, True),
                             (80, False), (80, True)):
        for size in (4, 6, 10, 11):
            label = f"v{version}-{'partial' if partial else 'complete'}-{size}"
            sd = root / label / "sd"
            shutil.copytree(source_sd, sd)
            cache, = (sd / ".crosspoint").glob("epub_*")
            for generated in (cache / "sections").glob("0.g*.bin"):
                generated.unlink()
            section = cache / ("sections/0.g.bin" if version == 80 else "sections/0.bin")
            old = bytearray(legacy_section_bytes(section_bytes, version))
            if version == 80:
                old[38] = 1  # Layout revision before vector style selection.
            old[0] = 0xfe - (version - 28) if partial else version
            if partial:
                old.extend(struct.pack("<II", 1, 1))
            section.write_bytes(old)
            position = saved[:10] + b"\x02" if size == 11 else saved[:size]
            seed_legacy_progress(cache / "progress.bin", position)
            # This pre-offset bookmark still needs the old page layout even
            # after the current progress has been upgraded.
            bookmark = sd / ".crosspoint/bookmarks/books_sample.json"
            bookmark.parent.mkdir(parents=True, exist_ok=True)
            bookmark_data = {"bookmarks": [{"xpath": "", "percentage": 0.1,
                                               "summary": "legacy page", "si": 0,
                                               "pc": 5, "pp": 1}]}
            bookmark.write_text(json.dumps(bookmark_data))
            if version != 80:
                css = cache / "css_rules.cache"
                damaged = bytearray(css.read_bytes())
                damaged[0] = 0xff
                css.write_bytes(damaged)
                separate_simulated_cluster(css, cache, root / label / "inode-fixture")
            run_scenario(root, label, enter + ["0:WAIT:SCREEN:.*2/5",
                         "700:SHOT:{output}/after.bmp", "1200:QUIT"], [], [])
            restored = read_saved_progress(cache / "progress.bin")
            if restored[:4] != saved[:4] or restored[6:10] != saved[6:10]:
                raise RuntimeError(f"{label}: legacy position was not recovered")
            after = Image.open(root / label / "after.bmp").convert("1").crop((0, 0, 480, 760))
            if ImageChops.difference(before, after).getbbox():
                raise RuntimeError(f"{label}: recovered page differs")
            # Bookmarks or clippings can still refer to the old layout after
            # progress is upgraded, so opening the book must not delete it.
            if json.loads(bookmark.read_text()) != bookmark_data:
                raise RuntimeError(f"{label}: legacy bookmark was changed")
            if not section.exists() or section.read_bytes() != old:
                raise RuntimeError(f"{label}: old layout was removed or overwritten")
    # Page-only data does not identify which of two layouts owns it.
    # Preserve both layouts and the exact progress rather than guessing.
    for page in (0, 1):
        label = f"v80-ambiguous-page-{page}"
        sd = root / label / "sd"
        shutil.copytree(source_sd, sd)
        cache, = (sd / ".crosspoint").glob("epub_*")
        for generated in (cache / "sections").glob("0.g*.bin"):
            generated.unlink()
        old = bytearray(legacy_section_bytes(section_bytes, 80))
        old[38] = 1
        primary = cache / "sections/0.g.bin"
        peer = cache / "sections/0.g.alt.bin"
        primary.write_bytes(old)
        peer.write_bytes(old)
        progress = bytearray(saved[:6])
        progress[2:4] = page.to_bytes(2, "little")
        seed_legacy_progress(cache / "progress.bin", progress)
        run_scenario(root, label, enter + ["0:WAIT:SCREEN:.*Saved progress needs.*attention", "1000:QUIT"], [], [])
        if read_saved_progress(cache / "progress.bin") != progress:
            raise RuntimeError(f"{label}: ambiguous v80 position changed")
        if primary.read_bytes() != old or peer.read_bytes() != old:
            raise RuntimeError(f"{label}: ambiguous v80 layouts changed")
    print(f"CSS progress recovery passed; artifacts: {root}")


if __name__ == "__main__":
    main()
