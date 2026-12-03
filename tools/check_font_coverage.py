#!/usr/bin/env python3
"""Check that every fixed Chinese string in the IC-7100 console has a glyph.

The console selects LVGL's built-in Source Han Sans SC 16 CJK subset. That
subset is intentionally small, so "the config is enabled" is not enough: this
script decodes the application's string literals to Unicode code points and
checks them against the font's cmap when the LVGL source is available.

Usage:
    python3 tools/check_font_coverage.py
    python3 tools/check_font_coverage.py --list-only

Exit status is non-zero when a required code point is missing (or when the
font source exists but cannot be parsed), so this can join the host-test gate.
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
# Only strings drawn by LVGL need device glyphs. The SoftAP form in
# app_provision.c is rendered by the phone/PC browser with its own fonts, so
# its Chinese text must not inflate (or fail) the device font coverage gate.
SOURCES = (
    ROOT / "main" / "app_ui.c",
    ROOT / "main" / "app_state.h",
    # Network status/toast strings are also rendered by LVGL labels.
    ROOT / "main" / "icom_net.c",
    ROOT / "main" / "main.c",
    # 收音机台名/分组由 LVGL 标签直接显示，必须纳入字库覆盖检查。
    ROOT / "components" / "radio_decoder" / "stations_table.h",
)
# 兜底：编译进固件的其余源文件里也可能出现运行时显示的中文（toast、
# 状态文本等）。扫描全部参与构建的 .c/.h，避免再出现"某处中文没进字库"
# 导致 LVGL 渲染成方框"口"。app_provision.c 的网页文案由浏览器字体渲染，
# 纳入也只会多几个字形，不会出错，故不做例外。
EXTRA_GLOBS = (
    (ROOT / "main", "*.c"),
    (ROOT / "main", "*.h"),
    (ROOT / "components" / "radio_decoder", "*.h"),
)
FONT_CANDIDATES = (
    # The app ships a generated subset because the LVGL built-in CJK subset
    # lacks many characters this UI uses (verified by this script).
    ROOT / "main" / "app_font_cjk_16.c",
    ROOT / "managed_components" / "lvgl__lvgl" / "src" / "font"
    / "lv_font_source_han_sans_sc_16_cjk.c",
    ROOT / "managed_components" / "lvgl__lvgl" / "src" / "fonts"
    / "lv_font_source_han_sans_sc_16_cjk.c",
)
# 凡是画到屏幕上的字符串，任何非 ASCII 字符都必须有字形。过去只枚举 CJK 区
# 和 ●/·/±，U+2212（−）与 U+2026（…）就漏了过去，界面直接渲染成"口"。
def needs_glyph(ch: str) -> bool:
    return ord(ch) >= 0x80


# ASCII strings and format specifiers are not part of the glyph coverage check.
STRING_RE = re.compile(r'"((?:[^"\\]|\\.)*)"')


def strip_comments(text: str) -> str:
    """去掉注释：中文注释不需要进字库，否则会把无关汉字也算成缺字。"""
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def decode_c_literal(raw: str) -> str:
    """Decode the escapes the app actually uses, then return the literal text."""
    out: list[str] = []
    i = 0
    simple = {
        "n": "\n", "r": "\r", "t": "\t", "0": "\0",
        '"': '"', "\\": "\\",
    }
    while i < len(raw):
        ch = raw[i]
        if ch != "\\" or i + 1 >= len(raw):
            out.append(ch)
            i += 1
            continue
        nxt = raw[i + 1]
        if nxt == "u" and i + 5 < len(raw):
            hexpart = raw[i + 2:i + 6]
            try:
                out.append(chr(int(hexpart, 16)))
                i += 6
                continue
            except ValueError:
                pass
        if nxt in simple:
            out.append(simple[nxt])
            i += 2
            continue
        if nxt.isdigit():
            j = i + 1
            while j < len(raw) and j < i + 4 and raw[j].isdigit():
                j += 1
            try:
                out.append(chr(int(raw[i + 1:j], 8)))
                i = j
                continue
            except ValueError:
                pass
        out.append(nxt)
        i += 2
    return "".join(out)


def collect_codepoints() -> tuple[dict[int, str], list[str]]:
    """Return {codepoint: sample literal} and the source paths scanned."""
    found: dict[int, str] = {}
    scanned: list[str] = []
    paths = {p for p in SOURCES if p.is_file()}
    for directory, pattern in EXTRA_GLOBS:
        if directory.is_dir():
            paths.update(p for p in directory.glob(pattern) if p.is_file())
    for path in sorted(paths):
        scanned.append(str(path.relative_to(ROOT)))
        text = strip_comments(path.read_text(encoding="utf-8", errors="replace"))
        for match in STRING_RE.finditer(text):
            decoded = decode_c_literal(match.group(1))
            for ch in decoded:
                if needs_glyph(ch):
                    found.setdefault(ord(ch), decoded)
    return found, scanned


def find_font() -> Path | None:
    for candidate in FONT_CANDIDATES:
        if candidate.is_file():
            return candidate
    return None


def parse_cmap(font_path: Path) -> set[int] | None:
    """Extract Unicode code points from an LVGL 9 fmt_txt font source.

    The generated source has a `cmaps[]` table whose entries are either:
      * FORMAT0_TINY/FULL: a contiguous range [range_start, +range_length)
      * SPARSE_TINY: `range_start + unicode_list[i]` for each list entry
    The built-in Source Han Sans SC subset mixes both, so both are handled.
    """
    text = font_path.read_text(encoding="utf-8", errors="replace")

    # Collect every uint16_t lookup array by name (unicode_list_N).
    arrays: dict[str, list[int]] = {}
    for match in re.finditer(
        r"static\s+const\s+uint16_t\s+(\w+)\s*\[\s*\]\s*=\s*\{(.*?)\}\s*;",
        text, re.DOTALL,
    ):
        arrays[match.group(1)] = [
            int(v, 0) for v in re.findall(r"0[xX][0-9a-fA-F]+|\d+", match.group(2))
        ]

    block = re.search(
        r"static\s+const\s+lv_font_fmt_txt_cmap_t\s+\w+\s*\[\s*\]\s*=\s*\{(.*?)\n\};",
        text, re.DOTALL,
    )
    if block is None:
        return None

    codepoints: set[int] = set()
    entries = list(re.finditer(r"\{([^{}]*)\}", block.group(1)))
    for entry in entries:
        body = entry.group(1)
        m_start = re.search(r"\.range_start\s*=\s*(\d+)", body)
        m_len = re.search(r"\.range_length\s*=\s*(\d+)", body)
        m_type = re.search(r"\.type\s*=\s*(LV_FONT_FMT_TXT_CMAP_\w+)", body)
        if not (m_start and m_len and m_type):
            continue
        start = int(m_start.group(1))
        length = int(m_len.group(1))
        cmap_type = m_type.group(1)
        if "SPARSE" in cmap_type:
            m_list = re.search(r"\.unicode_list\s*=\s*(\w+)", body)
            if m_list and m_list.group(1) != "NULL":
                for offset in arrays.get(m_list.group(1), []):
                    codepoints.add(start + offset)
        else:
            codepoints.update(range(start, start + length))

    if not codepoints:
        return None
    return codepoints


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--list-only", action="store_true",
                        help="print the required character inventory and exit")
    args = parser.parse_args()

    required, scanned = collect_codepoints()
    print(f"Fixed CJK strings scanned in: {', '.join(scanned)}")
    print(f"Distinct CJK code points required: {len(required)}")
    ordered = sorted(required)
    print("Required: " + " ".join(f"U+{cp:04X}" for cp in ordered))
    chars = "".join(chr(cp) for cp in ordered)
    print(f"Characters: {chars}")
    if args.list_only:
        return 0

    font_path = find_font()
    if font_path is None:
        print("NOTE: LVGL font source not found; coverage cannot be proven yet.")
        print("      Build the firmware once so managed_components is populated,")
        print("      then rerun this check.")
        return 0

    cmap = parse_cmap(font_path)
    if cmap is None:
        print(f"ERROR: could not parse cmap from {font_path}", file=sys.stderr)
        return 1

    missing = sorted(cp for cp in required if cp not in cmap)
    if missing:
        for cp in missing:
            print(f"MISSING U+{cp:04X} '{chr(cp)}' in {required[cp]!r}")
        print(f"Font coverage: FAIL ({len(missing)} missing of {len(required)})",
              file=sys.stderr)
        return 1
    print(f"Font coverage: PASS ({len(required)} code points in {font_path.name})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
