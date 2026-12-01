#!/usr/bin/env python3
"""Check dictionary discovery happens only in the Reader settings section."""

import shutil
import tempfile
from pathlib import Path

import smoke


def main() -> None:
    root = Path(tempfile.mkdtemp(prefix="dictionary-settings-", dir="/private/tmp"))
    try:
        for name, y in (("system", 140), ("reader", 290)):
            dictionary = root / name / "sd/dictionaries/Sample"
            dictionary.mkdir(parents=True)
            (dictionary / "sample.idx").write_bytes(b"")
            (dictionary / "sample.dict").write_bytes(b"")
            smoke.run_scenario(root, name, [
                "0:WAIT:Entering activity: Home", "200:TAP:180,560",
                "0:WAIT:SCREEN:.*Settings.*Controls", f"200:TAP:160,{y}",
                "0:WAIT:Entering activity: Settings$", "700:QUIT",
            ], [], [])
            log = (root / name / "simulator.log").read_text()
            assert ("Found dictionary: Sample" in log) == (name == "reader"), log
        shutil.rmtree(root)
        print("PASS dictionary discovery is limited to Reader settings")
    except Exception:
        print(f"Artifacts retained: {root}", flush=True)
        raise


if __name__ == "__main__":
    main()
