#!/usr/bin/env python3
"""Exercise a section read failure on an actual cached EPUB page turn."""

import os
from pathlib import Path

from section_fixture import published_section

from progress_fixture import read_saved_progress, seed_legacy_progress
import re
import subprocess
import tempfile
import time

import smoke


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="section-turn-failure-", dir=smoke.ARTIFACTS))
    name = "reader"
    enter = ["0:WAIT:Entering activity: Home", "200:TAP:180,345",
             "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
             "0:WAIT:SCREEN:.*sample", "200:TAP:150,140"]
    smoke.run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*1/5", "400:DOWN",
                                           "0:WAIT:SCREEN:.*2/5", "400:QUIT"],
                       [r"SCREEN:.*2/5"], [])
    output = root / name
    sd = output / "sd"
    caches = list((sd / ".crosspoint").glob("epub_*"))
    if len(caches) != 1:
        raise RuntimeError(f"expected one cache, got {caches}")
    section = published_section(caches[0], 0)
    progress = caches[0] / "progress.bin"
    seed_legacy_progress(progress, bytes(10))
    mode = section.stat().st_mode & 0o777
    env = {k: v for k, v in os.environ.items() if not k.startswith("CROSSPOINT_SIM_")}
    # Constrained contiguous heap prevents speculative preparation. This test
    # checks a real foreground read failure rather than a previously loaded page.
    env.update(SDL_VIDEODRIVER="dummy", CROSSPOINT_SIM_SD=str(sd), CROSSPOINT_SIM_SCREEN_TEXT="1",
               CROSSPOINT_SIM_MAX_ALLOC_HEAP="15000", CROSSPOINT_SIM_WAIT_TIMEOUT_MS="15000",
               CROSSPOINT_SIM_INPUT_SCRIPT=";".join(enter + ["0:WAIT:SCREEN:.*1/5", "4000:DOWN",
                                                             "0:WAIT:SCREEN:.*Page load error", "400:QUIT"]))
    logfile = output / "page-turn-failure.log"
    program = Path(os.environ.get("XPOINT_TEST_SIMULATOR", str(smoke.PROGRAM)))
    before_section = before_progress = None
    proc = None
    try:
        with logfile.open("w") as log:
            proc = subprocess.Popen([str(program)], cwd=smoke.ROOT, env=env, stdout=log, stderr=subprocess.STDOUT)
            deadline = time.monotonic() + 20
            while time.monotonic() < deadline:
                contents = logfile.read_text()
                if re.search(r"SCREEN:.*1/5", contents) and "Rendered page in" in contents:
                    time.sleep(0.3)  # Let the successful first-page progress save complete.
                    before_section, before_progress = section.read_bytes(), read_saved_progress(progress)
                    section.chmod(0)
                    if os.access(section, os.R_OK):
                        raise RuntimeError("host permits reading mode-000 files; fault not injected")
                    break
                if proc.poll() is not None:
                    raise RuntimeError(f"simulator exited before page 1; see {logfile}")
                time.sleep(0.05)
            else:
                raise RuntimeError(f"simulator did not display page 1; see {logfile}")
            if proc.wait(timeout=25):
                raise RuntimeError(f"page read failure was not handled; see {logfile}")
    finally:
        if proc and proc.poll() is None:
            proc.kill()
            proc.wait()
        if section.exists():
            section.chmod(mode)
    if not section.exists() or section.read_bytes() != before_section or read_saved_progress(progress) != before_progress:
        raise RuntimeError("failed page turn changed the section cache or saved progress")
    smoke.run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*1/5", "400:DOWN",
                                           "0:WAIT:SCREEN:.*2/5", "400:QUIT"],
                       [r"SCREEN:.*2/5"], [])
    print(f"PASS section page-turn failure and retry: {root}")


if __name__ == "__main__":
    if os.environ.get("XPOINT_TEST_SIMULATOR"):
        smoke.PROGRAM = Path(os.environ["XPOINT_TEST_SIMULATOR"])
    main()
