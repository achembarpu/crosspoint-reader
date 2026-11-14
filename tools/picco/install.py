#!/usr/bin/env python3
"""Install a Picco app image over native USB Serial/JTAG."""

import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile

from serial.tools import list_ports

ROOT = Path(__file__).resolve().parents[2]
ESPTOOL = ROOT / ".cache/platformio/packages/tool-esptoolpy/esptool.py"
EXPECTED_PARTITIONS = [
    ("nvs", 1, 2, 0x9000, 0xC000),
    ("otadata", 1, 0, 0x15000, 0x2000),
    ("safeboot", 0, 0, 0x20000, 0xC0000),
    ("app", 0, 0x10, 0xE0000, 0xE70000),
    ("spiffs", 1, 0x82, 0xF50000, 0x80000),
    ("coredump", 1, 3, 0xFD0000, 0x10000),
]
APP_OFFSET, APP_SIZE = 0xE0000, 0xE70000
PSRAM_STARTUP_MARKER = b"PSRAM enabled but initialization failed. Bailing out."
FRAMEWORK_CONFIG_SHA256 = "dafbd78da7e0c505555c926c3112eab9e4617fd352565a9d9dc7bc37d2843faa"
REQUIRED_DEFINES = {
    "FREEINK_DEVICE_PICCO": "1",
    "FREEINK_CAP_USB_MSC": "1",
    "BOARD_HAS_PSRAM": "1",
    "ARDUINO_USB_MODE": "1",
    "ARDUINO_USB_CDC_ON_BOOT": "1",
    "EINK_DISPLAY_SINGLE_BUFFER_MODE": "1",
    "USE_BLOCK_DEVICE_INTERFACE": "1",
    "DESTRUCTOR_CLOSES_FILE": "1",
    "XML_GE": "0",
}
REQUIRED_FRAMEWORK_DEFINES = {
    "CONFIG_SPIRAM": "1",
    "CONFIG_SPIRAM_MODE_OCT": "1",
    "CONFIG_SPIRAM_SPEED_80M": "1",
    "CONFIG_SPIRAM_BOOT_INIT": "1",
    "CONFIG_TINYUSB_ENABLED": "1",
    "CONFIG_TINYUSB_CDC_ENABLED": "1",
    "CONFIG_TINYUSB_MSC_ENABLED": "1",
    "CONFIG_ESPTOOLPY_FLASHMODE_DIO": "1",
    "CONFIG_ESPTOOLPY_FLASHFREQ_80M": "1",
    "CONFIG_ESPTOOLPY_FLASHSIZE_16MB": "1",
}


def run_esptool(*arguments: str) -> str:
    result = subprocess.run(
        [sys.executable, str(ESPTOOL), "--chip", "esp32s3", *arguments],
        text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False,
    )
    if result.returncode:
        output = re.sub(r"(?i)(?:[0-9a-f]{2}:){5}[0-9a-f]{2}", "<device address>", result.stdout)
        # Progress updates can otherwise push the original exception out of
        # the retained output when esptool also fails during cleanup.
        lines = output.replace("\r", "\n").splitlines()
        output = "\n".join(line for line in lines if not line.lstrip().startswith(("Writing at ", "Reading at ")))
        raise RuntimeError(f"esptool failed:\n{output[-12000:]}")
    return result.stdout


def check_partition_table(data: bytes) -> None:
    if len(data) != 0x1000:
        raise ValueError("The partition table read is incomplete")
    partitions = []
    for offset in range(0, len(data), 32):
        row = data[offset:offset + 32]
        if row[:16] == b"\xeb\xeb" + b"\xff" * 14:
            if row[16:] != hashlib.md5(data[:offset]).digest():
                raise ValueError("The partition table checksum is invalid")
            if partitions != EXPECTED_PARTITIONS or data[offset + 32:] != b"\xff" * (len(data) - offset - 32):
                raise ValueError("The partition table does not match the supported Picco layout")
            return
        magic, kind, subtype, start, size, label, flags = struct.unpack("<HBBII16sI", row)
        if magic != 0x50AA or flags != 0:
            raise ValueError("The partition table is missing its checksum or has unsupported entries")
        partitions.append((label.rstrip(b"\0").decode("ascii"), kind, subtype, start, size))
    raise ValueError("The partition table is missing its checksum")


def install(port: str, image: Path) -> None:
    matches = [device for device in list_ports.comports() if device.device == port]
    if len(matches) != 1 or (matches[0].vid, matches[0].pid) != (0x303A, 0x1001):
        raise ValueError("The selected port is not a native Espressif USB Serial/JTAG device")
    if not 0 < image.stat().st_size <= APP_SIZE:
        raise ValueError("The firmware image does not fit the Picco app partition")
    image_bytes = image.read_bytes()
    if not 0 < len(image_bytes) <= APP_SIZE:
        raise ValueError("The firmware image changed size or exceeds the Picco app partition")
    if PSRAM_STARTUP_MARKER not in image_bytes or b"CrossPoint_Picco" not in image_bytes:
        raise ValueError("The firmware image does not contain the expected Picco identity and PSRAM startup code")
    image_digest = hashlib.sha256(image_bytes).digest()
    manifest = json.loads(Path(str(image) + ".picco.json").read_text(encoding="utf-8"))
    if not isinstance(manifest, dict):
        raise ValueError("The firmware build manifest must be an object")
    if (
        manifest.get("format") != 1 or manifest.get("sha256") != image_digest.hex()
        or manifest.get("environment") not in {"picco", "picco-gh_release", "picco-gh_release_rc", "picco_heap_diag"}
        or manifest.get("mcu") != "esp32s3" or manifest.get("memory_type") != "dio_opi"
        or manifest.get("board") != "esp32-s3-devkitc1-n16r8" or manifest.get("flash_mode") != "dio"
        or manifest.get("flash_frequency") != "80000000L" or manifest.get("cpu_frequency") != "240000000L"
        or manifest.get("partition_sha256") != hashlib.sha256((ROOT / "partitions_picco.csv").read_bytes()).hexdigest()
        or manifest.get("defines") != REQUIRED_DEFINES
        or manifest.get("framework_defines") != REQUIRED_FRAMEWORK_DEFINES
        or manifest.get("framework_config_sha256") != FRAMEWORK_CONFIG_SHA256
    ):
        raise ValueError("The firmware build manifest is missing valid Picco configuration or does not match the image")
    with tempfile.TemporaryDirectory(prefix="picco-install-") as directory:
        workdir = Path(directory)
        staged_image = workdir / "firmware.bin"
        staged_image.write_bytes(image_bytes)
        flash_verified_image(port, staged_image, workdir)


def flash_verified_image(port: str, image: Path, workdir: Path) -> None:
    image_info = run_esptool("image-info", str(image))
    if not re.search(r"Checksum:.*\(valid\)", image_info) or not re.search(
        r"Validation hash:.*\(valid\)", image_info
    ) or any(setting not in image_info for setting in (
        "Chip ID: 9 (ESP32-S3)", "Flash size: 16MB", "Flash freq: 80m", "Flash mode: DIO"
    )):
        raise ValueError("The firmware image has an invalid checksum, chip, or flash configuration")
    min_revision = re.search(r"Minimal chip revision: v(\d+)\.(\d+)", image_info)
    max_revision = re.search(r"Maximal chip revision: v(\d+)\.(\d+)", image_info)
    if not min_revision or not max_revision:
        raise ValueError("The firmware chip revision range could not be verified")

    connection = ("--port", port, "--no-stub", "--connect-attempts", "1")
    print("Checking the connected Picco and its partition table...", flush=True)
    security = run_esptool(*connection, "--before", "usb-reset", "--after", "no-reset", "get-security-info")
    if "Secure Boot: Disabled" not in security or "Flash Encryption: Disabled" not in security:
        raise ValueError("Secure boot or flash encryption is enabled or could not be checked")
    if not re.search(r"Features:.*Embedded PSRAM 8MB", security) or not re.search(
        r"USB mode:\s*USB-Serial/JTAG", security
    ):
        raise ValueError("The device does not report the expected Picco PSRAM and native USB mode")
    identity = re.search(r"MAC:\s*([0-9a-f:]{17})", security, re.IGNORECASE)
    if not identity:
        raise ValueError("The device identity could not be checked")
    chip_revision = re.search(r"Chip type:.*ESP32-S3.*\(revision v(\d+)\.(\d+)\)", security)
    if not chip_revision or not (
        tuple(map(int, min_revision.groups())) <= tuple(map(int, chip_revision.groups()))
        <= tuple(map(int, max_revision.groups()))
    ):
        raise ValueError("The device chip revision is not supported by the firmware image")
    flash = run_esptool(*connection, "--before", "no-reset", "--after", "no-reset", "flash-id")
    if "Detected flash size: 16MB" not in flash or identity.group(1).lower() not in flash.lower():
        raise ValueError("The device does not report the expected 16 MB flash")
    table = workdir / "partitions.bin"
    read = run_esptool(
        *connection, "--before", "no-reset", "--after", "no-reset", "read-flash", "0x8000", "0x1000", str(table)
    )
    if identity.group(1).lower() not in read.lower():
        raise ValueError("The connected device changed during preflight")
    check_partition_table(table.read_bytes())

    print("Writing and verifying the app partition through the ROM bootloader...", flush=True)
    output = run_esptool(
        *connection, "--before", "no-reset", "--after", "no-reset",
        "write-flash", "--no-compress", "--flash-mode", "keep", "--flash-freq", "keep", "--flash-size", "keep",
        hex(APP_OFFSET), str(image),
    )
    if "Hash of data verified" not in output:
        raise RuntimeError("The app write did not report a verified hash; a watchdog reboot was not requested")
    if identity.group(1).lower() not in output.lower():
        raise RuntimeError("The connected device changed during the app write; a watchdog reboot was not requested")

    print("App image verified; requesting a watchdog reboot...", flush=True)
    reboot = run_esptool(*connection, "--before", "no-reset", "--after", "watchdog-reset", "get-security-info")
    if identity.group(1).lower() not in reboot.lower() or "Hard resetting with a watchdog" not in reboot:
        raise RuntimeError("The watchdog reboot could not be confirmed for the expected device")
    print("App image verified; watchdog reboot requested.")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", required=True, help="Picco native USB Serial/JTAG port")
    parser.add_argument("image", type=Path, help="Picco application image, not firmware.factory.bin")
    args = parser.parse_args()
    try:
        install(args.port, args.image)
    except (OSError, UnicodeError, ValueError, RuntimeError) as error:
        print(f"Picco install failed: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
