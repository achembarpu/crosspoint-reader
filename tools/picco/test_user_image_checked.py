#!/usr/bin/env python3
"""Check screenshots and user-selected sleep images use checked publication."""

import json
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

from PIL import Image, ImageChops

import smoke
from smoke import PROGRAM, ROOT


def run_case(root: Path, name: str, extension: str | None = None, existing_temp: bool = False,
             existing_image: bool = False) -> Path:
    output = root / name
    sd = output / 'sd'
    books = sd / 'books'
    config = sd / '.crosspoint'
    books.mkdir(parents=True)
    config.mkdir()
    if extension:
        (config / '.image-cache-v3').write_text('crosspoint-image-cache-v3')
        (config / 'sleep_123.bmp').write_bytes(b'old converted image')
        (config / 'sleep_notes.bmp').write_bytes(b'user image')
    if extension == 'jpg':
        (config / 'sleep_image_123_0.pxc').write_bytes(b'interrupted scratch')
        (config / 'sleep_image_123_0.pxc.tmp').write_bytes(b'interrupted scratch')
        (config / 'sleep_image_notes.pxc').write_bytes(b'keep')
    if extension:
        Image.linear_gradient('L').resize((180, 300)).convert('RGB').save(books / ('sample.' + extension))
        destination = 'sleep-overlay.png' if extension == 'png' else 'sleep.bmp'
        if extension == 'png':
            (config / 'settings.json').write_text(json.dumps({'sleepScreen': 7}))
        if existing_image:
            (sd / destination).write_bytes(b'old image')
        if extension == 'jpg':
            (sd / 'sleep.bmp.pxc.tmp').write_bytes(b'user scratch one')
            (sd / 'sleep.bmp.pxc.tmp.tmp').write_bytes(b'user scratch two')
        if existing_temp:
            (sd / (destination + '.tmp')).write_bytes(b'recoverable image')
        steps = ['0:WAIT:Entering activity: Home', '200:TAP:180,345', '0:WAIT:SCREEN:.*SD card.*books',
                 '200:TAP:150,140', '0:WAIT:SCREEN:.*sample', '200:TAP:150,140',
                 '0:WAIT:Entering activity: BmpViewer', '500:ENTER', '0:WAIT:SCREEN:.*Set Sleep Cover',
                 '300:DOWN', '600:ENTER', '0:WAIT:SCREEN:.*(Done|failed|Check sleep image)', '2000:QUIT']
    else:
        steps = ['0:WAIT:Entering activity: Home', '2000:POWER:400', '2000:DOWN:400',
                 '0:WAIT:Screenshot saved|Failed to save screenshot', '1000:QUIT']
    env = {key: value for key, value in os.environ.items() if not key.startswith('CROSSPOINT_SIM_')}
    env.update(SDL_VIDEODRIVER='dummy', CROSSPOINT_SIM_SD=str(sd), CROSSPOINT_SIM_SCREEN_TEXT='1',
               CROSSPOINT_SIM_WAIT_TIMEOUT_MS='15000', CROSSPOINT_SIM_INPUT_SCRIPT=';'.join(steps))
    result = subprocess.run([str(PROGRAM)], cwd=ROOT, env=env, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=60, check=False)
    (output / 'simulator.log').write_text(result.stdout)
    assert result.returncode == 0, result.stdout
    return sd


def main() -> None:
    root = Path(tempfile.mkdtemp(prefix='user-image-', dir='/private/tmp'))
    try:
        sd = run_case(root, 'screenshot')
        screenshot, = (sd / 'screenshots').glob('*.bmp')
        with Image.open(screenshot) as image:
            image.load()
        for orientation in range(4):
            name = f'screenshot-orientation-{orientation}'
            config = root / name / 'sd/.crosspoint'
            config.mkdir(parents=True)
            (config / 'settings.json').write_text(json.dumps({
                'orientation': orientation, 'textAntiAliasing': 0,
            }))
            steps = ['0:WAIT:Entering activity: Home', '200:TAP:180,345',
                     '0:WAIT:SCREEN:.*SD card.*books', '200:TAP:150,140',
                     '0:WAIT:SCREEN:.*sample', '200:TAP:150,140', '0:WAIT:Rendered page in',
                     '1000:SHOT:{output}/reference.bmp', '2000:POWER:400', '2000:DOWN:400',
                     '0:WAIT:Screenshot saved|Failed to save screenshot', '1000:QUIT']
            smoke.run_scenario(root, name, steps, [r'Screenshot saved'], ['reference.bmp'])
            saved, = (root / name / 'sd/screenshots').rglob('*.bmp')
            with Image.open(root / name / 'reference.bmp') as reference, Image.open(saved) as actual:
                reference, actual = reference.convert('1'), actual.convert('1')
                assert reference.size == actual.size and ImageChops.difference(reference, actual).getbbox() is None
        for extension in ('bmp', 'jpg', 'png'):
            sd = run_case(root, extension, extension)
            destination = sd / ('sleep-overlay.png' if extension == 'png' else 'sleep.bmp')
            assert (sd / '.crosspoint/sleep_notes.bmp').read_bytes() == b'user image'
            assert (sd / '.crosspoint/sleep_123.bmp').exists() == (extension == 'png')
            if extension == 'jpg':
                assert (sd / 'sleep.bmp.pxc.tmp').read_bytes() == b'user scratch one'
                assert (sd / 'sleep.bmp.pxc.tmp.tmp').read_bytes() == b'user scratch two'
                assert not (sd / '.crosspoint/sleep_image_123_0.pxc').exists()
                assert not (sd / '.crosspoint/sleep_image_123_0.pxc.tmp').exists()
                assert (sd / '.crosspoint/sleep_image_notes.pxc').read_bytes() == b'keep'
            if extension == 'jpg':
                assert destination.read_bytes()[:2] == b'BM' and destination.stat().st_size > 70
            else:
                with Image.open(destination) as image:
                    image.load()
            sd = run_case(root, extension + '-recovery', extension, existing_temp=True)
            temporary = sd / ('sleep-overlay.png.tmp' if extension == 'png' else 'sleep.bmp.tmp')
            assert temporary.read_bytes() == b'recoverable image'
            assert 'Check sleep image .tmp file' in (root / (extension + '-recovery/simulator.log')).read_text()
            assert not (sd / ('sleep-overlay.png' if extension == 'png' else 'sleep.bmp')).exists()
            print('PASS', extension)
        print('PASS screenshot')
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == '__main__':
    main()
