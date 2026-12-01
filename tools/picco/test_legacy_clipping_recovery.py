#!/usr/bin/env python3
"""Do not paint or delete an old clipping whose layout is unverifiable."""

import shutil
import struct
import tempfile
from pathlib import Path

import smoke
from section_fixture import legacy_section_bytes, published_section


def as_legacy_clipping(data: bytes) -> bytes:
    record = bytearray(data)
    if len(record) < 3 or record[0] != 4 or struct.unpack_from("<H", record, 1)[0] != 1:
        raise ValueError("expected one version-4 clipping")
    pos = 3
    for _ in range(3):
        length = struct.unpack_from("<I", record, pos)[0]
        pos += 4 + length
    # Eight u16 fields, timestamp and layout signature precede the v4-only
    # source offsets and sync metadata. The title and text remain unchanged.
    extra = pos + 8 * 2 + 4 + 4
    if extra + 82 + 48 + 2 > len(record):
        raise ValueError("truncated version-4 clipping")
    del record[extra:extra + 82]
    record[0] = 3
    return bytes(record)


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="legacy-clipping-recovery-", dir=smoke.ARTIFACTS))
    enter = ["0:WAIT:Entering activity: Home", "200:TAP:180,345",
             "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
             "0:WAIT:SCREEN:.*sample", "200:TAP:150,140"]
    steps = enter + ["0:WAIT:SCREEN:.*1/5", "300:TAP:40,95,800",
                     "0:WAIT:SCREEN:.*Clip.*Bookmark", "500:TAP:80,50",
                     "0:WAIT:SCREEN:.*Clipping Saved", "1000:QUIT"]
    smoke.run_scenario(root, "source", steps, [], [])
    sd = root / "repair/sd"
    shutil.copytree(root / "source/sd", sd)
    cache, = (sd / ".crosspoint").glob("epub_*")
    clip = sd / ".crosspoint/clippings" / f"{cache.name}.bin"
    legacy_clip = as_legacy_clipping(clip.read_bytes())
    clip.write_bytes(legacy_clip)
    current = published_section(cache, 0)
    old = legacy_section_bytes(current.read_bytes(), 79)
    for generated in (cache / "sections").glob("0.g*.bin"):
        generated.unlink()
    legacy = cache / "sections/0.bin"
    legacy.write_bytes(old)
    css = cache / "css_rules.cache"
    damaged = bytearray(css.read_bytes())
    damaged[0] = 0xff
    css.write_bytes(damaged)
    steps = enter + ["0:WAIT:SCREEN:.*saved.*highlights.*cannot.*located", "500:ENTER",
                     "0:WAIT:SCREEN:.*1/5", "1000:TAP:40,95,800",
                     "0:WAIT:SCREEN:.*Clip.*Bookmark", "1000:QUIT"]
    smoke.run_scenario(root, "repair", steps, [], [])
    log = (root / "repair/simulator.log").read_text()
    if "Delete This Clipping" in log:
        raise RuntimeError("ambiguous legacy clipping was offered for deletion by page position")
    if clip.read_bytes() != legacy_clip:
        raise RuntimeError("legacy clipping record or text changed")
    if legacy.read_bytes() != old:
        raise RuntimeError("legacy section needed for recovery changed")
    print(f"Legacy clipping preserved and unavailable; artifacts: {root}")


if __name__ == "__main__":
    main()
