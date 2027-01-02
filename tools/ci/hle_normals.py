#!/usr/bin/env python3
"""What a display list makes of normals, and what it leaves drawn, by every
renderer.

Squares of one normal each, lit, and with the texture coordinates made of it
(spherical and linear; by the LookAt that is in the microcode's data and by one
the list loads; with the tile's origin moved), through matrices that turn, and
that make one side longer than another. The normals are not all of one length.
Then texture rectangles that go no step through a texture: of the primitive's
color, before any texture is loaded and blended over another, and of one texel.
Then squares that are farther in each frame than in the one before, the depth
cleared between them, after something drawn by a smaller scissor. Then a square
before the depth is cleared and one after, both in the one picture there is.

By F3DEX and by F3DEX2. angrylion is the reference, by the middle of each.

  hle_normals.py --core parallel_n64_libretro.so --host ./lrhost [--gl ./lrhost_gl] [--vk ./lrhost_vk]
"""
import argparse, math, os, struct, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_hle_dl as hle  # noqa: E402
from hle_triangles import F3DEX, F3DEX2, FIRST, SECOND, DEPTH, corners_of, load, square  # noqa: E402

VERTICES = hle.UDATA + 0x800
THINGS = VERTICES + 0x1000          # lights, LookAts, then the matrices
MATRICES = THINGS + 0x100
LIST = MATRICES + 0x800
NEAR = 12                           # of 255
SIZE = 30
SYNC = [0xE7000000, 0]


def turned(a, b, scale):
    """by @a about y, then @b about x, each side first made longer by @scale's"""
    ca, sa, cb, sb = math.cos(a), math.sin(a), math.cos(b), math.sin(b)
    rows = [[ca, sa * sb, -sa * cb], [0, cb, sb], [sa, -ca * sb, ca * cb]]
    return [[v * k for v in row] for row, k in zip(rows, scale)]


PLACES = [("turned", turned(0.5, 0.3, (1 / 16, 1 / 16, 1 / 16))), ("longer one way", turned(0.6, 0.2, (1 / 16, 1 / 16, 3 / 16))),
          ("longer another", turned(-0.4, 0.5, (1 / 32, 1 / 8, 1 / 16)))]
NORMALS = [(0, 0, 127), (0, 0, 80), (70, 70, 70), (100, -40, 60)]
LIT, SPHERE, LINEAR = 0x20004, 0x60004, 0xE0004
# (what, geometry, LookAt loaded, matrix, normal, the tile's origin); no LookAt before one is loaded
CELLS = [("lit", LIT, 0, m, n, 0) for m in range(3) for n in range(4)]
CELLS += [(("the LookAt, " if at else "") + name, mode, at, m, n, 0) for at in (0, 1) for name, mode in (("sphere", SPHERE), ("linear", LINEAR))
          for m in range(3) for n in (1, 3)]
CELLS += [("sphere, from the tile's middle", SPHERE, 1, m, 3, 8) for m in range(2)]
LIGHTS = [((200, 60, 20), (90, 40, 80)), ((20, 80, 160), (-80, 90, 30))]
AMBIENT = (20, 30, 25)
LOOKAT = ((120, 20, -30), (-20, 100, 70))


def place(n):
    return n % 8 * 37 + 14, n // 8 * 37 + 14


def light(colour, direction):
    return struct.pack(">4B4B3bx4x", *(colour + (0,)) * 2 + direction)


def start(ex2, geometry):
    out = [0xED000000, 0x005003C0] + SYNC + [0xFF10013F, hle.FB, 0xEF300000, 0, 0xF7000000, 0x18C718C7, 0xF64FC3BC, 0] + SYNC
    return out + ([0xDC080008, hle.VP, 0xDA380007, hle.MTX, 0xDA380003, hle.MTX + 64, 0xDB0E0000, 0xFFFF, 0xD9000000, 0x200000 | geometry] if ex2 else
                  [0x03800010, hle.VP, 0x01030040, hle.MTX, 0x01020040, hle.MTX + 64, 0xBC00000E, 0xFFFF, 0xB4000000, 0xFFFF,
                   0xB6000000, 0xFFFFFFFF, 0xB7000000, 0x200 | geometry])


def end(ex2):
    return SYNC + [0xE9000000, 0, 0xDF000000 if ex2 else 0xB8000000, 0]


def normals(ex2):
    out, vertices = start(ex2, 0), b""
    # the texture: red across, green down
    out += [0xFD10001F, hle.TEX, 0xF5101000, 0x07000000, 0xE6000000, 0, 0xF4000000, 0x0707C07C] + SYNC
    for k in range(3):
        at = THINGS + 16 * k
        out += [0xDC08060A + 0x300 * k, at] if ex2 else [0x03860010 + 0x20000 * k, at]
    out += [0xDB020000, 48] if ex2 else [0xBC000002, 0x80000060]
    before = None
    for n, (_, geometry, loaded, m, normal, origin) in enumerate(CELLS):
        if loaded and not before:
            out += [0xDC08000A, THINGS + 48, 0xDC08030A, THINGS + 64] if ex2 else [0x03840010, THINGS + 48, 0x03820010, THINGS + 64]
        before = loaded
        x, y = place(n)
        texture = geometry != LIT
        out += SYNC + ([0xEF080CF0, 0x0F0A4000, 0xFCFFFFFF, 0xFFFCF279] if texture else [0xEF000CF0, 0x0F0A4000, 0xFCFFFFFF, 0xFFFE793C])
        out += [0xF5101000, 5 << 14 | 5 << 4, 0xF2000000 | 4 * origin << 12 | 4 * origin, 4 * (origin + 31) << 12 | 4 * (origin + 31)]
        out += [0xDA380003, MATRICES + 64 * m] if ex2 else [0x01020040, MATRICES + 64 * m]
        out += [0xD9000000, 0x200000 | geometry] if ex2 else [0xB6000000, 0xFFFFFFFF, 0xB7000000, 0x200 | geometry]
        # (the scale and tile of a texture, on)
        out += [0xD7000002 if ex2 else 0xBB000001, 0x07C007C0]
        rows = PLACES[m][1]
        lengths = [sum(v * v for v in row) for row in rows]
        for px, py in ((x, y), (x + SIZE, y), (x + SIZE, y + SIZE), (x, y + SIZE)):
            to = (px - 160, 120 - py, 0)
            # the matrix's rows are at right angles: this is its inverse
            corner = [round(sum(a * b for a, b in zip(row, to)) / length) for row, length in zip(rows, lengths)]
            vertices += struct.pack(">hhhHhhbbbB", *corner + [0, 0, 0] + list(NORMALS[normal]) + [255])
        out += load(ex2, VERTICES + 64 * n, 4, 0) + square(ex2, 0)
    return out + end(ex2), vertices


def rectangle(ex2, x, y, st=0, step=0):
    halves = (0xE1000000, 0xF1000000) if ex2 else (0xB4000000, 0xB3000000)
    return [0xE4000000 | 4 * (x + SIZE) << 12 | 4 * (y + SIZE), 4 * x << 12 | 4 * y, halves[0], st, halves[1], step]


RECTANGLES = ["of the primitive's color, no texture loaded", "blended over it", "of one texel", "of a texel's row"]


def rectangles(ex2):
    out = start(ex2, 0)
    # (a list's own modes are not in one's before)
    out += [0xEF000CF0, 0x0F0A4000, 0xFCFFFFFF, 0xFFFDF6FB, 0xFA000000, 0xF08020FF] + rectangle(ex2, *place(0)) + rectangle(ex2, *place(1))
    out += SYNC + [0xEF000CF0, 0x00504240, 0xFA000000, 0x10206080] + rectangle(ex2, *place(1))
    out += SYNC + [0xFD10001F, hle.TEX, 0xF5101000, 0x07000000, 0xE6000000, 0, 0xF4000000, 0x0707C07C] + SYNC
    out += [0xF5101000, 5 << 14 | 5 << 4, 0xF2000000, 0x0007C07C, 0xEF000CF0, 0x0F0A4000, 0xFCFFFFFF, 0xFFFCF279]
    out += [0xD7000002 if ex2 else 0xBB000001, 0xFFFFFFFF]
    out += rectangle(ex2, *place(2) + (20 * 32 << 16 | 9 * 32,)) + rectangle(ex2, *place(3) + (5 * 32 << 16 | 25 * 32, 0x400))
    return out + end(ex2), b""


BEHIND = ["on the left", "in the middle", "on the right", "below"]
BEHINDS = [(20, 20), (150, 100), (270, 30), (180, 200)]


def depths(ex2):
    # the last thing of each frame is a square in the corner, by a scissor of 40
    # by 40: the next one's clear has it before it, and nothing between them
    # (Glide64 takes the color image after the depth image for a new frame's)
    vertices = corners_of([(2, 2), (12, 2), (12, 12), (2, 12)], (90, 90, 90, 255))
    first = start(ex2, 5)
    out = first[:4] + [0xFE000000, DEPTH, 0xFF10013F, DEPTH, 0xEF300000, 0, 0xF7000000, 0xFFFCFFFC, 0xF64FC3BC, 0] + SYNC + first[4:]
    out += [0xEF000CF0, 0x0F0A4230, 0xFCFFFFFF, 0xFFFE793C, 0xDA380003 if ex2 else 0x01020040, MATRICES + 192]
    for x, y in BEHINDS:
        out += load(ex2, VERTICES + len(vertices), 4, 0) + square(ex2, 0)
        for px, py in ((x, y), (x + SIZE, y), (x + SIZE, y + SIZE), (x, y + SIZE)):
            vertices += struct.pack(">hhhHhhBBBB", px - 160, 120 - py, -150, 0, 0, 0, 40, 250, 40, 255)
    out += [0xDA380003 if ex2 else 0x01020040, hle.MTX + 64] + SYNC + [0xED000000, 0x000A00A0] + load(ex2, VERTICES, 4, 0) + square(ex2, 0)
    return out + end(ex2), vertices


# (each of them is farther in each frame: these words of theirs, by so much)
STEPS = [(VERTICES + 64 + 16 * k + 4, 20 << 16) for k in range(4 * len(BEHINDS))]


CLEARED = ["before the depth is cleared", "after"]


def cleared(ex2):
    out = start(ex2, 5) + [0xFE000000, DEPTH, 0xEF000CF0, 0x0F0A4000, 0xFCFFFFFF, 0xFFFE793C]
    vertices = b""
    for k, (x, y) in enumerate(BEHINDS[:2]):
        if k:
            out += SYNC + [0xFF10013F, DEPTH, 0xEF300000, 0, 0xF7000000, 0xFFFCFFFC, 0xF64FC3BC, 0] + SYNC
            out += [0xFF10013F, hle.FB, 0xEF000CF0, 0x0F0A4230]
        out += load(ex2, VERTICES + len(vertices), 4, 0) + square(ex2, 0)
        for px, py in ((x, y), (x + SIZE, y), (x + SIZE, y + SIZE), (x, y + SIZE)):
            vertices += struct.pack(">hhhHhhBBBB", px - 160, 120 - py, 0, 0, 0, 0, 40, 250 - 200 * k, 40 + 200 * k, 255)
    return out + end(ex2), vertices


SCENES = [("normals", normals, [place(n) for n in range(len(CELLS))],
           ["%s, %s, normal %d" % (what, PLACES[m][0], n) for what, _, _, m, n, _ in CELLS]),
          ("rectangles", rectangles, [place(n) for n in range(4)], RECTANGLES),
          ("what is behind", depths, BEHINDS, BEHIND),
          ("depth cleared", cleared, BEHINDS[:2], CLEARED)]


def cartridge(path, ex2, make):
    words, vertices = make(ex2)
    name, first = F3DEX2 if ex2 else F3DEX
    things = b"".join(light(*one) for one in LIGHTS) + light(AMBIENT, (0, 0, 0)) + b"".join(light((0, 0, 0), d) for d in LOOKAT)
    matrices = b"".join(hle.matrix([row + [0] for row in rows] + [[0, 0, 0, 1]]) for _, rows in PLACES)
    matrices += hle.matrix([[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1 / 256.0, 0], [0, 0, 0, 1]])
    assert len(vertices) <= THINGS - VERTICES and len(matrices) <= LIST - MATRICES
    hle.cartridge(path, False, "HLE NORMALS", control=0x3302, step=STEPS if make is depths else None, areas={
        hle.DL: struct.pack(">4I", 0xDE010000 if ex2 else 0x06010000, LIST, 0xDF000000 if ex2 else 0xB8000000, 0),
        hle.UCODE: struct.pack(">I", first).ljust(0x1000, b"\0"),
        hle.UDATA: (b"\0" * 0x40 + name + b"\0").ljust(0x800, b"\0"),
        hle.TEX: b"".join(struct.pack(">H", s << 11 | t << 6 | 8 << 1 | 1) for t in range(32) for s in range(32)),
# (one after another: what is after the cartridge's own is put at its end)
        VERTICES: vertices.ljust(THINGS - VERTICES, b"\0") + things.ljust(MATRICES - THINGS, b"\0") +
        matrices.ljust(LIST - MATRICES, b"\0") + struct.pack(">%dI" % len(words), *words)})


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--gl")
    ap.add_argument("--vk")
    a = ap.parse_args()
    runs = [("sw", a.host, "angrylion", [])]
    runs += [(api, host, gfx, options) for api, host in (("gl", a.gl), ("vk", a.vk)) if host
             for gfx, options in (("gliden64", []), ("glide64", []), ("gln64", []),
                                  ("rice", ["parallel-n64-rice-API=" + {"gl": "opengl", "vk": "vulkan"}[api]]))]
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        for ex2 in (0, 1):
            for what, make, places, names in SCENES:
                rom, want = os.path.join(tmp, "%s%d.z64" % (make.__name__, ex2)), None
                cartridge(rom, ex2, make)
                for api, host, gfx, options in runs:
                    wrong = []
                    try:
                        frame = hle.run(os.path.abspath(host), os.path.abspath(a.core), rom, tmp,
                                        "vulkan" if api == "vk" else "opengl", gfx, options=options)
                        h = len(frame) // (4 * 640)
                        got = []
                        for x, y in places:
                            o = 4 * ((y + SIZE // 2) * h // 240 * 640 + (x + SIZE // 2) * 2)
                            got.append(tuple(frame[o:o + 3] if api == "vk" else frame[o:o + 3][::-1]))
                        if want is None:
                            want = got
                            if len(set(want)) < (3 if len(want) == 4 and make is rectangles else 1) or (make is normals and len(set(want)) < 20):
                                wrong.append("angrylion draws too little")
                        wrong += ["%s is %02x%02x%02x, not %02x%02x%02x" % ((name,) + g + w) for name, g, w in zip(names, got, want)
                                  if max(abs(p - q) for p, q in zip(g, w)) > NEAR]
                    except RuntimeError as e:
                        wrong.append(str(e))
                    print("%s %-9s %-6s %-14s %s" % (api, gfx, "F3DEX2" if ex2 else "F3DEX", what,
                                                     "WRONG: %d: %s" % (len(wrong), "; ".join(wrong[:6])) if wrong else "ok"))
                    failed += bool(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
