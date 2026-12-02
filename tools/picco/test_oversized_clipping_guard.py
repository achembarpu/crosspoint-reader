#!/usr/bin/env python3
"""Keep oversized legacy clipping bytes intact across reader actions and restart."""

import json
import os
import shutil
import subprocess
import struct
import tempfile
from pathlib import Path

import smoke


def legacy_v1(data: bytes, text: bytes) -> bytes:
    if len(data) < 3 or data[0] != 4 or struct.unpack_from('<H', data, 1)[0] != 1:
        raise ValueError('expected one version-4 clipping')
    pos = 3
    for _ in range(3):
        length = struct.unpack_from('<I', data, pos)[0]
        pos += 4 + length
    # The v1 record keeps its page coordinates, timestamp and chapter title;
    # layout signature, offsets and sync fields were added in later versions.
    title = pos + 20 + 4 + 82
    if title + 48 + 2 > len(data):
        raise ValueError('truncated version-4 clipping')
    return b'\x01' + data[1:pos] + data[pos:pos + 20] + data[title:title + 48] + struct.pack('<I', len(text)) + text


def enter_book():
    return ['0:WAIT:Entering activity: Home', '200:TAP:180,345',
            '0:WAIT:SCREEN:.*SD card.*books', '200:TAP:150,140',
            '0:WAIT:SCREEN:.*sample', '200:TAP:150,140']


def run_sync(root: Path, name: str, source_sd: Path, legacy: bool) -> str:
    output = root / name
    sd = output / 'sd'
    shutil.copytree(source_sd, sd)
    config = sd / '.crosspoint'
    (config / 'koreader.json').write_text(json.dumps({
        'cfgVersion': 3, 'username': 'test', 'password': 'test',
        'serverUrl': 'https://sync.invalid', 'serverType': 0,
        'syncClippings': True, 'syncBehavior': 0,
    }))
    (config / 'wifi.json').write_text(json.dumps({
        'lastConnectedSsid': 'Simulator WiFi (fake)',
        'credentials': [{'ssid': 'Simulator WiFi (fake)', 'password': '',
                         'password_len': 0, 'password_crc32': 0}],
    }))
    routes = output / 'routes.json'
    routes.write_text(json.dumps({'unmatched': 'fail', 'routes': [{
        'method': 'GET', 'url': 'https://sync.invalid/api/v1/clippings/*',
        'body': {'sync_version': 2},
    }]}))
    notices = (['0:WAIT:SCREEN:.*saved.*clipping.*too long', '500:ENTER',
                '0:WAIT:SCREEN:.*saved.*highlights.*cannot.*located', '500:ENTER']
               if legacy else ['0:WAIT:SCREEN:.*1/5'])
    steps = enter_book() + notices + [
        '1800:SWIPE:240,790,240,570,300', '0:WAIT:SCREEN:.*Contents.*Text.*More',
        '1000:TAP:400,740', '0:WAIT:SCREEN:.*More.*Toggle Bookmark',
        '500:UP', '0:WAIT:SCREEN:.*Sync Progress', '1500:TAP:200,460',
        '0:WAIT:SCREEN:.*Could Not Sync Clippings', '500:QUIT',
    ]
    env = {key: value for key, value in os.environ.items() if not key.startswith('CROSSPOINT_SIM_')}
    env.update(SDL_VIDEODRIVER='dummy', CROSSPOINT_SIM_SD=str(sd),
               CROSSPOINT_SIM_SCREEN_TEXT='1', CROSSPOINT_SIM_HTTP_ROUTES=str(routes),
               CROSSPOINT_SIM_WAIT_TIMEOUT_MS='15000', CROSSPOINT_SIM_INPUT_SCRIPT=';'.join(steps))
    result = subprocess.run([str(smoke.PROGRAM)], cwd=smoke.ROOT, env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, timeout=60, check=False)
    (output / 'simulator.log').write_text(result.stdout)
    if result.returncode:
        raise RuntimeError(f'{name}: simulator exited {result.returncode}; artifacts: {output}')
    if 'Clipping sync requires a compatible crosspoint-sync server' in result.stdout:
        raise RuntimeError(f'{name}: extension probe failed; artifacts: {output}')
    return result.stdout


def main():
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix='oversized-clipping-', dir=smoke.ARTIFACTS))
    print(f'Artifacts: {root}', flush=True)
    smoke.run_scenario(root, 'source', enter_book() + [
        '0:WAIT:SCREEN:.*1/5', '300:TAP:40,95,800',
        '0:WAIT:Entering activity: ClipSelection', '1000:ENTER',
        '0:WAIT:SCREEN:.*Clipping Saved', '1000:QUIT'], [], [])
    source_sd = root / 'source/sd'
    cache, = (source_sd / '.crosspoint').glob('epub_*')
    relative = Path('.crosspoint/clippings') / f'{cache.name}.bin'
    original = legacy_v1((source_sd / relative).read_bytes(), b'Full legacy clipping text. ' * 3000)
    control_sd = source_sd
    source_sd = root / 'legacy/sd'
    shutil.copytree(control_sd, source_sd)
    (source_sd / relative).write_bytes(original)

    for name in ('read-only', 'restart'):
        sd = root / name / 'sd'
        shutil.copytree(source_sd, sd)
        smoke.run_scenario(root, name, enter_book() + [
            '0:WAIT:SCREEN:.*saved.*clipping.*too long', '500:ENTER',
            '0:WAIT:SCREEN:.*saved.*highlights.*cannot.*located', '500:ENTER',
            '0:WAIT:SCREEN:.*1/5', '1800:TAP:40,95,800',
            '0:WAIT:Entering activity: ClipSelection', '1000:ENTER',
            '0:WAIT:SCREEN:.*Could Not Save Clipping', '500:QUIT'], [], [])
        if (sd / relative).read_bytes() != original:
            raise RuntimeError(f'{name}: legacy clipping bytes changed; artifacts: {root}')
        source_sd = sd
    # A normal pending clipping attempts an upload against the same probe.
    # The mock deliberately has no PUT route, making an attempted upload visible.
    control = run_sync(root, 'sync-control', control_sd, False)
    if 'No HTTP route for PUT https://sync.invalid/api/v1/clippings/' not in control:
        raise RuntimeError(f'normal clipping did not attempt an upload; artifacts: {root}')
    log = run_sync(root, 'sync-legacy', source_sd, True)
    if 'No HTTP route for PUT' in log:
        raise RuntimeError(f'oversized clipping attempted an upload; artifacts: {root}')
    if (root / 'sync-legacy/sd' / relative).read_bytes() != original:
        raise RuntimeError(f'sync changed legacy clipping bytes; artifacts: {root}')
    shutil.rmtree(root)
    print('Oversized legacy clipping preserved through restart, rejected edit and sync')


if __name__ == '__main__':
    main()
