#!/usr/bin/env python3
"""Check one-pass JPEG and GIF covers against independent conversions."""

import io
import json
import shutil
import tempfile
import zipfile
from pathlib import Path

from PIL import Image

from smoke import ARTIFACTS, run_scenario
from test_guide_cover import make_book


def make_fixture(root: Path, kind: str) -> Path:
    original = root / f'{kind}-original.epub'
    fixture = root / f'{kind}.epub'
    extension = 'JPG' if kind == 'jpeg' else 'GIF'
    mime = 'image/jpeg' if kind == 'jpeg' else 'image/gif'
    make_book(original, '<html xmlns="http://www.w3.org/1999/xhtml"><body>'
              f'<img src="../images/preferred%20art.{extension}"/></body></html>')
    size = (801, 1201) if kind == 'jpeg' else (360, 600)
    image = Image.linear_gradient('L').resize(size).convert('RGB')
    encoded = io.BytesIO()
    image.save(encoded, format='JPEG' if kind == 'jpeg' else 'GIF', interlace=False)
    with zipfile.ZipFile(original) as source, zipfile.ZipFile(fixture, 'w') as output:
        for item in source.infolist():
            data = source.read(item.filename)
            if item.filename == 'OPS/package.opf':
                data = data.replace(b'images/preferred%20art.JPG', f'images/preferred%20art.{extension}'.encode())
                data = data.replace(b'image/jpeg', mime.encode())
            if item.filename == 'OPS/images/preferred art.JPG':
                output.writestr(f'OPS/images/preferred art.{extension}', encoded.getvalue())
            else:
                output.writestr(item, data)
    return fixture


def setup(root: Path, name: str, gray: bool) -> Path:
    config = root / name / 'sd/.crosspoint'
    config.mkdir(parents=True)
    (config / ".image-cache-v3").write_text("crosspoint-image-cache-v3")
    (config / 'settings.json').write_text(json.dumps({'uiTheme': 4, 'homeCoverGrayscale': int(gray)}))
    (config / 'recent.json').write_text(json.dumps({'books': [{'path': '/books/sample.epub',
        'title': 'Synthetic cover', 'author': 'Test', 'coverBmpPath': ''}]}))
    return config


def run(root: Path, name: str, fixture: Path, gray: bool) -> None:
    steps = ['0:WAIT:Entering activity: Home']
    steps.append('0:WAIT:Grayscale cover grid:' if gray else '0:WAIT:SCREEN:.*Synthetic cover')
    steps.append('500:QUIT')
    run_scenario(root, name, steps, [], [], fixture)


def main() -> None:
    ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix='cover-dual-', dir=ARTIFACTS))
    for kind in ('jpeg', 'gif'):
        fixture = make_fixture(root, kind)
        mono_config = setup(root, kind + '-mono', False)
        run(root, kind + '-mono', fixture, False)
        mono_cache, = mono_config.glob('epub_*')
        mono, = mono_cache.glob('thumb_[0-9]*.bmp')

        corrupt = root / (kind + '-corrupt.epub')
        with zipfile.ZipFile(fixture) as source, zipfile.ZipFile(corrupt, 'w') as output:
            for item in source.infolist():
                data = source.read(item.filename)
                if item.filename.startswith('OPS/images/preferred art.'):
                    data = b'not a valid image'
                output.writestr(item, data)
        corrupt_config = setup(root, kind + '-corrupt', True)
        run(root, kind + '-corrupt', corrupt, False)
        log = (root / (kind + '-corrupt') / 'simulator.log').read_text()
        assert log.count(f'Converting {kind.upper() if kind == "gif" else "JPEG"} to ') == 1
        corrupt_cache, = corrupt_config.glob('epub_*')
        assert not list(corrupt_cache.glob('thumb_[0-9]*.bmp'))

        failed_config = setup(root, kind + '-mono-only-fails', False)
        failed_cache = failed_config / mono_cache.name
        failed_cache.mkdir()
        (failed_cache / (mono.name + '.tmp')).mkdir()
        run_scenario(root, kind + '-mono-only-fails', ['0:WAIT:Entering activity: Home',
                     '0:WAIT:SCREEN:.*Synthetic cover', '500:QUIT'], [], [], fixture)
        assert not list(failed_cache.glob('thumb_[0-9]*.bmp')), 'failed mono-only output was published'
        assert not list(failed_cache.glob('thumb_gray_*.bmp')), 'mono-only path created a gray cover'

        gray_config = setup(root, kind + '-gray', True)
        gray_cache = gray_config / mono_cache.name
        gray_cache.mkdir()
        shutil.copyfile(mono, gray_cache / mono.name)
        run(root, kind + '-gray', fixture, True)
        gray, = gray_cache.glob('thumb_gray_*.bmp')

        dual_config = setup(root, kind + '-dual', True)
        run(root, kind + '-dual', fixture, True)
        dual_cache, = dual_config.glob('epub_*')
        dual_mono, = dual_cache.glob('thumb_[0-9]*.bmp')
        dual_gray, = dual_cache.glob('thumb_gray_*.bmp')
        assert dual_mono.read_bytes() == mono.read_bytes(), 'mono output changed'
        assert dual_gray.read_bytes() == gray.read_bytes(), 'gray output changed'
        log = (root / (kind + '-dual') / 'simulator.log').read_text()
        assert log.count(f'Converting {kind.upper() if kind == "gif" else "JPEG"} to ') == 1

        failed_config = setup(root, kind + '-gray-fails', True)
        failed_cache = failed_config / mono_cache.name
        failed_cache.mkdir()
        (failed_cache / ('thumb_gray_' + mono.name.removeprefix('thumb_') + '.tmp')).mkdir()
        run(root, kind + '-gray-fails', fixture, False)
        fallback, = failed_cache.glob('thumb_[0-9]*.bmp')
        assert fallback.read_bytes() == mono.read_bytes(), 'gray failure damaged the mono output'
        assert not list(failed_cache.glob('thumb_gray_*.bmp'))
        log = (root / (kind + '-gray-fails') / 'simulator.log').read_text()
        assert log.count(f'Converting {kind.upper() if kind == "gif" else "JPEG"} to ') == 1

        failed_config = setup(root, kind + '-mono-fails', True)
        failed_cache = failed_config / mono_cache.name
        failed_cache.mkdir()
        (failed_cache / (mono.name + '.tmp')).mkdir()
        run(root, kind + '-mono-fails', fixture, False)
        assert not list(failed_cache.glob('thumb_[0-9]*.bmp')), 'failed mono output was published'
        surviving_gray, = failed_cache.glob('thumb_gray_*.bmp')
        assert surviving_gray.read_bytes() == gray.read_bytes(), 'mono failure damaged the gray output'
        log = (root / (kind + '-mono-fails') / 'simulator.log').read_text()
        assert log.count(f'Converting {kind.upper() if kind == "gif" else "JPEG"} to ') == 1


if __name__ == '__main__':
    main()
