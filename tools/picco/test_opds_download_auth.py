#!/usr/bin/env python3
"""Check guarded OPDS downloads can authenticate without leaking credentials."""
import json
import tempfile
from pathlib import Path

import smoke
import test_font_flow as flow


def main() -> None:
    repo = smoke.ROOT
    root = Path(tempfile.mkdtemp(prefix="opds-download-auth-"))
    catalog = "http://opds.invalid/root"
    own_book = "http://opds.invalid/book.epub"
    other_book = "http://other.invalid/book.epub"
    oauth = {"authentication": [{"type": "http://opds-spec.org/auth/oauth/password",
                                 "links": [{"rel": "authenticate", "href": "/token"}]}]}
    entry_steps = ["0:WAIT:SCREEN:.*OPDS Browser", "200:TAP:180,500"]
    open_book = ["0:WAIT:SCREEN:.*Fixture Catalog.*Fixture Book", "200:CONFIRM",
                 "0:WAIT:SCREEN:.*About this book", "200:CONFIRM"]

    def seed(sd: Path, existing: bool = False) -> None:
        (sd / ".crosspoint/opds.json").write_text(json.dumps({"servers": [{
            "name": "Test Catalog", "url": "opds.invalid/root", "username": "reader", "password": "secret"}]}))
        if existing:
            (sd / "Fixture Author - Fixture Book.epub").write_bytes(b"existing user book")

    def routes(url: str, status: int = 401) -> dict:
        feed = {"metadata": {"title": "Fixture Catalog"}, "publications": [{
            "metadata": {"title": "Fixture Book", "author": "Fixture Author"},
            "links": [{"rel": "http://opds-spec.org/acquisition/open-access", "href": url,
                       "type": "application/epub+zip"}]}]}
        return {"unmatched": "fail", "routes": [
            {"method": "GET", "url": catalog, "headers": {"Content-Type": "application/opds+json"}, "body": feed},
            {"method": "GET", "url": url, "request_headers": {"Authorization": "Bearer access"},
             "body_file": str(smoke.FIXTURE)},
            {"method": "GET", "url": url, "status": status, "body": oauth},
            {"method": "POST", "url": "http://opds.invalid/token",
             "body": {"access_token": "access", "refresh_token": "refresh"}},
        ]}

    try:
        output = flow.run(repo, root, "same-origin", routes(own_book), open_book + [
            "0:WAIT:OAuth password grant succeeded", "0:WAIT:SCREEN:.*Fixture Catalog.*Fixture Book", "500:QUIT"],
            setup_sd=seed, entry_steps=entry_steps)
        sd = root / "same-origin/sd"
        assert (sd / "Fixture Author - Fixture Book.epub").read_bytes() == smoke.FIXTURE.read_bytes()
        assert (sd / ".crosspoint/opds_tokens.json").is_file()
        assert output.count("[HTTP] Downloading: " + own_book) == 2

        for label, url, status in (("other-origin", other_book, 401), ("forbidden", own_book, 403)):
            output = flow.run(repo, root, label, routes(url, status), open_book + [
                "0:WAIT:SCREEN:.*Download failed", "500:QUIT"], setup_sd=seed, entry_steps=entry_steps)
            assert output.count("[HTTP] Downloading: " + url) == 1
            assert "OAuth password grant succeeded" not in output and "Auth flows:" not in output
            assert not (root / label / "sd/Fixture Author - Fixture Book.epub").exists()

        redirected = routes(own_book)
        redirected["routes"][1:3] = [
            {"method": "GET", "url": own_book, "status": 302, "headers": {"Location": other_book}},
            {"method": "GET", "url": other_book, "request_headers": {"Authorization": "*"},
             "body_file": str(smoke.FIXTURE)},
            {"method": "GET", "url": other_book, "status": 401, "body": oauth},
        ]
        output = flow.run(repo, root, "redirected", redirected, open_book + [
            "0:WAIT:SCREEN:.*Download failed", "500:QUIT"], setup_sd=seed, entry_steps=entry_steps)
        assert output.count("[HTTP] Downloading: " + own_book) == 1
        assert "OAuth password grant succeeded" not in output and "Auth flows:" not in output
        assert not (root / "redirected/sd/Fixture Author - Fixture Book.epub").exists()

        output = flow.run(repo, root, "existing", routes(own_book), open_book + [
            "0:WAIT:SCREEN:.*Destination or saved state already.*exists", "500:QUIT"],
            setup_sd=lambda sd: seed(sd, True), entry_steps=entry_steps)
        assert (root / "existing/sd/Fixture Author - Fixture Book.epub").read_bytes() == b"existing user book"
        assert "OAuth password grant succeeded" not in output
        print(f"PASS OPDS authenticated downloads and destination protection: {root}")
    except Exception:
        print(f"Artifacts retained: {root}", flush=True)
        raise


if __name__ == "__main__":
    main()
