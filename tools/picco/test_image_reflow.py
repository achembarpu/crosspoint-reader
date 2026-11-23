#!/usr/bin/env python3
"""Exercise image progress across reflow, cache recovery and book replacement."""

import io
import json
import os
import re
import shutil
import tempfile
import zipfile
from pathlib import Path

from progress_fixture import read_saved_progress

from PIL import Image, ImageDraw

import smoke


def make_fixture(destination: Path, repeated: bool = False) -> None:
    with zipfile.ZipFile(smoke.FIXTURE) as source, zipfile.ZipFile(destination, "w", zipfile.ZIP_DEFLATED) as output:
        for item in source.infolist():
            data = source.read(item.filename)
            if item.filename == "OEBPS/chapter0.xhtml":
                text = "".join("<p>" + "Simple text for testing page sizes and locations. " * 12 + "</p>"
                               for _ in range(6))
                images = "".join(f'<div><img src="image{0 if repeated else n}.png" alt=""/></div>' for n in range(12))
                data = ('<?xml version="1.0"?><html xmlns="http://www.w3.org/1999/xhtml"><body>' + text + images +
                        '</body></html>').encode()
            elif item.filename == "OEBPS/content.opf":
                entries = "".join(f'<item id="img{n}" href="image{n}.png" media-type="image/png"/>'
                                  for n in range(12))
                data = data.replace(b"</manifest>", (entries + "</manifest>").encode())
            output.writestr(item, data)
        for n in range(12):
            image = Image.new("RGB", (360, 600), "white")
            draw = ImageDraw.Draw(image)
            draw.rectangle((30 + n * 4, 50, 300, 500), outline="black", width=5)
            draw.text((100, 100), str(n), fill="black")
            data = io.BytesIO()
            image.save(data, format="PNG")
            output.writestr(f"OEBPS/image{n}.png", data.getvalue())


def make_mixed_fixture(source_path: Path, destination: Path) -> None:
    with zipfile.ZipFile(source_path) as source, zipfile.ZipFile(destination, "w", zipfile.ZIP_DEFLATED) as output:
        for item in source.infolist():
            data = source.read(item.filename)
            if item.filename == "OEBPS/chapter0.xhtml":
                text = "Simple text for testing page sizes and locations. " * 6
                data = ('<?xml version="1.0"?><html xmlns="http://www.w3.org/1999/xhtml"><body><p>' + text +
                        '</p><div><img src="image0.png" alt=""/></div></body></html>').encode()
            elif item.filename == "OEBPS/image0.png":
                image = Image.open(io.BytesIO(data)).resize((360, 320))
                buffer = io.BytesIO()
                image.save(buffer, format="PNG")
                data = buffer.getvalue()
            output.writestr(item, data)


def main() -> None:
    smoke.ARTIFACTS.mkdir(parents=True, exist_ok=True)
    root = Path(tempfile.mkdtemp(prefix="image-reflow-", dir=smoke.ARTIFACTS))
    fixture = root / "images.epub"
    make_fixture(fixture)
    changed = root / "changed.epub"
    with zipfile.ZipFile(fixture) as source, zipfile.ZipFile(changed, "w", zipfile.ZIP_DEFLATED) as output:
        for item in source.infolist():
            data = source.read(item.filename)
            if item.filename == "OEBPS/chapter0.xhtml":
                data = data.replace(b"<body>", b"<body><p>Changed chapter</p>")
            output.writestr(item, data)
    name = "reading"
    enter = ["0:WAIT:Entering activity: Home", "200:TAP:180,345", "0:WAIT:SCREEN:.*SD card.*books",
             "200:TAP:150,140", "0:WAIT:SCREEN:.*sample", "200:TAP:150,140",
             "0:WAIT:SCREEN:.*[0-9]+/[0-9]+"]
    modern_program = smoke.PROGRAM
    legacy_program = os.environ.get("XPOINT_LEGACY_SIM")
    if legacy_program:
        smoke.PROGRAM = Path(legacy_program)
    steps = enter + [f"{n * 500}:DOWN" for n in range(1, 10)] + ["5500:QUIT"]
    smoke.run_scenario(root, name, steps, [], [], fixture)
    sd = root / name / "sd"
    cache, = (sd / ".crosspoint").glob("epub_*")
    progress = cache / "progress.bin"
    if legacy_program:
        legacy = read_saved_progress(progress)
        assert len(legacy) == 10, "legacy simulator did not save a legacy position"
        smoke.PROGRAM = modern_program
        blocked_sd = root / "legacy-blocked" / "sd"
        shutil.copytree(sd, blocked_sd)
        blocked_cache, = (blocked_sd / ".crosspoint").glob("epub_*")
        fingerprint = 14695981039346656037
        for byte in legacy:
            fingerprint = ((fingerprint ^ byte) * 1099511628211) & ((1 << 64) - 1)
        obstruction = blocked_cache / f"progress.legacy.{fingerprint}"
        obstruction.write_bytes(b"different recovery data")
        smoke.run_scenario(root, "legacy-blocked", enter + ["1000:QUIT"], [], [], fixture)
        assert read_saved_progress(blocked_cache / "progress.bin") == legacy, "failed backup overwrote legacy progress"
        assert obstruction.read_bytes() == b"different recovery data", "existing backup was overwritten"
        interrupted_sd = root / "legacy-interrupted" / "sd"
        shutil.copytree(sd, interrupted_sd)
        interrupted_cache, = (interrupted_sd / ".crosspoint").glob("epub_*")
        partial = interrupted_cache / "sections/0.bin.part"
        partial.write_bytes(b"recoverable incomplete layout")
        (interrupted_sd / ".crosspoint/settings.json").write_text(json.dumps({"fontSize": 18}))
        smoke.run_scenario(root, "legacy-interrupted",
                           enter[:-1] + ["0:WAIT:SCREEN:.*Saved progress needs.*attention", "1000:QUIT"],
                           [], [], fixture)
        assert partial.read_bytes() == b"recoverable incomplete layout", "interrupted layout was removed"
        assert read_saved_progress(interrupted_cache / "progress.bin") == legacy, "interrupted progress was overwritten"
        stale_sd = root / "legacy-replaced" / "sd"
        shutil.copytree(sd, stale_sd)
        stale_cache, = (stale_sd / ".crosspoint").glob("epub_*")
        smoke.run_scenario(root, "legacy-replaced",
                           enter[:-1] + ["0:WAIT:SCREEN:.*Saved image unavailable", "1000:QUIT"],
                           [], [], changed)
        assert read_saved_progress(stale_cache / "progress.bin") == legacy, "replacement overwrote legacy progress"
        direct_sd = root / "legacy-direct" / "sd"
        shutil.copytree(sd, direct_sd)
        (direct_sd / ".crosspoint/settings.json").write_text(json.dumps({"fontSize": 18, "screenMargin": 40}))
        smoke.run_scenario(root, "legacy-direct", enter + ["1000:QUIT"], [], [], fixture)
        direct_cache, = (direct_sd / ".crosspoint").glob("epub_*")
        direct_progress = read_saved_progress(direct_cache / "progress.bin")
        assert len(direct_progress) == 27, "legacy image did not survive a closed-book layout change"
        direct_backups = list(direct_cache.glob("progress.legacy.*"))
        assert len(direct_backups) == 1 and direct_backups[0].read_bytes() == legacy, "legacy record not backed up"
        smoke.run_scenario(root, name, enter + ["1000:QUIT"], [], [], fixture)
        migrated = read_saved_progress(progress)
        assert len(migrated) == 27 and migrated[:4] == legacy[:4] and migrated[6:10] == legacy[6:10], \
            "legacy image migration changed the saved position"
        assert direct_progress[10:] == migrated[10:], "closed-book reflow selected a different image"
        backups = list(cache.glob("progress.legacy.*"))
        assert len(backups) == 1 and backups[0].read_bytes() == legacy, "legacy record not backed up"
        damaged_sd = root / "damaged-html" / "sd"
        shutil.copytree(sd, damaged_sd)
        damaged_cache, = (damaged_sd / ".crosspoint").glob("epub_*")
        html = damaged_cache / "html/0.html"
        damaged = bytearray(html.read_bytes())
        damaged[-1] ^= 1
        html.write_bytes(damaged)
        smoke.run_scenario(root, "damaged-html",
                           enter[:-1] + ["0:WAIT:SCREEN:.*Saved image unavailable", "1000:QUIT"],
                           [], [], fixture)
        assert read_saved_progress(damaged_cache / "progress.bin") == migrated, "damaged HTML overwrote image progress"
        smoke.run_scenario(root, name, enter + ["1000:QUIT"], [], [], fixture)
        assert read_saved_progress(progress)[10:] == migrated[10:], "legacy cache did not reopen the migrated image"

        repeated = root / "repeated.epub"
        make_fixture(repeated, repeated=True)
        smoke.PROGRAM = Path(legacy_program)
        smoke.run_scenario(root, "legacy-repeated", steps, [], [], repeated)
        repeated_sd = root / "legacy-repeated" / "sd"
        repeated_cache, = (repeated_sd / ".crosspoint").glob("epub_*")
        repeated_progress = repeated_cache / "progress.bin"
        repeated_original = read_saved_progress(repeated_progress)
        assert len(repeated_original) == 10
        smoke.PROGRAM = modern_program
        smoke.run_scenario(root, "legacy-repeated", enter + ["1000:QUIT"], [], [], repeated)
        assert read_saved_progress(repeated_progress) == repeated_original, "ambiguous legacy image position changed"
        smoke.run_scenario(root, "legacy-repeated", enter + ["500:DOWN", "1500:QUIT"], [], [], repeated)
        repeated_next = read_saved_progress(repeated_progress)
        assert len(repeated_next) == 10 and repeated_next[2:4] != repeated_original[2:4], \
            "turning between ambiguous images did not save the new page"
        smoke.run_scenario(root, "legacy-repeated", enter + ["1000:QUIT"], [], [], repeated)
        assert read_saved_progress(repeated_progress) == repeated_next, "ambiguous image turn did not survive reopening"
        (repeated_sd / ".crosspoint/settings.json").write_text(json.dumps({"fontSize": 18, "screenMargin": 40}))
        smoke.run_scenario(root, "legacy-repeated",
                           enter[:-1] + ["0:WAIT:SCREEN:.*Saved image unavailable", "1000:QUIT"], [], [], repeated)
        assert read_saved_progress(repeated_progress) == repeated_next, "ambiguous legacy reflow changed progress"

        # Starting from an old text page must not make a later unresolved image
        # look like a definite text position after the first format upgrade.
        smoke.PROGRAM = Path(legacy_program)
        smoke.run_scenario(root, "legacy-text-to-image", enter + ["1000:QUIT"], [], [], repeated)
        smoke.PROGRAM = modern_program
        text_image_sd = root / "legacy-text-to-image" / "sd"
        text_image_cache, = (text_image_sd / ".crosspoint").glob("epub_*")
        smoke.run_scenario(root, "legacy-text-to-image", steps, [], [], repeated)
        text_image_progress = text_image_cache / "progress.bin"
        text_image_saved = read_saved_progress(text_image_progress)
        assert len(text_image_saved) == 10, "unresolved image was marked as text"
        (text_image_sd / ".crosspoint/settings.json").write_text(json.dumps({"fontSize": 18, "screenMargin": 40}))
        smoke.run_scenario(root, "legacy-text-to-image",
                           enter[:-1] + ["0:WAIT:SCREEN:.*Saved image unavailable", "1000:QUIT"], [], [], repeated)
        assert read_saved_progress(text_image_progress) == text_image_saved, "unresolved image progress was overwritten"
    original = read_saved_progress(progress)
    assert len(original) == 27, "did not land on an image"
    settings = sd / ".crosspoint/settings.json"
    settings.write_text(json.dumps({"fontSize": 18, "screenMargin": 40}))
    smoke.run_scenario(root, name, enter + ["1000:QUIT"], [], [], fixture)
    after = read_saved_progress(progress)
    assert len(after) == 27 and original[10:] == after[10:], "image identity changed after repagination"
    assert original[2:4] != after[2:4], "fixture did not move the image to a different page"

    settings.write_text(json.dumps({"fontSize": 12, "screenMargin": 10}))
    smoke.run_scenario(root, name, enter + ["1000:QUIT"], [], [], fixture)
    assert read_saved_progress(progress)[10:] == original[10:], "image identity changed after second reflow"
    offset = int.from_bytes(original[11:15], "little")
    occurrence = int.from_bytes(original[15:19], "little")
    log = (root / name / "simulator.log").read_text()
    assert re.search(rf"Rendering image at .*img_0_x{offset}_{occurrence}\.", log), "wrong image rendered"

    shutil.rmtree(cache / "sections")
    smoke.run_scenario(root, name, enter + ["1000:QUIT"], [], [], fixture)
    assert read_saved_progress(progress)[10:] == original[10:], "missing section directory lost the image position"

    before = read_saved_progress(progress)
    settings.write_text(json.dumps({"fontSize": 12, "imageRendering": 2}))
    smoke.run_scenario(root, name, enter[:-1] + ["0:WAIT:SCREEN:.*Saved image unavailable", "1000:QUIT"], [], [], fixture)
    assert read_saved_progress(progress) == before, "hidden image overwrote saved progress"
    settings.write_text(json.dumps({"fontSize": 12, "imageRendering": 0}))
    smoke.run_scenario(root, name, enter + ["1000:QUIT"], [], [], fixture)
    assert read_saved_progress(progress)[10:] == original[10:], "image visibility did not recover the anchor"

    before = read_saved_progress(progress)
    smoke.run_scenario(root, name, enter[:-1] + ["0:WAIT:SCREEN:.*Saved image unavailable", "1000:QUIT"],
                       [r"Image progress does not match its source chapter"], [], changed)
    assert read_saved_progress(progress) == before, "changed book overwrote saved progress"

    mixed = root / "mixed.epub"
    make_mixed_fixture(fixture, mixed)
    mixed_sd = root / "mixed" / "sd"
    (mixed_sd / ".crosspoint").mkdir(parents=True)
    (mixed_sd / ".crosspoint/settings.json").write_text(json.dumps({"fontSize": 18, "screenMargin": 40}))
    smoke.run_scenario(root, "mixed", enter + ["1000:QUIT"], [], [], mixed)
    mixed_cache, = (mixed_sd / ".crosspoint").glob("epub_*")
    assert len(read_saved_progress(mixed_cache / "progress.bin")) == 11, "fixture did not start on a text page"
    replaced_mixed = root / "mixed-changed.epub"
    with zipfile.ZipFile(mixed) as source, zipfile.ZipFile(replaced_mixed, "w", zipfile.ZIP_DEFLATED) as output:
        for item in source.infolist():
            data = source.read(item.filename)
            if item.filename == "OEBPS/chapter0.xhtml":
                data = data.replace(b"<body>", b"<body><p>Changed chapter</p>")
            output.writestr(item, data)
    stale_mixed_sd = root / "mixed-replaced" / "sd"
    shutil.copytree(mixed_sd, stale_mixed_sd)
    stale_mixed_cache, = (stale_mixed_sd / ".crosspoint").glob("epub_*")
    smoke.run_scenario(root, "mixed-replaced",
                       enter + ["500:DOWN", "0:WAIT:SCREEN:.*Saved image unavailable", "1500:QUIT"],
                       [], [], replaced_mixed)
    assert len(read_saved_progress(stale_mixed_cache / "progress.bin")) == 11, "stale cached image was saved"
    smoke.run_scenario(root, "mixed", enter + ["500:DOWN", "0:WAIT:SCREEN:.*2/", "1500:QUIT"], [], [], mixed)
    mixed_progress = mixed_cache / "progress.bin"
    image_position = read_saved_progress(mixed_progress)
    assert len(image_position) == 27 and image_position[2:4] == b"\1\0", "fixture did not start on image page 2"
    (mixed_sd / ".crosspoint/settings.json").write_text(json.dumps({"fontSize": 12, "screenMargin": 5}))
    smoke.run_scenario(root, "mixed", enter + ["500:UP", "1500:QUIT"], [], [], mixed)
    after_previous = read_saved_progress(mixed_progress)
    assert len(after_previous) == 27 and after_previous[2:4] == b"\0\0" and \
        after_previous[10:] == image_position[10:], "failed previous turn lost the image anchor"
    mixed_log = (root / "mixed/simulator.log").read_text()
    assert re.search(r"SCREEN:.*Simple.*text", mixed_log) and "Rendering image at" in mixed_log, \
        "reflow did not place text before the image on the same page"
    print(f"PASS image progress across layout changes and recovery: {root}")


if __name__ == "__main__":
    main()
