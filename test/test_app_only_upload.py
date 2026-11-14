import configparser
import runpy
import sys
import types
import tempfile
import unittest
from unittest.mock import patch
from pathlib import Path


SCRIPT = Path(__file__).resolve().parents[1] / "scripts" / "app_only_upload.py"
UPLOAD_COMMAND = "$UPLOADER $UPLOADERFLAGS $ESP32_APP_OFFSET $SOURCE"


class FakeEnvironment(dict):
    def subst(self, value):
        return str(value).replace("$BUILD_DIR", "/build/picco")

    def Replace(self, **values):
        self.update(values)

    def AddPreAction(self, target, callback):
        self.action = callback


class AppOnlyUploadTest(unittest.TestCase):
    def environment(self):
        extras = [("0x0000", "$BUILD_DIR/bootloader.bin"),
                  ("0x8000", "$BUILD_DIR/partitions.bin"),
                  ("0xe000", "/packages/boot_app0.bin")]
        prefix = [
            "--chip", "esp32s3", "--port", '"$UPLOAD_PORT"', "--baud", "$UPLOAD_SPEED",
            "--before", "default-reset", "--after", "hard-reset", "write-flash", "-z",
            "--flash-mode", "${__get_board_flash_mode(__env__)}", "--flash-freq",
            "${__get_board_f_image(__env__)}", "--flash-size", "detect",
        ]
        return FakeEnvironment(
            UPLOAD_PROTOCOL="esptool",
            UPLOADCMD=UPLOAD_COMMAND,
            UPLOADERFLAGS=prefix + [part for offset, path in extras
                                    for part in (offset, path.replace("$BUILD_DIR", "/build/picco"))],
            FLASH_EXTRA_IMAGES=extras,
        ), prefix

    def apply(self, env, targets=()):
        scons = types.ModuleType("SCons")
        script = types.ModuleType("SCons.Script")
        script.COMMAND_LINE_TARGETS = list(targets)
        with patch.dict(sys.modules, {"SCons": scons, "SCons.Script": script}):
            runpy.run_path(str(SCRIPT), init_globals={"Import": lambda _: None, "env": env})

    def test_rejects_erase_targets(self):
        for target in ("erase", "erase_upload"):
            env, _ = self.environment()
            with self.subTest(target=target), self.assertRaisesRegex(RuntimeError, "erase targets are disabled"):
                self.apply(env, [target])

    def test_removes_all_extra_images_and_preserves_options(self):
        env, prefix = self.environment()
        self.apply(env)
        self.assertEqual(env["UPLOADERFLAGS"], prefix)
        self.assertEqual(env["FLASH_EXTRA_IMAGES"], [])
        self.assertEqual(env["UPLOADCMD"], "$UPLOADER $UPLOADERFLAGS 0xe0000 $SOURCE")

    def test_rejects_extra_images_or_erase_flags_in_prefix(self):
        for unsafe in (["--erase-all"], ["0x0000", "bootloader.bin"]):
            env, _ = self.environment()
            env["UPLOADERFLAGS"][0:0] = unsafe
            with self.subTest(unsafe=unsafe), self.assertRaises(RuntimeError):
                self.apply(env)

    def test_image_must_fit_the_stock_partition(self):
        env, _ = self.environment()
        self.apply(env)
        with tempfile.TemporaryDirectory() as directory:
            image = Path(directory) / "firmware.bin"
            image.write_bytes(b"valid")
            env.subst = lambda _: str(image)
            env.action(target=None, source=[image], env=env)
            with image.open("wb") as output:
                output.truncate(0xE70001)
            with self.assertRaises(RuntimeError):
                env.action(None, [image], env)
            image.write_bytes(b"")
            with self.assertRaises(RuntimeError):
                env.action(None, [image], env)

    def test_rejects_unexpected_upload_source(self):
        env, _ = self.environment()
        self.apply(env)
        with tempfile.TemporaryDirectory() as directory:
            image = Path(directory) / "firmware.bin"
            other = Path(directory) / "other.bin"
            image.write_bytes(b"valid")
            other.write_bytes(b"different")
            env.subst = lambda _: str(image)
            for sources in ([], [other], [image, other]):
                with self.subTest(sources=sources), self.assertRaises(RuntimeError):
                    env.action(None, sources, env)

    def test_rejects_command_mutation_before_upload(self):
        for field in ("UPLOAD_PROTOCOL", "UPLOADCMD", "UPLOADERFLAGS", "FLASH_EXTRA_IMAGES"):
            env, _ = self.environment()
            self.apply(env)
            if field == "UPLOADERFLAGS":
                env[field] = env[field] + ["0x0", "other.bin"]
            elif field == "FLASH_EXTRA_IMAGES":
                env[field] = [("0x0", "other.bin")]
            else:
                env[field] += " changed"
            with self.subTest(field=field), self.assertRaises(RuntimeError):
                env.action(None, [], env)

    def test_all_picco_environments_install_guard(self):
        config = configparser.ConfigParser(interpolation=None)
        config.read(SCRIPT.parents[1] / "platformio.ini")
        for name in ("picco", "picco-gh_release", "picco-gh_release_rc"):
            with self.subTest(environment=name):
                scripts = config[f"env:{name}"]["extra_scripts"].splitlines()
                self.assertIn("post:scripts/app_only_upload.py", [s.strip() for s in scripts])

    def test_stock_partition_table_matches_guard(self):
        partition_file = SCRIPT.parents[1] / "partitions_picco.csv"
        entries = [line.split(",") for line in partition_file.read_text().splitlines()
                   if line.strip() and not line.lstrip().startswith("#")]
        app, = [entry for entry in entries if entry[0].strip() == "app"]
        self.assertEqual([value.strip() for value in app[1:5]],
                         ["app", "ota_0", "0xE0000", "0xE70000"])

    def test_unknown_flag_layout_fails_closed(self):
        env, _ = self.environment()
        env["UPLOADERFLAGS"][-1] = "/unexpected/image.bin"
        with self.assertRaises(RuntimeError):
            self.apply(env)

    def test_changed_upload_command_fails_closed(self):
        env, _ = self.environment()
        env["UPLOADCMD"] += " 0x0 unknown.bin"
        with self.assertRaises(RuntimeError):
            self.apply(env)

    def test_missing_image_metadata_fails_closed(self):
        env, _ = self.environment()
        env["FLASH_EXTRA_IMAGES"] = []
        with self.assertRaises(RuntimeError):
            self.apply(env)


if __name__ == "__main__":
    unittest.main()
