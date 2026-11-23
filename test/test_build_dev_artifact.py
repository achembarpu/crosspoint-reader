"""Exercise artifact provenance and image validation with a fake PlatformIO build."""

import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

SOURCE = Path(__file__).resolve().parents[1] / "tools/picco/build_dev_artifact.py"


def test_image(chip_id=9):
    image = bytearray(struct.pack("<BBBBI", 0xE9, 1, 2, 0x3F, 0x4037613C))
    extended = bytearray(16)
    extended[0] = 0xEE
    extended[4:6] = struct.pack("<H", chip_id)
    extended[15] = 1
    image += extended
    payload = b"\x01\x02\x03\x04"
    image += struct.pack("<II", 0x3FC9E200, len(payload)) + payload
    image += bytes((15 - len(image) % 16) % 16)
    checksum = 0xEF
    for byte in payload:
        checksum ^= byte
    image.append(checksum)
    image += hashlib.sha256(image).digest()
    return bytes(image)


class ArtifactTest(unittest.TestCase):
    def test_build_and_reject_changes(self):
        with tempfile.TemporaryDirectory() as directory:
            workspace = Path(directory)
            repo = workspace / "repo"
            target = repo / "tools/picco/build_dev_artifact.py"
            target.parent.mkdir(parents=True)
            shutil.copyfile(SOURCE, target)
            (repo / ".gitignore").write_text(".pio/\n*.local*\n")
            subprocess.run(["git", "init", "-q", str(repo)], check=True)
            subprocess.run(["git", "-C", str(repo), "add", "."], check=True)
            subprocess.run(["git", "-C", str(repo), "-c", "user.name=Test", "-c", "user.email=test@example.com",
                            "commit", "-qm", "test"], check=True)
            bin_dir = workspace / "bin"
            bin_dir.mkdir()
            fake = bin_dir / "pio"
            config = [["env:picco", [["board", "esp32-s3-devkitc1-n16r8"], ["board_build.mcu", "esp32s3"],
                       ["board_build.partitions", "partitions_picco.csv"], ["board_build.arduino.memory_type", "dio_opi"],
                       ["build_flags", ["-DFREEINK_DEVICE_PICCO=1", "-DBOARD_HAS_PSRAM",
                                        "-DUSE_BLOCK_DEVICE_INTERFACE=1"]]]]]
            config_file = workspace / "config.json"
            config_file.write_text(json.dumps(config))
            fake.write_text('''#!/bin/sh
if [ "$1" = "--version" ]; then printf 'PlatformIO fake\\n'; exit; fi
if [ "$1" = "project" ]; then cat "$TEST_CONFIG"; exit; fi
mkdir -p .pio/build/picco
cp "$TEST_IMAGE" .pio/build/picco/firmware.bin
if [ "$MUTATE_BUILD" = yes ]; then touch changed.cpp; fi
''')
            fake.chmod(0o755)
            image_file = workspace / "image.bin"
            image_file.write_bytes(test_image())
            env = {**os.environ, "PATH": str(bin_dir) + ":" + os.environ["PATH"],
                   "TEST_CONFIG": str(config_file), "TEST_IMAGE": str(image_file)}
            run = lambda: subprocess.run([os.sys.executable, str(target)], cwd=repo, env=env, text=True,
                                         capture_output=True)
            result = run()
            self.assertEqual(result.returncode, 0, result.stderr)
            latest = workspace / "artifacts/picco/latest.json"
            metadata = json.loads(latest.read_text())
            self.assertEqual(metadata["bytes"], len(test_image()))
            self.assertTrue((latest.parent / metadata["image"]).is_file())
            self.assertEqual(metadata["git_commit"], subprocess.check_output(
                ["git", "rev-parse", "HEAD"], cwd=repo, text=True).strip())
            first_metadata = metadata["metadata"]
            self.assertEqual(run().returncode, 0)
            self.assertNotEqual(json.loads(latest.read_text())["metadata"], first_metadata)
            self.assertTrue((latest.parent / first_metadata).exists())
            saved_latest = latest.read_text()
            (repo / "new.cpp").touch()
            self.assertIn("source changes", run().stderr)
            (repo / "new.cpp").unlink()
            (repo / "src").mkdir()
            for extension in ("cpp", "cxx", "asm", "SPP"):
                ignored = repo / f"src/experiment.local.{extension}"
                ignored.touch()
                self.assertIn("Ignored source", run().stderr)
                ignored.unlink()
            translations = repo / "lib/I18n/translations"
            translations.mkdir(parents=True)
            ignored_yaml = translations / "extra.local.yaml"
            ignored_yaml.touch()
            self.assertIn("Ignored source", run().stderr)
            ignored_yaml.unlink()
            asset = repo / "src/extra.local.svg"
            asset.touch()
            self.assertIn("Ignored source", run().stderr)
            asset.unlink()
            env["MUTATE_BUILD"] = "yes"
            self.assertIn("source changes", run().stderr)
            (repo / "changed.cpp").unlink()
            env["MUTATE_BUILD"] = "no"
            for invalid in (b"\xe9fake", test_image(chip_id=5), test_image()[:-1],
                            test_image()[:32] + b"\x00" + test_image()[33:]):
                image_file.write_bytes(invalid)
                result = run()
                self.assertNotEqual(result.returncode, 0, invalid)
                self.assertEqual(latest.read_text(), saved_latest)
            image_file.write_bytes(test_image())
            config[0][1].append(["build_unflags", ["-DFREEINK_DEVICE_PICCO=1"]])
            config_file.write_text(json.dumps(config))
            self.assertIn("build_unflags", run().stderr)
            config[0][1].pop()
            config[0][1][0][1] = "wrong-board"
            config_file.write_text(json.dumps(config))
            self.assertIn("Unexpected Picco build configuration", run().stderr)
            self.assertEqual(latest.read_text(), saved_latest)


if __name__ == "__main__":
    unittest.main()
