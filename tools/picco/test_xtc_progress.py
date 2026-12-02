#!/usr/bin/env python3
"""Check saved XTC progress survives unreadable and interrupted replacement cases."""

import os
from pathlib import Path

from progress_fixture import active_progress_file, read_saved_progress, seed_legacy_progress
import re
import struct
import subprocess
import tempfile
import threading
import time

from smoke import ARTIFACTS, PROGRAM, ROOT


def make_book(path: Path, with_chapters: bool = False,
              page_magics: tuple[int, int] = (0x00475458, 0x00475458)) -> None:
    # Two complete 16x16 pages in an XTC container. XTH has two bit planes.
    page_count = 2
    table_offset = 56 + (96 if with_chapters else 0)
    first_page = table_offset + page_count * 16
    pages = []
    for magic, byte in zip(page_magics, (0xFF, 0xAA)):
        bitmap = bytes([byte]) * (64 if magic == 0x00485458 else 32)
        pages.append(struct.pack("<IHHBBIQ", magic, 16, 16, 0, 0, len(bitmap), 0) + bitmap)
    header = struct.pack("<IBBHBBBBIQQQQII", 0x00435458, 1, 0, page_count, 0, 0, 0, int(with_chapters),
                         0, 0, table_offset, first_page, 0, 56 if with_chapters else 0, 0)
    chapter = bytearray(96) if with_chapters else bytearray()
    if with_chapters:
        chapter[:5] = b"Start"
        struct.pack_into("<HH", chapter, 80, 1, page_count)
    table = bytearray()
    offset = first_page
    for page in pages:
        table.extend(struct.pack("<QIHH", offset, len(page), 16, 16))
        offset += len(page)
    path.write_bytes(header + chapter + table + b"".join(pages))


def main() -> None:
    ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="xtc-progress-", dir=ARTIFACTS))
    sd = root / "sd"
    (sd / "books").mkdir(parents=True)
    make_book(sd / "books" / "sample.xtc")
    program = Path(os.environ.get("XPOINT_TEST_SIMULATOR", str(PROGRAM)))
    steps_to_book = [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
    ]

    def run(label: str, checks: list[str], wait_for: str, extra_steps: list[str] | None = None) -> None:
        env = {key: value for key, value in os.environ.items() if not key.startswith("CROSSPOINT_SIM_")}
        env.update(SDL_VIDEODRIVER="dummy", CROSSPOINT_SIM_SD=str(sd), CROSSPOINT_SIM_SCREEN_TEXT="1",
                   CROSSPOINT_SIM_WAIT_TIMEOUT_MS="15000",
                   CROSSPOINT_SIM_INPUT_SCRIPT=";".join(
                       steps_to_book + (extra_steps or [f"0:WAIT:{wait_for}", "400:QUIT"])))
        result = subprocess.run([str(program)], cwd=ROOT, env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, timeout=60, check=False)
        (root / f"{label}.log").write_text(result.stdout)
        if result.returncode or any(not re.search(pattern, result.stdout) for pattern in checks):
            raise RuntimeError(f"{label} failed; see {root / (label + '.log')}")

    run("first-open", [r"Rendered page 1/2"], r"Rendered page 1/2")
    run("bottom-swipe-without-chapters", [r"SCREEN:.*No chapters.*Go to"], "", [
        "0:WAIT:Rendered page 1/2", "500:SWIPE:240,790,240,570,300",
        "0:WAIT:SCREEN:.*No chapters.*Go to", "500:QUIT",
    ])
    if "Exiting activity: XtcReader" in (root / "bottom-swipe-without-chapters.log").read_text():
        raise RuntimeError("bottom swipe unexpectedly left the XTC reader")
    run("menu-percent-cancel", [r"Entering activity: EpubReaderPercentSelection"], "", [
        "0:WAIT:Rendered page 1/2", "500:SWIPE:240,790,240,570,300",
        "0:WAIT:SCREEN:.*No chapters.*Go to", "300:DOWN", "500:ENTER",
        "0:WAIT:Entering activity: EpubReaderPercentSelection", "500:TAP:10,10",
        "0:WAIT:Exiting activity: EpubReaderPercentSelection",
        "0:WAIT:Rendered page 1/2", "500:QUIT",
    ])
    run("menu-percent-confirm", [r"Entering activity: EpubReaderPercentSelection"], "", [
        "0:WAIT:Rendered page 1/2", "500:SWIPE:240,790,240,570,300",
        "0:WAIT:SCREEN:.*No chapters.*Go to", "300:DOWN", "500:ENTER",
        "0:WAIT:Entering activity: EpubReaderPercentSelection", "500:ENTER",
        "0:WAIT:Exiting activity: EpubReaderPercentSelection",
        "0:WAIT:Rendered page 1/2", "500:QUIT",
    ])
    run("menu-home", [r"Exiting activity: XtcReader"], "", [
        "0:WAIT:Rendered page 1/2", "500:SWIPE:240,790,240,570,300",
        "0:WAIT:SCREEN:.*No chapters.*Go to", "300:DOWN", "500:DOWN", "700:DOWN", "900:ENTER",
        "0:WAIT:Exiting activity: XtcReader", "500:QUIT",
    ])
    go_to_page = [
        "500:SWIPE:240,790,240,570,300", "0:WAIT:SCREEN:.*No chapters.*Go to page",
        "300:DOWN", "500:DOWN", "800:ENTER", "0:WAIT:SCREEN:.*Go to page.*1–2",
    ]
    run("menu-page", [], "", [
        "0:WAIT:Rendered page 1/2", *go_to_page, "300:TAP:240,569", "700:TAP:395,756",
        "0:WAIT:Rendered page 2/2", *go_to_page, "300:TAP:80,569", "700:TAP:395,756",
        "0:WAIT:Rendered page 1/2", "500:QUIT",
    ])
    book = sd / "books" / "sample.xtc"
    make_book(book, with_chapters=True)
    run("bottom-swipe-chapters", [r"Entering activity: XtcReaderChapterSelection"], "", [
        "0:WAIT:Rendered page 1/2", "500:SWIPE:240,790,240,570,300",
        "0:WAIT:SCREEN:.*Select Chapter.*Go to", "500:ENTER",
        "0:WAIT:Entering activity: XtcReaderChapterSelection", "500:QUIT",
    ])
    make_book(book)
    caches = list((sd / ".crosspoint").glob("xtc_*"))
    if len(caches) != 1:
        raise RuntimeError(f"expected one XTC cache, got {caches}")
    progress = caches[0] / "progress.bin"
    # Reopening and redrawing an unchanged page must not replace the file.
    before = active_progress_file(progress).stat()
    run("unchanged-redraw", [r"Rendered page 1/2"], "", [
        "0:WAIT:Rendered page 1/2", "300:UP", "1000:QUIT",
    ])
    after = active_progress_file(progress).stat()
    if (root / "unchanged-redraw.log").read_text().count("Rendered page 1/2") < 2:
        raise RuntimeError("unchanged XTC page was not redrawn")
    if (before.st_ino, before.st_mtime_ns) != (after.st_ino, after.st_mtime_ns):
        raise RuntimeError("unchanged XTC page rewrote progress")

    # Invalidate page two after page one is displayed, before navigating to it.
    marker = root / "truncate-page.bmp"
    truncated: list[bool] = []

    def truncate_second_page() -> None:
        deadline = time.monotonic() + 20
        while time.monotonic() < deadline:
            if marker.exists():
                with book.open("r+b") as output:
                    output.truncate(56 + 2 * 16 + 54)
                truncated.append(True)
                return
            time.sleep(0.02)

    watcher = threading.Thread(target=truncate_second_page, daemon=True)
    watcher.start()
    run("failed-page", [r"Failed to load page 1:"], "", [
        "0:WAIT:Rendered page 1/2", f"200:SHOT:{marker}", "2500:DOWN",
        "0:WAIT:Failed to load page 1:", "400:QUIT",
    ])
    watcher.join(timeout=1)
    if not truncated or read_saved_progress(progress) != struct.pack("<I", 0):
        raise RuntimeError("failed XTC page changed saved progress")
    make_book(book)

    saved = struct.pack("<I", 1)
    seed_legacy_progress(progress, saved)

    progress.chmod(0)
    try:
        if os.access(progress, os.R_OK):
            raise RuntimeError("cannot simulate an unreadable file under this user")
        run("unreadable", [r"Could not safely read progress", r"SCREEN:.*Saved progress"],
            r"SCREEN:.*Saved progress")
    finally:
        progress.chmod(0o600)
    if read_saved_progress(progress) != saved:
        raise RuntimeError("unreadable progress was changed")

    temp = caches[0] / "progress.bin.tmp"
    recovery = struct.pack("<I", 0)
    temp.write_bytes(recovery)
    run("interrupted", [r"Could not safely read progress", r"SCREEN:.*Saved progress"],
        r"SCREEN:.*Saved progress")
    if read_saved_progress(progress) != saved or temp.read_bytes() != recovery:
        raise RuntimeError("interrupted progress files were changed")
    # These fixture bytes have been checked above; remove only the test temp.
    temp.unlink()
    run("retry", [r"Loaded progress: page 2/2", r"Rendered page 2/2"], r"Rendered page 2/2")
    if read_saved_progress(progress) != saved:
        raise RuntimeError("retry changed the saved XTC page")

    # Some converters wrap 2-bit pages in an XTC (1-bit) container. Resume
    # the saved second page; detecting its depth must not reset progress.
    make_book(book, page_magics=(0x00485458, 0x00485458))
    run("mismatched-depth-resume", [r"Loaded progress: page 2/2", r"Rendered page 2/2 \(2-bit grayscale\)"],
        r"Rendered page 2/2")
    if read_saved_progress(progress) != saved:
        raise RuntimeError("mismatched XTC depth changed the saved page")

    # A later mixed-depth page must fail rather than decode or save a new page.
    make_book(book, page_magics=(0x00485458, 0x00475458))
    run("mixed-depth-protected-progress", [r"Loaded progress: page 2/2", r"Failed to load page 1:"],
        r"Failed to load page 1:")
    if read_saved_progress(progress) != saved:
        raise RuntimeError("mixed-depth page changed the saved progress")
    make_book(book)

    # Strand a temp only after the reader has opened and drawn page two.
    marker = root / "save-warning.bmp"
    stranded = b"recoverable position"
    created: list[Path] = []

    def strand_temp() -> None:
        deadline = time.monotonic() + 20
        while time.monotonic() < deadline:
            if marker.exists() and progress.exists():
                try:
                    with temp.open("xb") as output:
                        output.write(stranded)
                except FileExistsError:
                    pass
                else:
                    created.append(temp)
                    return
            time.sleep(0.02)

    watcher = threading.Thread(target=strand_temp, daemon=True)
    watcher.start()
    run("save-warning", [r"SCREEN:.*Could not save progress"], "", [
        "0:WAIT:Rendered page 2/2", f"200:SHOT:{marker}", "2500:UP",
        "0:WAIT:SCREEN:.*Could not save progress", "400:QUIT",
    ])
    watcher.join(timeout=1)
    if len(created) != 1 or temp.read_bytes() != stranded or read_saved_progress(progress) != saved:
        raise RuntimeError("XTC save failure did not preserve both progress copies")

    # Once the obstruction is resolved, an unchanged redraw must retry the save.
    temp.unlink()
    start_marker = root / "retry-start.bmp"
    release_marker = root / "retry-release.bmp"
    actions: list[str] = []

    def block_then_release() -> None:
        deadline = time.monotonic() + 20
        while time.monotonic() < deadline and not start_marker.exists():
            time.sleep(0.02)
        if not start_marker.exists():
            return
        with temp.open("xb") as output:
            output.write(stranded)
        actions.append("blocked")
        while time.monotonic() < deadline and not release_marker.exists():
            time.sleep(0.02)
        if release_marker.exists():
            temp.unlink()
            actions.append("released")

    watcher = threading.Thread(target=block_then_release, daemon=True)
    watcher.start()
    run("save-retry", [r"SCREEN:.*Could not save progress"], "", [
        "0:WAIT:Rendered page 2/2", f"200:SHOT:{start_marker}", "2500:UP",
        "0:WAIT:SCREEN:.*Could not save progress", f"200:SHOT:{release_marker}",
        "2500:UP", "4000:QUIT",
    ])
    watcher.join(timeout=1)
    if actions != ["blocked", "released"] or read_saved_progress(progress) != struct.pack("<I", 0):
        raise RuntimeError("XTC save was not retried after the obstruction was removed")
    print(f"PASS XTC progress safety: {root}")


if __name__ == "__main__":
    main()
