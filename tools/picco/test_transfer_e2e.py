#!/usr/bin/env python3
"""Exercise real simulator uploads and reopening a book with saved progress."""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time
import urllib.error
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
    for path, marker in ((initial, "quiet"), (dav, "ALIVE"), (multipart, "BRAVE"), (websocket, "SWIFT")):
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
    saved = progress.read_bytes()
    check(saved[:4] == b"\0\0\1\0", f"unexpected saved position: {saved.hex()}")
    links = cache / "links.bin"
    saved_links = b"\1\1\0\0\0"
    links.write_bytes(saved_links)

    settings_file = sd / ".crosspoint/settings.json"
    settings = json.loads(settings_file.read_text()) if settings_file.exists() else {}
    settings["pluginsEnabled"] = 1
    settings_file.write_text(json.dumps(settings))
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
    (root / "routes.json").write_text(json.dumps(routes))

    def check_state(expected):
        check(book.read_bytes() == expected, "uploaded book bytes differ")
        check(progress.read_bytes() == saved, "upload changed saved progress")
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

            data = dav.read_bytes()
            status, body = request("/books/sample.epub", "PUT", data, {"Content-Type": "application/epub+zip"})
            check(status == 204, f"WebDAV replacement returned {status}: {body[:200]!r}")
            check_state(data)

            # Segmented plugin fetch leaves both the old book and an unrelated
            # public .part file intact until its private stage is complete.
            sentinel_part = sd / "books/sample.epub.part"
            sentinel_part.write_bytes(b"user part file")
            fetch = {"url": "https://example.invalid/book", "dest": "/books/sample.epub", "maxBytes": 32,
                     "headers": {"Authorization": "Bearer first"}}
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            first = json.loads(reply)
            check(status == 200 and not first["complete"] and first["bytes"] == 32,
                  f"first fetch segment failed: {status} {reply!r}")
            check_state(data)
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
            check_state(data)
            fetch["url"] = "https://example.invalid/book"
            fetch["headers"]["Authorization"] = "Bearer second"
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            check(status == 409, f"changed fetch credentials returned {status}: {reply!r}")
            check_state(data)
            fetch["headers"]["Authorization"] = "Bearer first"
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            check(status == 200 and json.loads(reply)["complete"], f"fetch completion failed: {status} {reply!r}")
            check_state(incoming)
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
            check_state(incoming)
            fetch = {"url": "https://example.invalid/no-validator", "dest": "/books/sample.epub", "maxBytes": 32}
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            check(status == 200 and json.loads(reply)["complete"], f"unvalidated full fetch failed: {status} {reply!r}")
            check_state(data)

            fetch = {"url": "https://example.invalid/redirect", "dest": "/books/sample.epub", "maxBytes": 32}
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            check(status == 200 and not json.loads(reply)["complete"], f"redirected fetch failed: {status} {reply!r}")
            routes["routes"][3]["headers"]["Location"] = "/target-b"
            (root / "routes.json").write_text(json.dumps(routes))
            fetch["offset"], fetch["maxBytes"] = 32, 0
            status, reply = request("/api/fetch", "POST", json.dumps(fetch).encode(),
                                    {"Content-Type": "application/json"})
            check(status == 502 and not json.loads(reply)["complete"], f"changed redirect accepted: {status} {reply!r}")
            check_state(data)

            sentinel_tmp = sd / "books/sample.epub.tmp"
            sentinel_tmp.write_bytes(b"user temporary file")
            boundary = "PluginTransferTest"
            prefix = (f'--{boundary}\r\nContent-Disposition: form-data; name="file"; '
                      'filename="sample.epub"\r\nContent-Type: application/octet-stream\r\n\r\n').encode()
            body = prefix + data + f"\r\n--{boundary}--\r\n".encode()
            status, reply = request("/api/plugin-fs?plugin=test&path=/books/sample.epub", "POST", body,
                                    {"Content-Type": f"multipart/form-data; boundary={boundary}"})
            check(status == 200 and json.loads(reply)["ok"], f"plugin write failed: {status} {reply!r}")
            check_state(data)
            check(sentinel_tmp.read_bytes() == b"user temporary file", "plugin write changed user's .tmp file")
            sentinel_tmp.unlink()

            data = multipart.read_bytes()
            boundary = "CrossPointTransferTest"
            prefix = (f'--{boundary}\r\nContent-Disposition: form-data; name="file"; '
                      'filename="sample.epub"\r\nContent-Type: application/epub+zip\r\n\r\n').encode()
            body = prefix + data + f"\r\n--{boundary}--\r\n".encode()
            status, reply = request("/upload?path=/books&overwrite=1", "POST", body,
                                    {"Content-Type": f"multipart/form-data; boundary={boundary}"})
            check(status == 200, f"multipart replacement returned {status}: {reply[:200]!r}")
            check_state(data)

            # COPY and MOVE preserve data and saved state.
            copy_source = sd / "books/copy-source.epub"
            copy_source.write_bytes(dav.read_bytes())
            status, reply = request("/books/copy-source.epub", "COPY", headers={"Destination": "/books/sample.epub"})
            check(status == 204, f"WebDAV COPY returned {status}: {reply[:200]!r}")
            check_state(dav.read_bytes())
            check(copy_source.read_bytes() == dav.read_bytes(), "COPY changed source")
            status, reply = request("/books/sample.epub", "MOVE", headers={"Destination": "/books/moved.epub"})
            check(status == 409, f"stateful book MOVE returned {status}: {reply[:200]!r}")
            check_state(dav.read_bytes())
            # A bookmark or an interrupted bookmark save is source reading state.
            marked = sd / "books/marked.epub"
            marked.write_bytes(dav.read_bytes())
            bookmarks_dir = sd / ".crosspoint/bookmarks"
            bookmarks_dir.mkdir(exist_ok=True)
            for suffix in ("", ".tmp"):
                bookmark = bookmarks_dir / ("books_marked.json" + suffix)
                bookmark.write_bytes(b"saved bookmark")
                status, reply = request("/books/marked.epub", "MOVE", headers={"Destination": "/books/moved.epub"})
                check(status == 409, f"bookmarked MOVE returned {status}: {reply[:200]!r}")
                check(marked.read_bytes() == dav.read_bytes() and bookmark.read_bytes() == b"saved bookmark",
                      "rejected MOVE changed source or bookmark")
                check(not (sd / "books/moved.epub").exists(), "rejected MOVE created destination")
                bookmark.unlink()
            marked.unlink()
            for name in ("recent-ref.txt", "open-ref.txt"):
                status, reply = request(f"/books/{name}", "MOVE", headers={"Destination": "/books/moved.txt"})
                check(status == 409, f"referenced MOVE returned {status}: {reply[:200]!r}")
                check((sd / "books" / name).read_bytes() == b"referenced file",
                      "rejected MOVE changed a referenced file")
                check(not (sd / "books/moved.txt").exists(), "rejected MOVE created destination")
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
            check_state(dav.read_bytes())
            alias.unlink()
            temporary = sd / "books/upload.tmp"
            temporary.write_bytes(multipart.read_bytes())
            status, reply = request("/books/upload.tmp", "MOVE", headers={"Destination": "/books/sample.epub"})
            check(status == 204, f"temporary MOVE returned {status}: {reply[:200]!r}")
            check(not temporary.exists(), "MOVE left source behind")
            check_state(multipart.read_bytes())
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
                while len(messages) < 5 and (not messages or messages[-1] != "DONE"):
                    messages.append(ws_receive(ws))
                check(messages and messages[-1] == "DONE", f"WebSocket upload did not finish: {messages}")
            check_state(data)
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
                  [r"Loaded cache: 0, 1", r"SCREEN:.*SWIFT.*2/"])
    check(book.read_bytes() == websocket.read_bytes(), "book changed before reopening")
    print("PASS WebDAV PUT/COPY/MOVE, and multipart replacements preserve progress and links")
    print("PASS WebSocket upload preserves orphaned state and blocks concurrent DELETE")
    print("PASS reopened the uploaded book at the saved page with new content")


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
