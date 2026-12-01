#!/usr/bin/env python3
"""Exercise checked Home progress with synthetic EPUB, TXT and Markdown books.

Run after building the Picco simulator. The unreadable case requires a host user
that cannot read mode-000 files; it fails explicitly if permissions are bypassed.
"""

import json
import os
import re
import shutil
import struct
import tempfile
from pathlib import Path

from progress_fixture import seed_legacy_progress
from smoke import ARTIFACTS, PROGRAM, run_scenario
from test_spine_resume import make_book


def seed_book(root: Path, fixture: Path, extension: str) -> tuple[Path, str, str]:
    name = f"seed-{extension}"
    sd = root / name / "sd"
    book_name = "sample.epub" if extension == "epub" else f"aaa.{extension}"
    if extension != "epub":
        books = sd / "books"
        books.mkdir(parents=True)
        (books / book_name).write_text("# SYNTHETIC MARKER\n\n" + "Reading sample text. " * 100)
    run_scenario(root, name, [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        f"0:WAIT:SCREEN:.*{Path(book_name).stem}", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*" + ("BODY.*TOKEN" if extension == "epub" else "SYNTHETIC.*MARKER"),
        "400:QUIT",
    ], [], [], fixture)
    caches = list((sd / ".crosspoint").glob("epub_*"))
    if len(caches) != 1 or not (caches[0] / "book.bin").is_file():
        raise RuntimeError(f"{name}: expected one populated book cache; artifacts: {root / name}")
    return sd, caches[0].name, book_name


def progress_snapshot(cache: Path) -> dict[str, bytes]:
    return {path.name: path.read_bytes() for path in cache.glob("progress.*") if path.is_file()}


def run_case(root: Path, fixture: Path, seed: tuple[Path, str, str], name: str,
             theme: int, failure: str = "") -> None:
    source_sd, cache_name, book_name = seed
    sd = root / name / "sd"
    shutil.copytree(source_sd, sd)
    config = sd / ".crosspoint"
    (config / "settings.json").write_text(json.dumps({"uiTheme": theme, "homeCoverGrayscale": 0}))
    (config / "recent.json").write_text(json.dumps({"books": [{
        "path": f"/books/{book_name}", "title": "QzBook", "author": "QzAuthor", "coverBmpPath": "",
    }]}))
    cache = config / cache_name
    progress = cache / "progress.bin"
    # Text books have one spine: halfway is exactly 50%. The EPUB's first
    # spine at page zero is exactly 0%, independent of chapter lengths.
    expected = 0 if book_name.endswith(".epub") else 50
    seed_legacy_progress(progress, struct.pack("<HHH", 0, 0 if expected == 0 else 5, 10))
    before = progress_snapshot(cache)
    metadata = cache / "book.bin"
    if failure == "truncated":
        # The version is present but its following four-byte LUT offset is short.
        metadata.write_bytes(metadata.read_bytes()[:3])
    elif failure == "corrupt":
        data = bytearray(metadata.read_bytes())
        lut = struct.unpack_from("<I", data, 1)[0]
        struct.pack_into("<I", data, lut, 1)  # first spine points into the header
        metadata.write_bytes(data)
    elif failure not in ("", "unreadable"):
        raise ValueError(failure)

    mode = metadata.stat().st_mode & 0o777
    try:
        if failure == "unreadable":
            metadata.chmod(0)
            try:
                fd = os.open(metadata, os.O_RDONLY)
            except PermissionError:
                pass
            else:
                os.close(fd)
                raise RuntimeError("host permits reading mode-000 files; fault not injected")
        run_scenario(root, name, [
            "0:WAIT:Entering activity: Home", "0:WAIT:SCREEN:.*QzAuthor",
            "400:SHOT:{output}/home.bmp", "600:QUIT",
        ], [], ["home.bmp"], fixture)
    finally:
        metadata.chmod(mode)
    if progress_snapshot(cache) != before:
        raise RuntimeError(f"{name}: Home changed saved progress; artifacts: {root / name}")
    lines = [line for line in (root / name / "simulator.log").read_text().splitlines()
             if line.startswith("[SIM] SCREEN:") and "QzAuthor" in line]
    if not lines:
        raise RuntimeError(f"{name}: recent book absent; artifacts: {root / name}")
    # Match a whole screen text item: the battery percentage is a separate item.
    shown = bool(re.search(rf"(?:^|\|)\s*{expected}%\s*(?:\||$)", lines[-1]))
    if shown == bool(failure):
        raise RuntimeError(f"{name}: incorrect progress indicator: {lines[-1]}")


def main() -> None:
    if not PROGRAM.is_file():
        raise SystemExit("Simulator not built; run mise run build-sim first")
    ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="home-progress-lookup-", dir=ARTIFACTS))
    print(f"Artifacts: {root}", flush=True)
    fixture = root / "book.epub"
    make_book(fixture)
    seeds = {extension: seed_book(root, fixture, extension) for extension in ("epub", "txt", "md")}
    for extension in ("txt", "md"):
        for theme in (1, 4):
            run_case(root, fixture, seeds[extension], f"{extension}-theme-{theme}", theme)
    for theme in (1, 4):
        run_case(root, fixture, seeds["epub"], f"epub-valid-theme-{theme}", theme)
        for failure in ("corrupt", "truncated", "unreadable"):
            run_case(root, fixture, seeds["epub"], f"epub-{failure}-theme-{theme}", theme, failure)


if __name__ == "__main__":
    main()
