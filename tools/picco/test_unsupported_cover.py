#!/usr/bin/env python3
"""Unsupported covers must not create an empty file that looks like a thumbnail."""

import shutil
import tempfile
import zipfile
from pathlib import Path

from smoke import run_scenario
from test_cover_dual import setup
from test_guide_cover import make_book


def main() -> None:
    root = Path(tempfile.mkdtemp(prefix='unsupported-cover-', dir='/private/tmp'))
    try:
        source = root / 'original.epub'
        book = root / 'unsupported.epub'
        make_book(source, '<html xmlns="http://www.w3.org/1999/xhtml"><body>Cover</body></html>')
        with zipfile.ZipFile(source) as original, zipfile.ZipFile(book, 'w', zipfile.ZIP_DEFLATED) as result:
            for item in original.infolist():
                data = original.read(item.filename)
                if item.filename == 'OPS/package.opf':
                    data = data.replace(b'</metadata>', b'<meta name="cover" content="unsupported"/></metadata>')
                result.writestr(item, data)
        config = setup(root, 'home', False)
        run_scenario(root, 'home', ['0:WAIT:Entering activity: Home', '0:WAIT:SCREEN:.*Synthetic cover',
                                  '500:QUIT'], [], [], book)
        cache, = config.glob('epub_*')
        assert not list(cache.glob('thumb_*.bmp')), 'unsupported cover created a bitmap sentinel'
        assert not list(cache.glob('thumb_*.bmp.tmp'))
        marker, = cache.glob('thumb_*.bmp.unsupported')
        assert marker.stat().st_size == 0
        log = (root / 'home/simulator.log').read_text()
        assert 'Cover image is not a supported format' in log
        run_scenario(root, 'home', ['0:WAIT:Entering activity: Home', '0:WAIT:SCREEN:.*Synthetic cover',
                                  '500:QUIT'], [], [], book)
        log = (root / 'home/simulator.log').read_text()
        assert 'Cover image is not a supported format' not in log, 'unsupported cover was parsed again'
        print('PASS unsupported cover has no bitmap sentinel')
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == '__main__':
    main()
