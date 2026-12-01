#!/usr/bin/env python3
"""Distinguish redirected OPDS feed challenges from rejected credentials."""

import json
import tempfile
from pathlib import Path

import smoke
import test_font_flow as flow


def main() -> None:
    root = Path(tempfile.mkdtemp(prefix="opds-feed-redirect-", dir="/private/tmp"))
    catalog = "http://opds.invalid/root"
    redirected = "http://other.invalid/root"
    entry_steps = ["0:WAIT:SCREEN:.*OPDS Browser", "200:TAP:180,500"]

    def seed(sd: Path) -> None:
        (sd / ".crosspoint/opds.json").write_text(json.dumps({"servers": [{
            "name": "Test Catalog", "url": "opds.invalid/root", "username": "reader", "password": "secret",
        }]}))

    def run(name: str, routes: list[dict], expected: str) -> str:
        return flow.run(smoke.ROOT, root, name, {"unmatched": "fail", "routes": routes},
                        [f"0:WAIT:SCREEN:.*{expected}", "500:QUIT"], setup_sd=seed, entry_steps=entry_steps)

    try:
        output = run("redirected", [
            {"method": "GET", "url": catalog, "status": 302, "headers": {"Location": redirected}},
            {"method": "GET", "url": redirected, "request_headers": {"Authorization": "*"},
             "status": 200, "body": "<feed/>"},
            {"method": "GET", "url": redirected, "status": 401, "body": ""},
        ], "Server redirected")
        assert "Auth flows:" not in output
        output = run("same-origin", [
            {"method": "GET", "url": catalog, "status": 401,
             "headers": {"WWW-Authenticate": 'Basic realm="catalog"'}, "body": ""},
        ], "Authentication failed")
        assert "Using HTTP Basic authentication" in output
        print(f"PASS redirected and same-origin OPDS feed failures: {root}")
    except Exception:
        print(f"Artifacts retained: {root}", flush=True)
        raise


if __name__ == "__main__":
    main()
