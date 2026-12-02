#!/usr/bin/env python3
"""Verify formatted Markdown opens, navigates headings, and resumes old positions."""

import struct
import tempfile
from pathlib import Path

from progress_fixture import progress_files, read_saved_progress, seed_legacy_progress
import smoke
from test_reader_search import OPEN_BOOK


CONTENTS = [
    "500:SWIPE:240,790,240,570,300", "0:WAIT:SCREEN:.*Contents.*Text.*More",
    "500:TAP:80,740", "0:WAIT:SCREEN:.*Contents.*Opening.*Destination",
]


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="formatted-md-", dir=smoke.ARTIFACTS))
    fixture = root / "notes"
    opening = "# Opening\n\n**Fresh** notes with *emphasis*.\n\n"
    passage = "A series of ordinary words fills the page and creates a later position.\n\n" * 24
    destination = "## Destination\n\nResume marker is in this passage.\n\n"
    fixture.write_text(opening + passage + destination)
    smoke.run_scenario(root, "headings", OPEN_BOOK + CONTENTS + [
        "500:TAP:120,675", "0:WAIT:SCREEN:.*Destination.*Resume.*marker",
        "600:QUIT",
    ], [], [], fixture, "sample.markdown")
    moved, = progress_files(root / "headings")
    assert int.from_bytes(read_saved_progress(moved)[2:4], "little") > 0

    smoke.run_scenario(root, "upgrade", OPEN_BOOK + ["500:QUIT"], [], [], fixture, "sample.md")
    progress, = progress_files(root / "upgrade")
    cached = progress.parent / "html/0.html"
    cached.write_bytes(cached.read_bytes().replace(b"MD_CACHE_VERSION: 3", b"MD_CACHE_VERSION: 2"))
    # Old Markdown counted plain visible codepoints, excluding line breaks
    # that were emitted as <br/> and including the XML body's initial newline.
    offset = 1 + len((opening + passage).replace("\n", ""))
    seed_legacy_progress(progress, struct.pack("<HHHIB", 0, 0, 1, offset, 0))
    smoke.run_scenario(root, "upgrade", OPEN_BOOK + [
        "0:WAIT:SCREEN:.*Destination.*Resume.*marker", "500:QUIT",
    ], [r"HTML cache version mismatch"], [], fixture, "sample.md")
    assert b"MD_CACHE_VERSION: 3" in cached.read_bytes()
    assert int.from_bytes(read_saved_progress(progress)[2:4], "little") > 0


if __name__ == "__main__":
    main()
