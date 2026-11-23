#!/usr/bin/env python3
"""Check that a rebuilt chapter resolves links in the current layout."""
import struct
import tempfile
import zipfile
from pathlib import Path

from section_fixture import published_section

from progress_fixture import read_saved_progress, seed_legacy_progress

from smoke import ARTIFACTS, run_scenario


def make_book(path: Path) -> None:
    container = '''<?xml version="1.0"?>
<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
  <rootfiles><rootfile full-path="OPS/package.opf" media-type="application/oebps-package+xml"/></rootfiles>
</container>'''
    package = '''<?xml version="1.0"?>
<package version="2.0" unique-identifier="id" xmlns="http://www.idpf.org/2007/opf">
  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
    <dc:title>Anchor Sample</dc:title><dc:identifier id="id">anchor-sample</dc:identifier><dc:language>en</dc:language>
  </metadata>
  <manifest>
    <item id="start" href="start.xhtml" media-type="application/xhtml+xml"/>
    <item id="chapter" href="chapter.xhtml" media-type="application/xhtml+xml"/>
  </manifest>
  <spine><itemref idref="start"/><itemref idref="chapter"/></spine>
</package>'''
    start = '''<html xmlns="http://www.w3.org/1999/xhtml"><body><h1>Start</h1>
<p><a href="chapter.xhtml#late">Jump to far target</a></p></body></html>'''
    chapter = '<html xmlns="http://www.w3.org/1999/xhtml"><body>'
    chapter += ''.join(
        f'<p>Paragraph {i} has several ordinary words that produce many pages before reaching a far anchor target.</p>'
        for i in range(1600)
    )
    chapter += '<p id="late">FAR ANCHOR TARGET</p></body></html>'
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED) as book:
        book.writestr('mimetype', 'application/epub+zip', compress_type=zipfile.ZIP_STORED)
        book.writestr('META-INF/container.xml', container)
        book.writestr('OPS/package.opf', package)
        book.writestr('OPS/start.xhtml', start)
        book.writestr('OPS/chapter.xhtml', chapter)


def main() -> None:
    ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix='anchor-rebuild-', dir=ARTIFACTS))
    fixture = root / 'sample.epub'
    make_book(fixture)
    enter = ['0:WAIT:Entering activity: Home', '200:TAP:180,345', '0:WAIT:SCREEN:.*SD card.*books',
             '200:TAP:150,140', '0:WAIT:SCREEN:.*sample', '200:TAP:150,140',
             '0:WAIT:SCREEN:.*Jump.*target']
    jump = enter + ['200:TAP:140,100', r'0:WAIT:SCREEN:.*FAR.*ANCHOR.*TARGET', '400:QUIT']
    run_scenario(root, 'case', enter + ['400:QUIT'], [], [], fixture)
    cache, = (root / 'case/sd/.crosspoint').glob('epub_*')
    progress = cache / 'progress.bin'
    start_progress = read_saved_progress(progress)
    run_scenario(root, 'case', jump, [r'SCREEN:.*FAR.*ANCHOR.*TARGET'], [], fixture)
    expected_progress = read_saved_progress(progress)

    section = published_section(cache, 1)
    data = bytearray(section.read_bytes())
    # Section header offset for the anchor map (see docs/file-formats.md).
    anchor_offset = struct.unpack_from('<I', data, 28)[0]
    anchor_count = struct.unpack_from('<H', data, anchor_offset)[0]
    anchor_length = struct.unpack_from('<I', data, anchor_offset + 2)[0]
    anchor_start = anchor_offset + 6
    if anchor_count != 1 or data[anchor_start:anchor_start + anchor_length] != b'late':
        raise RuntimeError('Unexpected synthetic anchor map')
    # Mark the layout stale and put the old anchor on a different page.
    data[1] ^= 1
    struct.pack_into('<H', data, anchor_start + anchor_length, 0)
    section.write_bytes(data)
    seed_legacy_progress(progress, start_progress)

    run_scenario(root, 'case', jump, [r'SCREEN:.*FAR.*ANCHOR.*TARGET'], [], fixture)
    if read_saved_progress(progress) != expected_progress:
        raise RuntimeError('Anchor rebuild saved a different position')
    print('PASS stale anchor uses the rebuilt layout')


if __name__ == '__main__':
    main()
