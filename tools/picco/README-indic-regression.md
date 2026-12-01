# Synthetic Indic and resume regression

`test_indic_resume.py` generates its own EPUBs and font, then runs the existing
Picco simulator against isolated SD cards. It exercises Bengali shaping,
Hebrew mixed with Bengali, literal supplementary private-use characters and
reopening a saved page. It does not use or copy private books. It never builds
firmware or flashes a device.

The generated font copies the OpenType layout tables from
`test/complex_shaper/data/NotoSansBengali-Regular.layout`, whose license is in
the adjoining `OFL.txt`. All outlines are artificial rectangles; the Hebrew
mappings are synthetic. This checks rendering identity and persistence, not
linguistic shaping quality or the appearance of a real font. The word `কি`
shapes to glyph ID 57; literal U+F0039 collides with that shaped glyph's token.
Three literal characters have distinct outlines which also occur at X, Y and Z.
The script compares screenshots against a control EPUB using those characters,
checks that the shaped glyph was stored, and compares saved position and screen
before and after reopening. It repeats the checks with a TTF and a v5 cpfont.

The full scenario requires the complete Indic reader and v5 cpfont integration;
the standalone generator is useful while that port is in progress.

Python needs `fonttools`, `freetype-py` (for the existing cpfont converter) and
`Pillow` (for screenshot comparisons). No additional font downloads are needed.
From the integration checkout, after integrating this candidate and preparing
its Picco simulator and Python environment:

```sh
.venv/bin/python tools/picco/test_indic_resume.py --generate-only
.venv/bin/python tools/picco/test_indic_resume.py --artifacts .cache/picco-tests
```

To use a different integrated checkout or an already built simulator, pass
`--firmware-root PATH` or `--simulator PATH`; `--font-mode vector` skips the
cpfont converter. The full scenario depends on the integration checkout's
`smoke.py` and `progress_fixture.py`. Its section inspection assumes shaped
UTF-8 display bytes are stored in `sections/*.bin`; adapt that check to the
final section v80 encoding if necessary. Running this test does not verify
physical display, timing, memory or storage behavior on the Picco.
