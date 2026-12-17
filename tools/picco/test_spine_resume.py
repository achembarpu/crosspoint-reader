#!/usr/bin/env python3
"""Verify first-open and saved-position behavior for an EPUB text reference."""

import shutil
import json
import struct
import tempfile
import zipfile
from pathlib import Path

from PIL import Image, ImageChops

from section_fixture import legacy_section_bytes, published_section

from progress_fixture import read_saved_progress, seed_legacy_progress

from smoke import ARTIFACTS, run_scenario


def make_book(path: Path) -> None:
    container = '''<?xml version="1.0"?>
<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
 <rootfiles><rootfile full-path="OPS/package.opf" media-type="application/oebps-package+xml"/></rootfiles>
</container>'''
    package = '''<?xml version="1.0"?>
<package version="2.0" unique-identifier="uid" xmlns="http://www.idpf.org/2007/opf">
 <metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
  <dc:title>Resume test</dc:title><dc:identifier id="uid">resume-test</dc:identifier>
  <dc:language>en</dc:language><dc:creator>Test</dc:creator>
 </metadata>
 <manifest><item id="preface" href="preface.xhtml" media-type="application/xhtml+xml"/>
  <item id="body" href="body.xhtml" media-type="application/xhtml+xml"/>
  <item id="style" href="style.css" media-type="text/css"/></manifest>
 <spine><itemref idref="preface"/><itemref idref="body"/></spine>
 <guide><reference type="start" href="body.xhtml"/></guide>
</package>'''
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as book:
        book.writestr("mimetype", "application/epub+zip", compress_type=zipfile.ZIP_STORED)
        book.writestr("META-INF/container.xml", container)
        book.writestr("OPS/package.opf", package)
        book.writestr("OPS/style.css", "p { font-style: italic; }")
        book.writestr("OPS/preface.xhtml", '<html xmlns="http://www.w3.org/1999/xhtml">'
                      '<body><p>PREFACE TOKEN</p></body></html>')
        book.writestr("OPS/body.xhtml", '<html xmlns="http://www.w3.org/1999/xhtml">'
                      '<body><p>BODY TOKEN</p></body></html>')


def main() -> None:
    ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="spine-resume-", dir=ARTIFACTS))
    fixture = root / "resume.epub"
    make_book(fixture)
    steps = [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*1/1", "400:QUIT",
    ]
    name = "resume"

    def check(label: str, checks: list[str]) -> None:
        run_scenario(root, name, steps, checks, [], fixture)
        output = root / name
        shutil.copyfile(output / "simulator.log", output / f"{label}.log")

    check("first-open", [r"Opened for first time, navigating to text reference at index 1",
                         r"SCREEN:.*BODY.*TOKEN"])
    cache_dirs = list((root / name / "sd" / ".crosspoint").glob("epub_*"))
    if len(cache_dirs) != 1:
        raise RuntimeError(f"expected one EPUB cache directory, got {cache_dirs}")
    progress = cache_dirs[0] / "progress.bin"
    for size in (4, 6, 10):
        backups_before = set(cache_dirs[0].glob("progress.legacy.*"))
        seed_legacy_progress(progress, bytes(size))
        check(f"spine-zero-{size}-bytes", [r"Loaded cache: 0, 0", r"SCREEN:.*PREFACE.*TOKEN"])
        backups_after = set(cache_dirs[0].glob("progress.legacy.*"))
        if backups_after == backups_before and not any(p.read_bytes() == bytes(size) for p in backups_after):
            raise RuntimeError("legacy text progress was not backed up during the format upgrade")
    seed_legacy_progress(progress, b"\1\0\0\0")
    check("spine-one", [r"Loaded cache: 1, 0", r"SCREEN:.*BODY.*TOKEN"])
    # Recreate a version 19 CSS cache and its old section. The automatic
    # upgrade must recover the position and preserve the old layout.
    css_cache = cache_dirs[0] / "css_rules.cache"
    compact = css_cache.read_bytes()
    rule_count = struct.unpack_from("<H", compact, 2)[0]
    style_count = struct.unpack_from("<H", compact, 24)[0]
    style_size = 93
    styles = [compact[26 + i * style_size:26 + (i + 1) * style_size] for i in range(style_count)]
    pos = 26 + style_count * style_size
    legacy = bytearray(bytes((19, compact[1])) + struct.pack("<H", rule_count))
    for _ in range(rule_count):
        length, style_index = struct.unpack_from("<HH", compact, pos)
        pos += 4
        legacy.extend(struct.pack("<H", length) + compact[pos:pos + length] + styles[style_index])
        pos += length
    css_cache.write_bytes(legacy)
    current = published_section(cache_dirs[0], 1)
    section_before = legacy_section_bytes(current.read_bytes(), 79)
    for generated in (cache_dirs[0] / "sections").glob("1.g*.bin"):
        generated.unlink()
    section = cache_dirs[0] / "sections/1.bin"
    section.write_bytes(section_before)
    seed_legacy_progress(progress, b"\1\0\0\0")
    check("css-cache-upgrade", [r"Loaded cache: 1, 0", r"SCREEN:.*BODY.*TOKEN"])
    if css_cache.read_bytes()[0] != 24 or section.read_bytes() != section_before:
        raise RuntimeError("CSS upgrade failed or replaced the legacy section")
    seed_legacy_progress(progress, b"\0\0\0")
    error_steps = steps[:-2] + ["0:WAIT:SCREEN:.*Saved progress needs.*attention", "400:QUIT"]
    run_scenario(root, name, error_steps, [r"Could not safely read progress"], [], fixture)
    if progress.read_bytes() != b"\0\0\0":
        raise RuntimeError("invalid progress was overwritten")

    # Version 78 has the same page encoding as 79. Seed it from a real
    # section and exercise old page-only positions through the rebuild.
    enter = ["0:WAIT:Entering activity: Home", "200:TAP:180,345",
             "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
             "0:WAIT:SCREEN:.*sample", "200:TAP:150,140"]
    run_scenario(root, "upgrade-source", enter + ["0:WAIT:SCREEN:.*1/5", "400:DOWN",
                 "0:WAIT:SCREEN:.*2/5", "600:SHOT:{output}/before.bmp", "1000:QUIT"], [], [])
    source_sd = root / "upgrade-source/sd"
    source_cache, = (source_sd / ".crosspoint").glob("epub_*")
    saved = read_saved_progress(source_cache / "progress.bin")
    current = published_section(source_cache, 0)
    # The previously installed Picco build used the same section format with
    # layout revision 2. Repagination must preserve its anchored position.
    revision_sd = root / "layout-revision-upgrade" / "sd"
    shutil.copytree(source_sd, revision_sd)
    revision_cache = revision_sd / source_cache.relative_to(source_sd)
    revision_section = revision_sd / current.relative_to(source_sd)
    old_layout = bytearray(revision_section.read_bytes())
    old_layout[39] = 2
    for peer in revision_section.parent.glob("0.g*.bin"):
        if peer != revision_section:
            peer.unlink()
    revision_section.write_bytes(old_layout)
    run_scenario(root, "layout-revision-upgrade",
                 enter + ["0:WAIT:SCREEN:.*2/5", "700:SHOT:{output}/after.bmp", "1200:QUIT"], [], [])
    restored = read_saved_progress(revision_cache / "progress.bin")
    if restored[:4] != saved[:4] or restored[6:10] != saved[6:10]:
        raise RuntimeError("layout revision upgrade lost the anchored position")
    rebuilt = published_section(revision_cache, 0)
    if rebuilt.read_bytes()[39] == 2:
        raise RuntimeError("layout revision upgrade reused the obsolete layout")
    before = Image.open(root / "upgrade-source/before.bmp").convert("1")
    after = Image.open(root / "layout-revision-upgrade/after.bmp").convert("1")
    if ImageChops.difference(before, after).getbbox():
        raise RuntimeError("layout revision upgrade changed the recovered page")

    section_bytes = legacy_section_bytes(current.read_bytes(), 78)
    for generated in (source_cache / "sections").glob("0.g*.bin"):
        generated.unlink()
    (source_cache / "sections/0.bin").write_bytes(section_bytes)
    for label, old_position in (("six-byte", saved[:6]), ("page-only", saved[:10] + b"\x02")):
        sd = root / label / "sd"
        shutil.copytree(source_sd, sd)
        cache, = (sd / ".crosspoint").glob("epub_*")
        seed_legacy_progress(cache / "progress.bin", old_position)
        run_scenario(root, label, enter + ["0:WAIT:SCREEN:.*2/5", "700:SHOT:{output}/after.bmp", "1200:QUIT"], [], [])
        restored = read_saved_progress(cache / "progress.bin")
        if restored[:4] != saved[:4] or restored[6:10] != saved[6:10]:
            raise RuntimeError(f"{label}: old page position did not survive section upgrade")
        after = Image.open(root / label / "after.bmp").convert("1")
        if ImageChops.difference(before, after).getbbox():
            raise RuntimeError(f"{label}: upgraded page differs")
        log = (root / label / "simulator.log").read_text()
        if log.index("Progress saved:") > log.index("Cache not found, building"):
            raise RuntimeError(f"{label}: old position was not saved before rebuilding")

    # A thick status bar needs its own space in addition to the chosen margin.
    # Compare section viewports so the check does not depend on glyph pixels.
    heights = []
    for label, bar in (("margin-no-bar", 2), ("margin-thick-bar", 1)):
        sd = root / label / "sd"
        (sd / ".crosspoint").mkdir(parents=True)
        (sd / ".crosspoint/settings.json").write_text(json.dumps({
            "screenMargin": 40, "statusBarProgressBar": bar, "statusBarProgressBarThickness": 2}))
        run_scenario(root, label, enter + ["0:WAIT:SCREEN:.*Short Chapter", "1000:QUIT"], [], [])
        cache, = (sd / ".crosspoint").glob("epub_*")
        header = published_section(cache, 0).read_bytes()[:44]
        heights.append(struct.unpack_from("<H", header, 14)[0])
    if heights[0] - heights[1] < 6:
        raise RuntimeError(f"thick progress bar did not reserve space below the margin: {heights}")


if __name__ == "__main__":
    main()
