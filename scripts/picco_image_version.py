"""Version and validate the Picco ESP-IDF application descriptor."""

import re
import subprocess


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
    version = f"{base_version}-g{revision[:12]}" + ("-dirty" if status else "")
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
