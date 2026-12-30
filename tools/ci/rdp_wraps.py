#!/usr/bin/env python3
"""Textures that repeat, turn round and go round TMEM, by every renderer.

TMEM is filled once, and again for the texels of 32 bits. Each cell is a tile of it: narrow and flat ones repeated or
turned round, in every size of texel; ones past TMEM's end, which go on from its
start (each half on its own for 32 bits); masks of more bits than the RDP's ten;
and the formats after intensity, which are intensity too. The last cells go from
a tile's load into a block's, whose lines are turned as they are loaded, and
round TMEM's lower half through a palette; and of tiles loaded narrower than their
line, which leave what is beside them, and wider, which go on into the next.

angrylion is the reference: each texel, four pixels across and down, is held to
the pixel in its middle.

  rdp_wraps.py --core parallel_n64_libretro.so --host ./lrhost [--gl ./lrhost_gl] [--vk ./lrhost_vk] [--only glide64] [--show]
"""
import argparse, os, random, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cpu_fpu import image  # noqa: E402
from rdp_combiners import encode, run, scene_of  # noqa: E402
from rdp_formats import NEAR, SYNC, TEXELS  # noqa: E402
from rdp_frames import IMAGE  # noqa: E402

TEXEL = 7           # across and down of a cell, each of four pixels
ACROSS, DOWN = 9, 29
FORMATS = ("RGBA", "YUV", "CI", "IA", "I", "format 5 of ", "format 6 of ", "format 7 of ")


def tile(fmt, size, w, h, masks=0, maskt=0, mirror=0, tmem=0, line=None):
    bits = 4 << min(size, 2)
    return fmt, size, w, h, masks, maskt, mirror, tmem, line if line is not None else (w * bits + 63) // 64


CELLS = [tile(fmt, size, 32, 1 << rows, 5, rows, mirror) for fmt, size in ((0, 3), (0, 2), (4, 1), (4, 0)) for rows in (0, 1) for mirror in (0, 1)]
CELLS += [tile(fmt, size, 1 << cols, 32, cols, 5, mirror) for fmt, size in ((0, 3), (0, 2), (4, 1), (4, 0)) for cols in (0, 1, 2) for mirror in (0, 1)]
CELLS += [tile(fmt, size, 16, 16, 4, 4, 0, at) for fmt, size, at in ((0, 3, 250), (0, 2, 500), (3, 2, 509), (4, 1, 505), (3, 1, 511), (4, 0, 507), (3, 0, 510))]
CELLS += [tile(fmt, size, 16, 16, 4, 4) for fmt in (5, 6, 7) for size in (0, 1, 2)]
CELLS += [tile(0, 2, 16, 16, 12, 4), tile(4, 1, 16, 16, 4, 11), tile(4, 0, 16, 16, 15, 15)]
CELLS.sort(key=lambda cell: cell[1] == 3)
LOADED = len(CELLS)
CELLS += [tile(0, 2, 16, 16, 4, 4, 0, 500), tile(4, 1, 16, 16, 4, 4, 0, 500, 4), tile(2, 1, 16, 16, 4, 4, 0, 249), tile(2, 0, 16, 16, 4, 4, 0, 252, 3)]
# by the width loaded, of the 8 texels of a line (4 for 32 bits)
WIDTHS = len(CELLS)
CELLS += [tile(0, 2, 8, 8, 3, 3, 0, 32), tile(0, 2, 8, 8, 3, 3, 0, 64), tile(4, 1, 16, 8, 4, 3, 0, 96), tile(4, 1, 16, 8, 4, 3, 0, 128),
          tile(0, 3, 8, 8, 3, 3, 0, 32), tile(0, 3, 8, 8, 3, 3, 0, 64),
          tile(0, 2, 8, 8, 3, 3, 0, 160)]


def name(cell):
    fmt, size, w, h, masks, maskt, mirror, tmem, _ = cell
    return "%s%d %dx%d%s%s%s" % (FORMATS[fmt], 4 << size, w, h, " turned" if mirror else "", " from %d" % tmem if tmem else "",
                                 " masks %d, %d" % (masks, maskt) if max(masks, maskt) > 10 else "") + ({0: " loaded narrower", 1: " loaded wider"}[(CELLS.index(cell) - WIDTHS) % 2] if cell in CELLS[WIDTHS:] else "")


def scene():
    out = [0x2d000000, 0x005003c0, 0x2f300000, 0, 0x3f10013f, IMAGE, 0x37000000, 0x00010001, 0x364fc3bc, 0] + SYNC
    out += encode([[15, 15, 31, 1], [7, 7, 7, 1]] * 2)
    loaded = None
    for k, (fmt, size, w, h, masks, maskt, mirror, tmem, line) in enumerate(CELLS):
        x, y = k % ACROSS * 32 + 12, k // ACROSS * DOWN + 2
        if k == LOADED:
            # half of TMEM by lines of 32 bytes, and three such lines at its end
            out += SYNC + [0x3d100000, (TEXELS & 0x1fffffff) + 0x200, 0x35100000, 7 << 24] + SYNC + [0x33000000, 7 << 24 | 1023 << 12 | 512]
            out += SYNC + [0x3d100000 | 39, TEXELS & 0x1fffffff, 0x35100000 | 4 << 9 | 500, 7 << 24] + SYNC
            out += [0x34000000 | 8 << 12 | 4, 7 << 24 | 17 * 4 << 12 | 3 * 4] + SYNC
        elif k == LOADED + 2:
            out += SYNC + [0x3d100000, (TEXELS & 0x1fffffff) + 0x700, 0x35000100, 7 << 24] + SYNC + [0x30000000, 7 << 24 | 255 * 4 << 12] + SYNC
        elif k >= WIDTHS:
            unit = 8 if size == 1 else 4 if size == 2 else 2 # texels to 64 bits
            wide, alone = (k - WIDTHS) % 2, k == len(CELLS) - 1 # one row, of a tile whose lines are of nothing
            out += SYNC + [0x3d000000 | size << 19, TEXELS & 0x1fffffff, 0x35000000 | size << 19 | tmem, 7 << 24] + SYNC
            out += [0x33000000, 7 << 24 | unit * (48 if size == 3 else 24) - 1 << 12] + SYNC
            out += [0x3d000000 | size << 19 | 63, (TEXELS & 0x1fffffff) + 0x400, 0x35000000 | fmt << 21 | size << 19 | (0 if alone else line) << 9 | tmem, 7 << 24] + SYNC
            out += [0x34000000 | 8 << 12 | 4, 7 << 24 | (2 + (unit * (line + 1) if wide else unit) - 1) * 4 << 12 | (1 if alone else 5) * 4] + SYNC
        elif k < LOADED and loaded != max(size, 2): # all of TMEM
            loaded = max(size, 2)
            out += SYNC + [0x3d000000 | loaded << 19, TEXELS & 0x1fffffff, 0x35000000 | loaded << 19, 7 << 24] + SYNC
            out += [0x33000000, 7 << 24 | (1023 if loaded == 3 else 2047) << 12] + SYNC
        out += SYNC + [0x2f000000 | 6 << 9 | (fmt == 2) << 15, 0, 0x35000000 | fmt << 21 | size << 19 | line << 9 | tmem,
                       (5 << 20 if fmt == 2 and not size else 0) | mirror << 18 | maskt << 14 | mirror << 8 | masks << 4]
        out += [0x32000000, (w - 1) * 4 << 12 | (h - 1) * 4]
        out += [0x24000000 | (x + 4 * TEXEL) * 4 << 12 | (y + 4 * TEXEL) * 4, x * 4 << 12 | y * 4, 0, 256 << 16 | 256]
    return out + SYNC + [0x29000000, 0]


def leaves_out(gfx, cell):
    return gfx == "parallel" and cell[0] > 4 # its own idea of these


def main(cells_of=CELLS, scene=scene, name=name, leaves_out=leaves_out, seen=(1, 2)):
    """@seen: which of a texel's four by four pixels is compared"""
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--gl")
    ap.add_argument("--vk")
    ap.add_argument("--only", help="one renderer")
    ap.add_argument("--show", action="store_true", help="the first texel wrong of each")
    a = ap.parse_args()
    runs = [("sw", a.host, "angrylion", [])] + ([("vk", a.vk, "parallel", [])] if a.vk else [])
    runs += [(api, host, gfx, options) for api, host in (("gl", a.gl), ("vk", a.vk)) if host
             for gfx, options in (("gliden64", []), ("glide64", []), ("gln64", []),
                                  ("rice", ["parallel-n64-rice-API=" + {"gl": "opengl", "vk": "vulkan"}[api]]))]
    runs = [r for r in runs if r[0] == "sw" or a.only in (None, r[2])]
    rnd = random.Random(5)
    failed, want = 0, None
    with tempfile.TemporaryDirectory() as tmp:
        rom = os.path.join(tmp, "wraps.z64")
        image(rom, b"RDP WRAPS", scene_of(scene()) + [(TEXELS, bytes(rnd.randrange(256) for _ in range(0x1000)))], [], scene_of([])[0][0])
        for api, host, gfx, options in runs:
            got = run(host, a.core, rom, tmp, gfx, options)
            if isinstance(got, str):
                print("%s %-9s %s" % (api, gfx, got))
                failed += 1
                continue
            frame, w, h = got
            cells = []
            for k in range(len(cells_of)):
                pixels = []
                for t in range(TEXEL):
                    for s in range(TEXEL):
                        x, y = k % ACROSS * 32 + 12 + s * 4 + seen[0], k // ACROSS * DOWN + 2 + t * 4 + seen[1]
                        at = 4 * (y * h // 240 * w + x * w // 320)
                        # Vulkan's images have red first
                        pixels.append(tuple(frame[at:at + 3] if api == "vk" else frame[at:at + 3][::-1]))
                cells.append(pixels)
            wrong = []
            if want is None:
                want = cells
            for k, cell in enumerate(cells_of):
                if leaves_out(gfx, cell):
                    continue
                bad = [n for n in range(TEXEL * TEXEL) if any(abs(p - q) > NEAR for p, q in zip(cells[k][n], want[k][n]))]
                if bad:
                    n = bad[0]
                    wrong.append("%s (%d of %d%s)" % (name(cell), len(bad), TEXEL * TEXEL,
                                 "; %d, %d is %s, not %s" % (n % TEXEL, n // TEXEL, cells[k][n], want[k][n]) if a.show else ""))
            print("%s %-9s %s" % (api, gfx, "WRONG: " + ", ".join(wrong) if wrong else "ok"))
            failed += bool(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
