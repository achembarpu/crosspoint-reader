#!/usr/bin/env python3
"""Exercise reader overlay actions that replace the stored page snapshot."""

import json
import shutil
import tempfile
import zipfile
from pathlib import Path

from PIL import Image, ImageStat

from progress_fixture import progress_files, read_saved_progress

import smoke


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="overlay-actions-", dir=smoke.ARTIFACTS))
    enter = ["0:WAIT:Entering activity: Home", "200:TAP:180,345", "0:WAIT:SCREEN:.*SD card.*books",
             "200:TAP:150,140", "0:WAIT:SCREEN:.*sample", "200:TAP:150,140", "0:WAIT:SCREEN:.*1/[0-9]+",
             "300:SWIPE:240,790,240,570,300", "0:WAIT:SCREEN:.*Contents.*Text.*More"]

    smoke.run_scenario(root, "contents", enter + ["500:TAP:80,740", "0:WAIT:SCREEN:.*Contents.*Long Chapter",
                                                   "500:TAP:100,605", "0:WAIT:Progress saved: spine=1",
                                                   "1200:QUIT"], [], [])
    progress, = progress_files((root / "contents"))
    assert int.from_bytes(read_saved_progress(progress)[:2], "little") == 1

    # Seven entries and five visible rows put the last page at top index two,
    # rather than a full page boundary. All entries point at the current spine
    # so opening Contents selects its last entry and exposes that viewport.
    many_entries = root / "many-contents.epub"
    with zipfile.ZipFile(smoke.FIXTURE) as source, zipfile.ZipFile(many_entries, "w") as dest:
        for info in source.infolist():
            data = source.read(info.filename)
            if info.filename == "OEBPS/toc.ncx":
                points = "".join(
                    f'<navPoint id="n{i}" playOrder="{i}"><navLabel><text>Chapter {i}</text></navLabel>'
                    f'<content src="chapter0.xhtml"/></navPoint>' for i in range(1, 8)
                )
                data = ('<?xml version="1.0"?><ncx xmlns="http://www.daisy.org/z3986/2005/ncx/">'
                        '<navMap>' + points + '</navMap></ncx>').encode()
            dest.writestr(info, data)
    smoke.run_scenario(root, "contents-last-page", enter + [
        "500:TAP:80,740", "0:WAIT:SCREEN:.*Contents.*2/2.*Chapter 7", "400:QUIT",
    ], [], [], many_entries)

    smoke.run_scenario(root, "focus", enter + ["500:TAP:240,740", "0:WAIT:SCREEN:.*Text.*Focus Reading",
                                                "500:TAP:100,675", "2500:QUIT"], [], [])
    settings = json.loads((root / "focus/sd/.crosspoint/settings.json").read_text())
    assert settings["focusReadingEnabled"] == 1

    size_popup = enter + ["500:TAP:240,740", "0:WAIT:SCREEN:.*Text.*Reader Font Size", "500:TAP:100,460",
                          "0:WAIT:SCREEN:.*Reader Font Size.*16 pt"]
    smoke.run_scenario(root, "size", size_popup + ["500:TAP:230,454", "2500:QUIT"], [], [])
    settings = json.loads((root / "size/sd/.crosspoint/settings.json").read_text())
    assert settings["fontSize"] == 16

    # Vector fonts offer fifteen sizes, more than fit in the dialog. Swipe to
    # the last row and choose it while the reader's deferred callback is used.
    sd = root / "size-scroll/sd"
    (sd / ".crosspoint").mkdir(parents=True)
    font_dir = sd / ".fonts/ScrollProbe"
    font_dir.mkdir(parents=True)
    for font in (smoke.ROOT / "lib/EpdFont/builtinFonts/source/NotoSans").glob("*.ttf"):
        shutil.copyfile(font, font_dir / font.name)
    (sd / ".crosspoint/settings.json").write_text(json.dumps({"sdFontFamilyName": "ScrollProbe", "fontSize": 14}))
    smoke.run_scenario(root, "size-scroll", size_popup + [
        "500:SWIPE:240,650,240,250,300", "0:WAIT:SCREEN:.*22 pt", "500:TAP:230,730", "2500:QUIT",
    ], [], [])
    settings = json.loads((sd / ".crosspoint/settings.json").read_text())
    assert settings["fontSize"] == 22

    smoke.run_scenario(root, "size-cancel", size_popup + ["500:TAP:10,10", "2500:QUIT"], [], [])
    settings_file = root / "size-cancel/sd/.crosspoint/settings.json"
    if settings_file.exists():
        assert json.loads(settings_file.read_text()).get("fontSize", 14) == 14

    smoke.run_scenario(root, "night", enter + ["500:TAP:400,740", "0:WAIT:SCREEN:.*More.*Night Mode",
                                                "500:TAP:100,532", "2500:QUIT"], [], [])
    settings = json.loads((root / "night/sd/.crosspoint/settings.json").read_text())
    assert settings["screenInverted"] == 1

    scope_sd = root / "night-scope/sd/.crosspoint"
    scope_sd.mkdir(parents=True)
    (scope_sd / "settings.json").write_text(json.dumps({"screenInverted": 1}))
    smoke.run_scenario(root, "night-scope", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,560", "0:WAIT:SCREEN:.*Settings.*Display",
        "200:TAP:180,225", "0:WAIT:SCREEN:.*Night Mode Scope.*Everywhere", "300:SHOT:{output}/everywhere.bmp",
        "800:TAP:150,695", "0:WAIT:SCREEN:.*Night Mode Scope.*Reading only", "450:SHOT:{output}/settings.bmp",
        "800:TAP:25,64", "0:WAIT:SCREEN:.*Settings.*Display.*Reader", "400:SWIPE:240,790,240,570,300",
        "0:WAIT:Entering activity: Home", "500:TAP:180,345", "0:WAIT:SCREEN:.*SD card.*books",
        "200:TAP:150,140", "0:WAIT:SCREEN:.*sample", "200:TAP:150,140", "0:WAIT:SCREEN:.*Short Chapter.*1/5",
        "500:SHOT:{output}/reader.bmp", "1000:SWIPE:220,4,220,230,300",
        "0:WAIT:Entering activity: FrontlightPanel", "400:SHOT:{output}/panel.bmp", "900:TAP:295,290",
        "0:WAIT:Entering activity: Home", "500:SHOT:{output}/home.bmp", "1000:QUIT",
    ], [], ["everywhere.bmp", "settings.bmp", "reader.bmp", "panel.bmp", "home.bmp"])
    settings = json.loads((scope_sd / "settings.json").read_text())
    assert settings["screenInverted"] == settings["nightModeReadingOnly"] == 1
    for screenshot, dark in (("everywhere", True), ("settings", False), ("reader", True), ("panel", True),
                             ("home", False)):
        with Image.open(root / f"night-scope/{screenshot}.bmp") as image:
            brightness = ImageStat.Stat(image.convert("L")).mean[0]
            assert (brightness < 128) == dark, (screenshot, brightness)

    smoke.run_scenario(root, "orientation", enter + ["500:TAP:400,740",
                                                      "0:WAIT:SCREEN:.*More.*Reading Orientation",
                                                      "500:TAP:100,605", "0:WAIT:SCREEN:.*Landscape CW",
                                                      "500:TAP:230,390", "2500:QUIT"], [], [])
    settings = json.loads((root / "orientation/sd/.crosspoint/settings.json").read_text())
    assert settings["orientation"] == 1
    print(f"PASS reader overlay actions: {root}")


if __name__ == "__main__":
    main()
