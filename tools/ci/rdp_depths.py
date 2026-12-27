#!/usr/bin/env python3
"""What a display list draws at the primitive's depth, by every renderer.

A triangle or a rectangle whose depth's source is the primitive (G_ZS_PRIM) is
at that depth all over; a rectangle whose source is not is at the nearest. In
each cell a blue quad at its vertices' depth and a red one so are drawn, both
compared and written, in either order: which is in front says where the red is.
Then two quads at the same place, or the second a little nearer or farther, flat
and sloped: translucent, only what is nearer is in front, and a decal is up to
where its surface's slope is. (Opaque, the renderers have the same place in front
where the RDP does not: a GPU's depths are not the same to the bit. Nor do they
leave out a decal in front of its surface, so neither is compared.)

Last a quad behind another, but drawn without G_ZBUFFER, and so sent without a
depth. The RDP takes the command's first two words for one, which overflows
across the triangle: it is in front in places. The renderers draw it all, so
that is not taken from angrylion.

The modes are set in parts, as games do, once each has been set whole. By F3DEX
and by Fast3D; angrylion's by F3DEX is the reference.

  rdp_depths.py --core parallel_n64_libretro.so --host ./lrhost [--gl ./lrhost_gl] [--vk ./lrhost_vk]
"""
import argparse, os, struct, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_hle_dl as hle  # noqa: E402

F3DEX = (b"RSP Gfx ucode F3DEX         1.23  Yoshitaka Yasumoto Nintendo.", 0x05777C62)
FAST3D = (b"RSP SW Version: 2.0D, 04-01-96", 0x006BD77F)
DEPTH = 0x300000
VERTICES = hle.UDATA + 0x800     # and the list after them: DL has not the room
LIST = VERTICES + 0x5800
SIZE = 16
COMPARE_UPDATE, FROM_PRIMITIVE = 0x30, 4
BLUE, RED = 0x0000FFFF, 0xFF0000FF

KINDS = ("a triangle at the primitive's depth", "a rectangle at the primitive's depth", "a rectangle")
CELLS = [(kind, first, vertex, prim) for kind in range(3) for first in (0, 1) for vertex in (-800, -300, 300, 800)
         for prim in (0x0400, 0x1800, 0x3000, 0x5000, 0x6000, 0x7C00)]
CELLS += [("mode", 2, slope, off) for slope in (0, 300) for off in (-40, -4, 0, 4, 40)]
CELLS += [("mode", 3, slope, off) for slope, off in ((0, 0), (0, 40), (300, 0), (300, 4), (300, 40))]
CELLS += [("no depth", 0, vertex, 0) for vertex in (-300, 300)]


def at(n):
    return n % 16 * (SIZE + 2) + 16, n // 16 * (SIZE + 4) + 16


def name(cell):
    kind, first, vertex, prim = cell
    if kind == "mode":
        return "%s at %d from a quad of slope %d" % ("translucent" if first == 2 else "a decal", prim, vertex)
    if kind == "no depth":
        return "a triangle without a depth over a quad at %d" % vertex
    return "%s %04x, %s a quad at %d" % (KINDS[kind], prim, "before" if first else "after", vertex)


def scene(f3dex):
    """the list and its vertices"""
    out, vertices = [], []

    def cmd(a, b=0):
        out.extend([a & 0xFFFFFFFF, b & 0xFFFFFFFF])

    def modes(low):
        cmd(0xE7000000)
        cmd(0xB900031D, low)                                                 # all of the render mode, the source with it
        cmd(0xB9000201, low & FROM_PRIMITIVE)

    def triangles(n):
        if f3dex:
            cmd(0x04000000 | 4 << 10 | 63, VERTICES + 64 * n)
            cmd(0xBF000000, 2 << 8 | 4)
            cmd(0xBF000000, 4 << 8 | 6)
        else:
            cmd(0x04300040, VERTICES + 64 * n)
            cmd(0xBF000000, 10 << 8 | 20)
            cmd(0xBF000000, 20 << 8 | 30)

    cmd(0xED000000, 0x005003C0)
    cmd(0xE7000000)
    cmd(0xFE000000, DEPTH)
    for image, value in ((DEPTH, 0xFFFCFFFC), (hle.FB, 0x18C718C7)):
        cmd(0xFF10013F, image)
        cmd(0xEF300000)
        cmd(0xF7000000, value)
        cmd(0xF64FC3BC)
        cmd(0xE7000000)
    cmd(0xEF0000F0 | 6 << 9, 0)
    cmd(0xFCFFFFFF, 0xFFFDF6FB)                                              # PRIMITIVE
    cmd(0xB6000000, 0xFFFFFFFF)
    cmd(0xB7000000, 1)                                                       # G_ZBUFFER
    cmd(0x03800010, hle.VP)
    cmd(0x01030040, hle.MTX)
    cmd(0x01020040, hle.MTX + 64)
    for n, (kind, first, vertex, prim) in enumerate(CELLS):
        x, y = at(n)
        ends = (-vertex, vertex) if kind == "mode" else (vertex, vertex)
        for by in (0, prim if kind == "mode" else 500 - vertex if kind == "no depth" else 0):
            for px, py, z in ((x, y + SIZE, 0), (x + SIZE, y + SIZE, 1), (x + SIZE, y, 1), (x, y, 0)):
                vertices.append(struct.pack(">hhhHhhBBBB", px - 160, 120 - py, ends[z] + by, 0, 0, 0, 255, 255, 255, 255))
        for red in ((1, 0) if first and kind in range(3) else (0, 1)):
            if not red:
                modes(COMPARE_UPDATE)
                cmd(0xFA000000, BLUE)
                triangles(2 * n)
                continue
            if kind == "no depth":
                cmd(0xB6000000, 1)
                cmd(0xFA000000, RED)
                triangles(2 * n + 1)
                cmd(0xB7000000, 1)
                continue
            modes(COMPARE_UPDATE | (first << 10 if kind == "mode" else FROM_PRIMITIVE if kind < 2 else 0))
            cmd(0xEE000000, prim << 16 if kind != "mode" else 0)
            cmd(0xFA000000, RED)
            if kind in (1, 2):
                cmd(0xF6000000 | (x + SIZE) * 4 << 12 | (y + SIZE) * 4, x * 4 << 12 | y * 4)
            else:
                triangles(2 * n + 1)
    cmd(0xE7000000)
    cmd(0xE9000000)
    cmd(0xB8000000)
    return struct.pack(">%dI" % len(out), *out), b"".join(vertices)


def cartridge(path, f3dex):
    words, vertices = scene(f3dex)
    text, first = F3DEX if f3dex else FAST3D
    assert len(vertices) <= LIST - VERTICES
    hle.cartridge(path, False, "RDP DEPTHS", control=0x3302, areas={
        hle.DL: struct.pack(">4I", 0x06010000, LIST, 0xB8000000, 0),
        hle.MTX: hle.matrix([[1 / 160.0, 0, 0, 0], [0, 1 / 120.0, 0, 0], [0, 0, 0.001, 0], [0, 0, 0, 1]]) +
        hle.matrix([[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0], [0, 0, 0, 1]]),
        hle.UCODE: struct.pack(">I", first).ljust(0x1000, b"\0"),
        hle.UDATA: (b"\0" * 0x40 + text + b"\0").ljust(0x800, b"\0"),
        VERTICES: vertices.ljust(LIST - VERTICES, b"\0") + words})


def colours(frame, blue_first):
    """each cell's, by its middle: R, B or neither"""
    out, h = "", len(frame) // (4 * 640)
    for n in range(len(CELLS)):
        x, y = at(n)
        o = 4 * ((y + SIZE // 2) * h // 240 * 640 + (x + SIZE // 2) * 2)
        blue, _, red = frame[o:o + 3] if blue_first else frame[o:o + 3][::-1]
        out += "R" if red > 200 and blue < 90 else "B" if blue > 200 and red < 90 else "."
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
            runs += [(api, host, "gliden64", ["parallel-n64-gliden64-EnableFragmentDepthWrite=" + w]) for w in ("False", "True")]
            runs += [(api, host, "glide64", []), (api, host, "gln64", []),
                     (api, host, "rice", ["parallel-n64-rice-API=" + {"gl": "opengl", "vk": "vulkan"}[api]])]
    want, failed = None, 0
    with tempfile.TemporaryDirectory() as tmp:
        roms = [os.path.join(tmp, "depths%d.z64" % k) for k in (0, 1)]
        for f3dex, rom in enumerate(roms):
            cartridge(rom, f3dex)
        for api, host, gfx, options in runs:
            for f3dex in ((1,) if gfx == "angrylion" else (1, 0)):
                try:
                    got = colours(hle.run(os.path.abspath(host), os.path.abspath(a.core), roms[f3dex], tmp,
                                          "vulkan" if api == "vk" else "opengl", gfx, options=options), api != "vk")
                except RuntimeError as e:
                    got = str(e).ljust(len(CELLS))
                if want is None:
                    want = "".join("R" if c[0] == "no depth" else g for c, g in zip(CELLS, got))
                    wrong = [] if set(got) == {"R", "B"} else ["angrylion draws " + got]
                else:
                    wrong = ["%s is %s" % (name(c), {"R": "in front", "B": "behind"}.get(g, "missing"))
                             for c, g, w in zip(CELLS, got, want) if g != w]
                print("%s %-9s %-7s %s%s" % (api, gfx, "F3DEX" if f3dex else "Fast3D", options[0].split("-")[-1] + " " if options else "",
                                             "WRONG: %d: %s" % (len(wrong), "; ".join(wrong[:3])) if wrong else "ok"))
                failed += bool(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
