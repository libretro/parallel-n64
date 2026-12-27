#!/usr/bin/env python3
"""Texture rectangles in one and two cycles, as the RDP draws them, by every
renderer: with S across or down the screen, S and T each going up or down, point
sampled and filtered, by a step of 1, a half, 3/4 and 3/2 texels, from where a
texel starts and from its middle. Some go past the texture's edges, and wrap.
In two cycles once the second texture is drawn, and once the combined color.
Those not swapped are drawn from a texture that clamps too.

Each is drawn from an RDP list of the CPU's own, and by F3DEX's (GLideN64 knows
it by S2DEX's name here) from the same commands in a display list. The filtered
ones' lists clear the depth first, as games' do, so that the image drawn to
changes; the others only ever draw to the one image, and must be shown too.

angrylion is the reference, pixel by pixel: the VI does not filter. Point sampled
by a step of 1, all of a renderer's pixels in one of the N64's are its texel.

  rdp_flips.py --core parallel_n64_libretro.so --host ./lrhost [--gl ./lrhost_gl] [--vk ./lrhost_vk]
"""
import argparse, os, struct, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cpu_fpu  # noqa: E402
import gliden64_hle_dl as hle  # noqa: E402
from rdp_combiners import encode, run, scene_of  # noqa: E402
from rdp_copies import SYNC, TEXELS, settile, start  # noqa: E402
from s2dex_images import MICROCODES  # noqa: E402

SIZE = 32                       # of the texture and of a rectangle
HLE_TEXELS = hle.UDATA + 0x800
DEPTH = 0x300000
F3DEX = (b"RSP Gfx ucode F3DEX         1.23  Yoshitaka Yasumoto Nintendo.", 0x05777c62)
NEAR = {False: 14, True: 18}    # of 255, point sampled and filtered; a texel's step is 33
CASES = [(down, s, t, step, part) for down in (0, 1) for s in (0, 1) for t in (0, 1)
         for step in (0x400, 0x200, 0x300, 0x600) for part in (0, 16)]
ON_SCREEN = 32
CYCLES = ("one cycle", "two cycles, the second texture", "two cycles", "one cycle, clamped")
CLAMPED = 3


def texel(s, t, filtered):
    """red goes up and down across, green down; blue is in every other one if nothing filters them"""
    red, green = (4 * min(v & 15, 15 - (v & 15)) + 2 for v in (s, t))
    blue = 31 if filtered or (s ^ t) & 1 else 0
    return (red << 11 | green << 6 | blue << 1 | 1).to_bytes(2, "big")


def at(n):
    return n % 8 * 36 + 16, n // 8 * 36 + 16


def scene(cycles, filtered, cases):
    out = start()
    if cycles == 2:
        out += encode([[15, 15, 31, 1], [7, 7, 7, 1], [15, 15, 31, 0], [7, 7, 7, 0]])
    last = (SIZE - 1) * 4 << 12 | (SIZE - 1) * 4
    out += [0x3d100000 | (SIZE - 1), TEXELS & 0x1fffffff] + settile(0, 2, 8, 0, 6) + SYNC
    out += [0x34000000, 6 << 24 | last] + SYNC
    for tile in (0, 1):
        out += settile(0, 2, 8, 0, tile, 0, 1 << 19 | 1 << 9 if cycles == CLAMPED else 5 << 14 | 5 << 4) + [0x32000000, tile << 24 | last]
    out += SYNC + [0x2f000000 | (cycles in (1, 2)) << 20 | filtered << 13 | 6 << 9 | 0xf0, 0]
    for n, (down, back_s, back_t, step, part) in enumerate(cases):
        x, y = at(n)
        s, t = ((23 if back else 4) * 32 + part for back in (back_s, back_t))
        ds, dt = ((-step if back else step) & 0xffff for back in (back_s, back_t))
        out += [(0x24 + down) << 24 | (x + SIZE) * 4 << 12 | (y + SIZE) * 4, x * 4 << 12 | y * 4, s << 16 | t, ds << 16 | dt]
    return out + SYNC + [0x29000000, 0]


def display_list(words, depth):
    out, words = [0xfe000000, DEPTH, 0xff10013f, DEPTH, 0xe7000000, 0] if depth else [], iter(words)
    for word in words:
        second, op = next(words), word >> 24
        if op == 0x29:
            break
        out += [word | 0xc0000000, {0x3f: hle.FB, 0x3d: HLE_TEXELS}.get(op, second)]
        if op in (0x24, 0x25):
            out += [0xb4000000, next(words), 0xb3000000, next(words)]
    return out + [0xe9000000, 0, 0xb8000000, 0]


def cartridge(path, words, texels, microcode, depth=False):
    """@microcode: of a display list, None for the RDP's own"""
    if microcode is None:
        cpu_fpu.image(path, b"RDP FLIPS", scene_of(words) + [(TEXELS, texels)], [], scene_of([])[0][0])
        return
    name, first = microcode
    words = display_list(words, depth)
    hle.cartridge(path, False, "RDP FLIPS", control=0x3302, areas={
        hle.DL: struct.pack(">%dI" % len(words), *words),
        hle.UCODE: struct.pack(">I", first).ljust(0x1000, b"\0"),
        hle.UDATA: (b"\0" * 0x40 + name + b"\0").ljust(0x800, b"\0"), HLE_TEXELS: texels})


def draw(host, core, rom, tmp, api, gfx, options, listed):
    """the frame, its width and height, or what went wrong"""
    if not listed:
        return run(host, core, rom, tmp, gfx, options)
    try:
        frame = hle.run(os.path.abspath(host), os.path.abspath(core), rom, tmp, "vulkan" if api == "vk" else "opengl",
                        gfx, options=options)
    except RuntimeError as e:
        return str(e)
    return frame, 640, len(frame) // (4 * 640)


def cells(got, api, filtered, cases):
    """each rectangle's pixels, as lists of colours a renderer's may not differ in:
    of its several to one, all if point sampled by a step of 1, their average filtered"""
    frame, w, h = got
    k = w // 320
    out = []
    for n, case in enumerate(cases):
        x0, y0 = at(n)
        pixels = []
        for y in range(y0, y0 + SIZE):
            for x in range(x0, x0 + SIZE):
                if api == "sw":                          # its first line is the VI's own
                    offsets = [4 * ((y + 1) * w + x * k)]
                else:
                    offsets = [4 * ((y * k + j) * w + x * k + i) for j in range(k) for i in range(k)]
                    if not filtered and case[3] != 0x400:
                        offsets = offsets[:1]
                colours = [frame[o:o + 3] if api == "vk" else frame[o:o + 3][::-1] for o in offsets]
                if filtered:
                    colours = [[sum(c) / len(colours) for c in zip(*colours)]]
                pixels.append(colours)
        out.append(pixels)
    return out


def name(case):
    down, back_s, back_t, step, part = case
    return "S %s%s T%s step %.2f%s" % ("down" if down else "across", " back" if back_s else "", " back" if back_t else "",
                                      step / 1024.0, " from a middle" if part else "")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--gl")
    ap.add_argument("--vk")
    a = ap.parse_args()
    cpu_fpu.VI = [0x3302] + list(cpu_fpu.VI[1:])         # (as it is in the frame buffer)
    runs = [("sw", a.host, "angrylion", [])]
    runs += [(api, host, gfx, options) for api, host in (("gl", a.gl), ("vk", a.vk)) if host
             for gfx, options in (("gliden64", []), ("glide64", []), ("gln64", []),
                                  ("rice", ["parallel-n64-rice-API=" + {"gl": "opengl", "vk": "vulkan"}[api]]))]
    texels = [b"".join(texel(s, t, filtered) for t in range(SIZE) for s in range(SIZE)) for filtered in (False, True)]
    scenes = [(cycles, filtered, k) for cycles in range(3) for filtered in (False, True) for k in range(0, len(CASES), ON_SCREEN)]
    scenes += [(CLAMPED, filtered, 0) for filtered in (False, True)]
    want, failed = {}, 0
    with tempfile.TemporaryDirectory() as tmp:
        roms = {}
        for which in scenes:
            words = scene(which[0], which[1], CASES[which[2]:which[2] + ON_SCREEN])
            for kind, microcode in (("rdp", None), ("f3dex", F3DEX), ("s2dex", MICROCODES[0])):
                roms[which, kind] = os.path.join(tmp, "%s%d%d%d.z64" % ((kind,) + which))
                cartridge(roms[which, kind], words, texels[which[1]], microcode, which[1])
        for api, host, gfx, options in runs:
            for listed in (False, True):
                kind = "rdp" if not listed else "s2dex" if gfx == "gliden64" else "f3dex"
                wrong = []
                for which in scenes:
                    cycles, filtered, k = which
                    cases = CASES[k:k + ON_SCREEN]
                    got = draw(host, a.core, roms[which, kind], tmp, api, gfx, options, listed)
                    if isinstance(got, str):
                        wrong.append(got)
                        continue
                    drawn = cells(got, api, filtered, cases)
                    if gfx == "angrylion":
                        if any(len(set(tuple(p[0]) for p in c)) < 32 for c in drawn):
                            wrong.append("angrylion draws too little")
                        want.setdefault(which, drawn)
                    for case, mine, its in zip(cases, drawn, want[which]):
                        bad = sum(any(abs(p - q) > NEAR[filtered] for colour in colours for p, q in zip(colour, one[0]))
                                  for colours, one in zip(mine, its))
                        if bad:
                            wrong.append("%s, %s, %s (%d pixels)" % (name(case), "filtered" if filtered else "point sampled",
                                                                     CYCLES[cycles], bad))
                print("%s %-9s %-12s %s" % (api, gfx, "display list" if listed else "RDP list",
                                            "WRONG: %d: %s" % (len(wrong), "; ".join(wrong[:3])) if wrong else "ok"))
                failed += bool(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
