#!/usr/bin/env python3
"""Ensure unreadable cached sections and reading progress survive a retry."""

import os
import tempfile
from pathlib import Path

from section_fixture import published_section

from progress_fixture import read_saved_progress, seed_legacy_progress

import smoke
from test_spine_resume import make_book


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="section-read-failure-", dir=smoke.ARTIFACTS))
    fixture = root / "resume.epub"
    make_book(fixture)
    name = "reader"
    enter = [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
    ]
    smoke.run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*BODY.*TOKEN", "600:QUIT"],
                       [r"SCREEN:.*BODY.*TOKEN"], [], fixture)
    caches = list((root / name / "sd" / ".crosspoint").glob("epub_*"))
    if len(caches) != 1:
        raise RuntimeError(f"expected one book cache, got {caches}")
    cache = caches[0]
    section = published_section(cache, 1)
    progress = cache / "progress.bin"
    seed_legacy_progress(progress, bytes([1]) + bytes(9))
    original_section = section.read_bytes()
    original_progress = read_saved_progress(progress)
    mode = section.stat().st_mode & 0o777
    try:
        section.chmod(0)
        try:
            fd = os.open(section, os.O_RDONLY)
        except PermissionError:
            pass
        else:
            os.close(fd)
            raise RuntimeError("host permits reading mode-000 files; fault not injected")
        smoke.run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*Page load error", "400:QUIT"],
                           [r"SCREEN:.*Page load error"], [], fixture)
    finally:
        if section.exists():
            section.chmod(mode)
    if not section.exists() or section.read_bytes() != original_section or read_saved_progress(progress) != original_progress:
        raise RuntimeError("unreadable section or saved position changed")
    smoke.run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*BODY.*TOKEN", "400:QUIT"],
                       [r"Loaded cache: 1, 0", r"SCREEN:.*BODY.*TOKEN"], [], fixture)


if __name__ == "__main__":
    if os.environ.get("XPOINT_TEST_SIMULATOR"):
        smoke.PROGRAM = Path(os.environ["XPOINT_TEST_SIMULATOR"])
    main()
