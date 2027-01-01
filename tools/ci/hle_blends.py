#!/usr/bin/env python3
"""The render modes of the N64's gbi.h, by every renderer.

A cell of each, of a primitive color with one of four alphas, over a color
that is there: in one cycle, and in two with the first a pass, or the fog's by
the shade's alpha or by its own. The picture's coverage is whole. A decal is
drawn on a surface that has its depth. A few are rectangles too. angrylion is the reference, by a pixel
of both of each cell's triangles. (A dithered alpha compare is by chance but
of all and of nothing.)

  hle_blends.py --core parallel_n64_libretro.so --host ./lrhost [--gl ./lrhost_gl] [--vk ./lrhost_vk]
"""
import argparse, os, struct, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_hle_dl as hle  # noqa: E402
from hle_triangles import F3DEX2, load, square  # noqa: E402

VERTICES, LIST, DEPTH = hle.UDATA + 0x800, hle.UDATA + 0x6000, 0x380000
NEAR = 14                           # of 255
SYNC = [0xE7000000, 0]

AA, ZC, ZU, IR, CLR = 0x8, 0x10, 0x20, 0x40, 0x80
CLAMP, WRAP, FULL, SAVE = 0, 0x100, 0x200, 0x300
OPA, INTER, XLU, DEC = 0, 0x400, 0x800, 0xC00
XA, SEL, FORCE, DITHER = 0x1000, 0x2000, 0x4000, 3
# the last cycle's P, A, M and B
MEM, LEFT, PASS = (0, 0, 1, 1), (0, 0, 1, 0), (0, 3, 0, 2)
MODES = {
    "AA_ZB_OPA_SURF": (AA | ZC | ZU | IR | CLAMP | OPA | SEL, MEM), "RA_ZB_OPA_SURF": (AA | ZC | ZU | CLAMP | OPA | SEL, MEM),
    "AA_ZB_XLU_SURF": (AA | ZC | IR | WRAP | CLR | FORCE | XLU, LEFT), "AA_ZB_OPA_DECAL": (AA | ZC | IR | WRAP | SEL | DEC, MEM),
    "RA_ZB_OPA_DECAL": (AA | ZC | WRAP | SEL | DEC, MEM), "AA_ZB_XLU_DECAL": (AA | ZC | IR | WRAP | CLR | FORCE | DEC, LEFT),
    "AA_ZB_OPA_INTER": (AA | ZC | ZU | IR | CLAMP | SEL | INTER, MEM), "RA_ZB_OPA_INTER": (AA | ZC | ZU | CLAMP | SEL | INTER, MEM),
    "AA_ZB_XLU_INTER": (AA | ZC | IR | WRAP | CLR | FORCE | INTER, LEFT), "AA_ZB_XLU_LINE": (AA | ZC | IR | CLAMP | XA | SEL | FORCE | XLU, LEFT),
    "AA_ZB_DEC_LINE": (AA | ZC | IR | SAVE | XA | SEL | FORCE | DEC, LEFT), "AA_ZB_TEX_EDGE": (AA | ZC | ZU | IR | CLAMP | XA | SEL | OPA, MEM),
    "AA_ZB_TEX_INTER": (AA | ZC | ZU | IR | CLAMP | XA | SEL | INTER, MEM), "AA_ZB_SUB_SURF": (AA | ZC | ZU | IR | FULL | SEL | OPA, MEM),
    "AA_ZB_PCL_SURF": (AA | ZC | ZU | IR | CLAMP | OPA | DITHER, LEFT), "AA_ZB_OPA_TERR": (AA | ZC | ZU | IR | CLAMP | SEL | OPA, LEFT),
    "AA_ZB_TEX_TERR": (AA | ZC | ZU | IR | CLAMP | XA | SEL | OPA, LEFT), "AA_ZB_SUB_TERR": (AA | ZC | ZU | IR | FULL | SEL | OPA, LEFT),
    "AA_OPA_SURF": (AA | IR | CLAMP | SEL, MEM), "RA_OPA_SURF": (AA | CLAMP | SEL, MEM), "AA_XLU_SURF": (AA | IR | WRAP | CLR | FORCE, LEFT),
    "AA_XLU_LINE": (AA | IR | CLAMP | XA | SEL | FORCE, LEFT), "AA_DEC_LINE": (AA | IR | FULL | XA | SEL | FORCE, LEFT),
    "AA_TEX_EDGE": (AA | IR | CLAMP | XA | SEL, MEM), "AA_SUB_SURF": (AA | IR | FULL | SEL, MEM), "AA_PCL_SURF": (AA | IR | CLAMP | DITHER, LEFT),
    "AA_OPA_TERR": (AA | IR | CLAMP | SEL, LEFT), "AA_TEX_TERR": (AA | IR | CLAMP | XA | SEL, LEFT), "AA_SUB_TERR": (AA | IR | FULL | SEL, LEFT),
    "ZB_OPA_SURF": (ZC | ZU | FULL | SEL | OPA, MEM), "ZB_XLU_SURF": (ZC | IR | FULL | FORCE | XLU, LEFT), "ZB_OPA_DECAL": (ZC | FULL | SEL | DEC, MEM),
    "ZB_XLU_DECAL": (ZC | IR | FULL | FORCE | DEC, LEFT), "ZB_CLD_SURF": (ZC | IR | SAVE | FORCE | XLU, LEFT),
    "ZB_OVL_SURF": (ZC | IR | SAVE | FORCE | DEC, LEFT), "ZB_PCL_SURF": (ZC | ZU | FULL | OPA | DITHER, PASS), "OPA_SURF": (CLAMP | FORCE, PASS),
    "XLU_SURF": (IR | FULL | FORCE, LEFT), "TEX_EDGE": (AA | CLAMP | XA | SEL | FORCE, PASS), "CLD_SURF": (IR | SAVE | FORCE, LEFT),
    "PCL_SURF": (FULL | FORCE | DITHER, PASS), "ADD": (IR | SAVE | FORCE, (0, 1, 1, 2)), "NOOP": (0, (0, 0, 0, 0)),
    # and games' own: opaque and forced with a depth, and an alpha of all of it not selected
    "forced, depth": (ZC | ZU | FORCE | OPA, PASS), "unforced, left": (ZC | ZU | OPA, LEFT), "unforced": (IR, LEFT), "unforced, memory": (IR, MEM)}
# and as a rectangle, which has no shade
RECTANGLES = ("OPA_SURF", "XLU_SURF", "ADD")
MODES.update({"rectangle " + name: MODES[name] for name in RECTANGLES})
FIRST = {"one cycle": None, "a pass first": PASS, "fog by shade first": (3, 2, 0, 0), "fog first": (3, 1, 0, 0)}
# glN64 and Rice move a color once, by the shade's alpha or by the draw's. (And
# a GPU's edge is at half of the alpha, as the VI does not soften it.)
ONCE = ("gln64", "rice")
ALPHAS = (255, 160, 70, 0)
WIDE, HIGH, ACROSS = 14, 12, 22


def cells():
    n = 0
    for name in MODES:
        for alpha in ALPHAS:
            if (MODES[name][0] & 3) != DITHER or alpha in (0, 255):
                yield name, alpha, 6 + n % ACROSS * WIDE, 12 + n // ACROSS * HIGH
                n += 1


def cartridge(path, first):
    vertices, words = b"", []

    def corners(x0, y0, x1, y1, alpha):
        nonlocal vertices
        at = VERTICES + len(vertices)
        for x, y in ((x0, y0), (x1, y0), (x1, y1), (x0, y1)):
            vertices += struct.pack(">hhhHhhBBBB", x - 160, 120 - y, 0, 0, 0, 0, 200, 200, 200, alpha)
        words.extend(load(True, at, 4, 0) + square(True, 0))

    def fill(address, colour):
        words.extend(SYNC + [0xFF10013F, address, 0xED000000, 1280 << 12 | 960, 0xEF300000, 0, 0xF7000000, colour, 0xF64FC3BC, 0])

    words += [0xFE000000, DEPTH]
    fill(DEPTH, 0xFFFCFFFC)
    # (the 16 bits of the color have the coverage's upper bit: whole)
    fill(hle.FB, 0x20E920E9)
    words += SYNC + [0xDC080008, hle.VP, 0xDA380007, hle.MTX, 0xDA380003, hle.MTX + 64, 0xDB0E0000, 0xFFFF, 0xD9000000, 0x200005]
    words += [0xF8000000, 0x20C040A0]                   # the fog's color
    for name, alpha, x, y in cells():
        low, last = MODES[name]
        x1, y1 = x + WIDE - 2, y + HIGH - 2
        if low & DEC == DEC and low & ZC:
            words += SYNC + [0xEF000CF0, 0x0F0A4000 | ZC | ZU, 0xFCFFFFFF, 0xFFFDF6FB, 0xFA000000, 0x306090FF]
            corners(x, y, x1, y1, 255)
        modes = [first or last, last]
        blender = sum(v << shift for (p, a, m, b), at in zip(modes, (2, 0)) for v, shift in ((p, 12 + at), (a, 8 + at), (m, 4 + at), (b, at)))
        words += SYNC + [0xEF000CF0 | (0x100000 if first else 0), blender << 16 | low]
        # the primitive's color and alpha; of two cycles the second passes it on
        words += [0xFCFFFFFF, 0xFFFDF638 if first else 0xFFFDF6FB, 0xFA000000, 0xE0A03000 | alpha]
        # (the shade's alpha is a quarter of fog)
        if name.startswith("rectangle"):
            words += [0xF6000000 | x1 << 14 | y1 << 2, x << 14 | y << 2]
        else:
            corners(x, y, x1, y1, 64)
    words += SYNC + [0xE9000000, 0, 0xDF000000, 0]
    assert len(vertices) <= LIST - VERTICES
    name, code = F3DEX2
    hle.cartridge(path, False, "HLE BLENDS", control=0x3302, areas={
        hle.DL: struct.pack(">4I", 0xDE010000, LIST, 0xDF000000, 0),
        hle.UCODE: struct.pack(">I", code).ljust(0x1000, b"\0"),
        hle.UDATA: (b"\0" * 0x40 + name + b"\0").ljust(0x800, b"\0"),
        VERTICES: vertices.ljust(LIST - VERTICES, b"\0") + struct.pack(">%dI" % len(words), *words)})


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--gl")
    ap.add_argument("--vk")
    ap.add_argument("--only", help="these renderers alone, by commas")
    ap.add_argument("--keep", help="a directory for the pictures")
    ap.add_argument("--all", action="store_true", help="every cell that is wrong")
    a = ap.parse_args()
    runs = [("sw", a.host, "angrylion", [])]
    runs += [(api, host, gfx, options) for api, host in (("gl", a.gl), ("vk", a.vk)) if host
             for gfx, options in (("gliden64", []), ("glide64", []), ("gln64", []),
                                  ("rice", ["parallel-n64-rice-API=" + {"gl": "opengl", "vk": "vulkan"}[api]]))
             if not a.only or gfx in a.only.split(",")]
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        for k, (what, first) in enumerate(FIRST.items()):
            rom, want = os.path.join(tmp, "blends%d.z64" % k), None
            cartridge(rom, first)
            for api, host, gfx, options in runs:
                wrong = []
                try:
                    frame = hle.run(os.path.abspath(host), os.path.abspath(a.core), rom, tmp,
                                    "vulkan" if api == "vk" else "opengl", gfx, options=options)
                    if a.keep:
                        with open(os.path.join(a.keep, "%s_%s%d.raw" % (api, gfx, k)), "wb") as f:
                            f.write(frame)
                    h, got = len(frame) // (4 * 640), []

                    def colour(x, y):
                        o = 4 * (y * h // 240 * 640 + x * 2)
                        return tuple(frame[o:o + 3] if api == "vk" else frame[o:o + 3][::-1])
                    for name, _, x, y in cells():
                        for dx, dy in ((3, HIGH - 4), (WIDE - 5, 2)):
                            if MODES[name][0] & 3 == DITHER:
                                # what most of it is
                                all_of = [colour(x + i, y + j) for i in range(2, WIDE - 4) for j in range(2, HIGH - 4)]
                                got.append(max(set(all_of), key=all_of.count))
                            else:
                                got.append(colour(x + dx, y + dy))
                    if want is None:
                        want = got
                        if len(set(want)) < 5:
                            wrong.append("angrylion draws too little")
                    for i, (name, alpha, _, _) in enumerate(cells()):
                        if gfx in ONCE and first == FIRST["fog by shade first"] and name.endswith("ADD"):
                            continue
                        low, last = MODES[name]
                        # less than half of an edge: as the next cell, of none.
                        # (GLideN64 looks at how sharp it is)
                        k = i
                        if gfx not in ("angrylion", "gliden64") and alpha == 70 and low & XA and low & 8 and not (low & FORCE and last == LEFT):
                            k += 1
                        if any(max(abs(p - q) for p, q in zip(got[2 * i + j], want[2 * k + j])) > NEAR for j in (0, 1)):
                            wrong.append("%s of %d is %02x%02x%02x, not %02x%02x%02x" % ((name, alpha) + got[2 * i] + want[2 * k]))
                except RuntimeError as e:
                    wrong.append(str(e))
                print("%s %-9s %-18s %s" % (api, gfx, what, "WRONG: %d: %s" % (len(wrong), "; ".join(wrong[:None if a.all else 6])) if wrong else "ok"))
                failed += bool(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
