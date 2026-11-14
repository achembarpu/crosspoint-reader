#!/usr/bin/env python3
"""Exercise the alignment choice and existing hyphenation setting on Picco."""

import json
import shutil
import tempfile
from pathlib import Path

from smoke import run_scenario


def main() -> None:
    root = Path(tempfile.mkdtemp(prefix="picco-layout-options-", dir="/private/tmp"))
    try:
        for hyphenation in (0, 1):
            name = f"hyphenation-{hyphenation}"
            config = root / name / "sd/.crosspoint"
            config.mkdir(parents=True)
            (config / "settings.json").write_text(json.dumps({"hyphenationEnabled": hyphenation}))
            open_layout = [
                "0:WAIT:Entering activity: Home", "200:TAP:180,560",
                "0:WAIT:SCREEN:.*Settings.*Controls", "200:TAP:180,295",
                "0:WAIT:SCREEN:.*Reader.*Manage Fonts", "200:TAP:180,140",
                "0:WAIT:Entering activity: TextSettings", "200:TAP:290,340",
                "0:WAIT:SCREEN:.*Line Spacing.*Alignment",
            ]
            run_scenario(root, name, open_layout + [
                "600:TAP:180,720", "0:WAIT:SCREEN:.*Alignment.*Balanced spacing",
                "600:TAP:240,575", "0:WAIT:SCREEN:.*Line Spacing.*Alignment.*Balanced spacing.*Screen Margin",
                "500:QUIT",
            ], [], [])
            settings = json.loads((config / "settings.json").read_text())
            assert settings["paragraphAlignment"] == 5, settings
            assert settings["hyphenationEnabled"] == hyphenation, settings
            run_scenario(root, name, open_layout + [
                "0:WAIT:SCREEN:.*Line Spacing.*Alignment.*Balanced spacing.*Screen Margin", "500:QUIT",
            ], [], [])
            settings = json.loads((config / "settings.json").read_text())
            assert settings["paragraphAlignment"] == 5, settings
            assert settings["hyphenationEnabled"] == hyphenation, settings
        print("PASS balanced alignment persists without changing hyphenation")
    finally:
        shutil.rmtree(root, ignore_errors=True)


if __name__ == "__main__":
    main()
