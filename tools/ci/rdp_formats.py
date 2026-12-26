#!/usr/bin/env python3
"""Textures of every format and size, drawn as the RDP does, by every renderer.

One RDP list, the CPU's own, draws a cell for each: without a palette, through
one of RGBA and through one of IA, its colors and, in a list of its own, its
alpha. All have the same texels, so that a cache must tell them apart by more.
Tile 6 loads them, with the texture's own size; tile 7
has loaded a YUV texture before, which must not matter to the others.

angrylion is the reference: each cell's texels, each four pixels across and
down, are held to the pixel in their middle.

  rdp_formats.py --core parallel_n64_libretro.so --host ./lrhost [--gl ./lrhost_gl] [--vk ./lrhost_vk] [--show]
"""
import argparse, os, random, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cpu_fpu import image  # noqa: E402
from rdp_combiners import encode, run, scene_of  # noqa: E402
from rdp_frames import IMAGE  # noqa: E402
from rdp_lists import texrect  # noqa: E402

TEXELS, PALETTE = 0x80160000, 0x80168000
SYNC = [0x27000000, 0]
TEXEL = 8           # across and down
ACROSS = 9
NEAR = 18           # of 255: some keep the texture's four bits, all the image's five
FORMATS = ("RGBA", "YUV", "CI", "IA", "I")
PALETTES = ("", " with a palette's kind and no palette", " by RGBA", " by IA")  # as the mode has them
# 32 bits are RGBA's alone, and 16 YUV's (rdp_yuv.py has more of it): what the RDP
# makes of others there, angrylion and ParaLLEl do not agree on
CELLS = [(pal, fmt, size) for pal in range(4) for fmt in range(5) for size in range(4)
         if (size < 3 or (fmt == 0 and not pal)) and (fmt != 1 or (size == 2 and not pal))]


def name(cell):
    pal, fmt, size = cell
    return "%s%d%s" % (FORMATS[fmt], 4 << size, PALETTES[pal])


def settile(fmt, size, line, tmem, tile, pal=0):
    return [0x35000000 | fmt << 21 | size << 19 | line << 9 | tmem, tile << 24 | pal << 20]


def load(fmt, size):
    """eight lines of eight texels; those of 4 bits as if they had 8"""
    size = max(size, 1)
    return [0x3d000000 | fmt << 21 | size << 19 | 7, (TEXELS & 0x1fffffff) + (0x100 if fmt == 1 else 0)] + settile(
        fmt, size, line_of(fmt, size), 0, 6) + SYNC + [0x34000000, 6 << 24 | 7 * 4 << 12 | 7 * 4] + SYNC


def line_of(fmt, size):
    """in TMEM, half of a texel of 32 bits and of YUV is in its other half"""
    return 2 if size >= 2 and fmt != 1 else 1


def scene(alpha):
    k0, k1, k2, k3, k4, k5 = 175, -43 & 511, -89 & 511, 222, 114, 42
    out = [0x2d000000, 0x005003c0, 0x2f300000, 0, 0x3f10013f, IMAGE, 0x37000000, 0x00010001, 0x364fc3bc, 0] + SYNC
    out += [0x2c000000 | k0 << 13 | k1 << 4 | k2 >> 5, (k2 & 31) << 27 | k3 << 18 | k4 << 9 | k5]
    out += encode([[6, 15, 8, 7] if alpha else [15, 15, 31, 1], [7, 7, 7, 1]] * 2)
    # tile 7: a YUV texture; and the palette, by tile 5
    out += [0x3d300007, TEXELS & 0x1fffffff] + settile(1, 2, 1, 0, 7) + SYNC + [0x34000000, 7 << 24 | 7 * 4 << 12 | 7 * 4] + SYNC
    palette = None
    for k, (pal, fmt, size) in enumerate(CELLS):
        out += SYNC + load(fmt, size)
        if pal and palette is None: # past the loads that fill both halves of TMEM
            out += [0x3d100000, PALETTE & 0x1fffffff] + settile(0, 0, 0, 256, 5) + SYNC + [0x30000000, 5 << 24 | 255 * 4 << 12] + SYNC
            palette = pal
        out += [0x2f000000 | (0 if fmt == 1 else 0xc00) | pal << 14, 0]
        out += settile(fmt, size, line_of(fmt, size), 0, 0, 3 if size == 0 else 0)
        out += [0x32000000, (TEXEL - 1) * 4 << 12 | (TEXEL - 1) * 4]
        out += texrect(k % ACROSS * 34 + 4, k // ACROSS * 40, 32, 32)
    return out + SYNC + [0x29000000, 0]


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
    rnd = random.Random(9)
    texels = bytes(rnd.randrange(256) for _ in range(0x100))
    # a YUV texture none of whose colors is out of range
    texels += bytes(108 + v % 41 if n % 2 == 0 else 70 + v % 111 for n, v in enumerate(texels))
    palette = bytes(rnd.randrange(256) for _ in range(512))
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        roms = []
        for alpha in (0, 1):
            roms.append(os.path.join(tmp, "formats%d.z64" % alpha))
            image(roms[-1], b"RDP FORMATS", scene_of(scene(alpha)) + [(TEXELS, texels), (PALETTE, palette)], [], scene_of([])[0][0])
        want = [None, None]
        for api, host, gfx, options in runs:
            wrong = []
            for alpha in (0, 1):
                got = run(host, a.core, roms[alpha], tmp, gfx, options)
                if isinstance(got, str):
                    wrong.append(got)
                    continue
                frame, w, h = got
                cells = []
                for k in range(len(CELLS)):
                    pixels = []
                    for t in range(TEXEL):
                        for s in range(TEXEL):
                            x, y = k % ACROSS * 34 + 4 + s * 4 + 1, k // ACROSS * 40 + t * 4 + 2
                            at = 4 * (y * h // 240 * w + x * w // 320)
                            # Vulkan's images have red first
                            pixels.append(tuple(frame[at:at + 3] if api == "vk" else frame[at:at + 3][::-1]))
                    cells.append(pixels)
                if want[alpha] is None:
                    want[alpha] = cells
                    continue
                for k, cell in enumerate(CELLS):
                    bad = [n for n in range(TEXEL * TEXEL)
                           if any(abs(p - q) > NEAR for p, q in zip(cells[k][n], want[alpha][k][n]))]
                    if bad:
                        n = bad[0]
                        wrong.append("%s%s (%d of %d%s)" % (name(cell), " alpha" if alpha else "", len(bad), TEXEL * TEXEL,
                                     "; %s, not %s" % (cells[k][n], want[alpha][k][n]) if a.show else ""))
            print("%s %-9s %s" % (api, gfx, "WRONG: " + ", ".join(wrong) if wrong else "ok"))
            failed += bool(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
