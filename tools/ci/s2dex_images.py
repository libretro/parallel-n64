#!/usr/bin/env python3
"""S2DEX's backgrounds, sprites and rectangles, texel for texel.

A cartridge built here hands the HLE RSP a display list of S2DEX 1.x's, or of
S2DEX2's (told by their names): a background in one cycle and in copy mode, one
of 8 bits through the palette, one read from its middle on, which goes on with
the start of the next row; and each kind of object, its texture loaded by the RDP's commands or
by S2DEX's own, flipped, moved, scaled and turned. Textures S2DEX has the flag
of are not loaded again, nor lists it has it of run (Graphics/RSP/rsp_s2dex.h).
Every renderer must show every texel's own color where it goes, on GL and on
Vulkan.

  s2dex_images.py --core parallel_n64_libretro.so --gl ./lrhost_gl [--vk ./lrhost_vk] [--host ./lrhost] [--kind KIND]

--host: with it, Angrylion's backgrounds, which are by the microcode's own
arithmetic, too, and, against its, the render modes of objects and backgrounds
from a part of a texel on (KIND "modes", "fractions", "formats", "backgrounds":
them alone)
"""
import argparse, os, random, struct, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_hle_dl as g  # noqa: E402

BG, SPRITE, MATRIX, IMAGE, PALETTE = 0x203200, 0x203240, 0x203300, 0x203400, 0x203d00
X, Y, W, H = 40, 40, 32, 32
# the backgrounds: from which texel on, flipped, texels a pixel, and the frame
BACKGROUNDS = {
    "one cycle": (0, 0, 0, 1, W),
    "copy": (0, 0, 0, 1, W),
    "copy, filtering": (0, 0, 0, 1, W),
    "8-bit": (0, 0, 0, 1, W),
    "from its middle": (16, 0, 0, 1, W),
    "copy, middle": (16, 0, 0, 1, W),
    "copy, tiles": (16, 0, 0, 1, W),
    "scrolled": (20, 12, 0, 1, W),
    "copy, scrolled": (20, 12, 0, 1, W),
    "a row on": (W + 4, 0, 0, 1, W),
    "flipped": (12, 0, 1, 1, W),
    "copy, flipped": (12, 5, 1, 1, W),
    "larger": (12, 5, 0, .5, 2 * W),
    "beyond it": (12, 5, 0, 1, W + 8),
    "copy, taller": (12, 5, 0, 1, H + 8),                                     # (than its image; as wide)
    "shrink 2": (0, 0, 0, 1, W),
}
KINDS = tuple(BACKGROUNDS) + ("sprite", "rectangle")
# the objects S2DEX loads itself: what is loaded, the command that draws it,
# and what is told of either
OBJECTS = {
    "block": ("block", "sprite"),
    "block, rectangle": ("block", "rectangle"),
    "block, rectangle R": ("block", "rectangle R"),
    "tile": ("tile", "sprite"),
    "tile, rectangle": ("tile", "rectangle"),
    "8-bit, sprite": ("tlut", "sprite"),
    "8-bit, rectangle": ("tlut", "rectangle"),
    "4-bit, palette 5": ("4-bit", "sprite"),
    "4-bit, rectangle": ("4-bit", "rectangle"),
    "with a sprite": ("block", "with a sprite"),
    "with a rectangle": ("block", "with a rectangle"),
    "with a rectangle R": ("block", "with a rectangle R"),
    "lower half": ("block", "sprite", "lower"),
    "lower rectangle": ("block", "rectangle", "lower"),
    "flipped S": ("block", "sprite", "flip S"),
    "flipped T": ("block", "sprite", "flip T"),
    "rectangle, S": ("block", "rectangle", "flip S"),
    "rectangle, T": ("block", "rectangle", "flip T"),
    "rectangle R, S": ("block", "rectangle R", "flip S"),
    "moved": ("block", "sprite", "moved"),
    "moved, R": ("block", "rectangle R", "moved"),
    "sub-matrix": ("block", "sprite", "moved by the lesser"),
    "matrix unused": ("block", "rectangle", "moved, not"),
    "twice as large": ("block", "sprite", "scaled"),
    "rectangle, twice": ("block", "rectangle", "scaled"),
    "base scale 2, R": ("block", "rectangle R", "base scale"),
    "turned": ("block", "sprite", "turned"),
    "still loaded": ("block", "sprite", "again"),
    "with a moved one": ("block", "with a rectangle", "moved, not"),
    "set status": ("block", "sprite", "set"),
    "set others": ("block", "sprite", "set, others"),
    "selected": ("block", "sprite", "selected"),
    "selected, last": ("block", "sprite", "selected, last"),
}
COMMANDS = {"sprite": 0x04, "rectangle": 0x03, "rectangle R": 0xB2,
            "with a sprite": 0xC2, "with a rectangle": 0xC3, "with a rectangle R": 0xC4}
TXTR, TLUT = SPRITE - 24, 0x203280
LIST, WRONG = 0x203340, 0x2033C0
# S2DEX2's numbers for S2DEX 1.x's commands
SECOND = {0xB1: 0x0B, 0x01: 0x09, 0x02: 0x0A, 0x03: 0x01, 0x04: 0x02, 0x05: 0xDC, 0x06: 0xDE, 0xB0: 0x04, 0xB2: 0xDA, 0xB8: 0xDF,
          0xC1: 0x05, 0xC2: 0x06, 0xC3: 0x07, 0xC4: 0x08}
# the microcodes: their name and the sum Glide64 tells them by
MICROCODES = ((b"RSP Gfx ucode S2DEX  1.06 Yoshitaka Yasumoto Nintendo.", 0x74AF0A74),
              (b"RSP Gfx ucode S2DEX       fifo 2.05  Yoshitaka Yasumoto 1998 Nintendo.", 0x9551177B))


def commands(second):
    """a list, and what adds an S2DEX 1.x command to it, as S2DEX2's if @second"""
    c = []

    def cmd(a, b=0):
        op = a >> 24
        if second:
            if op in (0xB9, 0xBA):                                           # a part of the modes
                place, length = a >> 8 & 255, a & 255
                a = (0xE3 if op == 0xBA else 0xE2) << 24 | 32 - place - length << 8 | length - 1
            elif op == 0xBC:
                a = 0xDB << 24 | (a & 255) << 16 | a >> 8 & 0xFFFF
            elif op in SECOND:
                a = SECOND[op] << 24 | a & 0xFFFFFF
        c.extend((a, b))
    return c, cmd


def color(x, y):
    """RGBA5551, each texel its own"""
    return (x * 31 // (W - 1)) << 11 | (y * 31 // (H - 1)) << 6 | ((x // 4 ^ y // 4) & 1) * 31 << 1 | 1


def display_list(kind, second):
    c, cmd = commands(second)
    cmd(0xFF10013F, g.FB + 0x80000)                                          # (Glide64: a frame ends here)
    cmd(0xE7000000)
    cmd(0xBA001402, 3 << 20)                                                 # fill: black
    cmd(0xFF10013F, g.FB)
    cmd(0xF7000000, 0x00010001)
    cmd(0xF64FC3BC)
    cmd(0xE7000000)
    cmd(0xED000000, 0x005003C0)
    cmd(0xBA001402, 2 << 20 if "copy" in kind else 0)
    cmd(0xBA000903, 0xC00)                                                   # (texels as they are, not converted)
    cmd(0xBA000402, 0xF0)                                                    # (no dither)
    cmd(0xBA000C02, 0x2000 if "filtering" in kind else 0)                    # point sampled, or a filter copies ignore
    cmd(0xB900031D, 0 if "copy" in kind else 0x0F0A4000)
    cmd(0xFCFFFFFF, 0xFFFCF279)                                              # TEXEL0
    if kind in OBJECTS:
        what, draw = OBJECTS[kind][:2]
        cmd(0x05170000, MATRIX)
        if "lesser" in OBJECTS[kind][-1]:
            cmd(0x05070002, MATRIX + 0x20)
        if what in ("tlut", "4-bit"):
            cmd(0xBA000E02, 2 << 14)
            cmd(0xC1000017, TLUT)
        how = OBJECTS[kind][-1]
        if how == "set, others":                                             # (S2DEX2: not F3DEX2's fog)
            for word in (4, 8, 12):
                cmd(0xBC000008 | word << 8, 0)
        if how == "set":                                                     # (what has the flag is another texture)
            cmd(0xC1000017, TXTR + 0x80)
            cmd(0xBC000008 | 0 << 8, 0)
        if "with" not in draw:
            cmd(0xC1000017, TXTR)
        if OBJECTS[kind][-1] == "again":                                     # (not loaded: it has the flag)
            cmd(0xC1000017, TXTR + 0x80)
        last = how == "selected, last"
        if "selected" in how:                                                # the sprite is in a list, run once
            for n, at in enumerate((LIST, WRONG)):
                if n and last:                                               # (this one is not come back from)
                    break
                cmd(0xE4000000 | 8 << 16 | at & 0xFFFF, 0x1234)
                cmd(0xB0000000 | last << 16 | at >> 16, 0xFFFF)
            if last:
                cmd(0x06000000, WRONG)
        else:
            cmd(COMMANDS[draw] << 24 | (0x2F if "with" in draw else 0), TXTR if "with" in draw else SPRITE)
    elif kind == "8-bit":
        cmd(0xBA000E02, 2 << 14)
    if kind == "8-bit":
        cmd(0xFD100000, PALETTE)
        cmd(0xF5000100, 7 << 24)
        cmd(0xF0000000, 7 << 24 | 255 << 14)
    if kind in ("sprite", "rectangle"):
        cmd(0xFD100001, IMAGE)
        cmd(0xF5100000, 7 << 24)
        cmd(0xF3000000, 7 << 24 | (W * H - 1) << 12 | 2048 // (W // 4))
        cmd(0x05170000, MATRIX)
        cmd(0x04000000 if kind == "sprite" else 0x03000000, SPRITE)
    elif kind not in OBJECTS:
        if kind == "shrink 2":                                               # (a mode of objects alone)
            cmd(0xB1000000, 0x20)
        cmd(0x02000000 if "copy" in kind else 0x01000000, BG)
    cmd(0xE9000000)
    cmd(0xB8000000)
    return struct.pack(">%dI" % len(c), *c)


def lists(second):
    """the sprite's own list, and one that must not be run: it fills the picture"""
    out = []
    for body in ([(0x04000000, SPRITE), (0xE9000000, 0)],
                 [(0xE7000000, 0), (0xBA001402, 3 << 20), (0xF7000000, 0xF801F801),
                  (0xF6000000 | (X + W) * 4 << 12 | (Y + H) * 4, X * 4 << 12 | Y * 4)]):
        c, cmd = commands(second)
        for word in body + [(0xB8000000, 0)]:
            cmd(*word)
        out.append(struct.pack(">%dI" % len(c), *c))
    return {LIST: out[0], WRONG: out[1]}


def object_areas(kind):
    """the object's texture, palette, sprite and matrix"""
    what, draw = OBJECTS[kind][:2]
    how = OBJECTS[kind][2] if len(OBJECTS[kind]) > 2 else ""
    fmt, siz = {"tlut": (2, 1), "4-bit": (2, 0)}.get(what, (0, 2))
    words = (W << siz >> 1) // 8                                             # a row
    tag = lambda n: struct.pack(">II", n, 0xFFFFFFFF)
    if what == "tile":
        txtr = struct.pack(">IIHHHH", 0x00FC1034, IMAGE, 0, words * 4 - 1, H * 4 - 1, 0) + tag(IMAGE)
    else:
        txtr = struct.pack(">IIHHHH", 0x1033, IMAGE, 0, words * H - 1, (2048 + words - 1) // words, 0) + tag(IMAGE)
    entries = 16 if what == "4-bit" else 256
    tlut = struct.pack(">IIHHHH", 0x30, PALETTE, 256 + (5 * 16 if what == "4-bit" else 0), entries - 1, 0, 4)
    x, y, scale, base, m = X, Y, 1024, 1024, (0x10000, 0, 0, 0x10000, 0, 0)
    h, adrs = H, 0
    if how == "lower":
        h, adrs = H // 2, words * H // 2
    if how.startswith("moved"):
        m = (0x10000, 0, 0, 0x10000, 24 << 2, 8 << 2)
        if "not" not in how:
            x, y = x - 24, y - 8
    if how == "scaled":
        scale = 512
    if how == "base scale":                                                  # places and sizes, half of what is said
        x, y, scale, base = 2 * x, 2 * y, 512, 2048
    if how == "turned":                                                      # x = X + W - y', y = Y + x'
        x, y, m = 0, 0, (0, -0x10000, 0x10000, 0, (X + W) << 2, Y << 2)
    flags = (1 if how == "flip S" else 0) | (16 if how == "flip T" else 0)
    sprite = struct.pack(">hHHHhHHHHHBBBB", x << 2, scale, W << 5, 0, y << 2, scale, h << 5, 0, words, adrs,
                         fmt, siz, 5 if what == "4-bit" else 0, flags)
    matrix = struct.pack(">iiiihhHH", *(m[:4] + ((0, 0) if "lesser" in how else m[4:]) + (base, base)))
    areas = {TXTR: txtr + sprite, MATRIX: matrix.ljust(0x20, b"\0") + struct.pack(">hhHH", m[4], m[5], base, base),
             TLUT: tlut + tag(PALETTE),
             TXTR + 0x80: struct.pack(">IIHHHH", 0x1033, 0x200000, 0, words * H - 1, 256, 0) + tag(IMAGE)}
    row = lambda y: [index(x, y) for x in range(W)]
    if what == "tlut":
        areas[IMAGE] = b"".join(bytes(row(y)) for y in range(H))
    if what == "4-bit":
        areas[IMAGE] = b"".join(bytes((a & 15) << 4 | b & 15 for a, b in zip(row(y)[::2], row(y)[1::2])) for y in range(H))
        areas[PALETTE] = b"".join(struct.pack(">H", indexed(i * 16 + 5)) for i in range(16)) + b"\0" * 480
    return areas


def wanted(kind, x, y):
    """the 5551 color shown at @x, @y of the N64's pixels from X, Y on (None: black)"""
    if kind not in OBJECTS:
        if kind not in BACKGROUNDS:
            return color(x, y) if x < W and y < H else 0
        u, v, flip, step, frame = BACKGROUNDS[kind]
        if "copy" not in kind:                                               # (these end where the image does)
            frame = min(frame, int(W / step))
        if x >= (W if "taller" in kind else frame) or y >= frame:
            return 0
        u += int((frame - 1 - x if flip else x) * step)
        u, v = u % W, (v + int(y * step) + u // W) % H                       # past the right edge is the next row
        return indexed(index(u, v)) if kind == "8-bit" else color(u, v)
    what, how = OBJECTS[kind][0], OBJECTS[kind][2] if len(OBJECTS[kind]) > 2 else ""
    h = H // 2 if how == "lower" else H
    if how == "scaled":
        x, y = x // 2, y // 2
    if how == "turned":
        x, y = y, W - 1 - x
    if not (0 <= x < W and 0 <= y < h):
        return 0
    if how == "flip S":
        x = W - 1 - x
    if how == "flip T":
        y = H - 1 - y
    if how == "lower":
        y += h
    if what == "4-bit":
        return indexed((index(x, y) & 15) * 16 + 5)
    return indexed(index(x, y)) if what == "tlut" else color(x, y)


# gSPObjRenderMode's modes, each on every object: what of the image is drawn,
# from which texel on, and where. Against Angrylion's own S2DEX 1.x.
RENDER_MODES = {0: "none", 0x10: "shrink 1", 0x20: "shrink 2", 0x40: "widen",
                8: "filter", 0x18: "filter, shrink 1", 0x28: "filter, shrink 2", 0x48: "filter, widen"}
SHAPES = [(draw, quarter, 1024, 1024, 0) for draw in ("rectangle", "sprite") for quarter in range(4)]
SHAPES += [("rectangle", 0, 512, 1024, 0), ("sprite", 0, 512, 1024, 0), ("rectangle R", 0, 1024, 1024, 0),
           ("rectangle R", 0, 512, 2048, 0), ("rectangle R", 0, 1024, 1024, 0x11), ("rectangle", 0, 1024, 1024, 0x11), ("sprite", 0, 1024, 1024, 0x11)]
SMALL = 8


def modes_cartridge(path, shape, mode):
    """8 x 8 texels, red by their column, green by their row, all of the blue, at 40, 40"""
    draw, quarter, scale, base, flags = shape
    c, cmd = commands(False)
    cmd(0xFF10013F, g.FB + 0x80000)
    cmd(0xE7000000)
    cmd(0xBA001402, 3 << 20)
    cmd(0xFF10013F, g.FB)
    cmd(0xF7000000, 0x00010001)
    cmd(0xF64FC3BC)
    cmd(0xE7000000)
    cmd(0xED000000, 0x005003C0)
    cmd(0xBA001402, 0)
    cmd(0xBA000903, 0xC00)
    cmd(0xBA000C02, 0x2000 if mode & 8 else 0)
    cmd(0xBA000402, 0xF0)                                                    # (no dither)
    cmd(0xB900031D, 0x0F0A4000)
    cmd(0xFCFFFFFF, 0xFFFCF279)
    cmd(0xB1000000, mode)
    cmd(0x05170000, MATRIX)
    cmd(0xC1000017, TXTR)
    cmd(COMMANDS[draw] << 24, SPRITE)
    cmd(0xE9000000)
    cmd(0xB8000000)
    at = (160 + quarter) * base // 1024
    txtr = struct.pack(">IIHHHHII", 0x1033, IMAGE, 0, 2 * SMALL - 1, 1024, 0, IMAGE, 0xFFFFFFFF)
    sprite = struct.pack(">hHHHhHHHHHBBBB", at, scale, SMALL << 5, 0, at, scale, SMALL << 5, 0, 2, 0, 0, 2, 0, flags)
    g.cartridge(path, False, "S2DEX MODES", areas={
        g.DL: struct.pack(">%dI" % len(c), *c), TXTR: txtr + sprite,
        MATRIX: struct.pack(">iiiihhHH", 0x10000, 0, 0, 0x10000, 0, 0, base, base),
        IMAGE: b"".join(struct.pack(">H", x * 4 << 11 | y * 4 << 6 | 31 << 1 | 1) for y in range(SMALL) for x in range(SMALL)),
        g.UCODE: struct.pack(">I", MICROCODES[0][1]).ljust(0x1000, b"\0"),
        g.UDATA: (b"\0" * 0x40 + MICROCODES[0][0] + b"\0").ljust(0x800, b"\0")}, control=0x3302)


def modes_picture(frame, api):
    """the 32 x 32 of the N64's pixels from 32, 32 on"""
    out = []
    for y in range(32):
        for x in range(32):
            # (Angrylion's has the N64's own lines, the first one down)
            px = [g.pixel(frame, 2 * (32 + x), 33 + y)] if api == "software" else \
                 [g.pixel(frame, 2 * (32 + x) + (k & 1), 2 * (32 + y) + (k >> 1)) for k in range(4)]
            c = [sum(p[k] for p in px) / len(px) for k in range(3)]
            out.append(c if api == "vulkan" else c[::-1])
    return out


def modes_wrong(got, want, shape, mode):
    """how many pixels are drawn that are not to be, or not, or of another
    texel by half of one: what covers half of a pixel is either"""
    bad = shown = 0
    # Angrylion's sprites, not filtered, are a texel behind where one starts
    # on a pixel exactly
    looks = shape[0] != "sprite" or mode & 8
    for a, b in zip(got, want):
        shown += a[2] > 192
        if 32 <= a[2] <= 224:
            continue
        if (a[2] > 128) != (b[2] > 128):
            bad += not shape[1]                                              # (a place between two: by the rule for edges)
        elif a[2] > 128 and looks:
            bad += abs(a[0] - b[0]) > 14 or abs(a[1] - b[1]) > 14
    return bad if shown else "none"


def render_modes(a, tmp):
    failed = 0
    for shape in SHAPES:
        wrong_in = {}
        for mode in RENDER_MODES:
            rom = os.path.join(tmp, "modes.z64")
            modes_cartridge(rom, shape, mode)
            want = modes_picture(g.run(os.path.abspath(a.host), os.path.abspath(a.core), rom, tmp, "opengl", "angrylion",
                                       "opengl"), "software")
            for api, host in (("opengl", a.gl), ("vulkan", a.vk)):
                for gfx in ("gliden64", "gln64", "glide64", "rice") if host else ():
                    frame = g.run(os.path.abspath(host), os.path.abspath(a.core), rom, tmp, api, gfx,
                                  options=tuple("parallel-n64-%s-API=%s" % (q, api) for q in ("gln64", "glide64", "rice")))
                    bad = modes_wrong(modes_picture(frame, api), want, shape, mode)
                    wrong_in.setdefault((gfx, api), [])
                    if bad:
                        wrong_in[gfx, api].append("%s (%s)" % (RENDER_MODES[mode], bad))
        for (gfx, api), bad in wrong_in.items():
            print("modes  %-26s %-8s %-7s %s" % ("%s +%d/4 x%d /%d %02x" % (shape[0], shape[1], 1024 // shape[2],
                                                                          shape[3] // 1024, shape[4]),
                                                 gfx, api, "wrong: " + ", ".join(bad) if bad else "ok"))
            failed += bool(bad)
    return failed


# backgrounds from a part of a texel on: from where, in 1/32, the row they are
# counted from (imageYorig), the scale and the flip
FRACTIONS = [(8, 0, 0, 1024, 0), (24, 0, 0, 1024, 0), (0, 16, 16, 1024, 0), (20 * 32 + 16, 100, 0, 1024, 0),
             (24, 0, 0, 512, 0), (0, 120, 0, 512, 0), (70 * 32 + 8, 296, 48, 512, 0),
             (8, 0, 0, 1024, 1), (24, 0, 0, 512, 1)]
WIDE, HIGH, WIDE_IMAGE = 96, 48, g.UDATA + 0x800                             # (more than TMEM holds; after all else)
FRAME = 88, 40


def fractions_cartridge(path, part, filtered):
    """red goes up and down every 8 texels across, green down"""
    x, y, origin, scale, flip = part
    c, cmd = commands(False)
    cmd(0xFF10013F, g.FB + 0x80000)
    cmd(0xE7000000)
    cmd(0xBA001402, 3 << 20)
    cmd(0xFF10013F, g.FB)
    cmd(0xF7000000, 0x00010001)
    cmd(0xF64FC3BC)
    cmd(0xE7000000)
    cmd(0xED000000, 0x005003C0)
    cmd(0xBA001402, 0)
    cmd(0xBA000903, 0xC00)
    cmd(0xBA000C02, 0x2000 if filtered else 0)
    cmd(0xBA000402, 0xF0)                                                    # (no dither)
    cmd(0xB900031D, 0x0F0A4000)
    cmd(0xFCFFFFFF, 0xFFFCF279)
    cmd(0xB1000000, 8 if filtered else 0)
    cmd(0x01000000, BG)
    cmd(0xE9000000)
    cmd(0xB8000000)
    wave = lambda v: 4 * min(v & 15, 15 - (v & 15)) + 2
    g.cartridge(path, False, "S2DEX FRACTIONS", areas={
        g.DL: struct.pack(">%dI" % len(c), *c),
        BG: struct.pack(">HHhHHHhHIHBBHHHHiI", x, WIDE << 2, X << 2, FRAME[0] << 2, y, HIGH << 2, Y << 2, FRAME[1] << 2,
                        WIDE_IMAGE, 0x33, 0, 2, 0, flip, scale, scale, origin, 0),
        WIDE_IMAGE: b"".join(struct.pack(">H", wave(u) << 11 | wave(v) << 6 | 31 << 1 | 1) for v in range(HIGH) for u in range(WIDE)),
        g.UCODE: struct.pack(">I", MICROCODES[0][1]).ljust(0x1000, b"\0"),
        g.UDATA: (b"\0" * 0x40 + MICROCODES[0][0] + b"\0").ljust(0x800, b"\0")}, control=0x3302)


def fractions_wrong(frame, api, want, part, filtered):
    """the pixels half a texel or more off: a texel is 32 of 255"""
    bad = 0
    # the one across which goes on with the next row, filtered, has some of both
    seam = (WIDE * 32 - part[0]) * 32 // part[3] if filtered else None
    for y in range(FRAME[1]):
        for x in range(FRAME[0]):
            if x == seam:
                continue
            b = g.pixel(want, 2 * (X + x), Y + 1 + y)
            px = [g.pixel(frame, 2 * (X + x) + (k & 1), 2 * (Y + y) + (k >> 1)) for k in range(4)]
            c = [sum(p[k] for p in px) / 4 for k in range(3)]
            c = c if api == "vulkan" else c[::-1]
            bad += b[0] < 200 or c[2] < 200 or abs(c[0] - b[2]) >= 16 or abs(c[1] - b[1]) >= 16
    return bad


def fractions(a, tmp):
    failed = 0
    rom = os.path.join(tmp, "fractions.z64")
    for part in FRACTIONS:
        for filtered in (False, True):
            fractions_cartridge(rom, part, filtered)
            want = g.run(os.path.abspath(a.host), os.path.abspath(a.core), rom, tmp, "opengl", "angrylion", "opengl")
            for api, host in (("opengl", a.gl), ("vulkan", a.vk)):
                for gfx in ("gliden64", "gln64", "glide64", "rice") if host else ():
                    frame = g.run(os.path.abspath(host), os.path.abspath(a.core), rom, tmp, api, gfx,
                                  options=tuple("parallel-n64-%s-API=%s" % (q, api) for q in ("gln64", "glide64", "rice")))
                    bad = fractions_wrong(frame, api, want, part, filtered)
                    print("fractions %-42s %-8s %-7s %s" % ("%.2f, %.2f from %.2f, x%d%s%s" % (
                        part[0] / 32, part[1] / 32, part[2] / 32, 1024 // part[3], ", flipped" * part[4], ", filtered" * filtered),
                        gfx, api, "%d pixels wrong" % bad if bad else "ok"))
                    failed += bool(bad)
    return failed


# backgrounds of every format one is of, but 32 bits: the microcode loads them as
# if of 16, which the RDP does not have them as; and of those a copy shows the
# colors of. The format, the size, and what else: the palette's kind, the alpha
# compared, the frame's place (past the scissor, left or right) and the flip
FORMATS = {"RGBA16": (0, 2), "CI4": (2, 0), "CI8": (2, 1), "IA4": (3, 0), "IA8": (3, 1), "IA16": (3, 2), "I4": (4, 0), "I8": (4, 1)}
SHOWN = [(f, copy, 2, compared, X, 0) for f in FORMATS for copy in (0, 1) for compared in (0, 1)
         if not copy or f in ("RGBA16", "CI4", "CI8", "IA16")]
SHOWN += [(f, copy, 3, 0, X, 0) for f in ("CI4", "CI8") for copy in (0, 1)]
SHOWN += [(f, copy, 2, 0, x, flip) for f in ("RGBA16", "CI4", "CI8") for copy in (0, 1) for x in (-13, 262) for flip in (0, 1)]


def formats_cartridge(path, fmt, copy, tlut, compared, x, flip):
    """5, 3 of 96 x 64 texels on, each its own, 80 x 50 of them, over gray"""
    form, siz = FORMATS[fmt]
    wide, high = 96, 64
    c, cmd = commands(False)
    cmd(0xFF10013F, g.FB + 0x80000)
    cmd(0xE7000000)
    cmd(0xBA001402, 3 << 20)
    cmd(0xFF10013F, g.FB)
    cmd(0xF7000000, 0x18C718C7)
    cmd(0xF64FC3BC)
    cmd(0xE7000000)
    cmd(0xED000000, 0x005003C0)
    cmd(0xBA001402, 2 << 20 if copy else 0)
    cmd(0xBA000903, 0xC00)
    cmd(0xBA000C02, 0)
    cmd(0xBA000402, 0xF0)
    cmd(0xB900031D, 0 if copy else 0x0F0A4000)
    cmd(0xB9000002, compared)
    cmd(0xF9000000, 0x80)
    cmd(0xFCFFFFFF, 0xFFFCF279)
    if form == 2:
        cmd(0xBA000E02, tlut << 14)
        cmd(0xFD100000, PALETTE)
        cmd(0xF5000100, 7 << 24)
        cmd(0xE6000000)
        cmd(0xF0000000, 7 << 24 | 255 << 14)
    cmd(0x02000000 if copy else 0x01000000, BG)
    cmd(0xE9000000)
    cmd(0xB8000000)
    row = (wide << siz) >> 4
    lines = (256 if form == 2 else 512) // row * 4
    size = lines * row * 2
    bg = struct.pack(">HHhHHHhHIHBBHH", 5 << 5, wide << 2, x << 2, 80 << 2, 3 << 5, high << 2, Y << 2, 50 << 2,
                     WIDE_IMAGE, 0x33, form, siz, 5, flip)
    bg += struct.pack(">HHHHHH", row, lines, (size >> 1) - 1, 0x7FF // row + 1, row * 2, size) if copy else \
        struct.pack(">HHiI", 1024, 1024, 3 << 5, 0)
    some = random.Random(7)
    g.cartridge(path, False, "S2DEX FORMATS", areas={
        g.DL: struct.pack(">%dI" % len(c), *c), BG: bg, PALETTE: bytes(some.randrange(256) for _ in range(512)),
        WIDE_IMAGE: bytes(some.randrange(256) for _ in range((wide * high << siz) >> 1)),
        g.UCODE: struct.pack(">I", MICROCODES[0][1]).ljust(0x1000, b"\0"),
        g.UDATA: (b"\0" * 0x40 + MICROCODES[0][0] + b"\0").ljust(0x800, b"\0")}, control=0x3302)


def formats(a, tmp):
    failed = 0
    rom = os.path.join(tmp, "formats.z64")
    for shown in SHOWN:
        formats_cartridge(rom, *shown)
        want = g.run(os.path.abspath(a.host), os.path.abspath(a.core), rom, tmp, "opengl", "angrylion", "opengl")
        # (the VI shows nothing of the first and last pixels of a line)
        at = [(x, y) for y in range(Y - 2, Y + 52) for x in range(max(shown[4] - 4, 4), min(shown[4] + 84, 312))]
        for api, host in (("opengl", a.gl), ("vulkan", a.vk)):
            for gfx in ("gliden64", "gln64", "glide64", "rice") if host else ():
                frame = g.run(os.path.abspath(host), os.path.abspath(a.core), rom, tmp, api, gfx,
                              options=tuple("parallel-n64-%s-API=%s" % (q, api) for q in ("gln64", "glide64", "rice")))
                bad = 0
                for x, y in at:
                    b, c = g.pixel(want, 2 * x, y + 1)[:3], g.pixel(frame, 2 * x, 2 * y)[:3]
                    # (glN64 has four bits of IA)
                    bad += any(abs(p - q) > 18 for p, q in zip(b, c[::-1] if api == "vulkan" else c))
                name = "%s%s%s at %d%s" % (shown[0], ", copied" * shown[1], {2: "", 3: ", IA palette"}[shown[2]] + ", compared" * shown[3],
                                           shown[4], ", flipped" * shown[5])
                print("formats %-40s %-8s %-7s %s" % (name, gfx, api, "%d pixels wrong" % bad if bad else "ok"))
                failed += bool(bad)
    return failed


def background(kind):
    """its uObjScaleBg, or its uObjBg with what guS2DInitBg works out"""
    ci8 = kind == "8-bit"
    u, v, flip, step, frame = BACKGROUNDS.get(kind, (0, 0, 0, 1, W))
    tiles = "tiles" in kind
    head = struct.pack(">HHhHHHhHIHBBHH", u << 5, W << 2, X << 2, (W if "taller" in kind else frame) << 2, v << 5, H << 2, Y << 2, frame << 2,
                       IMAGE, 0xFFF4 if tiles else 0x0033, 2 if ci8 else 0, 1 if ci8 else 2, 0, flip)
    if "copy" not in kind:
        return head + struct.pack(">HHiI", int(1024 * step), int(1024 * step), v << 5, 0)
    row = W // 4                                                             # (words, of 16-bit texels)
    if not tiles:
        high = 512 // row * 4
        size = high * row * 2
        return head + struct.pack(">HHHHHH", row, high, (size >> 1) - 1, 0x7FF // row + 1, row * 2, size)
    wide = frame // 4 + 1
    high = 512 // wide * 4
    size = high * row * 2
    return head + struct.pack(">HHHHHH", wide, high, size & 0xFFFF, high - 1, row * 2, size >> 16)


def cartridge(path, kind, second=False, control=0x3002):
    ci8 = kind == "8-bit"
    sprite = struct.pack(">hHHHhHHHHHBBBB", X << 2, 1024, W << 5, 0, Y << 2, 1024, H << 5, 0, W // 4, 0, 0, 2, 0, 0)
    texels = [(x, y) for y in range(H) for x in range(W)]
    image = b"".join(struct.pack(">B" if ci8 else ">H", index(x, y) if ci8 else color(x, y)) for x, y in texels)
    areas = {g.DL: display_list(kind, second), BG: background(kind), SPRITE: sprite, IMAGE: image,
             MATRIX: struct.pack(">iiiihhHH", 0x10000, 0, 0, 0x10000, 0, 0, 1024, 1024),
             PALETTE: b"".join(struct.pack(">H", indexed(i)) for i in range(256)),
             g.UCODE: struct.pack(">I", MICROCODES[second][1]).ljust(0x1000, b"\0"),
             g.UDATA: (b"\0" * 0x40 + MICROCODES[second][0] + b"\0").ljust(0x800, b"\0")}
    if kind in OBJECTS:
        del areas[SPRITE]
        areas.update(object_areas(kind))
        areas.update(lists(second))
    g.cartridge(path, False, "S2DEX IMAGES", areas=areas, control=control)


def index(x, y):
    return (x * 7 + y * 13) & 255


def indexed(i):
    return (i & 31) << 11 | (i >> 3) << 6 | (31 - (i & 31)) << 1 | 1


def wrong(frame, kind, bgra):
    """the pixels, of twice W x H from X, Y on, not all of the color wanted"""
    bad = 0
    for y in range(2 * H):
        for x in range(2 * W):
            c = wanted(kind, x, y)
            want = [(v << 3 | v >> 2) for v in (c >> 11 & 31, c >> 6 & 31, c >> 1 & 31)]
            for k in range(4):
                px = g.pixel(frame, 2 * (X + x) + (k & 1), 2 * (Y + y) + (k >> 1))
                got = (px[2], px[1], px[0]) if bgra else px[:3]
                if any(abs(a - b) > 2 for a, b in zip(got, want)):
                    bad += 1
                    break
    return bad


def angrylion_wrong(frame, kind):
    """the N64's own pixels, not of the color wanted. In one cycle the
    microcode draws one row and one column less than all of an image"""
    size = BACKGROUNDS[kind][4]
    less = "copy" not in kind and int(min(size, W / BACKGROUNDS[kind][3]))
    bad = 0
    for y in range(2 * H):
        for x in range(2 * W):
            if less and (y == less - 1 or x == (0 if BACKGROUNDS[kind][2] else less - 1)):
                continue
            c, px = wanted(kind, x, y), g.pixel(frame, 2 * (X + x), Y + 1 + y)
            bad += (px[2] >> 3, px[1] >> 3, px[0] >> 3) != (c >> 11 & 31, c >> 6 & 31, c >> 1 & 31)
    return bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--gl", required=True)
    ap.add_argument("--vk")
    ap.add_argument("--host")
    ap.add_argument("--kind")
    a = ap.parse_args()
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        for n, (second, kind) in enumerate((v, k) for v in (False, True) for k in KINDS + tuple(OBJECTS)):
            if a.kind and kind != a.kind and not (a.kind == "backgrounds" and kind in BACKGROUNDS):
                continue
            rom = os.path.join(tmp, "%d.z64" % n)
            cartridge(rom, kind, second)
            for api, host in (("opengl", a.gl), ("vulkan", a.vk)):
                for gfx in ("gliden64", "gln64", "glide64", "rice") if host else ():
                    # (GLideN64 puts sprites where the microcode's corrections do)
                    try:
                        frame = g.run(os.path.abspath(host), os.path.abspath(a.core), rom, tmp, api, gfx,
                                      options=tuple("parallel-n64-%s-API=%s" % (q, api) for q in ("gln64", "glide64", "rice")))
                        bad = wrong(frame, kind, api != "vulkan")
                    except RuntimeError as e:
                        bad = str(e)[:80]
                    print("%-6s %-18s %-8s %-7s %s" % ("S2DEX2" if second else "S2DEX", kind, gfx, api, "%s of %d pixels wrong" % (bad, 4 * W * H) if bad else "ok"))
                    failed += bool(bad)
        for kind in BACKGROUNDS if a.host else ():
            if a.kind not in (None, "backgrounds", kind):
                continue
            rom = os.path.join(tmp, "bg.z64")
            cartridge(rom, kind, control=0x3302)                             # (the VI: as it is)
            bad = angrylion_wrong(g.run(os.path.abspath(a.host), os.path.abspath(a.core), rom, tmp, "opengl", "angrylion",
                                        "opengl"), kind)
            print("%-6s %-18s %-8s %-7s %s" % ("S2DEX", kind, "angrylion", "", "%d pixels wrong" % bad if bad else "ok"))
            failed += bool(bad)
        if a.host and a.kind in (None, "modes"):
            failed += render_modes(a, tmp)
        if a.host and a.kind in (None, "fractions"):
            failed += fractions(a, tmp)
        if a.host and a.kind in (None, "formats"):
            failed += formats(a, tmp)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
