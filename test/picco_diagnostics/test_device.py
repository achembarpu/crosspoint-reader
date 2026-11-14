import importlib.util
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

path = Path(__file__).resolve().parents[2] / "tools/picco/device.py"
spec = importlib.util.spec_from_file_location("picco_device", path)
device = importlib.util.module_from_spec(spec)
spec.loader.exec_module(device)


class DeviceTests(unittest.TestCase):
    def test_request_resynchronizes_incomplete_input(self):
        class FakeSerial:
            def __init__(self, **kwargs):
                self.writes = []
                self.closed = False

            def open(self):
                pass

            def write(self, value):
                self.writes.append(value)
                return len(value)

            def close(self):
                self.closed = True

        with patch.object(device, "NoModemSignalsSerial", FakeSerial):
            reader = device.Device("fake")
            reader.line = lambda deadline: "@diag status 1"
            self.assertEqual(reader.request("D STATUS", "status"), ["1"])
            self.assertEqual(reader.serial.writes, [b"\0\nD STATUS\n"])
            reader.close()
            self.assertTrue(reader.serial.closed)

    def test_cpu_busy_and_counter_wrap(self):
        previous = {"clock_us": 1_000_000, "uptime_ms": 1000, "idle0_us": 0xFFFFFF00, "idle1_us": 10}
        current = {"clock_us": 2_000_000, "uptime_ms": 2000, "idle0_us": (0xFFFFFF00 + 750_000) % 2**32,
                   "idle1_us": 250_010}
        self.assertEqual(device.cpu_busy(previous, current), [25.0, 75.0])
        current["uptime_ms"] = 0
        self.assertIsNone(device.cpu_busy(previous, current))

    def test_frame_checksum_and_incomplete_data(self):
        class FakeDevice(device.Device):
            def __init__(self, corrupt=False):
                self.corrupt = corrupt
                self.ended = False

            def record(self, *args, **kwargs):
                pass

            def request(self, command, expected, timeout=5):
                if command == "D FRAME":
                    return ["2", "8", "2", "0", f"{device.checksum(bytes([0, 255])):08x}"]
                if command == "D END":
                    self.ended = True
                    return []
                return ["0", "00fe" if self.corrupt else "00ff"]

        with tempfile.TemporaryDirectory() as tmp:
            output = Path(tmp) / "frame.pbm"
            fake = FakeDevice()
            fake.frame(output)
            self.assertEqual(output.read_bytes(), b"P4\n8 2\n\xff\x00")
            self.assertTrue(fake.ended)
            output.unlink()
            corrupt = FakeDevice(corrupt=True)
            with self.assertRaisesRegex(RuntimeError, "checksum"):
                corrupt.frame(output)
            self.assertFalse(output.exists())
            self.assertTrue(corrupt.ended)


if __name__ == "__main__":
    unittest.main()
