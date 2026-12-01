#!/usr/bin/env python3
"""Check a custom sleep image uses the checked generated-image cache."""

import json
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

from PIL import Image

from smoke import PROGRAM, ROOT


def run_case(root: Path, name: str, blocked: str | None = None) -> Path:
    output = root / name
    sd = output / 'sd'
    config = sd / '.crosspoint'
    config.mkdir(parents=True)
    image = sd / 'sleep.bmp'
    Image.linear_gradient('L').resize((180, 300)).convert('RGB').save(image)
    os.utime(image, (1700000000, 1700000000))
    (config / 'settings.json').write_text(json.dumps({'sleepScreen': 2}))
    if blocked:
        (config / (blocked + '.tmp')).mkdir()
    env = {key: value for key, value in os.environ.items() if not key.startswith('CROSSPOINT_SIM_')}
    env.update(SDL_VIDEODRIVER='dummy', CROSSPOINT_SIM_SD=str(sd), CROSSPOINT_SIM_SCREEN_TEXT='1',
               CROSSPOINT_SIM_WAIT_TIMEOUT_MS='15000', CROSSPOINT_SIM_INPUT_SCRIPT=';'.join([
                   '0:WAIT:Entering activity: Home', '2500:SLEEP', '0:WAIT:Loading: /sleep.bmp', '1200:QUIT']))
    result = subprocess.run([str(PROGRAM)], cwd=ROOT, env=env, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=60, check=False)
    (output / 'simulator.log').write_text(result.stdout)
    assert result.returncode == 0, result.stdout
    return config


def run_random_case(root: Path) -> None:
    output = root / 'random'
    sd = output / 'sd'
    config = sd / '.crosspoint'
    config.mkdir(parents=True)
    (sd / '.sleep').mkdir()
    (sd / 'sleep').mkdir()
    (sd / '.sleep' / 'broken.bmp').write_bytes(b'not a bitmap')
    (sd / 'sleep' / 'broken.png').write_bytes(b'not a png')
    Image.new('RGB', (180, 300), 'white').save(sd / 'sleep' / 'valid.bmp')
    (config / 'settings.json').write_text(json.dumps({'sleepScreen': 2}))
    env = {key: value for key, value in os.environ.items() if not key.startswith('CROSSPOINT_SIM_')}
    env.update(SDL_VIDEODRIVER='dummy', CROSSPOINT_SIM_SD=str(sd), CROSSPOINT_SIM_SCREEN_TEXT='1',
               CROSSPOINT_SIM_WAIT_TIMEOUT_MS='15000', CROSSPOINT_SIM_INPUT_SCRIPT=';'.join([
                   '0:WAIT:Entering activity: Home', '2500:SLEEP',
                   '0:WAIT:Loading: /sleep/valid.bmp', '1200:QUIT']))
    result = subprocess.run([str(PROGRAM)], cwd=ROOT, env=env, text=True, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, timeout=60, check=False)
    (output / 'simulator.log').write_text(result.stdout)
    assert result.returncode == 0, result.stdout
    assert 'Loading: /sleep/valid.bmp' in result.stdout, result.stdout
    cached, = config.glob('sleep_*.bmp')
    assert cached.stat().st_size > 62


def main() -> None:
    root = Path(tempfile.mkdtemp(prefix='custom-sleep-', dir='/private/tmp'))
    try:
        config = run_case(root, 'success')
        cached, = config.glob('sleep_*.bmp')
        assert cached.stat().st_size > 62
        blocked = run_case(root, 'blocked', cached.name)
        assert not list(blocked.glob('sleep_*.bmp')), 'partial sleep image was published'
        assert 'drawing /sleep.bmp directly' in (root / 'blocked/simulator.log').read_text()
        run_random_case(root)
        print('PASS custom sleep cache, direct fallback, and invalid random candidates')
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == '__main__':
    main()
