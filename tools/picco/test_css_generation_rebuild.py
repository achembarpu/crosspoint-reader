#!/usr/bin/env python3
"""Source rebuilds rotate layout identity even after interrupted indexing."""

import json
import tempfile
import zipfile
from pathlib import Path

import smoke
from section_fixture import published_section


def rewrite(source: Path, destination: Path, broken: bool) -> None:
    with zipfile.ZipFile(source) as src, zipfile.ZipFile(destination, "w") as dst:
        for entry in src.infolist():
            data = src.read(entry.filename)
            if entry.filename == "OEBPS/content.opf" and broken:
                data = b"<broken"
            if entry.filename == "OEBPS/chapter0.xhtml" and not broken:
                data = data.replace(b"Short Chapter", b"Short Chapter Changed")
            dst.writestr(entry, data)
        if not broken:
            dst.writestr("OEBPS/extra.css", ".extra { font-weight: bold; }", compress_type=zipfile.ZIP_DEFLATED)


def token(path: Path) -> bytes:
    data = path.read_bytes()
    if len(data) < 24 or data[0] != 23 or not any(data[4:20]):
        raise RuntimeError("invalid CSS generation")
    return data[4:20]


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="css-generation-rebuild-", dir=smoke.ARTIFACTS))
    broken, changed = root / "broken.epub", root / "changed.epub"
    rewrite(smoke.FIXTURE, broken, True)
    rewrite(smoke.FIXTURE, changed, False)
    # Damage only the CSS deflate stream; metadata and central directory stay
    # readable, so the parser must detect extraction failure and retry later.
    damaged_css = root / "damaged-css.epub"
    damaged = bytearray(changed.read_bytes())
    with zipfile.ZipFile(changed) as archive:
        entry = archive.getinfo("OEBPS/extra.css")
        start = entry.header_offset + 30 + len(entry.filename.encode()) + len(entry.extra)
    damaged[start] = (damaged[start] & ~6) | 6  # reserved DEFLATE block type
    damaged_css.write_bytes(damaged)
    enter = ["0:WAIT:Entering activity: Home", "200:TAP:180,345",
             "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
             "0:WAIT:SCREEN:.*sample", "200:TAP:150,140"]
    for enabled in (0, 1):
        name = f"style-{enabled}"
        sd = root / name / "sd"
        (sd / ".crosspoint").mkdir(parents=True)
        (sd / ".crosspoint/settings.json").write_text(json.dumps({"embeddedStyle": enabled}))
        smoke.run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*1/5", "1000:QUIT"], [], [])
        cache, = (sd / ".crosspoint").glob("epub_*")
        css = cache / "css_rules.cache"
        first = token(css)
        old_section = published_section(cache, 0).read_bytes()
        if old_section[22:38] != first:
            raise RuntimeError("initial section not bound to CSS generation")
        (cache / "book.bin").unlink()
        # Failure after the fresh partial generation is published simulates an
        # interrupted metadata rebuild; the next open must retry indexing.
        smoke.run_scenario(root, name, enter + ["0:WAIT:Could not parse content.opf", "500:QUIT"], [], [], broken)
        interrupted = token(css)
        if interrupted == first or css.read_bytes()[1] != 3:
            raise RuntimeError("interrupted metadata rebuild reused old generation")
        if not any(p.read_bytes() == old_section for p in (cache / "sections").glob("0.g*.bin")):
            raise RuntimeError("interrupted rebuild destroyed the old section")
        scratch = cache / ".tmp.css"
        scratch.write_bytes(b"foreign legacy scratch file")
        smoke.run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*1/5", "1000:QUIT"], [], [], changed)
        if scratch.read_bytes() != b"foreign legacy scratch file":
            raise RuntimeError("legacy CSS scratch was changed")
        final = token(css)
        if final == first or final == interrupted:
            raise RuntimeError("source rebuild reused an earlier generation")
        if published_section(cache, 0).read_bytes()[22:38] != final:
            raise RuntimeError("source rebuild selected a stale section")
        smoke.run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*1/5", "700:QUIT"], [], [], changed)
        if token(css) != final:
            raise RuntimeError("warm reopen needlessly rotated generation")
        preserved = published_section(cache, 0).read_bytes()
        (cache / "book.bin").unlink()
        smoke.run_scenario(root, name, enter + ["0:WAIT:CSS parse failed", "500:QUIT"], [], [], damaged_css)
        if css.read_bytes()[1] != 3 or scratch.read_bytes() != b"foreign legacy scratch file":
            raise RuntimeError("failed extraction did not preserve scratch and pending generation")
        if not any(p.read_bytes() == preserved for p in (cache / "sections").glob("0.g*.bin")):
            raise RuntimeError("failed extraction destroyed the old section")
        smoke.run_scenario(root, name, enter + ["0:WAIT:SCREEN:.*1/5", "700:QUIT"], [], [], changed)
        if css.read_bytes()[1] != 0:
            raise RuntimeError("CSS extraction did not recover after restart")
    print(f"CSS source generation recovery passed; artifacts: {root}")


if __name__ == "__main__":
    main()
