# Upload only the application image within the Picco stock app partition.
import os

from SCons.Script import COMMAND_LINE_TARGETS

Import("env")

if {"erase", "erase_upload"}.intersection(COMMAND_LINE_TARGETS):
    raise RuntimeError("Picco app-only upload: erase targets are disabled")

# The platform builder has already appended FLASH_EXTRA_IMAGES to
# UPLOADERFLAGS. Fail closed if its command layout changes.
expected_command = "$UPLOADER $UPLOADERFLAGS $ESP32_APP_OFFSET $SOURCE"
if env.get("UPLOAD_PROTOCOL") != "esptool" or env.get("UPLOADCMD") != expected_command:
    raise RuntimeError("Picco app-only upload: unsupported upload command")

images = env.get("FLASH_EXTRA_IMAGES", [])
if not images:
    raise RuntimeError("Picco app-only upload: missing platform extra images")

extra_flags = [str(part) for offset, path in images for part in (offset, env.subst(path))]
flags = list(env.get("UPLOADERFLAGS", []))
safe_flags = [
    "--chip", "esp32s3", "--port", '"$UPLOAD_PORT"', "--baud", "$UPLOAD_SPEED",
    "--before", "default-reset", "--after", "hard-reset", "write-flash", "-z",
    "--flash-mode", "${__get_board_flash_mode(__env__)}", "--flash-freq",
    "${__get_board_f_image(__env__)}", "--flash-size", "detect",
]
if [str(value) for value in flags] != safe_flags + extra_flags:
    raise RuntimeError("Picco app-only upload: unexpected upload flags")


def check_picco_image(target, source, env):
    # Recheck after later PlatformIO scripts have had a chance to run.
    if (env.get("UPLOAD_PROTOCOL") != "esptool" or
            env.get("UPLOADCMD") != "$UPLOADER $UPLOADERFLAGS 0xe0000 $SOURCE" or
            [str(value) for value in env.get("UPLOADERFLAGS", [])] != safe_flags or
            env.get("FLASH_EXTRA_IMAGES", [])):
        raise RuntimeError("Picco app-only upload: command changed after validation")
    expected = env.subst("$BUILD_DIR/${PROGNAME}.bin")
    if len(source) != 1 or os.path.abspath(str(source[0])) != os.path.abspath(expected):
        raise RuntimeError("Picco app-only upload: unexpected image source")
    size = os.path.getsize(str(source[0]))
    if not 0 < size <= 0xE70000:
        raise RuntimeError("Picco app-only upload: image exceeds the stock app partition")


env.Replace(FLASH_EXTRA_IMAGES=[], UPLOADERFLAGS=safe_flags,
            UPLOADCMD="$UPLOADER $UPLOADERFLAGS 0xe0000 $SOURCE")
env.AddPreAction("upload", check_picco_image)
