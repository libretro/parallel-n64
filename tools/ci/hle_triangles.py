#!/usr/bin/env python3
"""The triangles of a display list that share vertices, by every renderer.

Each cell is a quad with a colour of its own at each vertex, drawn as two
triangles: smooth, flat (each of its first vertex's colour, whatever another
triangle made of that vertex before, but with its own alpha), one of each in
either order, by one command, and so with lights; across the edges of the
screen, in front of the eye and behind it; and with two textures, from tiles 0 and 1 and from 7 and 0, and after a rectangle with nothing
in it by another tile. Then the ground, from
ahead of the eye to behind it, alone and in fog (F3DEX2). The middle of each
triangle is what angrylion draws there. (But where the RSP cuts a flat one to
the screen its colour is of the cut one's first corner, wherever that is: the
renderers have the vertex's.) By F3DEX and by F3DEX2.

  hle_triangles.py --core parallel_n64_libretro.so --host ./lrhost [--gl ./lrhost_gl] [--vk ./lrhost_vk]
"""
import argparse, os, struct, sys, tempfile, zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_hle_dl as hle  # noqa: E402
from rdp_depths import F3DEX  # noqa: E402

F3DEX2 = (b"RSP Gfx ucode F3DEX       fifo 2.05  Yoshitaka Yasumoto 1998 Nintendo.", 0x9551177B)
VERTICES = hle.UDATA + 0x800
LIGHTS = VERTICES + 0x2000
LIST = LIGHTS + 0x100
SIZE = 32
DEPTH = 0x300000
SMOOTH, LIT = 0x200, 0x20000
RGB = ((255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0))
ALPHA = (255, 200, 80, 40)
NORMALS = ((127, 0, 0), (0, 127, 0), (0, 0, 127), (90, 90, 0))
# (what, the modes and vertices of each triangle, x, y, the w of its last vertex, tile)
CELLS = []
# the ground, from ahead of the eye to behind it: x, y and w of its vertices
# (and a wall across it, at w 2.6, that shows which is in front)
WALL = ((-480, -310, 2.6), (480, -310, 2.6), (480, 310, 2.6), (-480, 310, 2.6))
GROUND = ((-300, -110, -1.0), (300, -110, -1.0), (320, -110, 3.0), (-320, -110, 3.0))


def add(what, *triangles, **at):
    n = sum("x" not in c for c in CELLS)
    cell = {"what": what, "tris": triangles, "w": 1.0, "tile": None, "alpha": False, "pair": False, "after": False}
    if "x" not in at:
        cell["place"] = (24 + n % 6 * 46, 20 + n // 6 * 44)
    cell.update(at)
    CELLS.append(cell)


FIRST, SECOND = (0, 1, 2), (0, 2, 3)
# (these reach far over the screen: first, and the rest over them)
for mode, what in ((SMOOTH, "smooth"), (0, "flat")):
    add(what + ", to behind the eye", (mode, FIRST), (mode, (2, 3, 0)), w=-0.5, x=1, place=(60 if mode else 210, 190))
for light in (0, LIT):
    name = "lit, " if light else ""
    add(name + "smooth", (SMOOTH | light, FIRST), (SMOOTH | light, SECOND))
    add(name + "flat", (light, FIRST), (light, SECOND))
    add(name + "flat, from vertices the other has", (light, FIRST), (light, (2, 3, 0)))
    add(name + "flat, then smooth", (light, (1, 2, 0)), (SMOOTH | light, SECOND))
    add(name + "flat, by one command", (light, FIRST), (light, (2, 3, 0)), pair=True)
    add(name + "the alpha of flat ones", (light, FIRST), (light, (2, 3, 0)), alpha=True)
    add(name + "smooth, then flat", (SMOOTH | light, FIRST), (light, (2, 3, 0)))
for mode, what in ((SMOOTH, "smooth"), (0, "flat")):
    add(what + ", across the left edge", (mode, FIRST), (mode, (2, 3, 0)), x=1, place=(-12, 20 if mode else 60))
    add(what + ", across the right edge", (mode, FIRST), (mode, (2, 3, 0)), x=1, place=(300, 20 if mode else 60))
    add(what + ", across the top", (mode, FIRST), (mode, (2, 3, 0)), x=1, place=(100 if mode else 160, -12))
    add(what + ", in perspective", (mode, FIRST), (mode, (2, 3, 0)), w=2.0)
for tile in (0, 7):
    add("the second texture after tile %d" % tile, (SMOOTH, FIRST), (SMOOTH, SECOND), tile=tile)
# (by another tile, and no pixel of it drawn)
add("the second texture after an empty rectangle", (SMOOTH, FIRST), (SMOOTH, SECOND), tile=0, after=True)


# what is drawn: the cells; the ground, and that in fog; the ground through the
# near plane, by a microcode that cuts there and by one that does not (NoN)
NEAR, NON = 3, 4
# fog that goes from none to near whole over that ground, cut at the near plane:
# a corner made there has it of the triangle's vertices, not of its own depth;
# the fog's mode set as the vertices are loaded and no more as they are drawn;
# with the alpha tested, which the fog is not in; by a blender that does not fog, the shade's
# alpha a color; and fog that begins before the middle of the depth, or goes the
# other way
FOG, LOADED, TESTED, UNBLENDED, EARLY, REVERSE = range(5, 11)
# the ground through the near plane again, a triangle of it at the primitive's
# depth, before the wall, and the other, of the same vertices, at their own; and
# all of it at the farthest there is, over nothing
PRIM, FARTHEST = 11, 12
# lists that go elsewhere where a vertex is nearer than so much, by the depth it
# has on the screen or (F3DZEX) by w: green where they do, red where not
BRANCH, BRANCH_W = 13, 14
# squares put where they are by gSPModifyVertex, their depths too, over others:
# (w of the one behind, how much farther, what is placed)
PLACED = 15
PLACES = [(w, d, what) for what in ("xy", "xy, z", "z, xy", "z") for w in (1.5, 2.0, 3.0) for d in (-50, 50)]
# (the last through a viewport over a part of the screen)
PLACES += [(2.0, d, "xy, z in the smaller viewport") for d in (-50, 50)]
WS = (3.0, 2.0, 1.5, 0.5)
# (the vertex, its w, the value): the depth of one is 511 + 511 * z / w
BRANCHES = [(k, w, v) for k, w in enumerate(WS) for v in
            sorted({max(int(511 + 511 * min(max((2.5 * (w - 1) - 2.4) / w, -1), 1)) + d, 0) for d in (-200, -24, 24, 200, 400)})]
BRANCHES_W = [(k, w, v) for k, w in enumerate(WS) for v in range(5)]


def depth_at(w):
    """on the screen, of a vertex at @w"""
    return int(511 + 511 * (2.5 * (w - 1) - 2.4) / w)


def placed_scene(ex2):
    vertices, out = [], [0xED000000, 0x005003C0, 0xE7000000, 0, 0xFF10013F, hle.FB, 0xEF300000, 0, 0xFE000000, DEPTH, 0xFF10013F, DEPTH]
    out += [0xF7000000, 0xFFFCFFFC, 0xF64FC3BC, 0, 0xE7000000, 0, 0xFF10013F, hle.FB, 0xF7000000, 0x18C718C7, 0xF64FC3BC, 0, 0xE7000000, 0]
    out += [0xDC080008, hle.VP, 0xDA380007, hle.MTX, 0xDA380003, hle.MTX + 64, 0xDB0E0000, 0xFFFF, 0xD9000000, 0x200005] if ex2 else \
        [0x03800010, hle.VP, 0x01030040, hle.MTX, 0x01020040, hle.MTX + 64, 0xBC00000E, 0xFFFF, 0xB6000000, 0xFFFFFFFF, 0xB7000000, 0x205]
    out += [0xEF000CF0, 0x0F0A4230, 0xFCFFFFFF, 0xFFFE793C]
    for i, (w, farther, what) in enumerate(PLACES):
        x, y = branch_place(i)
        corners = ((x, y), (x + 30, y), (x + 30, y + 30), (x, y + 30))
        # the one behind, and the vertices to place: at another w, and where only
        # the depth is placed, there already
        for at, places, colour in ((w, corners, (250, 0, 0, 255)),
                                   (2.2, corners if what == "z" else ((150, 110), (170, 110), (170, 130), (150, 130)), (0, 250, 0, 255))):
            for px, py in places:
                vertices.append(struct.pack(">hhhHhhBBBB", int((px - 160) * at), int((120 - py) * at), int((at - 1) * 256), 0, 0, 0, *colour))
        smaller = what.endswith("viewport")
        if smaller:
            out += [0xDC080008 if ex2 else 0x03800010, LIGHTS + 0x80]
        for k in range(smaller, 2):
            out += [0x01004008 if ex2 else 0x04000000 | 4 << 10 | 63, VERTICES + 128 * i + 64 * k]
            for step in what.replace(" in the smaller viewport", "").split(", ") if k else ():
                for v, (px, py) in enumerate(corners):
                    # (a quarter of a pixel, and a fraction of the depth)
                    word = (4 * px + 2) << 16 | 4 * py + 1 if step == "xy" else (depth_at(w) + farther) << 16 | 0x8000
                    where = 0x18 if step == "xy" else 0x1C
                    # (F3DEX's by gSPMoveWord: angrylion's goes by the microcode's text for the other)
                    out += [0x02000000 | where << 16 | v * 2 if ex2 else 0xBC00000C | v * 40 + where << 8, word]
            for a, b, c in (FIRST, SECOND):
                word = a << 17 | b << 9 | c << 1
                out += [0x05000000 | word, 0] if ex2 else [0xBF000000, word]
    out += [0xE7000000, 0, 0xE9000000, 0, 0xDF000000 if ex2 else 0xB8000000, 0]
    return struct.pack(">%dI" % len(out), *out), b"".join(vertices)


# two triangles of one command over each other, with no depth: which is over
# which, for one command and two, and for four corners; then a quad of one color,
# by the command that is a line in L3DEX
PAIRS = 16
PAIRED = ("a pair", "two pairs", "a quad", "a quad from vertex 0, one half", "a quad from vertex 0, the other")
# Turbo3D's: squares it is given where they go on the screen, wound either way,
# over ones it transforms: (w of the one behind, how much farther, wound the other way)
TURBO = 17
TURBOS = [(w, d, r) for w in (1.5, 2.0, 3.0) for d in (-50, 50) for r in (0, 1)]


def pairs_scene(ex2):
    vertices, out = [], [0xED000000, 0x005003C0, 0xE7000000, 0, 0xFF10013F, hle.FB, 0xEF300000, 0, 0xF7000000, 0x18C718C7, 0xF64FC3BC, 0, 0xE7000000, 0]
    out += [0xDC080008, hle.VP, 0xDA380007, hle.MTX, 0xDA380003, hle.MTX + 64, 0xDB0E0000, 0xFFFF, 0xD9000000, 0x200004] if ex2 else \
        [0x03800010, hle.VP, 0x01030040, hle.MTX, 0x01020040, hle.MTX + 64, 0xBC00000E, 0xFFFF, 0xB6000000, 0xFFFFFFFF, 0xB7000000, 0x204]
    out += [0xEF000CF0, 0x0F0A4000, 0xFCFFFFFF, 0xFFFE793C]

    def pair(first, second):
        words = [a << 17 | b << 9 | c << 1 for a, b, c in (first, second)]
        return [(0x06000000 if ex2 else 0xB1000000) | words[0], words[1]]
    for i, what in enumerate(PAIRED):
        x, y = branch_place(i)
        for colour in ((250, 0, 0, 255), (0, 250, 0, 255), (0, 0, 250, 255), (250, 250, 0, 255)):
            for px, py in ((x, y), (x + 30, y), (x + 30, y + 30), (x, y + 30)):
                vertices.append(struct.pack(">hhhHhhBBBB", 2 * (px - 160), 2 * (120 - py), 256, 0, 0, 0, *colour))
        out += [0x01010020 if ex2 else 0x04000000 | 16 << 10 | 255, VERTICES + 256 * i]
        if "vertex 0" in what:
            # (0xB5: with this vertex its word is a line's)
            out += pair(FIRST, SECOND) if ex2 else [0xB5000000, 0 << 25 | 1 << 17 | 2 << 9 | 3 << 1]
        elif what == "a quad":
            # (F3DEX2's is a pair by another name)
            out += [0x07000000 | pair((0, 1, 2), (4, 5, 6))[0] & 0xFFFFFF, pair((0, 1, 2), (4, 5, 6))[1]] if ex2 else pair((0, 1, 2), (4, 5, 6))
        else:
            out += pair((0, 1, 2), (4, 5, 6))
        if what == "two pairs":
            out += pair((8, 9, 10), (12, 13, 14))
    out += [0xE7000000, 0, 0xE9000000, 0, 0xDF000000 if ex2 else 0xB8000000, 0]
    return struct.pack(">%dI" % len(out), *out), b"".join(vertices)


def turbo_scene():
    """its list, and what the list is of, from LIST + 0x800 on"""
    things = bytearray()

    def put(data):
        at = LIST + 0x800 + len(things)
        things.extend(data.ljust(len(data) + 7 & ~7, b"\0"))
        return at
    mode = (0x00000CF0, 0x0F0A4230)
    start = put(struct.pack(">26I", 0xED000000, 0x005003C0, 0xFF10013F, hle.FB, 0xEF300000, 0, 0xFE000000, DEPTH, 0xFF10013F, DEPTH,
                            0xF7000000, 0xFFFCFFFC, 0xF64FC3BC, 0, 0xE7000000, 0, 0xFF10013F, hle.FB, 0xF7000000, 0x18C718C7, 0xF64FC3BC, 0, 0xE7000000, 0, 0, 0))
    combine = put(struct.pack(">6I", 0xE7000000, 0, 0xFCFFFFFF, 0xFFFE793C, 0, 0))
    end = put(struct.pack(">6I", 0xE7000000, 0, 0xE9000000, 0, 0, 0))
    # (all that is of its first half word: the other way round in the word)
    whole = put(struct.pack(">HHI2I16I8hI", 0xFFFF, 0, 0, 0x00300000, 0, *([0] * 16 + [640, 480, 0x1FF, 0, 640, 480, 0x1FF, 0, start])))
    # flag, triangles, where the vertices go, how many: from the last byte of the word
    def state(screen, cull, count, commands, mode=mode):
        return put(struct.pack(">2I4B3I", 0x2000 if cull else 0, 0, 4, 0, count, 2 if screen else 0, commands, *mode) +
                   hle.matrix([[1 / 160.0, 0, 0, 0], [0, 1 / 120.0, 0, 0], [0, 0, 2.5 / 256, 1 / 256.0], [0, 0, -2.4, 1]]))
    triangles = [put(bytes((a, b, c, 0, d, e, f, 0))) for (a, b, c), (d, e, f) in ((FIRST, SECOND), (FIRST[::-1], SECOND[::-1]))]
    out = []
    for i, (w, farther, other) in enumerate(TURBOS):
        x, y = branch_place(i)
        corners = ((x, y), (x + 30, y), (x + 30, y + 30), (x, y + 30))
        behind = put(b"".join(struct.pack(">hhhHhhBBBB", int((px - 160) * w), int((120 - py) * w), int((w - 1) * 256), 0, 0, 0, 250, 0, 0, 255) for px, py in corners))
        placed = put(b"".join(struct.pack(">hhIhhBBBB", 4 * px, 4 * py, depth_at(w) + farther << 16, 0, 0, 0, 250, 0, 255) for px, py in corners))
        # (the one placed asks for what faces away to be left out: it is not)
        out += [0 if out else whole, state(0, 0, 2, combine), behind, triangles[0], 0, state(1, 1, 2, combine), placed, triangles[other]]
    # with a texture, red on its left and blue on its right, placed and not,
    # and a rectangle of it by the object's own commands
    for i, screen in ((len(TURBOS), 1), (len(TURBOS) + 1, 0)):
        x, y = branch_place(i)
        rx, ry = branch_place(i + 2)
        commands = [0xE7000000, 0, 0xFCFFFFFF, 0xFFFCF279, 0xFD100007, hle.TEX, 0xF5100400, 0x07000000, 0xE6000000, 0, 0xF4000000, 0x0701C01C,
                    0xE7000000, 0, 0xF5100400, 0x000C0030, 0xF2000000, 0x0001C01C]
        if screen:
            # (with no perspective, which a rectangle has nothing for)
            commands += [0xEF000CF0, 0x0F0A4000, 0xE4000000 | 4 * (rx + 30) << 12 | 4 * (ry + 30), 4 * rx << 12 | 4 * ry, 0, 273 << 16 | 273, 0xE7000000, 0, 0xEF080CF0, 0x0F0A4000]
        corners = [struct.pack(">hhIhhBBBB", 4 * px, 4 * py, 500 << 16, s, t, 0, 250, 0, 255) if screen else
                   struct.pack(">hhhHhhBBBB", 2 * (px - 160), 2 * (120 - py), 256, 0, s, t, 0, 250, 0, 255)
                   for px, py, s, t in ((x, y, 0, 0), (x + 30, y, 256, 0), (x + 30, y + 30, 256, 256), (x, y + 30, 0, 256))]
        out += [0, state(screen, 0, 2, put(struct.pack(">%dI" % len(commands), *commands) + bytes(8)), (0x00080CF0, 0x0F0A4000)), put(b"".join(corners)), triangles[0]]
    out += [0, state(0, 0, 0, end), 0, 0, 0, 0, 0, 0]
    return struct.pack(">%dI" % len(out), *out).ljust(0x800, b"\0") + bytes(things)


# T3DUX's: a square of colors at the corners and one of a flat color, each
# nearer than the other in half of the cells; and textures, of four bits by the
# triangles' own palettes, by corners the triangles say the numbers of
UX = 18
UXS = [(w, flat) for w in (1.5, 2.0, 3.0) for flat in (0, 1)]


def ux_scene():
    """as turbo_scene's"""
    things = bytearray()

    def put(data):
        at = LIST + 0x800 + len(things)
        things.extend(data.ljust(len(data) + 7 & ~7, b"\0"))
        return at

    def commands(*words):
        return put(struct.pack(">%dI" % len(words), *words) + bytes(8))
    # one colour of each palette is in the texture
    tlut = put(struct.pack(">64H", *([c for c in (0xF801, 0x07C1, 0x003F, 0xFFC1) for _ in range(16)])))
    texels = put(struct.pack(">8I", *([0x11111111] * 8)))
    halves = put(struct.pack(">8H", *([0xF801] * 4 + [0x003F] * 4)) * 8)
    start = commands(0xED000000, 0x005003C0, 0xFF10013F, hle.FB, 0xEF300000, 0, 0xFE000000, DEPTH, 0xFF10013F, DEPTH,
                     0xF7000000, 0xFFFCFFFC, 0xF64FC3BC, 0, 0xE7000000, 0, 0xFF10013F, hle.FB, 0xF7000000, 0x18C718C7, 0xF64FC3BC, 0, 0xE7000000, 0)
    whole = put(struct.pack(">HHI2I16I8hI", 0xFFFF, 0, 0, 0x00300000, 0, *([0] * 16 + [640, 480, 0x1FF, 0, 640, 480, 0x1FF, 0, start])))

    def state(flat, textured, vertices, triangles, what, mode=(0x00000CF0, 0x0F0A4230)):
        return put(struct.pack(">I8B3I", 0, 0 if flat else 1, 0 if textured else 1, vertices, 0, triangles, 0, 0, 0, what, *mode) +
                   hle.matrix([[1 / 160.0, 0, 0, 0], [0, 1 / 120.0, 0, 0], [0, 0, 2.5 / 256, 1 / 256.0], [0, 0, -2.4, 1]]))

    def places(x, y, w):
        return b"".join(struct.pack(">3hH", int((px - 160) * w), int((120 - py) * w), int((w - 1) * 256), 0)
                        for px, py in ((x, y), (x + 30, y), (x + 30, y + 30), (x, y + 30)))
    shade = commands(0xE7000000, 0, 0xFCFFFFFF, 0xFFFE793C)
    out = []
    for i, (w, flat) in enumerate(UXS):
        x, y = branch_place(i)
        # the flat colour is the fifth's, and none of the corners'
        colours = put(struct.pack(">8B", 250, 0, 0, 255, 0, 250, 0, 255) + struct.pack(">8B", 0, 0, 250, 255, 250, 250, 0, 255) + struct.pack(">4B", 250, 0, 250, 255))
        triangles = put(b"".join(bytes((a, b, c, 4, 0, 0, 0, 0)) for a, b, c in (FIRST[::-1], SECOND[::-1])))
        for at in (w, w + 0.25):
            f = flat ^ (at != w)
            out += [0 if out else whole, state(f, 0, 4, 2, shade), put(places(x, y, at)), triangles, colours, 0]
    decal = (0xE7000000, 0, 0xFCFFFFFF, 0xFFFCF279)
    corners = struct.pack(">8h", 0, 0, 256, 0, 256, 256, 0, 256)
    # (the corners are numbered from after the vertices' colours)
    for i, persp in ((len(UXS), 1), (len(UXS) + 1, 0)):
        load = commands(*decal + (0xFD100007, halves, 0xF5100400, 0x07000000, 0xE6000000, 0, 0xF4000000, 0x0701C01C, 0xE7000000, 0,
                                  0xF5100400, 0x000C0030, 0xF2000000, 0x0001C01C))
        triangles = put(b"".join(bytes((a, b, c, 0, a + 4, b + 4, c + 4, 0)) for a, b, c in (FIRST[::-1], SECOND[::-1])))
        out += [0, state(0, 1, 4, 2, load, (0x00080CF0 if persp else 0x00000CF0, 0x0F0A4000)), put(places(*branch_place(i) + (2.0,))), triangles, put(b"\xFF" * 16 + corners), 0]
    # (two palettes in one object, and the last stays for the next)
    load = commands(*decal + (0xFD100000, tlut, 0xF5000100, 0x07000000, 0xE8000000, 0, 0xF0000000, 0x070FC000, 0xE7000000, 0,
                              0xFD500000 | 1, texels, 0xF5500200, 0x07000000, 0xE6000000, 0, 0xF4000000, 0x0700E01C, 0xE7000000, 0,
                              0xF5400200, 0x000C0030, 0xF2000000, 0x0001C01C))
    mode = 0x00088CF0, 0x0F0A4000
    triangles = put(b"".join(bytes((a, b, c, 0, a + 4, b + 4, c + 4, pal)) for (a, b, c), pal in ((FIRST[::-1], 1), (SECOND[::-1], 2))))
    out += [0, state(0, 1, 4, 2, load, mode), put(places(*branch_place(len(UXS) + 2) + (2.0,))), triangles, put(b"\xFF" * 16 + corners), 0]
    triangles = put(b"".join(bytes((a, b, c, 0, a + 4, b + 4, c + 4, pal)) for (a, b, c), pal in ((FIRST[::-1], 0), (SECOND[::-1], 3))))
    out += [0, state(0, 1, 4, 2, 0, mode), put(places(*branch_place(len(UXS) + 3) + (2.0,))), triangles, put(b"\xFF" * 16 + corners), 0]
    out += [0, state(0, 0, 0, 0, commands(0xE7000000, 0, 0xE9000000, 0)), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]
    return struct.pack(">%dI" % len(out), *out).ljust(0x800, b"\0") + bytes(things)


# lists that gSPCullDisplayList ends, or not: by the vertices it has, and the
# first of them, a square after it in the same list. As F3DEX 0.95 has it too
CULLED = 19
CULLED_095 = 20
(INSIDE, LEFT, RIGHT, ABOVE, BELOW) = ((160, 120), (-60, 120), (380, 120), (160, -60), (160, 300))
CULLS = [("inside", 0, [INSIDE] * 4), ("to the left", 0, [LEFT] * 4), ("to the right", 0, [RIGHT] * 4), ("above", 0, [ABOVE] * 4),
         ("below", 0, [BELOW] * 4), ("one, inside", 0, [INSIDE]), ("one, to the right", 0, [RIGHT]), ("the first inside", 0, [INSIDE] + [RIGHT] * 3),
         ("the last inside", 0, [LEFT] * 3 + [INSIDE]), ("all around", 0, [LEFT, RIGHT, ABOVE, BELOW]), ("two sides", 0, [LEFT, LEFT, RIGHT, RIGHT]),
         ("later ones, to the right", 20, [RIGHT] * 4), ("later ones, inside", 20, [INSIDE] * 4)]
# F3DLP.Rej's eighty vertices: squares of the last of them, and of the first
REJECT = 21
REJECTS = [0, 16, 32, 48, 60, 64, 68, 72, 76]


def list_of_lists(ex2, geometry):
    """the start of a scene's list, with no depth"""
    out = [0xED000000, 0x005003C0, 0xE7000000, 0, 0xFF10013F, hle.FB, 0xEF300000, 0, 0xF7000000, 0x18C718C7, 0xF64FC3BC, 0, 0xE7000000, 0]
    out += [0xDC080008, hle.VP, 0xDA380007, hle.MTX, 0xDA380003, hle.MTX + 64, 0xDB0E0000, 0xFFFF, 0xD9000000, 0x200000 | geometry] if ex2 else \
        [0x03800010, hle.VP, 0x01030040, hle.MTX, 0x01020040, hle.MTX + 64, 0xBC00000E, 0xFFFF, 0xB4000000, 0xFFFF, 0xB6000000, 0xFFFFFFFF, 0xB7000000, 0x200 | geometry]
    return out + [0xEF000CF0, 0x0F0A4000, 0xFCFFFFFF, 0xFFFE793C]


def load(ex2, address, n, first):
    return [0x01000000 | n << 12 | 2 * (first + n) if ex2 else 0x04000000 | 2 * first << 16 | n << 10 | 16 * n - 1, address]


def square(ex2, first):
    out = []
    for tri in (FIRST, SECOND):
        a, b, c = (first + v for v in tri)
        word = a << 17 | b << 9 | c << 1
        out += [0x05000000 | word, 0] if ex2 else [0xBF000000, word]
    return out


def corners_of(places, colour):
    return b"".join(struct.pack(">hhhHhhBBBB", 2 * (px - 160), 2 * (120 - py), 256, 0, 0, 0, *colour) for px, py in places)


def culled_scene(ex2, old):
    vertices, lists = b"", []
    out = list_of_lists(ex2, 4)
    for i, (_, first, places) in enumerate(CULLS):
        x, y = branch_place(i)
        last = first + len(places) - 1
        lists.append(load(ex2, VERTICES + len(vertices), len(places), first) +
                     ([0x03000000 | 2 * first, 2 * last] if ex2 else [0xBE000000 | 40 * first, 40 * (last + 1)] if old else [0xBE000000 | 2 * first, 2 * last]) +
                     load(ex2, VERTICES + len(vertices) + 16 * len(places), 4, 0) + square(ex2, 0) + [0xDF000000 if ex2 else 0xB8000000, 0])
        vertices += corners_of(places, (250, 0, 0, 255)) + corners_of(((x, y), (x + 30, y), (x + 30, y + 30), (x, y + 30)), (0, 250, 0, 255))
    at = LIST + 4 * (len(out) + 2 * len(lists) + 6)
    for one in lists:
        out += [0xDE000000 if ex2 else 0x06000000, at]
        at += 4 * len(one)
    out += [0xE7000000, 0, 0xE9000000, 0, 0xDF000000 if ex2 else 0xB8000000, 0] + sum(lists, [])
    return struct.pack(">%dI" % len(out), *out), vertices


def reject_scene():
    vertices, out = b"", list_of_lists(0, 4)
    for first in (0, 20, 40, 60):
        places = []
        for k in range(20):
            x, y = branch_place((first + k) // 4)
            places.append(((x, y), (x + 30, y), (x + 30, y + 30), (x, y + 30))[k % 4])
        out += load(0, 0x01000000 | VERTICES + len(vertices), 20, first)
        vertices += corners_of(places, (250 - 3 * first, 0, 3 * first + 60, 255))
    for first in REJECTS:
        out += square(0, first)
    # what the next task, whose vertices go by it, starts without
    out += [0xBC000406, 0x00100000]
    out += [0xE7000000, 0, 0xE9000000, 0, 0xB8000000, 0]
    return struct.pack(">%dI" % len(out), *out), vertices


def turbo_text():
    """what the renderers know Turbo3D's by: the sum of its first 3 KB, and the
    CRC of its 4 KB, as words the other way round"""
    text = bytearray(struct.pack("<I", 0x1F120BBB).ljust(0x1000, b"\0"))
    # four bytes for the CRC: each bit's part of it, solved for
    want = 0x2BDCFC8A ^ zlib.crc32(bytes(text))
    rows = []
    for bit in range(32):
        text[0xFFC + bit // 8] ^= 1 << bit % 8
        rows.append((zlib.crc32(bytes(text)), 1 << bit))
        text[0xFFC + bit // 8] ^= 1 << bit % 8
    base, basis, bits = zlib.crc32(bytes(text)), {}, 0
    for value, mask in ((r ^ base, m) for r, m in rows):
        for top in sorted(basis, reverse=True):
            if value >> top & 1:
                value, mask = value ^ basis[top][0], mask ^ basis[top][1]
        basis[value.bit_length() - 1] = value, mask
    for top in sorted(basis, reverse=True):
        if want >> top & 1:
            want, bits = want ^ basis[top][0], bits ^ basis[top][1]
    text[0xFFC:] = struct.pack("<I", bits)
    assert zlib.crc32(bytes(text)) == 0x2BDCFC8A
    return b"".join(text[k:k + 4][::-1] for k in range(0, len(text), 4))


def branches(ground):
    return BRANCHES_W if ground == BRANCH_W else BRANCHES


def branch_place(i):
    return 20 + i % 7 * 40, 20 + i // 7 * 48


def branch_scene(ex2, ground):
    """a cell for each branch, by the vertices 0 to 3; a triangle of the first
    three at the primitive's depth before them"""
    call, end, half, less = (0xDE000000, 0xDF000000, 0xE1000000, 0x04) if ex2 else (0x06000000, 0xB8000000, 0xB4000000, 0xB0)
    head = [0xED000000, 0x005003C0, 0xE7000000, 0, 0xFF10013F, hle.FB, 0xEF300000, 0, 0xF7000000, 0x18C718C7, 0xF64FC3BC, 0, 0xE7000000, 0]
    head += [0xDC080008, hle.VP, 0xDA380007, hle.MTX, 0xDA380003, hle.MTX + 64, 0xDB0E0000, 0xFFFF, 0xD9000000, 0x200004] if ex2 else \
        [0x03800010, hle.VP, 0x01030040, hle.MTX, 0x01020040, hle.MTX + 64, 0xBC00000E, 0xFFFF, 0xB6000000, 0xFFFFFFFF, 0xB7000000, 0x204]
    head += [0xEF000CF0, 4, 0xEE000000, 0x7FFF0000, 0xFCFFFFFF, 0xFFFE793C, 0x01004008 if ex2 else 0x04000000 | 4 << 10 | 63, VERTICES]
    head += [0x05000000 | 1 << 9 | 2 << 1, 0] if ex2 else [0xBF000000, 1 << 9 | 2 << 1]
    head += [0xE7000000, 0, 0xEF300000, 0]
    lists, at = [], LIST + 4 * (len(head) + 2 * len(branches(ground)) + 6)
    for i, (vtx, _, value) in enumerate(branches(ground)):
        x, y = branch_place(i)
        rect = [0xF6000000 | (x + 31) * 4 << 12 | (y + 31) * 4, x * 4 << 12 | y * 4, 0xE7000000, 0, end, 0]
        one = [half, 0, less << 24 | vtx * 5 << 12 | vtx * 2, value << (0 if ground == BRANCH_W else 16), 0xF7000000, 0xF801F801] + rect
        one[1] = at + 4 * (len(lists) + len(one))
        head += [call, at + 4 * len(lists)]
        lists += one + [0xF7000000, 0x07C107C1] + rect
    words = head + [0xE7000000, 0, 0xE9000000, 0, end, 0] + lists
    vertices = b"".join(struct.pack(">hhhHhhBBBB", 8 * k, 8 * (k & 1), int((w - 1) * 256), 0, 0, 0, 255, 255, 255, 255) for k, w in enumerate(WS))
    return struct.pack(">%dI" % len(words), *words), vertices


def scene(ex2, ground):
    """the list and its vertices"""
    if ground == PLACED:
        return placed_scene(ex2)
    if ground == PAIRS:
        return pairs_scene(ex2)
    if ground == TURBO:
        return turbo_scene(), b""
    if ground == UX:
        return ux_scene(), b""
    if ground in (CULLED, CULLED_095):
        return culled_scene(ex2, ground == CULLED_095)
    if ground == REJECT:
        return reject_scene()
    if ground in (BRANCH, BRANCH_W):
        return branch_scene(ex2, ground)
    out, vertices = [], []

    def cmd(a, b=0):
        out.extend([a & 0xFFFFFFFF, b & 0xFFFFFFFF])

    cmd(0xED000000, 0x005003C0)
    cmd(0xE7000000)
    cmd(0xFF10013F, hle.FB)
    cmd(0xEF300000)
    if ground in (NEAR, NON, PRIM, FARTHEST):
        cmd(0xFE000000, DEPTH)
        cmd(0xFF10013F, DEPTH)
        cmd(0xF7000000, 0xFFFCFFFC)
        cmd(0xF64FC3BC)
        cmd(0xE7000000)
        cmd(0xFF10013F, hle.FB)
    cmd(0xF7000000, 0x18C718C7)
    cmd(0xF64FC3BC)
    cmd(0xE7000000)
    # the texture: 8x8, half of it red and half blue
    cmd(0xEF0000F0 | 6 << 9, 0)
    cmd(0xFD100007, hle.TEX)
    cmd(0xF5100400, 0x05000000)
    cmd(0xE6000000)
    cmd(0xF4000000, 0x0501C01C)
    cmd(0xE7000000)
    # the viewport, the matrices; one light, and the ambient one
    for a, b in (((0xDC080008, hle.VP), (0xDA380007, hle.MTX), (0xDA380003, hle.MTX + 64), (0xDB020000, 24),
                  (0xDC08060A, LIGHTS), (0xDC08090A, LIGHTS + 16), (0xDB0E0000, 0xFFFF)) if ex2 else
                 ((0x03800010, hle.VP), (0x01030040, hle.MTX), (0x01020040, hle.MTX + 64), (0xBC000002, 0x80000040),
                  (0x03860010, LIGHTS), (0x03880010, LIGHTS + 16), (0xBC00000E, 0xFFFF))):
        cmd(a, b)
    # the clip ratio, 2 as the games have it
    for at, ratio in ((4, 2), (12, 2), (20, 0xFFFE), (28, 0xFFFE)):
        cmd(0xDB040000 | at if ex2 else 0xBC000004 | at << 8, ratio)

    def geometry(mode):
        if ex2:
            cmd(0xD9000000)
            cmd(0xD9FFFFFF, 4 | mode & (LIT | 0x10001) | (0x200000 if mode & SMOOTH else 0))
        else:
            cmd(0xB6000000, 0xFFFFFFFF)
            cmd(0xB7000000, 4 | mode)

    def texture(on, tile):
        cmd((0xD7000000 | on << 1 if ex2 else 0xBB000000 | on) | tile << 8, 0x80008000 if on else 0)

    if ground:
        # smooth, and with fog: from the depth, in the shade's alpha
        for k, (x, y, w) in enumerate(GROUND):
            vertices.append(struct.pack(">hhhHhhBBBB", x, y, int((w - 1) * 256), 0, 0, 0, *(RGB[k] + (255,))))
        cmd(0xEF000CF0, 0)
        cmd(0xFCFFFFFF, 0xFFFE793C)
        texture(0, 0)
        geometry(SMOOTH)
        if ground in (NEAR, NON, PRIM, FARTHEST):
            cmd(0xEF000CF0, 0x0F0A4230 | (4 if ground >= PRIM else 0))
            cmd(0xEE000000, 0x7FFF0000 if ground == FARTHEST else 0x08000000)
            geometry(SMOOTH | 1)
        elif ground > 1:
            cmd(0xEF100CF0, (0x0F0A4000 if ground == UNBLENDED else 0xCB024000) | (ground == TESTED))
            if ground == UNBLENDED:
                cmd(0xFC000000 | 5 << 20 | 11 << 15 | 7 << 12 | 7 << 9 | 5 << 5 | 11,
                    15 << 28 | 15 << 24 | 7 << 21 | 7 << 18 | 7 << 15 | 7 << 12 | 4 << 9 | 7 << 6 | 7 << 3 | 4)
                cmd(0xFB000000, 0xFFFFFFFF)                                  # ENVIRONMENT by the shade's alpha
            if ground == TESTED:
                # PRIMITIVE's alpha, just over the threshold; the fog colour's is none
                cmd(0xFCFFFFFF, 0xFFFE763B)
                cmd(0xFA000000, 0x00000090)
                cmd(0xF9000000, 0x00000080)
            cmd(0xF8000000, 0xFFFFFF00 if ground == TESTED else 0xFFFFFFFF)
            cmd(0xDB080000 if ex2 else 0xBC000008, {EARLY: 100 << 16 | 120, REVERSE: 0xFF00 << 16 | 0x100}.get(ground, 256 << 16) if ground >= FOG else 1024 << 16 | 80)
            geometry(SMOOTH | 0x10000)
        cmd(0x01004008 if ex2 else 0x04000000 | 4 << 10 | 63, VERTICES)
        if ground == LOADED:
            geometry(SMOOTH)
        for a, b, c in (FIRST, SECOND):
            word = a << 17 | b << 9 | c << 1
            cmd(*((0x05000000 | word, 0) if ex2 else (0xBF000000, word)))
            if ground == PRIM:
                cmd(0xE7000000)
                cmd(0xEF000CF0, 0x0F0A4230)
        if ground in (NEAR, NON, PRIM):
            for x, y, w in WALL:
                vertices.append(struct.pack(">hhhHhhBBBB", x, y, int((w - 1) * 256), 0, 0, 0, 200, 40, 220, 255))
            cmd(0x01004008, VERTICES + 64)
            for a, b, c in (FIRST, SECOND):
                cmd(0x05000000 | a << 17 | b << 9 | c << 1)
    for n, cell in enumerate(CELLS if not ground else ()):
        x, y = cell["place"]
        lit = cell["tris"][0][0] & LIT
        for k, (px, py) in enumerate(((x, y + SIZE), (x + SIZE, y + SIZE), (x + SIZE, y), (x, y))):
            # the matrix makes w of z
            w = cell["w"] if k == 2 else 1.0
            colour = struct.pack(">bbbB", *(NORMALS[k] + (ALPHA[k],))) if lit else struct.pack(">BBBB", *(RGB[k] + (ALPHA[k],)))
            scale = w if w > 0 else 1.0
            vertices.append(struct.pack(">hhhHhh", int((px - 160) * scale), int((120 - py) * scale), int((w - 1) * 256), 0, 0x66, 0xA0) + colour)
        cmd(0xE7000000)
        if cell["tile"] is None:
            cmd(0xEF000CF0, 0)
            if cell["alpha"]:
                cmd(0xFA000000, 0xFFFFFFFF)
                cmd(0xFC35FE6B, 0xFFFFF9FC)                                  # PRIMITIVE by the shade's alpha
            else:
                cmd(0xFCFFFFFF, 0xFFFE793C)                                  # SHADE
            texture(0, 0)
        else:
            # TEXEL0 and then the second one alone, in perspective: the texel is
            # red by the first tile, and without the shift or the offset (rdp_lists.py)
            cmd(0xEF180CF0, 0)
            cmd(0xFCFFFFFF, 0xFFFCF279)
            first, second = cell["tile"], cell["tile"] + 1 & 7
            cmd(0xF5100400, first << 24 | 0x000C0030)
            cmd(0xF2000000, first << 24 | 0x1C01C)
            cmd(0xF5100400, second << 24 | 0x000C003F)
            cmd(0xF2018000, second << 24 | 0x3401C)
            texture(1, first)
            if cell["after"]:
                cmd(0xE4000000 | 400 << 12 | 400, 4 << 24 | 400 << 12 | 400)
                cmd(0xE1000000 if ex2 else 0xB4000000, 0)
                cmd(0xF1000000 if ex2 else 0xB3000000, 0x04000400)
        # (vertices are lit as they are loaded)
        geometry(SMOOTH | lit)
        cmd(0x01004008 if ex2 else 0x04000000 | 4 << 10 | 63, VERTICES + 64 * n)
        words = [a << 17 | b << 9 | c << 1 for _, (a, b, c) in cell["tris"]]
        if cell["pair"]:
            geometry(cell["tris"][0][0])
            cmd((0x06000000 if ex2 else 0xB1000000) | words[0], words[1])
        else:
            for (mode, _), word in zip(cell["tris"], words):
                geometry(mode)
                cmd(*((0x05000000 | word, 0) if ex2 else (0xBF000000, word)))
    cmd(0xE7000000)
    cmd(0xE9000000)
    cmd(0xDF000000 if ex2 else 0xB8000000)
    return struct.pack(">%dI" % len(out), *out), b"".join(vertices)


def cartridge(path, ex2, ground):
    words, vertices = scene(ex2, ground)
    text, first = F3DEX2 if ex2 else F3DEX
    assert len(vertices) <= LIGHTS - VERTICES
    # the near plane, as F3DEX2's data has it
    data = bytearray((b"\0" * 0x40 + text + b"\0").ljust(0x800, b"\0"))
    if ground == NON:
        data = bytearray(data.replace(b"F3DEX    ", b"F3DEX.NoN"))
    if ground == BRANCH_W:
        data = bytearray(data.replace(b"F3DEX       fifo 2.05 ", b"F3DZEX.NoN  fifo 2.06H"))
    if ground in (BRANCH, BRANCH_W):
        # (what angrylion's knows them by: the microcode's text reads it so)
        data[0x700:0x708] = struct.pack(">2I", 0x94000380, 0x84000006 if ground == BRANCH_W else 0x8C00001C)
    ucode = struct.pack(">I", first).ljust(0x1000, b"\0")
    if ground == REJECT:
        data = bytearray((b"\0" * 0x40 + b"RSP Gfx ucode F3DLP.Rej     1.21 Yoshitaka Yasumoto Nintendo.").ljust(0x800, b"\0"))
    if ground == CULLED_095:
        # (what angrylion's knows it by: how its text has the command 0xB4)
        data = bytearray((b"\0" * 0x40 + b"RSP Gfx ucode F3DEX         0.95 Yoshitaka Yasumoto Nintendo.").ljust(0xDC, b"\0") + struct.pack(">I", 0x1180)).ljust(0x800, b"\0")
        ucode = struct.pack(">2I", first, 0x201D0110).ljust(0x100, b"\0") + struct.pack(">3I", 0x08000000, 0xA7B80002, -(0x201D0110 + 0x08000000 + 0xA7B80002) & 0xFFFFFFFF).ljust(0xF00, b"\0")
    if ground == UX:
        data = bytearray((b"\0" * 0x40 + b"T3DUX-0.85 Y.Yasumoto Nintendo").ljust(0x800, b"\0"))
    if ground >= NEAR and ground not in (TURBO, UX, CULLED_095, REJECT):
        data[0x1a8:0x1b0] = struct.pack(">4h", 0, 0, int(ground not in (NON, BRANCH_W)), 1)
        # (and what angrylion's knows such data by: the constants after it, 2.08's)
        data[0x1b0:0x1d0] = struct.pack(">16H", 0xFFFF, 4, 8, 0x7F00, 0, 0, 0, 0, 0, 0, 0x1000, 0x1CC, 0, 0xFFF8, 0, 0x20)
    # z is as near as the near plane at w 1.4
    z = (2.5 / 256, -2.4) if ground >= NEAR else (0.001, 0)
    lights = struct.pack(">BBBxBBBxbbbx4x", 200, 120, 250, 200, 120, 250, 110, 50, 20) + struct.pack(">BBBxBBBx8x", 30, 40, 5, 30, 40, 5)
    # x, y as they are; z makes only w: clip w = 1 + z / 256
    hle.cartridge(path, False, "HLE TRIANGLES", control=0x3302, areas={
        hle.DL: words[:0x800] if ground in (TURBO, UX) else struct.pack(">4I", 0xDE010000 if ex2 else 0x06010000, LIST, 0xDF000000 if ex2 else 0xB8000000, 0),
        hle.MTX: hle.matrix([[1 / 160.0, 0, 0, 0], [0, 1 / 120.0, 0, 0], [0, 0, z[0], 1 / 256.0], [0, 0, z[1], 1]]) +
        hle.matrix([[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0], [0, 0, 0, 1]]),
        hle.TEX: struct.pack(">8H", *([0xF801] * 4 + [0x003F] * 4)) * 8,
        hle.UCODE: turbo_text() if ground == TURBO else ucode,
        hle.UDATA: bytes(data),
        VERTICES: vertices.ljust(LIGHTS - VERTICES, b"\0") + (lights.ljust(0x80, b"\0") +
                                                              struct.pack(">8h", 480, 360, 0x1FF, 0, 800, 480, 0x1FF, 0)).ljust(LIST - LIGHTS, b"\0") + words})


def points(ground):
    """(what, x, y), one near the middle of each triangle and on the screen"""
    out = []
    if ground:
        if ground in (BRANCH, BRANCH_W):
            return [("the vertex at w %.1f, less than %d" % (w, v), branch_place(i)[0] + 16, branch_place(i)[1] + 16) for i, (_, w, v) in enumerate(branches(ground))]
        if ground == PAIRS:
            return [(what, branch_place(i)[0] + (9 if "other" in what else 22), branch_place(i)[1] + (22 if "other" in what else 9)) for i, what in enumerate(PAIRED)]
        if ground in (CULLED, CULLED_095):
            return [("the list by vertices %s" % what, branch_place(i)[0] + 15, branch_place(i)[1] + 15) for i, (what, _, _) in enumerate(CULLS)]
        if ground == REJECT:
            return [("the square of vertices from %d" % first, branch_place(first // 4)[0] + 15, branch_place(first // 4)[1] + 15) for first in REJECTS]
        if ground == UX:
            return [("the %s at w %.1f, by the other" % ("flat one" if flat else "shaded one", w), branch_place(i)[0] + dx, branch_place(i)[1] + dy)
                    for i, (w, flat) in enumerate(UXS) for dx, dy in ((27, 2), (2, 27), (21, 9))] + \
                   [("%s, %s" % (what, side), branch_place(len(UXS) + k)[0] + dx, branch_place(len(UXS) + k)[1] + 9 + 12 * (dx < 9))
                    for k, what in enumerate(("textured", "textured without perspective", "by palettes", "by the last palette and one")) for side, dx in (("left", 5), ("right", 24))]
        if ground == TURBO:
            return [("the one placed, by one at w %.1f, %d farther%s" % (w, d, ", the other way" if r else ""), branch_place(i)[0] + dx, branch_place(i)[1] + dy)
                    for i, (w, d, r) in enumerate(TURBOS) for dx, dy in ((22, 9), (9, 22))] + \
                   [("the %s's %s" % (what, side), branch_place(len(TURBOS) + k)[0] + dx, branch_place(len(TURBOS) + k)[1] + 9)
                    for k, what in enumerate(("textured one placed", "textured one", "rectangle")) for side, dx in (("left", 6), ("right", 24))]
        if ground == PLACED:
            return [("the %s placed, by one at w %.1f, %d farther" % (what, w, d), branch_place(i)[0] + dx, branch_place(i)[1] + dy)
                    for i, (w, d, what) in enumerate(PLACES) for dx, dy in ((22, 9), (9, 22))]
        if ground in (NEAR, NON, PRIM, FARTHEST):
            return [("the ground at %d, %d" % (x, y), x, y) for y in (150, 160, 191, 204, 214, 228) for x in (24, 90, 160, 230, 296)]
        return [("the ground%s at %d, %d" % (", in fog," if ground > 1 else "", x, y), x, y)
                for y in ((172, 178, 184, 190) if ground >= FOG else (180, 196, 212, 228)) for x in (24, 90, 160, 230, 296)]
    for cell in CELLS:
        x, y = cell["place"]
        for k, (dx, dy) in enumerate(((21, 21), (13, 11))):
            if cell["w"] < 0:
                # by the vertex the other triangle has not: they lie over each other
                (ax, ay), (bx, by), (cx, cy) = (0, SIZE), (SIZE if k == 0 else 0, SIZE if k == 0 else 0), (SIZE, 0)
                weights = 0.10, 0.84, 0.06
                dx = (weights[0] * ax + weights[1] * bx) + weights[2] * (cx + x - 160)
                dy = (weights[0] * ay + weights[1] * by) + weights[2] * (cy + y - 120)
                w = 0.94 + 0.06 * cell["w"]
                dx, dy = int((dx + 0.94 * (x - 160)) / w + 160 - x), int((dy + 0.94 * (y - 120)) / w + 120 - y)
            if x < 0 and k:
                dx, dy = 23, 3
            if y < 0:
                dx, dy = (24, 24) if k == 0 else (6, 20)
            out.append(("%s: triangle %d" % (cell["what"], k + 1), min(x + dx, 316), y + dy))
    return out


def colours(frame, blue_first, ground):
    h, out = len(frame) // (4 * 640), []
    for _, x, y in points(ground):
        o = 4 * (y * h // 240 * 640 + x * 2)
        c = tuple(frame[o:o + 3])
        out.append(c[::-1] if blue_first else c)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--gl")
    ap.add_argument("--vk")
    a = ap.parse_args()
    runs = [("sw", a.host, "angrylion", [])]
    for api, host in (("gl", a.gl), ("vk", a.vk)):
        if host:
            runs += [(api, host, gfx, []) for gfx in ("gliden64", "glide64", "gln64")]
            runs += [(api, host, "rice", ["parallel-n64-rice-API=" + {"gl": "opengl", "vk": "vulkan"}[api]])]
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        # (angrylion's F3DEX cuts by the microcode's data, more than there is of it here)
        for ex2, ground in ((0, 0), (1, 0), (1, 1), (1, 2), (1, NEAR), (1, NON), (1, FOG), (1, LOADED), (1, TESTED), (1, UNBLENDED), (1, EARLY), (1, REVERSE), (1, PRIM), (1, FARTHEST), (0, BRANCH), (1, BRANCH), (1, BRANCH_W), (0, PLACED), (1, PLACED), (0, PAIRS), (1, PAIRS), (0, TURBO), (0, UX), (0, CULLED), (1, CULLED), (0, CULLED_095), (0, REJECT)):
            rom, want = os.path.join(tmp, "triangles%d%d.z64" % (ex2, ground)), None
            cartridge(rom, ex2, ground)
            for api, host, gfx, options in runs:
                try:
                    got = colours(hle.run(os.path.abspath(host), os.path.abspath(a.core), rom, tmp,
                                          "vulkan" if api == "vk" else "opengl", gfx, options=options), api != "vk", ground)
                except RuntimeError as e:
                    print("%s %-9s %s" % (api, gfx, e))
                    failed += 1
                    continue
                if want is None:
                    # (its F3DEX takes more from the microcode's data for texture
                    # coordinates than there is of it here)
                    want = [RGB[2] if what.startswith("the second texture") else RGB[2 if k & 1 else 0] if what.startswith("flat") and ("across" in what or "behind" in what) else c
                            for k, ((what, _, _), c) in enumerate(zip(points(ground), got))]
                    wrong = [w for (w, _, _), c in zip(points(ground), got) if max(c) < 30 and ground not in (NEAR, PRIM, FARTHEST, CULLED, CULLED_095)]
                else:
                    wrong = ["%s is %02x%02x%02x, not %02x%02x%02x" % ((what,) + g + w)
                             for (what, _, _), g, w in zip(points(ground), got, want) if max(abs(p - q) for p, q in zip(g, w)) > ((24, 32, 48, 32, 32)[ground] if ground < FOG else 40 if ground == UX else 24)
                             and what != "flat, to behind the eye: triangle 1"]     # (the other is over it)
                print("%s %-9s %-6s %s%s" % (api, gfx, "F3DEX2" if ex2 else "F3DEX", ("", "the ground, ", "in fog, ", "to the near plane, ", "through the near plane, ",
                                                                                                        "in fog to the near plane, ", "in fog as it was loaded, ", "in fog, its alpha tested, ",
                                                                                                        "the fog as a color, ", "in fog from before the middle, ", "in fog the other way, ", "at the primitive's depth, ", "at the farthest, ", "branches, ", "branches by w, ", "placed, ", "in pairs, ", "Turbo3D's, ", "T3DUX's, ", "culled, ", "culled by 0.95, ", "of eighty vertices, ")[ground],
                                           "WRONG: %d: %s" % (len(wrong), "; ".join(wrong[:20])) if wrong else "ok"))
                failed += bool(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
