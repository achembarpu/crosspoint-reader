#!/usr/bin/env python3
"""Generate and run synthetic Indic, PUA-collision and resume checks on Picco.

The simulator is supplied by the integration checkout; this script never builds
firmware.  --generate-only validates and saves the fixtures without a simulator.
"""

from __future__ import annotations

import argparse
import io
import json
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[2]
LAYOUT = ROOT / "test/complex_shaper/data/NotoSansBengali-Regular.layout"
FONT_NAME = "IndicFixture"
# The fixture's Bengali word কি emits GIDs 57,22. U+F0039 therefore collides
# with an actual shaped glyph token, while mapping to a different outline.
PUA_TO_CONTROL = {0xF0039: "X", 0xFE000: "Y", 0x100000: "Z"}
COLLIDING_GID = 57


def make_font(path: Path) -> None:
    from fontTools.fontBuilder import FontBuilder
    from fontTools.pens.ttGlyphPen import TTGlyphPen
    from fontTools.ttLib import TTFont

    source = TTFont(LAYOUT, recalcTimestamp=False)
    order = source.getGlyphOrder()
    if len(order) <= COLLIDING_GID or order[COLLIDING_GID] != "uni09BF":
        raise RuntimeError("Bengali layout fixture changed; update the collision oracle")
    extra = ["fixtureASCII", "fixtureX", "fixtureY", "fixtureZ", "fixtureHeb1", "fixtureHeb2", "fixtureHeb3", "fixtureHeb4"]
    builder = FontBuilder(source["head"].unitsPerEm, isTTF=True)
    builder.setupGlyphOrder(order + extra)
    cmap = dict(source.getBestCmap())
    cmap.update({cp: "fixtureASCII" for cp in range(0x21, 0x7F)})
    cmap.update({ord("X"): "fixtureX", ord("Y"): "fixtureY", ord("Z"): "fixtureZ",
                 0xF0039: "fixtureX", 0xFE000: "fixtureY", 0x100000: "fixtureZ",
                 0x05E9: "fixtureHeb1", 0x05DC: "fixtureHeb2", 0x05D5: "fixtureHeb3", 0x05DD: "fixtureHeb4"})
    builder.setupCharacterMap(cmap)
    glyphs = {}
    for index, name in enumerate(order + extra):
        pen = TTGlyphPen(None)
        if name not in ("space", "uni200C", "uni200D"):
            x, width, height = 80 + (index % 3) * 70, 90 + (index % 4) * 35, 300 + (index % 5) * 55
            if name == "fixtureX":
                x, width, height = 10, 450, 700
            elif name == "fixtureY":
                x, width, height = 250, 140, 600
            elif name == "fixtureZ":
                x, width, height = 50, 320, 200
            pen.moveTo((x, 0))
            pen.lineTo((x + width, 0))
            pen.lineTo((x + width, height))
            pen.lineTo((x, height))
            pen.closePath()
        glyphs[name] = pen.glyph()
    builder.setupGlyf(glyphs)
    metrics = dict(source["hmtx"].metrics)
    metrics.update({name: (600, 0) for name in extra})
    builder.setupHorizontalMetrics(metrics)
    builder.setupHorizontalHeader(ascent=900, descent=-250)
    builder.setupNameTable({"familyName": FONT_NAME, "styleName": "Regular", "uniqueFontIdentifier": "indic-fixture-1",
                            "fullName": f"{FONT_NAME} Regular", "psName": "IndicFixture-Regular", "version": "Version 1.0"})
    builder.setupOS2(sTypoAscender=900, sTypoDescender=-250, usWinAscent=900, usWinDescent=250)
    builder.setupPost()
    builder.setupMaxp()
    # The existing OFL-licensed layout tables retain their original glyph IDs;
    # every outline above is artificial and is not a representation of a script.
    for tag in ("GSUB", "GPOS", "GDEF"):
        if tag in source:
            builder.font[tag] = source[tag]
    builder.font.recalcTimestamp = False
    builder.save(path)

    generated = TTFont(path)
    cmap = generated.getBestCmap()
    for cp, control in PUA_TO_CONTROL.items():
        if cmap[cp] != cmap[ord(control)]:
            raise RuntimeError(f"literal U+{cp:04X} does not match control {control}")
    if generated.getGlyphID(cmap[0xF0039]) == COLLIDING_GID:
        raise RuntimeError("literal PUA and shaped glyph unexpectedly name the same outline")
    if generated["glyf"][cmap[0xF0039]].coordinates == generated["glyf"][order[COLLIDING_GID]].coordinates:
        raise RuntimeError("literal and shaped collision glyphs must be visibly distinct")


def make_book(path: Path, literal: bool) -> None:
    container = '''<?xml version="1.0"?>
<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
 <rootfiles><rootfile full-path="OPS/package.opf" media-type="application/oebps-package+xml"/></rootfiles>
</container>'''
    package = '''<?xml version="1.0"?>
<package version="2.0" unique-identifier="uid" xmlns="http://www.idpf.org/2007/opf">
 <metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
  <dc:title>Indic resume fixture</dc:title><dc:identifier id="uid">synthetic-indic-resume</dc:identifier>
  <dc:language>bn</dc:language><dc:creator>Simulator fixture</dc:creator>
 </metadata>
 <manifest><item id="body" href="body.xhtml" media-type="application/xhtml+xml"/></manifest>
 <spine><itemref idref="body"/></spine>
</package>'''
    parts = [chr(cp) for cp in PUA_TO_CONTROL] if literal else list(PUA_TO_CONTROL.values())
    # Each paragraph includes mixed Hebrew/Bengali as well as a raw literal.
    # Repetition ensures page 2 also exercises those paths before and after reopen.
    block = (f"<p>BENGALI কি{parts[0]} কি{parts[1]} কি{parts[2]}</p>"
             f"<p>MIXED שלום কি{parts[0]} שלום</p>"
             f"<p>PLAIN {parts[0]}{parts[1]}{parts[2]} END</p>")
    body = ('<?xml version="1.0" encoding="utf-8"?>'
            '<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Indic fixture</title></head><body>'
            + block * 80 + '</body></html>')
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as book:
        book.writestr("mimetype", "application/epub+zip", compress_type=zipfile.ZIP_STORED)
        book.writestr("META-INF/container.xml", container)
        book.writestr("OPS/package.opf", package)
        book.writestr("OPS/body.xhtml", body)


def verify_books(literal: Path, reference: Path) -> None:
    with zipfile.ZipFile(literal) as actual, zipfile.ZipFile(reference) as expected:
        if actual.infolist()[0].filename != "mimetype" or actual.infolist()[0].compress_type != zipfile.ZIP_STORED:
            raise RuntimeError("EPUB mimetype must be the first, uncompressed entry")
        body = actual.read("OPS/body.xhtml").decode("utf-8")
        control = expected.read("OPS/body.xhtml").decode("utf-8")
        if body.translate(str.maketrans(PUA_TO_CONTROL)) != control:
            raise RuntimeError("literal and control EPUBs differ beyond their PUA characters")
        if not all(chr(cp) in body for cp in PUA_TO_CONTROL) or "שלום" not in body or "কি" not in body:
            raise RuntimeError("the fixture must contain every literal and both scripts")


def make_cpfont(font: Path, output: Path, firmware_root: Path) -> None:
    # Confirm the converter's Bengali subset still assigns the exercised
    # shaped glyph its original ID, before assuming the PUA collision holds.
    from fontTools.ttLib import TTFont
    sys.path.insert(0, str(firmware_root / "lib/EpdFont/scripts"))
    import shaping_blob

    render, _, _ = shaping_blob.build(str(font), ["bengali"])
    subset = TTFont(io.BytesIO(render))
    if subset.getGlyphID("uni09BF") != COLLIDING_GID:
        raise RuntimeError("converter renumbered the collision glyph; update this fixture")
    intervals = "ascii,hebrew,bengali,(0xF0039-0xF0039),(0xFE000-0xFE000),(0x100000-0x100000)"
    subprocess.run([sys.executable, str(firmware_root / "lib/EpdFont/scripts/fontconvert_sdcard.py"), str(font),
                    "--intervals", intervals, "--size", "14", "-o", str(output)], check=True)
    data = output.read_bytes()
    version = struct.unpack_from("<H", data, 8)[0]
    count = struct.unpack_from("<I", data, 36)[0]
    start = struct.unpack_from("<I", data, 56)[0]
    intervals = [struct.unpack_from("<III", data, start + 12 * index) for index in range(count)]
    literal = next((entry for entry in intervals if entry[0] <= 0xF0039 <= entry[1]), None)
    shaped = next((entry for entry in intervals if entry[0] <= 0x110000 + COLLIDING_GID <= entry[1]), None)
    if version != 5 or literal is None or shaped is None:
        raise RuntimeError("generated cpfont does not separate v5 literal and shaped glyph indices")
    literal_index = literal[2] + 0xF0039 - literal[0]
    shaped_index = shaped[2] + 0x110000 + COLLIDING_GID - shaped[0]
    if literal_index == shaped_index:
        raise RuntimeError("generated cpfont glyph indices unexpectedly collide")


def has_shaped_gid(cache: Path) -> bool:
    # TextBlock display forms are stored as UTF-8 bytes in the section. A
    # glyph token preceded by an advance token proves the shaped form exists;
    # an escaped literal is preceded by U+FFFFE instead.
    needle = chr(0xF0000 + COLLIDING_GID).encode("utf-8")
    for section in (cache / "sections").glob("*.bin"):
        data = section.read_bytes()
        pos = data.find(needle)
        while pos >= 0:
            try:
                before = data[pos - 4:pos].decode("utf-8") if pos >= 4 else ""
            except UnicodeDecodeError:
                before = ""
            if len(before) == 1 and 0xFE000 <= ord(before) <= 0xFFFFD:
                return True
            pos = data.find(needle, pos + 1)
    return False


def run_simulator(firmware_root: Path, simulator: Path, output: Path, fixture: dict[str, Path], modes: list[str]) -> None:
    sys.path.insert(0, str(firmware_root / "tools/picco"))
    import smoke
    from progress_fixture import read_saved_progress
    from PIL import Image, ImageChops

    smoke.ROOT = firmware_root
    smoke.PROGRAM = simulator
    enter = ["0:WAIT:Entering activity: Home", "200:TAP:180,345", "0:WAIT:SCREEN:.*SD card.*books",
             "200:TAP:150,140", "0:WAIT:SCREEN:.*sample", "200:TAP:150,140"]
    first = enter + ["0:WAIT:SCREEN:.*1/(?:[2-9]|[1-9][0-9]+)", "600:SHOT:{output}/first.bmp",
                     "500:DOWN", "0:WAIT:SCREEN:.*2/[0-9]+", "700:SHOT:{output}/before.bmp", "1000:QUIT"]
    reference = enter + ["0:WAIT:SCREEN:.*1/(?:[2-9]|[1-9][0-9]+)", "600:SHOT:{output}/first.bmp", "600:QUIT"]
    reopen = enter + ["0:WAIT:SCREEN:.*2/[0-9]+", "700:SHOT:{output}/after.bmp", "1000:QUIT"]

    for mode in modes:
        for variant in ("literal", "reference"):
            name = f"{mode}-{variant}"
            sd = output / name / "sd"
            font_dir = sd / ".fonts" / FONT_NAME
            font_dir.mkdir(parents=True)
            (sd / ".crosspoint").mkdir()
            shutil.copyfile(fixture[mode], font_dir / fixture[mode].name)
            (sd / ".crosspoint/settings.json").write_text(json.dumps({"sdFontFamilyName": FONT_NAME, "fontSize": 14,
                                                                      "statusBarClock": 0}))
            steps = first if variant == "literal" else reference
            font_check = (r"Loaded TTF font: IndicFixture" if mode == "vector"
                          else r"Loaded .*IndicFixture_14\.cpfont")
            smoke.run_scenario(output, name, steps, [font_check, r"SHAPE.*Face ready", r"SCREEN:.*BENGALI"],
                               [], fixture[variant])
        literal_dir = output / f"{mode}-literal"
        reference_dir = output / f"{mode}-reference"
        a = Image.open(literal_dir / "first.bmp").convert("1")
        b = Image.open(reference_dir / "first.bmp").convert("1")
        if ImageChops.difference(a, b).getbbox():
            raise RuntimeError(f"{mode}: literal PUA glyphs differ from their matching controls")
        caches = list((literal_dir / "sd/.crosspoint").glob("epub_*"))
        if len(caches) != 1:
            raise RuntimeError(f"{mode}: expected one book cache, got {caches}")
        cache = caches[0]
        if not has_shaped_gid(cache):
            raise RuntimeError(f"{mode}: section does not contain the expected shaped GID {COLLIDING_GID}")
        progress = cache / "progress.bin"
        before = read_saved_progress(progress)
        if len(before) < 10 or struct.unpack_from("<HH", before) != (0, 1):
            raise RuntimeError(f"{mode}: page 2 was not saved as spine 0, page 1")
        smoke.run_scenario(output, f"{mode}-literal", reopen, [r"Loaded cache: 0, 1"], [], fixture["literal"])
        after = read_saved_progress(progress)
        if before[:4] != after[:4] or before[6:10] != after[6:10]:
            raise RuntimeError(f"{mode}: saved page or visible-text offset changed on reopen")
        before_image = Image.open(literal_dir / "before.bmp").convert("1")
        after_image = Image.open(literal_dir / "after.bmp").convert("1")
        if ImageChops.difference(before_image, after_image).getbbox():
            raise RuntimeError(f"{mode}: reopened page differs from the saved page")
        print(f"PASS {mode}: literal/control rendering, shaped cache and saved-position reopen")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--firmware-root", type=Path, default=ROOT)
    parser.add_argument("--simulator", type=Path, help="existing Picco simulator executable")
    parser.add_argument("--artifacts", type=Path, default=Path(tempfile.gettempdir()))
    parser.add_argument("--font-mode", choices=("vector", "cpfont", "both"), default="both")
    parser.add_argument("--generate-only", action="store_true", help="make fixtures without launching the simulator")
    args = parser.parse_args()
    firmware_root = args.firmware_root.resolve()
    modes = ["vector", "cpfont"] if args.font_mode == "both" else [args.font_mode]
    args.artifacts.mkdir(parents=True, exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix="indic-resume-", dir=args.artifacts))
    print(f"Artifacts: {output}", flush=True)
    fixture = {"literal": output / "literal.epub", "reference": output / "reference.epub",
               "vector": output / f"{FONT_NAME}-Regular.ttf", "cpfont": output / f"{FONT_NAME}_14.cpfont"}
    make_font(fixture["vector"])
    make_book(fixture["literal"], True)
    make_book(fixture["reference"], False)
    verify_books(fixture["literal"], fixture["reference"])
    if "cpfont" in modes:
        make_cpfont(fixture["vector"], fixture["cpfont"], firmware_root)
    if args.generate_only:
        return
    simulator = (args.simulator or firmware_root / ".pio/build/simulator_picco/program").resolve()
    if not simulator.is_file():
        raise SystemExit(f"Picco simulator not found: {simulator}; build it separately before running")
    run_simulator(firmware_root, simulator, output, fixture, modes)


if __name__ == "__main__":
    main()
