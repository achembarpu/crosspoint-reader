#!/usr/bin/env python3
"""Exercise checked XTC cover and thumbnail publication."""

import json
import os
import shutil
import struct
import subprocess
import tempfile
from pathlib import Path


from smoke import PROGRAM, ROOT


def make_book(path: Path, width: int, height: int, gray: bool) -> None:
    size = width * ((height + 7) // 8) * 2 if gray else ((width + 7) // 8) * height
    bitmap = bytes([0xAA]) * size
    page = struct.pack('<IHHBBIQ', 0x00485458 if gray else 0x00475458, width, height, 0, 0, size, 0) + bitmap
    header = struct.pack('<IBBHBBBBIQQQQII', 0x48435458 if gray else 0x00435458, 1, 0, 1,
                         0, 0, 0, 0, 0, 0, 56, 72, 0, 0, 0)
    path.write_bytes(header + struct.pack('<QIHH', 72, len(page), width, height) + page)


def run_case(root: Path, name: str, width: int, height: int, gray: bool,
             blocked: tuple[str, str] | None = None) -> Path:
    output = root / name
    sd = output / 'sd'
    books = sd / 'books'
    config = sd / '.crosspoint'
    books.mkdir(parents=True)
    config.mkdir()
    make_book(books / 'sample.xtc', width, height, gray)
    (config / 'settings.json').write_text(json.dumps({'uiTheme': 4, 'homeCoverGrayscale': 0}))
    (config / 'recent.json').write_text(json.dumps({'books': [{'path': '/books/sample.xtc',
        'title': 'Synthetic cover', 'author': 'Test', 'coverBmpPath': ''}]}))
    if blocked:
        cache = config / blocked[0]
        cache.mkdir()
        (cache / blocked[1]).mkdir()
    env = {key: value for key, value in os.environ.items() if not key.startswith('CROSSPOINT_SIM_')}
    env.update(SDL_VIDEODRIVER='dummy', CROSSPOINT_SIM_SD=str(sd), CROSSPOINT_SIM_SCREEN_TEXT='1',
               CROSSPOINT_SIM_WAIT_TIMEOUT_MS='15000',
               CROSSPOINT_SIM_INPUT_SCRIPT='0:WAIT:Entering activity: Home;0:WAIT:SCREEN:.*Synthetic cover;600:QUIT')
    result = subprocess.run([str(PROGRAM)], cwd=ROOT, env=env, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=60, check=False)
    (output / 'simulator.log').write_text(result.stdout)
    assert result.returncode == 0, result.stdout
    return config


def main() -> None:
    root = Path(tempfile.mkdtemp(prefix='xtc-cover-', dir='/private/tmp'))
    try:
        for name, width, height, gray in [('small-mono', 16, 16, False), ('small-gray', 16, 16, True),
                                          ('scaled-mono', 320, 500, False), ('scaled-gray', 320, 500, True)]:
            config = run_case(root, name, width, height, gray)
            cache, = config.glob('xtc_*')
            thumbnail, = cache.glob('thumb_[0-9]*.bmp')
            data = thumbnail.read_bytes()
            assert data[:2] == b'BM'
            offset = struct.unpack_from('<I', data, 10)[0]
            out_width, out_height = struct.unpack_from('<ii', data, 18)
            depth = struct.unpack_from('<H', data, 28)[0]
            assert out_width > 0 and out_height != 0 and depth in (1, 2)
            assert len(data) == offset + ((out_width * depth + 31) // 32) * 4 * abs(out_height)
            for temp_name in ([thumbnail.name + '.tmp'] if width > 16 else [thumbnail.name + '.tmp', 'cover.bmp.tmp']):
                blocked_config = run_case(root, name + '-' + temp_name, width, height, gray, (cache.name, temp_name))
                blocked_cache = blocked_config / cache.name
                assert not list(blocked_cache.glob('thumb_[0-9]*.bmp')), 'incomplete thumbnail was published'
                if temp_name == 'cover.bmp.tmp':
                    assert not (blocked_cache / 'cover.bmp').exists(), 'incomplete cover was published'
            print('PASS', name)
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == '__main__':
    main()
