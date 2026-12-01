#!/usr/bin/env python3
"""Check that speculative TrueType work waits until the reader is idle."""

import json
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

import smoke


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="idle-prewarm-", dir=smoke.ARTIFACTS))
    enter = ["0:WAIT:Entering activity: Home", "200:TAP:180,345", "0:WAIT:SCREEN:.*SD card.*books",
             "200:TAP:150,140", "0:WAIT:SCREEN:.*sample", "200:TAP:150,140", "0:WAIT:Rendered page in"]
    toolbar = ["50:SWIPE:240,790,240,570,120", "0:WAIT:SCREEN:.*Contents.*Text.*More"]

    def run(name: str, steps: list[str]) -> str:
        output = root / name
        sd = output / "sd"
        (sd / "books").mkdir(parents=True)
        (sd / ".crosspoint").mkdir()
        fonts = sd / ".fonts/PrewarmProbe"
        fonts.mkdir(parents=True)
        shutil.copyfile(smoke.FIXTURE, sd / "books/sample.epub")
        source = smoke.ROOT / "lib/EpdFont/builtinFonts/source/NotoSans"
        for font in source.glob("*.ttf"):
            shutil.copyfile(font, fonts / font.name)
        (sd / ".crosspoint/settings.json").write_text(json.dumps({"sdFontFamilyName": "PrewarmProbe", "fontSize": 14}))
        env = {key: value for key, value in os.environ.items() if not key.startswith("CROSSPOINT_SIM_")}
        env.update(SDL_VIDEODRIVER="dummy", CROSSPOINT_SIM_SD=str(sd), CROSSPOINT_SIM_SCREEN_TEXT="1",
                   CROSSPOINT_SIM_FREE_HEAP="70000", CROSSPOINT_SIM_WAIT_TIMEOUT_MS="15000",
                   CROSSPOINT_SIM_INPUT_SCRIPT=";".join(steps))
        result = subprocess.run([str(smoke.PROGRAM)], cwd=smoke.ROOT, env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, text=True, timeout=60, check=False)
        (output / "simulator.log").write_text(result.stdout)
        if result.returncode or "Loaded TTF font: PrewarmProbe" not in result.stdout:
            raise RuntimeError(f"{name}: simulator or font load failed; see {output}")
        return result.stdout

    panel = run("panel", enter + toolbar + ["2500:QUIT"])
    assert "Idle prewarm:" not in panel
    held = run("held", enter + ["50:DOWN:1800", "1000:QUIT"])
    assert "Idle prewarm:" not in held
    released = run("released", enter + ["50:DOWN:800", "0:WAIT:SCREEN:.*2/[0-9]+",
                                        "0:WAIT:Idle prewarm: page 2", "400:QUIT"])
    assert "Idle prewarm: page 1" not in released
    assert "Idle prewarm: page 2" in released
    release_action = run("release-action", enter + ["50:ENTER:800",
                                                     "0:WAIT:SCREEN:.*Contents.*Text.*More", "1200:QUIT"])
    assert "Idle prewarm:" not in release_action
    closed = run("closed", enter + toolbar + ["500:TAP:240,100", "0:WAIT:Idle prewarm: page 1", "400:QUIT"])
    assert "Idle prewarm: page 1" in closed
    idle = run("idle", enter + ["0:WAIT:Idle prewarm: page 1", "400:QUIT"])
    assert "Idle prewarm: page 1" in idle
    backward = run("backward", enter + ["300:DOWN", "0:WAIT:SCREEN:.*2/[0-9]+", "300:DOWN",
                                         "0:WAIT:SCREEN:.*3/[0-9]+", "300:UP",
                                         "0:WAIT:SCREEN:.*2/[0-9]+", "0:WAIT:Idle prewarm: page 0", "400:QUIT"])
    assert "Idle prewarm: page 0" in backward
    print(f"PASS idle font prewarm waits for the reader panel: {root}")


if __name__ == "__main__":
    main()
