#!/usr/bin/env python3
"""Exercise PlatformIO's Picco upload action with a fake uploader and port."""

import json
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[2]


def main():
    cache = ROOT / ".cache"
    cache.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="picco-upload-", dir=cache) as directory:
        temporary = Path(directory)
        result = temporary / "arguments.json"
        port = temporary / "nonexistent-port"
        uploader = temporary / "fake-uploader"
        uploader.write_text(
            "#!/usr/bin/env python3\n"
            "import json, sys\n"
            f"open({str(result)!r}, 'w').write(json.dumps(sys.argv[1:]))\n"
        )
        uploader.chmod(0o755)
        override = temporary / "override.py"
        override.write_text(
            'Import("env")\n'
            f'env.Replace(UPLOADER={str(uploader)!r}, UPLOAD_PORT={str(port)!r})\n'
        )
        config_text = (ROOT / "platformio.ini").read_text()
        marker = "[env:picco]\n"
        if config_text.count(marker) != 1:
            raise RuntimeError("Cannot locate the Picco environment in platformio.ini")
        picco_start = config_text.index(marker)
        script = "  post:scripts/app_only_upload.py"
        script_start = config_text.index(script, picco_start)
        next_env = config_text.find("\n[env:", picco_start + len(marker))
        if next_env != -1 and script_start > next_env:
            raise RuntimeError("Cannot locate the Picco upload script in platformio.ini")
        config = temporary / "platformio.ini"
        config.write_text(config_text[:script_start] + config_text[script_start:].replace(
            script, script + f"\n  post:{override}", 1
        ))
        subprocess.run(
            ["pio", "run", "-d", str(ROOT), "-c", str(config), "--disable-auto-clean",
             "-e", "picco", "-t", "upload", "--upload-port", str(port)],
            cwd=ROOT, check=True,
        )
        arguments = json.loads(result.read_text())
        expected = [
            "--chip", "esp32s3", "--port", str(port), "--baud", "921600",
            "--before", "default-reset", "--after", "hard-reset", "write-flash", "-z",
            "--flash-mode", "dio", "--flash-freq", "80m", "--flash-size", "detect",
            "0xe0000", ".pio/build/picco/firmware.bin",
        ]
        if arguments != expected:
            raise RuntimeError(f"Unexpected Picco uploader arguments: {arguments!r}")
        print("Picco upload action passed: fake uploader received only the app image")
        for target in ("erase", "erase_upload"):
            result.unlink(missing_ok=True)
            if port.exists():
                raise RuntimeError("Fake upload port unexpectedly exists")
            rejected = subprocess.run(
                ["pio", "run", "-d", str(ROOT), "-c", str(config), "--disable-auto-clean",
                 "-e", "picco", "-t", target, "--upload-port", str(port)],
                cwd=ROOT, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False,
            )
            if (rejected.returncode == 0 or "erase targets are disabled" not in rejected.stdout
                    or result.exists()):
                raise RuntimeError(f"Picco {target} was not safely rejected: {rejected.stdout}")
            print(f"Picco {target} rejected before the fake uploader ran")


if __name__ == "__main__":
    main()
