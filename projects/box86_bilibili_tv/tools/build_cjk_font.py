#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Build the BOX86 14 px TF font from a Noto Sans CJK SC OTF."""

import argparse
from pathlib import Path
import struct

from fontTools.ttLib import TTFont
from PIL import Image, ImageDraw, ImageFont

SIDE = 14
BASELINE = 12
BITMAP_BYTES = (SIDE * SIDE + 7) // 8


def rasterize(font, codepoint):
    character = chr(codepoint)
    left, top, right, bottom = font.getbbox(character, anchor="ls")
    mask = Image.new("L", (max(1, right - left), max(1, bottom - top)))
    ImageDraw.Draw(mask).text((-left, -top), character, anchor="ls", font=font, fill=255)
    mask.thumbnail((SIDE, SIDE), Image.Resampling.LANCZOS)
    canvas = Image.new("L", (SIDE, SIDE))
    x = min(max(0, left), SIDE - mask.width)
    y = min(max(0, BASELINE + top), SIDE - mask.height)
    canvas.paste(mask, (x, y))

    packed = bytearray(BITMAP_BYTES)
    for i, alpha in enumerate(canvas.tobytes()):
        if alpha >= 96:
            packed[i // 8] |= 0x80 >> (i % 8)
    advance = min(SIDE, max(1, round(font.getlength(character))))
    return advance, packed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    with TTFont(args.source) as font:
        codepoints = sorted(font.getBestCmap())
    font = ImageFont.truetype(args.source, SIDE)
    index = bytearray()
    bitmaps = bytearray()
    for codepoint in codepoints:
        advance, glyph = rasterize(font, codepoint)
        index.extend(struct.pack("<I", codepoint | (advance << 24)))
        bitmaps.extend(glyph)

    with args.output.open("wb") as out:
        out.write(struct.pack("<4sI", b"BC14", len(codepoints)))
        out.write(index)
        out.write(bitmaps)
    print(f"{len(codepoints)} glyphs, {args.output.stat().st_size} bytes")


if __name__ == "__main__":
    main()
