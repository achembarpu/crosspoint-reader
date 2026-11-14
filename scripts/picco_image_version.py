"""Version and validate the Picco ESP-IDF application descriptor."""

import re
import subprocess
from pathlib import Path


def sdk_is_dirty(project_dir):
    project_dir = Path(project_dir)
    entry = subprocess.check_output(
        ["git", "ls-tree", "HEAD", "--", "freeink-sdk"], cwd=project_dir, text=True
    ).strip()
    if not entry:
        return False
    match = re.fullmatch(r"160000 commit ([0-9a-f]{40})\tfreeink-sdk", entry)
    if not match:
        raise ValueError("Cannot identify the pinned FreeInk SDK revision")
    sdk = project_dir / "freeink-sdk"
    root = subprocess.check_output(["git", "-C", str(sdk), "rev-parse", "--show-toplevel"], text=True).strip()
    if Path(root).resolve() != sdk.resolve():
        raise ValueError("FreeInk SDK checkout is missing")
    revision = subprocess.check_output(["git", "-C", str(sdk), "rev-parse", "--verify", "HEAD"], text=True).strip()
    status = subprocess.check_output(
        ["git", "-C", str(sdk), "status", "--porcelain", "--untracked-files=normal", "--ignore-submodules=none"],
        text=True,
    )
    nested = subprocess.check_output(["git", "-C", str(sdk), "submodule", "status", "--recursive"], text=True)
    return revision != match.group(1) or bool(status) or any(line and line[0] in "-+U" for line in nested.splitlines())


def image_version(project_dir, base_version):
    if not re.fullmatch(r"[0-9A-Za-z.+_-]+", base_version):
        raise ValueError("Invalid CrossPoint version")
    revision = subprocess.check_output(
        ["git", "rev-parse", "--verify", "HEAD"], cwd=project_dir, text=True
    ).strip()
    if not re.fullmatch(r"[0-9a-f]{40}", revision):
        raise ValueError("Cannot identify the firmware revision")
    status = subprocess.check_output(
        ["git", "status", "--porcelain", "--untracked-files=normal", "--ignore-submodules=none"],
        cwd=project_dir, text=True,
    )
    sdk_dirty = sdk_is_dirty(project_dir)
    version = f"{base_version}-g{revision[:12]}" + ("-dirty" if status or sdk_dirty else "")
    if len(version.encode("ascii")) >= 32:
        raise ValueError("Picco image version does not fit the ESP-IDF descriptor")
    return version


def read_image_version(image):
    # ESP image header (24 bytes), first segment header (8), descriptor magic,
    # then three 32-bit fields before its 32-byte version string.
    descriptor = 32
    if len(image) < descriptor + 48 or image[0] != 0xE9 or image[descriptor:descriptor + 4] != b"\x32\x54\xcd\xab":
        raise ValueError("Missing ESP-IDF application descriptor")
    version = image[descriptor + 16:descriptor + 48]
    if b"\0" not in version:
        raise ValueError("Unterminated ESP-IDF image version")
    return version.split(b"\0", 1)[0].decode("ascii")
