"""Generate the Picco image descriptor version before compiling the app."""

from pathlib import Path
import sys

Import("env")

project_dir = Path(env.subst("$PROJECT_DIR"))
sys.path.insert(0, str(project_dir / "scripts"))
from picco_image_version import image_version

version = image_version(project_dir, env.GetProjectConfig().get("crosspoint", "version"))
generated = Path(env.subst("$BUILD_DIR")) / "picco-generated"
generated.mkdir(parents=True, exist_ok=True)
header = generated / "picco_image_version.h"
contents = f'#pragma once\n#define PICCO_IMAGE_VERSION "{version}"\n'
if not header.exists() or header.read_text(encoding="utf-8") != contents:
    header.write_text(contents, encoding="utf-8")
env.Append(CPPPATH=[str(generated)])
env["PICCO_IMAGE_VERSION"] = version
print(f"Picco image version: {version}")
