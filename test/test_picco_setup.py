import importlib.util
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

SCRIPT = Path(__file__).resolve().parents[1] / "tools/picco/setup.py"
spec = importlib.util.spec_from_file_location("picco_setup", SCRIPT)
setup = importlib.util.module_from_spec(spec)
spec.loader.exec_module(setup)


class NestedPlatformioTest(unittest.TestCase):
    def test_symlinked_core_uses_stable_launcher_and_preserves_existing_files(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory).resolve()
            core = root / "core with space"
            core.mkdir()
            alias = root / "alias"
            alias.symlink_to(core, target_is_directory=True)
            penv = core / "penv"
            commands = []

            def run(*args, **_kwargs):
                commands.append(args)
                if args[1] == "venv":
                    (penv / "bin").mkdir(parents=True)
                    (penv / "bin/python").touch()
                    (penv / "pyvenv.cfg").touch()
                elif args[1:3] == ("pip", "install"):
                    executable = shlex.quote(str(penv / "bin/python"))
                    (penv / "bin/pio").write_text(f"#!/bin/sh\n'''exec' {executable} \"$0\" \"$@\"\n' '''\n")

            def output(args, **_kwargs):
                if args[-1] == "--version":
                    return f"PlatformIO Core, version {setup.PIOARDUINO_VERSION}\n"
                return (f"{sys.version_info.major}.{sys.version_info.minor}\n"
                        if "sys.version_info" in args[-1] else f"{setup.PIOARDUINO_VERSION}\n")

            with patch.dict(os.environ, {"PLATFORMIO_CORE_DIR": str(alias)}), \
                    patch.object(setup, "run", side_effect=run), \
                    patch.object(setup.subprocess, "check_output", side_effect=output):
                setup.setup_nested_platformio()
                sentinel = penv / ".espidf-preserved"
                sentinel.write_text("keep")
                (penv / "bin/pio").write_text("#!/stale/checkout/bin/python\n")
                setup.setup_nested_platformio()
                self.assertIn("--reinstall-package", commands[-1])
                setup.setup_nested_platformio()

            self.assertEqual(sentinel.read_text(), "keep")
            self.assertIn(shlex.quote(str(penv / "bin/python")), (penv / "bin/pio").read_text())
            self.assertEqual(sum(args[1] == "venv" for args in commands), 1)
            self.assertNotIn("--reinstall-package", commands[-1])

    def test_rejects_launcher_that_does_not_run(self):
        with tempfile.TemporaryDirectory() as directory:
            core = Path(directory).resolve()
            penv = core / "penv"
            (penv / "bin").mkdir(parents=True)
            (penv / "bin/python").touch()
            (penv / "pyvenv.cfg").touch()
            (penv / "bin/pio").write_text(f"#!{penv}/bin/python\n")

            def output(args, **_kwargs):
                if args[-1] == "--version":
                    return ""
                return (f"{sys.version_info.major}.{sys.version_info.minor}\n"
                        if "sys.version_info" in args[-1] else f"{setup.PIOARDUINO_VERSION}\n")

            with patch.dict(os.environ, {"PLATFORMIO_CORE_DIR": str(core)}), \
                    patch.object(setup, "run"), \
                    patch.object(setup.subprocess, "check_output", side_effect=output):
                with self.assertRaises(SystemExit):
                    setup.setup_nested_platformio()

    def test_refuses_to_replace_an_existing_broken_environment(self):
        with tempfile.TemporaryDirectory() as directory:
            core = Path(directory).resolve()
            penv = core / "penv"
            penv.mkdir()
            sentinel = penv / "existing-data"
            sentinel.write_text("keep")
            with patch.dict(os.environ, {"PLATFORMIO_CORE_DIR": str(core)}), \
                    patch.object(setup, "run") as run:
                with self.assertRaises(SystemExit):
                    setup.setup_nested_platformio()
            run.assert_not_called()
            self.assertEqual(sentinel.read_text(), "keep")

    def test_refuses_a_different_python_without_clearing_the_environment(self):
        with tempfile.TemporaryDirectory() as directory:
            core = Path(directory).resolve()
            penv = core / "penv"
            (penv / "bin").mkdir(parents=True)
            (penv / "bin/python").touch()
            (penv / "pyvenv.cfg").touch()
            sentinel = penv / "existing-data"
            sentinel.write_text("keep")
            with patch.dict(os.environ, {"PLATFORMIO_CORE_DIR": str(core)}), \
                    patch.object(setup, "run") as run, \
                    patch.object(setup.subprocess, "check_output", return_value="0.0\n"):
                with self.assertRaises(SystemExit):
                    setup.setup_nested_platformio()
            run.assert_not_called()
            self.assertEqual(sentinel.read_text(), "keep")


class SimulatorPatchTest(unittest.TestCase):
    def test_clean_legacy_and_locally_modified_simulators(self):
        with tempfile.TemporaryDirectory() as directory:
            repo = Path(directory).resolve() / "simulator"
            repo.mkdir()

            def git(*args):
                return subprocess.check_output(["git", *args], cwd=repo, text=True).strip()

            git("init", "-q")
            git("config", "user.email", "test@example.com")
            git("config", "user.name", "Test")
            files = setup.SIMULATOR_TEST_FILES
            for path in files:
                target = repo / path
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text("base\n")
            git("add", ".")
            git("commit", "-qm", "base")
            base = git("rev-parse", "HEAD")
            (repo / files[1]).write_text("legacy\n")
            git("add", ".")
            git("commit", "-qm", "legacy")
            legacy = git("rev-parse", "HEAD")
            legacy_blob = git("rev-parse", f"HEAD:{files[1]}")
            for path in files:
                (repo / path).write_text("final " + path + "\n")
            git("add", ".")
            git("commit", "-qm", "final")
            final = git("rev-parse", "HEAD")
            final_blobs = tuple(git("rev-parse", f"HEAD:{path}") for path in files)
            full_patch = repo.parent / "full.patch"
            wake_patch = repo.parent / "wake.patch"
            legacy_patch = repo.parent / "legacy.patch"
            full_patch.write_text(git("diff", "--binary", base, final) + "\n")
            wake_patch.write_text(git("diff", "--binary", legacy, final) + "\n")
            legacy_patch.write_text(git("diff", "--binary", base, legacy) + "\n")
            with patch.object(setup, "SIMULATOR", repo), patch.object(setup, "SIMULATOR_REVISION", base), \
                    patch.object(setup, "SIMULATOR_PREVIOUS_FIXED_REVISION", legacy), \
                    patch.object(setup, "SIMULATOR_FIXED_REVISION", final), \
                    patch.object(setup, "SIMULATOR_PREVIOUS_TEST_BLOB", legacy_blob), \
                    patch.object(setup, "SIMULATOR_FIXED_BLOBS", final_blobs), \
                    patch.object(setup, "SIMULATOR_TEST_PATCH", full_patch), \
                    patch.object(setup, "SIMULATOR_WAKE_PATCH", wake_patch):
                for revision, apply_legacy in ((base, False), (base, True), (legacy, False), (final, False)):
                    with self.subTest(revision=revision, apply_legacy=apply_legacy):
                        git("reset", "--hard", "-q", final)
                        git("checkout", "--detach", "-q", revision)
                        if apply_legacy:
                            git("apply", str(legacy_patch))
                        setup.prepare_simulator()
                        self.assertEqual(tuple(git("hash-object", path) for path in files), final_blobs)
                        setup.prepare_simulator()  # idempotent
                git("reset", "--hard", "-q", final)
                git("checkout", "--detach", "-q", base)
                modified = repo / files[0]
                modified.write_text("user edit\n")
                with self.assertRaises(SystemExit):
                    setup.prepare_simulator()
                self.assertEqual(modified.read_text(), "user edit\n")
                git("reset", "--hard", "-q", final)
                git("checkout", "--detach", "-q", final)
                modified.write_text("different user edit\n")
                with self.assertRaises(SystemExit):
                    setup.prepare_simulator()
                self.assertEqual(modified.read_text(), "different user edit\n")


if __name__ == "__main__":
    unittest.main()
