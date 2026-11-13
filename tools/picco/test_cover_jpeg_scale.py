#!/usr/bin/env python3
"""Exercise native JPEG cover scaling at different sizes and sampling modes."""

import io
import json
import struct
import tempfile
import zipfile
from pathlib import Path

from PIL import Image

from smoke import ARTIFACTS, run_scenario
from test_guide_cover import make_book


def make_fixture(root: Path, name: str, size: tuple[int, int], sampling: int, progressive: bool) -> Path:
    original = root / (name + '-original.epub')
    result = root / (name + '.epub')
    make_book(original, '<html xmlns="http://www.w3.org/1999/xhtml"><body>'
              '<img src="../images/preferred%20art.JPG"/></body></html>')
    image = Image.linear_gradient('L').resize(size).convert('RGB')
    encoded = io.BytesIO()
    image.save(encoded, format='JPEG', subsampling=sampling, progressive=progressive)
    with zipfile.ZipFile(original) as source, zipfile.ZipFile(result, 'w') as output:
        for item in source.infolist():
            data = encoded.getvalue() if item.filename == 'OPS/images/preferred art.JPG' else source.read(item.filename)
            output.writestr(item, data)
    return result


def main() -> None:
    ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix='jpeg-cover-scale-', dir=ARTIFACTS))
    cases = [('small-444', (301, 401), 0, False, 1), ('medium-422', (801, 1201), 1, False, 2),
             ('large-420', (1601, 2401), 2, False, 4), ('progressive', (1601, 2401), 2, True, 8)]
    for name, size, sampling, progressive, scale in cases:
        fixture = make_fixture(root, name, size, sampling, progressive)
        config = root / name / 'sd/.crosspoint'
        config.mkdir(parents=True)
        (config / 'settings.json').write_text(json.dumps({'uiTheme': 4, 'homeCoverGrayscale': 1}))
        (config / 'recent.json').write_text(json.dumps({'books': [{'path': '/books/sample.epub',
            'title': 'Gradient', 'author': 'Test', 'coverBmpPath': ''}]}))
        run_scenario(root, name, ['0:WAIT:Entering activity: Home', '0:WAIT:Grayscale cover grid:', '400:QUIT'],
                     [rf'Scaling source .*decode 1/{scale}:'], [], fixture)
        log = (root / name / 'simulator.log').read_text()
        assert 'JPEG decode failed' not in log and 'Unexpected JPEG block' not in log
        cache, = config.glob('epub_*')
        mono, = cache.glob('thumb_[0-9]*.bmp')
        gray, = cache.glob('thumb_gray_*.bmp')
        with Image.open(mono) as image:
            assert image.width > 0 and image.height > 0 and len(image.convert('L').getcolors()) == 2
        data = gray.read_bytes()
        assert struct.unpack_from('<H', data, 28)[0] == 2
        offset = struct.unpack_from('<I', data, 10)[0]
        assert len({(byte >> shift) & 3 for byte in data[offset:] for shift in (0, 2, 4, 6)}) >= 3


if __name__ == '__main__':
    main()
