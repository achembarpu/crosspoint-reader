"""Check the reader's actual EEGO image-tone selection and scope lifetime."""

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "src/activities/reader/EpubReaderActivity.cpp").read_text()
scope = source.split("  const bool pageHasImages = imageGrayscale && page.hasImages();\n", 1)[1]
scope = scope.split("  const bool pageHasImagesNeedingDecode", 1)[0]
condition = source.split("  const bool needsTextGrayscale = SETTINGS.textAntiAliasing;\n", 1)[1]
condition = condition.split("  const bool absoluteImageGrayscale", 1)[0]

harness = r'''
#include <cassert>
bool fullTone = false;
int changes = 0;
struct Display {
#if FREEINK_DEVICE_EEGO_A4
  void setOverlayFullTone(bool enabled) { fullTone = enabled; ++changes; }
#endif
} display;
namespace BoardConfig { bool isEegoA4() { return false; } }
void render(bool hasImages, bool imageGrayscale, bool needsTextGrayscale, bool early) {
  const bool pageHasImages = imageGrayscale && hasImages;
''' + scope + condition + r'''
#if FREEINK_DEVICE_EEGO_A4
  assert(fullTone == pageHasImages);
#endif
  assert(needsAnyGrayscale == (needsTextGrayscale || pageHasImages));
  if (early) return;
}
int main() {
  for (bool hasImages : {false, true})
    for (bool imageGrayscale : {false, true})
      for (bool textAa : {false, true})
        for (bool early : {false, true}) {
          render(hasImages, imageGrayscale, textAa, early);
          assert(!fullTone);
        }
#if FREEINK_DEVICE_EEGO_A4
  assert(changes == 32);
#else
  assert(changes == 0);
#endif
}
'''
harness = '#include <initializer_list>\n' + harness
with tempfile.TemporaryDirectory(prefix="eego-tone-") as temp:
    cpp = Path(temp) / "tone.cpp"
    cpp.write_text(harness)
    for enabled in (0, 1):
        output = Path(temp) / f"tone-{enabled}"
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra", "-Werror",
                        f"-DFREEINK_DEVICE_EEGO_A4={enabled}", str(cpp), "-o", str(output)], check=True)
        subprocess.run([str(output)], check=True)
print("EEGO image-tone selection and scope checks passed")
