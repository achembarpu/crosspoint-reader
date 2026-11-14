#!/usr/bin/env python3
"""A damaged transfer record must gate reading until explicit recovery reset."""

import ctypes
import tempfile
import zlib
from pathlib import Path

from smoke import ARTIFACTS, FIXTURE, run_scenario


# Model the native transaction record used by the simulator. A missing card
# marker forces the recoverable screen while the record itself stays valid.
def pending_record(destination: bytes) -> bytes:
    class Digest(ctypes.Structure):
        _fields_ = [("size", ctypes.c_uint64), ("crc", ctypes.c_uint32)]

    class Record(ctypes.Structure):
        _fields_ = [("magic", ctypes.c_uint32), ("phase", ctypes.c_uint32),
                    ("nonce", ctypes.c_uint32 * 4), ("existed", ctypes.c_uint32),
                    ("stage", Digest), ("backup", Digest),
                    ("destination", ctypes.c_char * 512), ("checksum", ctypes.c_uint32)]

    record = Record()
    record.magic = 0x31524658
    record.phase = 2
    record.nonce[:] = (1, 2, 3, 4)
    record.existed = 1
    record.destination = destination
    record.checksum = zlib.crc32(bytes(record)[:Record.checksum.offset])
    return bytes(record)


def main() -> None:
    ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="transfer-recovery-", dir=ARTIFACTS))
    output = root / "blocked"
    sd = output / "sd"
    record = sd / ".simulator-nvs" / "xptxn" / "record"
    record.parent.mkdir(parents=True)
    record.write_bytes(b"interrupted transaction")
    cache = sd / ".crosspoint" / "epub_123"
    cache.mkdir(parents=True)
    (cache / "book.bin").write_bytes(b"stale metadata")
    for name in ("progress.bin", "progress.bin.tmp", "links.bin", "unknown.user"):
        (cache / name).write_bytes(name.encode())
    backup = sd / ".crosspoint" / ".transfer" / "recovery" / "OLD.BAK"
    backup.parent.mkdir(parents=True)
    backup.write_bytes(b"original book")

    # The second dialog defaults to Cancel; confirming it must not clear the record.
    menu = ["0:WAIT:SCREEN:.*Reset recovery", "200:DOWN", "450:CONFIRM",
            "0:WAIT:SCREEN:.*Reset recovery.*Cancel"]
    run_scenario(root, "blocked", menu + ["200:CONFIRM", "600:QUIT"],
                 [r"SCREEN:.*Transfer recovery"], [])
    log = (output / "simulator.log").read_text()
    if "Entering activity: Home" in log or "Entering activity: Reader" in log:
        raise RuntimeError("normal activity opened while transfer recovery was required")
    if record.read_bytes() != b"interrupted transaction":
        raise RuntimeError("cancelling recovery changed the transaction record")
    if (cache / "book.bin").read_bytes() != b"stale metadata":
        raise RuntimeError("cancelling recovery changed the cache")

    # Explicit reset invalidates rebuildable cache only and leaves book state and backup intact.
    run_scenario(root, "blocked", menu + ["200:DOWN", "450:CONFIRM", "2000:QUIT"],
                 [r"SCREEN:.*Transfer recovery"], [])
    if record.exists() or (cache / "book.bin").exists():
        raise RuntimeError("confirmed reset failed to invalidate the cache and clear the record")
    for name in ("progress.bin", "progress.bin.tmp", "links.bin", "unknown.user"):
        if (cache / name).read_bytes() != name.encode():
            raise RuntimeError(f"confirmed reset changed {name}")
    if backup.read_bytes() != b"original book" or (sd / "books" / "sample.epub").read_bytes() != FIXTURE.read_bytes():
        raise RuntimeError("confirmed reset changed a book or recovery backup")
    # A valid record identifies the exact transaction despite orphaned folders.
    detail_output = root / "details"
    detail_record = detail_output / "sd" / ".simulator-nvs" / "xptxn" / "record"
    detail_record.parent.mkdir(parents=True)
    destination = b"/books/" + b"a" * 31 + "  é.epub".encode()
    detail_record.write_bytes(pending_record(destination))
    run_scenario(root, "details", ["0:WAIT:SCREEN:.*Recovery details", "200:DOWN", "450:CONFIRM",
                 r"0:WAIT:SCREEN: Destination \(1\)", "200:CONFIRM",
                 r"0:WAIT:SCREEN: Destination \(2\)", "200:CONFIRM",
                 r"0:WAIT:SCREEN: Recovery folder \(1\)", "200:CONFIRM",
                 r"0:WAIT:SCREEN: Recovery folder \(2\)", "400:QUIT"],
                 [r"SCREEN:.*Destination.*1", r"SCREEN:.*Destination.*2",
                  r"SCREEN:.*Recovery folder.*1", r"SCREEN:.*Recovery folder.*2"], [])
    screens = (detail_output / "simulator.log").read_text().splitlines()
    def displayed_path(label: str) -> str:
        pages = [line.split(" | ")[1:-2] for line in screens
                 if line.startswith(f"[SIM] SCREEN: {label} (")]
        displayed = ["".join(part for part in page).replace(" ", "") for page in pages]
        prefix = "BackslashxHHshowsahexbyte:"
        if any(not page.startswith(prefix) for page in displayed):
            raise RuntimeError("path escaping explanation missing")
        return "".join(page[len(prefix):] for page in displayed)

    def escape_path(path: bytes) -> str:
        return "".join(f"\\x{ord(char):02X}" if ord(char) <= 0x20 or ord(char) in (0x5c, 0x7f) else char
                       for char in path.decode())

    expected_folder = "/.crosspoint/.transfer/00000001000000020000000300000004"
    if displayed_path("Destination") != escape_path(destination) or displayed_path("Recovery folder") != expected_folder:
        raise RuntimeError("recovery details did not show the full paths")
    if detail_record.read_bytes() != pending_record(destination):
        raise RuntimeError("viewing recovery details changed the record")

    # A failed move may have damaged global JSON, and backup copies can also be
    # incomplete. Guide the user before reset and retain every copy unchanged.
    move_output = root / "move"
    move_sd = move_output / "sd"
    move_record = move_sd / ".simulator-nvs" / "xpmove" / "record"
    move_record.parent.mkdir(parents=True)
    move_record.write_bytes(b"interrupted move")
    move_backups = move_sd / ".crosspoint" / ".transfer" / "move"
    move_backups.mkdir(parents=True)
    for name in ("STATE.BAK", "RECENT.BAK"):
        (move_backups / name).write_bytes(name.encode())
    for name in ("state.json", "recent.json"):
        (move_sd / ".crosspoint" / name).write_bytes(b"incomplete " + name.encode())
    move_menu = ["0:WAIT:SCREEN:.*verify book.*copies.*state.json.*recent.json", "200:DOWN", "450:CONFIRM",
                 "0:WAIT:SCREEN:.*Verify the book.*Reset restores.*no.*copies"]
    run_scenario(root, "move", move_menu + ["200:CONFIRM", "600:QUIT"],
                 [r"SCREEN:.*verify book.*copies.*state.json.*recent.json", r"SCREEN:.*Verify the book.*Reset restores.*no.*copies"], [])
    if move_record.read_bytes() != b"interrupted move":
        raise RuntimeError("cancelling move recovery changed the journal")
    run_scenario(root, "move", move_menu + ["200:DOWN", "450:CONFIRM", "2000:QUIT"],
                 [r"SCREEN:.*Verify the book.*Reset restores.*no.*copies"], [])
    if move_record.exists():
        raise RuntimeError("confirmed move recovery reset did not clear its journal")
    for name in ("STATE.BAK", "RECENT.BAK"):
        if (move_backups / name).read_bytes() != name.encode():
            raise RuntimeError(f"move recovery reset changed {name}")
    for name in ("state.json", "recent.json"):
        if (move_sd / ".crosspoint" / name).read_bytes() != b"incomplete " + name.encode():
            raise RuntimeError(f"move recovery reset changed {name}")
    print(f"PASS transfer recovery gate, details and reset: {output}")


if __name__ == "__main__":
    main()
