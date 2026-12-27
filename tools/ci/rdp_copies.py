#!/usr/bin/env python3
"""Rectangles in copy mode, as the RDP draws them, by every renderer.

A copy moves TMEM's 16 bits, or the palette's, to the frame buffer as they are:
those of IA are shown as if of RGBA. If alpha is compared the texel's last bit
is, whatever the threshold and the blender's modes are.

Three RDP lists, the CPU's own: cells of each format, palette and comparison;
wrapped, mirrored, from the middle on and from the last row up; and each
texture loaded once and drawn six times, copied and in one cycle by turns and
with either kind of palette, so that a cache must tell them apart by the modes.

angrylion is the reference, pixel by pixel: the VI does not filter.

  rdp_copies.py --core parallel_n64_libretro.so --host ./lrhost [--gl ./lrhost_gl] [--vk ./lrhost_vk]
"""
import argparse, os, random, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cpu_fpu  # noqa: E402
from rdp_combiners import encode, run, scene_of  # noqa: E402
from rdp_frames import IMAGE  # noqa: E402

TEXELS, PALETTE = 0x80160000, 0x80168000
SYNC = [0x27000000, 0]
SIZE = 16           # of a texture and of a cell, in pixels
NEAR = 18           # of 255: some keep four bits of IA
RGBA, CI, IA, I = 0, 2, 3, 4
COPY, ONE_CYCLE = 2, 0
NAMES = {RGBA: "RGBA", CI: "CI", IA: "IA", I: "I"}
BY_RGBA, BY_IA = 2, 3

# format, size, palette's kind, the modes' lower word, the blend color's alpha, how
FORMATS = [(f, s, lut, compared, 0x80, "") for f, s, lut in (
    (RGBA, 2, 0), (CI, 0, BY_RGBA), (CI, 1, BY_RGBA), (CI, 0, BY_IA), (CI, 1, BY_IA), (IA, 2, 0),
    (IA, 1, BY_RGBA), (I, 1, BY_IA), (I, 0, BY_RGBA)) for compared in (0, 1)]
FORMATS += [(f, s, lut, 0, 0x80, how) for f, s, lut in ((RGBA, 2, 0), (CI, 1, BY_RGBA), (CI, 0, BY_RGBA))
            for how in ("wrapped", "mirrored", "from the middle", "upwards", "twice as high", "from half a texel")]
COMPARED = [(f, s, lut, modes, alpha, "") for modes, alpha in (
    (1, 0), (1, 255), (0x2001, 0x80), (0x1001, 0x80), (0x3001, 0x80), (0x4001, 0), (0x4001, 0x80), (3, 0x80),
    (0x2000, 0x80), (0x3000, 0x80), (0x5000, 0x80)) for f, s, lut in ((RGBA, 2, 0), (CI, 1, BY_RGBA))]
# the cycle type and the palette's kind of each of a texture's six
TURNS = [(COPY, BY_IA), (ONE_CYCLE, BY_IA), (COPY, BY_RGBA), (ONE_CYCLE, BY_RGBA), (ONE_CYCLE, BY_IA), (COPY, BY_IA)]
TEXTURES = [(IA, 2), (CI, 1), (CI, 0)]


def settile(fmt, size, line, tmem, tile, pal=0, how=0):
    return [0x35000000 | fmt << 21 | size << 19 | line << 9 | tmem, tile << 24 | pal << 20 | how]


def start():
    out = [0x2d000000, 0x005003c0, 0x2f300000, 0, 0x3f10013f, IMAGE, 0x37000000, 0x18c718c7, 0x364fc3bc, 0] + SYNC
    out += encode([[15, 15, 31, 1], [7, 7, 7, 1]] * 2)
    return out + [0x3d100000, PALETTE & 0x1fffffff] + settile(0, 0, 0, 256, 5) + SYNC + [0x30000000, 5 << 24 | 255 * 4 << 12] + SYNC


def load(fmt, size, how=0):
    """by tile 6, as 16 bits, and tile 0 to draw it by"""
    line = ((SIZE << size) >> 1) // 8
    out = SYNC + [0x3d100000 | (line * 4 - 1), TEXELS & 0x1fffffff] + settile(0, 2, line, 0, 6) + SYNC
    out += [0x34000000, 6 << 24 | (line * 4 - 1) * 4 << 12 | (SIZE - 1) * 4] + SYNC
    out += settile(fmt, size, line, 0, 0, 3 if size == 0 else 0, how)
    return out + [0x32000000, (SIZE - 1) * 4 << 12 | (SIZE - 1) * 4]


def at(n, across):
    return n % across * (SIZE + 2) + 8, n // across * (SIZE + 4) + 8


def rectangle(x, y, copied, st=0, down=0x400):
    """a copy's last pixel is in it, and its step is that of four"""
    last = SIZE - 1 if copied else SIZE
    return [0x24000000 | (x + last) * 4 << 12 | (y + last) * 4, x * 4 << 12 | y * 4, st, (0x1000 if copied else 0x400) << 16 | down]


def formats(cells):
    out = start()
    for n, (fmt, size, lut, modes, alpha, how) in enumerate(cells):
        out += load(fmt, size, {"wrapped": 3 << 14 | 3 << 4, "mirrored": 1 << 18 | 1 << 8 | 3 << 14 | 3 << 4,
                                "from the middle": 4 << 14 | 4 << 4}.get(how, 0))
        out += [0x39000000, alpha, 0x2f200000 | lut << 14, modes]
        out += rectangle(*at(n, 16), True, {"from the middle": 8 * 32 << 16, "upwards": (SIZE - 1) * 32,
                                            "from half a texel": 16 << 16 | 16}.get(how, 0),
                         {"upwards": 0x10000 - 0x400, "twice as high": 0x200}.get(how, 0x400))
    return out + SYNC + [0x29000000, 0]


def turns():
    out = start()
    for k, (fmt, size) in enumerate(TEXTURES):
        out += load(fmt, size)
        for n, (cycles, lut) in enumerate(TURNS):
            out += SYNC + [0x2f000000 | cycles << 20 | 6 << 9 | (lut if size < 2 else 0) << 14, 0]
            out += rectangle(*at(k * len(TURNS) + n, 16), cycles == COPY)
    return out + SYNC + [0x29000000, 0]


def name(cell):
    fmt, size, lut, modes, alpha, how = cell
    return "%s%d%s%s%s" % (NAMES[fmt], 4 << size, {0: "", BY_RGBA: " by RGBA", BY_IA: " by IA"}[lut],
                           " modes %x, alpha %x" % (modes, alpha) if modes else "", " " + how if how else "")


LISTS = [(formats(FORMATS), [name(c) for c in FORMATS]), (formats(COMPARED), [name(c) for c in COMPARED]),
         (turns(), ["%s%d, turn %d" % (NAMES[f], 4 << s, n + 1) for f, s in TEXTURES for n in range(len(TURNS))])]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--gl")
    ap.add_argument("--vk")
    a = ap.parse_args()
    cpu_fpu.VI = [0x3302] + list(cpu_fpu.VI[1:])                             # (as it is in the frame buffer)
    runs = [("sw", a.host, "angrylion", [])]
    runs += [(api, host, gfx, options) for api, host in (("gl", a.gl), ("vk", a.vk)) if host
             for gfx, options in (("gliden64", []), ("glide64", []), ("gln64", []),
                                  ("rice", ["parallel-n64-rice-API=" + {"gl": "opengl", "vk": "vulkan"}[api]]))]
    rnd = random.Random(5)
    data = [(TEXELS, bytes(rnd.randrange(256) for _ in range(0x800))), (PALETTE, bytes(rnd.randrange(256) for _ in range(512)))]
    failed, want = 0, [None] * len(LISTS)
    with tempfile.TemporaryDirectory() as tmp:
        roms = [os.path.join(tmp, "copies%d.z64" % k) for k in range(len(LISTS))]
        for rom, (words, _) in zip(roms, LISTS):
            cpu_fpu.image(rom, b"RDP COPIES", scene_of(words) + data, [], scene_of([])[0][0])
        for api, host, gfx, options in runs:
            wrong = []
            for which, (_, names) in enumerate(LISTS):
                got = run(host, a.core, roms[which], tmp, gfx, options)
                if isinstance(got, str):
                    wrong.append(got)
                    continue
                frame, w, h = got
                cells = []
                for n in range(len(names)):
                    x0, y0 = at(n, 16)
                    pixels = []
                    for y in range(y0 - 1, y0 + SIZE + 1):
                        for x in range(x0 - 1, x0 + SIZE + 1):
                            # angrylion's first line is the VI's own; Vulkan's images have red first
                            o = 4 * ((y + 1 if api == "sw" else y * h // 240) * w + x * w // 320)
                            pixels.append(tuple(frame[o:o + 3] if api == "vk" else frame[o:o + 3][::-1]))
                    cells.append(pixels)
                if want[which] is None:
                    want[which] = cells
                    if any(len(set(c)) < 4 for c in cells):
                        wrong.append("angrylion draws too little")
                    continue
                for n, what in enumerate(names):
                    bad = sum(any(abs(p - q) > NEAR for p, q in zip(*two)) for two in zip(cells[n], want[which][n]))
                    if bad:
                        wrong.append("%s (%d pixels)" % (what, bad))
            print("%s %-9s %s" % (api, gfx, "WRONG: " + ", ".join(wrong) if wrong else "ok"))
            failed += bool(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
