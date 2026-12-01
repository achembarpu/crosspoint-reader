"""Names for path-bound bookmark snapshot fixtures."""
from pathlib import Path


def owned_bookmark(sd: Path, book_path: str) -> Path:
    value = 14695981039346656037
    for byte in book_path.encode("utf-8"):
        value = ((value ^ byte) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return sd / ".crosspoint/bookmarks-owned" / f"{value:016x}.json"
