#!/usr/bin/env python3
"""Check the app-only installer preflight and write command without hardware."""

import hashlib
import json
from pathlib import Path
import struct
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import install


def partition_table() -> bytes:
    rows = bytearray()
    for name, kind, subtype, start, size in install.EXPECTED_PARTITIONS:
        rows.extend(struct.pack("<HBBII16sI", 0x50AA, kind, subtype, start, size, name.encode(), 0))
    rows.extend(b"\xeb\xeb" + b"\xff" * 14 + hashlib.md5(rows).digest())
    return bytes(rows).ljust(0x1000, b"\xff")


class InstallTest(unittest.TestCase):
    def test_error_keeps_original_failure_and_redacts_device_address(self):
        output = ("MAC: aa:bb:cc:dd:ee:ff\n" + "Writing at 0x1000 50%\r" * 1000 +
                  "Original write error\n" + "Cleanup failure\n")
        failed = SimpleNamespace(returncode=1, stdout=output)
        with patch.object(install.subprocess, "run", return_value=failed):
            with self.assertRaises(RuntimeError) as result:
                install.run_esptool("write-flash")
        message = str(result.exception)
        self.assertIn("Original write error", message)
        self.assertIn("Cleanup failure", message)
        self.assertIn("<device address>", message)
        self.assertNotIn("aa:bb:cc:dd:ee:ff", message)
        self.assertNotIn("Writing at", message)

    def run_install(
        self, table: bytes, *, error: str = "", error_type: type[Exception] = ValueError,
        revision: str = "0.2", environment: str = "picco",
        write_result: str = "MAC: 00:00:00:00:00:00\nHash of data verified.",
        write_error: bool = False, reset_result: str = "Hard resetting with a watchdog",
    ) -> list[tuple[str, ...]]:
        commands = []

        def fake_esptool(*args: str) -> str:
            commands.append(args)
            if "image-info" in args:
                return ("Chip ID: 9 (ESP32-S3)\nChecksum: 0x00 (valid)\nValidation hash: 00 (valid)\n"
                        "Flash size: 16MB\nFlash freq: 80m\nFlash mode: DIO\n"
                        "Minimal chip revision: v0.0\nMaximal chip revision: v655.35")
            if "get-security-info" in args:
                result = (f"Chip type: ESP32-S3 (QFN56) (revision v{revision})\nSecure Boot: Disabled\n"
                          "Flash Encryption: Disabled\nFeatures: Embedded PSRAM 8MB\n"
                          "USB mode: USB-Serial/JTAG\nMAC: 00:00:00:00:00:00")
                return result + ("\n" + reset_result if "watchdog-reset" in args else "")
            if "flash-id" in args:
                return "Detected flash size: 16MB\nMAC: 00:00:00:00:00:00"
            if "read-flash" in args:
                Path(args[-1]).write_bytes(table)
                return "MAC: 00:00:00:00:00:00"
            if "write-flash" in args:
                if write_error:
                    raise RuntimeError("write interrupted")
                return write_result
            self.fail(f"Unexpected esptool arguments: {args}")

        device = SimpleNamespace(device="test-port", vid=0x303A, pid=0x1001)
        with tempfile.TemporaryDirectory() as directory:
            image = Path(directory) / "firmware.bin"
            image.write_bytes(b"CrossPoint_Picco " + install.PSRAM_STARTUP_MARKER)
            manifest = {
                "format": 1,
                "sha256": hashlib.sha256(image.read_bytes()).hexdigest(),
                "environment": environment,
                "mcu": "esp32s3",
                "memory_type": "dio_opi",
                "board": "esp32-s3-devkitc1-n16r8",
                "flash_mode": "dio",
                "flash_frequency": "80000000L",
                "cpu_frequency": "240000000L",
                "partition_sha256": hashlib.sha256((install.ROOT / "partitions_picco.csv").read_bytes()).hexdigest(),
                "defines": install.REQUIRED_DEFINES,
                "framework_defines": install.REQUIRED_FRAMEWORK_DEFINES,
                "framework_config_sha256": install.FRAMEWORK_CONFIG_SHA256,
            }
            Path(str(image) + ".picco.json").write_text(json.dumps(manifest))
            with patch.object(install.list_ports, "comports", return_value=[device]), patch.object(
                install, "run_esptool", side_effect=fake_esptool
            ):
                if error:
                    with self.assertRaisesRegex(error_type, error):
                        install.install("test-port", image)
                else:
                    install.install("test-port", image)
        return commands

    def test_valid_table_writes_only_app_via_rom_then_requests_watchdog_reset(self):
        commands = self.run_install(partition_table())
        write, reboot = commands[-2:]
        self.assertIn("write-flash", write)
        self.assertIn("--no-stub", write)
        self.assertIn("--no-compress", write)
        self.assertNotIn("--compress", write)
        self.assertEqual(write[write.index("--after") + 1], "no-reset")
        self.assertEqual(write[-2], "0xe0000")
        self.assertNotIn("--erase-all", write)
        self.assertIn("get-security-info", reboot)
        self.assertIn("--no-stub", reboot)
        self.assertEqual(reboot[reboot.index("--after") + 1], "watchdog-reset")

    def test_unverified_write_does_not_request_reboot(self):
        commands = self.run_install(partition_table(), error="verif", error_type=RuntimeError,
                                    write_result="MAC: 00:00:00:00:00:00\nWrote image")
        self.assertFalse(any("watchdog-reset" in command for command in commands))

    def test_interrupted_write_does_not_request_reboot(self):
        commands = self.run_install(partition_table(), error="write interrupted", error_type=RuntimeError,
                                    write_error=True)
        self.assertFalse(any("watchdog-reset" in command for command in commands))

    def test_changed_device_after_write_does_not_request_reboot(self):
        commands = self.run_install(partition_table(), error="device changed", error_type=RuntimeError,
                                    write_result="MAC: 11:11:11:11:11:11\nHash of data verified.")
        self.assertFalse(any("watchdog-reset" in command for command in commands))

    def test_missing_reboot_confirmation_reports_failure(self):
        commands = self.run_install(partition_table(), error="reboot", error_type=RuntimeError,
                                    reset_result="No reboot confirmation")
        self.assertTrue(any("watchdog-reset" in command for command in commands))

    def test_diagnostic_image_keeps_app_only_checks(self):
        commands = self.run_install(partition_table(), environment="picco_heap_diag")
        write = next(command for command in commands if "write-flash" in command)
        self.assertEqual(write[-2], "0xe0000")
        self.assertNotIn("--erase-all", write)

    def test_corrupt_partition_table_prevents_write(self):
        table = bytearray(partition_table())
        table[8] ^= 1
        commands = self.run_install(bytes(table), error="partition table checksum")
        self.assertFalse(any("write-flash" in command for command in commands))

    def test_incompatible_chip_revision_prevents_write(self):
        commands = self.run_install(partition_table(), error="chip revision", revision="999.0")
        self.assertFalse(any("write-flash" in command for command in commands))

    def test_missing_psram_startup_does_not_connect(self):
        device = SimpleNamespace(device="test-port", vid=0x303A, pid=0x1001)
        with tempfile.TemporaryDirectory() as directory:
            image = Path(directory) / "firmware.bin"
            image.write_bytes(b"image without PSRAM startup")
            with patch.object(install.list_ports, "comports", return_value=[device]), patch.object(
                install, "run_esptool"
            ) as esptool:
                with self.assertRaisesRegex(ValueError, "PSRAM startup"):
                    install.install("test-port", image)
                esptool.assert_not_called()

    def test_wrong_build_manifest_does_not_connect(self):
        device = SimpleNamespace(device="test-port", vid=0x303A, pid=0x1001)
        with tempfile.TemporaryDirectory() as directory:
            image = Path(directory) / "firmware.bin"
            image.write_bytes(b"CrossPoint_Picco " + install.PSRAM_STARTUP_MARKER)
            Path(str(image) + ".picco.json").write_text("{}")
            with patch.object(install.list_ports, "comports", return_value=[device]), patch.object(
                install, "run_esptool"
            ) as esptool:
                with self.assertRaisesRegex(ValueError, "build manifest"):
                    install.install("test-port", image)
                esptool.assert_not_called()


if __name__ == "__main__":
    unittest.main()
