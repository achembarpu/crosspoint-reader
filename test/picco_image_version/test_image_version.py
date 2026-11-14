import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts"))
from picco_image_version import image_version, read_image_version, sdk_is_dirty


class PiccoImageVersionTest(unittest.TestCase):
    def test_revision_and_dirty_state(self):
        with tempfile.TemporaryDirectory() as directory:
            repo = Path(directory)
            subprocess.run(["git", "init", "-q", str(repo)], check=True)
            (repo / "file").write_text("one")
            subprocess.run(["git", "-C", str(repo), "add", "file"], check=True)
            subprocess.run(["git", "-C", str(repo), "-c", "user.name=Test", "-c", "user.email=test@example.invalid",
                            "commit", "-qm", "first"], check=True)
            revision = subprocess.check_output(["git", "-C", str(repo), "rev-parse", "HEAD"], text=True).strip()
            self.assertEqual(image_version(repo, "2.0.0"), f"2.0.0-g{revision[:12]}")
            (repo / "file").write_text("two")
            self.assertEqual(image_version(repo, "2.0.0"), f"2.0.0-g{revision[:12]}-dirty")
            subprocess.run(["git", "-C", str(repo), "add", "file"], check=True)
            subprocess.run(["git", "-C", str(repo), "-c", "user.name=Test", "-c", "user.email=test@example.invalid",
                            "commit", "-qm", "second"], check=True)
            self.assertNotEqual(image_version(repo, "2.0.0"), f"2.0.0-g{revision[:12]}")
            (repo / "new-file").touch()
            self.assertTrue(image_version(repo, "2.0.0").endswith("-dirty"))
            with self.assertRaises(ValueError):
                image_version(repo, "version with spaces")
            with self.assertRaises(ValueError):
                image_version(repo, "a" * 31)

    def test_inactive_sdk_changes_are_detected(self):
        with tempfile.TemporaryDirectory() as directory:
            repo = Path(directory)
            sdk = repo / "freeink-sdk"
            subprocess.run(["git", "init", "-q", str(repo)], check=True)
            subprocess.run(["git", "init", "-q", str(sdk)], check=True)
            (sdk / "file").write_text("one")
            subprocess.run(["git", "-C", str(sdk), "add", "file"], check=True)
            commit = ["-c", "user.name=Test", "-c", "user.email=test@example.invalid", "commit", "-qm"]
            subprocess.run(["git", "-C", str(sdk), *commit, "SDK"], check=True)
            subprocess.run(["git", "-C", str(repo), "add", "freeink-sdk"], check=True, stderr=subprocess.PIPE)
            subprocess.run(["git", "-C", str(repo), *commit, "firmware"], check=True)
            self.assertFalse(sdk_is_dirty(repo))
            self.assertFalse(image_version(repo, "2.0.0").endswith("-dirty"))
            (sdk / "file").write_text("two")
            self.assertTrue(sdk_is_dirty(repo))
            self.assertTrue(image_version(repo, "2.0.0").endswith("-dirty"))
            subprocess.run(["git", "-C", str(sdk), "add", "file"], check=True)
            subprocess.run(["git", "-C", str(sdk), *commit, "new SDK"], check=True)
            self.assertTrue(sdk_is_dirty(repo))
            self.assertTrue(image_version(repo, "2.0.0").endswith("-dirty"))

    def test_image_descriptor(self):
        image = bytearray(80)
        image[0] = 0xE9
        image[32:36] = b"\x32\x54\xcd\xab"
        image[48:62] = b"2.0.0-gabcdef\0"
        self.assertEqual(read_image_version(image), "2.0.0-gabcdef")
        with self.assertRaises(ValueError):
            read_image_version(b"short")
        image[48:80] = b"x" * 32
        with self.assertRaises(ValueError):
            read_image_version(image)


if __name__ == "__main__":
    unittest.main()
