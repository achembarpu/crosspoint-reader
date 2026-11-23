#!/usr/bin/env python3
"""Check that failed cache/progress opens do not destroy a saved reading position."""

import os
import tempfile
import threading
import time
from pathlib import Path

from progress_fixture import seed_legacy_progress

from smoke import ARTIFACTS, FIXTURE, run_scenario
from test_spine_resume import make_book


def main() -> None:
    ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="cache-read-failure-", dir=ARTIFACTS))
    fixture = root / "resume.epub"
    make_book(fixture)
    name = "reader"
    enter = [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
    ]

    def open_book() -> None:
        run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*1/1", "400:QUIT"],
                     [r"SCREEN:.*PREFACE.*TOKEN"], [], fixture)

    # Create a real cache first; subsequent attempts use precisely the same SD.
    run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*1/1", "400:QUIT"],
                 [r"SCREEN:.*BODY.*TOKEN"], [], fixture)
    cache_dirs = list((root / name / "sd" / ".crosspoint").glob("epub_*"))
    if len(cache_dirs) != 1:
        raise RuntimeError(f"expected one book cache, got {cache_dirs}")
    cache = cache_dirs[0]
    progress = cache / "progress.bin"
    legacy_position = bytes(10)  # Spine zero is the preface, not the guide start.
    temporary = cache / "progress.bin.tmp"

    def snapshot() -> dict[str, bytes]:
        files = [cache / "book.bin", progress, temporary, *cache.glob("progress.[01]"), *(cache / "sections").rglob("*")]
        return {str(path.relative_to(cache)): path.read_bytes() for path in files if path.is_file()}

    for target, failure, message in ((cache / "book.bin", "Failed to load EPUB", "Cannot open file"),
                                     (progress, "Could not safely read progress", "Saved progress")):
        seed_legacy_progress(progress, legacy_position)
        before = snapshot()
        mode = target.stat().st_mode & 0o777
        try:
            target.chmod(0)
            # Ensure this host actually enforces the permission-based fault.
            try:
                fd = os.open(target, os.O_RDONLY)
            except PermissionError:
                pass
            else:
                os.close(fd)
                raise RuntimeError("host permits reading mode-000 files; fault not injected")
            run_scenario(root, name, enter + [f"0:WAIT:{failure}", f"0:WAIT:SCREEN:.*{message}", "500:ENTER",
                                               "0:WAIT:Exiting activity: EpubReader", "400:QUIT"],
                         [failure, f"SCREEN:.*{message}"], [], fixture)
        finally:
            target.chmod(mode)
        if snapshot() != before:
            raise RuntimeError(f"cache or progress changed after {target.name} open failure")
        open_book()

    # An interrupted FAT replacement may leave only the temporary copy. It is
    # not known complete, but a fresh-book save must not silently overwrite it.
    seed_legacy_progress(progress, legacy_position)
    progress.rename(temporary)
    before = snapshot()
    failure = "Could not safely read progress"
    message = "Saved progress"
    run_scenario(root, name, enter + [f"0:WAIT:{failure}", f"0:WAIT:SCREEN:.*{message}", "400:QUIT"],
                 [failure, f"SCREEN:.*{message}"], [], fixture)
    if snapshot() != before or progress.exists():
        raise RuntimeError("reader changed the only remaining temporary progress file")
    temporary.rename(progress)
    open_book()

    # The temp may be newer even when the last committed position still exists.
    seed_legacy_progress(progress, legacy_position)
    temporary.write_bytes(b"possibly newer position")
    before = snapshot()
    run_scenario(root, name, enter + [f"0:WAIT:{failure}", f"0:WAIT:SCREEN:.*{message}", "400:QUIT"],
                 [failure, f"SCREEN:.*{message}"], [], fixture)
    if snapshot() != before:
        raise RuntimeError("reader changed a surviving temporary progress file")
    temporary.unlink()
    open_book()

    # Obstruct the peer slot after the first page is saved. The next page
    # turn must warn and preserve both the obstruction and the good slot.
    save_sd = root / "save-warning" / "sd"
    stranded = b"recoverable test position" * 2
    watched: list[Path] = []

    def strand_temp() -> None:
        deadline = time.monotonic() + 20
        while time.monotonic() < deadline:
            for saved in (save_sd / ".crosspoint").glob("epub_*/progress.0"):
                temp = saved.with_name("progress.1")
                try:
                    with temp.open("xb") as output:
                        output.write(stranded)
                except FileExistsError:
                    continue
                watched.append(temp)
                return
            time.sleep(0.02)

    watcher = threading.Thread(target=strand_temp, daemon=True)
    watcher.start()
    run_scenario(root, "save-warning", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
        "0:WAIT:Progress saved:.*page=0", "2500:DOWN",
        "0:WAIT:SCREEN:.*Could not save progress", "400:QUIT",
    ], [r"SCREEN:.*Could not save progress"], [], FIXTURE)
    watcher.join(timeout=1)
    if len(watched) != 1 or watched[0].read_bytes() != stranded:
        raise RuntimeError("save failure overwrote or failed to create the test temp")


if __name__ == "__main__":
    main()
