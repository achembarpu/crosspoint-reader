"""Locate the committed layout used by simulator reader checks."""
import struct
from pathlib import Path


def published_section(cache: Path, spine: int) -> Path:
    primary = cache / "sections" / f"{spine}.bin"
    alternate = cache / "sections" / f"{spine}.alt.bin"

    def rank(path: Path) -> tuple[int, int]:
        if not path.is_file():
            return (0, 0)
        with path.open("rb") as source:
            header = source.read(44)
        if len(header) != 44:
            return (1, 0)
        if header[0] == 77:
            return (3, 0)
        if header[0] == 205:
            return (2, struct.unpack_from("<H", header, 22)[0])
        return (1, 0)

    return alternate if rank(alternate) > rank(primary) else primary
