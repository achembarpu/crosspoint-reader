#!/usr/bin/env python3
"""Exercise checked full-size book covers on the Picco simulator."""

import json
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

from PIL import Image

from smoke import PROGRAM, ROOT
from test_cover_dual import make_fixture
from test_cover_png_dual import fixture_for


def run_case(root: Path, name: str, kind: str, blocked: tuple[str, str] | None = None,
             truncated_bmp: bool = False) -> Path:
    output = root / name
    sd = output / 'sd'
    books = sd / 'books'
    config = sd / '.crosspoint'
    books.mkdir(parents=True)
    config.mkdir()
    if kind.startswith('text-'):
        extension = kind.removeprefix('text-')
        (books / 'sample.txt').write_text('A short synthetic book.\n')
        cover = books / ('sample.' + extension)
        Image.linear_gradient('L').resize((180, 300)).convert('RGB').save(cover)
        if truncated_bmp:
            cover.write_bytes(cover.read_bytes()[:64])
    else:
        fixture = fixture_for(root, name + '-png', (360, 600)) if kind == 'png' else make_fixture(root, kind)
        shutil.copyfile(fixture, books / 'sample.epub')
    (config / 'settings.json').write_text(json.dumps({'sleepScreen': 3, 'sleepScreenCoverMode': 0,
                                                       'sleepScreenCoverFilter': 0}))
    if blocked:
        cache = config / blocked[0]
        cache.mkdir()
        (cache / blocked[1]).mkdir()
    env = {key: value for key, value in os.environ.items() if not key.startswith('CROSSPOINT_SIM_')}
    env.update(SDL_VIDEODRIVER='dummy', CROSSPOINT_SIM_SD=str(sd), CROSSPOINT_SIM_SCREEN_TEXT='1',
               CROSSPOINT_SIM_WAIT_TIMEOUT_MS='15000', CROSSPOINT_SIM_INPUT_SCRIPT=';'.join([
                   '0:WAIT:Entering activity: Home', '200:TAP:180,345', '0:WAIT:SCREEN:.*SD card.*books',
                   '200:TAP:150,140', '0:WAIT:SCREEN:.*sample',
                   '200:TAP:150,205' if kind.startswith('text-') else '200:TAP:150,140',
                   '0:WAIT:SCREEN:.*1/1', '2500:SLEEP',
                   '0:WAIT:Rendering sleep cover|Failed to generate cover bmp', '500:QUIT']))
    result = subprocess.run([str(PROGRAM)], cwd=ROOT, env=env, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=60, check=False)
    (output / 'simulator.log').write_text(result.stdout)
    assert result.returncode == 0, result.stdout
    return config


def main() -> None:
    root = Path(tempfile.mkdtemp(prefix='sleep-cover-', dir='/private/tmp'))
    try:
        for kind in ('jpeg', 'png', 'gif', 'text-bmp', 'text-jpg', 'text-png'):
            config = run_case(root, kind, kind)
            cache, = config.glob('epub_*')
            cover, = cache.glob('cover_*.bmp')
            assert cover.stat().st_size > 62
            blocked = run_case(root, kind + '-blocked', kind, (cache.name, cover.name + '.tmp'))
            assert not list((blocked / cache.name).glob('cover_*.bmp')), 'partial cover was published'
            if kind == 'text-bmp':
                truncated = run_case(root, 'truncated-bmp', kind, truncated_bmp=True)
                truncated_cache, = truncated.glob('epub_*')
                assert not list(truncated_cache.glob('cover_*.bmp')), 'truncated BMP was published'
            print('PASS', kind)
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == '__main__':
    main()
