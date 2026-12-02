#!/usr/bin/env python3
"""Clear generated caches while preserving progress and unrelated files."""

import shutil
import tempfile
from pathlib import Path

from progress_fixture import read_saved_progress

from smoke import run_scenario


def main() -> None:
    root = Path(tempfile.mkdtemp(prefix="picco-clear-cache-", dir="/private/tmp"))
    locked = None
    try:
        for blocked in (False, True):
            name = "blocked" if blocked else "normal"
            sd = root / name / "sd"
            config = sd / ".crosspoint"
            config.mkdir(parents=True)
            (config / ".image-cache-v3").write_text("crosspoint-image-cache-v3")
            for folder in ("epub_123", "txt_456", "xtc_789"):
                cache = config / folder
                (cache / "sections").mkdir(parents=True)
                for filename in ("book.bin", "img_0_0.jpg", "img_0_0_v2.pxc", "thumb_120.bmp", "sections/0.bin"):
                    (cache / filename).write_bytes(b"generated")
                for filename in ("progress.bin", "progress.bin.tmp", "links.bin", "unknown.user", "sections/notes.user"):
                    (cache / filename).write_bytes(b"preserve")
                (cache / "pinned").touch()
            (config / "sleep_123.bmp").write_bytes(b"generated")
            (config / "sleep_notes.bmp").write_bytes(b"preserve")
            (sd / "sleep.bmp").write_bytes(b"user image")
            (sd / ".fonts").mkdir()
            (sd / ".fonts/user.ttf").write_bytes(b"user font")
            if blocked:
                locked = config / "epub_123"
                locked.chmod(0o500)
                try:
                    (locked / ".write-probe").write_bytes(b"")
                except PermissionError:
                    pass
                else:
                    raise AssertionError("failed to make cache read-only")
            result = "Failed to clear cache" if blocked else "Cache Cleared"
            run_scenario(root, name, [
                "0:WAIT:Entering activity: Home", "200:TAP:180,560",
                "0:WAIT:SCREEN:.*Settings.*Controls", "200:TAP:180,295",
                "0:WAIT:SCREEN:.*Reader.*Clear Reading Cache", "300:TAP:180,447",
                "0:WAIT:SCREEN:.*Clear Reading Cache.*progress is.*kept", "250:DOWN", "500:CONFIRM",
                f"0:WAIT:SCREEN:.*{result}", "500:QUIT",
            ], [], [])
            if locked:
                locked.chmod(0o700)
                locked = None
            for folder in ("epub_123", "txt_456", "xtc_789"):
                cache = config / folder
                for filename in ("progress.bin", "progress.bin.tmp", "links.bin", "unknown.user", "sections/notes.user"):
                    assert (cache / filename).read_bytes() == b"preserve", (folder, filename)
                assert (cache / "pinned").is_file(), folder
                if not blocked:
                    for filename in ("book.bin", "img_0_0.jpg", "img_0_0_v2.pxc", "thumb_120.bmp"):
                        assert not (cache / filename).exists(), (folder, filename)
                    assert (cache / "sections/0.bin").read_bytes() == b"generated"
            if not blocked:
                assert not (config / "sleep_123.bmp").exists()
            assert (config / "sleep_notes.bmp").read_bytes() == b"preserve"
            assert (sd / "sleep.bmp").read_bytes() == b"user image"
            assert (sd / ".fonts/user.ttf").read_bytes() == b"user font"
        name = "resume"
        open_book = ["0:WAIT:Entering activity: Home", "200:TAP:180,345",
                     "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
                     "0:WAIT:SCREEN:.*sample", "200:TAP:150,140"]
        run_scenario(root, name, open_book + ["0:WAIT:SCREEN:.*1/5", "400:DOWN",
                                              "0:WAIT:SCREEN:.*2/5", "500:QUIT"], [], [])
        config = root / name / "sd/.crosspoint"
        cache, = config.glob("epub_*")
        before = read_saved_progress(cache / "progress.bin")
        run_scenario(root, name, [
            "0:WAIT:Entering activity: Home", "200:TAP:180,560",
            "0:WAIT:SCREEN:.*Settings.*Controls", "200:TAP:180,295",
            "0:WAIT:SCREEN:.*Reader.*Clear Reading Cache", "300:TAP:180,447",
            "0:WAIT:SCREEN:.*Clear Reading Cache.*progress is.*kept", "250:DOWN", "500:CONFIRM",
            "0:WAIT:SCREEN:.*Cache Cleared", "500:QUIT",
        ], [], [])
        assert read_saved_progress(cache / "progress.bin") == before
        run_scenario(root, name, open_book + ["0:WAIT:SCREEN:.*2/5", "500:QUIT"], [], [])
        print("PASS safe cache clearing, partial-failure preservation and reading resume")
    finally:
        if locked:
            locked.chmod(0o700)
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    main()
