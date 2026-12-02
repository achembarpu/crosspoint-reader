#!/usr/bin/env python3
"""Verify bookmark search, sort, and actions on the projected list."""

import json
import re
import struct
import tempfile
import zlib
from pathlib import Path

import smoke
from bookmark_fixture import owned_bookmark
from test_reader_search import OPEN_BOOK, assert_progress, type_query


OPEN_BOOKMARKS = [
    "400:SWIPE:240,790,240,570,300", "0:WAIT:SCREEN:.*Contents.*Text.*More",
    "500:TAP:400,740", "0:WAIT:SCREEN:.*More.*Bookmarks", "500:ENTER",
    "0:WAIT:SCREEN:.*Find bookmarks.*Sort order.*Newest first",
]
FIND_KEYBOARD = "0:WAIT:SCREEN:.*Find bookmarks.*OK"


def seed_bookmarks(sd: Path, records: list[dict]) -> Path:
    book_path = "/books/sample.epub"
    base = owned_bookmark(sd, book_path)
    base.parent.mkdir(parents=True)
    token = bytes(range(1, 17))
    path = book_path.encode()
    owner = b"BKM1" + token + struct.pack("<H", len(path)) + path
    Path(f"{base}.owner").write_bytes(owner + struct.pack("<I", zlib.crc32(owner)))
    payload = json.dumps({"bookmarks": records}).encode()
    prefix = b"BKS2" + token + struct.pack("<II", 1, len(payload))
    Path(f"{base}.0").write_bytes(
        prefix + struct.pack("<II", zlib.crc32(prefix[4:]), zlib.crc32(prefix + payload)) + payload
    )
    return base


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="bookmark-list-", dir=smoke.ARTIFACTS))
    records = [
        {"name": "Late mark", "summary": "The hidden QÁ excerpt", "pp": 3, "vo": 1823},
        {"name": "Middle mark", "summary": "The middle passage", "pp": 1, "vo": 607},
        {"name": "Qá early", "summary": "The first passage", "pp": 0, "vo": 0},
    ]
    for record in records:
        record.update(si=0, pc=5, ta=True)
    base = seed_bookmarks(root / "list" / "sd", records)
    snapshots = {path: path.read_bytes() for path in base.parent.iterdir()}

    smoke.run_scenario(root, "list", OPEN_BOOK + OPEN_BOOKMARKS + [
        "0:WAIT:SCREEN:.*Newest first.*Late mark.*Middle mark.*Qá early",
        "500:UP", "900:ENTER", "0:WAIT:SCREEN:.*Book order.*Qá early.*Middle mark.*Late mark",
        "500:UP", "900:ENTER", FIND_KEYBOARD,
    ] + type_query("z") + [
        "0:WAIT:SCREEN:.*No matching bookmarks", "500:ENTER", FIND_KEYBOARD,
        "500:TAP:432,694", "800:TAP:415,755",
        "0:WAIT:SCREEN:.*Book order.*Qá early.*Middle mark.*Late mark",
        "500:UP", "900:UP", "1300:ENTER", FIND_KEYBOARD,
    ] + type_query("qa") + [
        "0:WAIT:SCREEN:.*Book order.*Qá early.*Late mark",
        "500:DOWN", "900:ENTER", "0:WAIT:Progress saved: spine=0 offset=1823 page=3", "500:QUIT",
    ], [], [])

    log = (root / "list" / "simulator.log").read_text()
    filtered, = re.findall(r"^\[SIM\] SCREEN: (.*Find bookmarks.*qa.*Book order.*Qá early.*Late mark.*)$",
                           log, re.MULTILINE)[:1]
    assert "Middle mark" not in filtered, filtered
    assert_progress(root, "list", 0, 3)
    assert snapshots == {path: path.read_bytes() for path in base.parent.iterdir()}

    edit_base = seed_bookmarks(root / "edit" / "sd", records)
    smoke.run_scenario(root, "edit", OPEN_BOOK + OPEN_BOOKMARKS + [
        "500:UP", "900:ENTER", "0:WAIT:SCREEN:.*Book order.*Qá early.*Middle mark.*Late mark",
        "500:UP", "900:ENTER", FIND_KEYBOARD,
    ] + type_query("qa") + [
        "0:WAIT:SCREEN:.*Book order.*Qá early.*Late mark",
        "500:ENTER:900", "0:WAIT:SCREEN:.*Bookmarks.*Open.*Rename.*Delete",
        "500:DOWN", "900:ENTER", "0:WAIT:SCREEN:.*Rename.*Qá early.*OK",
    ] + [f"{500 + n * 180}:TAP:432,694" for n in range(len("Qá early"))] + [
        "2000:TAP:102,694", "2300:TAP:415,755",
        r"0:WAIT:SCREEN:.*Book order \| Late mark",
        "500:ENTER:900", "0:WAIT:SCREEN:.*Bookmarks.*Open.*Rename.*Delete",
        "500:DOWN", "900:DOWN", "1300:ENTER", "0:WAIT:SCREEN:.*Delete This Bookmark.*Cancel.*Delete",
        "500:DOWN", "900:ENTER", "0:WAIT:SCREEN:.*No matching bookmarks", "500:QUIT",
    ], [], [])
    updated = json.loads(Path(f"{edit_base}.0").read_bytes()[36:])["bookmarks"]
    assert [(entry["name"], entry["vo"]) for entry in updated] == [("Middle mark", 607), ("z", 0)], updated


if __name__ == "__main__":
    main()
