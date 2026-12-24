#!/usr/bin/env python3
# Makes assets/console8x16.psf, and the code page 437 fonts, from the fonts of Linux and kbd
# Copyright (C) 2026 René Rebe <rene@exactco.de>
# SPDX-License-Identifier: GPL-2.0-only
"""make-fonts.py <linux source> <kbd consolefonts directory>

console8x16.psf (PSF2) takes each character from the first font that has it: Linux font_8x16 (GPL-2.0), eurlatgr
(GPL, kbd), and LatGrkCyr-8x16 (public domain, kbd). Its table also has base characters with combining marks, as HFS+
stores names. The fonts of code page 437 get their upper half from Linux."""
import gzip
import re
import struct
import sys
import unicodedata
from pathlib import Path

LOW = "\0☺☻♥♦♣♠•◘○◙♂♀♪♫☼►◄↕‼¶§▬↨↑↓→←∟↔▲▼"
CP437 = LOW + bytes(range(32, 127)).decode() + "⌂" + bytes(range(128, 256)).decode("cp437")


def linux_font(tree, name):
    text = (tree / f"lib/fonts/font_{name}.c").read_text()
    text = re.sub(r"/\*.*?\*/", "", text[text.index("fontdata_"):], flags=re.S)
    return bytes(int(b, 16) for b in re.findall(r"\b0x([0-9a-fA-F]{2})\b", text))


def psf(path):
    """The glyphs of an 8x16 PSF1 font by character."""
    data = gzip.decompress(path.read_bytes())
    assert data[:2] == b"\x36\x04" and data[2] & 2 and data[3] == 16, path
    count = 512 if data[2] & 1 else 256
    units = struct.iter_unpack("<H", data[4 + count * 16:])
    glyphs, n, sequence = {}, 0, False
    for unit, in units:
        if unit == 0xFFFF:
            n, sequence = n + 1, False
        elif unit == 0xFFFE:
            sequence = True
        elif not sequence:
            glyphs.setdefault(chr(unit), data[4 + n * 16:20 + n * 16])
    return glyphs


def main(tree, fonts):
    assets = Path(__file__).resolve().parent.parent / "assets"
    for name, height in ("8x16", 16), ("8x8", 8):
        path, half = assets / f"font{name}.psf", 128 * height
        upper = linux_font(tree, name)[half:half * 2]
        assert len(upper) == half
        path.write_bytes(path.read_bytes()[:4 + half] + upper)

    vga = linux_font(tree, "8x16")
    chars = {c: vga[i * 16:i * 16 + 16] for i, c in enumerate(CP437) if i}
    for font in "eurlatgr", "LatGrkCyr-8x16":
        for c, glyph in psf(fonts / f"{font}.psfu.gz").items():
            if unicodedata.category(c) not in ("Cc", "Co", "Cn"):
                chars.setdefault(c, glyph)
    names = {}
    for c in sorted(chars):
        names.setdefault(chars[c], []).append(c)
    pairs = {}
    for c in chars:
        parts = unicodedata.normalize("NFD", c)
        if len(parts) == 2 and unicodedata.combining(parts[1]):
            pairs.setdefault(chars[c], []).append(parts)
    table = b"".join("".join(cs).encode() + b"".join(b"\xfe" + p.encode() for p in pairs.get(g, [])) + b"\xff" for g, cs in names.items())
    header = struct.pack("<4s7I", b"\x72\xb5\x4a\x86", 0, 32, 1, len(names), 16, 16, 8)
    (assets / "console8x16.psf").write_bytes(header + b"".join(names) + table)
    print(f"{len(chars)} characters, {sum(map(len, pairs.values()))} with marks, {len(names)} glyphs")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(Path(sys.argv[1]), Path(sys.argv[2]))
