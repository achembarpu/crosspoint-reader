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

    def test_measurement_command_validates_input(self):
        self.assertEqual(device.measurement_command("tap", ["150", "140"]), ("D TAP 150 140", "touch"))
        self.assertEqual(device.measurement_command("key", ["next"]), ("D KEY next", "key"))
        with self.assertRaises(ValueError):
            device.measurement_command("swipe", ["1", "2"])
        with self.assertRaises(ValueError):
            device.measurement_command("key", ["invalid"])

    def test_measure_waits_for_completed_render_and_reports_sampled_memory(self):
        class FakeDevice(device.Device):
            def __init__(self):
                self.render_calls = 0
                self.stats_calls = 0
                self.commands = []
                self.state_calls = 0

            def request(self, command, expected, timeout=5):
                self.commands.append((command, expected))
                return ["accepted"]

            def record(self, *args, **kwargs):
                pass

            def render_status(self):
                self.render_calls += 1
                return {"sequence": 4 if self.render_calls < 3 else 5,
                        "ready": self.render_calls != 2, "render_stack_low_water_bytes": 2200}

            def state(self):
                self.state_calls += 1
                return {"activity": "Home" if self.state_calls == 1 else "EpubReader"}

            def stats(self):
                self.stats_calls += 1
                return {"clock_us": self.stats_calls * 1000000, "uptime_ms": self.stats_calls * 1000,
                        "idle0_us": self.stats_calls * 500000, "idle1_us": self.stats_calls * 750000,
                        "ram_free": 100 - self.stats_calls, "ram_largest": 80 - self.stats_calls,
                        "psram_free": 1000 - self.stats_calls, "psram_largest": 900 - self.stats_calls}

        fake = FakeDevice()
        with patch.object(device.time, "sleep"):
            result = fake.measure_input("D KEY next", "key", until_activity="EpubReader")
        self.assertEqual(fake.commands, [("D KEY next", "key")])
        self.assertEqual(result["render_sequence_after"], 5)
        self.assertEqual(result["sampled_min_ram_free"], 95)
        self.assertEqual(result["render_stack_low_water_bytes"], 2200)
        self.assertEqual(result["cpu_busy_percent"], [50.0, 25.0])
        self.assertEqual(result["samples"], 5)
        self.assertEqual(fake.state_calls, 2)

    def test_measure_timeout_does_not_repeat_input(self):
        class FakeDevice(device.Device):
            def __init__(self):
                self.commands = []

            def request(self, command, expected, timeout=5):
                self.commands.append(command)
                return ["accepted"]

            def render_status(self):
                return {"sequence": 1, "ready": True, "render_stack_low_water_bytes": 1000}

            def stats(self):
                return {"clock_us": 100, "uptime_ms": 1, "idle0_us": 1, "idle1_us": 1,
                        "ram_free": 1, "ram_largest": 1, "psram_free": 1, "psram_largest": 1}

        fake = FakeDevice()
        with patch.object(device.time, "monotonic", side_effect=[0, 2]):
            with self.assertRaisesRegex(TimeoutError, "input may still have been applied"):
                fake.measure_input("D KEY next", "key", timeout=1)
        self.assertEqual(fake.commands, ["D KEY next"])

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
