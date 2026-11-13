#!/usr/bin/env python3
"""Exercise book-image downsampling with the native JPEG and PNG decoders."""

import io
import tempfile
import zipfile
from pathlib import Path

from PIL import Image

import smoke


def make_book(path: Path, image_format: str, subsampling: int = 0, progressive: bool = False,
              high_detail: bool = False) -> None:
    image = Image.new("RGB", (1369, 1031))
    image.putdata([((x * 255 // 1368), (y * 255 // 1030),
                    ((x + y) % 2) * 255 if high_detail else ((x + y) * 255 // 2398))
                   for y in range(1031) for x in range(1369)])
    data = io.BytesIO()
    options = {"subsampling": subsampling, "progressive": progressive} if image_format == "JPEG" else {}
    image.save(data, format=image_format, **options)
    name = "sample.jpg" if image_format == "JPEG" else "sample.png"
    media = "image/jpeg" if image_format == "JPEG" else "image/png"
    with zipfile.ZipFile(smoke.FIXTURE) as source, zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as result:
        for item in source.infolist():
            content = source.read(item.filename)
            if item.filename == "OEBPS/chapter0.xhtml":
                content = ('<html xmlns="http://www.w3.org/1999/xhtml"><body>'
                           f'<div><img src="{name}" alt=""/></div></body></html>').encode()
            elif item.filename == "OEBPS/content.opf":
                content = content.replace(b"</manifest>",
                    f'<item id="picture" href="{name}" media-type="{media}"/></manifest>'.encode())
            result.writestr(item, content)
        result.writestr("OEBPS/" + name, data.getvalue())


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="image-resampling-", dir=smoke.ARTIFACTS))
    for name, fmt, sampling, progressive, high_detail in (("jpeg-444", "JPEG", 0, False, False),
                                                           ("jpeg-422", "JPEG", 1, False, False),
                                                           ("jpeg-420", "JPEG", 2, False, False),
                                                           ("jpeg-progressive", "JPEG", 2, True, False),
                                                           ("jpeg-detail", "JPEG", 0, False, True),
                                                           ("png", "PNG", 0, False, False)):
        fixture = root / (name + ".epub")
        make_book(fixture, fmt, sampling, progressive, high_detail)
        steps = ["0:WAIT:Entering activity: Home", "200:TAP:180,345", "0:WAIT:SCREEN:.*SD card.*books",
                 "200:TAP:150,140", "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
                 "0:WAIT:SCREEN:.*1/1", "500:SHOT:{output}/page.bmp", "800:QUIT"]
        smoke.run_scenario(root, name, steps, [r"Decoding (JPEG|PNG):"], ["page.bmp"], fixture)
        log = (root / name / "simulator.log").read_text()
        assert "Unexpected JPEG block" not in log and "Decode failed" not in log, name
        if name.startswith("jpeg-") and not progressive:
            assert "Area filter enabled" in log, name
        with Image.open(root / name / "page.bmp") as screen:
            assert len(screen.convert("L").getcolors()) >= 3, name


if __name__ == "__main__":
    main()
