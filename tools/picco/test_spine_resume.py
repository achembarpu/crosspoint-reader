#!/usr/bin/env python3
"""Verify first-open and saved-position behavior for an EPUB text reference."""

import shutil
import struct
import tempfile
import zipfile
from pathlib import Path

from section_fixture import published_section

from progress_fixture import seed_legacy_progress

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
    # Recreate a version 19 CSS cache and keep its existing section and legacy
    # position: the automatic format upgrade must not force repagination.
    css_cache = cache_dirs[0] / "css_rules.cache"
    compact = css_cache.read_bytes()
    rule_count, style_count = struct.unpack_from("<HH", compact, 2)
    style_size = 88
    styles = [compact[6 + i * style_size:6 + (i + 1) * style_size] for i in range(style_count)]
    pos = 6 + style_count * style_size
    legacy = bytearray(bytes((19, compact[1])) + struct.pack("<H", rule_count))
    for _ in range(rule_count):
        length, style_index = struct.unpack_from("<HH", compact, pos)
        pos += 4
        legacy.extend(struct.pack("<H", length) + compact[pos:pos + length] + styles[style_index])
        pos += length
    css_cache.write_bytes(legacy)
    section = published_section(cache_dirs[0], 1)
    section_before = section.read_bytes()
    seed_legacy_progress(progress, b"\1\0\0\0")
    check("css-cache-upgrade", [r"Loaded cache: 1, 0", r"SCREEN:.*BODY.*TOKEN"])
    if css_cache.read_bytes()[0] != 20 or section.read_bytes() != section_before:
        raise RuntimeError("CSS upgrade failed or replaced an unchanged section")
    seed_legacy_progress(progress, b"\0\0\0")
    error_steps = steps[:-2] + ["0:WAIT:SCREEN:.*Saved progress needs.*attention", "400:QUIT"]
    run_scenario(root, name, error_steps, [r"Could not safely read progress"], [], fixture)
    if progress.read_bytes() != b"\0\0\0":
        raise RuntimeError("invalid progress was overwritten")


if __name__ == "__main__":
    main()
