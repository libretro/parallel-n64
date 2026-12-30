#!/usr/bin/env python3
"""What an RDP list the CPU sends draws, with every renderer.

One list draws a cell for each: triangles in the blend color with either edge
major, one with its base on the last line, one with shade coefficients; a
texture whose tile has no size but that of its load; a rectangle and a flipped
one; where texels end, point sampled; a texture repeated and clamped; filtered
ones (from three texels, where the renderer does); LOD_FRACTION with LOD off, which is
1; the depth test, for triangles with depth of their own and with the
primitive's, after a fill of the depth image with ones, between the two, and for
one with none;
coverage times alpha, which cuts texels out only where the coverage is looked at.
A pixel or two of each is what the RDP makes it.

  rdp_lists.py --core parallel_n64_libretro.so --host ./lrhost [--gl ./lrhost_gl] [--vk ./lrhost_vk]
"""
import argparse, os, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cpu_run_length import CPUS, beq  # noqa: E402
from cpu_fpu import image, words  # noqa: E402
from cpu_bus import CODE  # noqa: E402
from rdp_frames import DPC, IMAGE, LIST, kick, li, sw, ori, T0, T1  # noqa: E402

DEPTH, TEXTURE, GREY, CLEAR, CHECKER, TLUTS, INDEX5 = 0x140000, 0x80190000, 0x80191000, 0x80192000, 0x80193000, 0x80194000, 0x80195000
RED, GREEN, BLUE, WHITE, BLACK = 0xff0000, 0x00ff00, 0x0000ff, 0xffffff, 0
SIZE = 24       # of a cell
CHECKS = []     # (what, x, y, color)
THREE_POINT = [] # the same, of a renderer that filters from three texels
FOUR_POINT = [] # and of one that does from four

ONE_CYCLE = 0x2f0008f0
P_BLEND, FORCE_IN_ALPHA, Z, PRIM_Z = 0x80000000, 0x00404040, 0x30, 4
CVG_X_ALPHA, AA, CLR_ON_CVG, M_MEMORY = 0x1000, 0x48, 0xc0, 0x00400000


def combine(rgb, alpha):
    """both cycles alike"""
    (a, b, c, d), (e, f, g, h) = rgb, alpha
    return [0x3c000000 | a << 20 | c << 15 | e << 12 | g << 9 | a << 5 | c,
            (b & 15) << 28 | (b & 15) << 24 | e << 21 | g << 18 | d << 15 | f << 12 | h << 9 | d << 6 | f << 3 | h]


TEXEL, SHADE = (combine((15, 15, 31, k), (7, 7, 7, k)) for k in (1, 4))
# the second cycle's alone: TEXEL0, and its alpha times LOD_FRACTION
LOD_ALPHA = [0x3c0000c1, 0x0f2001ff]


def triangle(op, yh, ym, yl, xh, dh, xm, dm, xl, dl, flip=1, tail=()):
    s16 = lambda v: int(v * 65536) & 0xffffffff
    return [op << 24 | flip << 23 | (yl * 4 & 0x3fff), (ym * 4 & 0x3fff) << 16 | (yh * 4 & 0x3fff),
            s16(xl), s16(dl), s16(xh), s16(dh), s16(xm), s16(dm)] + list(tail)


def box(op, x, y, tail=()):
    return triangle(op, y, y + SIZE, y + SIZE, x, 0, x + SIZE, 0, x + SIZE, 0, tail=tail)


def texrect(x, y, w, h, flip=0, st=0, step=0x01000100):
    return [(0x25 if flip else 0x24) << 24 | (x + w) * 4 << 12 | (y + h) * 4, x * 4 << 12 | y * 4, st, step]


def blend(rgb):
    return [0x27000000, 0, 0x39000000, rgb << 8 | 0xff]


def scene():
    out = [0x2d000000, 0x005003c0, 0x2f300000, 0, 0x3e000000, DEPTH, 0x3f10013f, DEPTH, 0x37000000, 0xffffffff,
           0x364fc3bc, 0, 0x27000000, 0, 0x3f10013f, IMAGE, 0x37000000, 0x00010001, 0x364fc3bc, 0, 0x27000000, 0]
    # the blend color: an apex at the top, its base flat, each edge the major one
    out += [ONE_CYCLE, P_BLEND] + blend(RED)
    out += triangle(8, 20, 60, 60, 60, -0.5, 60, 0.5, 80, 0)
    out += triangle(8, 20, 60, 60, 120, 0.5, 120, -0.5, 100, 0, flip=0)
    CHECKS.extend([("left major", 60, 50, RED), ("right major", 120, 50, RED), ("beside them", 90, 30, BLACK)])
    # shade: green, the same all over
    out += [ONE_CYCLE, 0] + SHADE + box(12, 160, 20, [0x000000ff, 0x000000ff] + [0] * 14)
    CHECKS.append(("shade", 172, 32, GREEN))
    # an 8x8 texture, red left and blue right, its tile given no size, 4 pixels a texel
    out += [ONE_CYCLE, 0] + TEXEL + [0x3d100007, TEXTURE & 0x1fffffff, 0x35100400, 0, 0x34000000, 0x0001c01c]
    out += texrect(40, 80, 32, 32) + texrect(100, 80, 32, 32, flip=1)
    CHECKS.extend([("a loaded tile's left", 48, 104, RED), ("and right", 64, 88, BLUE),
                   ("flipped, its top", 124, 88, RED), ("and bottom", 108, 104, BLUE)])
    # point sampled, the pixel either side of where the red ends: a triangle, a
    # mirrored rectangle, one from the middle of a texel, a flipped one of two steps
    out += box(10, 200, 80, [0, 0, 0x00080000, 0] + [0] * 12)
    out += texrect(240, 80, 32, 32, st=0x00ff0000, step=0xff000100) + texrect(280, 80, 7, 32, st=0x00100000, step=0x04000100)
    out += texrect(240, 120, 8, 16, flip=1, step=0x02000400)
    # (the VI scales lines, so two of them apart down the screen)
    for what, x, y, dx, dy, first, then in (("rectangle", 55, 104, 1, 0, RED, BLUE), ("triangle", 215, 92, 1, 0, RED, BLUE),
                                            ("mirrored rectangle", 255, 104, 1, 0, BLUE, RED),
                                            ("rectangle from a texel's middle", 283, 104, 1, 0, RED, BLUE),
                                            ("flipped rectangle", 244, 127, 0, 2, RED, BLUE)):
        CHECKS.append((what + "'s last of a texel", x, y, first))
        CHECKS.append((what + "'s first of the next", x + dx, y + dy, then))
    # the same 4-bit texture, all of color 5, with a palette and then another whose
    # first colors are alike
    for x, tlut, seen in ((200, TLUTS, RED), (220, TLUTS + 32, BLUE)):
        out += [0x27000000, 0, 0x3d100000, tlut & 0x1fffffff, 0x35000100, 0x07000000, 0x30000000, 0x0703c000]
        out += [0x27000000, 0, 0x3d500000 | 7, INDEX5 & 0x1fffffff, 0x35500200, 0x07000000, 0x33000000, 0x0703f000]
        out += [0x27000000, 0, ONE_CYCLE | 0x8000, 0, 0x35400200, 0, 0x32000000, 0x0003c03c] + texrect(x, 114, 16, 16, step=0x04000400)
        CHECKS.append(("a 4-bit texture's color 5, palette of the %s" % ("first" if x == 200 else "second"), x + 8, 122, seen))
    out += [0x27000000, 0, ONE_CYCLE, 0, 0x3d100007, TEXTURE & 0x1fffffff, 0x35100400, 0, 0x34000000, 0x0001c01c]
    # repeated once by its mask, not mirrored, then clamped
    out += [0x27000000, 0, 0x35100400, 0x000ccc30 | 0x200, 0x32000000, 0x0003c03c] + texrect(280, 150, 16, 16, step=0x04000400)
    CHECKS.append(("a texture its mask repeats, clamped at twice its size", 289, 152, RED))
    # filtered rectangles: halfway from the red to the blue two pixels in; and one
    # of the texture as it is, which repeats: its first pixel has no blue in it
    out += [0x27000000, 0, ONE_CYCLE | 0x2000, 0, 0x32000000, 0x0001c01c]
    out += texrect(240, 190, 24, 24, st=104 << 16, step=0x00800080) + [0x27000000, 0, 0x35100400, 0x0000c030]
    out += texrect(280, 190, 8, 8, step=0x04000400)
    CHECKS.extend([("a filtered rectangle, between two texels", 242, 202, 0x7f007f),
                   ("a filtered one's first pixel", 280, 192, RED), ("and last", 287, 192, BLUE)])
    # filtered, in the middle of four texels, of which the two the RDP weighs
    # there are blue and the other two red
    out += [0x27000000, 0, 0x3d100007, CHECKER & 0x1fffffff, 0x35100400, 0, 0x34000000, 0x0001c01c, ONE_CYCLE | 0x2000, 0]
    out += box(10, 240, 150, [0x00040004, 0, 0x00010000, 0, 0, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 0])
    THREE_POINT.append(("filtered between texels", 252, 162, BLUE))
    FOUR_POINT.append(("filtered from four", 252, 162, 0x7f007f))
    # an 8-bit white texture, drawn at LOD_FRACTION times its alpha
    out += [0x27000000, 0, 0x3d880007, GREY & 0x1fffffff, 0x35880200, 0, 0x34000000, 0x0001c01c]
    out += [ONE_CYCLE, FORCE_IN_ALPHA] + LOD_ALPHA + box(10, 160, 80, [0] * 16)
    CHECKS.append(("LOD_FRACTION", 172, 92, WHITE))
    # a rectangle's too; and PRIM_LOD_FRAC, a half
    out += texrect(288, 56, 16, 16) + [0x27000000, 0, 0x3a000080, 0xffffffff, 0x3c0000c1, 0x0f3801ff] + texrect(264, 56, 16, 16)
    CHECKS.extend([("a rectangle's LOD_FRACTION", 296, 64, WHITE), ("PRIM_LOD_FRAC", 272, 64, 0x7f7f7f)])
    # the blend color by the alpha, a quarter: over the image, over the combiner's
    # color, and that over it; and alone, where a texel's alpha is not cut
    out += [0x27000000, 0, 0x3a000000, 0xff000040, 0x37000000, 0xffffffff]
    prim = combine((15, 15, 31, 3), (7, 7, 7, 3))
    for x, mode, seen in ((136, 0x80404000, 0x0000ff), (154, 0x80004000, 0xbf0000), (172, 0x00804000, 0x3f0000)):
        out += [0x27000000, 0, ONE_CYCLE, P_BLEND] + blend(BLACK) + [0x27000000, 0, ONE_CYCLE, mode] + prim
        out += [0x39000000, BLUE << 8 | 0xff] + texrect(x, 56, 16, 16)
        CHECKS.append(("blend color, mode %x" % mode, x + 8, 64, (seen & 0xff0000) | {0x80404000: 0x40, 0x80004000: 0x40, 0x00804000: 0xbf}[mode]))
    # and the first of two cycles from it to the combiner's
    out += [0x27000000, 0, ONE_CYCLE | 0x100000, 0x00800000 | 0x03020000] + prim + [0x39000000, BLUE << 8 | 0xff] + texrect(190, 56, 16, 16)
    CHECKS.append(("blend color, the first of two cycles", 198, 64, 0x3f00bf))
    # the near one first, then the far; and the other way about
    near, far = 0x01000000, 0x04000000
    for x, order in ((40, (near, far)), (100, (far, near))):
        out += [0x27000000, 0, ONE_CYCLE, P_BLEND | Z]
        for color, z in zip((RED, GREEN), order):
            out += blend(color) + box(9, x, 140, [z, 0, 0, 0])
        CHECKS.append(("depth", x + 12, 152, RED if order[0] == near else GREEN))
        out += [0x27000000, 0, ONE_CYCLE, P_BLEND | Z | PRIM_Z]
        for color, z in zip((RED, GREEN), order):
            out += blend(color) + [0x2e000000, z & 0xffff0000] + box(9, x + 120, 140, [0, 0, 0, 0])
        CHECKS.append(("primitive depth", x + 132, 152, RED if order[0] == near else GREEN))
    # a triangle of its own depth, then a rectangle of the primitive's, nearer and farther
    for x, own, prim, seen in ((40, 0x18000000, 0x10000000, GREEN), (70, 0x10000000, 0x18000000, RED)):
        out += [0x27000000, 0, ONE_CYCLE, P_BLEND | Z] + blend(RED) + box(9, x, 190, [own, 0, 0, 0])
        out += [0x27000000, 0, ONE_CYCLE, P_BLEND | Z | PRIM_Z, 0x2e000000, prim] + blend(GREEN)
        out += [0x36000000 | (x + SIZE) * 4 << 12 | (190 + SIZE) * 4, x * 4 << 12 | 190 * 4]
        CHECKS.append(("a rectangle at the primitive's depth", x + 12, 202, seen))
    # a triangle without a depth, which the RDP takes from the command itself: its
    # first pixels are in front of what is halfway back
    out += [0x27000000, 0, ONE_CYCLE, P_BLEND | Z] + blend(GREEN) + box(9, 200, 190, [0x40000000, 0, 0, 0])
    out += blend(RED) + box(8, 200, 190)
    CHECKS.append(("a triangle without a depth", 202, 191, RED))
    # two textures, the second from its own tile: the same texels at half
    # the size, starting six in. TEXEL0 is its in the second cycle, and blue: red by
    # the first tile, or without the shift, or the offset
    out += [0x27000000, 0, 0x2f100cf0, 0, 0x3d100007, TEXTURE & 0x1fffffff, 0x35100400, 0x000c0030, 0x34000000, 0x0001c01c]
    out += [0x35100400, 0x010c003f, 0x32000000, 0x0001c01c, 0x32018000, 0x0103401c]
    out += TEXEL + box(10, 280, 110, [0x00330050, 0x00010000] + [0] * 14)
    CHECKS.append(("a second texture", 292, 122, BLUE))
    # texels of alpha 0, coverage times alpha: nothing is cut unless the coverage is looked at
    for x, mode, seen in ((100, CVG_X_ALPHA, GREEN), (130, CVG_X_ALPHA | AA, BLACK),
                          (160, CVG_X_ALPHA | CLR_ON_CVG | M_MEMORY, BLACK)):
        out += [0x27000000, 0, ONE_CYCLE, mode] + TEXEL + [0x3d100007, CLEAR & 0x1fffffff, 0x35100400, 0]
        out += [0x34000000, 0x0001c01c] + texrect(x, 190, 24, 24)
        CHECKS.append(("coverage times alpha, mode %x" % mode, x + 12, 202, seen))
    # loads and a tile that go past the end of TMEM: 8 KB of YUV texels, 256
    # colors from its last 16 words on, and a tile of a line from its last word on
    out += [0x27000000, 0, 0x3d300000 | 7, TEXTURE & 0x1fffffff, 0x35300000, 0x07000000, 0x33000000, 0x07fff000]
    out += [0x27000000, 0, 0x3d100000, TLUTS & 0x1fffffff, 0x350001f0, 0x07000000, 0x30000000, 0x073fc000]
    out += [0x27000000, 0, ONE_CYCLE, 0, 0x351021ff, 0, 0x32000000, 0x0003c03c] + texrect(16, 220, 16, 16, step=0x04000400)
    return out + [0x29000000, 0]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--gl")
    ap.add_argument("--vk")
    a = ap.parse_args()
    data = scene()
    code = li(T0, DPC) + [ori(T1, 0, 1), sw(T1, 0xc, T0)] + kick(LIST, LIST + 4 * len(data)) + [beq(0, 0, -1), 0]
    texture = [0xf801f801, 0xf801f801, 0x003f003f, 0x003f003f] * 8
    checker = [0xf801003f, 0xf801003f, 0xf801003f, 0xf801003f, 0x003ff801, 0x003ff801, 0x003ff801, 0x003ff801] * 2
    tluts = b"".join(((color if i == 5 else 1).to_bytes(2, "big")) for color in (0xf801, 0x003f) for i in range(16))
    runs = [("sw", a.host, "angrylion", [], 1)] + ([("vk", a.vk, "parallel", [], 1)] if a.vk else [])
    # glN64 filters as the RDP does where its option says so: with every
    # combiner's own shader, and with the shared one
    three = "parallel-n64-gln64-BilinearMode=3point"
    runs += [(api, host, gfx, options, exact) for api, host in (("gl", a.gl), ("vk", a.vk)) if host
             for gfx, options, exact in (("gliden64", [], 0), ("glide64", [], 0), ("glide64", ["parallel-n64-filtering=N64 3-point"], 1),
                                         ("glide64", ["parallel-n64-filtering=bilinear"], 2), ("gln64", [], 0), ("gln64", [three], 1),
                                         ("gln64", [three, "parallel-n64-gln64-shared-shader=disabled"], 1),
                                         ("rice", ["parallel-n64-rice-API=" + {"gl": "opengl", "vk": "vulkan"}[api]], 0))]
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        rom = os.path.join(tmp, "lists.z64")
        image(rom, b"RDP LISTS", [(CODE, words(code)), (LIST, words(data)), (TEXTURE, words(texture)),
                                  (GREY, b"\xff" * 64), (CLEAR, b"\x07\xc0" * 64), (CHECKER, words(checker)), (TLUTS, tluts), (INDEX5, b"\x55" * 256)], [], CODE)
        for api, host, gfx, options, exact in runs:
            for f in os.listdir(tmp):
                if ".raw" in f:
                    os.remove(os.path.join(tmp, f))
            p = subprocess.run([os.path.abspath(host), os.path.abspath(a.core), rom, "12",
                                "parallel-n64-gfxplugin=" + gfx, "parallel-n64-rspplugin=cxd4",
                                "parallel-n64-cpucore=" + CPUS[-1]] + options,
                               env=dict(os.environ, EGL_PLATFORM="surfaceless", LRHOST_SYSTEM_DIR=tmp,
                                        LRHOST_DUMPDIR=tmp, LRHOST_DUMP_FROM="1", LRHOST_DUMP_TO="12"),
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
            frames = sorted(f for f in os.listdir(tmp) if f.endswith(".raw"))
            wrong = []
            if p.returncode or not frames:
                wrong.append("exit %d, %d frames" % (p.returncode, len(frames)))
            else:
                with open(os.path.join(tmp, frames[-1]), "rb") as f:
                    frame = f.read()
                with open(os.path.join(tmp, frames[-1] + ".size")) as f:
                    w, h = (int(v) for v in f.read().split())
                for what, x, y, want in CHECKS + ([], THREE_POINT, FOUR_POINT)[exact]:
                    at = 4 * (y * h // 240 * w + x * w // 320)
                    # Vulkan's images have red first
                    got = int.from_bytes(frame[at:at + 3], "big" if api == "vk" else "little")
                    if any(abs((got >> k & 255) - (want >> k & 255)) > 16 for k in (0, 8, 16)):
                        wrong.append("%s: %06x, not %06x" % (what, got, want))
            print("%s %-9s %s" % (api, gfx, " ".join([o[13:] for o in options] + ["WRONG: " + "; ".join(wrong) if wrong else "ok"])))
            failed += len(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
