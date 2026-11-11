#!/usr/bin/env python3
"""Set up the local, non-flashing Picco development environment."""

from pathlib import Path
import os
import shlex
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
SIMULATOR = ROOT.parent / "crosspoint-simulator"
SIMULATOR_REVISION = "84c3421da6f707d6ebe919b3fafca7387ff06464"
SIMULATOR_PREVIOUS_FIXED_REVISION = "9b3704936a4be9e8459c9fccc49981007e9560b4"
SIMULATOR_FIXED_REVISION = "aa589bea190c4c018679c221872feb24a84e1a5c"
SIMULATOR_URL = "https://github.com/crosspoint-reader/crosspoint-simulator.git"
SIMULATOR_TEST_PATCH = ROOT / "tools/picco/simulator-picco-test.patch"
SIMULATOR_WAKE_PATCH = ROOT / "tools/picco/simulator-wake.patch"
SIMULATOR_TEST_FILES = ("src/HalGPIO.cpp", "tests/picco-input.cpp", "tests/run-picco.sh")
SIMULATOR_PREVIOUS_TEST_BLOB = "9d1241b587965566104d63f458e050467cee3361"
SIMULATOR_FIXED_BLOBS = ("470ac2ca6228666059da79c34d5aef86469dcfc5",
                         "1c5b3104b658ef69d387dd97442150cb97d42d04",
                         "2371eb21ab2775c435ed2c82ae7f210b508ab815")
PIOARDUINO_VERSION = "6.1.19"


def run(*args: str, cwd: Path = ROOT) -> None:
    subprocess.run(args, cwd=cwd, check=True)


def setup_nested_platformio() -> None:
    # ESP-IDF's hybrid build starts a second pio from the core's penv.
    core = Path(os.environ.get("PLATFORMIO_CORE_DIR", str(ROOT / ".cache/platformio"))).expanduser()
    if not core.is_absolute():
        core = ROOT / core
    core = core.resolve()
    penv = core / "penv"
    python = penv / "bin/python"
    if not python.exists():
        if penv.exists() and any(penv.iterdir()):
            sys.exit(f"Cannot create nested PlatformIO environment over existing files: {penv}")
        run("uv", "venv", "--python", sys.executable, str(penv))
    if not (penv / "pyvenv.cfg").is_file():
        sys.exit(f"Nested PlatformIO environment is not a virtualenv: {penv}")
    python_version = subprocess.check_output(
        [str(python), "-c", "import sys; print(f'{sys.version_info.major}.{sys.version_info.minor}')"], text=True
    ).strip()
    expected_python = f"{sys.version_info.major}.{sys.version_info.minor}"
    if python_version != expected_python:
        sys.exit(f"Nested PlatformIO uses Python {python_version}; expected {expected_python}: {penv}")

    pio = penv / "bin/pio"
    expected_shebang = f"#!{python}"

    def launcher_matches() -> bool:
        if not pio.is_file():
            return False
        with pio.open() as launcher:
            first = launcher.readline().rstrip()
            if first == expected_shebang:
                return True
            # uv uses a shell trampoline for paths with spaces or long paths.
            second = launcher.readline().rstrip()
        prefix, suffix = "'''exec' ", ' "$0" "$@"'
        if first != "#!/bin/sh" or not second.startswith(prefix) or not second.endswith(suffix):
            return False
        try:
            return shlex.split(second[len(prefix):-len(suffix)]) == [str(python)]
        except ValueError:
            return False

    reinstall = [] if launcher_matches() else ["--reinstall-package", "pioarduino"]
    run("uv", "pip", "install", "--python", str(python), *reinstall,
        f"pioarduino=={PIOARDUINO_VERSION}")
    version = subprocess.check_output(
        [str(python), "-c", "from importlib.metadata import version; print(version('pioarduino'))"], text=True
    ).strip()
    if version != PIOARDUINO_VERSION:
        sys.exit(f"Nested PlatformIO has version {version}; expected {PIOARDUINO_VERSION}")
    if not launcher_matches():
        sys.exit(f"Nested PlatformIO launcher does not use {python}")
    try:
        launcher_version = subprocess.check_output(
            [str(pio), "--version"], text=True, env={**os.environ, "PLATFORMIO_CORE_DIR": str(core)}
        ).strip()
    except (OSError, subprocess.CalledProcessError) as error:
        sys.exit(f"Cannot run nested PlatformIO launcher {pio}: {error}")
    if launcher_version != f"PlatformIO Core, version {PIOARDUINO_VERSION}":
        sys.exit(f"Unexpected nested PlatformIO launcher version: {launcher_version!r}")


def prepare_simulator() -> None:
    if not SIMULATOR.exists():
        run("git", "clone", SIMULATOR_URL, str(SIMULATOR))
        run("git", "checkout", "--detach", SIMULATOR_REVISION, cwd=SIMULATOR)
    revision = subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=SIMULATOR, text=True).strip()
    if revision not in (SIMULATOR_REVISION, SIMULATOR_PREVIOUS_FIXED_REVISION, SIMULATOR_FIXED_REVISION):
        sys.exit(f"Simulator revision is {revision}; expected {SIMULATOR_REVISION}, "
                 f"{SIMULATOR_PREVIOUS_FIXED_REVISION} or {SIMULATOR_FIXED_REVISION}")

    def blob(path: str) -> str:
        return subprocess.check_output(["git", "hash-object", path], cwd=SIMULATOR, text=True).strip()

    current = tuple(blob(path) for path in SIMULATOR_TEST_FILES)
    if current == SIMULATOR_FIXED_BLOBS:
        return  # a previous setup already applied the patch
    if revision == SIMULATOR_FIXED_REVISION:
        sys.exit("Simulator test files have local changes; inspect them before setup")
    clean = subprocess.run(["git", "diff", "--quiet", "HEAD", "--", *SIMULATOR_TEST_FILES],
                           cwd=SIMULATOR).returncode == 0
    if revision == SIMULATOR_REVISION and not clean:
        # Setup versions before the wake fix applied exactly this one test edit.
        original = tuple(subprocess.check_output(["git", "rev-parse", f"HEAD:{path}"], cwd=SIMULATOR,
                                                 text=True).strip() for path in SIMULATOR_TEST_FILES)
        previous = (original[0], SIMULATOR_PREVIOUS_TEST_BLOB, original[2])
        if current != previous:
            sys.exit("Simulator test files have local changes; inspect them before setup")
        patch = SIMULATOR_WAKE_PATCH
    elif clean:
        patch = SIMULATOR_TEST_PATCH if revision == SIMULATOR_REVISION else SIMULATOR_WAKE_PATCH
    else:
        sys.exit("Simulator test files have local changes; inspect them before setup")
    run("git", "apply", "--check", str(patch), cwd=SIMULATOR)
    run("git", "apply", str(patch), cwd=SIMULATOR)


def main() -> None:
    # Native PlatformIO looks for gcc/g++; on macOS these can be slow xcrun
    # shims. Prefer the installed Xcode compiler when it is in its usual place.
    toolchain = Path("/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin")
    if (toolchain / "clang++").exists():
        host_bin = ROOT / ".cache/host-bin"
        host_bin.mkdir(parents=True, exist_ok=True)
        for alias, compiler in (("gcc", "clang"), ("g++", "clang++"),
                                ("cc", "clang"), ("c++", "clang++"),
                                ("ar", "ar"), ("ranlib", "ranlib")):
            link = host_bin / alias
            if not link.exists():
                link.symlink_to(toolchain / compiler)

    prepare_simulator()

    sample = (SIMULATOR / "sample-platformio-macos.ini").read_text()
    remote = "simulator=https://github.com/crosspoint-reader/crosspoint-simulator"
    if remote not in sample:
        sys.exit("Simulator sample configuration has changed; inspect it before setup")
    config = sample.replace(remote, "simulator=symlink://../crosspoint-simulator")
    config = config.replace(
        ".pio/libdeps/$PIOENV/simulator/skip_device_content_protection.py",
        "../crosspoint-simulator/skip_device_content_protection.py",
    )
    local_config = ROOT / "platformio.local.ini"
    if local_config.exists() and local_config.read_text() != config:
        sys.exit("platformio.local.ini already exists and differs; preserve and inspect it")
    local_config.write_text(config)

    python = ROOT / ".venv/bin/python"
    if not python.exists():
        run("uv", "venv", "--python", sys.executable, str(ROOT / ".venv"))
    run("uv", "pip", "install", "--python", str(python), f"pioarduino=={PIOARDUINO_VERSION}",
        "clang-format==21.1.8", "-r", "requirements.txt")
    setup_nested_platformio()


if __name__ == "__main__":
    main()
