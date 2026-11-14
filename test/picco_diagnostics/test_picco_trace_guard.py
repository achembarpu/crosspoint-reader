"""Exercise the diagnostic profile's build-manifest guard without PlatformIO."""

import hashlib
import json
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch
import runpy
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class FakeEnv:
    def __init__(self, root):
        self.root = root
        self.env_name = "picco_heap_diag"
        self.defines = []

    def PioPlatform(self):
        return self

    def get_package_dir(self, name):
        return str(self.root / ("sdk" if name == "framework-arduinoespressif32-libs" else "arduino"))

    def Prepend(self, **kwargs):
        pass

    def AddPostAction(self, *args):
        pass

    def NoCache(self, *args):
        pass

    def AlwaysBuild(self, *args):
        pass

    def get(self, name, default):
        return self.defines if name == "CPPDEFINES" else default

    def subst(self, value):
        values = {"$PIOENV": self.env_name, "$PROJECT_DIR": str(self.root),
                  "$BUILD_DIR/${PROGNAME}.map": str(self.root / "firmware.map"),
                  "$BUILD_DIR/${PROGNAME}.bin.picco.json": str(self.root / "firmware.bin.picco.json"),
                  "$PARTITIONS_TABLE_CSV": str(self.root / "partitions_picco.csv"),
                  "$BOARD": "esp32-s3-devkitc1-n16r8", "$BOARD_FLASH_MODE": "dio",
                  "$BOARD_F_FLASH": "80000000L", "$BOARD_F_CPU": "240000000L"}
        return values.get(value, value)

    def BoardConfig(self):
        return {"build.mcu": "esp32s3", "build.arduino.memory_type": "dio_opi"}


class TraceBuildGuardTests(unittest.TestCase):
    def test_profile_requires_diagnostic_defines_and_keeps_manifest_contract(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            variant = root / "sdk/esp32s3/dio_opi"
            variant.mkdir(parents=True)
            (variant / "libesp_psram.a").touch()
            framework_names = ("CONFIG_SPIRAM", "CONFIG_SPIRAM_MODE_OCT", "CONFIG_SPIRAM_SPEED_80M",
                               "CONFIG_SPIRAM_BOOT_INIT", "CONFIG_TINYUSB_ENABLED", "CONFIG_TINYUSB_CDC_ENABLED",
                               "CONFIG_TINYUSB_MSC_ENABLED", "CONFIG_ESPTOOLPY_FLASHMODE_DIO",
                               "CONFIG_ESPTOOLPY_FLASHFREQ_80M", "CONFIG_ESPTOOLPY_FLASHSIZE_16MB")
            config = "".join(f"#define {name} 1\n" for name in framework_names).encode()
            (variant / "include").mkdir()
            (variant / "include/sdkconfig.h").write_bytes(config)
            (root / "sdk/esp32s3/pioarduino-build.py").touch()
            core = root / "arduino/cores/esp32"
            core.mkdir(parents=True)
            (core / "USB.h").touch()
            (core / "USBMSC.h").touch()
            (root / "firmware.map").write_text("/esp32s3/dio_opi/libesp_psram.a(esp_psram.c.obj)")
            (root / "partitions_picco.csv").write_bytes(b"partitions")
            image = root / "firmware.bin"
            image.write_bytes(b"CrossPoint_Picco PSRAM enabled but initialization failed. Bailing out.")
            env = FakeEnv(root)
            real_sha256 = hashlib.sha256
            def fake_sha256(data=b""):
                if data == config:
                    return SimpleNamespace(hexdigest=lambda: "dafbd78da7e0c505555c926c3112eab9e4617fd352565a9d9dc7bc37d2843faa")
                return real_sha256(data)
            with patch.object(hashlib, "sha256", side_effect=fake_sha256):
                module = runpy.run_path(str(ROOT / "scripts/picco_prebuilt_libraries.py"),
                                        init_globals={"Import": lambda _: None, "env": env})
            required = {"FREEINK_DEVICE_PICCO": "1", "FREEINK_CAP_USB_MSC": "1", "BOARD_HAS_PSRAM": "1",
                        "ARDUINO_USB_MODE": "1", "ARDUINO_USB_CDC_ON_BOOT": "1", "EINK_DISPLAY_SINGLE_BUFFER_MODE": "1",
                        "USE_BLOCK_DEVICE_INTERFACE": "1", "DESTRUCTOR_CLOSES_FILE": "1", "XML_GE": "0"}
            env.defines = list(required.items())
            with self.assertRaisesRegex(RuntimeError, "heap-trace flags"):
                module["write_install_manifest"]([image], [], env)
            env.defines += [("PICCO_HEAP_TRACE", "1"), ("CONFIG_HEAP_TRACING", "1"),
                            ("CONFIG_HEAP_TRACING_STANDALONE", "1"), ("CONFIG_HEAP_TRACING_STACK_DEPTH", "4")]
            module["write_install_manifest"]([image], [], env)
            manifest = json.loads(Path(str(image) + ".picco.json").read_text())
            self.assertEqual(manifest["defines"], required)
            self.assertEqual(manifest["sha256"], hashlib.sha256(image.read_bytes()).hexdigest())
            env.env_name = "picco"
            with self.assertRaisesRegex(RuntimeError, "only permitted"):
                module["write_install_manifest"]([image], [], env)


if __name__ == "__main__":
    unittest.main()
