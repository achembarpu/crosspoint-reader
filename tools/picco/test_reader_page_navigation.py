#!/usr/bin/env python3
"""Verify exact chapter-page entry and search from selected EPUB text."""

import tempfile
import zipfile
from pathlib import Path

import smoke
from progress_fixture import progress_files, read_saved_progress
from test_reader_search import MENU, OPEN_BOOK


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="reader-page-navigation-", dir=smoke.ARTIFACTS))
    smoke.run_scenario(root, "page-entry", OPEN_BOOK + MENU[:6] + [
        "0:WAIT:SCREEN:.*More.*Go to chapter page", "500:TAP:100,460",
        "0:WAIT:SCREEN:.*Go to chapter page.*1–5",
        "300:TAP:395,693", "700:TAP:395,756", "0:WAIT:SCREEN:.*Enter a number from 1 to 5",
        "300:TAP:80,756", "650:TAP:80,632", "1000:TAP:395,756",
        "0:WAIT:Progress saved: spine=0 offset=[0-9]+ page=3",
        "400:SWIPE:240,790,240,570,300", "0:WAIT:SCREEN:.*Contents.*Text.*More", "500:TAP:400,740",
        "0:WAIT:SCREEN:.*More.*Return to previous position", "500:TAP:100,388",
        "0:WAIT:Progress saved: spine=0 offset=0 page=0", "600:QUIT",
    ], [], [])

    fixture = root / "selected-text.epub"
    with zipfile.ZipFile(smoke.FIXTURE) as source, zipfile.ZipFile(fixture, "w") as target:
        for item in source.infolist():
            contents = source.read(item.filename)
            if item.filename == "OEBPS/chapter0.xhtml":
                contents = ('<html xmlns="http://www.w3.org/1999/xhtml"><body>'
                            '<p>Café on the first page.</p>'
                            '<p style="page-break-before: always">Café on the second page.</p>'
                            '</body></html>').encode()
            target.writestr(item, contents)
    smoke.run_scenario(root, "selected-search", OPEN_BOOK + [
        "400:DOWN", "0:WAIT:Progress saved: spine=0 offset=[0-9]+ page=1",
        "400:TAP:40,40,800", "0:WAIT:SCREEN:.*Clip.*Bookmark.*Find",
        "500:TAP:320,134", "0:WAIT:SCREEN:.*Find in book.*Café.*OK",
        "400:TAP:415,755", "0:WAIT:Progress saved: spine=0 offset=0 page=0", "500:QUIT",
    ], [], [], fixture)
    progress, = progress_files(root / "selected-search")
    data = read_saved_progress(progress)
    assert int.from_bytes(data[:4], "little") == 0, data


if __name__ == "__main__":
    main()
