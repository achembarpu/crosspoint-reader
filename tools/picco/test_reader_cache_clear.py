#!/usr/bin/env python3
"""A reader cache clear must preserve saved state when progress cannot be saved."""

import io
import os
import json
from pathlib import Path

from section_fixture import published_section

from progress_fixture import active_progress_file, read_saved_progress, seed_legacy_progress
import re
import shutil
import subprocess
import tempfile
import time
import zipfile

from PIL import Image, ImageDraw

import smoke


def run_case(root: Path, case: str) -> None:
    name = case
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
        raise RuntimeError(f"expected one book cache, got {caches}")
    cache = caches[0]
    progress = cache / "progress.bin"
    # A foreign oversized file at the peer slot makes the pair unavailable.
    temp = cache / ("progress.1" if active_progress_file(progress).name == "progress.0" else "progress.0")
    section = published_section(cache, 0)
    book = cache / "book.bin"
    original_mode = cache.stat().st_mode & 0o777
    steps = enter + [
        "0:WAIT:SCREEN:.*2/5", "1500:TAP:240,400", "2300:TAP:400,740",
        "0:WAIT:SCREEN:.*More.*1/3", "500:SWIPE:200,680,200,475,300",
        "0:WAIT:SCREEN:.*More.*2/3", "500:SWIPE:200,680,200,475,300",
        "0:WAIT:SCREEN:.*More.*3/3.*Delete Book Cache.*Find in book",
    ]
    error = "Could not save" if case == "temp" else "Failed to clear cache"
    steps += ["500:TAP:100,532", f"0:WAIT:SCREEN:.*{error}"]
    if case == "temp":
        steps += ["400:QUIT"]
    else:
        # Dismissing the error outside its dialog must leave the reader safely.
        steps += ["500:TAP:10,10", "0:WAIT:Entering activity: Home", "400:QUIT"]
    env = {k: v for k, v in os.environ.items() if not k.startswith("CROSSPOINT_SIM_")}
    env.update(SDL_VIDEODRIVER="dummy", CROSSPOINT_SIM_SD=str(sd), CROSSPOINT_SIM_SCREEN_TEXT="1",
               CROSSPOINT_SIM_WAIT_TIMEOUT_MS="15000", CROSSPOINT_SIM_INPUT_SCRIPT=";".join(steps))
    logfile = output / f"{case}.log"
    before = None
    proc = None
    try:
        with logfile.open("w") as log:
            proc = subprocess.Popen([str(smoke.PROGRAM)], cwd=smoke.ROOT, env=env, stdout=log,
                                    stderr=subprocess.STDOUT)
            deadline = time.monotonic() + 20
            while time.monotonic() < deadline:
                text = logfile.read_text()
                if re.search(r"SCREEN:.*2/5", text) and "Rendered page in" in text:
                    time.sleep(0.3)
                    before = (read_saved_progress(progress), section.read_bytes(), book.read_bytes())
                    if case == "temp":
                        temp.write_bytes(b"recoverable saved position" * 2)
                    else:
                        cache.chmod(0o500)
                        probe = cache / ".write-probe"
                        try:
                            fd = os.open(probe, os.O_CREAT | os.O_EXCL | os.O_WRONLY, 0o600)
                        except PermissionError:
                            pass
                        else:
                            os.close(fd)
                            cache.chmod(original_mode)
                            probe.unlink()
                            raise RuntimeError("cache directory is still writable; fault was not injected")
                    break
                if proc.poll() is not None:
                    raise RuntimeError(f"reader exited before page 2; see {logfile}")
                time.sleep(0.05)
            else:
                raise RuntimeError(f"reader did not show page 2; see {logfile}")
            if proc.wait(timeout=30):
                raise RuntimeError(f"failed save did not stop cache clear; see {logfile}")
    finally:
        if proc and proc.poll() is None:
            proc.kill()
            proc.wait()
        cache.chmod(original_mode)
    if before is None or not active_progress_file(progress).exists() or read_saved_progress(progress) != before[0]:
        raise RuntimeError("failed cache clear changed saved progress")
    if case == "temp":
        if not section.exists() or not book.exists() or (section.read_bytes(), book.read_bytes()) != before[1:]:
            raise RuntimeError("ambiguous progress allowed cache invalidation")
        if not temp.exists() or temp.read_bytes() != b"recoverable saved position" * 2:
            raise RuntimeError("existing temporary progress was changed")
        temp.unlink()  # The test created this sentinel, after the checks above.
    smoke.run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*2/5", "400:QUIT"],
                       [r"SCREEN:.*2/5"], [])


def main() -> None:
    if os.environ.get("XPOINT_TEST_SIMULATOR"):
        smoke.PROGRAM = Path(os.environ["XPOINT_TEST_SIMULATOR"])
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="reader-cache-clear-", dir=smoke.ARTIFACTS))
    for case in ("temp", "readonly"):
        run_case(root, case)
    name = "success"
    enter = ["0:WAIT:Entering activity: Home", "200:TAP:180,345",
             "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
             "0:WAIT:SCREEN:.*sample", "200:TAP:150,140"]
    smoke.run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*1/5", "400:DOWN",
                                           "0:WAIT:SCREEN:.*2/5", "400:QUIT"],
                       [r"SCREEN:.*2/5"], [])
    cache, = (root / name / "sd/.crosspoint").glob("epub_*")
    progress = cache / "progress.bin"
    assert active_progress_file(progress).exists() and published_section(cache, 0).exists()
    saved = read_saved_progress(progress)
    steps = enter + ["0:WAIT:SCREEN:.*2/5", "1500:TAP:240,400", "2300:TAP:400,740",
                     "0:WAIT:SCREEN:.*More.*Toggle Bookmark"]
    steps += [f"{n * 450}:DOWN" for n in range(1, 10)]
    steps += ["4600:ENTER", "0:WAIT:Entering activity: Home", "1000:QUIT"]
    smoke.run_scenario(root, name, steps, [r"Exiting activity: EpubReader"], [])
    if not active_progress_file(progress).exists() or read_saved_progress(progress) != saved or \
            (cache / "progress.bin.tmp").exists() or (cache / "css_rules.cache").exists():
        raise RuntimeError("successful cache clear did not preserve progress and invalidate the CSS generation")
    smoke.run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*2/5", "400:QUIT"],
                       [r"SCREEN:.*2/5"], [])

    # A page-only position without its old layout cannot identify a source
    # location. Preserve it and report unavailable instead of guessing.
    page_only = "page-only"
    smoke.run_scenario(root, page_only, enter + ["0:WAIT:SCREEN:.*1/5", "400:QUIT"], [], [])
    page_cache, = (root / page_only / "sd/.crosspoint").glob("epub_*")
    seed_legacy_progress(page_cache / "progress.bin", bytes([0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 2]))
    shutil.rmtree(page_cache / "sections")
    smoke.run_scenario(root, page_only, enter + ["0:WAIT:SCREEN:.*Saved progress needs.*attention", "400:QUIT"], [], [])
    if read_saved_progress(page_cache / "progress.bin") != bytes([0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 2]):
        raise RuntimeError("unresolvable page-only progress changed")

    # Cancelling Contents before clearing must preserve progress and exit metadata.
    sd = root / name / "sd"
    (sd / ".crosspoint/settings.json").write_text('{"readerMenuStyle":0,"pluginsEnabled":1}')
    plugin = sd / ".crosspoint/plugins/exit-test"
    plugin.mkdir(parents=True)
    (plugin / "device.json").write_text('{"events":{"reader.exit":{"url":"https://example.invalid/"}}}')
    before = read_saved_progress(progress)
    steps = enter + ["0:WAIT:SCREEN:.*2/5", "400:TAP:240,400", "1200:TAP:80,740",
                     "0:WAIT:SCREEN:.*Contents.*Long Chapter.*Closing", "600:TAP:100,100", "1200:TAP:400,740",
                     "0:WAIT:SCREEN:.*More.*Toggle Bookmark", "600:UP",
                     "0:WAIT:SCREEN:.*More.*Delete Book Cache.*Find in book", "600:TAP:100,532",
                     "0:WAIT:Entering activity: Home", "800:QUIT"]
    smoke.run_scenario(root, name, steps, [r"Exiting activity: EpubReader"], [])
    if read_saved_progress(progress) != before or (cache / "css_rules.cache").exists():
        raise RuntimeError("cache clear after cancelling chapter selection lost progress or did nothing")
    events = [json.loads(line) for line in (plugin / "events.jsonl").read_text().splitlines()]
    exit_event = next(event for event in events if event["e"] == "reader.exit")
    if int(exit_event["vars"]["percent"]) <= 0 or int(exit_event["vars"]["end_percent"]) <= 0:
        raise RuntimeError("reader exit lost book progress after cache clear")

    # Distinct image-only pages share the same visible-text offset. The page
    # number must break that tie when the section cache is rebuilt.
    fixture = root / "image-pages.epub"
    with zipfile.ZipFile(smoke.FIXTURE) as source, zipfile.ZipFile(fixture, "w", zipfile.ZIP_DEFLATED) as output:
        for item in source.infolist():
            data = source.read(item.filename)
            if item.filename == "OEBPS/chapter0.xhtml":
                data = ('<?xml version="1.0"?><html xmlns="http://www.w3.org/1999/xhtml"><body>' +
                        ''.join(f'<div><img src="image{n}.png" alt=""/></div>' for n in range(12)) +
                        '</body></html>').encode()
            if item.filename == "OEBPS/content.opf":
                entries = ''.join(f'<item id="img{n}" href="image{n}.png" media-type="image/png"/>'
                                  for n in range(12))
                data = data.replace(b"</manifest>", (entries + "</manifest>").encode())
            output.writestr(item, data)
        for n in range(12):
            image = Image.new("RGB", (360, 600), "white")
            draw = ImageDraw.Draw(image)
            draw.rectangle((30 + n * 4, 50, 300, 500), outline="black", width=5)
            draw.text((100, 100), str(n), fill="black")
            data = io.BytesIO()
            image.save(data, format="PNG")
            output.writestr(f"OEBPS/image{n}.png", data.getvalue())
    name = "images"
    steps = enter + ["0:WAIT:SCREEN:.*1/12"]
    steps += [f"{n * 450}:DOWN" for n in range(1, 10)]
    steps += ["0:WAIT:SCREEN:.*10/12", "400:QUIT"]
    smoke.run_scenario(root, name, steps, [r"SCREEN:.*10/12"], [], fixture)
    cache, = (root / name / "sd/.crosspoint").glob("epub_*")
    progress = cache / "progress.bin"
    saved = read_saved_progress(progress)
    steps = enter + ["0:WAIT:SCREEN:.*10/12", "1500:TAP:240,400", "2300:TAP:400,740",
                     "0:WAIT:SCREEN:.*More.*Toggle Bookmark"]
    steps += [f"{n * 450}:DOWN" for n in range(1, 10)]
    steps += ["4600:ENTER", "0:WAIT:Entering activity: Home", "1000:QUIT"]
    smoke.run_scenario(root, name, steps, [r"Exiting activity: EpubReader"], [], fixture)
    if read_saved_progress(progress) != saved:
        raise RuntimeError("image-page progress changed during cache clear")
    smoke.run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*10/12", "400:QUIT"],
                       [r"SCREEN:.*10/12"], [], fixture)
    print(f"PASS reader cache clear preserves progress: {root}")


if __name__ == "__main__":
    main()
