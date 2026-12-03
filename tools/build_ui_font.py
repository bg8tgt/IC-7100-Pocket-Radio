#!/usr/bin/env python3
"""Generate a reproducible LVGL 9 font subset for the IC-7100 console.

The LVGL built-in Source Han Sans SC 16 CJK subset is missing 49 of the 129
characters this UI uses (including 设/频/调/发/连). This script builds a tiny
font containing exactly the fixed strings in the app, plus printable ASCII.

Requires `lv_font_conv` (npm i -g lv_font_conv) and a licensed CJK TTF/OTF.

Usage:
    python3 tools/build_ui_font.py --font /path/to/font.ttf
"""
from __future__ import annotations

import argparse
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
from check_font_coverage import collect_codepoints  # noqa: E402

OUTPUT = ROOT / "main" / "app_font_cjk_16.c"
FONT_NAME = "app_font_cjk_16"


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--font", required=True, help="Path to a licensed CJK TTF/OTF")
    parser.add_argument("--size", type=int, default=16)
    parser.add_argument("--bpp", type=int, default=4, choices=(1, 2, 3, 4, 8))
    parser.add_argument("--no-compress", action="store_true")
    args = parser.parse_args()

    font_path = Path(args.font)
    if not font_path.is_file():
        print(f"ERROR: font not found: {font_path}", file=sys.stderr)
        return 1

    required, sources = collect_codepoints()
    codepoints = sorted(set(required) | set(range(0x20, 0x7F)))
    print(f"Characters: {len(codepoints)} (from {', '.join(sources)})")

    converter = shutil.which("lv_font_conv")
    if converter is None:
        # npm global shim may not be on PATH when launched from Python.
        try:
            root = subprocess.check_output(
                ["npm", "root", "-g"], text=True, shell=True
            ).strip()
            candidate = Path(root) / "lv_font_conv" / "lv_font_conv.js"
            if candidate.is_file():
                converter = str(candidate)
        except subprocess.CalledProcessError:
            pass
    if converter is None:
        print("ERROR: lv_font_conv not found. Run: npm install -g lv_font_conv",
              file=sys.stderr)
        return 1

    cmd = [
        converter,
        "--font", str(font_path),
        "--size", str(args.size),
        "--bpp", str(args.bpp),
        "--format", "lvgl",
        "--lv-font-name", FONT_NAME,
        "--lv-include", "lvgl.h",
        "--no-kerning",
    ]
    if args.no_compress:
        cmd.append("--no-compress")
    # Pass each code point as its own range so the generated cmap is compact.
    for cp in codepoints:
        cmd += ["--range", f"0x{cp:X}"]
    cmd += ["-o", str(OUTPUT)]

    result = subprocess.run(cmd, capture_output=True, text=True)
    if result.returncode != 0:
        print(result.stdout)
        print(result.stderr, file=sys.stderr)
        return result.returncode
    print(f"Generated {OUTPUT} ({OUTPUT.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
