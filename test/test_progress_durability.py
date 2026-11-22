"""Execute the progress store and the production EPUB, TXT and XTC save/reopen paths."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
reader = ROOT / "src/activities/reader"
fixtures = ROOT / "test/progress_durability"


def block(path, signature):
    source = path.read_text()
    start = source.index(signature)
    opening = source.index("{", start)
    depth = 1
    end = opening + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


harness = (fixtures / "ProgressDurabilityTest.cpp").read_text()
methods = {
    "REFLOW_OPEN": ("EpubReaderActivity.cpp", "bool EpubReaderActivity::loadBook("),
    "REFLOW_SAVE": ("EpubReaderUtils.h", "inline bool saveProgress("),
    "XTC_OPEN": ("XtcReaderActivity.cpp", "bool XtcReaderActivity::loadBook("),
    "XTC_SAVE": ("XtcReaderActivity.cpp", "void XtcReaderActivity::saveProgress("),
    "XTC_RENDER": ("XtcReaderActivity.cpp", "void XtcReaderActivity::renderBook("),
}
for tag, (filename, signature) in methods.items():
    harness = harness.replace("// " + tag, block(reader / filename, signature))

with tempfile.TemporaryDirectory() as work:
    cpp = Path(work) / "reader_test.cpp"
    cpp.write_text(harness)
    binary = Path(work) / "reader_test"
    command = [
        "c++", "-std=c++20", "-Wall", "-Wextra", "-Werror",
        "-I", str(fixtures / "stubs"), "-I", str(reader),
        str(cpp), str(reader / "ProgressFile.cpp"), "-o", str(binary),
    ]
    subprocess.run(command, check=True)
    subprocess.run([str(binary)], check=True)
