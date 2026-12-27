#!/usr/bin/env python3
"""Random triangles of an RDP list, as the RDP fills them, by every renderer.

Some have a side on a line, some their L edge starting apart from where the M
edge ends, or on the major edge where the M edge does not end. One in four has
no shade coefficients, after one that has. angrylion is the reference: a pixel
counts whose neighbours are all as it is there, away from any edge by one. None
inside a triangle may differ. Outside, tips and slivers that cover too little of
a pixel for the RDP to draw are hit by a renderer that has several to one: a few
may be there.

  rdp_triangles.py --core parallel_n64_libretro.so --host ./lrhost [--gl ./lrhost_gl] [--vk ./lrhost_vk]
"""
import argparse, os, random, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cpu_fpu  # noqa: E402
from rdp_combiners import run, scene_of  # noqa: E402
from rdp_copies import SYNC  # noqa: E402
from rdp_frames import IMAGE  # noqa: E402
from rdp_lists import SHADE  # noqa: E402

LISTS, ACROSS, DOWN = 4, 7, 5
SLIVERS = 150                   # pixels, of all the lists
WIDTH, HEIGHT = 42, 44          # of a cell
ONE_CYCLE = [0x2f0008f0, 0]


def triangle(rnd, x, y, kind, shade):
    points = sorted(((x + rnd.randrange(4 * 38) / 4.0, y + rnd.randrange(4 * 40) / 4.0) for _ in range(3)), key=lambda p: p[1])
    if kind == 1:
        points[1] = (points[1][0], points[0][1])
    elif kind == 2:
        points[1] = (points[1][0], points[2][1])
    (x0, y0), (x1, y1), (x2, y2) = points

    def slope(ax, ay, bx, by):
        return (bx - ax) / (by - ay) if by - ay >= 0.25 else 0.0
    dh, dm, dl = slope(x0, y0, x2, y2), slope(x0, y0, x1, y1), slope(x1, y1, x2, y2)
    top = int(y0)
    flip = x0 + dh * (y1 - y0) < x1
    xl = x1
    if kind == 3:                                       # back a way, then to the same end
        xl = x1 + (6 if flip else -6)
        dl = slope(xl, y1, x2, y2)
    elif kind == 4:                                     # from where the major edge starts, straight down
        xl, dl = x0 + dh * (top - y0), 0.0

    def s16(v):
        return int(v * 65536) & 0xffffffff

    def line(v):
        return int(v * 4) & 0x3fff
    out = [(0x0c if shade else 0x08) << 24 | flip << 23 | line(y2), line(y1) << 16 | line(y0), s16(xl), s16(dl),
           s16(x0 + dh * (top - y0)), s16(dh), s16(x0 + dm * (top - y0)), s16(dm)]
    return out + ([shade[0] << 16 | shade[1], shade[2] << 16 | 255] + [0] * 14 if shade else [])


def scene(number):
    rnd = random.Random(number)
    out = [0x2d000000, 0x005003c0, 0x2f300000, 0, 0x3f10013f, IMAGE, 0x37000000, 0x00010001, 0x364fc3bc, 0] + SYNC
    blend = [0x2f0008f0, 0x80000000, 0x39000000]
    for n in range(ACROSS * DOWN):
        color = [rnd.randrange(80, 255) for _ in range(3)]
        x, y = 12 + n % ACROSS * WIDTH, 8 + n // ACROSS * HEIGHT
        if n % 4 == 3:
            out += blend + [color[0] << 24 | color[1] << 16 | color[2] << 8 | 255] + triangle(rnd, x, y, rnd.randrange(5), None)
        else:
            out += ONE_CYCLE + SHADE + triangle(rnd, x, y, rnd.randrange(5), color)
        out += SYNC
    return out + [0x29000000, 0]


def pixels(got, api):
    frame, w, h = got
    k = w // 320
    # the reference's first line is the VI's own
    at = (lambda x, y: 4 * ((y + 1) * w + x * k)) if api == "sw" else (lambda x, y: 4 * (y * k * w + x * k))
    return [[frame[at(x, y):at(x, y) + 3][::1 if api == "vk" else -1] for x in range(8, 312)] for y in range(2, 234)]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--gl")
    ap.add_argument("--vk")
    a = ap.parse_args()
    cpu_fpu.VI = [0x3302] + list(cpu_fpu.VI[1:])         # (as it is in the frame buffer)
    runs = [(api, host, gfx, options) for api, host in (("gl", a.gl), ("vk", a.vk)) if host
            for gfx, options in (("gliden64", []), ("glide64", []), ("gln64", []),
                                 ("rice", ["parallel-n64-rice-API=" + {"gl": "opengl", "vk": "vulkan"}[api]]))]
    wrong, compared = {}, 0
    with tempfile.TemporaryDirectory() as tmp:
        for number in range(LISTS):
            rom = os.path.join(tmp, "triangles%d.z64" % number)
            cpu_fpu.image(rom, b"RDP TRIANGLES", scene_of(scene(number)), [], scene_of([])[0][0])
            got = run(a.host, a.core, rom, tmp, "angrylion", [])
            if isinstance(got, str):
                print("angrylion: " + got)
                return 1
            want = pixels(got, "sw")
            inside = [(x, y) for y in range(1, len(want) - 1) for x in range(1, len(want[0]) - 1)
                      if all(want[y + j][x + i] == want[y][x] for j in (-1, 0, 1) for i in (-1, 0, 1))]
            compared += sum(max(want[y][x]) > 40 for x, y in inside)
            for api, host, gfx, options in runs:
                got = run(host, a.core, rom, tmp, gfx, options)
                if isinstance(got, str):
                    print("%s %s: %s" % (api, gfx, got))
                    return 1
                mine = pixels(got, api)
                counts = wrong.setdefault((api, gfx), [0, 0])
                for x, y in inside:
                    if any(abs(p - q) > 12 for p, q in zip(mine[y][x], want[y][x])):
                        counts[max(want[y][x]) <= 40] += 1
    if compared < 5000:
        print("angrylion draws too little: %d pixels" % compared)
        return 1
    failed = 0
    for (api, gfx), (inner, outer) in wrong.items():
        bad = inner != 0 or outer > SLIVERS
        failed += bad
        print("%s %-9s %s" % (api, gfx, "WRONG: %s inside, %d outside" % (inner, outer) if bad else "ok"))
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
