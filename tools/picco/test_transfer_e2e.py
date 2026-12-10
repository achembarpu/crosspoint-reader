#!/usr/bin/env python3
"""Exercise real simulator uploads and reopening a book with saved progress."""

import argparse
import json
import os
from pathlib import Path

from progress_fixture import read_saved_progress
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.parse
import urllib.request
import zipfile


def make_epub(path, marker):
    container = '''<?xml version="1.0"?>
<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
<rootfiles><rootfile full-path="OPS/package.opf" media-type="application/oebps-package+xml"/>
</rootfiles></container>'''
    package = '''<?xml version="1.0"?>
<package version="2.0" unique-identifier="uid" xmlns="http://www.idpf.org/2007/opf">
<metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
<dc:title>Transfer test</dc:title><dc:identifier id="uid">transfer-test</dc:identifier>
<dc:language>en</dc:language><dc:creator>Test</dc:creator></metadata>
<manifest><item id="body" href="body.xhtml" media-type="application/xhtml+xml"/></manifest>
<spine><itemref idref="body"/></spine></package>'''
    paragraph = (
        f"Reader page {marker} steady text and progress survive a transfer. "
        "A book remains readable after replacing its source and rebuilding its cache. "
        "Turn the page and return to the same place when the file is uploaded again. "
    ) * 2
    html = ('<html xmlns="http://www.w3.org/1999/xhtml"><body><h1>Transfer test</h1>'
            + ''.join(f'<p>{paragraph}</p>' for _ in range(10)) + '</body></html>')
    with zipfile.ZipFile(path, "w") as book:
        book.writestr("mimetype", "application/epub+zip", compress_type=zipfile.ZIP_STORED)
        book.writestr("META-INF/container.xml", container, compress_type=zipfile.ZIP_DEFLATED)
        book.writestr("OPS/package.opf", package, compress_type=zipfile.ZIP_DEFLATED)
        book.writestr("OPS/body.xhtml", html, compress_type=zipfile.ZIP_DEFLATED)


def choose_ports():
    for _ in range(100):
        with socket.socket() as first, socket.socket() as second:
            first.bind(("127.0.0.1", 0))
            port = first.getsockname()[1]
            if port == 65535:
                continue
            try:
                second.bind(("127.0.0.1", port + 1))
            except OSError:
                continue
            return port
    raise RuntimeError("could not find two adjacent free localhost ports")


def check(condition, message):
    if not condition:
        raise RuntimeError(message)


def simulator_env(sd, port, script):
    env = {key: value for key, value in os.environ.items() if not key.startswith("CROSSPOINT_SIM_")}
    env.update(
        SDL_VIDEODRIVER="dummy",
        CROSSPOINT_SIM_SD=str(sd),
        CROSSPOINT_SIM_SCREEN_TEXT="1",
        CROSSPOINT_SIM_HTTP_PORT=str(port),
        CROSSPOINT_SIM_WAIT_TIMEOUT_MS="20000",
        CROSSPOINT_SIM_INPUT_SCRIPT=script,
    )
    routes = sd.parent / "routes.json"
    if routes.exists():
        env["CROSSPOINT_SIM_HTTP_ROUTES"] = str(routes)
    return env


def run_simulator(binary, repo, root, sd, port, name, script, expected):
    log_path = root / f"{name}.log"
    with log_path.open("w") as log:
        result = subprocess.run([str(binary)], cwd=repo, env=simulator_env(sd, port, script),
                                stdout=log, stderr=log, timeout=60, check=False)
    output = log_path.read_text(errors="replace")
    check(result.returncode == 0, f"{name} simulator exited {result.returncode}; see {log_path}")
    for pattern in expected:
        check(re.search(pattern, output), f"{name}: missing {pattern!r}; see {log_path}")


def ws_send(sock, opcode, payload):
    length = len(payload)
    check(length <= 65535, "test WebSocket payload exceeds 65535 bytes")
    header = bytes([0x80 | opcode])
    header += bytes([0x80 | length]) if length < 126 else bytes([0x80 | 126]) + struct.pack(">H", length)
    mask = os.urandom(4)
    masked = bytes(byte ^ mask[index % 4] for index, byte in enumerate(payload))
    sock.sendall(header + mask + masked)


def ws_receive(sock):
    def exact(count):
        data = b""
        while len(data) < count:
            chunk = sock.recv(count - len(data))
            check(bool(chunk), "WebSocket closed before a complete response")
            data += chunk
        return data

    header = exact(2)
    size = header[1] & 0x7f
    if size == 126:
        size = struct.unpack(">H", exact(2))[0]
    elif size == 127:
        size = struct.unpack(">Q", exact(8))[0]
    check(not (header[1] & 0x80), "server returned a masked WebSocket frame")
    return exact(size).decode("utf-8")


def run(binary, repo, root):
    sd = root / "sd"
    (sd / "books").mkdir(parents=True)
    book = sd / "books/sample.epub"
    initial, dav, multipart, websocket = (root / f"{name}.epub" for name in ("initial", "dav", "http", "ws"))
    for path, marker in ((initial, "QUIET"), (dav, "ALIVE"), (multipart, "BRAVE"), (websocket, "SWIFT")):
        make_epub(path, marker)
    shutil.copyfile(initial, book)
    port = choose_ports()

    read_script = (
        "0:WAIT:Entering activity: Home;200:TAP:180,345;"
        "0:WAIT:SCREEN:.*SD card.*books;200:TAP:150,140;"
        "0:WAIT:SCREEN:.*sample;200:TAP:150,140;"
        "0:WAIT:SCREEN:.*1/;600:DOWN;0:WAIT:SCREEN:.*2/;400:QUIT"
    )
    run_simulator(binary, repo, root, sd, port, "read", read_script, [r"Progress saved:.*page=1"])
    roots = list((sd / ".crosspoint").glob("epub_*"))
    check(len(roots) == 1, f"expected one book cache, found {len(roots)}")
    cache = roots[0]
    progress = cache / "progress.bin"
    saved = read_saved_progress(progress)
    check(saved[:4] == b"\0\0\1\0", f"unexpected saved position: {saved.hex()}")
    links = cache / "links.bin"
    saved_links = b"\1\1\0\0\0"
    links.write_bytes(saved_links)

    settings_file = sd / ".crosspoint/settings.json"
    settings = json.loads(settings_file.read_text()) if settings_file.exists() else {}
    settings["pluginsEnabled"] = 1
    settings_file.write_text(json.dumps(settings))
    plugin_dir = sd / ".crosspoint/plugins/test"
    plugin_dir.mkdir(parents=True)
    (plugin_dir / "plugin.js").write_text("// simulator plugin marker\n")
    incoming = multipart.read_bytes()
    (root / "range-rest.bin").write_bytes(incoming[32:])
    routes = {"unmatched": "fail", "routes": [
        {"method": "GET", "url": "https://example.invalid/book",
         "request_headers": {"Range": "bytes=32-", "If-Range": '"v1"'},
         "status": 206, "headers": {"Content-Range": f"bytes 32-{len(incoming)-1}/{len(incoming)}",
                                      "Content-Length": str(len(incoming)-32), "ETag": '"v1"'},
         "body_file": "range-rest.bin"},
        {"method": "GET", "url": "https://example.invalid/book", "headers": {"ETag": '"v1"'},
         "body_file": str(multipart)},
        {"method": "GET", "url": "https://example.invalid/no-validator", "body_file": str(dav)},
        {"method": "GET", "url": "https://example.invalid/redirect", "status": 302,
         "headers": {"Location": "/target-a"}},
        {"method": "GET", "url": "https://example.invalid/target-a", "headers": {"ETag": '"v1"'},
         "body_file": str(multipart)},
        {"method": "GET", "url": "https://example.invalid/target-b", "status": 206,
         "headers": {"Content-Range": f"bytes 32-{len(incoming)-1}/{len(incoming)}",
                     "Content-Length": str(len(incoming)-32), "ETag": '"v1"'}, "body_file": "range-rest.bin"},
    ]}
    ignored_range = {"method": "GET", "url": "https://example.invalid/range-ignored",
                     "request_headers": {"Range": "bytes=32-", "If-Range": '\"v1\"'},
                     "status": 200, "headers": {"ETag": '\"v1\"'}, "body_file": str(multipart)}
    restart_redirect = {"method": "GET", "url": "https://example.invalid/restart-redirect", "status": 302,
                        "headers": {"Location": "/restart-a"}}
    routes["routes"].extend([ignored_range,
        {"method": "GET", "url": "https://example.invalid/range-ignored",
         "headers": {"ETag": '\"v1\"'}, "body_file": str(multipart)},
        restart_redirect,
        {"method": "GET", "url": "https://example.invalid/restart-a",
         "headers": {"ETag": '\"v1\"'}, "body_file": str(multipart)},
        {"method": "GET", "url": "https://example.invalid/restart-b",
         "headers": {"ETag": '\"v1\"'}, "body_file": str(dav)},
    ])
    (root / "routes.json").write_text(json.dumps(routes))

    original_book = initial.read_bytes()

    def check_state():
        check(book.read_bytes() == original_book, "uploaded book bytes differ")
        check(read_saved_progress(progress) == saved, "upload changed saved progress")
        check(links.read_bytes() == saved_links, "upload changed saved link history")

    # References can exist even when a book has no cache or bookmarks.
    for name in ("recent-ref.txt", "open-ref.txt"):
        (sd / "books" / name).write_bytes(b"referenced file")
    (sd / "books/empty-ref.txt").write_bytes(b"")
    recent_file = sd / ".crosspoint/recent.json"
    recent = json.loads(recent_file.read_text())
    recent["books"].append({"path": "/books/recent-ref.txt", "title": "Recent", "author": "", "coverBmpPath": ""})
    recent["books"].append({"path": "/books/empty-ref.txt", "title": "Empty", "author": "", "coverBmpPath": ""})
    recent["books"].append({"path": "/deleted-folder/gone.epub", "title": "Gone", "author": "", "coverBmpPath": ""})
    recent_file.write_text(json.dumps(recent))
    state_file = sd / ".crosspoint/state.json"
    state = json.loads(state_file.read_text()) if state_file.exists() else {}
    state["openEpubPath"] = "/books/open-ref.txt"
    state["lastSleepFromReader"] = False
    state_file.write_text(json.dumps(state))

    transfer_script = (
        "0:WAIT:Entering activity: Home;200:TAP:180,562;"
        "0:WAIT:SCREEN:.*Create Hotspot;200:TAP:180,290;120000:QUIT"
    )
    log_path = root / "transfer.log"
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    base = f"http://127.0.0.1:{port}"

    def request(path, method="GET", data=None, headers=None):
        req = urllib.request.Request(base + path, data=data, method=method, headers=headers or {})
        try:
            with opener.open(req, timeout=20) as response:
                return response.status, response.read()
        except urllib.error.HTTPError as error:
            return error.code, error.read()

    with log_path.open("w") as log:
        process = subprocess.Popen([str(binary)], cwd=repo,
                                   env=simulator_env(sd, port, transfer_script), stdout=log, stderr=log)
        try:
            deadline = time.monotonic() + 30
            while time.monotonic() < deadline:
                check(process.poll() is None, f"simulator exited before HTTP started; see {log_path}")
                try:
                    status, _ = request("/api/status")
                    if status == 200:
                        break
                except (OSError, urllib.error.URLError):
                    time.sleep(0.1)
            else:
                raise RuntimeError(f"simulator HTTP did not start; see {log_path}")

            # The old fixed-size response truncated oversized entries, making
            # the entire array invalid. Secrets must remain omitted while the
            # complete long entry and the following entry are streamed.
            long_name = "Catalog " + "x" * 700
            for entry in ({"name": long_name, "url": "https://example.invalid/feed", "username": "reader",
                           "password": "private-password", "headers": [{"name": "X-Token", "value": "private-token"}]},
                          {"name": "Second", "url": "https://example.invalid/other"}):
                status, body = request("/api/opds", "POST", json.dumps(entry).encode(),
                                       {"Content-Type": "application/json"})
                check(status == 200, f"OPDS setup failed: {status} {body[:200]!r}")
            status, body = request("/api/opds")
            check(status == 200, f"OPDS list failed: {status}")
            catalogs = json.loads(body)
            check([entry["name"] for entry in catalogs] == [long_name, "Second"], "OPDS list lost an entry")
            check(catalogs[0]["hasPassword"] and catalogs[0]["headers"][0]["hasValue"], "secret flags missing")
            check(b"private-password" not in body and b"private-token" not in body, "OPDS secrets were exposed")
            status, body = request("/api/wifi")
            check(status == 200 and isinstance(json.loads(body), list), "Wi-Fi list is not a JSON array")

            # A same-sized replacement can retain the same FAT timestamp. Its
            # converted sleep cache must not survive the guarded publication.
            sleep = sd / "sleep.bmp"
            sleep.write_bytes(b"old image")
            generated_sleep = sd / ".crosspoint/sleep_123.bmp"
            unrelated_sleep = sd / ".crosspoint/sleep_notes.bmp"
            generated_sleep.write_bytes(b"old converted image")
            unrelated_sleep.write_bytes(b"user file")
            status, body = request("/sleep.bmp", "PUT", b"new image", {"Content-Type": "image/bmp"})
            check(status == 204 and sleep.read_bytes() == b"new image",
                  f"sleep image replacement failed: {status} {body[:200]!r}")
            check(not generated_sleep.exists(), "stale converted sleep image survived replacement")
            check(unrelated_sleep.read_bytes() == b"user file", "sleep invalidation removed user file")

            data = dav.read_bytes()
            put_headers = {"Content-Type": "application/epub+zip"}
            status, body = request("/books/sample.epub", "PUT", dav.read_bytes(), put_headers)
            check(status == 409, f"WebDAV accepted a changed reading-state target: {status} {body[:200]!r}")
            check_state()
            status, body = request("/books/sample.epub", "PUT", original_book, put_headers)
            check(status == 204, f"WebDAV rejected identical book bytes: {status} {body[:200]!r}")
            check_state()

            # A move must refuse an unfinished key update.
            key = sd / "books/sample.epub.key.tmp"
            key.write_bytes(b"saved key")
            for endpoint, fields in (
                ("/rename", {"path": "/books/sample.epub", "name": "renamed.epub"}),
                ("/move", {"path": "/books/sample.epub", "dest": "/"}),
            ):
                status, reply = request(endpoint, "POST", urllib.parse.urlencode(fields).encode(),
                                        {"Content-Type": "application/x-www-form-urlencoded"})
                check(status == 409 and b"Could not move" in reply,
                      f"{endpoint} did not explain its refusal: {status} {reply!r}")
                check_state()
                check(key.read_bytes() == b"saved key", f"{endpoint} changed the key")
            check(not (sd / "books/renamed.epub").exists() and not (sd / "sample.epub").exists(),
                  "web move created a destination")
            key.unlink()

            # Plugin downloads cannot replace a book, key, or reader state.
            fetch = {"url": "https://example.invalid/book", "dest": "/books/sample.epub"}
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            check(status == 409, f"existing book fetch returned {status}: {reply!r}")
            check_state()
            for forbidden in (f"/.crosspoint/{cache.name}/progress.bin", "/books/sample.epub.key",
                              "/.crosspoint/bookmarks/saved.json", "/CROSSP~1/book.bin"):
                fetch["dest"] = forbidden
                status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                        {"Content-Type": "application/json"})
                check(status == 400, f"protected fetch {forbidden} returned {status}: {reply!r}")
                check_state()

            # A new book is accepted only if neither durable references nor
            # sidecars are ambiguous. Inspect the actual saved JSON, not just
            # the in-memory recent list.
            fetch["url"], fetch["dest"] = "https://example.invalid/no-validator", "/books/new.epub"
            original_recent = recent_file.read_bytes()
            for invalid in (b'{"books":"wrong"}', b'{"books":', b'{}',
                            json.dumps({"books": [{"path": "/books/new.epub"}]}).encode(),
                            json.dumps({"books": [], "padding": "x" * 16384}).encode()):
                recent_file.write_bytes(invalid)
                status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                        {"Content-Type": "application/json"})
                check(status == 409, f"uncertain recent state allowed book: {status} {reply!r}")
                check(not (sd / "books/new.epub").exists(), "uncertain state created a book")
            recent_file.write_bytes(original_recent)
            original_state = state_file.read_bytes()
            for invalid in (b'{"openEpubPath":', b'{"openEpubPath": 42}',
                            json.dumps({"openEpubPath": "/BOOKS/NEW.EPUB"}).encode()):
                state_file.write_bytes(invalid)
                status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                        {"Content-Type": "application/json"})
                check(status == 409, f"uncertain open state allowed book: {status} {reply!r}")
            state_file.write_bytes(original_state)
            state_tmp = sd / ".crosspoint/state.json.tmp"
            state_tmp.write_bytes(b"unfinished user state")
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            check(status == 409 and state_tmp.read_bytes() == b"unfinished user state",
                  f"state recovery file was not preserved: {status} {reply!r}")
            state_tmp.unlink()
            for saved_reference, destination in (("/books/Ä.epub", "/books/ä.epub"),
                                                  ("/BOOKS/NEWBOO~1.EPU", "/books/newbook.epub")):
                recent_file.write_text(json.dumps({"books": [{"path": saved_reference}]}))
                fetch["dest"] = destination
                status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                        {"Content-Type": "application/json"})
                check(status == 409 and not (sd / destination.lstrip("/")).exists(),
                      f"ambiguous saved path allowed book: {status} {reply!r}")
            recent_file.write_bytes(original_recent)
            fetch["dest"] = "/books/new.epub"
            orphan = sd / "books/new.epub.key"
            orphan.write_bytes(b"orphaned key")
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            check(status == 409 and orphan.read_bytes() == b"orphaned key",
                  f"orphaned key was not preserved: {status} {reply!r}")
            orphan.unlink()
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            check(status == 200 and json.loads(reply)["complete"], f"new book fetch failed: {status} {reply!r}")
            check((sd / "books/new.epub").read_bytes() == data, "new book fetch has wrong data")
            (sd / "books/new.epub").unlink()

            # Segmented plugin asset fetch keeps the previous file and an
            # unrelated public .part file until its private stage is complete.
            asset = plugin_dir / "network.bin"
            asset.write_bytes(data)
            sentinel_part = plugin_dir / "network.bin.part"
            sentinel_part.write_bytes(b"user part file")
            plugin_asset = "/.crosspoint/plugins/test/network.bin"
            fetch = {"url": "https://example.invalid/book", "plugin": "test", "dest": plugin_asset, "maxBytes": 32,
                     "headers": {"Authorization": "Bearer first"}}
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            first = json.loads(reply)
            check(status == 200 and not first["complete"] and first["bytes"] == 32,
                  f"first fetch segment failed: {status} {reply!r}")
            check_state()
            status, reply = request("/books/sample.epub", "DELETE")
            check(status == 503, f"DELETE during segmented fetch returned {status}: {reply!r}")
            fetch["offset"] = 31
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            check(status == 409, f"wrong segment offset returned {status}: {reply!r}")
            fetch["offset"], fetch["maxBytes"] = 32, 0
            fetch["url"] = "https://example.invalid/different-book"
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            check(status == 409, f"changed fetch source returned {status}: {reply!r}")
            check_state()
            fetch["url"] = "https://example.invalid/book"
            fetch["headers"]["Authorization"] = "Bearer second"
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            check(status == 409, f"changed fetch credentials returned {status}: {reply!r}")
            check_state()
            fetch["headers"]["Authorization"] = "Bearer first"
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            check(status == 200 and json.loads(reply)["complete"], f"fetch completion failed: {status} {reply!r}")
            check(asset.read_bytes() == incoming, "segmented asset fetch changed its contents")
            check_state()
            check(sentinel_part.read_bytes() == b"user part file", "fetch changed the user's .part file")
            sentinel_part.unlink()

            fetch["offset"], fetch["maxBytes"] = 0, 32
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            check(status == 200 and not json.loads(reply)["complete"], f"second fetch did not segment: {reply!r}")
            routes["routes"][0]["headers"]["ETag"] = '"v2"'
            (root / "routes.json").write_text(json.dumps(routes))
            fetch["offset"], fetch["maxBytes"] = 32, 0
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            check(status == 502 and not json.loads(reply)["complete"], f"changed ETag accepted: {status} {reply!r}")
            check(asset.read_bytes() == incoming, "changed ETag replaced asset")
            check_state()
            # A bounded request must stop when the server ignores Range, keep
            # the original private stage and avoid touching the user file.
            sentinel_part.write_bytes(b"user part file")
            large_response = root / "large-ignored-range.bin"
            large_response.write_bytes(b"0123456789abcdef" * 65536)

            def begin_ignored(url):
                fetch = {"url": url, "plugin": "test", "dest": plugin_asset, "maxBytes": 32}
                status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                        {"Content-Type": "application/json"})
                result = json.loads(reply)
                check(status == 200 and not result["complete"] and result["bytes"] == 32,
                      f"initial segment failed: {status} {reply!r}")
                fetch["offset"] = 32
                return fetch

            def refuse_bounded(fetch):
                stages = list((sd / ".crosspoint/.transfer").glob("*/NEW.PRT"))
                check(len(stages) == 1, f"expected one private stage, found {stages}")
                before = stages[0].stat().st_size
                status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                        {"Content-Type": "application/json"})
                result = json.loads(reply)
                check(status in (200, 502) and result.get("error") == "range unsupported" and
                      not result["complete"] and result["bytes"] == 32,
                      f"bounded ignored Range was not refused: {status} {reply!r}")
                check(stages[0].exists() and stages[0].stat().st_size == before and before <= 32,
                      "bounded ignored Range changed or grew the private stage")
                check(sentinel_part.read_bytes() == b"user part file", "bounded retry changed user's .part")
                check_state()

            def retry_unbounded(fetch):
                fetch["maxBytes"] = 0
                return request("/api/fetch", "POST", json.dumps(fetch).encode(),
                               {"Content-Type": "application/json"})

            ignored_range["headers"] = {"ETag": '\"v1\"'}
            ignored_range["body_file"] = str(large_response)
            (root / "routes.json").write_text(json.dumps(routes))
            previous = asset.read_bytes()
            fetch = begin_ignored("https://example.invalid/range-ignored")
            refuse_bounded(fetch)
            check(asset.read_bytes() == previous, "bounded refusal replaced the destination")
            status, reply = retry_unbounded(fetch)
            check(status == 200 and json.loads(reply)["complete"], f"explicit restart failed: {status} {reply!r}")
            check(asset.read_bytes() == large_response.read_bytes(), "explicit restart changed the asset")
            check_state()

            # A full 200 with a changed ETag must not replace the destination.
            ignored_range["headers"] = {"ETag": '\"v2\"'}
            ignored_range["body_file"] = str(dav)
            (root / "routes.json").write_text(json.dumps(routes))
            previous = asset.read_bytes()
            fetch = begin_ignored("https://example.invalid/range-ignored")
            refuse_bounded(fetch)
            status, reply = retry_unbounded(fetch)
            check(status == 502 and not json.loads(reply)["complete"], f"changed ETag accepted: {status} {reply!r}")
            check(asset.read_bytes() == previous, "changed ETag replaced the destination")
            check_state()

            # A truncated response after an explicit restart cannot publish.
            ignored_range["headers"] = {"ETag": '\"v1\"', "Content-Length": "10"}
            ignored_range.pop("body_file")
            ignored_range["body"] = "abc"
            (root / "routes.json").write_text(json.dumps(routes))
            fetch = begin_ignored("https://example.invalid/range-ignored")
            refuse_bounded(fetch)
            status, reply = retry_unbounded(fetch)
            check(status == 502 and not json.loads(reply)["complete"], f"short restart accepted: {status} {reply!r}")
            check(asset.read_bytes() == previous, "short restart replaced the destination")
            check_state()

            # The full response still has to be for the same final resource.
            fetch = begin_ignored("https://example.invalid/restart-redirect")
            restart_redirect["headers"]["Location"] = "/restart-b"
            (root / "routes.json").write_text(json.dumps(routes))
            refuse_bounded(fetch)
            status, reply = retry_unbounded(fetch)
            check(status == 502 and not json.loads(reply)["complete"], f"changed restart target accepted: {status} {reply!r}")
            check(asset.read_bytes() == previous, "changed restart target replaced the destination")
            check_state()
            sentinel_part.unlink()

            fetch = {"url": "https://example.invalid/no-validator", "plugin": "test", "dest": plugin_asset, "maxBytes": 32}
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            check(status == 200 and json.loads(reply)["complete"], f"unvalidated full fetch failed: {status} {reply!r}")
            check_state()

            fetch = {"url": "https://example.invalid/redirect", "plugin": "test", "dest": plugin_asset, "maxBytes": 32}
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            check(status == 200 and not json.loads(reply)["complete"], f"redirected fetch failed: {status} {reply!r}")
            routes["routes"][3]["headers"]["Location"] = "/target-b"
            (root / "routes.json").write_text(json.dumps(routes))
            fetch["offset"], fetch["maxBytes"] = 32, 0
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            check(status == 502 and not json.loads(reply)["complete"], f"changed redirect accepted: {status} {reply!r}")
            check_state()

            sentinel_tmp = plugin_dir / "network.bin.tmp"
            sentinel_tmp.write_bytes(b"user temporary file")
            boundary = "PluginTransferTest"
            prefix = (f'--{boundary}\r\nContent-Disposition: form-data; name="file"; '
                      'filename="sample.epub"\r\nContent-Type: application/octet-stream\r\n\r\n').encode()
            body = prefix + data + f"\r\n--{boundary}--\r\n".encode()
            status, reply = request("/api/plugin-fs?plugin=test&path=" + urllib.parse.quote(plugin_asset), "POST", body,
                                    {"Content-Type": f"multipart/form-data; boundary={boundary}"})
            check(status == 200 and json.loads(reply)["ok"], f"plugin write failed: {status} {reply!r}")
            check_state()
            check(sentinel_tmp.read_bytes() == b"user temporary file", "plugin write changed user's .tmp file")
            for external in ("/books/external.bin", "/books/sample.epub.meta.json"):
                path = sd / external.lstrip("/")
                path.write_bytes(b"user data")
                fetch = {"url": "https://example.invalid/book", "plugin": "test", "dest": external}
                status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                        {"Content-Type": "application/json"})
                check(status == 409 and path.read_bytes() == b"user data",
                      f"external fetch overwrote {external}: {status} {reply!r}")
                status, reply = request("/api/plugin-fs?plugin=test&path=" + urllib.parse.quote(external),
                                        "POST", body, {"Content-Type": f"multipart/form-data; boundary={boundary}"})
                check(status == 409 and path.read_bytes() == b"user data",
                      f"external plugin write overwrote {external}: {status} {reply!r}")
                path.unlink()
            for forbidden in ("/books/sample.epub", "/books/sample.epub.key",
                              f"/.crosspoint/{cache.name}/progress.bin"):
                status, reply = request("/api/plugin-fs?plugin=test&path=" + urllib.parse.quote(forbidden), "POST", body,
                                        {"Content-Type": f"multipart/form-data; boundary={boundary}"})
                check(status == 400, f"protected plugin write {forbidden} returned {status}: {reply!r}")
                check_state()
            sentinel_tmp.unlink()
            asset.unlink()


            boundary = "CrossPointTransferTest"
            prefix = (f'--{boundary}\r\nContent-Disposition: form-data; name="file"; '
                      'filename="sample.epub"\r\nContent-Type: application/epub+zip\r\n\r\n').encode()
            suffix = f"\r\n--{boundary}--\r\n".encode()
            headers = {"Content-Type": f"multipart/form-data; boundary={boundary}"}
            status, reply = request("/upload?path=/books&overwrite=1", "POST",
                                    prefix + multipart.read_bytes() + suffix, headers)
            check(status == 409, f"multipart accepted a changed reading-state target: {status} {reply[:200]!r}")
            check_state()
            status, reply = request("/upload?path=/books&overwrite=1", "POST", prefix + original_book + suffix, headers)
            check(status == 200, f"multipart rejected an identical book: {status} {reply[:200]!r}")
            check_state()

            # COPY and MOVE preserve data and saved state.
            copy_source = sd / "books/copy-source.epub"
            copy_source.write_bytes(dav.read_bytes())
            destination_header = {"Destination": "/books/sample.epub"}
            status, reply = request("/books/copy-source.epub", "COPY", headers=destination_header)
            check(status == 409, f"WebDAV COPY accepted a changed reading-state target: {status} {reply[:200]!r}")
            check_state()
            check(copy_source.read_bytes() == dav.read_bytes(), "COPY changed source")
            copy_source.write_bytes(original_book)
            status, reply = request("/books/copy-source.epub", "COPY", headers=destination_header)
            check(status == 204, f"WebDAV COPY rejected identical bytes: {status} {reply[:200]!r}")
            check_state()
            # A stateful source must never overwrite another book.
            status, reply = request("/books/sample.epub", "MOVE", headers={"Destination": "/books/copy-source.epub"})
            check(status == 409, f"stateful book MOVE overwrote an existing destination: {status}: {reply[:200]!r}")
            check_state()
            notes = sd / "books/notes.txt"
            notes.write_bytes(b"ordinary file")
            status, reply = request("/books/notes.txt", "MOVE", headers={"Destination": "/books/moved.txt"})
            check(status == 201, f"stateless file MOVE returned {status}: {reply[:200]!r}")
            check(not notes.exists() and (sd / "books/moved.txt").read_bytes() == b"ordinary file",
                  "ordinary file MOVE did not preserve contents")
            (sd / "books/moved.txt").unlink()
            alias = sd / "books/alias.epub"
            os.link(book, alias)
            status, reply = request("/books/alias.epub", "COPY", headers={"Destination": "/books/sample.epub"})
            check(status == 409, f"alias COPY returned {status}: {reply[:200]!r}")
            check_state()
            alias.unlink()
            temporary = sd / "books/upload.tmp"
            temporary.write_bytes(multipart.read_bytes())
            status, reply = request("/books/upload.tmp", "MOVE", headers={"Destination": "/books/sample.epub"})
            check(status == 409, f"temporary MOVE accepted a changed reading-state target: {status} {reply[:200]!r}")
            check(temporary.read_bytes() == multipart.read_bytes(), "rejected MOVE changed source")
            check_state()
            temporary.write_bytes(original_book)
            status, reply = request("/books/upload.tmp", "MOVE", headers=destination_header)
            check(status == 204, f"identical temporary MOVE returned {status}: {reply[:200]!r}")
            check(not temporary.exists(), "MOVE left identical source behind")
            check_state()
            copy_source.unlink()

            # Re-upload a deleted book with its original cache still on the SD card.
            book.unlink()
            sentinel = sd / "books/other.txt"
            sentinel.write_bytes(b"keep original")
            data = websocket.read_bytes()
            with socket.create_connection(("127.0.0.1", port + 1), timeout=10) as ws:
                handshake = (f"GET / HTTP/1.1\r\nHost: 127.0.0.1:{port + 1}\r\n"
                             "Upgrade: websocket\r\nConnection: Upgrade\r\n"
                             "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                             "Sec-WebSocket-Version: 13\r\n\r\n")
                ws.sendall(handshake.encode())
                response = b""
                while b"\r\n\r\n" not in response:
                    chunk = ws.recv(4096)
                    check(bool(chunk), "WebSocket closed during handshake")
                    response += chunk
                check(b"101 Switching Protocols" in response, f"WebSocket handshake failed: {response!r}")
                ws_send(ws, 1, f"START:sample.epub:{len(data)}:/books".encode())
                ready = ws_receive(ws)
                check(ready == "READY", f"WebSocket upload was not ready: {ready}")
                status, reply = request("/books/other.txt", "DELETE")
                check(status == 503, f"concurrent WebDAV DELETE returned {status}: {reply[:200]!r}")
                check(sentinel.read_bytes() == b"keep original", "concurrent DELETE changed its target")
                ws_send(ws, 2, data)
                messages = []
                while len(messages) < 5 and (not messages or not messages[-1].startswith("ERROR:")):
                    messages.append(ws_receive(ws))
                check(messages and messages[-1].startswith("ERROR:Destination has saved reading state"),
                      f"WebSocket accepted an orphaned reading-state target: {messages}")
                check(not book.exists() and read_saved_progress(progress) == saved,
                      "WebSocket changed an orphaned reading-state target")

                ws_send(ws, 1, f"START:incoming.epub:{len(data)}:/books".encode())
                ready = ws_receive(ws)
                check(ready == "READY", f"fresh WebSocket upload was not ready: {ready}")
                ws_send(ws, 2, data)
                messages = []
                while len(messages) < 5 and (not messages or messages[-1] != "DONE"):
                    messages.append(ws_receive(ws))
                check(messages and messages[-1] == "DONE", f"fresh WebSocket upload did not finish: {messages}")
            incoming_book = sd / "books/incoming.epub"
            check(incoming_book.read_bytes() == data, "fresh WebSocket upload changed bytes")
            incoming_book.unlink()
            book.write_bytes(initial.read_bytes())
            check_state()
            sentinel.unlink()
        finally:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
    for name in ("recent-ref.txt", "open-ref.txt"):
        (sd / "books" / name).unlink()
    (sd / "books/empty-ref.txt").unlink()

    reopen_script = (
        "0:WAIT:Entering activity: Home;200:TAP:180,345;"
        "0:WAIT:SCREEN:.*SD card.*books;200:TAP:150,140;"
        "0:WAIT:SCREEN:.*sample;200:TAP:150,140;"
        "0:WAIT:SCREEN:.*2/;400:QUIT"
    )
    run_simulator(binary, repo, root, sd, port, "reopen", reopen_script,
                  [r"Loaded cache: 0, 1", r"SCREEN:.*QUIET.*2/"])
    check(book.read_bytes() == initial.read_bytes(), "book changed before reopening")

    # Wi-Fi connection drains plugin event outboxes. An ordinary asset update
    # must keep user-named staging files; book/state targets and failed HTTP
    # responses must retain both the destination and the queued event.
    (sd / ".crosspoint/wifi.json").write_text(json.dumps({
        "lastConnectedSsid": "Simulator WiFi (fake)",
        "credentials": [{"ssid": "Simulator WiFi (fake)", "password": "",
                         "password_len": 0, "password_crc32": 0}],
    }))
    routes = {"unmatched": "fail", "routes": [
        {"method": "GET", "url": "https://example.invalid/event-ok", "body": "new image"},
        {"method": "GET", "url": "https://example.invalid/event-error", "status": 503, "body": "error"},
    ]}
    (root / "routes.json").write_text(json.dumps(routes))
    event_cases = (("asset", "/sleep.bmp", "event-ok"),
                   ("owned", "/.crosspoint/plugins/owned/image.bmp", "event-ok"),
                   ("book", "/books/sample.epub", "event-ok"),
                   ("state", f"/.crosspoint/{cache.name}/progress.bin", "event-ok"),
                   ("error", "/failed.bmp", "event-error"))
    for name, dest, route in event_cases:
        plugin = sd / ".crosspoint/plugins" / name
        plugin.mkdir(parents=True)
        (plugin / "device.json").write_text(json.dumps({"events": {"reader.open": {"download": {
            "url": f"https://example.invalid/{route}", "dest": dest}}}}))
        (plugin / "events.jsonl").write_text('{"e":"reader.open","vars":{}}\n')
    for name, value in (("sleep.bmp", b"old image"), ("sleep.bmp.part", b"user part"),
                        ("sleep.bmp.bak", b"user backup"), ("failed.bmp", b"old failed image")):
        (sd / name).write_bytes(value)
    (sd / ".crosspoint/plugins/owned/image.bmp").write_bytes(b"old owned image")
    event_script = ("0:WAIT:Entering activity: Home;200:TAP:180,562;"
                    "0:WAIT:SCREEN:.*Create Hotspot;200:CONFIRM;"
                    "0:WAIT:Connected with saved/open credentials;600:QUIT")
    run_simulator(binary, repo, root, sd, port, "event-downloads", event_script,
                  [r"Connected with saved/open credentials"])
    check((sd / "sleep.bmp").read_bytes() == b"old image", "event replaced user's sleep image")
    check((sd / ".crosspoint/plugins/owned/image.bmp").read_bytes() == b"new image",
          "event did not update its own asset")
    check((sd / "sleep.bmp.part").read_bytes() == b"user part" and
          (sd / "sleep.bmp.bak").read_bytes() == b"user backup", "event update changed user staging files")
    check((sd / "failed.bmp").read_bytes() == b"old failed image", "failed event changed its destination")
    check(book.read_bytes() == initial.read_bytes() and read_saved_progress(progress) == saved,
          "event download changed book or progress")
    for name in ("asset", "book", "state", "error"):
        check((sd / ".crosspoint/plugins" / name / "events.jsonl").exists(), f"{name} event was dropped")
    check(not (sd / ".crosspoint/plugins/owned/events.jsonl").exists(), "successful event was not consumed")
    print("PASS queued plugin events preserve books, progress and user staging files")
    print("PASS WebDAV PUT/COPY/MOVE, and multipart replacements preserve progress and links")
    print("PASS WebSocket upload preserves orphaned state and blocks concurrent DELETE")
    print("PASS reopened the original book on the same page after guarded transfers")


def run_plugin_catalog_staging(binary, repo, root):
    # Run each case with an isolated SD card and the actual catalog UI. The
    # stale token forces a 401, password refresh, and a second browse request.
    for name, auth_status, browse_status, screen, expected_token in (
        ("catalog-success", 200, 200, "Catalog Entry", "new"),
        ("catalog-auth-failure", 503, 200, "Not signed in", "old"),
        ("catalog-browse-failure", 200, 503, "Failed to fetch feed", "new"),
    ):
        case = root / name
        sd = case / "sd"
        plugin = sd / ".crosspoint/plugins/test"
        plugin.mkdir(parents=True)
        (sd / ".crosspoint/settings.json").write_text(json.dumps({
            "pluginsEnabled": 1, "pluginHubPromptHidden": 1,
        }))
        (sd / ".crosspoint/wifi.json").write_text(json.dumps({
            "lastConnectedSsid": "Simulator WiFi (fake)",
            "credentials": [{"ssid": "Simulator WiFi (fake)", "password": "",
                             "password_len": 0, "password_crc32": 0}],
        }))
        (plugin / "device.json").write_text(json.dumps({
            "title": "Test Catalog",
            "token": {"file": "token.json", "path": "token"},
            "browse": {"url": "https://catalog.invalid/list",
                       "headers": {"Authorization": "Bearer {token}"}},
            "auth": {"type": "password", "request": {"url": "https://catalog.invalid/auth"}},
        }))
        (plugin / "token.json").write_text('{"token":"old"}')
        sentinels = {
            sd / ".pcat_tmp.json": b"user catalog file",
            sd / ".pcat_tmp.json.part": b"user catalog part",
            sd / ".pcat_tmp.json.bak": b"user catalog backup",
            plugin / "token.json.part": b"user token part",
            plugin / "token.json.bak": b"user token backup",
            sd / ".crosspoint/.bundle-stage-0/0": b"interrupted prior stage",
        }
        for path, value in sentinels.items():
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(value)
        routes = {"unmatched": "fail", "routes": [
            {"method": "GET", "url": "https://catalog.invalid/list", "status": 401,
             "request_headers": {"Authorization": "Bearer old"}, "body": "expired"},
            {"method": "POST", "url": "https://catalog.invalid/auth", "status": auth_status,
             "body": {"access_token": "new"} if auth_status == 200 else "unavailable"},
            {"method": "GET", "url": "https://catalog.invalid/list", "status": browse_status,
             "request_headers": {"Authorization": "Bearer new"},
             "body": [{"title": "Catalog Entry"}] if browse_status == 200 else "unavailable"},
        ]}
        (case / "routes.json").write_text(json.dumps(routes))
        script = ("0:WAIT:Entering activity: Home;400:TAP:180,510;"
                  "0:WAIT:SCREEN:.*Plugins.*Test Catalog;400:CONFIRM;"
                  f"0:WAIT:SCREEN:.*{screen};400:TAP:28,60;"
                  "0:WAIT:SCREEN:.*Plugins.*Test Catalog;400:QUIT")
        run_simulator(binary, repo, case, sd, choose_ports(), name, script,
                      [rf"SCREEN:.*Test Catalog.*{screen}"])
        check(json.loads((plugin / "token.json").read_text())["token"] == expected_token,
              f"{name}: wrong token after request")
        for path, value in sentinels.items():
            check(path.read_bytes() == value, f"{name}: changed user file {path}")
        check(not (sd / ".crosspoint/.bundle-stage-1").exists(),
              f"{name}: catalog staging directory was not cleaned up")
    print("PASS plugin catalog token refresh and request failures preserve user files")


def run_plugin_catalog_errors(binary, repo, root):
    # Exercise both a direct file error and an error from a download URL API.
    for name, url_path, status, body, expected in (
        ("catalog-file-http", "", 404, "not found", r"Download failed.*HTTP 404"),
        ("catalog-url-error", "url", 429, {"error": "Try later"}, r"Download failed.*HTTP 429.*Try.*later"),
        ("catalog-url-message", "url", 503, {"error": "", "message": "Maintenance"},
         r"Download failed.*HTTP 503.*Maintenance"),
        ("catalog-url-invalid", "url", 502, "not json", r"Download failed.*HTTP 502"),
        ("catalog-url-large", "url", 400, {"error": "A" * 9000}, r"Download failed.*HTTP 400"),
    ):
        case = root / name
        sd = case / "sd"
        plugin = sd / ".crosspoint/plugins/test"
        plugin.mkdir(parents=True)
        (sd / "books").mkdir()
        (sd / ".crosspoint/settings.json").write_text(json.dumps({
            "pluginsEnabled": 1, "pluginHubPromptHidden": 1,
        }))
        (sd / ".crosspoint/wifi.json").write_text(json.dumps({
            "lastConnectedSsid": "Simulator WiFi (fake)",
            "credentials": [{"ssid": "Simulator WiFi (fake)", "password": "",
                             "password_len": 0, "password_crc32": 0}],
        }))
        download = {"url": "https://catalog.invalid/file", "dest_dir": "/books", "filename": "guide.pdf"}
        if url_path:
            download["url_path"] = url_path
        (plugin / "device.json").write_text(json.dumps({
            "title": "Test Catalog", "browse": {"url": "https://catalog.invalid/list"}, "download": download,
        }))
        (case / "routes.json").write_text(json.dumps({"unmatched": "fail", "routes": [
            {"method": "GET", "url": "https://catalog.invalid/list", "body": [{"title": "Catalog Entry"}]},
            {"method": "GET", "url": "https://catalog.invalid/file", "status": status, "body": body},
        ]}))
        script = ("0:WAIT:Entering activity: Home;400:TAP:180,510;"
                  "0:WAIT:SCREEN:.*Plugins.*Test Catalog;400:CONFIRM;"
                  "0:WAIT:SCREEN:.*Catalog Entry;400:CONFIRM;"
                  f"0:WAIT:SCREEN:.*{expected};400:QUIT")
        run_simulator(binary, repo, case, sd, choose_ports(), name, script, [rf"SCREEN:.*{expected}"])
        check(not (sd / "books/guide.pdf").exists(), f"{name}: error published a file")
        if name == "catalog-url-large":
            check("HTTP 400: " not in (case / f"{name}.log").read_text(), "oversized reason was displayed")
    print("PASS plugin catalog HTTP errors show useful detail without publishing")


def run_plugin_catalog_destinations(binary, repo, root):
    # A catalog controls both download names and sidecar paths. Neither may
    # replace an existing user file, even inside its own plugin directory.
    for name, existing, expected_screen in (
        ("catalog-existing-file", True, "already.*exists"),
        ("catalog-existing-plugin-sidecar", False, "Download complete"),
    ):
        case = root / name
        sd = case / "sd"
        plugin = sd / ".crosspoint/plugins/test"
        plugin.mkdir(parents=True)
        (sd / "books").mkdir()
        (sd / ".crosspoint/settings.json").write_text(json.dumps({
            "pluginsEnabled": 1, "pluginHubPromptHidden": 1,
        }))
        (sd / ".crosspoint/wifi.json").write_text(json.dumps({
            "lastConnectedSsid": "Simulator WiFi (fake)",
            "credentials": [{"ssid": "Simulator WiFi (fake)", "password": "",
                             "password_len": 0, "password_crc32": 0}],
        }))
        (plugin / "device.json").write_text(json.dumps({
            "title": "Test Catalog",
            "browse": {"url": "https://catalog.invalid/list"},
            "download": {
                "url": "https://catalog.invalid/file", "dest_dir": "/books", "filename": "guide.pdf",
                "sidecar": {"path": "/.crosspoint/plugins/test/config.json", "body": "remote replacement"},
            },
        }))
        sidecar = plugin / "config.json"
        sidecar.write_bytes(b"user plugin settings")
        destination = sd / "books/guide.pdf"
        if existing:
            destination.write_bytes(b"user document")
        (case / "routes.json").write_text(json.dumps({"unmatched": "fail", "routes": [
            {"method": "GET", "url": "https://catalog.invalid/list", "body": [{"title": "Catalog Entry"}]},
            {"method": "GET", "url": "https://catalog.invalid/file", "body": "new document"},
        ]}))
        script = ("0:WAIT:Entering activity: Home;400:TAP:180,510;"
                  "0:WAIT:SCREEN:.*Plugins.*Test Catalog;400:CONFIRM;"
                  "0:WAIT:SCREEN:.*Catalog Entry;400:CONFIRM;"
                  f"0:WAIT:SCREEN:.*{expected_screen};400:QUIT")
        run_simulator(binary, repo, case, sd, choose_ports(), name, script,
                      [rf"SCREEN:.*{expected_screen}"])
        check(destination.read_bytes() == (b"user document" if existing else b"new document"),
              f"{name}: unexpected download contents")
        check(sidecar.read_bytes() == b"user plugin settings", f"{name}: overwritten plugin sidecar")
    print("PASS plugin catalog downloads and sidecars preserve existing user files")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    default_repo = Path(__file__).resolve().parents[2]
    parser.add_argument("--repo", type=Path, default=default_repo)
    parser.add_argument("--binary", type=Path)
    parser.add_argument("--keep-artifacts", action="store_true")
    args = parser.parse_args()
    repo = args.repo.resolve()
    binary = (args.binary or repo / ".pio/build/simulator_picco/program").resolve(strict=True)
    root = Path(tempfile.mkdtemp(prefix="crosspoint-transfer-e2e-"))
    try:
        run(binary, repo, root)
        run_plugin_catalog_staging(binary, repo, root)
        run_plugin_catalog_errors(binary, repo, root)
        run_plugin_catalog_destinations(binary, repo, root)
    except Exception:
        print(f"Artifacts retained for diagnosis: {root}", file=sys.stderr)
        raise
    else:
        if args.keep_artifacts:
            print(f"Artifacts: {root}")
        else:
            shutil.rmtree(root)


if __name__ == "__main__":
    main()
