#!/usr/bin/env python3
"""Exercise the Picco page raster cache in the simulator."""

import json
import os
from pathlib import Path

from section_fixture import published_section

from progress_fixture import read_saved_progress, seed_legacy_progress
import re
import shutil
import subprocess
import tempfile
import time
import zipfile

import smoke


def main() -> None:
    if os.environ.get("XPOINT_TEST_SIMULATOR"):
        smoke.PROGRAM = Path(os.environ["XPOINT_TEST_SIMULATOR"])
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="raster-prototype-", dir=smoke.ARTIFACTS))
    os.environ["CROSSPOINT_RASTER_VERIFY"] = "1"
    enter = ["0:WAIT:Entering activity: Home", "200:TAP:180,345",
             "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
             "0:WAIT:SCREEN:.*sample", "200:TAP:150,140", "0:WAIT:SCREEN:.*1/5"]
    turns = enter + ["1000:SHOT:{output}/first.bmp", "1700:DOWN", "0:WAIT:SCREEN:.*2/5",
                     "400:SHOT:{output}/forward.bmp", "1000:UP", "0:WAIT:SCREEN:.*1/5",
                     "400:SHOT:{output}/back.bmp", "1000:DOWN", "0:WAIT:SCREEN:.*2/5",
                     "400:SHOT:{output}/again.bmp", "600:QUIT"]
    shots = ["first.bmp", "forward.bmp", "back.bmp", "again.bmp"]
    smoke.run_scenario(root, "turns", turns, [], shots)
    out = root / "turns"
    log = (out / "simulator.log").read_text()
    hits = re.findall(r"Page raster: hit page=(\d+)", log)
    if hits != ["1", "0", "1"]:
        raise RuntimeError(f"expected prepared forward, back and repeated-forward hits; got {hits}")
    if os.environ.get("XPOINT_NO_STRIPS") and log.count("Page raster: hit full-plane render=") != 3:
        raise RuntimeError("expected all grayscale hits to use full-plane uploads")
    if "Page raster: reused prepared page=1" not in log:
        raise RuntimeError("forward turn reread a prepared page instead of reusing it")
    for left, right in (("first.bmp", "back.bmp"), ("forward.bmp", "again.bmp")):
        if (out / left).read_bytes() != (out / right).read_bytes():
            raise RuntimeError(f"revisited page changed pixels: {left} vs {right}")
    checks = re.findall(r"Page raster: verify (?:bw|gray plane=\d+) different=(\d+)", log)
    if len(checks) != 9 or any(value != "0" for value in checks):
        raise RuntimeError(f"cached planes differ from direct rendering: {checks}")

    # With runtime caching enabled, completed text pages only need their offsets.
    # Disable the pixel-comparison mode, which intentionally decodes the source page.
    del os.environ["CROSSPOINT_RASTER_VERIFY"]
    try:
        smoke.run_scenario(root, "text-cache-hit", turns, [], shots)
    finally:
        os.environ["CROSSPOINT_RASTER_VERIFY"] = "1"
    text_hit = root / "text-cache-hit"
    text_log = (text_hit / "simulator.log").read_text()
    if re.findall(r"Page raster: reused text offset page=(\d+)", text_log) != ["1", "0", "1"]:
        raise RuntimeError("expected completed text pages to reuse the saved offset")
    if text_log.count("foreground_load=") != 1:
        raise RuntimeError("completed text pages reread the section cache")
    cache, = (text_hit / "sd/.crosspoint").glob("epub_*")
    old_cache, = (root / "turns/sd/.crosspoint").glob("epub_*")
    if read_saved_progress(cache / "progress.bin") != read_saved_progress(old_cache / "progress.bin"):
        raise RuntimeError("raster-only revisit changed saved progress")
    for name in shots:
        if (text_hit / name).read_bytes() != (root / "turns" / name).read_bytes():
            raise RuntimeError(f"raster-only revisit changed pixels: {name}")

    # A monochrome page has one cached plane; do not read absent gray planes.
    mono_sd = root / "monochrome/sd/.crosspoint"
    mono_sd.mkdir(parents=True)
    (mono_sd / "settings.json").write_text(json.dumps({"textAntiAliasing": 0}))
    smoke.run_scenario(root, "monochrome", turns, [], shots)
    mono = root / "monochrome"
    mono_log = (mono / "simulator.log").read_text()
    if re.findall(r"Page raster: hit page=(\d+)", mono_log) != ["1", "0", "1"]:
        raise RuntimeError("monochrome next/back/revisit missed the raster cache")
    if mono_log.count("Page raster: verify bw different=0") != 3 or "verify gray plane=" in mono_log:
        raise RuntimeError("monochrome cached planes did not match direct rendering")
    for left, right in (("first.bmp", "back.bmp"), ("forward.bmp", "again.bmp")):
        if (mono / left).read_bytes() != (mono / right).read_bytes():
            raise RuntimeError(f"monochrome revisited page changed pixels: {left} vs {right}")

    early = enter + ["0:WAIT:Page raster: begin page=1 current=0", "0:DOWN",
                     "0:WAIT:SCREEN:.*2/5", "0:WAIT:Page raster: begin page=2 current=1", "500:QUIT"]
    smoke.run_scenario(root, "early", early, [], [])
    early_log = (root / "early/simulator.log").read_text()
    if "Page raster: reused pending page=1" not in early_log:
        raise RuntimeError("early turn reread the already decoded page")
    if early_log.count("foreground_load=") != 1:
        raise RuntimeError("early turn performed a second foreground SD load")

    # Global light-panel navigation also pushes the reader underneath a child.
    panel = enter + ["0:WAIT:Page raster: ready page=1", "600:SWIPE:240,2,240,280,250",
                     "0:WAIT:Entering activity: FrontlightPanel", "500:TAP:240,740",
                     "0:WAIT:Exiting activity: FrontlightPanel", "0:WAIT:Page raster: ready page=1",
                     "400:DOWN", "0:WAIT:SCREEN:.*2/5", "400:QUIT"]
    smoke.run_scenario(root, "panel", panel, [r"SCREEN:.*2/5"], [])
    panel_log = (root / "panel/simulator.log").read_text()
    if "Page raster: released for child activity" not in panel_log:
        raise RuntimeError("reader retained its raster cache under the light panel")

    # The prefetched Page owns its link/footnote metadata until the turn.
    linked = root / "linked.epub"
    with zipfile.ZipFile(smoke.FIXTURE) as source, zipfile.ZipFile(linked, "w") as output:
        for info in source.infolist():
            contents = source.read(info.filename)
            if info.filename == "OEBPS/chapter0.xhtml":
                text = contents.decode().replace('. ', '. <a href="#note">1</a> ')
                text = text.replace('</body>', '<p id="note">Footnote target</p></body>')
                contents = text.encode()
            output.writestr(info, contents)
    linked_sd = root / "linked" / "sd"
    (linked_sd / ".crosspoint").mkdir(parents=True)
    (linked_sd / ".crosspoint/settings.json").write_text(json.dumps({"readerMenuStyle": 0}))
    link_steps = enter[:-1] + ["0:WAIT:Rendered page in", "0:WAIT:Page raster: ready page=1", "600:DOWN",
                               "0:WAIT:Page raster: reused prepared page=1", "1100:TAP:240,400",
                               "1800:TAP:400,740",
                               "0:WAIT:SCREEN:.*Footnotes", "400:QUIT"]
    smoke.run_scenario(root, "linked", link_steps, [r"SCREEN:.*Footnotes"], [], linked)
    linked_log = (root / "linked/simulator.log").read_text()
    if "Page raster: reused prepared page=1" not in linked_log:
        raise RuntimeError("reader did not reuse the prepared page containing the footnotes")

    # With little internal heap, skip raster prefetch.
    # The requested turn must use the ordinary foreground path.
    low = root / "low-memory"
    sd = low / "sd"
    (sd / "books").mkdir(parents=True)
    shutil.copyfile(smoke.FIXTURE, sd / "books/sample.epub")
    routes = low / "routes.json"
    routes.write_text(json.dumps({"unmatched": "fail", "routes": []}))
    low_steps = enter + ["1500:DOWN", "0:WAIT:SCREEN:.*2/5", "400:QUIT"]
    env = {key: value for key, value in os.environ.items() if not key.startswith("CROSSPOINT_SIM_")}
    env.update(SDL_VIDEODRIVER="dummy", CROSSPOINT_SIM_SD=str(sd), CROSSPOINT_SIM_SCREEN_TEXT="1",
               CROSSPOINT_SIM_HTTP_ROUTES=str(routes), CROSSPOINT_SIM_FREE_HEAP="70000",
               CROSSPOINT_SIM_WAIT_TIMEOUT_MS="15000", CROSSPOINT_SIM_INPUT_SCRIPT=";".join(low_steps))
    result = subprocess.run([str(smoke.PROGRAM)], cwd=smoke.ROOT, env=env, capture_output=True,
                            text=True, timeout=45, check=False)
    low_log = result.stdout + result.stderr
    (low / "simulator.log").write_text(low_log)
    if result.returncode or "SCREEN:" not in low_log:
        raise RuntimeError(f"low-memory turn failed (exit={result.returncode}); see {low}")
    if "Page raster: begin page=" in low_log or low_log.count("foreground_load=") < 2:
        raise RuntimeError("low-memory reader unexpectedly began raster prefetch")

    settings = enter + ["1200:TAP:240,400", "2000:TAP:240,740", "2900:TAP:240,460",
                        "3700:TAP:240,450", "4900:SHOT:{output}/changed.bmp",
                        "5500:TAP:240,100", "6200:TAP:240,100", "7000:DOWN",
                        "8200:SHOT:{output}/next.bmp", "9000:QUIT"]
    smoke.run_scenario(root, "settings", settings, [], ["changed.bmp", "next.bmp"])
    out = root / "settings"
    log = (out / "simulator.log").read_text()
    actual = json.loads((out / "sd/.crosspoint/settings.json").read_text())
    if actual.get("fontSize") != 16 or log.count("Page raster: invalidated") < 2:
        raise RuntimeError("font change did not invalidate the raster cache")
    checks = re.findall(r"Page raster: verify (?:bw|gray plane=\d+) different=(\d+)", log)
    if not checks or any(value != "0" for value in checks):
        raise RuntimeError(f"reflowed page differs from direct rendering: {checks}")
    # Rendered planes must match the regular path in all reader orientations
    # and in inverted mode, not just the default screen configuration.
    for name, display_settings in [(f"orientation-{i}", {"orientation": i}) for i in range(4)] + [
            ("inverted", {"screenInverted": 1})]:
        settings_dir = root / name / "sd/.crosspoint"
        settings_dir.mkdir(parents=True)
        (settings_dir / "settings.json").write_text(json.dumps(display_settings))
        turn = "UP" if display_settings.get("orientation") == 2 else "DOWN"
        steps = enter[:-1] + ["0:WAIT:Rendered page in", "0:WAIT:Page raster: ready page=1",
                              f"500:{turn}", "0:WAIT:Page raster: hit page=1", "400:QUIT"]
        smoke.run_scenario(root, name, steps, [], [])
        display_log = (root / name / "simulator.log").read_text()
        checks = re.findall(r"Page raster: verify (?:bw|gray plane=\d+) different=(\d+)", display_log)
        if len(checks) != 3 or any(value != "0" for value in checks):
            raise RuntimeError(f"{name}: cached planes differ from direct rendering: {checks}")

    # A previously prepared page can still be displayed when the section file
    # becomes unreadable. Its already-loaded source offset must save and resume.
    smoke.run_scenario(root, "cached-failure", enter + ["400:QUIT"], [], [])
    out = root / "cached-failure"
    sd = out / "sd"
    cache, = (sd / ".crosspoint").glob("epub_*")
    section = published_section(cache, 0)
    progress = cache / "progress.bin"
    seed_legacy_progress(progress, bytes(10))
    mode = section.stat().st_mode & 0o777
    steps = enter + ["0:WAIT:Page raster: ready page=1", "3000:DOWN", "0:WAIT:SCREEN:.*2/5", "400:QUIT"]
    env = {key: value for key, value in os.environ.items() if not key.startswith("CROSSPOINT_SIM_")}
    env.update(SDL_VIDEODRIVER="dummy", CROSSPOINT_SIM_SD=str(sd), CROSSPOINT_SIM_SCREEN_TEXT="1",
               CROSSPOINT_SIM_WAIT_TIMEOUT_MS="15000", CROSSPOINT_SIM_INPUT_SCRIPT=";".join(steps))
    logfile = out / "cached-failure.log"
    previous_progress = None
    original_section = None
    proc = None
    try:
        with logfile.open("w") as output:
            proc = subprocess.Popen([str(smoke.PROGRAM)], cwd=smoke.ROOT, env=env,
                                    stdout=output, stderr=subprocess.STDOUT)
            deadline = time.monotonic() + 20
            while time.monotonic() < deadline:
                text = logfile.read_text()
                if "Page raster: ready page=1" in text and "Progress saved:" in text:
                    previous_progress = read_saved_progress(progress)
                    original_section = section.read_bytes()
                    section.chmod(0)
                    if os.access(section, os.R_OK):
                        raise RuntimeError("host permits reading mode-000 files; fault was not injected")
                    break
                if proc.poll() is not None:
                    raise RuntimeError("reader exited before the page was prepared")
                time.sleep(0.02)
            else:
                raise RuntimeError("reader did not prepare the next page")
            if proc.wait(timeout=25):
                raise RuntimeError("prepared page did not display after section open failed")
    finally:
        if proc and proc.poll() is None:
            proc.kill()
            proc.wait()
        section.chmod(mode)
    log = logfile.read_text()
    if "Page raster: reused prepared page=1" not in log or "Progress saved:" not in log:
        raise RuntimeError("turn did not use and save the prepared page")
    if previous_progress is None or read_saved_progress(progress) == previous_progress or section.read_bytes() != original_section:
        raise RuntimeError("prepared turn did not preserve section and advance progress")
    smoke.run_scenario(root, "cached-failure", enter[:-1] + [enter[-1].replace("1/5", "2/5"), "400:QUIT"],
                       [r"SCREEN:.*2/5"], [])
    print("PASS raster cache backtracking, reflow, pixel planes and cached-read recovery")


if __name__ == "__main__":
    main()
