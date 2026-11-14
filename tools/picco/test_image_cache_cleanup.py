#!/usr/bin/env python3
"""Check one-time image-cache cleanup preserves non-cache user data."""

import os
import shutil
import subprocess
import tempfile
from pathlib import Path

from smoke import PROGRAM, ROOT

MARKER = '.image-cache-v3'
CONTENT = b'crosspoint-image-cache-v3'


def run_boot(sd: Path) -> str:
    env = {key: value for key, value in os.environ.items() if not key.startswith('CROSSPOINT_SIM_')}
    env.update(SDL_VIDEODRIVER='dummy', CROSSPOINT_SIM_SD=str(sd), CROSSPOINT_SIM_SCREEN_TEXT='1',
               CROSSPOINT_SIM_WAIT_TIMEOUT_MS='15000',
               CROSSPOINT_SIM_INPUT_SCRIPT='0:WAIT:Entering activity: Home;500:QUIT')
    result = subprocess.run([str(PROGRAM)], cwd=ROOT, env=env, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=60, check=False)
    assert result.returncode == 0, result.stdout
    return result.stdout


def seed(sd: Path) -> None:
    root = sd / '.crosspoint'
    root.mkdir(parents=True)
    for name in ('epub_123', 'txt_456', 'xtc_789'):
        cache = root / name
        (cache / 'sections').mkdir(parents=True)
        for child in ('cover.bmp', 'cover_original_v2.bmp', 'thumb_120.bmp', 'thumb_gray_120.bmp',
                      'img_0_0.pxc', 'img_0_x12_0_v2.pxc', 'img_0_x12_0_v2.pxc.tmp',
                      'img_0_0.jpg', 'img_0_0.jpg.tmp'):
            (cache / child).write_bytes(b'old generated cache')
        for child in ('book.bin', 'progress.bin', 'progress.bin.tmp', 'unknown.user', 'sections/0.bin'):
            (cache / child).write_bytes(b'preserve this')
    unknown = root / 'epub_notes'
    unknown.mkdir()
    (unknown / 'cover.bmp').write_bytes(b'user file')
    (root / 'sleep_123.bmp').write_bytes(b'old generated sleep cache')
    (root / 'sleep_123.bmp.tmp').write_bytes(b'old generated sleep temporary')
    (root / 'sleep_notes.bmp').write_bytes(b'user file')
    (root / 'sleep_image_123_0.pxc').write_bytes(b'old scratch')
    (root / 'sleep_image_123_0.pxc.tmp').write_bytes(b'old scratch')
    (root / 'sleep_image_notes.pxc').write_bytes(b'user file')
    (sd / 'sleep.bmp').write_bytes(b'user sleep image')
    (sd / 'sleep.bmp.tmp').write_bytes(b'user recovery image')
    fonts = sd / '.fonts'
    fonts.mkdir()
    (fonts / 'user-font.ttf').write_bytes(b'user font')


def verify_clean(sd: Path) -> None:
    root = sd / '.crosspoint'
    assert (root / MARKER).read_bytes() == CONTENT
    for name in ('epub_123', 'txt_456', 'xtc_789'):
        cache = root / name
        for child in ('cover.bmp', 'cover_original_v2.bmp', 'thumb_120.bmp', 'thumb_gray_120.bmp',
                      'img_0_0.pxc', 'img_0_x12_0_v2.pxc', 'img_0_x12_0_v2.pxc.tmp',
                      'img_0_0.jpg', 'img_0_0.jpg.tmp'):
            assert not (cache / child).exists(), (name, child)
        for child in ('book.bin', 'progress.bin', 'progress.bin.tmp', 'unknown.user', 'sections/0.bin'):
            assert (cache / child).read_bytes() == b'preserve this', (name, child)
    assert not (root / 'sleep_123.bmp').exists()
    assert not (root / 'sleep_123.bmp.tmp').exists()
    assert (root / 'sleep_notes.bmp').read_bytes() == b'user file'
    assert not (root / 'sleep_image_123_0.pxc').exists()
    assert not (root / 'sleep_image_123_0.pxc.tmp').exists()
    assert (root / 'sleep_image_notes.pxc').read_bytes() == b'user file'
    assert (root / 'epub_notes/cover.bmp').read_bytes() == b'user file'
    assert (sd / 'sleep.bmp').read_bytes() == b'user sleep image'
    assert (sd / 'sleep.bmp.tmp').read_bytes() == b'user recovery image'
    assert (sd / '.fonts/user-font.ttf').read_bytes() == b'user font'


def main() -> None:
    root = Path(tempfile.mkdtemp(prefix='image-cache-cleanup-', dir='/private/tmp'))
    try:
        sd = root / 'sd'
        seed(sd)
        (sd / '.crosspoint' / (MARKER + '.tmp')).write_bytes(b'interrupted marker')
        run_boot(sd)
        verify_clean(sd)
        assert not (sd / '.crosspoint' / (MARKER + '.tmp')).exists()
        cache = sd / '.crosspoint/epub_123'
        (cache / 'thumb_120.bmp').write_bytes(b'current image')
        (cache / 'img_0_x12_0_v2.pxc').write_bytes(b'current pixels')
        run_boot(sd)
        assert (cache / 'thumb_120.bmp').read_bytes() == b'current image'
        assert (cache / 'img_0_x12_0_v2.pxc').read_bytes() == b'current pixels'
        foreign = root / 'foreign'
        seed(foreign)
        (foreign / '.crosspoint' / MARKER).write_bytes(b'user file')
        log = run_boot(foreign)
        assert (foreign / '.crosspoint' / MARKER).read_bytes() == b'user file'
        assert (foreign / '.crosspoint/epub_123/cover.bmp').exists()
        assert 'Could not complete image cache cleanup' in log
        print('PASS image-cache cleanup, current marker and foreign marker')
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == '__main__':
    main()
