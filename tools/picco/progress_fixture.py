"""Read a simulator's saved position and seed fixtures for older firmware."""
import struct
import zlib
from pathlib import Path


def active_progress_file(legacy: Path) -> Path:
    slots = []
    for index in (0, 1):
        path = legacy.with_name(f"progress.{index}")
        if not path.is_file():
            continue
        data = path.read_bytes()
        if len(data) != 40 or data[:4] != b"PRG2":
            continue
        if zlib.crc32(data[:36]) != struct.unpack_from("<I", data, 36)[0]:
            continue
        slots.append((struct.unpack_from("<I", data, 4)[0], path))
    if len(slots) == 2 and (slots[1][0] - slots[0][0]) & 0xFFFFFFFF == 1:
        return slots[1][1]
    return slots[0][1] if slots else legacy


def read_saved_progress(legacy: Path) -> bytes:
    path = active_progress_file(legacy)
    data = path.read_bytes()
    return data[9:9 + data[8]] if path != legacy else data


def seed_legacy_progress(legacy: Path, data: bytes) -> None:
    for index in (0, 1):
        legacy.with_name(f"progress.{index}").unlink(missing_ok=True)
    legacy.write_bytes(data)


def progress_files(root: Path) -> list[Path]:
    return sorted({path.with_name("progress.bin") for pattern in ("progress.bin", "progress.[01]")
                   for path in root.rglob(pattern)})
