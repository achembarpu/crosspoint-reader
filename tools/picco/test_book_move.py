#!/usr/bin/env python3
"""Exercise web rename/move of an EPUB with saved reading state."""
import argparse
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request

from test_transfer_e2e import check, choose_ports, make_epub, run_simulator, simulator_env


def thumbnail_bmp(width=96, height=226):
    row_bytes = (width * 3 + 3) & ~3
    pixels = b'\xff' * (row_bytes * height)
    header = struct.pack('<2sIHHIIiiHHIIiiII', b'BM', 54 + len(pixels), 0, 0, 54,
                         40, width, height, 1, 24, 0, len(pixels), 2835, 2835, 0, 0)
    return header + pixels


def run(binary, repo, root):
    sd = root / 'sd'
    (sd / 'books').mkdir(parents=True)
    (sd / 'other').mkdir()
    old = sd / 'books/sample.epub'
    make_epub(old, 'MOVE')
    port = choose_ports()
    read = ('0:WAIT:Entering activity: Home;200:TAP:180,345;'
            '0:WAIT:SCREEN:.*SD card.*books;200:TAP:150,140;'
            '0:WAIT:SCREEN:.*sample;200:TAP:150,140;'
            '0:WAIT:SCREEN:.*1/;600:DOWN;0:WAIT:SCREEN:.*2/;400:QUIT')
    run_simulator(binary, repo, root, sd, port, 'read', read, [r'Progress saved:.*page=1'])
    roots = list((sd / '.crosspoint').glob('epub_*'))
    check(len(roots) == 1, 'expected original cache')
    source_cache = roots[0]
    progress = (source_cache / 'progress.bin').read_bytes()
    links = b'\1\1\0\0\0'
    (source_cache / 'links.bin').write_bytes(links)
    thumbnail = thumbnail_bmp()
    (source_cache / 'thumb_226.bmp').write_bytes(thumbnail)
    recent_file = sd / '.crosspoint/recent.json'
    recent = json.loads(recent_file.read_text())
    for entry in recent['books']:
        if entry['path'] == '/books/sample.epub':
            entry['coverBmpPath'] = f'/.crosspoint/{source_cache.name}/thumb_[HEIGHT].bmp'
    recent_file.write_text(json.dumps(recent))
    (source_cache / 'custom').mkdir()
    (source_cache / 'custom' / 'notes').write_bytes(b'unknown user state')
    bookmarks = sd / '.crosspoint/bookmarks'
    bookmarks.mkdir(exist_ok=True)
    (bookmarks / 'books_sample.json').write_bytes(b'bookmark')
    clippings = sd / '.crosspoint/clippings'
    clippings.mkdir(exist_ok=True)
    (clippings / (source_cache.name + '.bin')).write_bytes(b'clipping')
    (sd / 'books/sample.epub.key').write_bytes(b'key')
    (sd / 'books/sample.epub.rights').write_bytes(b'rights')
    (sd / 'books/sample.epub.key.tmp').write_bytes(b'key temporary')
    (sd / 'books/sample.epub.rights.tmp').write_bytes(b'rights temporary')
    script = ('0:WAIT:Entering activity: Home;200:TAP:180,490;'
              '0:WAIT:SCREEN:.*Create Hotspot;200:TAP:180,290;120000:QUIT')
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    def request(path, fields=None, method=None, headers=None):
        data = urllib.parse.urlencode(fields).encode() if fields is not None else None
        req = urllib.request.Request(f'http://127.0.0.1:{port}{path}', data=data, method=method,
                                     headers=headers or {})
        try:
            with opener.open(req, timeout=30) as response:
                return response.status, response.read()
        except urllib.error.HTTPError as error:
            return error.code, error.read()
    log_path = root / 'server.log'
    with log_path.open('w') as log:
        process = subprocess.Popen([str(binary)], cwd=repo, env=simulator_env(sd, port, script), stdout=log, stderr=log)
        try:
            deadline = time.monotonic() + 30
            while time.monotonic() < deadline:
                check(process.poll() is None, f'simulator exited; see {log_path}')
                try:
                    if request('/api/status')[0] == 200: break
                except (OSError, urllib.error.URLError):
                    time.sleep(.1)
            else:
                raise RuntimeError(f'server not ready; see {log_path}')
            status, _ = request('/rename', {'path': '/books/sample.epub.key.tmp', 'name': 'detached.key.tmp'})
            check(status == 409, f'standalone key rename returned {status}')
            status, _ = request('/move', {'path': '/books/sample.epub.rights.tmp', 'dest': '/other'})
            check(status == 409, f'standalone rights move returned {status}')
            status, _ = request('/books/sample.epub.key.tmp', method='MOVE',
                                headers={'Destination': '/other/detached'})
            check(status == 403, f'WebDAV standalone key move returned {status}')
            status, _ = request('/books/sample.epub', method='MOVE',
                                headers={'Destination': '/other/detached.key.tmp'})
            check(status == 403, f'WebDAV move to sidecar returned {status}')
            check((sd/'books/sample.epub.key.tmp').read_bytes() == b'key temporary', 'key changed after rejection')
            check((sd/'books/sample.epub.rights.tmp').read_bytes() == b'rights temporary',
                  'rights changed after rejection')
            status, reply = request('/rename', {'path': '/books/sample.epub', 'name': 'renamed.epub'})
            check(status == 200, f'rename failed: {status} {reply!r}')
            check(not old.exists() and (sd/'books/renamed.epub').exists(), 'renamed book missing')
            check((bookmarks/'books_renamed.json').read_bytes() == b'bookmark', 'rename lost bookmarks')
            status, reply = request('/move', {'path': '/books/renamed.epub', 'dest': '/other'})
            check(status == 200, f'move failed: {status} {reply!r}')
            book = sd/'other/renamed.epub'
            check(book.exists() and not (sd/'books/renamed.epub').exists(), 'moved book missing')
            check((sd/'other/renamed.epub.key').read_bytes() == b'key', 'move lost key')
            check((sd/'other/renamed.epub.rights').read_bytes() == b'rights', 'move lost rights')
            check((sd/'other/renamed.epub.key.tmp').read_bytes() == b'key temporary', 'move lost temporary key')
            check((sd/'other/renamed.epub.rights.tmp').read_bytes() == b'rights temporary',
                  'move lost temporary rights')
            check((bookmarks/'other_renamed.json').read_bytes() == b'bookmark', 'move lost bookmark')
            caches = [p for p in (sd/'.crosspoint').glob('epub_*') if (p/'progress.bin').exists()]
            check(len(caches) == 3, f'expected source and two copied state caches, found {len(caches)}')
            for cache in caches:
                check((cache/'progress.bin').read_bytes() == progress, 'move changed progress')
                check((cache/'links.bin').read_bytes() == links, 'move changed links')
                check((cache/'custom/notes').read_bytes() == b'unknown user state', 'move lost unknown state')
                check((cache/'thumb_226.bmp').read_bytes() == thumbnail, 'move lost thumbnail')
                check((clippings/(cache.name+'.bin')).read_bytes() == b'clipping', 'move lost clippings')
            recent = json.loads((sd/'.crosspoint/recent.json').read_text())
            moved_recent = next((b for b in recent['books'] if b['path'] == '/other/renamed.epub'), None)
            check(moved_recent is not None, 'recent path not moved')
            cover = sd / moved_recent['coverBmpPath'].lstrip('/').replace('[HEIGHT]', '226')
            check(cover.read_bytes() == thumbnail and cover.parent != source_cache, 'recent cover not moved')
        finally:
            process.terminate()
            try: process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill(); process.wait()
    reopen = ('0:WAIT:Entering activity: Home;200:TAP:180,345;'
              '0:WAIT:SCREEN:.*SD card.*other;200:TAP:150,190;'
              '0:WAIT:SCREEN:.*renamed;200:TAP:150,140;'
              '0:WAIT:SCREEN:.*2/;400:QUIT')
    run_simulator(binary, repo, root, sd, port, 'reopen', reopen, [r'SCREEN:.*2/'])
    print('PASS web rename and move preserve progress, links, bookmarks, clippings, sidecars and unknown state')
    print('PASS reopened the moved book at its saved page')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--firmware-root', type=Path, default=Path(__file__).resolve().parents[2])
    args = parser.parse_args()
    repo = args.firmware_root.resolve()
    binary = repo/'.pio/build/simulator_picco/program'
    if not binary.exists(): raise SystemExit('run mise run build-sim first')
    root = Path(tempfile.mkdtemp(prefix='picco-book-move-'))
    try:
        run(binary, repo, root)
    except Exception as error:
        raise SystemExit(f'{error}; artifacts: {root}')
    shutil.rmtree(root)


if __name__ == '__main__':
    main()
