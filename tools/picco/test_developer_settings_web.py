#!/usr/bin/env python3
"""Exercise the Picco diagnostics setting through the simulator web API."""

import json
import subprocess
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

from test_transfer_e2e import choose_ports, simulator_env

ROOT = Path(__file__).resolve().parents[2]
PROGRAM = ROOT / ".pio/build/simulator_picco/program"


def request(url, values=None):
    data = None if values is None else json.dumps(values).encode()
    req = urllib.request.Request(url, data=data, headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=2) as response:
            return response.status, response.read().decode()
    except urllib.error.HTTPError as error:
        return error.code, error.read().decode()


def main():
    if not PROGRAM.exists():
        raise RuntimeError("Build the Picco simulator first")
    artifacts = ROOT / ".cache/picco-tests"
    artifacts.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="developer-web-", dir=artifacts) as directory:
        root = Path(directory).resolve()
        sd = root / "sd"
        sd.mkdir()
        port = choose_ports()
        script = ("0:WAIT:Entering activity: Home;200:TAP:180,490;"
                  "0:WAIT:SCREEN:.*Create Hotspot;200:TAP:180,290;120000:QUIT")
        url = f"http://127.0.0.1:{port}/api/settings"
        with (root / "simulator.log").open("w") as log:
            process = subprocess.Popen([str(PROGRAM)], cwd=ROOT, env=simulator_env(sd, port, script),
                                       stdout=log, stderr=subprocess.STDOUT)
            try:
                deadline = time.monotonic() + 25
                while True:
                    try:
                        status, body = request(url + "?keys=diagnosticsEnabled")
                        break
                    except (OSError, urllib.error.URLError):
                        if process.poll() is not None or time.monotonic() >= deadline:
                            raise RuntimeError("Simulator web API did not start")
                        time.sleep(0.1)
                settings = json.loads(body)
                assert status == 200 and len(settings) == 1
                assert settings[0]["category"] == "Developer" and settings[0]["value"] == 0
                status, _ = request(url, {"diagnosticsEnabled": 1})
                assert status == 200
                config = sd / ".crosspoint"
                previous = (config / "settings.json").read_bytes()
                assert json.loads(previous)["diagnosticsEnabled"] == 1

                config.rename(sd / ".crosspoint.saved")
                config.write_text("block the settings directory")
                status, body = request(url, {"diagnosticsEnabled": 0, "showHiddenFiles": 1})
                assert status == 500 and "other changes" in body
                status, body = request(url + "?keys=diagnosticsEnabled,showHiddenFiles")
                values = {item["key"]: item["value"] for item in json.loads(body)}
                assert status == 200 and values == {"diagnosticsEnabled": 1, "showHiddenFiles": 1}
                assert (sd / ".crosspoint.saved/settings.json").read_bytes() == previous
            finally:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)
    print("PASS Picco web diagnostics: category, persistence and save-failure rollback")


if __name__ == "__main__":
    main()
