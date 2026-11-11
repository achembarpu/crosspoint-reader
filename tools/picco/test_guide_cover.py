#!/usr/bin/env python3
"""Exercise guide-cover selection with synthetic EPUBs in the Picco simulator."""

from io import BytesIO
import re
import tempfile
import zipfile
from pathlib import Path

from PIL import Image

from smoke import ARTIFACTS, run_scenario


def make_book(path: Path, cover_page: str) -> None:
    container = '''<?xml version="1.0"?>
<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">
 <rootfiles><rootfile full-path="OPS/package.opf" media-type="application/oebps-package+xml"/></rootfiles>
</container>'''
    package = '''<?xml version="1.0"?>
<package version="2.0" unique-identifier="uid" xmlns="http://www.idpf.org/2007/opf">
 <metadata xmlns:dc="http://purl.org/dc/elements/1.1/">
  <dc:title>Guide cover test</dc:title><dc:identifier id="uid">guide-test</dc:identifier>
  <dc:language>en</dc:language><dc:creator>Test</dc:creator>
 </metadata>
 <manifest><item id="chapter" href="chapter.xhtml" media-type="application/xhtml+xml"/>
  <item id="wrapper" href="pages/wrapper.xhtml" media-type="application/xhtml+xml"/>
  <item id="first" href="first.png" media-type="image/png"/>
  <item id="preferred" href="images/preferred%20art.JPG" media-type="image/jpeg"/>
  <item id="fallback" href="images/fallback%20art.GIF" media-type="image/gif"/>
  <item id="unsupported" href="unsupported.svg" media-type="image/svg+xml"/>
 </manifest>
 <spine><itemref idref="chapter"/></spine>
 <guide><reference type="cover" href="pages/wrapper.xhtml"/></guide>
</package>'''
    chapter = '<html xmlns="http://www.w3.org/1999/xhtml"><body><p>Test chapter.</p></body></html>'
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as book:
        book.writestr("mimetype", "application/epub+zip", compress_type=zipfile.ZIP_STORED)
        book.writestr("META-INF/container.xml", container)
        book.writestr("OPS/package.opf", package)
        book.writestr("OPS/chapter.xhtml", chapter)
        book.writestr("OPS/pages/wrapper.xhtml", cover_page)
        book.writestr("OPS/unsupported.svg", '<svg xmlns="http://www.w3.org/2000/svg"/>')
        image = Image.new("RGB", (8, 8), "white")
        for name, image_format in [("OPS/first.png", "PNG"), ("OPS/images/preferred art.JPG", "JPEG"),
                                   ("OPS/images/fallback art.GIF", "GIF")]:
            encoded = BytesIO()
            image.save(encoded, format=image_format)
            book.writestr(name, encoded.getvalue())


def main() -> None:
    ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="guide-cover-", dir=ARTIFACTS))
    cases = [
        ("preferred-svg", '<img src="../first.png"/><svg xmlns="http://www.w3.org/2000/svg">'
         '<image xlink:href="../unsupported.svg"/></svg>' +
         ' ' * 160_000 +
         '<svg xmlns="http://www.w3.org/2000/svg"><image xlink:href="../images/preferred%20art.JPG"/></svg>',
         "OPS/images/preferred art.JPG"),
        ("fallback-img", '<svg xmlns="http://www.w3.org/2000/svg"><image xlink:href="../unsupported.svg"/></svg>' +
         '<img src="../images/fallback%20art.GIF"/>', "OPS/images/fallback art.GIF"),
    ]
    for name, content, expected in cases:
        fixture = root / f"{name}.epub"
        make_book(fixture, '<html xmlns="http://www.w3.org/1999/xhtml" '
                  f'xmlns:xlink="http://www.w3.org/1999/xlink"><body>{content}</body></html>')
        run_scenario(root, name, [
            "0:WAIT:Entering activity: Home", "200:TAP:180,345",
            "0:WAIT:SCREEN:.*SD card.*books", "200:TAP:150,140",
            "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
            "0:WAIT:SCREEN:.*1/1", "400:QUIT",
        ], [rf"Found cover image from guide: {re.escape(expected)}",
            rf"Core Metadata: cover\(\d+\)={re.escape(expected)}", r"SCREEN:.*1/1"], [], fixture)


if __name__ == "__main__":
    main()
