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
    if len(record) < 3 or record[0] not in (4, 5):
        raise ValueError("expected a version-4 or version-5 clipping")
    version = record[0]
    if version == 5:
        if len(record) < 19:
            raise ValueError("truncated version-5 ownership token")
        del record[1:17]
    if struct.unpack_from("<H", record, 1)[0] != 1:
        raise ValueError("expected one clipping")
    pos = 3
    for _ in range(3):
        length = struct.unpack_from("<I", record, pos)[0]
        pos += 4 + length
    # Eight u16 fields, timestamp and layout signature precede the v4-only
    # source offsets and sync metadata. The title and text remain unchanged.
    extra = pos + 8 * 2 + 4 + 4
    text_length_offset = extra + 82 + 48
    width = 4 if version == 5 else 2
    if text_length_offset + width > len(record):
        raise ValueError("truncated clipping")
    if version == 5:
        length = struct.unpack_from("<I", record, text_length_offset)[0]
        if length > 65535 or text_length_offset + 4 + length > len(record):
            raise ValueError("legacy fixture text does not fit")
        record[text_length_offset:text_length_offset + 4] = struct.pack("<H", length)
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
                     "0:WAIT:Entering activity: ClipSelection", "1000:ENTER",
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
                     "0:WAIT:Entering activity: ClipSelection", "1000:QUIT"]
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
