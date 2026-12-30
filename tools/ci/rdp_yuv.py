#!/usr/bin/env python3
"""YUV textures, loaded and drawn as the RDP does, by every renderer.

A YUV texel's Y is in the high half of TMEM and its U and V in the low one, so
a line of a tile holds twice the texels its size says. One RDP list, the CPU's
own, draws a cell for each: a texture of 16 by 16 by LoadTile and by LoadBlock,
from the middle of a wider image, not at the start of TMEM, with the lines of
the tile further apart than they need be, clamped, repeated and mirrored, and
two in TMEM together. The combiner is (TEXEL0 - K4) * K5 + TEXEL0. Another list
draws one texture by other constants of SetConvert, converted as it is read in
one cycle, in the second of two (TEXEL1 is TEXEL0's then) and not at all.

angrylion is the reference: each cell's texels, each four pixels across and
three down, are held to the pixel in their middle.

  rdp_yuv.py --core parallel_n64_libretro.so --host ./lrhost [--gl ./lrhost_gl] [--vk ./lrhost_vk] [--show]
"""
import argparse, os, random, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cpu_fpu import image  # noqa: E402
from rdp_combiners import encode, run, scene_of  # noqa: E402
from rdp_frames import IMAGE  # noqa: E402
from rdp_lists import texrect  # noqa: E402

TEXELS = 0x80160000
STRIDE = 32         # of the image, in texels
SYNC = [0x27000000, 0]
CELL = 16           # texels, of four pixels by three
NEAR = 14           # of 255: some keep the texture's four bits, all the image's five
MIRROR_S, CLAMP_S, MIRROR_T, CLAMP_T = 1 << 8, 1 << 9, 1 << 18, 1 << 19


def settile(tile, line, tmem, modes=0, masks=0, maskt=0):
    return [0x35300000 | line << 9 | tmem, tile << 24 | modes | maskt << 14 | masks << 4]


def tilesize(tile, w, h, s=0, t=0):
    return [0x32000000 | s * 4 << 12 | t * 4, tile << 24 | (s + w - 1) * 4 << 12 | (t + h - 1) * 4]


def loadtile(line, tmem, w, h, s=0, t=0):
    return [0x3d300000 | STRIDE - 1, TEXELS & 0x1fffffff] + settile(7, line, tmem) + SYNC + [
        0x34000000 | s * 4 << 12 | t * 4, 7 << 24 | (s + w - 1) * 4 << 12 | (t + h - 1) * 4] + SYNC


def loadblock(tmem, w, h, swap=True):
    """from an image of @w across, further on; without @swap the halves of an
    odd line's 64 bits stay as they are"""
    qwords = w // 4
    return [0x3d300000 | w - 1, (TEXELS & 0x1fffffff) + 0x1000] + settile(7, 0, tmem) + SYNC + [
        0x33000000, 7 << 24 | (w * h - 1) << 12 | ((2048 + qwords - 1) // qwords if swap else 0)] + SYNC


CELLS = [
    ("LoadTile", loadtile(2, 0, 16, 16) + settile(0, 2, 0) + tilesize(0, 16, 16), 0),
    ("LoadBlock", loadblock(0, 16, 16) + settile(0, 2, 0) + tilesize(0, 16, 16), 0),
    ("from the middle of the image", loadtile(2, 0, 16, 16, 8, 6) + settile(0, 2, 0) + tilesize(0, 16, 16, 8, 6), 8 << 21 | 6 << 5),
    ("LoadTile, not at the start of TMEM", loadtile(2, 64, 16, 16) + settile(0, 2, 64) + tilesize(0, 16, 16), 0),
    ("LoadBlock, not at the start of TMEM", loadblock(96, 16, 16) + settile(0, 2, 96) + tilesize(0, 16, 16), 0),
    ("LoadBlock of 8 across", loadblock(0, 8, 16) + settile(0, 1, 0) + tilesize(0, 8, 16), 0),
    ("LoadBlock that swaps nothing", loadblock(0, 16, 16, False) + settile(0, 2, 0) + tilesize(0, 16, 16), 0),
    ("lines apart", loadtile(4, 0, 16, 16) + settile(0, 4, 0) + tilesize(0, 16, 16), 0),
    ("clamped", loadtile(1, 0, 8, 8) + settile(0, 1, 0, CLAMP_S | CLAMP_T) + tilesize(0, 8, 8), 0),
    ("repeated", loadtile(1, 0, 8, 8) + settile(0, 1, 0, 0, 3, 3) + tilesize(0, 8, 8), 0),
    ("mirrored", loadtile(1, 0, 8, 8) + settile(0, 1, 0, MIRROR_S | MIRROR_T, 3, 3) + tilesize(0, 8, 8), 0),
    ("the first of two", loadblock(0, 16, 16) + loadtile(2, 32, 16, 16, 8, 0) + settile(0, 2, 0) + tilesize(0, 16, 16), 0),
    ("the second of two", settile(0, 2, 32) + tilesize(0, 16, 16), 0),
]


USUAL = (175, -43, -89, 222, 114, 42)
ONE, TWO = 0, 1 << 20
CONV, FILTCONV, FILT = 0, 5 << 9, 6 << 9
YUV2RGB_0 = [[1, 7, 15, 1], [7, 7, 7, 1]] * 2                      # (TEXEL0 - K4) * K5 + TEXEL0
YUV2RGB_1 = [[2, 7, 15, 2], [7, 7, 7, 1], [15, 15, 31, 0], [7, 7, 7, 0]]
TEXEL_0 = [[15, 15, 31, 1], [7, 7, 7, 1]] * 2
TEXEL_1 = [[15, 15, 31, 2], [7, 7, 7, 1], [15, 15, 31, 0], [7, 7, 7, 0]]
WHOLE = settile(0, 2, 0) + tilesize(0, 16, 16)
# one texture, by other constants and modes: K0 to K5, the mode, the combiner
CONVERSIONS = [
    ("the usual constants", USUAL, ONE | CONV, YUV2RGB_0),
    ("full range's", (179, -44, -91, 227, 0, 0), ONE | CONV, YUV2RGB_0),
    ("others", (90, 30, -120, -100, 60, 80), ONE | CONV, YUV2RGB_0),
    ("none", (0, 0, 0, 0, 0, 0), ONE | CONV, TEXEL_0),
    ("the largest", (255, -256, 255, -256, 0, 0), ONE | CONV, TEXEL_0),
    ("two cycles", USUAL, TWO | CONV, [[1, 7, 15, 1], [7, 7, 7, 1], [15, 15, 31, 0], [7, 7, 7, 0]]),
    ("filtered, then converted", USUAL, TWO | FILTCONV, YUV2RGB_1),
    ("that by others", (90, 30, -120, -100, 60, 80), TWO | FILTCONV, YUV2RGB_1),
    ("that, and the combiner's nothing", USUAL, TWO | FILTCONV, TEXEL_1),
    ("not converted", USUAL, ONE | FILT, TEXEL_0),
    ("the usual again", USUAL, ONE | CONV, YUV2RGB_0),
]


# These convert a texture as it is loaded, into eight bits. The combiner has nine of
# the RDP's: what is past 255 or below 0 is still to go on from, by K4 and K5.
BEFOREHAND = ("glide64", "gln64", "rice")


def constants(k):
    k = [v & 511 for v in k]
    return [0x2c000000 | k[0] << 13 | k[1] << 4 | k[2] >> 5, (k[2] & 31) << 27 | k[3] << 18 | k[4] << 9 | k[5]]


def scene(conversions):
    out = [0x2d000000, 0x005003c0, 0x2f300000, 0, 0x3f10013f, IMAGE, 0x37000000, 0x00010001, 0x364fc3bc, 0] + SYNC
    if conversions:
        out += loadtile(2, 0, 16, 16) + WHOLE
        cells = [(SYNC + constants(k) + [0x2f000000 | mode, 0] + encode(combiner), 0) for _, k, mode, combiner in CONVERSIONS]
    else:
        out += constants(USUAL) + [0x2f000000, 0] + encode(YUV2RGB_0)
        cells = [cell[1:] for cell in CELLS]
    for k, (commands, st) in enumerate(cells):
        out += SYNC + commands + texrect(16 + k % 4 * 72, k // 4 * 56, 64, 48, st=st, step=0x01000155)
    return out + SYNC + [0x29000000, 0]


def texels(whole):
    """no two alike beside each other, none that the matrix takes out of range; or @whole,
    of any bytes, of which it does"""
    rnd = random.Random(5)
    if whole:
        return bytes(rnd.randrange(256) for _ in range(0x2000))
    return bytes(rnd.randrange(108, 149) if k & 1 == 0 else rnd.randrange(70, 180) for k in range(0x2000))


def texels_of(got, count, api):
    """the pixel in the middle of each texel, by cell"""
    frame, w, h = got
    cells = []
    for k in range(count):
        pixels = []
        for t in range(CELL):
            for s in range(CELL):
                x, y = 16 + k % 4 * 72 + s * 4 + 1, k // 4 * 56 + t * 3 + 2
                at = 4 * (y * h // 240 * w + x * w // 320)
                # Vulkan's images have red first
                pixels.append(frame[at:at + 3] if api == "vk" else frame[at:at + 3][::-1])
        cells.append(pixels)
    return cells


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--gl")
    ap.add_argument("--vk")
    ap.add_argument("--show", action="store_true", help="the first texel wrong of each")
    a = ap.parse_args()
    runs = [("sw", a.host, "angrylion", [])] + ([("vk", a.vk, "parallel", [])] if a.vk else [])
    runs += [(api, host, gfx, options) for api, host in (("gl", a.gl), ("vk", a.vk)) if host
             for gfx, options in (("gliden64", []), ("glide64", []), ("gln64", []),
                                  ("rice", ["parallel-n64-rice-API=" + {"gl": "opengl", "vk": "vulkan"}[api]]))]
    lists = [[cell[0] for cell in CELLS], ["converted by " + cell[0] for cell in CONVERSIONS],
             ["any bytes by " + cell[0] for cell in CONVERSIONS]]
    want, failed = [None] * len(lists), 0
    with tempfile.TemporaryDirectory() as tmp:
        roms = [os.path.join(tmp, "yuv%d.z64" % n) for n in range(len(lists))]
        for n in range(len(lists)):
            image(roms[n], b"RDP YUV", scene_of(scene(n)) + [(TEXELS, texels(n == 2))], [], scene_of([])[0][0])
        for api, host, gfx, options in runs:
            wrong = []
            for n, names in enumerate(lists):
                got = run(host, a.core, roms[n], tmp, gfx, options)
                if isinstance(got, str):
                    wrong.append(got)
                    continue
                cells = texels_of(got, len(names), api)
                if want[n] is None:
                    want[n] = cells
                    # each a picture of its own
                    wrong += ["nothing in " + names[k] for k in range(len(names)) if len(set(cells[k])) < 8]
                    continue
                for k, name in enumerate(names):
                    if n == 2 and gfx in BEFOREHAND and CONVERSIONS[k][1][4:] != (0, 0) and CONVERSIONS[k][3] not in (TEXEL_0, TEXEL_1):
                        continue
                    bad = [m for m in range(CELL * CELL) if any(abs(p - q) > NEAR for p, q in zip(cells[k][m], want[n][k][m]))]
                    # (a color just where the combiner goes round may go either way)
                    if len(bad) > (n == 2):
                        wrong.append("%s (%d of %d%s)" % (name, len(bad), CELL * CELL, "; %s, not %s" % (
                            tuple(cells[k][bad[0]]), tuple(want[n][k][bad[0]])) if a.show else ""))
            print("%s %-9s %s" % (api, gfx, "WRONG: " + ", ".join(wrong) if wrong else "ok"))
            failed += bool(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
