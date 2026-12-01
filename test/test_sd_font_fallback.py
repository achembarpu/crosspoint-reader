#!/usr/bin/env python3
"""Offline regression tests for SD font fallback selection and download caching."""

import importlib.util
from pathlib import Path
import tempfile
import sys
from types import ModuleType, SimpleNamespace
import unittest
from unittest.mock import patch


SCRIPT = Path(__file__).resolve().parents[1] / "lib/EpdFont/scripts/build-sd-fonts.py"
spec = importlib.util.spec_from_file_location("build_sd_fonts", SCRIPT)
builder = importlib.util.module_from_spec(spec)
with patch.dict(sys.modules, {"yaml": ModuleType("yaml")}):
    spec.loader.exec_module(builder)


class SdFontFallbackTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.output = Path(self.temp.name)
        self.family = {
            "name": "Example",
            "styles": {"regular": {"path": "regular.ttf"}, "bold": {"path": "bold.ttf"}},
            "intervals": "latin",
            "sizes": [12],
        }

    def run_family(self):
        with patch.object(builder, "resolve_font_path", side_effect=lambda spec, name, style: Path("/fonts") / style):
            with patch.object(builder.subprocess, "run", return_value=SimpleNamespace(returncode=0, stderr="")) as run:
                result = builder.build_family(self.family, self.output)
        return result, run

    def test_per_style_fallback_and_default(self):
        self.family["fallback"] = {"regular": {"path": "fallback.ttf"}}
        result, run = self.run_family()
        self.assertTrue(result[1], result)
        command = run.call_args.args[0]
        self.assertEqual(command[command.index("--fallback-regular") + 1], "/fonts/fallback-regular")
        self.assertEqual(command[command.index("--fallback-bold") + 1], str(builder.DEFAULT_FALLBACK_FONT))

    def test_unknown_fallback_style_stops_before_conversion(self):
        self.family["fallback"] = {"italic": {"path": "fallback.ttf"}}
        result, run = self.run_family()
        self.assertFalse(result[1])
        self.assertIn("italic", result[2])
        run.assert_not_called()

    def test_missing_fallback_stops_before_conversion(self):
        self.family["fallback"] = {"regular": {"path": "missing.ttf"}}
        def resolve(spec, name, style):
            if style.startswith("fallback-"):
                raise FileNotFoundError("missing fallback")
            return Path("/fonts") / style
        with patch.object(builder, "resolve_font_path", side_effect=resolve):
            with patch.object(builder.subprocess, "run") as run:
                result = builder.build_family(self.family, self.output)
        self.assertFalse(result[1])
        self.assertIn("missing fallback", result[2])
        run.assert_not_called()

    def test_downloads_with_same_basename_do_not_collide(self):
        with patch.object(builder, "DOWNLOAD_DIR", self.output):
            with patch.object(builder, "download_font", side_effect=lambda url, dest: dest):
                first = builder.resolve_font_path({"url": "https://a.example/font.ttf"}, "Example", "regular")
                second = builder.resolve_font_path({"url": "https://b.example/font.ttf"}, "Example", "fallback-regular")
                repeated = builder.resolve_font_path({"url": "https://a.example/font.ttf"}, "Example", "regular")
        self.assertNotEqual(first, second)
        self.assertEqual(first, repeated)
        self.assertEqual(first.name, second.name)


if __name__ == "__main__":
    unittest.main()
