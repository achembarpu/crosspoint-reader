#!/usr/bin/env python3
"""Run with the project's font-converter environment; no network or private books."""
import importlib.util
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

from fontTools.ttLib import TTFont

ROOT = Path(__file__).resolve().parents[1]
CONVERTER = ROOT / "lib/EpdFont/scripts/fontconvert_sdcard.py"
fixture_spec = importlib.util.spec_from_file_location("indic_fixture", ROOT / "tools/picco/test_indic_resume.py")
fixture = importlib.util.module_from_spec(fixture_spec)
fixture_spec.loader.exec_module(fixture)


class ShapingFallbackTest(unittest.TestCase):
    def test_converter_rejects_mixed_indic_face_and_preserves_output(self):
        with tempfile.TemporaryDirectory() as directory:
            directory = Path(directory)
            fallback = directory / "fallback.ttf"
            primary = directory / "primary.ttf"
            output = directory / "font.cpfont"
            fixture.make_font(fallback)
            font = TTFont(fallback, recalcTimestamp=False)
            for table in font["cmap"].tables:
                if table.isUnicode():
                    table.cmap.pop(0x09BF, None)  # Bengali vowel sign I.
                    table.cmap.pop(ord("X"), None)  # Ordinary fallback remains valid.
            font.save(primary)
            output.write_bytes(b"previous font")

            def convert(source, intervals, *extra):
                return subprocess.run(
                    [sys.executable, str(CONVERTER), str(source), "--intervals", intervals, "--size", "14",
                     "--fallback-regular", str(fallback), "-o", str(output), *extra],
                    capture_output=True, text=True, timeout=60)

            rejected = convert(primary, "bengali")
            self.assertNotEqual(rejected.returncode, 0)
            self.assertIn("fallback supplies U+09BF", rejected.stderr)
            self.assertNotIn("Traceback", rejected.stderr)
            self.assertEqual(output.read_bytes(), b"previous font")

            # Explicitly requesting unshaped output preserves the fallback glyph.
            unshaped = convert(primary, "bengali", "--no-shaping")
            self.assertEqual(unshaped.returncode, 0, unshaped.stderr)
            self.assertEqual(struct.unpack_from("<H", output.read_bytes(), 8)[0], 5)

            # No missing shaped character: keep the normal v5 shaping path.
            shaped = convert(fallback, "bengali")
            self.assertEqual(shaped.returncode, 0, shaped.stderr)
            data = output.read_bytes()
            self.assertEqual(struct.unpack_from("<H", data, 8)[0], 5)
            self.assertGreater(struct.unpack_from("<I", data, 60)[0], 0)

            # A fallback used solely for an ordinary script remains supported.
            ordinary = convert(primary, "ascii")
            self.assertEqual(ordinary.returncode, 0, ordinary.stderr)


if __name__ == "__main__":
    unittest.main()
