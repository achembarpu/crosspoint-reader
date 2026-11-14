#!/usr/bin/env python3
"""Check staged monochrome cover generation for text-book companions."""

import json
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

from PIL import Image

from smoke import PROGRAM, ROOT


def run_case(root: Path, name: str, extension: str, fail_cache: str | None = None,
             source_unreadable: bool = False, truncated_bmp: bool = False) -> Path:
    output = root / name
    sd = output / 'sd'
    books = sd / 'books'
    config = sd / '.crosspoint'
    books.mkdir(parents=True)
    config.mkdir()
    (books / 'sample.txt').write_text('A short synthetic book.\n')
    image = Image.linear_gradient('L').resize((120, 200)).convert('RGB')
    cover = books / ('sample.' + extension)
    image.save(cover)
    if truncated_bmp:
        cover.write_bytes(cover.read_bytes()[:64])
    if source_unreadable:
        cover.chmod(0)
        assert not os.access(cover, os.R_OK), 'cannot simulate an unreadable cover'
    (config / 'settings.json').write_text(json.dumps({'uiTheme': 4, 'homeCoverGrayscale': 0}))
    (config / 'recent.json').write_text(json.dumps({'books': [{'path': '/books/sample.txt',
        'title': 'Synthetic cover', 'author': 'Test', 'coverBmpPath': ''}]}))
    if fail_cache:
        cache = config / fail_cache
        cache.mkdir()
        (cache / 'thumb_218.bmp.tmp').mkdir()
    env = {key: value for key, value in os.environ.items() if not key.startswith('CROSSPOINT_SIM_')}
    env.update(SDL_VIDEODRIVER='dummy', CROSSPOINT_SIM_SD=str(sd), CROSSPOINT_SIM_SCREEN_TEXT='1',
               CROSSPOINT_SIM_WAIT_TIMEOUT_MS='15000',
               CROSSPOINT_SIM_INPUT_SCRIPT='0:WAIT:Entering activity: Home;0:WAIT:SCREEN:.*Synthetic cover;500:QUIT')
    result = subprocess.run([str(PROGRAM)], cwd=ROOT, env=env, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=60, check=False)
    (output / 'simulator.log').write_text(result.stdout)
    assert result.returncode == 0, result.stdout
    return config


def main() -> None:
    root = Path(tempfile.mkdtemp(prefix='companion-cover-', dir='/private/tmp'))
    try:
        for extension in ('bmp', 'jpg', 'png'):
            config = run_case(root, extension, extension)
            cache, = config.glob('epub_*')
            mono, = cache.glob('thumb_[0-9]*.bmp')
            assert not list(cache.glob('thumb_gray_*.bmp'))
            if extension == 'bmp':
                assert mono.read_bytes() == (root / extension / 'sd/books/sample.bmp').read_bytes()
            with Image.open(mono) as image:
                image.load()
            assert mono.name == 'thumb_218.bmp', mono
            failed_config = run_case(root, extension + '-failed', extension, cache.name)
            failed_cache = failed_config / cache.name
            assert not list(failed_cache.glob('thumb_[0-9]*.bmp')), 'partial thumbnail was published'
            assert not list(failed_cache.glob('thumb_gray_*.bmp'))
            unreadable_config = run_case(root, extension + '-unreadable', extension, source_unreadable=True)
            unreadable_cache, = unreadable_config.glob('epub_*')
            assert not list(unreadable_cache.glob('thumb_[0-9]*.bmp')), 'unreadable source published a thumbnail'
            if extension == 'bmp':
                truncated = run_case(root, 'truncated-bmp', extension, truncated_bmp=True)
                truncated_cache, = truncated.glob('epub_*')
                assert not list(truncated_cache.glob('thumb_[0-9]*.bmp')), 'truncated BMP was published'
            print('PASS', extension)
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == '__main__':
    main()
