"""Locate committed reader layouts and create legacy recovery fixtures."""
import struct
from pathlib import Path


def published_section(cache: Path, spine: int) -> Path:
    sections = cache / "sections"
    paths = [sections / f"{spine}.g2.bin", sections / f"{spine}.g2.alt.bin",
             sections / f"{spine}.bin", sections / f"{spine}.alt.bin"]
    css = cache / "css_rules.cache"
    css_bytes = css.read_bytes() if css.is_file() else b""
    generation = css_bytes[4:20] if len(css_bytes) >= 24 and css_bytes[0] == 23 else None

    def rank(path: Path) -> tuple[int, int]:
        if not path.is_file():
            return (0, 0)
        with path.open("rb") as source:
            header = source.read(71)
        if not header:
            return (1, 0)
        if header[0] in (83, 199) and len(header) >= 71 and generation == header[23:39] and header[39] == 2 and not any(header[40:49]):
            return (5, 0) if header[0] == 83 else (4, struct.unpack_from("<H", header, 49)[0])
        if header[0] == 79 and len(header) >= 44:
            return (3, 0)
        if header[0] == 203 and len(header) >= 44:
            return (2, struct.unpack_from("<H", header, 22)[0])
        return (1, 0)

    return max(paths, key=rank)


def legacy_section_bytes(current: bytes, version: int = 79) -> bytes:
    """Convert a complete v80 fixture to its compatible v78/v79 layout."""
    if len(current) < 70 or current[0] != 80 or version not in (78, 79):
        raise ValueError("expected a complete v80 section and legacy version 78 or 79")
    data = bytearray(current)
    pages = struct.unpack_from("<H", data, 48)[0]
    offsets = struct.unpack_from("<5I", data, 50)
    lut = offsets[0]
    if lut + pages * 4 > len(data):
        raise ValueError("invalid section page table")
    positions = struct.unpack_from(f"<{pages}I", data, lut)
    del data[22:48]
    data[0] = version
    struct.pack_into("<5I", data, 24, *(offset - 26 for offset in offsets))
    struct.pack_into(f"<{pages}I", data, lut - 26, *(offset - 26 for offset in positions))
    return bytes(data)
