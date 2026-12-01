#!/usr/bin/env python3
"""Restart CSS publication at each durable transaction boundary."""

import json
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

import smoke
from progress_fixture import read_saved_progress
from section_fixture import published_section
from test_book_move import serve
from test_transfer_e2e import choose_ports, run_simulator
from test_css_progress_recovery import separate_simulated_cluster


def main():
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="css-transaction-recovery-", dir=smoke.ARTIFACTS))
    enter = ["0:WAIT:Entering activity: Home", "200:TAP:180,345",
             "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
             "0:WAIT:SCREEN:.*sample", "200:TAP:150,140"]
    smoke.run_scenario(root, "source", enter + ["0:WAIT:SCREEN:.*1/5", "400:DOWN",
                       "0:WAIT:SCREEN:.*2/5", "1000:QUIT"], [], [])
    source = root / "source/sd"
    original, = (source / ".crosspoint").glob("epub_*")
    saved = read_saved_progress(original / "progress.bin")
    old_section = published_section(original, 0).read_bytes()
    old_generation = (original / "css_rules.cache").read_bytes()[4:20]
    cases = [(name, 1) for name in ("after-receipt", "after-stage-sync", "after-ready", "after-old-rename",
             "after-new-rename", "after-backup-remove", "after-receipt-remove")]
    cases.append(("after-old-rename", 0))
    for cut, style in cases:
        name = f"{cut}-style-{style}"
        output = root / name
        sd = output / "sd"
        shutil.copytree(source, sd)
        cache, = (sd / ".crosspoint").glob("epub_*")
        (cache / "book.bin").unlink()
        (sd / ".crosspoint/settings.json").write_text(json.dumps({"embeddedStyle": style}))
        separate_simulated_cluster(cache / "css_rules.cache", cache, output / "inode-fixture")
        env = {k: v for k, v in os.environ.items() if not k.startswith("CROSSPOINT_SIM_")}
        env.update(SDL_VIDEODRIVER="dummy", CROSSPOINT_SIM_SD=str(sd), CROSSPOINT_SIM_SCREEN_TEXT="1",
                   CROSSPOINT_SIM_WAIT_TIMEOUT_MS="15000", CROSSPOINT_SIM_CSS_CUT=cut,
                   CROSSPOINT_SIM_INPUT_SCRIPT=";".join(enter + ["0:WAIT:SCREEN:.*2/5", "1000:QUIT"]))
        result = subprocess.run([str(smoke.PROGRAM)], cwd=smoke.ROOT, env=env, text=True,
                                stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60, check=False)
        (output / "cut.log").write_text(result.stdout)
        if result.returncode != 86:
            raise RuntimeError(f"{name}: cut was not reached: {result.returncode}")
        (sd / "other").mkdir(exist_ok=True)
        receipt = cache / "css_rules.cache.intent"
        if receipt.exists():
            artifacts = {p.name: p.read_bytes() for p in cache.glob("css_rules.cache*") if p.is_file()}
            with serve(sd, choose_ports(), "move-during-css") as (request, _):
                status, _ = request("/books/sample.epub", "MOVE", headers={"Destination": "/other/sample.epub"})
            if status != 409 or not (sd / "books/sample.epub").is_file():
                raise RuntimeError(f"{name}: move did not refuse a path-bound receipt: {status}")
            after = {p.name: p.read_bytes() for p in cache.glob("css_rules.cache*") if p.is_file()}
            if after != artifacts:
                raise RuntimeError(f"{name}: refused move changed CSS transaction artifacts")
        else:
            # After receipt retirement, normal movement is safe even if the
            # newly committed CSS generation is still marked pending.
            with serve(sd, choose_ports(), "move-after-css") as (request, _):
                status, _ = request("/books/sample.epub", "MOVE", headers={"Destination": "/other/sample.epub"})
            if status != 201:
                raise RuntimeError(f"{name}: completed CSS publication blocked move: {status}")
            cache, = (sd / ".crosspoint").glob("epub_*")
            run_simulator(smoke.PROGRAM, smoke.ROOT, output, sd, choose_ports(), "moved-reopen",
                          "0:WAIT:Entering activity: Home;500:TAP:180,175;0:WAIT:SCREEN:.*2/5;500:QUIT", [])
            if read_saved_progress(cache / "progress.bin")[6:10] != saved[6:10]:
                raise RuntimeError(f"{name}: progress changed after safe move")
            if not any(path.read_bytes() == old_section for path in (cache / "sections").glob("0.g*.bin")):
                raise RuntimeError(f"{name}: old section lost after safe move")
            print(f"PASS CSS transaction and safe move {name}", flush=True)
            continue
        smoke.run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*2/5", "1000:QUIT"], [], [])
        css = (cache / "css_rules.cache").read_bytes()
        if css[0] != 23 or css[4:20] == old_generation:
            raise RuntimeError(f"{name}: restarted with stale CSS generation")
        if read_saved_progress(cache / "progress.bin")[6:10] != saved[6:10]:
            raise RuntimeError(f"{name}: saved source offset changed")
        if not any(path.read_bytes() == old_section for path in (cache / "sections").glob("0.g*.bin")):
            raise RuntimeError(f"{name}: old section was not retained")
        for suffix in (".intent", ".stage", ".previous"):
            if (cache / ("css_rules.cache" + suffix)).exists():
                raise RuntimeError(f"{name}: transaction artifact remains: {suffix}")
        print(f"PASS CSS transaction {name}", flush=True)
    print(f"CSS transaction recovery passed; artifacts: {root}")


if __name__ == "__main__":
    main()
