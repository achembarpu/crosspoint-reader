#!/usr/bin/env python3
"""Check reader chapter arrows around spines without TOC entries."""

import json
import re
import tempfile
import zipfile
from pathlib import Path

import smoke


def make_fixture(path: Path, *omitted: int) -> None:
    with zipfile.ZipFile(smoke.FIXTURE) as source, zipfile.ZipFile(path, "w") as target:
        for item in source.infolist():
            data = source.read(item.filename)
            if item.filename == "OEBPS/toc.ncx":
                for index in omitted:
                    pattern = rb'\s*<navPoint id="navPoint-' + str(index).encode() + rb'".*?</navPoint>'
                    data, count = re.subn(pattern, b"", data, flags=re.DOTALL)
                    assert count == 1
            target.writestr(item, data)


def make_anchor_fixture(path: Path) -> None:
    with zipfile.ZipFile(smoke.FIXTURE) as source, zipfile.ZipFile(path, "w") as target:
        for item in source.infolist():
            data = source.read(item.filename)
            if item.filename == "OEBPS/chapter0.xhtml":
                parts = data.split(b"<p>", 4)
                assert len(parts) == 5
                data = b"<p>".join(parts[:4]) + b'<p id="middle">' + parts[4]
            elif item.filename == "OEBPS/toc.ncx":
                marker = b'<navPoint id="navPoint-2"'
                entry = (b'<navPoint id="mid" playOrder="2"><navLabel><text>Middle</text></navLabel>'
                         b'<content src="chapter0.xhtml#middle"/></navPoint>')
                assert data.count(marker) == 1
                data = data.replace(marker, entry + marker)
            target.writestr(item, data)


def assert_position(root: Path, name: str, spine: int) -> None:
    files = list((root / name).rglob("progress.bin"))
    assert len(files) == 1, (name, files)
    data = files[0].read_bytes()
    actual_spine = int.from_bytes(data[:2], "little")
    assert actual_spine == spine, (name, actual_spine, spine)


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="chapter-navigation-", dir=smoke.ARTIFACTS))
    front = root / "front.epub"
    front_single = root / "front-single.epub"
    middle = root / "middle.epub"
    anchored = root / "anchored.epub"
    make_fixture(front, 1)
    make_fixture(front_single, 1, 3)
    make_fixture(middle, 2)
    make_anchor_fixture(anchored)

    enter = ["0:WAIT:Entering activity: Home", "200:TAP:180,345", "0:WAIT:SCREEN:.*SD card.*books",
             "200:TAP:150,140", "0:WAIT:SCREEN:.*sample", "200:TAP:150,140", "0:WAIT:SCREEN:.*1/[0-9]+",
             "300:SWIPE:240,790,240,570,300", "0:WAIT:SCREEN:.*Contents.*Text.*More"]
    smoke.run_scenario(root, "front-next", enter + ["500:TAP:442,650", "0:WAIT:SCREEN:.*Long Chapter",
                                                      "500:QUIT"], [], [], front)
    assert_position(root, "front-next", 1)
    smoke.run_scenario(root, "front-single-next", enter + ["500:TAP:442,650", "0:WAIT:SCREEN:.*Long Chapter",
                                                             "500:QUIT"], [], [], front_single)
    assert_position(root, "front-single-next", 1)
    halfway = enter + ["500:TAP:240,650", "0:WAIT:SCREEN:.*50%"]
    smoke.run_scenario(root, "middle-next", halfway + ["500:TAP:442,650", "0:WAIT:SCREEN:.*Closing",
                                                       "500:QUIT"], [], [], middle)
    assert_position(root, "middle-next", 2)
    smoke.run_scenario(root, "middle-previous", halfway + ["500:TAP:37,650", "3500:QUIT"], [], [], middle)
    assert_position(root, "middle-previous", 0)
    smoke.run_scenario(root, "same-spine-anchors", enter + [
        "500:TAP:442,650", "0:WAIT:Progress saved: spine=0 offset=[1-9][0-9]* page=[1-9][0-9]*",
        "500:TAP:37,650", "0:WAIT:Progress saved: spine=0 offset=0 page=0", "500:QUIT",
    ], [], [], anchored)
    assert_position(root, "same-spine-anchors", 0)
    for orientation in range(4):
        name = f"front-orientation-{orientation}"
        settings = root / name / "sd/.crosspoint/settings.json"
        settings.parent.mkdir(parents=True)
        settings.write_text(json.dumps({"orientation": orientation}))
        width, height = (480, 800) if orientation in (0, 2) else (800, 480)
        arrow_x = (width - 38) / width
        row_y = (height - 150) / height
        steps = ["0:WAIT:Entering activity: Home", "200:TAP:180,345", "0:WAIT:SCREEN:.*SD card.*books",
                 "200:TAP:150,140", "0:WAIT:SCREEN:.*sample", "200:TAP:150,140", "0:WAIT:Rendered page in",
                 "500:SWIPE:0.5,0.98,0.5,0.70,300", "0:WAIT:SCREEN:.*Contents.*Text.*More",
                 f"500:TAP:{arrow_x},{row_y}", "0:WAIT:SCREEN:.*Long Chapter",
                 f"500:TAP:0.5,{row_y}", "0:WAIT:SCREEN:.*(4[5-9]|5[0-5])%", "500:QUIT"]
        smoke.run_scenario(root, name, steps, [], [], front)
    print(f"PASS chapter navigation around unmapped spines: {root}")


if __name__ == "__main__":
    main()
