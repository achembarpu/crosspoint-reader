"""Run the diagnostic framing and render-tracking host checks."""

from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class PrimitiveTests(unittest.TestCase):
    def test_framing_and_render_tracking(self):
        with tempfile.TemporaryDirectory() as path:
            executable = Path(path) / "diagnostics"
            subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                            str(ROOT / "test/picco_diagnostics/line_reader.cpp"), "-o", str(executable)], check=True)
            subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    unittest.main()
