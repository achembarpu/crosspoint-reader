"""Check that allocation stacks are resolved and kept with their owners."""

import importlib.util
from pathlib import Path
from types import SimpleNamespace
import unittest
from unittest.mock import patch

path = Path(__file__).resolve().parents[2] / "tools/picco/symbolize_heap.py"
spec = importlib.util.spec_from_file_location("symbolize_heap", path)
symbolizer = importlib.util.module_from_spec(spec)
spec.loader.exec_module(symbolizer)


class SymbolizeHeapTests(unittest.TestCase):
    def test_stack_addresses_are_matched_to_symbols(self):
        report = {"owners": [{"bytes": 42, "stack": [2, 1, 0, 0]}]}
        with patch.object(symbolizer.subprocess, "run", return_value=SimpleNamespace(stdout="one\na:1\ntwo\nb:2\n")):
            result = symbolizer.symbolize(report, Path("image.elf"), Path("addr2line"))
        self.assertEqual(result["owners"][0]["symbols"], [
            {"function": "two", "location": "b:2"}, {"function": "one", "location": "a:1"}])
        with self.assertRaises(ValueError):
            symbolizer.symbolize({}, Path("image.elf"), Path("addr2line"))


if __name__ == "__main__":
    unittest.main()
