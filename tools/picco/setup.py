#!/usr/bin/env python3
"""Set up the local, non-flashing Picco development environment."""

from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
SIMULATOR = ROOT.parent / "crosspoint-simulator"
SIMULATOR_REVISION = "84c3421da6f707d6ebe919b3fafca7387ff06464"
SIMULATOR_URL = "https://github.com/crosspoint-reader/crosspoint-simulator.git"


def run(*args: str, cwd: Path = ROOT) -> None:
    subprocess.run(args, cwd=cwd, check=True)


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

    if not SIMULATOR.exists():
        run("git", "clone", SIMULATOR_URL, str(SIMULATOR))
        run("git", "checkout", "--detach", SIMULATOR_REVISION, cwd=SIMULATOR)
    revision = subprocess.check_output(
        ["git", "rev-parse", "HEAD"], cwd=SIMULATOR, text=True
    ).strip()
    if revision != SIMULATOR_REVISION:
        sys.exit(f"Simulator revision is {revision}; expected {SIMULATOR_REVISION}")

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
    run("uv", "pip", "install", "--python", str(python), "pioarduino==6.1.19", "-r", "requirements.txt")


if __name__ == "__main__":
    main()
