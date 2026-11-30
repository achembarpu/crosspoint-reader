#!/usr/bin/env python3
"""Exercise shared Wi-Fi and network catalogs using the Picco simulator.

Run after `mise run build-sim`: python3 /path/to/test_picco_font_flow.py \
  --firmware-root /path/to/crosspoint-dev [--require-hint]

Artifacts are retained in a temporary directory printed on success and failure.
"""
import argparse
import base64
import json
import os
from pathlib import Path
import re
import socket
import subprocess
import tempfile
import time
import zlib

STEPS = [
    '0:WAIT:Entering activity: Home',
    '200:TAP:180,560',
    '0:WAIT:SCREEN:.*Settings.*Controls',
    '200:TAP:180,295',
    '0:WAIT:SCREEN:.*Reader.*Manage Fonts',
    '200:TAP:180,201',
]
MANIFEST = {
    'version': 1,
    'baseUrl': 'https://fonts.invalid/',
    'scriptGroups': [],
    'families': [{
        'name': 'Test Font',
        'description': 'Simulator font',
        'scripts': ['latin'],
        'files': [{'name': 'regular.cpfont', 'size': 123, 'crc32': 1234}],
    }],
}
OK_ROUTES = {
    'unmatched': 'fail',
    'routes': [{'method': 'GET', 'url': 'https://github.com/*/fonts.json', 'body': MANIFEST}],
}
FAIL_ROUTES = {
    'unmatched': 'fail',
    'routes': [{'method': 'GET', 'url': 'https://github.com/*/fonts.json', 'status': 503, 'body': 'Try later'}],
}


def write_routes(path, routes):
    tmp = path.with_suffix('.next')
    tmp.write_text(json.dumps(routes))
    os.replace(tmp, path)


def port_number():
    with socket.socket() as probe:
        probe.bind(('127.0.0.1', 0))
        port = probe.getsockname()[1]
    return port if port < 65535 else 49152


def run(root, artifacts, name, initial_routes, steps, trigger=None, extra_env=None, setup_sd=None, entry_steps=STEPS):
    output = artifacts / name
    sd = output / 'sd'
    (sd / '.crosspoint').mkdir(parents=True)
    (sd / '.crosspoint' / 'wifi.json').write_text(json.dumps({
        'lastConnectedSsid': 'Simulator WiFi (fake)',
        'credentials': [{'ssid': 'Simulator WiFi (fake)', 'password': '',
                         'password_len': 0, 'password_crc32': 0}],
    }))
    public_manifest = sd / 'fonts_manifest.tmp'
    public_manifest.write_bytes(b'user manifest file')
    previous_stage = sd / '.crosspoint' / '.bundle-stage-0' / '0'
    previous_stage.parent.mkdir()
    previous_stage.write_bytes(b'prior interrupted stage')
    if setup_sd:
        setup_sd(sd)
    routes = output / 'routes.json'
    log = output / 'simulator.log'
    write_routes(routes, initial_routes)
    environment = {key: value for key, value in os.environ.items() if not key.startswith('CROSSPOINT_SIM_')}
    environment.update(
        SDL_VIDEODRIVER='dummy',
        CROSSPOINT_SIM_SD=str(sd),
        CROSSPOINT_SIM_SCREEN_TEXT='1',
        CROSSPOINT_SIM_HTTP_ROUTES=str(routes),
        CROSSPOINT_SIM_HTTP_PORT=str(port_number()),
        CROSSPOINT_SIM_WAIT_TIMEOUT_MS='15000',
        CROSSPOINT_SIM_INPUT_SCRIPT=';'.join(entry_steps + steps),
    )
    if extra_env:
        environment.update(extra_env)
    with log.open('wb') as output_file:
        process = subprocess.Popen([str(root / '.pio/build/simulator_picco/program')], cwd=root,
                                   env=environment, stdout=output_file, stderr=subprocess.STDOUT)
        try:
            if trigger is not None:
                deadline = time.monotonic() + 25
                while time.monotonic() < deadline:
                    if trigger in log.read_bytes():
                        write_routes(routes, OK_ROUTES)
                        break
                    if process.poll() is not None:
                        raise RuntimeError(f'{name}: simulator exited before route trigger')
                    time.sleep(0.005)
                else:
                    raise RuntimeError(f'{name}: timed out waiting for route trigger')
            status = process.wait(timeout=25)
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()
    text = log.read_text(errors='replace')
    if status:
        raise RuntimeError(f'{name}: simulator exited with {status}')
    if public_manifest.read_bytes() != b'user manifest file':
        raise RuntimeError(f'{name}: font list changed the user manifest file')
    if previous_stage.read_bytes() != b'prior interrupted stage':
        raise RuntimeError(f'{name}: font list changed an earlier staging file')
    if list((sd / '.crosspoint').glob('.bundle-stage-*')) != [previous_stage.parent]:
        raise RuntimeError(f'{name}: finished manifest operation left a staging directory')
    if 'Attempting saved network: Simulator WiFi (fake)' not in text:
        raise RuntimeError(f'{name}: did not auto-connect to the saved network')
    if 'Connected with saved/open credentials' not in text:
        raise RuntimeError(f'{name}: saved network did not connect')
    return text


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--firmware-root', type=Path, default=Path.cwd())
    parser.add_argument('--require-hint', action='store_true')
    args = parser.parse_args()
    root = args.firmware_root.resolve()
    if not (root / '.pio/build/simulator_picco/program').is_file():
        raise SystemExit('Picco simulator missing; run mise run build-sim first')
    artifacts = Path(tempfile.mkdtemp(prefix='picco-font-flow-'))
    print(f'Artifacts: {artifacts}', flush=True)
    try:
        recovered_wifi = run(root, artifacts, 'wifi-retry', OK_ROUTES,
                             ['0:WAIT:SCREEN:.*Test Font', '400:QUIT'],
                             extra_env={'CROSSPOINT_SIM_WIFI_CONNECT': 'fail-once'})
        if recovered_wifi.count('Attempting saved network: Simulator WiFi (fake)') != 2:
            raise RuntimeError('wifi-retry: expected one initial attempt and one retry after scanning')
        if 'Saved network failed: Simulator WiFi (fake)' not in recovered_wifi:
            raise RuntimeError('wifi-retry: first saved-network attempt did not fail')
        print('PASS: saved network retries after a failed connection and opens fonts')

        transient = run(root, artifacts, 'transient', {'unmatched': 'fail', 'routes': []},
                        ['0:WAIT:SCREEN:.*Failed to fetch font list', '1200:TAP:240,450',
                         '0:WAIT:SCREEN:.*Test Font', '400:QUIT'], b'No HTTP route for GET')
        if transient.count('No HTTP route for GET') != 1 or transient.count('[HTTP] Downloading:') != 2:
            raise RuntimeError('transient: expected one failed request and one user-initiated retry')
        if transient.count('Attempting saved network:') != 1:
            raise RuntimeError('transient: transport retry unnecessarily repeated Wi-Fi setup')
        print('PASS: retry after a transport failure reloads the catalog over the active connection')

        manual = run(root, artifacts, 'manual', FAIL_ROUTES,
                     ['0:WAIT:SCREEN:.*Failed to fetch font list', '1200:TAP:240,450',
                      '0:WAIT:SCREEN:.*Test Font', '400:QUIT'],
                     b'Error: | Failed to fetch font list')
        if manual.count('[HTTP] Downloading:') != 2 or not re.search(r'SCREEN:.*Font Browser.*Test Font', manual):
            raise RuntimeError('manual: tapping error did not reload the catalog')
        if args.require_hint and not re.search(r'SCREEN:.*Error:.*Tap to retry', manual):
            raise RuntimeError('manual: touch retry hint was not displayed')
        print('PASS: tapping error retries a 503 and shows font')

        back = run(root, artifacts, 'back', FAIL_ROUTES,
                   ['0:WAIT:SCREEN:.*Failed to fetch font list', '200:TAP:28,60',
                    '0:WAIT:SCREEN:.*Reader.*Manage Fonts', '400:QUIT'])
        readers = re.findall(r'SCREEN:.*Reader.*Manage Fonts', back)
        if len(readers) < 2:
            raise RuntimeError('back: did not return to Reader settings')
        if args.require_hint and not re.search(r'SCREEN:.*Error:.*Tap to retry', back):
            raise RuntimeError('back: touch retry hint was not displayed')
        print('PASS: Back after font-list failure returns to Reader settings')

        reused = run(root, artifacts, 'reuse', OK_ROUTES,
                     ['0:WAIT:SCREEN:.*Test Font', '200:TAP:28,60',
                      '0:WAIT:SCREEN:.*Reader.*Manage Fonts', '200:TAP:180,201',
                      '0:WAIT:SCREEN:.*Test Font', '400:QUIT'])
        if reused.count('Entering activity: WifiSelection') != 1 or 'Silent restart' in reused:
            raise RuntimeError('reuse: returning to Manage Fonts reopened Wi-Fi or restarted the reader')
        if reused.count('[HTTP] Downloading:') != 2:
            raise RuntimeError('reuse: expected exactly one catalog fetch per visit')
        print('PASS: Back returns in place and reopening fonts reuses the Wi-Fi connection')

        catalog_url = 'http://opds.invalid/root'
        catalog_routes = {'unmatched': 'fail', 'routes': [{
            'method': 'GET', 'url': catalog_url, 'request_headers': {'X-Catalog-Token': 'test-token'},
            'headers': {'Content-Type': 'application/opds+json'},
            'body': {'metadata': {'title': 'Fixture Catalog'}, 'publications': [{
                'metadata': {'title': 'Fixture Book', 'author': 'Fixture Author'},
                'links': [{'rel': 'http://opds-spec.org/acquisition/open-access',
                           'href': 'http://opds.invalid/book.epub', 'type': 'application/epub+zip'}],
            }]},
        }]}

        def seed_catalog(sd):
            # The simulator's fixed MAC is the XOR key for stored header values.
            key = bytes.fromhex('deadbeef0001')
            value = b'test-token'
            encoded = base64.b64encode(bytes(c ^ key[i % len(key)] for i, c in enumerate(value))).decode()
            (sd / '.crosspoint' / 'opds.json').write_text(json.dumps({
                'servers': [{'name': 'Test Catalog', 'url': 'opds.invalid/root',
                             'headers': [{'name': 'X-Catalog-Token', 'value_obf': encoded}]}],
            }))

        cross_tool = run(root, artifacts, 'opds-and-transfer', catalog_routes, [
            '0:WAIT:SCREEN:.*Fixture Catalog.*Fixture Book', '200:CONFIRM',
            '0:WAIT:SCREEN:.*About this book', '200:TAP:28,60',
            '0:WAIT:Exiting activity: Details',
            '0:WAIT:SCREEN:.*Fixture Catalog.*Fixture Book', '200:TAP:28,60',
            '0:WAIT:SCREEN:.*OPDS Browser.*File Transfer', '200:TAP:180,560',
            '0:WAIT:SCREEN:.*Join a Network.*Create Hotspot', '200:CONFIRM',
            '0:WAIT:Web server started successfully', '400:QUIT',
        ], setup_sd=seed_catalog, entry_steps=['0:WAIT:SCREEN:.*OPDS Browser', '200:TAP:180,500'])
        if cross_tool.count(f'[OPDS] Fetching: {catalog_url}') != 1:
            raise RuntimeError('opds-and-transfer: opening details and backing out reloaded the feed')
        if cross_tool.count('Entering activity: WifiSelection') != 1 or 'Silent restart' in cross_tool:
            raise RuntimeError('opds-and-transfer: File Transfer reopened Wi-Fi or restarted the reader')
        print('PASS: OPDS restores its feed in place and File Transfer reuses its connection')

        # A family may be partly updated while every file retains its size.
        # The row remains Installed until selected; its menu must offer both
        # an explicit reinstall and deletion without silently doing either.
        old_font = b'CPFONT\0\0' + b'\x01' * 115
        new_font = b'CPFONT\0\0' + b'\x02' * 115
        asset = artifacts / 'TestFont_14.cpfont'
        asset.write_bytes(new_font)
        manifest = {'version': 1, 'baseUrl': 'https://fonts.invalid/', 'scriptGroups': [],
                    'families': [{'name': 'TestFont', 'files': [{'name': asset.name,
                                  'size': len(new_font), 'crc32': zlib.crc32(new_font)}]}]}
        routes = {'unmatched': 'fail', 'routes': [
            {'method': 'GET', 'url': 'https://github.com/*/fonts.json', 'body': manifest},
            {'method': 'GET', 'url': 'https://fonts.invalid/' + asset.name, 'body_file': str(asset)},
        ]}

        def seed_installed(sd):
            folder = sd / '.fonts' / 'TestFont'
            folder.mkdir(parents=True)
            (folder / asset.name).write_bytes(old_font)

        def family_file(name):
            return artifacts / name / 'sd' / '.fonts' / 'TestFont' / asset.name
        batch = run(root, artifacts, 'download-all', routes,
                    ['0:WAIT:SCREEN:.*Download All.*TestFont', '200:CONFIRM',
                     '0:WAIT:SCREEN:.*Font installed!', '400:QUIT'])
        if family_file('download-all').read_bytes() != new_font or batch.count('Entering activity: WifiSelection') != 1:
            raise RuntimeError('download-all: failed to finish the batch over the existing connection')
        print('PASS: Download All uses the existing connection')

        installed = run(root, artifacts, 'installed-cancel', routes,
                        ['0:WAIT:SCREEN:.*TestFont.*Installed', '200:CONFIRM',
                         '0:WAIT:SCREEN:.*Manage Fonts.*TestFont.*Reinstall.*Delete.*Cancel',
                         '200:TAP:28,60', '0:WAIT:SCREEN:.*TestFont.*Installed', '400:QUIT'],
                        setup_sd=seed_installed)
        if family_file('installed-cancel').read_bytes() != old_font or 'https://fonts.invalid/' in installed:
            raise RuntimeError('installed-cancel: opening or cancelling the menu changed the font')

        run(root, artifacts, 'installed-reinstall', routes,
            ['0:WAIT:SCREEN:.*TestFont.*Installed', '200:CONFIRM',
             '0:WAIT:SCREEN:.*Manage Fonts.*TestFont.*Reinstall.*Delete.*Cancel',
             '200:CONFIRM', '0:WAIT:SCREEN:.*Font installed!', '400:QUIT'], setup_sd=seed_installed)
        if family_file('installed-reinstall').read_bytes() != new_font:
            raise RuntimeError('installed-reinstall: same-size replacement did not complete')

        run(root, artifacts, 'installed-delete', routes,
            ['0:WAIT:SCREEN:.*TestFont.*Installed', '200:CONFIRM',
             '0:WAIT:SCREEN:.*Manage Fonts.*TestFont.*Reinstall.*Delete.*Cancel',
             '200:DOWN', '600:CONFIRM', '0:WAIT:SCREEN:.*Delete.*TestFont',
             '200:DOWN', '600:CONFIRM', '0:WAIT:SCREEN:.*Font Browser.*TestFont', '400:QUIT'],
            setup_sd=seed_installed)
        if family_file('installed-delete').exists():
            raise RuntimeError('installed-delete: confirmed deletion did not remove the font')
        print('PASS: installed-family menu cancels, reinstalls same-size updates and confirms deletion')
    except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
        raise SystemExit(f'{error}; artifacts: {artifacts}')


if __name__ == '__main__':
    main()
