"""Locate committed reader layouts and create legacy recovery fixtures."""
import struct
from pathlib import Path


CSS_VERSION = 24
SECTION_VERSION = 83
SECTION_PARTIAL_VERSION = 199
SECTION_HEADER_BYTES = 71


def published_section(cache: Path, spine: int) -> Path:
    sections = cache / "sections"
    paths = [sections / f"{spine}.g2.bin", sections / f"{spine}.g2.alt.bin",
             sections / f"{spine}.bin", sections / f"{spine}.alt.bin"]
    css = cache / "css_rules.cache"
    css_bytes = css.read_bytes() if css.is_file() else b""
    generation = css_bytes[4:20] if len(css_bytes) >= 24 and css_bytes[0] == CSS_VERSION else None

    def rank(path: Path) -> tuple[int, int]:
        if not path.is_file():
            return (0, 0)
        with path.open("rb") as source:
            header = source.read(SECTION_HEADER_BYTES)
        if not header:
            return (1, 0)
        if (header[0] in (SECTION_VERSION, SECTION_PARTIAL_VERSION) and len(header) == SECTION_HEADER_BYTES
                and generation == header[23:39] and header[39] == 3 and not any(header[40:49])):
            return (5, 0) if header[0] == SECTION_VERSION else (4, struct.unpack_from("<H", header, 49)[0])
        if header[0] == 79 and len(header) >= 44:
            return (3, 0)
        if header[0] == 203 and len(header) >= 44:
            return (2, struct.unpack_from("<H", header, 22)[0])
        return (1, 0)

    return max(paths, key=rank)


def legacy_section_bytes(current: bytes, version: int = 79) -> bytes:
    """Keep enough of a current sample page to exercise prior layout recovery."""
    if len(current) < SECTION_HEADER_BYTES or current[0] != SECTION_VERSION or version not in (78, 79, 80):
        raise ValueError("expected a complete current section and version 78, 79, or 80")
    data = bytearray(current)
    pages = struct.unpack_from("<H", data, 49)[0]
    offsets = struct.unpack_from("<5I", data, 51)
    lut = offsets[0]
    if lut + pages * 4 > len(data):
        raise ValueError("invalid section page table")
    positions = struct.unpack_from(f"<{pages}I", data, lut)
    removed = 1 if version == 80 else 27
    del data[22:22 + removed]
    data[0] = version
    struct.pack_into("<5I", data, 51 - removed, *(offset - removed for offset in offsets))
    struct.pack_into(f"<{pages}I", data, lut - removed, *(offset - removed for offset in positions))
    return bytes(data)
