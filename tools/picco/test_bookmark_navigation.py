#!/usr/bin/env python3
"""Use the reader menu to step between bookmarks and return to the origin."""

import tempfile
from pathlib import Path

import smoke
from progress_fixture import progress_files, read_saved_progress


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="bookmark-navigation-", dir=smoke.ARTIFACTS))
    open_book = [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345", "0:WAIT:SCREEN:.*SD card.*books",
        "200:TAP:150,140", "0:WAIT:SCREEN:.*sample", "200:TAP:150,140", "0:WAIT:SCREEN:.*Short Chapter.*1/5",
    ]
    more = ["400:SWIPE:240,790,240,570,300", "0:WAIT:SCREEN:.*Contents.*Text.*More", "500:TAP:400,740"]
    # Mark pages one and four in that order. The most recently added bookmark
    # is first in storage, so previous/next must use book order.
    smoke.run_scenario(root, "adjacent", open_book + more + [
        "0:WAIT:SCREEN:.*More.*Toggle Bookmark", "500:ENTER", "0:WAIT:SCREEN:.*Bookmark Added",
        "3500:DOWN", "0:WAIT:SCREEN:.*Short Chapter.*2/5",
        "400:DOWN", "0:WAIT:SCREEN:.*Short Chapter.*3/5",
        "400:DOWN", "0:WAIT:SCREEN:.*Short Chapter.*4/5",
    ] + more + [
        "0:WAIT:SCREEN:.*More.*Next bookmark", "400:TAP:100,460", "0:WAIT:SCREEN:.*Bookmark Added",
        "3500:UP", "0:WAIT:SCREEN:.*Short Chapter.*3/5",
        "400:UP", "0:WAIT:SCREEN:.*Short Chapter.*2/5",
    ] + more + [
        "0:WAIT:SCREEN:.*More.*Next bookmark", "500:TAP:100,605", "0:WAIT:SCREEN:.*Short Chapter.*4/5",
    ] + more + [
        "0:WAIT:SCREEN:.*Return to previous position.*Next bookmark", "500:TAP:100,675",
        "0:WAIT:SCREEN:.*No next bookmark", "400:CONFIRM", "0:WAIT:SCREEN:.*Short Chapter.*4/5",
    ] + more + [
        "0:WAIT:SCREEN:.*Return to previous position.*Previous bookmark", "500:TAP:100,605",
        "0:WAIT:SCREEN:.*Short Chapter.*1/5",
    ] + more + [
        "0:WAIT:SCREEN:.*More.*Previous bookmark", "500:TAP:100,605",
        "0:WAIT:SCREEN:.*No previous bookmark", "400:CONFIRM", "0:WAIT:SCREEN:.*Short Chapter.*1/5",
    ] + more + [
        "0:WAIT:SCREEN:.*More.*Return to previous position", "500:TAP:100,388",
        "0:WAIT:Restoring position .*spine 0, page 3", "0:WAIT:SCREEN:.*Short Chapter.*4/5", "600:QUIT",
    ], [], [])
    progress, = progress_files(root / "adjacent")
    data = read_saved_progress(progress)
    assert int.from_bytes(data[:2], "little") == 0 and int.from_bytes(data[2:4], "little") == 3, data


if __name__ == "__main__":
    main()
