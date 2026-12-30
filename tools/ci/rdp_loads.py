#!/usr/bin/env python3
"""Loads into TMEM by every renderer: blocks past its end, whose lines are turned
at places that are no whole line, or go on by the tile's own line; and loads of an
image whose texels are of another size than the tile's.

Before each, TMEM is filled with something else. A cell is what is there after it,
as 16 or 32 bits. angrylion is the reference, as in rdp_wraps.py, whose arguments
these are too.

Not held to it: ParaLLEl for texels of two sizes, which it has its own idea of; and
Rice where 64 bits are put into two of TMEM's, as it keeps where each of those are
from, and that is one place.
"""
import os, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rdp_wraps  # noqa: E402
from rdp_combiners import encode  # noqa: E402
from rdp_formats import SYNC, TEXELS  # noqa: E402
from rdp_frames import IMAGE  # noqa: E402

BLOCK, TILE = 0x33000000, 0x34000000


def load(what, name, image, size, tmem, words, line=0, dxt=0, s=0, t=0, fmt=0, seen=None, rows=1, start=0):
    """@words texels from @s, @t of an image of @image bits (its code) through a
    tile of @size; @seen the place in TMEM drawn, in lines of 128 bits"""
    return fmt if fmt < 5 else 0, what, name, image, size, tmem, words, line, dxt, s, t, tmem if seen is None else seen, rows, start


CELLS = [
    load(BLOCK, "to the end", 2, 2, 504, 32),
    load(BLOCK, "past the end", 2, 2, 504, 64),
    load(BLOCK, "past the end, at the start", 2, 2, 504, 64, seen=0),
    load(BLOCK, "turned, past the end", 2, 2, 504, 64, dxt=1024),
    load(BLOCK, "turned, past the end, at the start", 2, 2, 504, 64, dxt=1024, seen=0),
    load(BLOCK, "turned, lines of 3", 2, 2, 32, 64, dxt=683),
    load(BLOCK, "turned, 3 and a half lines", 2, 2, 32, 28, dxt=1024),
    load(BLOCK, "turned, lines of 5, 2 and a bit", 2, 2, 32, 48, dxt=410),
    load(BLOCK, "turned, each 64 bits", 2, 2, 32, 64, dxt=2048),
    load(BLOCK, "turned, a line ahead", 2, 2, 32, 32, dxt=1024, line=2),
    load(BLOCK, "from a texel on", 2, 2, 32, 64, s=4),
    load(BLOCK, "from an odd texel on", 2, 2, 32, 64, s=3),
    load(BLOCK, "from a line on", 2, 2, 32, 64, t=1),
    load(BLOCK, "from a line on, turned", 2, 2, 32, 64, t=1, dxt=1024),
    load(BLOCK, "8 bits", 1, 1, 32, 128, dxt=1024, fmt=4),
    load(BLOCK, "8 bits, not a whole 64", 1, 1, 32, 100, dxt=1024, fmt=4),
    load(BLOCK, "32 bits", 3, 3, 32, 64),
    load(BLOCK, "32 bits, turned", 3, 3, 32, 64, dxt=512),
    load(BLOCK, "32 bits, past the end", 3, 3, 252, 64),
    load(BLOCK, "32 bits, past the end, at the start", 3, 3, 252, 64, seen=0),
    load(TILE, "to the end", 2, 2, 504, 8, line=2, rows=4),
    load(BLOCK, "all of it", 2, 2, 0, 2048, seen=480),
    load(BLOCK, "all of it, from the middle", 2, 2, 256, 2048, seen=100),
]
for what in (BLOCK, TILE):
    for image, size in ((1, 2), (2, 1), (2, 0), (1, 0), (3, 2), (3, 1), (2, 3), (1, 3)):
        CELLS.append(load(what, "%d bits by a tile of %d" % (4 << image, 4 << size), image, size, 32, 64 if what == BLOCK else 8,
                          line=2 if what == TILE else 0, dxt=1024 if what == BLOCK else 0, rows=4))


def leaves_out(gfx, cell):
    image, size = cell[3], cell[4]
    return image != size and (gfx == "parallel" or gfx == "rice" and (16 >> image) * (4 << size) // 16 < 2)


def name(cell):
    return ("block" if cell[1] == BLOCK else "tile") + " " + cell[2]


def scene():
    out = [0x2d000000, 0x005003c0, 0x2f300000, 0, 0x3f10013f, IMAGE, 0x37000000, 0x00010001, 0x364fc3bc, 0] + SYNC
    out += encode([[15, 15, 31, 1], [7, 7, 7, 1]] * 2)
    texels = TEXELS & 0x1fffffff
    for k, (fmt, what, _, image, size, tmem, words, line, dxt, s, t, seen, rows, _) in enumerate(CELLS):
        x, y = k % rdp_wraps.ACROSS * 32 + 12, k // rdp_wraps.ACROSS * rdp_wraps.DOWN + 2
        drawn = 3 if size == 3 else 2
        # (as 32 bits where it is to be seen so: some have TMEM otherwise for them)
        out += SYNC + [0x3d000000 | drawn << 19, texels, 0x35000000 | drawn << 19, 7 << 24] + SYNC
        out += [0x33000000, 7 << 24 | (1023 if drawn == 3 else 2047) << 12]
        out += SYNC + [0x3d000000 | image << 19 | 31, texels + 0x400, 0x35000000 | fmt << 21 | size << 19 | line << 9 | tmem, 7 << 24] + SYNC
        if what == BLOCK:
            out += [BLOCK | s << 12 | t, 7 << 24 | s + words - 1 << 12 | dxt]
        else:
            out += [TILE | s * 4 << 12 | t * 4, 7 << 24 | (s + words - 1) * 4 << 12 | (t + rows - 1) * 4]
        out += SYNC + [0x2f000000 | 6 << 9, 0, 0x35000000 | drawn << 19 | 2 << 9 | seen, 3 << 14 | 3 << 4, 0x32000000, 7 * 4 << 12 | 7 * 4]
        size_px = 4 * rdp_wraps.TEXEL
        out += [0x24000000 | (x + size_px) * 4 << 12 | (y + size_px) * 4, x * 4 << 12 | y * 4, 0, 256 << 16 | 256]
    return out + SYNC + [0x29000000, 0]


if __name__ == "__main__":
    sys.exit(rdp_wraps.main(CELLS, scene, name, leaves_out))
