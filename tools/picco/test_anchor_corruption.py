#!/usr/bin/env python3
"""Check that a corrupt anchor cannot replace saved reading progress."""

import struct
import tempfile
from pathlib import Path

from section_fixture import published_section

from progress_fixture import read_saved_progress, seed_legacy_progress

from smoke import ARTIFACTS, run_scenario
from test_anchor_rebuild import make_book


def main() -> None:
    ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix='anchor-corruption-', dir=ARTIFACTS))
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
    run_scenario(root, 'case', jump, [], [], fixture)

    section = published_section(cache, 1)
    data = bytearray(section.read_bytes())
    anchor_offset = struct.unpack_from('<I', data, 28)[0]
    struct.pack_into('<I', data, anchor_offset + 2, 0xffffffff)
    section.write_bytes(data)
    seed_legacy_progress(progress, start_progress)

    fail = enter + ['200:TAP:140,100', r'0:WAIT:SCREEN:.*Page.*load.*error', '400:QUIT']
    run_scenario(root, 'case', fail, [r'SCREEN:.*Page.*load.*error'], [], fixture)
    if read_saved_progress(progress) != start_progress:
        raise RuntimeError('Corrupt anchor changed saved progress')
    print('PASS corrupt anchor preserves saved progress')


if __name__ == '__main__':
    main()
