#!/usr/bin/env python3
"""Colliding legacy names remain unverified while new snapshots stay independent."""

import json
import shutil
import struct
import tempfile
import zlib
from pathlib import Path

import smoke
from bookmark_fixture import owned_bookmark


def run(root, name, book_path, steps):
    sd = root / name / "sd"
    (sd / ".crosspoint").mkdir(parents=True, exist_ok=True)
    (sd / ".crosspoint/recent.json").write_text(json.dumps({"books": [{"path": book_path, "title": "Test book", "author": "Test"}]}))
    smoke.run_scenario(root, name, ["0:WAIT:Entering activity: Home", "500:TAP:180,175",
                                  "0:WAIT:SCREEN:.*1/5"] + steps, [], [])


def main():
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="bookmark-ownership-", dir=smoke.ARTIFACTS))
    name = "case"
    sd = root / name / "sd"
    (sd / ".crosspoint/bookmarks").mkdir(parents=True)
    legacy = sd / ".crosspoint/bookmarks/books_sample.json"
    legacy_bytes = json.dumps({"bookmarks": [{"summary": "Legacy shared record", "si": 0,
                                              "pc": 5, "pp": 0, "vo": 0}]}).encode()
    legacy.write_bytes(legacy_bytes)
    shutil.copyfile(smoke.FIXTURE, sd / "books_sample.epub")
    first, second = "/books/sample.epub", "/books_sample.epub"
    make = ["500:SWIPE:240,790,240,570,300", "1200:TAP:400,740",
            "0:WAIT:SCREEN:.*More.*Toggle Bookmark", "400:DOWN", "500:ENTER",
            "0:WAIT:SCREEN:.*Bookmark Added", "1000:QUIT"]
    run(root, name, first, make)
    run(root, name, second, make)
    for path in (first, second):
        base = owned_bookmark(sd, path)
        owner = Path(str(base) + ".owner").read_bytes()
        size = struct.unpack_from("<H", owner, 20)[0]
        if owner[22:22 + size].decode() != path:
            raise RuntimeError("bookmark owner has the wrong full path")
        snapshots = [p for p in (Path(str(base) + ".0"), Path(str(base) + ".1")) if p.is_file()]
        if len(snapshots) != 1:
            raise RuntimeError("new bookmark snapshot was not created")
        raw = snapshots[0].read_bytes()
        if raw[:4] != b"BKS2" or len(json.loads(raw[36:])["bookmarks"]) != 1:
            raise RuntimeError("legacy record was adopted into a new snapshot")
    if legacy.read_bytes() != legacy_bytes:
        raise RuntimeError("legacy bookmark file changed")
    # The same legacy row is visible but labelled unverified on either book,
    # and attempting to open it reports its location unavailable.
    view = ["500:SWIPE:240,790,240,570,300", "1100:TAP:400,740",
            "0:WAIT:SCREEN:.*More.*Bookmarks", "500:ENTER",
            "0:WAIT:SCREEN:.*Legacy shared record", "500:DOWN", "900:ENTER",
            "0:WAIT:SCREEN:.*Bookmark location.*unavailable", "500:QUIT"]
    run(root, name, first, view)
    log = (root / name / "simulator.log").read_text()
    if "Unverified" not in log:
        raise RuntimeError("legacy row lacked its ownership warning")
    # Simulate a cut after an owned pending header and partial payload; reopening
    # must recover the prior snapshot, warn once, and permit a subsequent save.
    base = owned_bookmark(sd, first)
    owner = Path(str(base) + ".owner").read_bytes()
    token = owner[4:20]
    prefix = b"BKP2" + token + struct.pack("<II", 2, 200)
    pending = Path(str(base) + ".1")
    pending.write_bytes(prefix + struct.pack("<II", zlib.crc32(prefix[4:]), 0) + b"partial")
    run(root, name, first, ["0:WAIT:SCREEN:.*Previous bookmarks.*recovered", "500:ENTER", "1000:QUIT"])
    if pending.exists() or legacy.read_bytes() != legacy_bytes:
        raise RuntimeError("pending recovery changed foreign data or left its owned slot")
    run(root, name, first, ["500:DOWN"] + make)
    if not pending.is_file():
        raise RuntimeError("new bookmark write did not resume after recovery")
    print(f"Bookmark ownership and recovery passed; artifacts: {root}")


if __name__ == "__main__":
    main()
