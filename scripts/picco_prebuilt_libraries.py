"""Prefer Picco's PSRAM-enabled libraries over shared custom-core outputs."""

import hashlib
import json
from os import listdir
from os.path import isfile, join
from pathlib import Path
import re
import sys

Import("env")

sys.path.insert(0, env.subst("$PROJECT_DIR/scripts"))
from picco_image_version import image_version, read_image_version

framework = env.PioPlatform().get_package_dir("framework-arduinoespressif32-libs")
variant = join(framework, "esp32s3", "dio_opi")
if not isfile(join(variant, "libesp_psram.a")):
    raise RuntimeError("Picco build requires the prebuilt dio_opi PSRAM library")
framework_defines = {
    "CONFIG_SPIRAM": "1",
    "CONFIG_SPIRAM_MODE_OCT": "1",
    "CONFIG_SPIRAM_SPEED_80M": "1",
    "CONFIG_SPIRAM_BOOT_INIT": "1",
    "CONFIG_TINYUSB_ENABLED": "1",
    "CONFIG_TINYUSB_CDC_ENABLED": "1",
    "CONFIG_TINYUSB_MSC_ENABLED": "1",
    "CONFIG_ESPTOOLPY_FLASHMODE_DIO": "1",
    "CONFIG_ESPTOOLPY_FLASHFREQ_80M": "1",
    "CONFIG_ESPTOOLPY_FLASHSIZE_16MB": "1",
}
config_header = Path(variant) / "include" / "sdkconfig.h"
config_bytes = config_header.read_bytes()
config_text = config_bytes.decode("utf-8")
for name, value in framework_defines.items():
    if not re.search(rf"^#define\s+{name}\s+{value}\s*$", config_text, re.MULTILINE):
        raise RuntimeError(f"Picco prebuilt framework has an invalid {name} setting")
config_sha256 = hashlib.sha256(config_bytes).hexdigest()
if config_sha256 != "dafbd78da7e0c505555c926c3112eab9e4617fd352565a9d9dc7bc37d2843faa":
    raise RuntimeError("Picco prebuilt framework configuration does not match the pinned profile")
env.Prepend(CPPPATH=[str(config_header.parent)], LIBPATH=[variant])


def framework_snapshot():
    sdk = Path(framework) / "esp32s3"
    arduino = Path(env.PioPlatform().get_package_dir("framework-arduinoespressif32")) / "cores" / "esp32"
    files = [config_header, sdk / "pioarduino-build.py", arduino / "USB.h", arduino / "USBMSC.h"]
    files += sorted((sdk / "lib").glob("*.a")) + sorted(Path(variant).glob("*.a"))
    snapshot = []
    for path in files:
        stat = path.stat()
        snapshot.append((str(path), stat.st_ino, stat.st_size, stat.st_mtime_ns))
    return tuple(snapshot)


initial_framework = framework_snapshot()


def check_prebuilt_libraries(target, source, env):
    if framework_snapshot() != initial_framework:
        raise RuntimeError("Picco framework changed during the build; rebuild with an isolated PlatformIO core")
    map_path = env.subst("$BUILD_DIR/${PROGNAME}.map")
    with open(map_path, encoding="utf-8") as link_map:
        content = link_map.read().replace("\\", "/")
    if "/esp32s3/dio_opi/libesp_psram.a(esp_psram.c.obj)" not in content:
        raise RuntimeError("Picco build did not link the dio_opi PSRAM library")
    conflicts = sorted(
        name for name in listdir(variant)
        if name.endswith(".a") and f"/esp32s3/lib/{name}(" in content
    )
    if conflicts:
        raise RuntimeError(f"Picco build linked generic libraries instead of dio_opi variants: {', '.join(conflicts)}")


env.AddPostAction("$BUILD_DIR/${PROGNAME}.elf", check_prebuilt_libraries)


def write_install_manifest(target, source, env):
    check_prebuilt_libraries(target, source, env)
    allowed_environments = {"picco", "picco-gh_release", "picco-gh_release_rc", "picco_heap_diag"}
    required_defines = {
        "FREEINK_DEVICE_PICCO": "1",
        "FREEINK_CAP_USB_MSC": "1",
        "BOARD_HAS_PSRAM": "1",
        "ARDUINO_USB_MODE": "1",
        "ARDUINO_USB_CDC_ON_BOOT": "1",
        "EINK_DISPLAY_SINGLE_BUFFER_MODE": "1",
        "USE_BLOCK_DEVICE_INTERFACE": "1",
        "DESTRUCTOR_CLOSES_FILE": "1",
        "XML_GE": "0",
    }
    defines = {}
    for item in env.get("CPPDEFINES", []):
        name, value = item if isinstance(item, (tuple, list)) else (item, 1)
        if (isinstance(name, str) and name.startswith("FREEINK_DEVICE_")
                and name != "FREEINK_DEVICE_PICCO" and str(value) != "0"):
            raise RuntimeError("Picco build enables another device profile")
        if name in required_defines or name in {"PICCO_HEAP_TRACE", "CONFIG_HEAP_TRACING",
                                                "CONFIG_HEAP_TRACING_STANDALONE", "CONFIG_HEAP_TRACING_STACK_DEPTH"}:
            defines.setdefault(name, set()).add(str(value))
    if env.subst("$PIOENV") not in allowed_environments or any(
        defines.get(name) != {value} for name, value in required_defines.items()
    ):
        raise RuntimeError("Picco build has missing or conflicting device, memory, USB, storage, or XML flags")
    trace_defines = {"PICCO_HEAP_TRACE": "1", "CONFIG_HEAP_TRACING": "1",
                     "CONFIG_HEAP_TRACING_STANDALONE": "1", "CONFIG_HEAP_TRACING_STACK_DEPTH": "4"}
    if env.subst("$PIOENV") == "picco_heap_diag":
        if any(defines.get(name) != {value} for name, value in trace_defines.items()):
            raise RuntimeError("Picco diagnostic build has missing or conflicting heap-trace flags")
    elif any(name in defines for name in trace_defines):
        raise RuntimeError("Heap tracing is only permitted in the Picco diagnostic profile")
    board = env.BoardConfig()
    if board.get("build.mcu") != "esp32s3" or board.get("build.arduino.memory_type") != "dio_opi":
        raise RuntimeError("Picco build has the wrong MCU or flash/PSRAM memory type")
    if (env.subst("$BOARD") != "esp32-s3-devkitc1-n16r8" or env.subst("$BOARD_FLASH_MODE") != "dio"
            or env.subst("$BOARD_F_FLASH") != "80000000L" or env.subst("$BOARD_F_CPU") != "240000000L"):
        raise RuntimeError("Picco build has the wrong board, flash mode, or clock settings")
    partition_file = Path(env.subst("$PARTITIONS_TABLE_CSV"))
    expected_partition_file = Path(env.subst("$PROJECT_DIR")) / "partitions_picco.csv"
    if partition_file.resolve() != expected_partition_file.resolve():
        raise RuntimeError("Picco build does not use the stock Picco partition table")
    image = Path(str(target[0]))
    image_bytes = image.read_bytes()
    version = read_image_version(image_bytes)
    current_version = image_version(env.subst("$PROJECT_DIR"), env.GetProjectConfig().get("crosspoint", "version"))
    if version != env["PICCO_IMAGE_VERSION"] or version != current_version:
        raise RuntimeError("Picco image descriptor does not match the current build revision")
    if (b"CrossPoint_Picco" not in image_bytes
            or b"PSRAM enabled but initialization failed. Bailing out." not in image_bytes):
        raise RuntimeError("Picco image is missing its device identity or PSRAM startup code")
    manifest = {
        "format": 1,
        "sha256": hashlib.sha256(image_bytes).hexdigest(),
        "image_version": version,
        "environment": env.subst("$PIOENV"),
        "mcu": "esp32s3",
        "memory_type": "dio_opi",
        "board": "esp32-s3-devkitc1-n16r8",
        "flash_mode": "dio",
        "flash_frequency": "80000000L",
        "cpu_frequency": "240000000L",
        "partition_sha256": hashlib.sha256(partition_file.read_bytes()).hexdigest(),
        "defines": {name: value for name, value in required_defines.items()},
        "framework_defines": framework_defines,
        "framework_config_sha256": config_sha256,
    }
    Path(str(image) + ".picco.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


env.AddPostAction("$BUILD_DIR/${PROGNAME}.bin", write_install_manifest)

# SCons cache restores skip post-actions and do not restore the linker map or
# manifest. Keep these two outputs local so the checks cannot be bypassed.
elf = "$BUILD_DIR/${PROGNAME}.elf"
binary = "$BUILD_DIR/${PROGNAME}.bin"
env.NoCache(elf, binary)
env.Depends(binary, [env.File("$PROJECT_DIR/scripts/picco_prebuilt_libraries.py"),
                     env.File("$PROJECT_DIR/scripts/picco_image_version.py")])
if not isfile(env.subst("$BUILD_DIR/${PROGNAME}.map")):
    env.AlwaysBuild(elf)
if not isfile(env.subst("$BUILD_DIR/${PROGNAME}.bin.picco.json")):
    env.AlwaysBuild(binary)
