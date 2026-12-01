#!/usr/bin/env python3
"""Exercise plugin discovery and file access through the simulator HTTP server."""

import json
import shutil
import subprocess
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

import smoke
from test_transfer_e2e import choose_ports, simulator_env


def main() -> None:
    root = Path(tempfile.mkdtemp(prefix="plugin-browser-", dir="/private/tmp"))
    sd = root / "sd"
    config = sd / ".crosspoint"
    primary = config / "plugins"
    secondary = sd / "plugins"
    primary.mkdir(parents=True)
    secondary.mkdir()
    (config / "settings.json").write_text(json.dumps({"pluginsEnabled": 1, "pluginHubPromptHidden": 1}))

    def create(base: Path, name: str, files: dict[str, str]) -> Path:
        directory = base / name
        directory.mkdir()
        for filename, contents in files.items():
            (directory / filename).write_text(contents)
        return directory

    create(primary, "web", {"plugin.js": "window.fixturePlugin = true;",
                             "manifest.json": json.dumps({"title": 'Reader "Web"', "mount": "settings"})})
    create(primary, "native", {"device.json": json.dumps({"title": "Native Catalog", "version": "1.2.3"})})
    create(primary, "quarantine", {"plugin.js": "bad", ".installing": "pending"})
    create(primary, "duplicate", {"manifest.json": '{"title":"First root"}'})
    create(secondary, "duplicate", {"manifest.json": '{"title":"Second root"}'})
    create(primary, "shadowed", {})
    create(secondary, "shadowed", {"plugin.js": "should not be listed"})
    create(primary, "malformed", {"plugin.js": "ok", "manifest.json": '{"title":'})
    create(primary, "oversize", {"plugin.js": "ok", "manifest.json": "x" * (64 * 1024 + 1)})
    unreadable = create(primary, "unreadable", {"plugin.js": "ok"})
    (unreadable / "device.json").mkdir()
    port = choose_ports()
    script = ("0:WAIT:Entering activity: Home;200:TAP:180,562;"
              "0:WAIT:SCREEN:.*Create Hotspot;200:TAP:180,290;120000:QUIT")
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    base = f"http://127.0.0.1:{port}"

    def request(path: str):
        try:
            with opener.open(base + path, timeout=15) as response:
                return response.status, response.read(), response.headers
        except urllib.error.HTTPError as error:
            return error.code, error.read(), error.headers

    log_path = root / "simulator.log"
    try:
        with log_path.open("w") as log:
            process = subprocess.Popen([str(smoke.PROGRAM)], cwd=smoke.ROOT,
                                       env=simulator_env(sd, port, script), stdout=log, stderr=log)
            try:
                deadline = time.monotonic() + 30
                while True:
                    assert process.poll() is None, "simulator exited before HTTP startup"
                    try:
                        status, _, _ = request("/api/status")
                        if status == 200:
                            break
                    except (OSError, urllib.error.URLError):
                        pass
                    assert time.monotonic() < deadline, "HTTP startup timed out"
                    time.sleep(0.1)
                status, body, _ = request("/api/plugins")
                assert status == 200, (status, body)
                plugins = {item["name"]: item for item in json.loads(body)}
                assert set(plugins) == {"web", "native", "duplicate", "malformed", "oversize", "unreadable"}, plugins
                assert plugins["web"]["title"] == 'Reader "Web"' and plugins["web"]["hasPluginJs"] is True
                assert plugins["native"]["title"] == "Native Catalog" and plugins["native"]["hasPluginJs"] is False
                assert plugins["duplicate"]["title"] == "First root"
                for name in ("malformed", "oversize", "unreadable"):
                    assert plugins[name]["title"] == name
                status, body, _ = request("/plugin?name=web&file=plugin.js")
                assert status == 200 and body == b"window.fixturePlugin = true;"
                for name in ("quarantine", "shadowed"):
                    status, _, _ = request(f"/plugin?name={name}&file=plugin.js")
                    assert status == 404
            finally:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
            settings = json.loads((config / "settings.json").read_text())
            settings["pluginsEnabled"] = 0
            (config / "settings.json").write_text(json.dumps(settings))
            port = choose_ports()
            base = f"http://127.0.0.1:{port}"
            disabled_script = script.replace("TAP:180,562", "TAP:180,490")
            process = subprocess.Popen([str(smoke.PROGRAM)], cwd=smoke.ROOT,
                                       env=simulator_env(sd, port, disabled_script), stdout=log, stderr=log)
            try:
                deadline = time.monotonic() + 30
                while True:
                    assert process.poll() is None, "disabled simulator exited before HTTP startup"
                    try:
                        status, body, _ = request("/api/plugins")
                        if status == 200:
                            break
                    except (OSError, urllib.error.URLError):
                        pass
                    assert time.monotonic() < deadline, "disabled HTTP startup timed out"
                    time.sleep(0.1)
                assert json.loads(body) == []
                status, _, _ = request("/plugin?name=web&file=plugin.js")
                assert status == 404 and (primary / "web/plugin.js").is_file()
            finally:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
        shutil.rmtree(root)
        print("PASS streamed plugin discovery and file access")
    except Exception:
        print(f"Artifacts retained: {root}", flush=True)
        raise


if __name__ == "__main__":
    main()
