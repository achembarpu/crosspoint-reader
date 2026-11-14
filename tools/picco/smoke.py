#!/usr/bin/env python3
"""Run repeatable Picco simulator scenarios with isolated SD cards."""

import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
PROGRAM = ROOT / ".pio/build/simulator_picco/program"
FIXTURE = ROOT / "test/epubs/test_reader_menu_progress.epub"
ARTIFACTS = ROOT / ".cache/picco-tests"


def run_scenario(root: Path, name: str, steps: list[str], checks: list[str], shots: list[str],
                 fixture: Path = FIXTURE) -> None:
    output = root / name
    sd = output / "sd"
    (sd / "books").mkdir(parents=True, exist_ok=True)
    shutil.copyfile(fixture, sd / "books/sample.epub")
    routes = output / "routes.json"
    routes.write_text(json.dumps({"unmatched": "fail", "routes": []}))

    env = {key: value for key, value in os.environ.items() if not key.startswith("CROSSPOINT_SIM_")}
    env.update(
        SDL_VIDEODRIVER="dummy",
        CROSSPOINT_SIM_SD=str(sd),
        CROSSPOINT_SIM_SCREEN_TEXT="1",
        CROSSPOINT_SIM_HTTP_ROUTES=str(routes),
        CROSSPOINT_SIM_WAIT_TIMEOUT_MS="15000",
        CROSSPOINT_SIM_INPUT_SCRIPT=";".join(step.replace("{output}", str(output)) for step in steps),
    )
    try:
        result = subprocess.run([str(PROGRAM)], cwd=ROOT, env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, timeout=60, check=False)
    except subprocess.TimeoutExpired as exc:
        (output / "simulator.log").write_bytes(exc.stdout or b"")
        raise RuntimeError(f"{name}: simulator timed out; artifacts: {output}") from exc
    (output / "simulator.log").write_text(result.stdout)
    if result.returncode:
        raise RuntimeError(f"{name}: simulator exited {result.returncode}; artifacts: {output}")
    for pattern in checks:
        if not re.search(pattern, result.stdout):
            raise RuntimeError(f"{name}: missing {pattern!r}; artifacts: {output}")
    for shot in shots:
        screenshot = output / shot
        if not screenshot.is_file():
            raise RuntimeError(f"{name}: missing {shot}; artifacts: {output}")
        with Image.open(screenshot) as image:
            image.save(screenshot.with_suffix(".png"))
    print(f"PASS {name}: {output}")


def main() -> None:
    if not PROGRAM.exists():
        sys.exit("Simulator not built; run mise run build-sim first")
    ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="run-", dir=ARTIFACTS))
    print(f"Artifacts: {root}", flush=True)
    run_scenario(root, "reading", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*1/5", "1000:SHOT:{output}/page-1.bmp", "1400:DOWN",
        "0:WAIT:SCREEN:.*2/5", "300:SHOT:{output}/page-2.bmp", "600:QUIT",
    ], [r"Device: picco", r"SCREEN:.*Browse Files", r"SCREEN:.*1/5", r"SCREEN:.*2/5", r"Progress saved:.*page=1"],
        ["page-1.bmp", "page-2.bmp"])
    if "Idle prewarm:" in (root / "reading/simulator.log").read_text():
        raise RuntimeError("built-in fonts unexpectedly prewarmed a discarded next page")
    run_scenario(root, "settings-switch", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,560",
        "0:WAIT:SCREEN:.*Settings.*Controls", "300:SHOT:{output}/settings.bmp",
        "500:SWITCH_ON", "800:SWITCH_OFF", "1200:QUIT",
    ], [r"Entering activity: SettingsList", r"Slide switch on", r"Slide switch off"],
        ["settings.bmp"])
    run_scenario(root, "backup-instructions", [
        "0:WAIT:Entering activity: Home", "200:TAP:180,560",
        "0:WAIT:SCREEN:.*Settings.*Controls", "200:TAP:160,140",
        "0:WAIT:SCREEN:.*Prepare USB backup", "200:TAP:180,450",
        "0:WAIT:SCREEN:.*This screen does not confirm download",
        "300:SHOT:{output}/backup.bmp", "400:TAP:25,60",
        "0:WAIT:SCREEN:.*USB diagnostics.*Prepare USB backup", "500:QUIT",
    ], [r"Entering activity: PiccoBackup", r"SCREEN:.*docs/picco-backup-recovery",
        r"SCREEN:.*does not confirm download"], ["backup.bmp"])
    # Reopen the same simulated card to verify both persistence and UI control.
    settings_steps = [
        "0:WAIT:Entering activity: Home", "200:TAP:180,560",
        "0:WAIT:SCREEN:.*Settings.*Controls", "200:TAP:160,140",
        "0:WAIT:SCREEN:.*USB diagnostics", "200:TAP:180,325", "1000:QUIT",
    ]
    for expected in (1, 0):
        run_scenario(root, "diagnostics-setting", settings_steps, [], [])
        settings = json.loads((root / "diagnostics-setting/sd/.crosspoint/settings.json").read_text())
        if settings.get("diagnosticsEnabled") != expected:
            raise RuntimeError(f"diagnostics setting was not saved as {expected}")


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError) as error:
        sys.exit(str(error))
