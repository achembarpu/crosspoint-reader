#!/usr/bin/env python3
"""Compare shared PNG thumbnail generation with both existing conversions."""

import io
import json
import shutil
import tempfile
import zipfile
from pathlib import Path

from PIL import Image, ImageDraw

from smoke import ARTIFACTS, run_scenario
from test_guide_cover import make_book


def fixture_for(root: Path, name: str, size: tuple[int, int]) -> Path:
    original = root / (name + '-original.epub')
    fixture = root / (name + '.epub')
    make_book(original, '<html xmlns="http://www.w3.org/1999/xhtml"><body>'
              '<img src="../images/preferred%20art.png"/></body></html>')
    vertical = Image.linear_gradient('L').resize(size)
    horizontal = Image.linear_gradient('L').transpose(Image.Transpose.ROTATE_90).resize(size)
    image = Image.blend(vertical, horizontal, 0.5).convert('RGBA')
    alpha = Image.new('L', size, 255)
    ImageDraw.Draw(alpha).rectangle((0, 0, size[0] // 4, size[1] // 4), fill=64)
    image.putalpha(alpha)
    encoded = io.BytesIO()
    image.save(encoded, format='PNG')
    with zipfile.ZipFile(original) as source, zipfile.ZipFile(fixture, 'w') as output:
        for item in source.infolist():
            data = source.read(item.filename)
            if item.filename == 'OPS/package.opf':
                data = data.replace(b'images/preferred%20art.JPG', b'images/preferred%20art.png')
                data = data.replace(b'image/jpeg', b'image/png')
            if item.filename == 'OPS/images/preferred art.JPG':
                output.writestr('OPS/images/preferred art.png', encoded.getvalue())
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
    if gray:
        steps.append('0:WAIT:Grayscale cover grid:')
    else:
        steps.append('0:WAIT:Successfully converted PNG to BMP')
    steps.append('400:QUIT')
    run_scenario(root, name, steps, [], [], fixture)


def main() -> None:
    ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix='png-cover-dual-', dir=ARTIFACTS))
    for case, size in [('same-size', (130, 218)), ('scaled', (683, 1025))]:
        fixture = fixture_for(root, case, size)
        mono_config = setup(root, case + '-mono', False)
        run(root, case + '-mono', fixture, False)
        mono_cache, = mono_config.glob('epub_*')
        mono, = mono_cache.glob('thumb_[0-9]*.bmp')

        failed_config = setup(root, case + '-mono-only-fails', False)
        failed_cache = failed_config / mono_cache.name
        failed_cache.mkdir()
        (failed_cache / (mono.name + '.tmp')).mkdir()
        run_scenario(root, case + '-mono-only-fails', ['0:WAIT:Entering activity: Home',
                     '0:WAIT:SCREEN:.*Synthetic cover', '500:QUIT'], [], [], fixture)
        assert not list(failed_cache.glob('thumb_[0-9]*.bmp')), 'failed mono-only output was published'
        assert not list(failed_cache.glob('thumb_gray_*.bmp')), 'mono-only path created a gray cover'

        gray_config = setup(root, case + '-gray', True)
        gray_cache = gray_config / mono_cache.name
        gray_cache.mkdir()
        shutil.copyfile(mono, gray_cache / mono.name)
        run(root, case + '-gray', fixture, True)
        gray, = gray_cache.glob('thumb_gray_*.bmp')

        dual_config = setup(root, case + '-dual', True)
        run(root, case + '-dual', fixture, True)
        dual_cache, = dual_config.glob('epub_*')
        dual_mono, = dual_cache.glob('thumb_[0-9]*.bmp')
        dual_gray, = dual_cache.glob('thumb_gray_*.bmp')
        assert dual_mono.read_bytes() == mono.read_bytes(), 'mono output changed'
        assert dual_gray.read_bytes() == gray.read_bytes(), 'gray output changed'
        log = (root / (case + '-dual') / 'simulator.log').read_text()
        assert log.count('Converting PNG to ') == 1, 'source PNG decoded more than once'

        failed_config = setup(root, case + '-gray-fails', True)
        failed_cache = failed_config / mono_cache.name
        failed_cache.mkdir()
        (failed_cache / ('thumb_gray_' + mono.name.removeprefix('thumb_') + '.tmp')).mkdir()
        run(root, case + '-gray-fails', fixture, False)
        fallback, = failed_cache.glob('thumb_[0-9]*.bmp')
        assert fallback.read_bytes() == mono.read_bytes(), 'gray failure damaged the mono output'
        assert not list(failed_cache.glob('thumb_gray_*.bmp'))
        log = (root / (case + '-gray-fails') / 'simulator.log').read_text()
        assert log.count('Converting PNG to ') == 1, 'gray failure triggered another PNG decode'

        failed_config = setup(root, case + '-mono-fails', True)
        failed_cache = failed_config / mono_cache.name
        failed_cache.mkdir()
        (failed_cache / (mono.name + '.tmp')).mkdir()
        run_scenario(root, case + '-mono-fails', ['0:WAIT:Entering activity: Home',
                     '0:WAIT:SCREEN:.*Synthetic cover', '500:QUIT'], [], [], fixture)
        assert not list(failed_cache.glob('thumb_[0-9]*.bmp')), 'failed mono output was published'
        surviving_gray, = failed_cache.glob('thumb_gray_*.bmp')
        assert surviving_gray.read_bytes() == gray.read_bytes(), 'mono failure damaged the gray output'
        log = (root / (case + '-mono-fails') / 'simulator.log').read_text()
        assert log.count('Converting PNG to ') == 1


if __name__ == '__main__':
    main()
