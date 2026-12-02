#!/usr/bin/env python3
"""Verify reader search through the keyboard, section cache and saved progress."""

import tempfile
import zipfile
from pathlib import Path

from progress_fixture import progress_files, read_saved_progress

import smoke


OPEN_BOOK = [
    "0:WAIT:Entering activity: Home", "200:TAP:180,345", "0:WAIT:SCREEN:.*SD card.*books",
    "200:TAP:150,140", "0:WAIT:SCREEN:.*sample", "200:TAP:150,140", "0:WAIT:Rendered page in",
]
MENU = [
    "400:SWIPE:240,790,240,570,300", "0:WAIT:SCREEN:.*Contents.*Text.*More",
    "500:TAP:400,740", "0:WAIT:SCREEN:.*More.*1/[34]",
    "500:SWIPE:200,680,200,475,300", "0:WAIT:SCREEN:.*More.*2/[34]",
    "500:SWIPE:200,680,200,475,300", "0:WAIT:SCREEN:.*More.*3/[34].*Find in book",
]
REPEAT_MENU = MENU + [
    "500:SWIPE:200,680,200,475,300", "0:WAIT:SCREEN:.*More.*4/4.*Find previous page",
]
KEYS = {"q": (33, 570), "a": (56, 632), " ": (235, 755), "w": (79, 570), "s": (102, 632), "z": (102, 694)}


def type_query(query: str) -> list[str]:
    taps = [f"{500 + num * 180}:TAP:{KEYS[key][0]},{KEYS[key][1]}" for num, key in enumerate(query)]
    return taps + [f"{560 + len(query) * 180}:TAP:415,755"]


def make_fixture(path: Path, *, long_chapter: bool = False, first_chapter: str = "<p>Search starts here.</p>") -> None:
    chapters = [
        first_chapter,
        '<p>QA</p><p style="page-break-before: always">ws on the following page.</p>',
        "<p>qa <em>WS</em> in a later chapter.</p>",
    ]
    if long_chapter:
        chapters[1] = "<p>A slow search has plenty of ordinary prose to scan.</p>" * 2000
    points = []
    for index in range(40):
        title, spine = (f"Chapter {index + 1}", 0)
        if index == 2:
            title, spine = ("Qá in the middle", 1)
        if index == 37:
            title, spine = ("QA at the end", 2)
        points.append(f'<navPoint id="n{index}" playOrder="{index + 1}"><navLabel><text>{title}</text></navLabel>'
                      f'<content src="chapter{spine}.xhtml"/></navPoint>')
    with zipfile.ZipFile(smoke.FIXTURE) as source, zipfile.ZipFile(path, "w") as target:
        for item in source.infolist():
            data = source.read(item.filename)
            for index, content in enumerate(chapters):
                if item.filename == f"OEBPS/chapter{index}.xhtml":
                    data = f'<html xmlns="http://www.w3.org/1999/xhtml"><body>{content}</body></html>'.encode()
            if item.filename == "OEBPS/toc.ncx":
                data = ('<?xml version="1.0"?><ncx xmlns="http://www.daisy.org/z3986/2005/ncx/">'
                        f'<navMap>{"".join(points)}</navMap></ncx>').encode()
            target.writestr(item, data)


def assert_progress(root: Path, name: str, spine: int, page: int) -> None:
    progress, = progress_files(root / name)
    record = read_saved_progress(progress)
    assert int.from_bytes(record[:2], "little") == spine, (name, record)
    assert int.from_bytes(record[2:4], "little") == page, (name, record)


def turn_to_page(start: int, end: int) -> list[str]:
    return [step for page in range(start + 1, end + 1)
            for step in ("400:DOWN", f"0:WAIT:Progress saved: spine=0 offset=[0-9]+ page={page}$")]


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="reader-search-", dir=smoke.ARTIFACTS))
    fixture = root / "search.epub"
    make_fixture(fixture)

    book_search = OPEN_BOOK + MENU + ["500:TAP:100,605", "0:WAIT:SCREEN:.*Find in book.*OK"]
    smoke.run_scenario(root, "first-and-next", book_search + type_query("qa ws") + [
        "0:WAIT:Progress saved: spine=1 offset=0 page=0",
    ] + REPEAT_MENU + [
        "500:TAP:100,532", "0:WAIT:Progress saved: spine=2 offset=0 page=0",
    ] + REPEAT_MENU + [
        "500:TAP:100,605", "0:WAIT:Progress saved: spine=1 offset=0 page=0",
    ] + MENU[:4] + [
        "0:WAIT:SCREEN:.*More.*Return to previous position", "500:TAP:100,388",
        "0:WAIT:Progress saved: spine=2 offset=0 page=0", "500:QUIT",
    ], [], [], fixture)
    assert_progress(root, "first-and-next", 2, 0)

    # The first backward window from page 10 covers pages 6–9, leaving a
    # phrase beginning on page 5 and finishing on page 6 for the next window.
    # The last search reads the end of a phrase on the current page itself.
    pages = ["Ordinary text."] * 13
    pages[1], pages[3] = "qa ws first.", "QA WS closer."
    pages[5], pages[6] = "QA", "ws after the window edge."
    pages[10] = "qa ws from here."
    pages[11], pages[12] = "QA", "ws on the current page."
    window_chapter = "<p>" + '</p><p style="page-break-before: always">'.join(pages) + "</p>"
    window_book = root / "search-windows.epub"
    make_fixture(window_book, first_chapter=window_chapter)
    smoke.run_scenario(root, "from-here-and-previous", OPEN_BOOK + turn_to_page(0, 9) + MENU + [
        "500:TAP:100,675", "0:WAIT:SCREEN:.*Find from here.*OK",
    ] + type_query("qa ws") + [
        "0:WAIT:Progress saved: spine=0 offset=[0-9]+ page=10$",
    ] + REPEAT_MENU + [
        "500:TAP:100,605", "0:WAIT:Progress saved: spine=0 offset=[0-9]+ page=5$",
    ] + REPEAT_MENU + [
        "500:TAP:100,605", "0:WAIT:Progress saved: spine=0 offset=[0-9]+ page=3$",
    ] + turn_to_page(3, 12) + REPEAT_MENU + [
        "500:TAP:100,605", "0:WAIT:Progress saved: spine=0 offset=[0-9]+ page=11$", "500:QUIT",
    ], [], [], window_book)
    assert_progress(root, "from-here-and-previous", 0, 11)

    smoke.run_scenario(root, "missing", book_search + type_query("z") + [
        "0:WAIT:SCREEN:.*No matching pages", "500:TAP:26,55",
        "0:WAIT:SCREEN:.*Search.*starts.*here", "500:QUIT",
    ], [], [], fixture)
    assert_progress(root, "missing", 0, 0)

    long_book = root / "long-search.epub"
    make_fixture(long_book, long_chapter=True)
    smoke.run_scenario(root, "cancel", book_search + type_query("z") + [
        "0:WAIT:SCREEN:.*Searching", "500:TAP:26,55",
        "0:WAIT:SCREEN:.*Search.*starts.*here", "500:QUIT",
    ], [], [], long_book)
    assert_progress(root, "cancel", 0, 0)

    smoke.run_scenario(root, "chapter-filter-and-cold-previous", OPEN_BOOK + MENU + [
        "500:TAP:100,532", "0:WAIT:SCREEN:.*Find chapter.*OK",
    ] + type_query("qa") + [
        "0:WAIT:SCREEN:.*Find chapter.*Qá in the middle.*QA at the end",
        "500:DOWN", "900:ENTER", "0:WAIT:Progress saved: spine=2 offset=0 page=0",
    ] + MENU + [
        "500:TAP:100,675", "0:WAIT:SCREEN:.*Find from here.*OK",
    ] + type_query("qa ws") + [
        "0:WAIT:Exiting activity: EpubReaderSearch",
    ] + REPEAT_MENU + [
        "500:TAP:100,605", "0:WAIT:Progress saved: spine=1 offset=0 page=0",
    ] + REPEAT_MENU + [
        "500:TAP:100,605", "0:WAIT:SCREEN:.*No matching pages", "500:TAP:26,55",
        "0:WAIT:SCREEN:.*Qá in the middle.*1/2", "500:QUIT",
    ], [], [], fixture)
    assert_progress(root, "chapter-filter-and-cold-previous", 1, 0)


if __name__ == "__main__":
    main()
