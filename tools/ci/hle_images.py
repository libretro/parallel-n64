#!/usr/bin/env python3
"""What a display list draws beside the picture and then draws with, by every
renderer.

A list sets a color image that is not the picture (here narrower than it, two
of them one after another in one place, which is the depth image's too), draws
to it, loads it as a texture in strips, and draws those to the picture. By
triangles and by texture rectangles, by tiles and by one block, a part of it
drawn to nothing's alpha, a part by triangles, one drawn by the frame before,
and a texture of the cartridge's loaded where one of them was in TMEM. And
what is drawn to an image of 8 bits, which no picture is, is not in this one;
but the texels copied to it are in RDRAM, for a texture. So is a cleared depth,
and one that has been drawn to since, each quarter at its own distance: as a depth, by
GLideN64 rendered in software or copied from the GPU. (The others have it not in RDRAM.)

By F3DEX and by F3DEX2. angrylion is the reference, by the middle of each
quarter of each.

  hle_images.py --core parallel_n64_libretro.so --host ./lrhost [--gl ./lrhost_gl] [--vk ./lrhost_vk]
"""
import argparse, os, struct, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_hle_dl as hle  # noqa: E402
from hle_triangles import F3DEX, F3DEX2, load, square  # noqa: E402

VERTICES = hle.UDATA + 0x800
LIST = VERTICES + 0x1000
IMAGE = 0x300000                    # the depth image too
SMALL = 0x340000
BEFORE = 0x348000
BYTES = 0x350000
COPIED = 0x370000
GREYS = hle.TEX + 0x800
DEPTH = 0x380000
NEAR = 14                           # of 255
NEAR_DEPTH = 0x40                   # of 16 bits
SYNC = [0xE7000000, 0]
ROWS = 12                           # of a strip


def rgba16(r, g, b, a=1):
    v = (r >> 3) << 11 | (g >> 3) << 6 | (b >> 3) << 1 | a
    return v << 16 | v


class Scene:
    def __init__(self, ex2):
        self.ex2, self.words, self.vertices = ex2, [], b""

    def out(self, *words):
        self.words += words

    def color_image(self, address, width, height):
        self.out(*SYNC + [0xFF100000 | width - 1, address, 0xED000000, 4 * width << 12 | 4 * height])

    def fill(self, x0, y0, x1, y1, colour):
        self.out(*SYNC + [0xEF300000, 0, 0xF7000000, colour, 0xF6000000 | 4 * (x1 - 1) << 12 | 4 * (y1 - 1), 4 * x0 << 12 | 4 * y0])

    def corners(self, x0, y0, x1, y1, st, colour, z=0):
        at = VERTICES + len(self.vertices)
        for x, y, s, t in ((x0, y0, 0, 1), (x1, y0, 2, 1), (x1, y1, 2, 3), (x0, y1, 0, 3)):
            self.vertices += struct.pack(">hhhHhhBBBB", x - 160, 120 - y, z, 0, st[s], st[t], *colour)
        self.out(*load(self.ex2, at, 4, 0) + square(self.ex2, 0))

    def image(self, address, width, height, colours, see_through=False):
        """four quarters: filled, a rectangle, triangles, and filled or none"""
        w, h = width // 2, height // 2
        self.color_image(address, width, height)
        self.fill(0, 0, width, height, rgba16(*colours[0]))
        if see_through:
            self.fill(w, h, width, height, rgba16(0, 0, 0, 0))
        # one cycle, opaque, the primitive's color
        self.out(*SYNC + [0xEF000CF0, 0x0F0A4000, 0xFCFFFFFF, 0xFFFDF6FB, 0xFA000000, struct.unpack(">I", bytes(colours[1] + (255,)))[0]])
        self.out(0xF6000000 | 4 * width << 12 | 4 * h, 4 * w << 12)
        # the shade's
        self.out(*SYNC + [0xFCFFFFFF, 0xFFFE793C])
        self.corners(0, h, w, height, (0, 0, 0, 0), colours[2] + (255,))
        if not see_through:
            self.fill(w, h, width, height, rgba16(*colours[3]))

    def rectangle(self, x0, y0, x1, y1, steps):
        halves = (0xE1000000, 0xF1000000) if self.ex2 else (0xB4000000, 0xB3000000)
        self.out(0xE4000000 | 4 * x1 << 12 | 4 * y1, 4 * x0 << 12 | 4 * y0, halves[0], 0, halves[1], steps)

    def bytes_texture(self, address, width, height):
        """8 bits, loaded as 16"""
        line = width >> 3
        self.out(*SYNC + [0xFD880000 | width - 1, address, 0xF5880000 | line << 9, 0x07000000, 0xE6000000, 0,
                          0xF4000000, 0x07000000 | 4 * (width - 1) << 12 | 4 * (height - 1)])
        self.out(*SYNC + [0xF5880000 | line << 9, 2 << 18 | 2 << 8, 0xF2000000, 4 * (width - 1) << 12 | 4 * (height - 1)])

    def picture(self):
        self.color_image(hle.FB, 320, 240)

    def tile(self, line, width, rows, top=0):
        self.out(*SYNC + [0xF5100000 | line << 9, 2 << 18 | 2 << 8, 0xF2000000 | 4 * top, 4 * (width - 1) << 12 | 4 * (top + rows - 1)])

    def draw(self, address, width, height, x, y, how):
        """to the picture, in strips"""
        line = (2 * width + 7) >> 3
        # one cycle, the texel, its alpha blended and compared
        self.out(*SYNC + [0xEF000CF0 if how == "rectangles" else 0xEF080CF0, 0x00504241, 0xFCFFFFFF, 0xFFFCF279, 0xF9000000, 0x00000080])
        self.out(0xD7000002 if self.ex2 else 0xBB000001, 0xFFFFFFFF)
        rows = height if how == "block" else ROWS
        for top in range(0, height, rows):
            self.out(0xFD100000 | width - 1, address)
            if how == "block":
                self.out(*[0xF5100000, 0x07000000] + SYNC + [0xE6000000, 0, 0xF3000000, 0x07000000 | (width * height - 1) << 12 | (2048 + line - 1) // line])
                self.tile(line, width, rows)
            else:
                self.out(*[0xF5100000 | line << 9, 0x07000000, 0xE6000000, 0, 0xF4000000 | 4 * top, 0x07000000 | 4 * (width - 1) << 12 | 4 * (top + rows - 1)])
                self.tile(line, width, rows, top)
            y0 = y + top
            first = 0 if how == "block" else top
            if how == "rectangles":
                halves = (0xE1000000, 0xF1000000) if self.ex2 else (0xB4000000, 0xB3000000)
                self.out(0xE4000000 | 4 * (x + width) << 12 | 4 * (y0 + rows), 4 * x << 12 | 4 * y0, halves[0], 32 * top, halves[1], 0x04000400)
            else:
                self.corners(x, y0, x + width, y0 + rows, (0, 32 * first, 32 * width, 32 * (first + rows)), (255, 255, 255, 255))


RED, GREEN, BLUE, WHITE = (240, 40, 40), (40, 200, 60), (50, 60, 230), (230, 230, 220)
PINK, CYAN, OLIVE, GREY = (240, 120, 200), (60, 220, 220), (120, 120, 30), (100, 100, 110)
# (what, x, y, width, height)
THINGS = [("in strips", 10, 10, 128, 48), ("another in its place", 160, 10, 120, 48), ("by rectangles", 10, 70, 120, 48),
          ("with nothing in a quarter", 160, 70, 128, 48), ("by a block", 10, 130, 32, 32), ("a texture after it", 60, 130, 32, 32),
          ("the frame before's", 160, 130, 96, 48), ("triangles of 8 bits", 100, 130, 48, 24), ("a rectangle of 8 bits", 10, 186, 48, 24),
          ("a flipped one of 8 bits", 70, 186, 48, 24), ("a fill of 8 bits", 130, 186, 48, 24),
          ("texels copied", 190, 186, 32, 32), ("texels drawn", 230, 186, 32, 32), ("half of 16 bits", 270, 146, 32, 32), ("a cleared depth", 270, 186, 32, 32),
          ("a drawn depth", 290, 70, 24, 24)]


def scene(ex2):
    s = Scene(ex2)
    names = {name: rest for name, *rest in THINGS}
    # the depth image cleared, then the picture
    s.out(0xFE000000, IMAGE)
    s.color_image(IMAGE, 320, 240)
    s.fill(0, 0, 320, 240, 0xFFFCFFFC)
    s.picture()
    s.fill(0, 0, 320, 240, rgba16(20, 90, 110))
    s.out(*[0xDC080008, hle.VP, 0xDA380007, hle.MTX, 0xDA380003, hle.MTX + 64, 0xDB0E0000, 0xFFFF, 0xD9000000, 0x200004] if ex2 else
          [0x03800010, hle.VP, 0x01030040, hle.MTX, 0x01020040, hle.MTX + 64, 0xBC00000E, 0xFFFF, 0xB4000000, 0xFFFF,
           0xB6000000, 0xFFFFFFFF, 0xB7000000, 0x204])

    def one(name, address, colours, how, see_through=False):
        x, y, width, height = names[name]
        s.image(address, width, height, colours, see_through)
        s.picture()
        s.draw(address, width, height, x, y, how)

    x, y, width, height = names["the frame before's"]
    s.draw(BEFORE, width, height, x, y, "strips")
    one("in strips", IMAGE, (RED, GREEN, BLUE, WHITE), "strips")
    one("another in its place", IMAGE, (PINK, CYAN, OLIVE, GREY), "strips")
    one("by rectangles", IMAGE, (CYAN, RED, WHITE, BLUE), "rectangles")
    one("with nothing in a quarter", IMAGE, (GREEN, PINK, RED, None), "strips", True)
    one("by a block", SMALL, (WHITE, OLIVE, CYAN, RED), "block")
    x, y, width, height = names["a texture after it"]
    s.draw(hle.TEX, width, height, x, y, "block")
    # two of 8 bits, intensity and a palette's, as large as the picture
    for kind in (0xFF880000, 0xFF480000):
        s.out(*SYNC + [kind | 319, BYTES, 0xED000000, 1280 << 12 | 960, 0xEF000CF0, 0x00504241, 0xFCFFFFFF, 0xFFFCF279])
        for name, op in (("a rectangle of 8 bits", 0xE4000000), ("a flipped one of 8 bits", 0xE5000000)):
            x, y, width, height = names[name]
            halves = (0xE1000000, 0xF1000000) if ex2 else (0xB4000000, 0xB3000000)
            s.out(op | 4 * (x + width) << 12 | 4 * (y + height), 4 * x << 12 | 4 * y, halves[0], 0, halves[1], 0x02000200)
        x, y, width, height = names["triangles of 8 bits"]
        s.out(*SYNC + [0xEF080CF0, 0x0F0A4000, 0xFCFFFFFF, 0xFFFE793C])
        s.corners(x, y, x + width, y + height, (0, 0, 0, 0), RED + (255,))
        x, y, width, height = names["a fill of 8 bits"]
        s.fill(x, y, x + width, y + height, 0xC0C0C0C0)
    # the first 32 lines of 32 bytes of the texture, copied to one or drawn
    # to it as they are, and that as intensity
    for name, address, modes in (("texels copied", COPIED, (0xEF200CF0, 0)), ("texels drawn", COPIED + 0x1000, (0xEF000CF0, 0x0F0A4000))):
        x, y, width, height = names[name]
        s.out(*SYNC + [0xFF480000 | width - 1, address, 0xED000000, 4 * width << 12 | 4 * height, *modes, 0xFCFFFFFF, 0xFFFCF279])
        s.bytes_texture(GREYS, width, height)
        copy = name == "texels copied"
        s.rectangle(0, 0, width - copy, height - copy, 0x20000400 if copy else 0x04000400)
        s.picture()
        s.out(*SYNC + [0xEF000CF0, 0x0F0A4000, 0xFCFFFFFF, 0xFFFCF279])
        s.bytes_texture(address, width, height)
        s.rectangle(x, y, x + width, y + height, 0x04000400)
    # and 16 bits of intensity and alpha, of which the intensity goes there
    x, y, width, height = names["half of 16 bits"]
    s.out(*SYNC + [0xFF480000 | width - 1, COPIED + 0x2000, 0xED000000, 4 * width << 12 | 4 * height, 0xEF000CF0, 0x0F0A4000, 0xFCFFFFFF, 0xFFFCF279,
                   0xFD700000 | width - 1, hle.TEX, 0xF5700000 | 8 << 9, 0x07000000, 0xE6000000, 0, 0xF4000000, 0x07000000 | 4 * (width - 1) << 12 | 4 * (height - 1)])
    s.out(*SYNC + [0xF5700000 | 8 << 9, 2 << 18 | 2 << 8, 0xF2000000, 4 * (width - 1) << 12 | 4 * (height - 1)])
    s.rectangle(0, 0, width, height, 0x04000400)
    s.picture()
    s.out(*SYNC + [0xEF000CF0, 0x0F0A4000, 0xFCFFFFFF, 0xFFFCF279])
    s.bytes_texture(COPIED + 0x2000, width, height)
    s.rectangle(x, y, x + width, y + height, 0x04000400)
    # a depth image of its own, as large as the picture
    x, y, width, height = names["a cleared depth"]
    s.out(*SYNC + [0xFE000000, DEPTH])
    s.color_image(DEPTH, 320, 240)
    s.fill(0, 0, 320, 240, 0xFFFCFFFC)
    s.picture()
    s.out(*SYNC + [0xEF000CF0, 0x0F0A4000, 0xFCFFFFFF, 0xFFFCF279, 0xFE000000, IMAGE, 0xFD100000 | 319, DEPTH, 0xF5100000 | 8 << 9, 0x07000000,
                   0xE6000000, 0, 0xF4000000, 0x07000000 | 4 * (width - 1) << 12 | 4 * (height - 1)])
    s.tile(8, width, height)
    s.rectangle(x, y, x + width, y + height, 0x04000400)
    # and one drawn to, by what nothing is seen of: a square in the picture's corner
    x, y, width, height = names["a drawn depth"]
    s.out(*SYNC + [0xFE000000, DEPTH, 0xEF000CF0, 0x00504A70, 0xFCFFFFFF, 0xFFFDF6FB, 0xFA000000, 0, 0xD9FFFFFF if ex2 else 0xB7000000, 1])
    for k, z in enumerate((-1, 0, 1, -1)):
        x0, y0 = width // 2 * (k & 1), height // 2 * (k >> 1)
        s.corners(x0, y0, x0 + width // 2, y0 + height // 2, (0, 0, 0, 0), WHITE + (255,), z)
    s.out(*SYNC + [0xD9FFFFFE if ex2 else 0xB6000000, 0 if ex2 else 1, 0xFE000000, IMAGE, 0xEF000CF0, 0x0F0A4000, 0xFCFFFFFF, 0xFFFCF279, 0xFD100000 | 319, DEPTH,
                   0xF5100000 | 6 << 9, 0x07000000, 0xE6000000, 0, 0xF4000000, 0x07000000 | 4 * (width - 1) << 12 | 4 * (height - 1)])
    s.tile(6, width, height)
    s.rectangle(x, y, x + width, y + height, 0x04000400)
    s.image(BEFORE, 96, 48, (BLUE, WHITE, PINK, GREEN))
    s.picture()
    s.out(*SYNC + [0xE9000000, 0, 0xDF000000 if ex2 else 0xB8000000, 0])
    return s


def places():
    for name, x, y, width, height in THINGS:
        for k, what in enumerate(("top left", "top right", "bottom left", "bottom right")):
            yield "%s, %s" % (name, what), x + width // 4 + k % 2 * width // 2, y + height // 4 + k // 2 * height // 2


def cartridge(path, ex2):
    s = scene(ex2)
    name, first = F3DEX2 if ex2 else F3DEX
    assert len(s.vertices) <= LIST - VERTICES
    texels = {(0, 0): GREY, (1, 0): BLUE, (0, 1): GREEN, (1, 1): PINK}
    hle.cartridge(path, False, "HLE IMAGES", control=0x3302, areas={
        hle.DL: struct.pack(">4I", 0xDE010000 if ex2 else 0x06010000, LIST, 0xDF000000 if ex2 else 0xB8000000, 0),
        hle.UCODE: struct.pack(">I", first).ljust(0x1000, b"\0"),
        hle.UDATA: (b"\0" * 0x40 + name + b"\0").ljust(0x800, b"\0"),
        hle.TEX: b"".join(struct.pack(">H", rgba16(*texels[s // 16, t // 16]) & 0xFFFF) for t in range(32) for s in range(32)) +
            bytes((40, 100, 160, 230)[s // 16 + t // 16 * 2] for t in range(32) for s in range(32)),
        VERTICES: s.vertices.ljust(LIST - VERTICES, b"\0") + struct.pack(">%dI" % len(s.words), *s.words)})


def depth_of(colour):
    """the 16 bits a pixel is of"""
    return sum(v >> 3 << shift for v, shift in zip(colour, (11, 6, 1)))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--gl")
    ap.add_argument("--vk")
    ap.add_argument("--keep", help="a directory for the pictures")
    a = ap.parse_args()
    runs = [("sw", a.host, "angrylion", [])]
    runs += [(api, host, gfx, options) for api, host in (("gl", a.gl), ("vk", a.vk)) if host
             for gfx, options in (("gliden64", ["parallel-n64-gliden64-EnableFBEmulation=True", "parallel-n64-gliden64-EnableCopyDepthToRDRAM=Software"]),
                                  ("gliden64", ["parallel-n64-gliden64-EnableFBEmulation=True", "parallel-n64-gliden64-EnableCopyDepthToRDRAM=FromMem"]), ("glide64", []), ("gln64", []),
                                  ("rice", ["parallel-n64-rice-API=" + {"gl": "opengl", "vk": "vulkan"}[api]]))]
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        for ex2 in (0, 1):
            rom, want = os.path.join(tmp, "images%d.z64" % ex2), None
            cartridge(rom, ex2)
            for api, host, gfx, options in runs:
                wrong = []
                try:
                    frame = hle.run(os.path.abspath(host), os.path.abspath(a.core), rom, tmp,
                                    "vulkan" if api == "vk" else "opengl", gfx, options=options)
                    if a.keep:
                        with open(os.path.join(a.keep, "%s_%s%d.raw" % (api, gfx, ex2)), "wb") as f:
                            f.write(frame)
                    h, got = len(frame) // (4 * 640), []
                    for _, x, y in places():
                        o = 4 * (y * h // 240 * 640 + x * 2)
                        got.append(tuple(frame[o:o + 3] if api == "vk" else frame[o:o + 3][::-1]))
                    if want is None:
                        want = got
                        if len(set(want)) < 9:
                            wrong.append("angrylion draws too little")
                    wrong += ["%s is %02x%02x%02x, not %02x%02x%02x" % ((name,) + g + w) for (name, _, _), g, w in zip(places(), got, want)
                              if (gfx in ("angrylion", "gliden64") and abs(depth_of(g) - depth_of(w)) > NEAR_DEPTH
                                  if name.startswith("a drawn depth") else max(abs(p - q) for p, q in zip(g, w)) > NEAR)]
                except RuntimeError as e:
                    wrong.append(str(e))
                print("%s %-9s %-6s %s" % (api, gfx, "F3DEX2" if ex2 else "F3DEX",
                                           "WRONG: %d: %s" % (len(wrong), "; ".join(wrong[:6])) if wrong else "ok"))
                failed += bool(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
