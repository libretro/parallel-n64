#!/usr/bin/env python3
"""Palettes loaded into TMEM by every renderer: some entries of one, across several,
past TMEM's end, into the lower half, two from one image, from further on in it; and
other loads over them, by which they are changed as well.

Before each, all 256 entries are loaded, and a texture of colors by them, which is
drawn: what is kept of it must not be drawn again. A cell is that texture after the load, with the entries that it changed and those that it did
not; or what is in TMEM where the load was, as 16 bits. angrylion is the reference,
as in rdp_wraps.py, whose arguments these are too.
"""
import os, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rdp_wraps  # noqa: E402
from rdp_combiners import encode  # noqa: E402
from rdp_formats import SYNC, TEXELS  # noqa: E402
from rdp_frames import IMAGE  # noqa: E402

# in the data there is at TEXELS: a texture of 8 bits; one palette; what the loads are from
FIRST, SECOND = 0x800, 0xa00
CI4, CI8, TMEM, ALL = range(4)
BLOCK, TILE = 0x33000000, 0x34000000


def tlut(name, tmem, count, s=0, t=0, seen=CI8, palette=0, size=0, kind=0, times=1, byte=0, image=2, by=None):
    return kind, name, tmem, count, s, t, seen, palette, size, times, byte, image, by


def other(name, by, tmem, count, size=2, fmt=0, line=0, dxt=0, rows=1, **more):
    """@count texels by a block or a tile"""
    return tlut(name + (" over it" if more.get("seen") != CI4 else " over one of 16"), tmem, count, size=size, image=size, by=(by, fmt, line, dxt, rows), **more)


CELLS = [
    tlut("all", 256, 256),
    tlut("the fourth", 304, 16),
    tlut("the fourth, seen", 304, 16, seen=CI4, palette=3),
    tlut("5 entries", 256, 5, seen=CI4),
    tlut("5 entries further on", 263, 5, seen=CI4),
    tlut("20 entries", 280, 20),
    tlut("20 entries, their last seen", 280, 20, seen=CI4, palette=2),
    tlut("100 entries", 263, 100),
    tlut("16 entries across two", 264, 16, seen=CI4, palette=1),
    tlut("one entry", 256 + 9, 1, seen=CI4),
    tlut("the last entry", 511, 1),
    tlut("to the end", 496, 16),
    tlut("past the end", 496, 48),
    tlut("past the end, its first", 496, 48, seen=CI4),
    tlut("into the lower half", 0, 8),
    tlut("into the lower half, as 16 bits", 64, 32, seen=TMEM),
    tlut("into the lower half, of more than TMEM", 0, 32, seen=ALL),
    tlut("into the lower half and on", 250, 40, seen=CI4, palette=1),
    tlut("into the upper half, as 16 bits", 256, 32, seen=TMEM),
    tlut("from an entry on", 256, 64, s=16),
    tlut("from a line on", 256, 64, t=1),
    tlut("from a line and an entry on", 256, 60, s=3, t=2),
    tlut("two from an image", 256, 16, seen=CI4, times=2, palette=1),
    tlut("from no whole word", 256, 256, byte=2),
    tlut("from no whole word, 5 entries", 256, 5, byte=2, seen=CI4),
    tlut("by IA", 256, 64, kind=1),
    tlut("by IA, 5 entries", 304, 5, kind=1, seen=CI4, palette=3),
    tlut("by a tile of 8 bits", 256, 16, size=1),
    tlut("by a tile of 16 bits", 256, 16, size=2),
    tlut("from 8 bits by a tile of 4", 256, 128, image=1, size=0),
    tlut("from 8 bits by a tile of 8", 256, 128, image=1, size=1),
    tlut("from 8 bits by a tile of 16", 256, 128, image=1, size=2),
    tlut("from 32 bits by a tile of 4", 256, 128, image=3, size=0),
    tlut("from 32 bits by a tile of 8", 256, 128, image=3, size=1),
    tlut("from 32 bits by a tile of 16", 256, 128, image=3, size=2),
    other("a block", BLOCK, 256, 1024),
    other("a block", BLOCK, 256, 1024, seen=CI4, palette=5),
    other("a small block", BLOCK, 272, 16, seen=CI4, palette=1),
    other("a block past the end", BLOCK, 500, 128, seen=CI4, palette=15),
    other("a turned block", BLOCK, 256, 1024, dxt=1024),
    other("a block of all of TMEM", BLOCK, 0, 2048, seen=CI4, palette=2),
    other("a block of 8 bits", BLOCK, 256, 2040, size=1, fmt=4),
    other("a block of 32 bits", BLOCK, 128, 256, size=3),
    other("a block of 32 bits", BLOCK, 128, 256, size=3, seen=CI4, palette=9),
    other("a block of 32 bits, as 16 bits,", BLOCK, 0, 256, size=3, seen=TMEM),
    other("a block of YUV", BLOCK, 128, 512, fmt=1),
    other("a tile", TILE, 256, 32, line=8, rows=32),
    other("a tile", TILE, 288, 8, line=2, rows=8, seen=CI4, palette=2),
    other("a tile of 32 bits", TILE, 144, 8, line=2, rows=8, size=3, seen=CI4, palette=1),
    other("a tile of YUV", TILE, 144, 16, line=2, rows=8, fmt=1, seen=CI4, palette=1),
    tlut("from 8 bits, from a line on", 256, 128, image=1, s=8, t=1),
]


def name(cell):
    return "palette " + cell[1]


def scene():
    out = [0x2d000000, 0x005003c0, 0x2f300000, 0, 0x3f10013f, IMAGE, 0x37000000, 0x00010001, 0x364fc3bc, 0] + SYNC
    out += encode([[15, 15, 31, 1], [7, 7, 7, 1]] * 2)
    texels = TEXELS & 0x1fffffff
    for k, (kind, _, tmem, count, s, t, seen, palette, size, times, byte, image, by) in enumerate(CELLS):
        x, y = k % rdp_wraps.ACROSS * 32 + 12, k // rdp_wraps.ACROSS * rdp_wraps.DOWN + 2
        out += SYNC + [0x3d100000, texels, 0x35100000, 7 << 24] + SYNC + [0x33000000, 7 << 24 | 1023 << 12]
        out += SYNC + [0x3d100000, texels + FIRST, 0x35000100, 7 << 24] + SYNC + [0x30000000, 7 << 24 | 255 * 4 << 12]
        size_px = 4 * rdp_wraps.TEXEL
        draw = [0x2f000000 | 6 << 9 | 2 + kind << 14, 0, 0x35400000 | (seen == CI8) << 19 | 1 << 9, palette << 20 | 3 << 14 | 3 << 4]
        if seen == TMEM:
            draw = [0x2f000000 | 6 << 9, 0, 0x35100000 | 2 << 9 | tmem, 3 << 14 | 3 << 4]
        if seen == ALL: # its lines go round TMEM twice
            draw = [0x2f000000 | 6 << 9, 0, 0x35100000 | 4 << 9 | tmem, 8 << 14 | 4 << 4]
        draw += [0x32000000, 15 * 4 << 12 | 255 * 4 if seen == ALL else 7 * 4 << 12 | 7 * 4]
        draw += [0x24000000 | (x + size_px) * 4 << 12 | (y + size_px) * 4, x * 4 << 12 | y * 4, 0, 256 << 16 | 256]
        out += SYNC + draw + SYNC + [0x3d000000 | image << 19 | 63, texels + SECOND + byte]
        if by:
            how, fmt, line, dxt, rows = by
            out += SYNC + [0x35000000 | fmt << 21 | size << 19 | line << 9 | tmem, 7 << 24] + SYNC
            out += [how, 7 << 24 | count - 1 << 12 | dxt] if how == BLOCK else [how, 7 << 24 | (count - 1) * 4 << 12 | (rows - 1) * 4]
        for n in range(0 if by else times):
            out += SYNC + [0x35000000 | size << 19 | tmem + 16 * n, 7 << 24] + SYNC
            out += [0x30000000 | (s + 16 * n) * 4 << 12 | t * 4, 7 << 24 | (s + 16 * n + count - 1) * 4 << 12 | t * 4]
        out += SYNC + draw
    return out + SYNC + [0x29000000, 0]


def leaves_out(gfx, cell):
    """Rice knows where in RDRAM each 64 bits of TMEM are from, but not of 32-bit
    texels, a half of which is elsewhere, for a tile of another size"""
    return gfx == "rice" and "as 16 bits, over" in cell[1]


if __name__ == "__main__":
    # each texel's first pixel: by the others the RDP mixes the 16 bits of a color's 64,
    # which are the same only where a LoadTLUT put them
    sys.exit(rdp_wraps.main(CELLS, scene, name, leaves_out, (0, 1)))
