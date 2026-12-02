#!/usr/bin/env python3
"""Verify text settings scope, reload, and recovery after an interrupted save."""

import json
import tempfile
from pathlib import Path

import smoke
from test_reader_search import MENU, OPEN_BOOK


TEXT = [
    "500:SWIPE:240,790,240,570,300", "0:WAIT:SCREEN:.*Contents.*Text.*More",
    "500:TAP:240,740",
]
GLOBAL = "0:WAIT:SCREEN:.*Global.*Reader Font Size.*14 pt"
BOOK_14 = "0:WAIT:SCREEN:.*This book.*Reader Font Size.*14 pt"
BOOK_16 = "0:WAIT:SCREEN:.*This book.*Reader Font Size.*16 pt"


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="book-text-", dir=smoke.ARTIFACTS))
    name = "scoped"
    config = root / name / "sd/.crosspoint"
    config.mkdir(parents=True)
    defaults = config / "settings.json"
    defaults.write_text(json.dumps({"fontSize": 14}))

    smoke.run_scenario(root, name, OPEN_BOOK + [
        "500:DOWN", "0:WAIT:Progress saved: spine=0 offset=[1-9][0-9]* page=1",
    ] + TEXT + [
        GLOBAL, "500:TAP:230,332", BOOK_14, "500:TAP:100,460",
        "0:WAIT:SCREEN:.*Reader Font Size.*16 pt", "500:TAP:230,454", BOOK_16, "500:QUIT",
    ], [], [])
    assert json.loads(defaults.read_text())["fontSize"] == 14
    cache, = config.glob("epub_*")

    smoke.run_scenario(root, name, OPEN_BOOK + TEXT + [
        BOOK_16, "500:TAP:230,332", GLOBAL, "500:QUIT",
    ], [], [])
    smoke.run_scenario(root, name, OPEN_BOOK + TEXT + [
        GLOBAL, "500:TAP:230,332", BOOK_16, "500:QUIT",
    ], [], [])
    assert json.loads(defaults.read_text())["fontSize"] == 14

    # The next record was interrupted. The last complete disabled profile
    # must keep Global active and retain its custom size for the next switch.
    slots = list(cache.glob("reader-text.[01]"))
    assert len(slots) == 2
    latest = max(slots, key=lambda p: int.from_bytes(p.read_bytes()[4:8], "little"))
    latest.write_bytes(latest.read_bytes()[:17])
    smoke.run_scenario(root, name, OPEN_BOOK + TEXT + [
        GLOBAL, "500:TAP:230,332", BOOK_16, "500:QUIT",
    ], [], [])
    assert json.loads(defaults.read_text())["fontSize"] == 14

    before_clear = {slot.name: slot.read_bytes() for slot in slots}
    smoke.run_scenario(root, name, OPEN_BOOK + MENU + [
        "500:TAP:100,532", "0:WAIT:Entering activity: Home", "500:QUIT",
    ], [], [])
    assert {slot.name: slot.read_bytes() for slot in slots} == before_clear
    smoke.run_scenario(root, name, OPEN_BOOK + TEXT + [BOOK_16, "500:QUIT"], [], [])

    # Another book does not inherit the custom profile.
    smoke.run_scenario(root, name, OPEN_BOOK + TEXT + [GLOBAL, "500:QUIT"], [], [], book_name="another.epub")
    assert len(list(config.glob("epub_*"))) == 2


if __name__ == "__main__":
    main()
