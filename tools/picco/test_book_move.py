#!/usr/bin/env python3
"""Check that a book and its reading state recover together after a move."""

import json
from contextlib import contextmanager
from pathlib import Path
import shutil
import struct
import zlib
import subprocess
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request

from PIL import Image, ImageChops

from bookmark_fixture import owned_bookmark
from progress_fixture import read_saved_progress, seed_legacy_progress
from section_fixture import legacy_section_bytes, published_section
from smoke import ARTIFACTS, FIXTURE, PROGRAM, ROOT
from test_transfer_e2e import check, choose_ports, run_simulator, simulator_env
from test_xtc_progress import make_book as make_xtc

OPEN_BOOK = (
    "0:WAIT:Entering activity: Home;200:TAP:180,345;"
    "0:WAIT:SCREEN:.*SD card.*books;200:TAP:150,140;"
    "0:WAIT:SCREEN:.*sample;200:TAP:150,140;"
)
START_WEB = (
    "0:WAIT:Entering activity: Home;350:TAP:180,490;"
    "0:WAIT:SCREEN:.*Create Hotspot;200:TAP:180,290;120000:QUIT"
)


@contextmanager
def serve(sd, port, name, cut=None):
    env = simulator_env(sd, port, START_WEB)
    if cut:
        env["CROSSPOINT_SIM_BOOK_MOVE_CUT"] = cut
    log_path = sd.parent / f"{name}.log"
    with log_path.open("w") as log, subprocess.Popen(
        [str(PROGRAM)], cwd=ROOT, env=env, stdout=log, stderr=log
    ) as process:
        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))

        def request(path, method="GET", fields=None, headers=None):
            data = urllib.parse.urlencode(fields).encode() if fields else None
            req = urllib.request.Request(f"http://127.0.0.1:{port}{path}", data=data, method=method,
                                         headers=headers or {})
            try:
                with opener.open(req, timeout=20) as response:
                    return response.status, response.read()
            except urllib.error.HTTPError as exc:
                return exc.code, exc.read()

        try:
            deadline = time.monotonic() + 20
            while time.monotonic() < deadline:
                check(process.poll() is None, f"simulator stopped before serving requests, see {log_path}")
                try:
                    if request("/api/status")[0] == 200:
                        break
                except OSError:
                    pass
                time.sleep(.1)
            else:
                raise RuntimeError(f"web server did not start, see {log_path}")
            yield request, process
        finally:
            if process.poll() is None:
                process.terminate()


def sole_cache(sd, extension):
    roots = list((sd / ".crosspoint").glob("xtc_*" if extension == "xtc" else "epub_*"))
    check(len(roots) == 1, f"expected a single owned cache, found {roots}")
    return roots[0]


def write_bookmark_snapshots(base, book_path, document):
    token = bytes(range(1, 17))
    path = book_path.encode()
    prefix = b"BKM1" + token + struct.pack("<H", len(path)) + path
    Path(str(base) + ".owner").write_bytes(prefix + struct.pack("<I", zlib.crc32(prefix)))
    payload = json.dumps(document, separators=(",", ":")).encode()
    for index, sequence in enumerate((1, 2)):
        prefix = b"BKS2" + token + struct.pack("<II", sequence, len(payload))
        header_crc = zlib.crc32(prefix[4:])
        payload_crc = zlib.crc32(payload, zlib.crc32(prefix))
        Path(str(base) + f".{index}").write_bytes(prefix + struct.pack("<II", header_crc, payload_crc) + payload)


def marker_identity(path):
    data = path.read_bytes()
    length = struct.unpack_from("<H", data, 20)[0]
    check(data[:4] == b"BKM1" and len(data) == 26 + length, "invalid bookmark owner marker")
    check(struct.unpack_from("<I", data, len(data) - 4)[0] == zlib.crc32(data[:-4]), "owner checksum changed")
    return data[4:20], data[22:-4].decode()


def seed(root, extension):
    sd = root / "sd"
    (sd / "books").mkdir(parents=True)
    (sd / "other").mkdir()
    book = sd / "books" / f"sample.{extension}"
    if extension == "epub":
        shutil.copyfile(FIXTURE, book)
    elif extension == "txt":
        book.write_text("A plain text paragraph for exact resume.\n" * 200)
    else:
        make_xtc(book)
    page_one = r"Rendered page 1/2" if extension == "xtc" else r"SCREEN:.*1/"
    page_two = r"Rendered page 2/2" if extension == "xtc" else r"SCREEN:.*2/"
    clip = (
        "300:TAP:40,95,800;0:WAIT:Entering activity: ClipSelection;1000:ENTER;"
        "0:WAIT:SCREEN:.*Clipping Saved;3000:"
    ) if extension == "epub" else "600:"
    shot = root / "page.bmp"
    run_simulator(PROGRAM, ROOT, root, sd, choose_ports(), "seed",
                  f"{OPEN_BOOK}0:WAIT:{page_one};{clip}DOWN;0:WAIT:{page_two};400:SHOT:{shot};400:QUIT",
                  [page_two])
    cache = sole_cache(sd, extension)
    progress = read_saved_progress(cache / "progress.bin")
    if extension == "epub":
        # Exercise legacy saves whose page numbers depend on cached sections.
        current = published_section(cache, 0)
        legacy = legacy_section_bytes(current.read_bytes(), 79)
        for generated in (cache / "sections").glob("0.g*.bin"):
            generated.unlink()
        (cache / "sections/0.bin").write_bytes(legacy)
        progress = progress[:6]
        seed_legacy_progress(cache / "progress.bin", progress)
        document = {"bookmarks": [{"si": 0, "pc": 5, "pp": 1, "percentage": 0.05,
                                     "name": "Saved place", "summary": "Test annotation"}]}
        base = owned_bookmark(sd, "/books/sample.epub")
        base.parent.mkdir(exist_ok=True)
        write_bookmark_snapshots(base, "/books/sample.epub", document)
        check((sd / ".crosspoint/clippings" / f"{cache.name}.bin").is_file(), "actual reader clipping is missing")
        (sd / "books/sample.epub.meta.json").write_text('{"source":"test"}')
    (cache / "keep-note").write_bytes(b"Keep unrecognized state")
    state_path = sd / ".crosspoint/state.json"
    state = json.loads(state_path.read_text()) if state_path.exists() else {}
    state["openEpubPath"] = f"/books/sample.{extension}"
    state["lastSleepFromReader"] = False
    state_path.write_text(json.dumps(state))
    return sd, progress, page_two, shot


def verify(root, extension, before, progress, page_two, expected_shot, moved):
    sd = root / "sd"
    parent = "other" if moved else "books"
    absent = "books" if moved else "other"
    relative = f"{parent}/sample.{extension}"
    book = sd / relative
    check(book.read_bytes() == (before / f"books/sample.{extension}").read_bytes(), "book bytes changed")
    check(not (sd / f"{absent}/sample.{extension}").exists(), "two book paths survived recovery")
    old_cache, cache = sole_cache(before, extension), sole_cache(sd, extension)
    check(read_saved_progress(cache / "progress.bin") == progress, "stored reading position changed")
    check((cache / "keep-note").read_bytes() == b"Keep unrecognized state", "unknown cache state was lost")
    check((cache.name != old_cache.name) == moved, "wrong cache slot survived")
    if extension == "epub":
        previous = owned_bookmark(before, "/books/sample.epub")
        current = owned_bookmark(sd, "/" + relative)
        old_location = owned_bookmark(sd, "/" + f"{absent}/sample.epub")
        for suffix in (".0", ".1"):
            previous_slot = Path(str(previous) + suffix)
            current_slot = Path(str(current) + suffix)
            if previous_slot.exists():
                check(current_slot.read_bytes() == previous_slot.read_bytes(), f"bookmark {suffix} changed")
            else:
                check(not current_slot.exists(), f"unexpected bookmark {suffix}")
            check(not Path(str(old_location) + suffix).exists(), f"old bookmark {suffix} survived")
        old_owner = Path(str(previous) + ".owner")
        current_owner = Path(str(current) + ".owner")
        if old_owner.exists():
            old_token, old_path = marker_identity(old_owner)
            token, owner_path = marker_identity(current_owner)
            check(token == old_token and old_path == "/books/sample.epub" and owner_path == "/" + relative,
                  "bookmark owner did not follow the exact book path")
        else:
            check(not current_owner.exists(), "unexpected bookmark owner")
        check(not Path(str(old_location) + ".owner").exists(), "old bookmark owner survived")
        old_clip = before / ".crosspoint/clippings" / f"{old_cache.name}.bin"
        new_clip = sd / ".crosspoint/clippings" / f"{cache.name}.bin"
        check(new_clip.read_bytes() == old_clip.read_bytes(), "highlight/clipping changed")
        check((sd / (relative + ".meta.json")).read_bytes() == b'{"source":"test"}', "sync sidecar changed")
        check(not (sd / (f"{absent}/sample.epub.meta.json")).exists(), "sync sidecar was left behind")
    state = json.loads((sd / ".crosspoint/state.json").read_text())
    recent = json.loads((sd / ".crosspoint/recent.json").read_text())["books"]
    check(state["openEpubPath"] == "/" + relative, "auto-resume path was not updated")
    check(any(entry["path"] == "/" + relative for entry in recent), "recent entry was not updated")

    shot = root / "page.bmp"
    run_simulator(PROGRAM, ROOT, root, sd, choose_ports(), "reopen",
                  f"0:WAIT:Entering activity: Home;500:TAP:180,175;0:WAIT:{page_two};400:SHOT:{shot};400:QUIT",
                  [page_two])
    with Image.open(expected_shot) as first, Image.open(shot) as second:
        # The footer includes the last reading duration. Compare the rendered page above it.
        content = (0, 0, first.width, first.height - 32)
        check(ImageChops.difference(first.crop(content).convert("RGB"),
                                    second.crop(content).convert("RGB")).getbbox() is None,
              f"{extension} reopened with a different page image")


def run_case(root, before, extension, case, progress, page_two, shot):
    root.mkdir()
    sd = root / "sd"
    shutil.copytree(before, sd)
    source = f"/books/sample.{extension}"
    destination = f"/other/sample.{extension}"
    cut = case if case != "normal" else None
    with serve(sd, choose_ports(), "move", cut) as (request, process):
        if cut:
            try:
                request(source, "MOVE", headers={"Destination": destination})
            except OSError:
                pass
            check(process.wait(timeout=20) == 86, f"move did not reach {cut}")
        else:
            collision = sd / "books_sample.epub"
            collision.write_bytes(b"Separate book with a colliding bookmark name")
            status, reply = request(source, "MOVE", headers={"Destination": destination})
            check(status == 409 and (sd / source.lstrip("/")).is_file(),
                  f"move with colliding state was not refused: {status}, {reply!r}")
            collision.unlink()
            status, reply = request("/move", "POST", {"path": source, "dest": "/other"})
            check(status == 200, f"move failed: {status}, {reply!r}")
            status, reply = request(destination, "MOVE", headers={"Destination": source})
            check(status == 201, f"move back failed: {status}, {reply!r}")
            status, reply = request("/rename", "POST", {"path": source, "name": "renamed.epub"})
            check(status == 200, f"rename failed: {status}, {reply!r}")
            status, reply = request("/books/renamed.epub", "MOVE", headers={"Destination": destination})
            check(status == 201, f"move of renamed book failed: {status}, {reply!r}")
    if cut:
        # Startup runs recovery before a reader or web service can see either path.
        run_simulator(PROGRAM, ROOT, root, sd, choose_ports(), "recover",
                      "0:WAIT:Entering activity: Home;400:QUIT", [r"Entering activity: Home"])
    verify(root, extension, before, progress, page_two, shot, moved=case != "copy-book")
    print(f"PASS {extension} {case}: exact page and saved state", flush=True)


def check_orphan_snapshot_owner(root, before, progress, page_two, shot):
    root.mkdir()
    sd = root / "sd"
    shutil.copytree(before, sd)
    base = owned_bookmark(sd, "/books/sample.epub")
    Path(str(base) + ".0").unlink()
    Path(str(base) + ".1").unlink()
    orphan_before = root / "before"
    shutil.copytree(sd, orphan_before)
    with serve(sd, choose_ports(), "orphan-owner") as (request, _):
        status, _ = request("/books/sample.epub", "MOVE", headers={"Destination": "/other/sample.epub"})
        check(status == 201, f"owner-only move failed: {status}")
    verify(root, "epub", orphan_before, progress, page_two, shot, moved=True)
    print("PASS orphan owner moved with its exact path binding", flush=True)


def check_orphan_snapshot_slot(root, before):
    root.mkdir()
    sd = root / "sd"
    shutil.copytree(before, sd)
    base = owned_bookmark(sd, "/books/sample.epub")
    Path(str(base) + ".owner").unlink()
    before_slot = Path(str(base) + ".0").read_bytes()
    with serve(sd, choose_ports(), "orphan-slot") as (request, _):
        status, _ = request("/books/sample.epub", "MOVE", headers={"Destination": "/other/sample.epub"})
        check(status == 409, f"unowned bookmark slot was not refused: {status}")
    check((sd / "books/sample.epub").is_file() and Path(str(base) + ".0").read_bytes() == before_slot,
          "unowned bookmark data changed")
    print("PASS orphan slot blocks a move without changing saved data", flush=True)


def check_unverified_legacy_move_refused(root, before):
    root.mkdir()
    sd = root / "sd"
    shutil.copytree(before, sd)
    legacy = sd / ".crosspoint/bookmarks/books_sample.json"
    legacy.parent.mkdir(exist_ok=True)
    contents = b'{"bookmarks":[{"summary":"unverified annotation"}]}'
    legacy.write_bytes(contents)
    with serve(sd, choose_ports(), "unverified-legacy") as (request, _):
        status, _ = request("/books/sample.epub", "MOVE", headers={"Destination": "/other/sample.epub"})
        check(status == 409, f"ownerless legacy bookmark did not block move: {status}")
    check(legacy.read_bytes() == contents and (sd / "books/sample.epub").is_file(),
          "unverified legacy data or source book changed")
    print("PASS unverified legacy bookmark blocks move without being claimed", flush=True)


def check_unowned_clipping_transaction(root, before):
    root.mkdir()
    sd = root / "sd"
    shutil.copytree(before, sd)
    cache = sole_cache(sd, "epub")
    clip = sd / ".crosspoint/clippings" / f"{cache.name}.bin"
    original = clip.read_bytes()
    with serve(sd, choose_ports(), "unowned-clipping-transaction") as (request, _):
        transaction = clip.parent / ".transactions" / clip.name
        transaction.mkdir(parents=True, exist_ok=True)
        for suffix in ("intent", "stage", "previous"):
            sidecar = transaction / suffix
            sidecar.write_bytes(b"unowned clipping transaction")
            status, _ = request("/books/sample.epub", "MOVE", headers={"Destination": "/other/sample.epub"})
            check(status == 409, f"move with {suffix} was not refused: {status}")
            check(sidecar.read_bytes() == b"unowned clipping transaction" and clip.read_bytes() == original,
                  f"move changed clipping state with {suffix}")
            check((sd / "books/sample.epub").is_file(), "source book was moved")
            sidecar.unlink()
    print("PASS clipping transaction artifacts block moves without changing state", flush=True)


def check_uncertain_destination(root, before, progress, page_two, shot):
    root.mkdir()
    sd = root / "sd"
    shutil.copytree(before, sd)
    target = sd / "other/sample.epub"
    with serve(sd, choose_ports(), "move", "before-book") as (request, process):
        try:
            request("/books/sample.epub", "MOVE", headers={"Destination": "/other/sample.epub"})
        except OSError:
            pass
        check(process.wait(timeout=20) == 86 and not target.exists(), "move attempted the book too early")
    unexpected = (sd / "books/sample.epub").read_bytes()[:64]
    target.write_bytes(unexpected)
    run_simulator(PROGRAM, ROOT, root, sd, choose_ports(), "blocked",
                  "0:WAIT:Entering activity: TransferRecovery;400:QUIT",
                  [r"Entering activity: TransferRecovery"])
    check(target.read_bytes() == unexpected, "recovery deleted a destination it never created")
    target.unlink()
    run_simulator(PROGRAM, ROOT, root, sd, choose_ports(), "recover",
                  "0:WAIT:Entering activity: Home;400:QUIT", [r"Entering activity: Home"])
    verify(root, "epub", before, progress, page_two, shot, moved=False)
    print("PASS ambiguous unattempted destination survives recovery and a retry preserves the exact source page",
          flush=True)



def main():
    ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="book-move-", dir=ARTIFACTS))
    try:
        for extension, cases in (
            ("epub", ("normal", "copy-book", "committed", "retire-file", "reference-write")),
            ("txt", ("committed",)),
            ("xtc", ("committed",)),
        ):
            seed_dir = root / extension
            before, progress, page_two, shot = seed(seed_dir, extension)
            for case in cases:
                run_case(seed_dir / case, before, extension, case, progress, page_two, shot)
            if extension == "epub":
                check_uncertain_destination(seed_dir / "ambiguous", before, progress, page_two, shot)
                check_orphan_snapshot_owner(seed_dir / "orphan-owner", before, progress, page_two, shot)
                check_orphan_snapshot_slot(seed_dir / "orphan-slot", before)
                check_unverified_legacy_move_refused(seed_dir / "unverified-legacy", before)
                check_unowned_clipping_transaction(seed_dir / "unowned-clipping-transaction", before)
    except Exception:
        print(f"Artifacts: {root}", flush=True)
        raise
    shutil.rmtree(root)


if __name__ == "__main__":
    main()
