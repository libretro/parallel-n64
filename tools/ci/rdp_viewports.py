#!/usr/bin/env python3
"""Where a viewport puts what is drawn in it, by every renderer.

Squares near the corners of viewports: the whole screen, its right half, and
one whose middle and size are not whole pixels. A GPU draws them at four times
the N64's size, and has their edges where the game's numbers say, to a quarter
of a pixel; angrylion, at the N64's own, to one.

  rdp_viewports.py --core parallel_n64_libretro.so --host ./lrhost [--gl ./lrhost_gl] [--vk ./lrhost_vk]
"""
import argparse, os, struct, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_hle_dl as hle  # noqa: E402
from hle_triangles import F3DEX2  # noqa: E402

VERTICES = hle.UDATA + 0x800
VIEWPORTS = VERTICES + 0x800
SIZE = 12
# the scale and translation in quarters of a pixel, and the squares
PLACES = (("the screen", (640, 480, 640, 480), ((8, 8), (300, 8), (300, 220), (8, 220))),
          ("its right half", (320, 240, 960, 480), ((166, 70), (276, 160))),
          ("parts of pixels", (321, 243, 325, 483), ((24, 70), (140, 160))))
COLOURS = ((255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0), (255, 0, 255), (0, 255, 255), (255, 255, 255), (128, 0, 0))
SQUARES = [(what, x, y) for what, _, places in PLACES for x, y in places]


def cartridge(path):
    out, vertices, viewports = [], [], []
    cmd = lambda w0, w1=0: out.extend([w0 & 0xffffffff, w1 & 0xffffffff])
    cmd(0xFF10013F, hle.FB + 0x80000)
    cmd(0xFF10013F, hle.FB)
    cmd(0xED000000, 0x005003C0)
    cmd(0xE7000000)
    cmd(0xEF300000)
    cmd(0xF7000000, 0x00010001)
    cmd(0xF64FC3BC)
    cmd(0xE7000000)
    cmd(0xEF000CF0, 0)
    cmd(0xFCFFFFFF, 0xFFFE793C)                                              # SHADE
    cmd(0xDA380007, hle.MTX)
    cmd(0xDA380003, hle.MTX + 64)
    cmd(0xDB0E0000, 0xFFFF)
    for at, ratio in ((4, 2), (12, 2), (20, 0xFFFE), (28, 0xFFFE)):
        cmd(0xDB040000 | at, ratio)
    cmd(0xD7000000)
    cmd(0xD9000000)
    cmd(0xD9FFFFFF, 0x200004)
    n = 0
    for k, (_, (sx, sy, tx, ty), places) in enumerate(PLACES):
        viewports.append(struct.pack(">8h", sx, sy, 0x1FF, 0, tx, ty, 0x1FF, 0))
        cmd(0xDC080008, VIEWPORTS + 16 * k)
        for x, y in places:
            for px, py in ((x, y + SIZE), (x + SIZE, y + SIZE), (x + SIZE, y), (x, y)):
                vertices.append(struct.pack(">hhhHhhBBBB", round((px * 4 - tx) * 8192 / sx), round((ty - py * 4) * 8192 / sy), 0, 0, 0, 0,
                                            *(COLOURS[n] + (255,))))
            cmd(0x01004008, VERTICES + 64 * n)
            cmd(0x06000204, 0x00000406)
            n += 1
    cmd(0xE7000000)
    cmd(0xE9000000)
    cmd(0xDF000000)
    text, first = F3DEX2
    hle.cartridge(path, False, "RDP VIEWPORTS", control=0x3302, areas={
        hle.DL: struct.pack(">%dI" % len(out), *out),
        hle.MTX: hle.matrix([[1 / 8192.0, 0, 0, 0], [0, 1 / 8192.0, 0, 0], [0, 0, 1 / 1024.0, 0], [0, 0, 0, 1]]) +
        hle.matrix([[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0], [0, 0, 0, 1]]),
        hle.UCODE: struct.pack(">I", first).ljust(0x1000, b"\0"),
        hle.UDATA: (b"\0" * 0x40 + text + b"\0").ljust(0x800, b"\0"),
        VERTICES: b"".join(vertices).ljust(VIEWPORTS - VERTICES, b"\0") + b"".join(viewports)})


def edges(frame, width, blue_first):
    """left, top, right and bottom of each square, in the N64's pixels"""
    height = len(frame) // (4 * width)
    boxes = [None] * len(SQUARES)
    names = {(c[::-1] if blue_first else c): i for i, c in enumerate(COLOURS)}
    near = {}
    for y in range(height):
        for x in range(width):
            o = 4 * (y * width + x)
            c = bytes(frame[o:o + 3])
            if c not in near:
                near[c] = next((i for k, i in names.items() if max(abs(p - q) for p, q in zip(k, c)) <= 16), None)
            i = near[c]
            if i is not None:
                b = boxes[i]
                boxes[i] = (x, y, x + 1, y + 1) if b is None else (min(b[0], x), min(b[1], y), max(b[2], x + 1), max(b[3], y + 1))
    sx, sy = 320.0 / width, 240.0 / height
    return [b and (b[0] * sx, b[1] * sy, b[2] * sx, b[3] * sy) for b in boxes]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--gl")
    ap.add_argument("--vk")
    a = ap.parse_args()
    runs = [("sw", a.host, "angrylion", [])]
    large = ["parallel-n64-screensize=1280x960", "parallel-n64-gliden64-43screensize=1280x960"]
    for api, host in (("gl", a.gl), ("vk", a.vk)):
        if host:
            runs += [(api, host, gfx, large + ["parallel-n64-rice-API=" + {"gl": "opengl", "vk": "vulkan"}[api]])
                     for gfx in ("gliden64", "glide64", "gln64", "rice")]
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        rom = os.path.join(tmp, "viewports.z64")
        cartridge(rom)
        for api, host, gfx, options in runs:
            try:
                frame = hle.run(os.path.abspath(host), os.path.abspath(a.core), rom, tmp, "vulkan" if api == "vk" else "opengl", gfx,
                                glide64_api="vulkan" if api == "vk" else "opengl", options=options)
            except RuntimeError as e:
                print("%s %-9s %s" % (api, gfx, e))
                failed += 1
                continue
            wrong = []
            for (what, x, y), got in zip(SQUARES, edges(frame, 640 if api == "sw" else 1280, api != "vk")):
                want = (x, y, x + SIZE, y + SIZE)
                if got is None or max(abs(p - q) for p, q in zip(got, want)) > (1.01 if api == "sw" else 0.26):
                    wrong.append("%s: %s, not %s" % (what, got, want))
            print("%s %-9s %s" % (api, gfx, "WRONG: %d: %s" % (len(wrong), "; ".join(wrong)) if wrong else "ok"))
            failed += bool(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
