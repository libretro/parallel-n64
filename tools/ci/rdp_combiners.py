#!/usr/bin/env python3
"""Combiners at random, drawn by every renderer as the RDP draws them.

One RDP list, the CPU's own, draws a cell for each of some hundreds: one cycle
or two, every input the colour and the alpha have, the texels of two tiles, the
shade, the key's and the conversion's constants, both LOD fractions. Half of
the cells show the colour, half the alpha, which blends white over black. Only
those are taken whose every step stays between 0 and 1, where nothing wraps or
is clamped, and that take nothing a pixel has from the one before it.

What each must give is worked out here, and by angrylion, which must agree.

Then a YUV texture through (TEXEL0 - K4) * K5 + TEXEL0, as games show video: the
texture unit's matrix and the combiner's two constants together. (Not with
GLideN64 and glN64, which take a YUV tile loaded by LoadTile apart otherwise.)

  rdp_combiners.py --core parallel_n64_libretro.so --host ./lrhost [--gl ./lrhost_gl] [--vk ./lrhost_vk]
"""
import argparse, collections, os, random, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cpu_run_length import CPUS, beq  # noqa: E402
from cpu_fpu import image, words  # noqa: E402
from cpu_bus import CODE  # noqa: E402
from rdp_frames import DPC, IMAGE, LIST, kick, li, sw, ori, T0, T1  # noqa: E402
from rdp_lists import triangle  # noqa: E402

CELL, ACROSS, DOWN = 10, 32, 24
NEAR = 20           # of 255: the image has five bits a colour, the blender's alpha too
TEXELS = 0x80160000
# each r g b a, of 255
TEXEL0, TEXEL1 = (189, 66, 123, 255), (82, 206, 41, 255)
PRIM, SHADE, ENV = (230, 120, 60, 150), (50, 160, 220, 200), (110, 30, 180, 90)
CENTER, SCALE = (40, 100, 70), (200, 90, 140)
K4, K5, PRIM_LOD = 60, 120, 170

grey = lambda v: (v, v, v)
COMMON = {1: "TEXEL0", 2: "TEXEL1", 3: "PRIM", 4: "SHADE", 5: "ENV"}
merged = lambda a, b: dict(list(a.items()) + list(b.items()))
RGB = [merged(COMMON, {0: "COMBINED", 6: "1", 7: "NOISE"}), merged(COMMON, {0: "COMBINED", 6: "CENTER", 7: "K4"}),
       merged(COMMON, {0: "COMBINED", 6: "SCALE", 7: "COMBINED_ALPHA", 8: "TEXEL0_ALPHA", 9: "TEXEL1_ALPHA", 10: "PRIM_ALPHA",
                       11: "SHADE_ALPHA", 12: "ENV_ALPHA", 13: "LOD_FRACTION", 14: "PRIM_LOD_FRAC", 15: "K5"}),
       merged(COMMON, {0: "COMBINED", 6: "1"})]
ALPHA = [merged(COMMON, {0: "COMBINED", 6: "1"})] * 2 + [merged(COMMON, {0: "LOD_FRACTION", 6: "PRIM_LOD_FRAC"})] + [
    merged(COMMON, {0: "COMBINED", 6: "1"})]
WIDTHS = (16, 16, 32, 8)


def value(name, before, second, alpha):
    """an input, as three (the alpha's as one, three times)"""
    if name in ("TEXEL0", "TEXEL1", "TEXEL0_ALPHA", "TEXEL1_ALPHA"):
        # (the second cycle's are swapped)
        v = (TEXEL0, TEXEL1)[(name[5] == "1") != second]
    elif name.startswith("COMBINED"):
        v = before
    else:
        v = {"PRIM": PRIM, "SHADE": SHADE, "ENV": ENV}.get(name.split("_")[0])
        if name in ("PRIM_LOD_FRAC", "LOD_FRACTION", "K4", "K5", "1", "0"):
            v = grey({"PRIM_LOD_FRAC": PRIM_LOD, "K4": K4, "K5": K5, "0": 0}.get(name, 255)) + (0,)
            if alpha:
                return v[:3]
        if name in ("CENTER", "SCALE"):
            v = (CENTER if name == "CENTER" else SCALE) + (0,)
    return grey(v[3]) if alpha or name.endswith("_ALPHA") else v[:3]


def evaluate(mux, two):
    """the colour and alpha @mux gives, or None: it wraps, clamps, or takes what is not known"""
    before = None
    for cycle in ((0, 1) if two else (1,)):
        out = []
        for alpha in (False, True):
            names = [(ALPHA if alpha else RGB)[s].get(v, "0") for s, v in enumerate(mux[2 * cycle + alpha])]
            if "NOISE" in names or before is None and any(n.startswith("COMBINED") for n in names):
                return None
            # one cycle's second texel is the next pixel's first
            if not two and any(n.startswith("TEXEL1") for n in names):
                return None
            a, b, c, d = (value(n, before, two and cycle == 1, alpha) for n in names)
            r = [(a[k] - b[k]) * c[k] / 255.0 + d[k] for k in range(3)]
            if min(r) < 2 or max(r) > 253:
                return None
            out.append(r)
        before = tuple(out[0]) + (out[1][0],)
    return before


def encode(mux):
    (a0, b0, c0, d0), (e0, f0, g0, h0), (a1, b1, c1, d1), (e1, f1, g1, h1) = mux
    return [0x3c000000 | a0 << 20 | c0 << 15 | e0 << 12 | g0 << 9 | a1 << 5 | c1,
            b0 << 28 | b1 << 24 | e1 << 21 | g1 << 18 | d0 << 15 | f0 << 12 | h0 << 9 | d1 << 6 | f1 << 3 | h1]


def pick(rnd, n):
    """@n combiners, of as many looks as there are inputs"""
    out = []
    while len(out) < n:
        two = len(out) & 1
        # a stage may be one input, or a product, as games have them
        mux = []
        for stage in range(4):
            widths = WIDTHS if not stage & 1 else (8,) * 4
            s = [rnd.randrange(w) for w in widths]
            kind = rnd.randrange(4)
            if kind == 0:
                s[2] = widths[2] - 1
            if kind == 1:
                s[1], s[3] = widths[1] - 1, 7
            if kind == 2:
                s[3] = s[1] if s[1] < 6 else 7
            mux.append(s)
        want = evaluate(mux, two)
        # not nearly black: that is what nothing drawn is
        if want and max(want[:3]) > 40 and want[3] > 40:
            out.append((mux, two, want))
    return out


def names(mux, two, alpha):
    """its equations as text"""
    out = []
    for cycle in ((0, 1) if two else (1,)):
        for part in ((False, True) if two else (alpha,)):
            t = [(ALPHA if part else RGB)[s].get(v, "0") for s, v in enumerate(mux[2 * cycle + part])]
            out.append("%s%d (%s - %s) * %s + %s" % ("alpha" if part else "color", cycle, t[0], t[1], t[2], t[3]))
    return ", ".join(out)


def scene(cells):
    shade = [SHADE[0] << 16 | SHADE[1], SHADE[2] << 16 | SHADE[3]] + [0] * 14
    out = [0x2d000000, 0x005003c0, 0x2f300000, 0, 0x3f10013f, IMAGE, 0x37000000, 0x00010001, 0x364fc3bc, 0, 0x27000000, 0]
    out += [0x3a000000 | PRIM_LOD, PRIM[0] << 24 | PRIM[1] << 16 | PRIM[2] << 8 | PRIM[3],
            0x3b000000, ENV[0] << 24 | ENV[1] << 16 | ENV[2] << 8 | ENV[3], 0x39000000, 0xffffffff,
            0x2a000000, CENTER[1] << 24 | SCALE[1] << 16 | CENTER[2] << 8 | SCALE[2], 0x2b000000, CENTER[0] << 8 | SCALE[0],
            0x2c000000, K4 << 9 | K5]
    # two tiles, 4x4 of a colour each
    for tile in (0, 1):
        out += [0x3d100003, (TEXELS & 0x1fffffff) + 64 * tile, 0x35100200 | tile * 32, tile << 24, 0x34000000, tile << 24 | 0xc00c, 0x27000000, 0]
        out += [0x35100200 | tile * 32, tile << 24 | 0x00080200 | 2 << 14 | 2 << 4, 0x32000000 | 0, tile << 24 | 0xc00c]
    for k, (mux, two, _) in enumerate(cells):
        for alpha in (0, 1):
            at = 2 * k + alpha
            x, y = at % ACROSS * CELL, at // ACROSS * CELL
            if alpha:
                modes = 0x2c184000 if two else 0x80404000   # white over black, by it
            else:
                modes = 0x0c080000 if two else 0
            out += [0x27000000, 0, 0x2f000cf0 | (1 << 20 if two else 0), modes] + encode(mux)
            # (rectangles have no shade)
            out += triangle(14, y, y + CELL, y + CELL, x, 0, x + CELL, 0, x + CELL, 0, tail=shade + [0] * 16)
    return out + [0x27000000, 0, 0x29000000, 0]


def yuv_scene():
    k0, k1, k2, k3, k4, k5 = 175, -43 & 511, -89 & 511, 222, 114, 42
    out = [0x2d000000, 0x005003c0, 0x2f300000, 0, 0x3f10013f, IMAGE, 0x37000000, 0x00010001, 0x364fc3bc, 0, 0x27000000, 0]
    out += [0x2c000000 | k0 << 13 | k1 << 4 | k2 >> 5, (k2 & 31) << 27 | k3 << 18 | k4 << 9 | k5]
    out += [0x3d300007, TEXELS & 0x1fffffff, 0x35300400, 0, 0x34000000, 0x0001c01c, 0x27000000, 0, 0x2f000000, 0]
    out += encode([[1, 7, 15, 1], [7, 7, 7, 1]] * 2)
    return out + triangle(10, 40, 72, 72, 20, 0, 52, 0, 52, 0, tail=[0, 0, 0x00080000, 0] + [0] * 12) + [0x29000000, 0]


YUV_TEXELS = bytes([100, 140, 170, 140] * 64)
YUV_WANT = (209, 121, 87)


def scene_of(data):
    """what to put in RDRAM: a program that sends the list, and it"""
    code = li(T0, DPC) + [ori(T1, 0, 1), sw(T1, 0xc, T0)] + kick(LIST, LIST + 4 * len(data)) + [beq(0, 0, -1), 0]
    return [(CODE, words(code)), (LIST, words(data))]


def run(host, core, rom, tmp, gfx, options):
    """the last frame, its width and height, or why there is none"""
    for f in os.listdir(tmp):
        if ".raw" in f:
            os.remove(os.path.join(tmp, f))
    p = subprocess.run([os.path.abspath(host), os.path.abspath(core), rom, "12", "parallel-n64-gfxplugin=" + gfx,
                        "parallel-n64-rspplugin=cxd4", "parallel-n64-cpucore=" + CPUS[-1]] + options,
                       env=dict(os.environ, EGL_PLATFORM="surfaceless", LRHOST_SYSTEM_DIR=tmp, LRHOST_DUMPDIR=tmp,
                                LRHOST_DUMP_FROM="1", LRHOST_DUMP_TO="12"),
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
    frames = sorted(f for f in os.listdir(tmp) if f.endswith(".raw"))
    if p.returncode or not frames:
        return "exit %d, %d frames" % (p.returncode, len(frames))
    with open(os.path.join(tmp, frames[-1]), "rb") as f:
        frame = f.read()
    with open(os.path.join(tmp, frames[-1] + ".size")) as f:
        w, h = (int(v) for v in f.read().split())
    return frame, w, h


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--gl")
    ap.add_argument("--vk")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--show", type=int, default=3, help="how many wrong ones to write out")
    a = ap.parse_args()
    cells = pick(random.Random(a.seed), ACROSS * DOWN // 2)
    data = scene(cells)
    texel = lambda c: (c[0] >> 3) << 11 | (c[1] >> 3) << 6 | (c[2] >> 3) << 1 | 1
    texels = b"".join((texel(c).to_bytes(2, "big") * 32) for c in (TEXEL0, TEXEL1))
    runs = [("sw", a.host, "angrylion", [])] + ([("vk", a.vk, "parallel", [])] if a.vk else [])
    runs += [(api, host, gfx, options) for api, host in (("gl", a.gl), ("vk", a.vk)) if host
             for gfx, options in (("gliden64", []), ("glide64", []), ("gln64", []),
                                  ("rice", ["parallel-n64-rice-API=" + {"gl": "opengl", "vk": "vulkan"}[api]]))]
    yuv = scene_of(yuv_scene())
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        rom, video = os.path.join(tmp, "combiners.z64"), os.path.join(tmp, "yuv.z64")
        image(rom, b"RDP COMBINERS", scene_of(data) + [(TEXELS, texels)], [], CODE)
        image(video, b"RDP YUV", yuv + [(TEXELS, YUV_TEXELS)], [], CODE)
        for api, host, gfx, options in runs:
            def pixel(x, y):
                at = 4 * (y * h // 240 * w + x * w // 320)
                # Vulkan's images have red first
                return frame[at:at + 3] if api == "vk" else frame[at:at + 3][::-1]

            if gfx not in ("gliden64", "gln64"):
                got = run(host, a.core, video, tmp, gfx, options)
                if not isinstance(got, str):
                    frame, w, h = got
                    got = tuple(pixel(36, 56))
                ok = not isinstance(got, str) and all(abs(g - n) <= 8 for g, n in zip(got, YUV_WANT))
                print("%s %-9s YUV: %s" % (api, gfx, "ok" if ok else "%s, not %s" % (got, YUV_WANT)))
                failed += not ok
            got = run(host, a.core, rom, tmp, gfx, options)
            if isinstance(got, str):
                print("%s %-9s %s" % (api, gfx, got))
                failed += 1
                continue
            frame, w, h = got
            wrong, inputs = [], collections.Counter()
            for k, (mux, two, want) in enumerate(cells):
                for alpha in (0, 1):
                    x, y = (2 * k + alpha) % ACROSS * CELL + CELL // 2, (2 * k + alpha) // ACROSS * CELL + CELL // 2
                    got = pixel(x, y)
                    need = grey(want[3]) if alpha else want[:3]
                    if any(abs(g - n) > NEAR for g, n in zip(got, need)):
                        wrong.append("%s cycle%s: %s: %s, not %s" % (("one", "two")[two], "s" * two, names(mux, two, alpha),
                                     tuple(got), tuple(int(n) for n in need)))
                        used = names(mux, two, alpha)
                        inputs.update({n for n in used.replace("(", " ").replace(")", " ").replace(",", " ").split()
                                       if n.isupper() or n[:1] == "K"} | {"two" if two else "one"})
            print("%s %-9s %s" % (api, gfx, "%d of %d WRONG" % (len(wrong), 2 * len(cells)) if wrong else "ok"))
            for line in wrong[:a.show]:
                print("     " + line)
            if wrong and a.show:
                print("     in them: " + ", ".join("%s %d" % kv for kv in inputs.most_common(12)))
            failed += bool(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
