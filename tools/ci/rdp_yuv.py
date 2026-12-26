#!/usr/bin/env python3
"""YUV textures, loaded and drawn as the RDP does, by every renderer.

A YUV texel's Y is in the high half of TMEM and its U and V in the low one, so
a line of a tile holds twice the texels its size says. One RDP list, the CPU's
own, draws a cell for each: a texture of 16 by 16 by LoadTile and by LoadBlock,
from the middle of a wider image, not at the start of TMEM, with the lines of
the tile further apart than they need be, clamped, repeated and mirrored, and
two in TMEM together. The combiner is (TEXEL0 - K4) * K5 + TEXEL0.

angrylion is the reference: each cell's texels, each four pixels across and
three down, are held to the pixel in their middle.

  rdp_yuv.py --core parallel_n64_libretro.so --host ./lrhost [--gl ./lrhost_gl] [--vk ./lrhost_vk]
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


def scene():
    k0, k1, k2, k3, k4, k5 = 175, -43 & 511, -89 & 511, 222, 114, 42
    out = [0x2d000000, 0x005003c0, 0x2f300000, 0, 0x3f10013f, IMAGE, 0x37000000, 0x00010001, 0x364fc3bc, 0] + SYNC
    out += [0x2c000000 | k0 << 13 | k1 << 4 | k2 >> 5, (k2 & 31) << 27 | k3 << 18 | k4 << 9 | k5, 0x2f000000, 0]
    out += encode([[1, 7, 15, 1], [7, 7, 7, 1]] * 2)
    for k, (_, commands, st) in enumerate(CELLS):
        out += SYNC + commands + texrect(16 + k % 4 * 72, k // 4 * 56, 64, 48, st=st, step=0x01000155)
    return out + SYNC + [0x29000000, 0]


def texels():
    """no two alike beside each other, none that the matrix takes out of range"""
    rnd = random.Random(5)
    return bytes(rnd.randrange(108, 149) if k & 1 == 0 else rnd.randrange(70, 180) for k in range(0x2000))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--gl")
    ap.add_argument("--vk")
    a = ap.parse_args()
    runs = [("sw", a.host, "angrylion", [])] + ([("vk", a.vk, "parallel", [])] if a.vk else [])
    runs += [(api, host, gfx, options) for api, host in (("gl", a.gl), ("vk", a.vk)) if host
             for gfx, options in (("gliden64", []), ("glide64", []), ("gln64", []),
                                  ("rice", ["parallel-n64-rice-API=" + {"gl": "opengl", "vk": "vulkan"}[api]]))]
    want, failed = None, 0
    with tempfile.TemporaryDirectory() as tmp:
        rom = os.path.join(tmp, "yuv.z64")
        image(rom, b"RDP YUV", scene_of(scene()) + [(TEXELS, texels())], [], scene_of([])[0][0])
        for api, host, gfx, options in runs:
            got = run(host, a.core, rom, tmp, gfx, options)
            if isinstance(got, str):
                print("%s %-9s %s" % (api, gfx, got))
                failed += 1
                continue
            frame, w, h = got
            cells = []
            for k in range(len(CELLS)):
                pixels = []
                for t in range(CELL):
                    for s in range(CELL):
                        x, y = 16 + k % 4 * 72 + s * 4 + 1, k // 4 * 56 + t * 3 + 2
                        at = 4 * (y * h // 240 * w + x * w // 320)
                        # Vulkan's images have red first
                        pixels.append(frame[at:at + 3] if api == "vk" else frame[at:at + 3][::-1])
                cells.append(pixels)
            if want is None:
                want = cells
                # each a picture of its own
                blank = [CELLS[k][0] for k in range(len(CELLS)) if len(set(cells[k])) < 32]
                print("%s %-9s %s" % (api, gfx, "nothing in: " + ", ".join(blank) if blank else "ok"))
                failed += bool(blank)
                continue
            wrong = []
            for k in range(len(CELLS)):
                n = sum(any(abs(p - q) > NEAR for p, q in zip(g, r)) for g, r in zip(cells[k], want[k]))
                if n:
                    wrong.append("%s (%d of %d)" % (CELLS[k][0], n, CELL * CELL))
            print("%s %-9s %s" % (api, gfx, "WRONG: " + ", ".join(wrong) if wrong else "ok"))
            failed += bool(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
