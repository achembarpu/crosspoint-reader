#!/usr/bin/env python3
"""Check the optional grayscale cover grid with an isolated synthetic EPUB."""

import io
import json
import struct
import tempfile
import zipfile
from pathlib import Path

from PIL import Image

from smoke import ARTIFACTS, run_scenario
from test_guide_cover import make_book


def main() -> None:
    ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="home-gray-", dir=ARTIFACTS))
    original = root / "original.epub"
    fixture = root / "gradient.epub"
    make_book(original, '<html xmlns="http://www.w3.org/1999/xhtml"><body>'
              '<img src="../images/preferred%20art.JPG"/></body></html>')
    image = Image.new("L", (360, 600))
    image.putdata([x * 255 // 359 for _ in range(600) for x in range(360)])
    encoded = io.BytesIO()
    image.save(encoded, format="JPEG")
    with zipfile.ZipFile(original) as source, zipfile.ZipFile(fixture, "w") as result:
        for item in source.infolist():
            data = encoded.getvalue() if item.filename == "OPS/images/preferred art.JPG" else source.read(item.filename)
            result.writestr(item, data)

    for enabled in (False, True):
        name = "gray" if enabled else "mono"
        config = root / name / "sd/.crosspoint"
        config.mkdir(parents=True)
        (config / "settings.json").write_text(json.dumps({"uiTheme": 4, "homeCoverGrayscale": int(enabled)}))
        recent = {"books": [{"path": "/books/sample.epub", "title": "Gradient", "author": "Test", "coverBmpPath": ""}]}
        (config / "recent.json").write_text(json.dumps(recent))
        steps = ["0:WAIT:Entering activity: Home"]
        if enabled:
            steps += ["0:WAIT:Grayscale cover grid"]
        steps += ["500:SHOT:{output}/home.bmp", "700:QUIT"]
        run_scenario(root, name, steps, [], ["home.bmp"], fixture)
        cache, = config.glob("epub_*")
        mono, = cache.glob("thumb_[0-9]*.bmp")
        with Image.open(mono) as thumbnail:
            assert thumbnail.mode == "1", thumbnail.mode
        gray = list(cache.glob("thumb_gray_*.bmp"))
        if enabled:
            assert len(gray) == 1
            bmp = gray[0].read_bytes()
            offset = struct.unpack_from("<I", bmp, 10)[0]
            assert struct.unpack_from("<H", bmp, 28)[0] == 2
            levels = {(byte >> shift) & 3 for byte in bmp[offset:] for shift in (0, 2, 4, 6)}
            assert len(levels) >= 3
            with Image.open(root / name / "home.bmp") as screen:
                assert len(screen.convert("L").getcolors()) >= 3
        else:
            assert not gray
        stored = json.loads((config / "recent.json").read_text())["books"][0]
        assert "thumb_gray" not in stored["coverBmpPath"]
        if enabled:
            stored["coverBmpPath"] = f"/.crosspoint/{cache.name}/thumb_[HEIGHT].bmp"
            (config / "recent.json").write_text(json.dumps({"books": [stored]}))
            original_path = stored["coverBmpPath"]
            gray[0].write_bytes(b"broken thumbnail")
            run_scenario(root, name, ["0:WAIT:Entering activity: Home",
                                      "0:WAIT:Grayscale cover grid incomplete", "400:QUIT"], [], [], fixture)
            stored = json.loads((config / "recent.json").read_text())["books"][0]
            assert stored["coverBmpPath"] == original_path


if __name__ == "__main__":
    main()
