#!/usr/bin/env python3
"""Run repeatable Picco simulator scenarios with isolated SD cards."""

import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

from PIL import Image, ImageChops

ROOT = Path(__file__).resolve().parents[2]
PROGRAM = ROOT / ".pio/build/simulator_picco/program"
FIXTURE = ROOT / "test/epubs/test_reader_menu_progress.epub"
ARTIFACTS = ROOT / ".cache/picco-tests"


def run_scenario(root: Path, name: str, steps: list[str], checks: list[str], shots: list[str],
                 fixture: Path = FIXTURE, book_name: str = "sample.epub") -> None:
    output = root / name
    sd = output / "sd"
    (sd / "books").mkdir(parents=True, exist_ok=True)
    shutil.copyfile(fixture, sd / "books" / book_name)
    routes = output / "routes.json"
    routes.write_text(json.dumps({"unmatched": "fail", "routes": []}))

    env = {key: value for key, value in os.environ.items() if not key.startswith("CROSSPOINT_SIM_")}
    env.update(
        SDL_VIDEODRIVER="dummy",
        CROSSPOINT_SIM_SD=str(sd),
        CROSSPOINT_SIM_SCREEN_TEXT="1",
        CROSSPOINT_SIM_HTTP_ROUTES=str(routes),
        CROSSPOINT_SIM_WAIT_TIMEOUT_MS="15000",
        CROSSPOINT_SIM_INPUT_SCRIPT=";".join(step.replace("{output}", str(output)) for step in steps),
    )
    try:
        result = subprocess.run([str(PROGRAM)], cwd=ROOT, env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, timeout=60, check=False)
    except subprocess.TimeoutExpired as exc:
        (output / "simulator.log").write_bytes(exc.stdout or b"")
        raise RuntimeError(f"{name}: simulator timed out; artifacts: {output}") from exc
    (output / "simulator.log").write_text(result.stdout)
    if result.returncode:
        raise RuntimeError(f"{name}: simulator exited {result.returncode}; artifacts: {output}")
    for pattern in checks:
        if not re.search(pattern, result.stdout):
            raise RuntimeError(f"{name}: missing {pattern!r}; artifacts: {output}")
    for shot in shots:
        screenshot = output / shot
        if not screenshot.is_file():
            raise RuntimeError(f"{name}: missing {shot}; artifacts: {output}")
        with Image.open(screenshot) as image:
            image.save(screenshot.with_suffix(".png"))
    print(f"PASS {name}: {output}")


def main() -> None:
    if not PROGRAM.exists():
        sys.exit("Simulator not built; run mise run build-sim first")
    ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="run-", dir=ARTIFACTS))
    print(f"Artifacts: {root}", flush=True)
    long_title = root / "long-title.epub"
    with zipfile.ZipFile(FIXTURE) as source, zipfile.ZipFile(long_title, "w") as target:
        for entry in source.infolist():
            data = source.read(entry.filename)
            if entry.filename == "OEBPS/content.opf":
                data = data.replace(b"Reader Menu Progress",
                                    b"An unusually long and very distinctive book title with enough words to wrap")
            target.writestr(entry, data)
    run_scenario(root, "library-long-title", [
        "0:WAIT:Entering activity: Home", "500:TAP:120,420",
        "0:WAIT:SCREEN:.*An unusually long.*distinctive book title", "600:TAP:150,230",
        "0:WAIT:SCREEN:.*Short Chapter.*1/5", "400:QUIT",
    ], [], [], long_title)
    for label, opened_only in (("recent-all", 0), ("recent-opened", 1)):
        sd = root / label / "sd"
        (sd / ".crosspoint").mkdir(parents=True)
        (sd / "books").mkdir()
        (sd / "books/unopened-distinct.txt").write_text("A book that has not been opened.")
        (sd / ".crosspoint/settings.json").write_text(json.dumps({
            "libraryRecentOpenedOnly": opened_only, "libraryUseMetadata": 0,
        }))
        (sd / ".crosspoint/recent.json").write_text(json.dumps({"books": [{
            "path": "/books/sample.epub", "title": "Already Opened", "author": "Reader", "coverBmpPath": "",
        }]}))
        run_scenario(root, label, [
            "0:WAIT:Entering activity: Home", "500:TAP:120,420",
            "0:WAIT:Entering activity: Library", "0:WAIT:SCREEN:.*Recent.*Already Opened", "500:QUIT",
        ], [], [])
        screens = [line for line in (root / label / "simulator.log").read_text().splitlines()
                   if line.startswith("[SIM] SCREEN:") and "Already Opened" in line and "Recent" in line]
        if not screens or ("unopened-distinct" in screens[-1]) == bool(opened_only):
            raise RuntimeError(f"{label}: Recent view showed the wrong books; artifacts: {root / label}")
    run_scenario(root, "file-actions-name", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345", "0:WAIT:SCREEN:.*SD card.*books",
        "200:TAP:150,140", "0:WAIT:SCREEN:.*sample", "500:TAP:150,140,1300",
        "0:WAIT:SCREEN:.*sample.epub.*Open.*Delete.*Rename", "500:QUIT",
    ], [], [])
    run_scenario(root, "pinned-library", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345", "0:WAIT:SCREEN:.*SD card.*books",
        "200:TAP:150,140", "0:WAIT:SCREEN:.*sample", "500:TAP:150,140,1300",
        "0:WAIT:SCREEN:.*Pin to Library", "250:DOWN", "500:DOWN", "750:DOWN", "1000:CONFIRM", "1500:QUIT",
    ], [], [])
    pin_sd = root / "pinned-library/sd"
    pin, = (pin_sd / ".crosspoint").glob("epub_*/pinned")
    assert pin.is_dir()
    (pin_sd / "books/unpinned.txt").write_text("A different book.")
    run_scenario(root, "pinned-library", [
        "0:WAIT:Entering activity: Home", "500:TAP:120,420", "0:WAIT:SCREEN:.*Recent.*Pinned.*unpinned",
        "350:TAP:420,135", "0:WAIT:LIB.*page tab=3.*loaded=1",
        "500:TAP:150,198,1300", "0:WAIT:SCREEN:.*Reader Menu Progress.*Open.*Delete.*Unpin",
        "250:DOWN", "500:DOWN", "800:CONFIRM", "0:WAIT:SCREEN:.*No pinned books yet", "500:QUIT",
    ], [], [])
    assert not pin.exists() and (pin_sd / "books/sample.epub").is_file()
    run_scenario(root, "chapter-pages-left", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,560",
        "0:WAIT:SCREEN:.*Settings.*Controls", "200:TAP:180,295",
        "0:WAIT:SCREEN:.*Reader.*Clear Reading Cache", "300:TAP:180,392",
        "0:WAIT:Entering activity: StatusBarSettings", "300:TAP:150,132",
        "0:WAIT:SCREEN:.*Hide.*Page number.*Pages left", "300:DOWN", "600:CONFIRM",
        "0:WAIT:SCREEN:.*Pages left.*24 left  75%", "600:QUIT",
    ], [], [])
    run_scenario(root, "chapter-pages-left", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345", "0:WAIT:SCREEN:.*SD card.*books",
        "200:TAP:150,140", "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*Short Chapter.*4 left",
        "350:DOWN", "0:WAIT:SCREEN:.*Short Chapter.*3 left",
        "350:DOWN", "0:WAIT:SCREEN:.*Short Chapter.*2 left",
        "350:DOWN", "0:WAIT:SCREEN:.*Short Chapter.*1 left",
        "350:DOWN", "0:WAIT:SCREEN:.*Short Chapter.*0 left", "450:QUIT",
    ], [], [])
    for label, show in (("extensions-shown", 1), ("extensions-hidden", 0)):
        sd = root / label / "sd"
        (sd / ".crosspoint").mkdir(parents=True)
        (sd / ".crosspoint/settings.json").write_text(json.dumps({"showFileExtensions": show, "showHiddenFiles": 1}))
        (sd / "books").mkdir()
        (sd / "books/.epub").write_bytes(b"")
        run_scenario(root, label, [
            "0:WAIT:Entering activity: Home", "200:TAP:180,345", "0:WAIT:SCREEN:.*SD card.*books",
            "200:TAP:150,210", "0:WAIT:SCREEN:.*sample", "500:QUIT",
        ], [], [])
        log = (root / label / "simulator.log").read_text()
        screens = [line for line in log.splitlines() if line.startswith("[SIM] SCREEN:") and "sample" in line]
        if not screens or screens[-1].count(".epub") != (2 if show else 1):
            raise RuntimeError(f"{label}: extension visibility or extension-only filename is wrong")
    run_scenario(root, "reading", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*1/5", "300:SHOT:{output}/page-1.bmp", "600:DOWN",
        "0:WAIT:SCREEN:.*2/5", "300:SHOT:{output}/page-2.bmp", "600:QUIT",
    ], [r"Device: picco", r"SCREEN:.*Browse Files", r"SCREEN:.*1/5", r"SCREEN:.*2/5", r"Progress saved:.*page=1"],
        ["page-1.bmp", "page-2.bmp"])
    if "Idle prewarm:" in (root / "reading/simulator.log").read_text():
        raise RuntimeError("built-in fonts unexpectedly prewarmed a discarded next page")
    # The middle chapter is much longer than either neighbor. Halfway through
    # the book must land within that chapter, not at its first page.
    run_scenario(root, "reader-progress-scrub", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140", "0:WAIT:SCREEN:.*1/5",
        "300:SWIPE:240,790,240,570,300", "0:WAIT:SCREEN:.*Contents.*Text.*More",
        "500:TAP:240,650", "0:WAIT:SCREEN:.*Long Chapter.*50%", "1000:QUIT",
    ], [r"Progress saved: spine=1 offset=[1-9][0-9]* page=[1-9][0-9]*"], [])
    run_scenario(root, "reader-chapter-arrows", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140", "0:WAIT:SCREEN:.*1/5",
        "300:SWIPE:240,790,240,570,300", "0:WAIT:SCREEN:.*Contents.*Text.*More",
        "500:TAP:442,650", "0:WAIT:SCREEN:.*Long Chapter", "500:TAP:37,650",
        "0:WAIT:SCREEN:.*Short Chapter.*1/5", "500:QUIT",
    ], [], [])
    run_scenario(root, "reader-highlight-delete", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140", "0:WAIT:SCREEN:.*1/5",
        "300:TAP:40,95,800", "0:WAIT:SCREEN:.*Clip.*Bookmark", "500:TAP:80,190",
        "0:WAIT:SCREEN:.*Clipping Saved", "3000:TAP:40,95,800",
        "0:WAIT:SCREEN:.*Delete This Clipping", "400:TAP:10,10", "0:WAIT:SCREEN:.*Short Chapter.*1/5",
        "1000:TAP:40,95,800",
        "0:WAIT:SCREEN:.*Delete This Clipping", "400:DOWN", "800:ENTER",
        "0:WAIT:SCREEN:.*Clipping Removed", "500:QUIT",
    ], [], [])
    link_fixture = root / "link-return.epub"
    with zipfile.ZipFile(FIXTURE) as source, zipfile.ZipFile(link_fixture, "w") as target:
        for entry in source.infolist():
            data = source.read(entry.filename)
            if entry.filename == "OEBPS/chapter0.xhtml":
                data = data.replace(b"<body>", b'<body><p><a href="#note">Test Link</a></p>')
                data = data.replace(b"</body>", b'<p id="note">Link target</p></body>')
            target.writestr(entry, data)
    run_scenario(root, "reader-link-return", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140", "0:WAIT:SCREEN:.*Test.*Link",
        "500:TAP:80,35", "0:WAIT:SCREEN:.*5/6", "1000:SWIPE:240,790,240,570,300",
        "1500:TAP:400,740", "0:WAIT:SCREEN:.*Return to previous position",
        "500:TAP:150,390", "0:WAIT:SCREEN:.*Test.*Link.*1/6", "500:QUIT",
    ], [r"Restoring position .*page 0"], [], link_fixture)
    duplicate_links = root / "duplicate-link-names.epub"
    with zipfile.ZipFile(duplicate_links, "w", zipfile.ZIP_DEFLATED) as book:
        book.writestr("mimetype", "application/epub+zip", compress_type=zipfile.ZIP_STORED)
        book.writestr("META-INF/container.xml", '<?xml version="1.0"?><container version="1.0" '
                      'xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles>'
                      '<rootfile full-path="book.opf" media-type="application/oebps-package+xml"/>'
                      '</rootfiles></container>')
        book.writestr("book.opf", '<?xml version="1.0"?><package version="2.0" '
                      'xmlns="http://www.idpf.org/2007/opf" unique-identifier="id">'
                      '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>Link Test</dc:title>'
                      '<dc:identifier id="id">link-test</dc:identifier><dc:language>en</dc:language></metadata>'
                      '<manifest><item id="intro" href="intro.xhtml" media-type="application/xhtml+xml"/>'
                      '<item id="a" href="A/chapter.xhtml" media-type="application/xhtml+xml"/>'
                      '<item id="b" href="B/chapter.xhtml" media-type="application/xhtml+xml"/></manifest>'
                      '<spine><itemref idref="intro"/><itemref idref="a"/><itemref idref="b"/></spine></package>')
        for path, body in (("intro.xhtml", '<a href="B/chapter.xhtml#target">Open target</a>'),
                           ("A/chapter.xhtml", '<p id="target">WRONG CHAPTER</p>'),
                           ("B/chapter.xhtml", '<p id="target">RIGHT CHAPTER</p>')):
            book.writestr(path, f'<html xmlns="http://www.w3.org/1999/xhtml"><body>{body}</body></html>')
    run_scenario(root, "reader-duplicate-link", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345", "0:WAIT:SCREEN:.*SD card.*books",
        "200:TAP:150,140", "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*Open.*target", "500:TAP:80,35", "0:WAIT:SCREEN:.*RIGHT.*CHAPTER", "500:QUIT",
    ], [r"Navigated to spine 2"], [], duplicate_links)
    # An unsupported combining mark must not stamp the replacement glyph over
    # its base; compare actual page pixels against the unmarked text.
    mark_images = []
    for name, mark in (("plain", ""), ("missing-mark", "\u20dd")):
        fixture = root / f"{name}.epub"
        with zipfile.ZipFile(FIXTURE) as source, zipfile.ZipFile(fixture, "w") as target:
            for entry in source.infolist():
                data = source.read(entry.filename)
                if entry.filename == "OEBPS/chapter0.xhtml":
                    data = ('<html xmlns="http://www.w3.org/1999/xhtml"><body><p>Alpha' + mark +
                            '</p></body></html>').encode()
                target.writestr(entry, data)
        run_scenario(root, name, [
            "0:WAIT:Entering activity: Home", "200:TAP:180,345", "0:WAIT:SCREEN:.*SD card.*books",
            "200:TAP:150,140", "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
            "0:WAIT:SCREEN:.*Alpha", "700:SHOT:{output}/page.bmp", "1100:QUIT",
        ], [], [], fixture)
        with Image.open(root / name / "page.bmp") as page:
            mark_images.append(page.convert("1"))
    if ImageChops.difference(*mark_images).getbbox():
        raise RuntimeError("unsupported combining mark changed the rendered page")
    run_scenario(root, "reader-auto-turn-menu", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140", "0:WAIT:SCREEN:.*1/5",
        "300:SWIPE:240,790,240,570,300", "1300:TAP:400,740",
        "0:WAIT:SCREEN:.*More.*Toggle Bookmark", "500:TAP:200,675",
        "0:WAIT:SCREEN:.*Auto Turn.*Off.*1.*3.*6.*12", "500:TAP:240,375",
        "1200:SHOT:{output}/active.bmp", "2500:TAP:100,100", "3500:TAP:100,100",
        "4500:SWIPE:240,790,240,570,300", "6000:SHOT:{output}/toolbar.bmp",
        "7000:TAP:400,740", "8500:SHOT:{output}/stopped.bmp", "9500:QUIT",
    ], [], ["active.bmp", "toolbar.bmp", "stopped.bmp"])
    auto = root / "reader-auto-turn-menu"
    active = Image.open(auto / "active.png").convert("L").crop((410, 660, 465, 700))
    stopped = Image.open(auto / "stopped.png").convert("L").crop((410, 660, 465, 700))
    if ImageChops.difference(active, stopped).getbbox() is None:
        raise RuntimeError("automatic turning did not stop when the reader menu opened")
    run_scenario(root, "reader-text-shortcut", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*1/5", "300:SWIPE:240,790,240,570,300", "1300:TAP:240,740",
        "0:WAIT:SCREEN:.*Reader Font Size.*Focus Reading",
        "300:SHOT:{output}/before.bmp", "600:TAP:160,677",
        "1800:SHOT:{output}/after.bmp", "2300:TAP:100,100", "3500:QUIT",
    ], [r"Progress saved: spine=0 offset=0 page=0"], ["before.bmp", "after.bmp"])
    shortcut = root / "reader-text-shortcut"
    settings = json.loads((shortcut / "sd/.crosspoint/settings.json").read_text())
    if settings.get("focusReadingEnabled") != 1 or settings.get("orientation") != 0:
        raise RuntimeError("reader text shortcut did not save focus reading or changed orientation")
    before = Image.open(shortcut / "before.png").convert("1").crop((0, 0, 480, 270))
    after = Image.open(shortcut / "after.png").convert("1").crop((0, 0, 480, 270))
    if ImageChops.difference(before, after).getbbox() is None:
        raise RuntimeError("reader text shortcut did not update the visible book page")
    run_scenario(root, "reader-text-font-list", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*1/5", "300:SWIPE:240,790,240,570,300", "1300:TAP:240,740",
        "0:WAIT:SCREEN:.*Reader Font Size.*Focus Reading", "300:TAP:150,390",
        "0:WAIT:SCREEN:.*Font.*Noto Sans.*Selected", "500:QUIT",
    ], [], [])
    run_scenario(root, "reader-text-advanced", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*1/5", "300:SWIPE:240,790,240,570,300", "1300:TAP:240,740",
        "0:WAIT:SCREEN:.*Reader Font Size.*Focus Reading", "300:TAP:450,332",
        "0:WAIT:SCREEN:.*Word Spacing.*Character Spacing", "300:TAP:150,390",
        "0:WAIT:SCREEN:.*Word Spacing.*125%", "300:TAP:235,425",
        "0:WAIT:SCREEN:.*Word Spacing.*125%.*Character Spacing", "500:QUIT",
    ], [], [])
    advanced = json.loads((root / "reader-text-advanced/sd/.crosspoint/settings.json").read_text())
    if advanced.get("wordSpacing") != 125:
        raise RuntimeError("in-book word spacing change was not saved")
    run_scenario(root, "reader-live-margin", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*1/5", "300:SHOT:{output}/before.bmp",
        "700:SWIPE:240,790,240,570,300", "1700:TAP:240,740",
        "0:WAIT:SCREEN:.*Reader Font Size.*Focus Reading", "300:SWIPE:220,670,220,420,300",
        "0:WAIT:SCREEN:.*Word Spacing.*Screen Margin", "300:TAP:150,675",
        "0:WAIT:SCREEN:.*Screen Margin.*40", "400:TAP:240,638",
        "1800:SHOT:{output}/after.bmp", "2400:QUIT",
    ], [], ["before.bmp", "after.bmp"])
    margin_run = root / "reader-live-margin"
    margin_settings = json.loads((margin_run / "sd/.crosspoint/settings.json").read_text())
    if margin_settings.get("screenMargin") != 40:
        raise RuntimeError("in-book margin change was not saved")
    edge_ink = []
    for name in ("before", "after"):
        edge = Image.open(margin_run / f"{name}.png").convert("1").crop((0, 20, 39, 190))
        edge_ink.append(edge.histogram()[0])
    if edge_ink[0] == 0 or edge_ink[1] != 0:
        raise RuntimeError("in-book margin change did not move text away from the edge")
    classic_settings = root / "reader-text-classic/sd/.crosspoint/settings.json"
    classic_settings.parent.mkdir(parents=True)
    classic_settings.write_text('{"readerMenuStyle": 0}')
    run_scenario(root, "reader-text-classic", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*1/5", "300:SWIPE:240,790,240,570,300",
        "0:WAIT:SCREEN:.*Contents.*Text.*More", "500:BACK", "1200:QUIT",
    ], [], [])
    run_scenario(root, "reader-home-shortcut", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*1/5", "500:DOWN",
        "0:WAIT:SCREEN:.*2/5", "300:SWIPE:220,4,220,230,300",
        "0:WAIT:Entering activity: FrontlightPanel", "500:TAP:295,290",
        "0:WAIT:Entering activity: Home", "600:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*2/5", "700:QUIT",
    ], [r"Progress saved:.*page=1", r"Exiting activity: EpubReader"], [])
    disabled_settings = root / "reader-menu-touch-disabled/sd/.crosspoint/settings.json"
    disabled_settings.parent.mkdir(parents=True)
    disabled_settings.write_text('{"touchReaderControls": 0, "tapForReaderMenu": 1}')
    run_scenario(root, "reader-menu-touch-disabled", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*1/5", "300:SHOT:{output}/before.bmp", "500:TAP:240,400",
        "1000:SHOT:{output}/after.bmp", "1300:SWIPE:240,790,240,570,300", "2300:TAP:240,740",
        "0:WAIT:SCREEN:.*Reader Font Size.*Focus Reading", "500:QUIT",
    ], [], ["before.bmp", "after.bmp"])
    locked = root / "reader-menu-touch-disabled"
    if ImageChops.difference(Image.open(locked / "before.png").convert("L"),
                             Image.open(locked / "after.png").convert("L")).getbbox():
        raise RuntimeError("center tap opened the reader menu while reader touch was disabled")
    run_scenario(root, "reader-switch-sheets", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140", "0:WAIT:SCREEN:.*1/5",
        "300:SWIPE:240,790,240,570,300", "0:WAIT:SCREEN:.*Contents.*Text.*More",
        "400:SWIPE:220,4,220,230,300", "0:WAIT:Entering activity: FrontlightPanel",
        "500:SWIPE:240,790,240,570,300", "0:WAIT:Exiting activity: FrontlightPanel",
        "0:WAIT:SCREEN:.*Contents.*Text.*More", "500:TAP:240,740",
        "0:WAIT:SCREEN:.*Reader Font Size.*Focus Reading", "500:QUIT",
    ], [], [])
    run_scenario(root, "reader-switch-after-reflow", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140", "0:WAIT:SCREEN:.*1/5",
        "300:SWIPE:240,790,240,570,300", "1300:TAP:240,740",
        "0:WAIT:SCREEN:.*Reader Font Size.*Focus Reading", "500:TAP:160,677",
        "1800:SWIPE:220,4,220,230,300", "0:WAIT:Entering activity: FrontlightPanel",
        "0:WAIT:SCREEN:.*Brightness.*Warmth", "500:SHOT:{output}/quick.bmp", "1000:TAP:240,740",
        "0:WAIT:Exiting activity: FrontlightPanel", "1000:SHOT:{output}/page.bmp", "2000:QUIT",
    ], [], ["quick.bmp", "page.bmp"])
    reflow = root / "reader-switch-after-reflow"
    # The restored snapshot is monochrome while the later page repaint is
    # antialiased. Compare their ink masks below the quick-settings sheet.
    mask = lambda image: Image.open(image).convert("L").crop((0, 410, 480, 760)).point(
        lambda value: 255 if value >= 254 else 0)
    if ImageChops.difference(mask(reflow / "quick.png"), mask(reflow / "page.png")).getbbox():
        raise RuntimeError("reader text panel remained visible beneath quick settings after reflow")
    run_scenario(root, "browser-home-swipe", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "300:SWIPE:240,790,240,570,300",
        "0:WAIT:Entering activity: Home", "500:QUIT",
    ], [r"Exiting activity: FileBrowser"], [])
    for orientation in range(4):
        name = f"reader-menu-orientation-{orientation}"
        orientation_settings = root / name / "sd/.crosspoint/settings.json"
        orientation_settings.parent.mkdir(parents=True)
        orientation_settings.write_text(json.dumps({"orientation": orientation}))
        run_scenario(root, name, [
            "0:WAIT:Entering activity: Home", "200:TAP:180,345",
            "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
            "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
            "0:WAIT:Rendered page in", "500:SWIPE:0.5,0.98,0.5,0.70,300",
            "0:WAIT:SCREEN:.*Contents.*Text.*More", "400:SWIPE:0.5,0.01,0.5,0.30,300",
            "0:WAIT:Entering activity: FrontlightPanel", "400:SWIPE:0.5,0.98,0.5,0.70,300",
            "0:WAIT:Exiting activity: FrontlightPanel", "0:WAIT:SCREEN:.*Contents.*Text.*More",
            "1000:TAP:0.5,0.94",
            "0:WAIT:SCREEN:.*Reader Font Size", "500:QUIT",
        ], [], [])
        if "Exiting activity: EpubReader" in (root / name / "simulator.log").read_text():
            raise RuntimeError(f"bottom swipe left the book in orientation {orientation}")
    run_scenario(root, "settings-switch", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,560",
        "0:WAIT:SCREEN:.*Settings.*Controls", "300:SHOT:{output}/settings.bmp",
        "500:SWITCH_ON", "800:SWITCH_OFF", "1200:QUIT",
    ], [r"Entering activity: SettingsList", r"Slide switch on", r"Slide switch off"],
        ["settings.bmp"])
    developer_steps = [
        "0:WAIT:Entering activity: Home", "200:TAP:180,560",
        "0:WAIT:SCREEN:.*Settings.*Controls", "200:TAP:160,140",
        "0:WAIT:SCREEN:.*System.*Developer", "200:TAP:180,445",
        "0:WAIT:SCREEN:.*Developer.*USB diagnostics.*Page-turn tracing.*Restart",
    ]
    run_scenario(root, "developer", developer_steps + [
        "300:SHOT:{output}/developer.bmp", "500:QUIT",
    ], [], ["developer.bmp"])
    developer_log = (root / "developer/simulator.log").read_text()
    if "Prepare USB backup" in developer_log or "Restart to download mode" in developer_log:
        raise RuntimeError("Developer settings exposed the removed USB download screen")
    # Reopen the same simulated card to verify both persistence and UI control.
    for expected in (1, 0):
        run_scenario(root, "diagnostics-setting", developer_steps + ["200:TAP:180,140", "1000:QUIT"], [], [])
        settings = json.loads((root / "diagnostics-setting/sd/.crosspoint/settings.json").read_text())
        if settings.get("diagnosticsEnabled") != expected:
            raise RuntimeError(f"diagnostics setting was not saved as {expected}")

    for expected in (1, 0):
        run_scenario(root, "trace-setting", developer_steps + ["200:TAP:180,200", "1000:QUIT"], [], [])
        settings = json.loads((root / "trace-setting/sd/.crosspoint/settings.json").read_text())
        if settings.get("performanceTraceEnabled") != expected:
            raise RuntimeError(f"page-turn tracing was not saved as {expected}")

    # A file in place of the settings directory forces the save to fail.
    failure_sd = root / "diagnostics-save-failure/sd"
    failure_sd.mkdir(parents=True)
    (failure_sd / ".crosspoint").write_text("block settings directory")
    run_scenario(root, "diagnostics-save-failure", developer_steps + [
        "200:TAP:180,140", "0:WAIT:SCREEN:.*Could not save settings",
        "300:SHOT:{output}/error.bmp", "500:QUIT",
    ], [r"Failed to save developer setting"], ["error.bmp"])
    original = Image.open(root / "developer/developer.png").convert("1").crop((415, 125, 440, 151))
    failed = Image.open(root / "diagnostics-save-failure/error.png").convert("1").crop((415, 125, 440, 151))
    if ImageChops.difference(original, failed).getbbox() is not None:
        raise RuntimeError("diagnostics checkbox changed after its save failed")

    trace_failure_sd = root / "trace-save-failure/sd"
    trace_failure_sd.mkdir(parents=True)
    (trace_failure_sd / ".crosspoint").write_text("block settings directory")
    run_scenario(root, "trace-save-failure", developer_steps + [
        "200:TAP:180,200", "0:WAIT:SCREEN:.*Could not save settings",
        "300:SHOT:{output}/error.bmp", "500:QUIT",
    ], [r"Failed to save developer setting"], ["error.bmp"])
    original_trace = Image.open(root / "developer/developer.png").convert("1").crop((415, 185, 440, 211))
    failed_trace = Image.open(root / "trace-save-failure/error.png").convert("1").crop((415, 185, 440, 211))
    if ImageChops.difference(original_trace, failed_trace).getbbox() is not None:
        raise RuntimeError("page-turn tracing checkbox changed after its save failed")

    run_scenario(root, "restart-cancel", developer_steps + [
        "200:TAP:180,260", "0:WAIT:SCREEN:.*Restart device.*Cancel",
        "200:TAP:200,405", "500:WAIT:SCREEN:.*Developer.*USB diagnostics.*Restart", "500:QUIT",
    ], [], [])
    if "Silent restart (target=home)" in (root / "restart-cancel/simulator.log").read_text():
        raise RuntimeError("canceling restart unexpectedly requested a reboot")
    run_scenario(root, "restart-confirm", developer_steps + [
        "200:TAP:180,260", "0:WAIT:SCREEN:.*Restart device.*Cancel",
        "200:TAP:200,465", r"0:WAIT:Silent restart \(target=home\)", "500:QUIT",
    ], [r"Silent restart \(target=home\)"], [])
    run_scenario(root, "recovery-cancel", developer_steps + [
        "200:TAP:180,320", "0:WAIT:SCREEN:.*Open BOOX Recovery.*Cancel",
        "200:TAP:200,405", "500:WAIT:SCREEN:.*Developer.*BOOX Recovery", "500:QUIT",
    ], [], [])
    if "Simulated BOOX Recovery request" in (root / "recovery-cancel/simulator.log").read_text():
        raise RuntimeError("canceling recovery unexpectedly selected the recovery partition")
    run_scenario(root, "recovery-confirm", developer_steps + [
        "200:TAP:180,320", "0:WAIT:SCREEN:.*Open BOOX Recovery.*Cancel",
        "200:TAP:200,465", "0:WAIT:Simulated BOOX Recovery request",
        "0:WAIT:SCREEN:.*BOOX Recovery is not.*available", "500:QUIT",
    ], [r"Simulated BOOX Recovery request", r"SCREEN:.*BOOX Recovery is not.*available"], [])
    if "Choose Restart there" in re.findall(
            r"^\[SIM\] SCREEN: (.*)$", (root / "recovery-confirm/simulator.log").read_text(), re.MULTILINE)[-1]:
        raise RuntimeError("the confirmation popup remained visible beneath the error")
    run_scenario(root, "usb-cancel", developer_steps + [
        "200:TAP:180,380", "0:WAIT:SCREEN:.*Restart into USB.*download mode.*Cancel",
        "200:TAP:200,405", "500:WAIT:SCREEN:.*Developer.*USB download mode", "500:QUIT",
    ], [], [])
    if "Simulated USB download request" in (root / "usb-cancel/simulator.log").read_text():
        raise RuntimeError("canceling USB download unexpectedly requested a reset")
    run_scenario(root, "usb-confirm", developer_steps + [
        "200:TAP:180,380", "0:WAIT:SCREEN:.*Restart into USB.*download mode.*Cancel",
        "200:TAP:200,465", "0:WAIT:Simulated USB download request",
        "0:WAIT:SCREEN:.*Could not enter USB.*download", "300:SHOT:{output}/usb-error.bmp", "500:QUIT",
    ], [r"Simulated USB download request", r"SCREEN:.*Could not enter USB.*download"], ["usb-error.bmp"])
    usb_log = (root / "usb-confirm/simulator.log").read_text()
    guidance = usb_log.find("Connect a computer")
    restart = usb_log.find("Simulated USB download request")
    if guidance < 0 or restart < guidance:
        raise RuntimeError("USB instructions were not rendered before the reset request")
    for name in ("restart-cancel", "recovery-cancel", "usb-cancel"):
        log = (root / name / "simulator.log").read_text()
        screens = re.findall(r"^\[SIM\] SCREEN: (.*)$", log, re.MULTILINE)
        if not screens or "Developer" not in screens[-1] or "Cancel" in screens[-1]:
            raise RuntimeError(f"{name} did not return to Developer settings")



if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError) as error:
        sys.exit(str(error))
