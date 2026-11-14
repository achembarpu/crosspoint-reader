"""Keep the diagnostic tracer matched to the installed prebuilt IDF headers."""

import hashlib
import re
from pathlib import Path


EXPECTED = {
    "heap_trace.inc": "cdc5c0cff5fcaa02c9f454083eb7919632cd78c4147a67569ff97186a3295d34",
    "esp_heap_trace.h": "971344905b81fe810eb2143b1e2d58075aa5f66ec524ac0eeaf180b9f7a49a55",
}


def validate(env):
    sdk = Path(env.PioPlatform().get_package_dir("framework-arduinoespressif32-libs"))
    headers = sdk / "esp32s3/include/heap/include"
    source = Path(env.subst("$PROJECT_DIR")) / "third_party/esp-idf/heap_trace_standalone.c"
    if not source.is_file() or hashlib.sha256(source.read_bytes()).hexdigest() != (
        "ecf3dc76c373b1d35bdc9832e38240f16f5a6ddd59ca57e4ef432711461be4e7"
    ):
        raise RuntimeError("Picco heap tracer source differs from the reviewed IDF version")
    for name, expected in EXPECTED.items():
        path = headers / name
        if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != expected:
            raise RuntimeError(f"Picco heap tracer requires review for the installed IDF header: {path}")


def check_linked_tracer(target, source, env):
    link_map = Path(env.subst("$BUILD_DIR/${PROGNAME}.map")).read_text(encoding="utf-8")
    for symbol in ("heap_trace_start", "__wrap_heap_caps_malloc_base", "__wrap_heap_caps_aligned_alloc_base",
                   "__wrap_heap_caps_realloc_base", "__wrap_heap_caps_free"):
        if not re.search(rf"^\s*0x[0-9a-fA-F]+\s+{symbol}\s*$", link_map, re.MULTILINE):
            raise RuntimeError(f"Picco diagnostic image is missing heap tracing symbol {symbol}")



Import("env")  # noqa: F821 -- provided by PlatformIO
validate(env)  # noqa: F821
env.AddPostAction("$BUILD_DIR/${PROGNAME}.elf", check_linked_tracer)  # noqa: F821
