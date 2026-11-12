#!/usr/bin/env python3
"""A damaged transfer record must gate reading until explicit recovery reset."""

import ctypes
import hashlib
import tempfile
import zlib
from pathlib import Path

from smoke import ARTIFACTS, FIXTURE, run_scenario


# Model the native transaction record used by the simulator. A missing card
# marker forces the recoverable screen while the record itself stays valid.
def pending_record(destination: bytes, *, guarded: bool = False, stage: bytes = b"",
                   backup: bytes = b"", version2: bool = False) -> bytes:
    class Digest(ctypes.Structure):
        _fields_ = [("size", ctypes.c_uint64), ("crc", ctypes.c_uint32)]

    class Record(ctypes.Structure):
        _fields_ = [("magic", ctypes.c_uint32), ("phase", ctypes.c_uint32),
                    ("nonce", ctypes.c_uint32 * 4), ("existed", ctypes.c_uint32),
                    ("stage", Digest), ("backup", Digest),
                    ("destination", ctypes.c_char * 512), ("checksum", ctypes.c_uint32)]

    record = Record()
    record.magic = 0x32524658 if guarded or version2 else 0x31524658
    record.phase = 2
    record.nonce[:] = (1, 2, 3, 4)
    record.existed = 2 if guarded else 1  # XFR2 book-state policy; XFR1 existing target
    record.stage.size, record.stage.crc = len(stage), zlib.crc32(stage)
    record.backup.size, record.backup.crc = len(backup), zlib.crc32(backup)
    record.destination = destination
    record.checksum = zlib.crc32(bytes(record)[:Record.checksum.offset])
    return bytes(record)


def transfer_card_marker() -> bytes:
    class Marker(ctypes.Structure):
        _fields_ = [("magic", ctypes.c_uint32), ("nonce", ctypes.c_uint32 * 4),
                    ("checksum", ctypes.c_uint32)]
    marker = Marker()
    marker.magic = 0x31524658  # CARD.MET retains its original format.
    marker.nonce[:] = (1, 2, 3, 4)
    marker.checksum = zlib.crc32(bytes(marker)[:Marker.checksum.offset])
    return bytes(marker)


def guarded_book_recovery(root: Path) -> None:
    name = "guarded-book"
    sd = root / name / "sd"
    record = sd / ".simulator-nvs/xptxn/record"
    record.parent.mkdir(parents=True)
    stage = sd / ".crosspoint/.transfer/00000001000000020000000300000004"
    stage.mkdir(parents=True)
    book = sd / "books/recovery.epub"
    new_bytes = b"PK\x03\x04 staged new book"
    journal = pending_record(b"/books/recovery.epub", guarded=True, stage=new_bytes)
    record.write_bytes(journal)
    (stage / "TXN.MET").write_bytes(transfer_card_marker())
    (stage / "NEW.PRT").write_bytes(new_bytes)
    state = sd / ".crosspoint/state.json"
    saved_state = b'{"openEpubPath":"/books/recovery.epub"}'
    state.write_bytes(saved_state)
    run_scenario(root, name, ["0:WAIT:SCREEN:.*Transfer recovery", "400:QUIT"], [], [])
    if (book.exists() or state.read_bytes() != saved_state or record.read_bytes() != journal or
            (stage / "NEW.PRT").read_bytes() != new_bytes):
        raise RuntimeError("guarded recovery changed a book, saved state, or journal")
    state.unlink()
    run_scenario(root, name, ["0:WAIT:Entering activity: Home", "400:QUIT"], [], [])
    if book.read_bytes() != new_bytes or record.exists():
        raise RuntimeError("guarded recovery did not resume after the conflict was removed")


def existing_book_offline_edit_recovery(root: Path) -> None:
    name = "existing-book-offline-edit"
    sd = root / name / "sd"
    record = sd / ".simulator-nvs/xptxn/record"
    record.parent.mkdir(parents=True)
    stage = sd / ".crosspoint/.transfer/00000001000000020000000300000004"
    stage.mkdir(parents=True)
    book = sd / "books/offline.epub"
    book.parent.mkdir(parents=True)
    old_bytes, new_bytes, edited_bytes = b"original book", b"replacement book", b"offline user edit"
    book.write_bytes(edited_bytes)
    journal = pending_record(b"/books/offline.epub", version2=True, stage=new_bytes, backup=old_bytes)
    record.write_bytes(journal)
    (stage / "TXN.MET").write_bytes(transfer_card_marker())
    (stage / "NEW.PRT").write_bytes(new_bytes)
    (stage / "OLD.BAK").write_bytes(old_bytes)
    progress = sd / ".crosspoint/epub_123/progress.bin"
    progress.parent.mkdir(parents=True)
    progress.write_bytes(b"saved progress")
    run_scenario(root, name, ["0:WAIT:SCREEN:.*Transfer recovery", "400:QUIT"], [], [])
    if (book.read_bytes() != edited_bytes or record.read_bytes() != journal or
            (stage / "NEW.PRT").read_bytes() != new_bytes or (stage / "OLD.BAK").read_bytes() != old_bytes or
            progress.read_bytes() != b"saved progress"):
        raise RuntimeError("recovery changed the offline edit, reading progress, or saved copies")
    # Once the destination is restored to the verified staged bytes, a second
    # boot can safely restore the old backup and clear the pending transaction.
    book.write_bytes(new_bytes)
    run_scenario(root, name, ["0:WAIT:Entering activity: Home", "400:QUIT"], [], [])
    if book.read_bytes() != old_bytes or record.exists() or progress.read_bytes() != b"saved progress":
        raise RuntimeError("recovery did not restore a verified staged replacement safely")


def lcp_ready_record(destination: bytes, book: bytes, key: bytes) -> tuple[bytes, bytes]:
    class Digest(ctypes.Structure):
        _fields_ = [("size", ctypes.c_uint64), ("hash", ctypes.c_uint8 * 32)]

    class Record(ctypes.Structure):
        _fields_ = [("magic", ctypes.c_uint32), ("phase", ctypes.c_uint32),
                    ("nonce", ctypes.c_uint32 * 4), ("destination", ctypes.c_char * 512),
                    ("book", Digest), ("key", Digest), ("checksum", ctypes.c_uint32)]

    class Marker(ctypes.Structure):
        _fields_ = [("magic", ctypes.c_uint32), ("nonce", ctypes.c_uint32 * 4),
                    ("checksum", ctypes.c_uint32)]

    def fnv(data: bytes) -> int:
        value = 2166136261
        for byte in data:
            value = ((value ^ byte) * 16777619) & 0xffffffff
        return value

    record = Record()
    record.magic, record.phase = 0x3150434c, 2
    record.nonce[:] = (1, 2, 3, 4)
    record.destination = destination
    record.book.size, record.key.size = len(book), len(key)
    record.book.hash[:] = hashlib.sha256(book).digest()
    record.key.hash[:] = hashlib.sha256(key).digest()
    record.checksum = fnv(bytes(record)[:Record.checksum.offset])
    marker = Marker()
    marker.magic = record.magic
    marker.nonce[:] = record.nonce[:]
    marker.checksum = fnv(bytes(marker)[:Marker.checksum.offset])
    return bytes(record), bytes(marker)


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

    guarded_book_recovery(root)
    existing_book_offline_edit_recovery(root)

    # A Ready LCP journal must publish both verified private files on restart;
    # a different public book must instead remain untouched behind the gate.
    for name, foreign in (("lcp-ready", False), ("lcp-foreign", True)):
        lcp_sd = root / name / "sd"
        journal = lcp_sd / ".simulator-nvs/xplcp/record"
        journal.parent.mkdir(parents=True)
        staged = lcp_sd / ".crosspoint/.lcp/00000001000000020000000300000004"
        staged.mkdir(parents=True)
        book_bytes, key_bytes = b"PK\x03\x04 staged book", b"device wrapped key"
        record, marker = lcp_ready_record(b"/books/lcp.epub", book_bytes, key_bytes)
        journal.write_bytes(record)
        (staged / "CARD.MET").write_bytes(marker)
        (staged / "BOOK.EPUB").write_bytes(book_bytes)
        (staged / "BOOK.EPUB.key").write_bytes(key_bytes)
        (lcp_sd / "books").mkdir(parents=True, exist_ok=True)
        book = lcp_sd / "books/lcp.epub"
        if foreign:
            book.write_bytes(b"foreign book")
        run_scenario(root, name, ["0:WAIT:SCREEN:.*Transfer recovery" if foreign else
                                   "0:WAIT:Entering activity: Home", "400:QUIT"], [], [])
        if foreign:
            if book.read_bytes() != b"foreign book" or not journal.exists() or (lcp_sd / "books/lcp.epub.key").exists():
                raise RuntimeError("LCP recovery changed a foreign book or key")
        elif book.read_bytes() != book_bytes or (lcp_sd / "books/lcp.epub.key").read_bytes() != key_bytes or journal.exists():
            raise RuntimeError("LCP recovery did not publish both staged files")
    print(f"PASS transfer recovery gate, details and reset: {output}")


if __name__ == "__main__":
    main()
