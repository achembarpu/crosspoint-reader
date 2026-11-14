#!/usr/bin/env python3
"""Check quick-resume frames are complete and never reuse stale output."""

import json
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

from smoke import PROGRAM, ROOT, run_scenario


def verify_failed_removal_wake(root: Path) -> None:
    sd = root / "remove-fails" / "sd"
    config = sd / ".crosspoint"
    config.mkdir(parents=True)
    (config / "settings.json").write_text(json.dumps({"sleepScreen": 6}))
    (config / "state.json").write_text(json.dumps({"showBootScreen": False}))
    (config / ".image-cache-v3").write_text("crosspoint-image-cache-v3")
    frame = config / "sleep_frame.bin"
    frame.write_bytes(b"x" * (480 * 800 // 8))
    config.chmod(0o500)
    try:
        try:
            (config / ".write-probe").write_bytes(b"")
        except PermissionError:
            pass
        else:
            raise AssertionError("failed to make cache read-only")
        env = {key: value for key, value in os.environ.items() if not key.startswith("CROSSPOINT_SIM_")}
        env.update(SDL_VIDEODRIVER="dummy", CROSSPOINT_SIM_SD=str(sd), CROSSPOINT_SIM_SCREEN_TEXT="1",
                   CROSSPOINT_SIM_WAIT_TIMEOUT_MS="15000",
                   CROSSPOINT_SIM_INPUT_SCRIPT="0:WAIT:Entering activity: Home;400:SLEEP;"
                                               "0:WAIT:Failed to remove stale sleep frame;500:POWER:100",
                   CROSSPOINT_SIM_INPUT_SCRIPT_AFTER_WAKE="0:WAIT:No current sleep frame;500:QUIT")
        result = subprocess.run([str(PROGRAM)], cwd=ROOT, env=env, text=True, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=45, check=False)
        assert result.returncode == 0, result.stdout
        assert "Failed to remove stale sleep frame" in result.stdout
        assert "No current sleep frame; using safe refresh" in result.stdout
        assert frame.read_bytes() == b"x" * (480 * 800 // 8)
    finally:
        config.chmod(0o700)


def main() -> None:
    root = Path(tempfile.mkdtemp(prefix="picco-quick-frame-", dir="/private/tmp"))
    try:
        for blocked in (False, True):
            name = "blocked" if blocked else "normal"
            config = root / name / "sd/.crosspoint"
            config.mkdir(parents=True)
            (config / "settings.json").write_text(json.dumps({"sleepScreen": 6}))
            (config / ".image-cache-v3").write_text("crosspoint-image-cache-v3")
            (config / "sleep_frame.bin").write_bytes(b"stale frame")
            if blocked:
                (config / "sleep_frame.bin.tmp").mkdir()
                (config / "sleep_frame.bin.tmp/keep").write_bytes(b"user data")
            run_scenario(root, name, ["0:WAIT:Entering activity: Home", "400:SLEEP",
                                      "0:WAIT:Entering deep sleep", "1000:QUIT"], [], [])
            frame = config / "sleep_frame.bin"
            if blocked:
                assert not frame.exists(), "stale or incomplete frame survived"
                assert (config / "sleep_frame.bin.tmp/keep").read_bytes() == b"user data"
            else:
                assert frame.stat().st_size == 480 * 800 // 8
                assert not (config / "sleep_frame.bin.tmp").exists()
        verify_failed_removal_wake(root)
        print("PASS quick-resume publication, failed staging and failed-removal wake")
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    main()
