#!/usr/bin/env python3
"""Compare the Picco single-pass AA prototype with normal simulated pages."""

import json
import os
from pathlib import Path
import tempfile

from PIL import Image, ImageChops

import smoke


def run_case(root: Path, name: str, orientation: int, anti_aliasing: bool) -> None:
    settings_dir = root / name / "sd/.crosspoint"
    settings_dir.mkdir(parents=True)
    (settings_dir / "settings.json").write_text(
        json.dumps({"orientation": orientation, "textAntiAliasing": int(anti_aliasing)})
    )

    # Picco's side buttons swap in portrait-inverted orientation.
    forward, back = ("UP", "DOWN") if orientation == 2 else ("DOWN", "UP")
    steps = [
        "0:WAIT:Entering activity: Home", "200:TAP:180,345",
        "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
        "0:WAIT:SCREEN:.*sample", "200:TAP:150,140", "0:WAIT:SCREEN:.*1/",
        "0:WAIT:Page raster: ready page=0",
        "1000:SHOT:{output}/first.bmp", f"1700:{forward}", "0:WAIT:SCREEN:.*2/",
        "400:SHOT:{output}/forward.bmp", f"1000:{back}", "0:WAIT:SCREEN:.*1/",
        "400:SHOT:{output}/back.bmp", f"1000:{forward}", "0:WAIT:SCREEN:.*2/",
        "400:SHOT:{output}/again.bmp", "600:QUIT",
    ]
    marker = "PROTOTYPE single-pass grayscale"
    smoke.run_scenario(root, name, steps, [marker] if anti_aliasing else [],
                       ["first.bmp", "forward.bmp", "back.bmp", "again.bmp"])
    output = root / name
    log = (output / "simulator.log").read_text()
    if anti_aliasing and log.count(marker) < 3:
        raise RuntimeError(f"{name}: expected three cached prototype turns")
    if not anti_aliasing and marker in log:
        raise RuntimeError("single-pass AA ran with text anti-aliasing disabled")

    for first, revisit in (("first.png", "back.png"), ("forward.png", "again.png")):
        with Image.open(output / first) as a, Image.open(output / revisit) as b:
            if ImageChops.difference(a.convert("RGB"), b.convert("RGB")).getbbox():
                raise RuntimeError(f"{name}: {first} and {revisit} differ")


def main() -> None:
    if os.environ.get("XPOINT_TEST_SIMULATOR"):
        smoke.PROGRAM = Path(os.environ["XPOINT_TEST_SIMULATOR"])
    if not smoke.PROGRAM.is_file():
        raise SystemExit("Simulator not built; run mise run build-sim first")
    with tempfile.TemporaryDirectory(prefix="picco-aa-single-pass-") as directory:
        root = Path(directory)
        for orientation in range(4):
            run_case(root, f"aa-orientation-{orientation}", orientation, True)
        run_case(root, "monochrome", 0, False)
    print("PASS: cached AA matches normal pages in four orientations; monochrome is unchanged")


if __name__ == "__main__":
    main()
