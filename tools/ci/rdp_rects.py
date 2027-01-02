#!/usr/bin/env python3
"""Small rectangles as the RDP draws them, by every renderer: 0 to 3 1/2 pixels
high or wide, from a pixel's start and from a quarter, a half and three quarters
in: textured, in one cycle and in copy mode, and of one color, in one cycle and
in fill mode; and textured ones that are a pixel short of their tile. Games draw the last line of a picture that does not fit TMEM so.
Then one over the whole picture whose texture coordinates stay where they are: in
one color, half transparent, as Ogre Battle 64 fades to black, and of one texel.
Rice has another reader of the command for The Last Legion's and Factor 5's microcode.

Drawn are the pixels of which the rectangle has the corner the RDP looks at, and
no others: angrylion is the reference, pixel by pixel, with what is around them.
Of GLideN64, glN64 and Glide64's textured ones only those of whole pixels are
looked at: a part of a pixel is drawn as some of their own, smaller, pixels.

  rdp_rects.py --core parallel_n64_libretro.so --host ./lrhost [--gl ./lrhost_gl] [--vk ./lrhost_vk]
"""
import argparse, os, struct, sys, tempfile, zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import cpu_fpu  # noqa: E402
import gliden64_hle_dl as hle  # noqa: E402
from rdp_copies import SYNC, TEXELS, settile, start  # noqa: E402
from rdp_flips import F3DEX, HLE_TEXELS, cartridge, display_list, draw  # noqa: E402
from s2dex_images import MICROCODES  # noqa: E402

SIZE = 16                       # of the texture
CELL = 24
NEAR = 14
LONG = 15 * 4
# in quarters of a pixel: where from, how large
ONE = [(part, 0, LONG, size) for size in (0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 14) for part in range(4)]
ONE += [(0, part, size, LONG) for size in (0, 2, 4, 6, 8, 14) for part in range(4)]
ONE += [(0, 0, 15 * 4, 15 * 4), (0, 0, 16 * 4, 15 * 4), (0, 0, 15 * 4, 16 * 4)]
# copy mode draws the last pixel too; whole pixels across
COPY = [(part, 0, LONG, size) for size in (0, 1, 2, 3, 4, 5, 6, 8) for part in range(4) if size or part < 3]
COPY += [(0, 0, 14 * 4, 14 * 4), (0, 0, 15 * 4, 14 * 4), (0, 0, 14 * 4, 15 * 4)]

WHOLE = [(0, 0, LONG, size) for size in (8, 15 * 4, 16 * 4)]

SCENES = (("one cycle", ONE), ("copy", COPY), ("one color", ONE), ("fill", COPY),
          ("faded", WHOLE), ("under one texel", WHOLE))


def texel(s, t):
    return ((s * 2 + 1) << 11 | (t * 2 + 1) << 6 | 1).to_bytes(2, "big")


def at(n):
    return n % 12 * CELL + 16, n // 12 * CELL + 16


def scene(copy, cases):
    """@copy: an index of SCENES"""
    out, last = start(), (SIZE - 1) * 4 << 12 | (SIZE - 1) * 4
    out += [0x3d100000 | (SIZE - 1), TEXELS & 0x1fffffff] + settile(0, 2, 4, 0, 6) + SYNC
    out += [0x34000000, 6 << 24 | last] + SYNC + settile(0, 2, 4, 0, 0, 0, 4 << 14 | 4 << 4) + [0x32000000, last]
    out += SYNC + [0x2f000000 | (0, 2, 0, 3, 0, 0)[copy] << 20 | 6 << 9 | 0xf0, 0]
    if copy in (2, 3):
        # the primitive color, and two pixels of the fill color
        out += [0x3cffffff, 0xfffdf6fb, 0x3a000000, 0xff8442ff, 0x37000000, 0xfc11fc11]
    for n, (y_part, x_part, width, height) in enumerate(cases):
        x, y = (4 * v + part for v, part in zip(at(n), (x_part, y_part)))
        if copy in (2, 3):
            out += [0x36 << 24 | (x + width) << 12 | (y + height), x << 12 | y]
        else:
            out += [0x24 << 24 | (x + width) << 12 | (y + height), x << 12 | y, 0, (0x1000 if copy == 1 else 0x400) << 16 | 0x400]
    if copy == 4:
        # the primitive color by its alpha, over what is there
        out += SYNC + [0x3cffffff, 0xfffdf6fb, 0x3a000000, 0x00000080, 0x2f0000f0, 0x005041c8]
    if copy >= 4:
        out += SYNC + [0x244fc3bc, 0, 0, 0]
    return out + SYNC + [0x29000000, 0]


def of_crc(first, crc):
    """0x1000 bytes of a microcode that begins with the word @first, Rice's checksum
    of whose first 0x800, in the host's words, is @crc"""
    entry = lambda n: zlib.crc32(bytes([n]), 0xFFFFFFFF) ^ 0xFFFFFFFF
    of = {entry(n) >> 24: n for n in range(256)}
    data = struct.pack("<I", first).ljust(0x7FC, b"\0")
    have, want = zlib.crc32(data) ^ 0xFFFFFFFF, crc ^ 0xFFFFFFFF
    for _ in range(4):
        n = of[want >> 24]
        want = (want ^ entry(n)) << 8 & 0xFFFFFFFF | n
    return (struct.pack(">I", first).ljust(0x7FC, b"\0") + struct.pack(">I", want ^ have)).ljust(0x1000, b"\0")


def other_reader(path, words, texels):
    """by the microcode of The Last Legion as Rice knows it: a rectangle's last two
    words are one command"""
    out, words = [], iter(display_list(words, True))
    for word in words:
        out += [word, next(words)]
        if word >> 24 == 0xE4:
            out += [(next(words), next(words))[1], (next(words), next(words))[1]]
    hle.cartridge(path, False, "RDP RECTS", control=0x3302, areas={
        hle.DL: struct.pack(">%dI" % len(out), *out), hle.UCODE: of_crc(0x09000000, 0xA486BED3),
        hle.UDATA: b"\0" * 0x800, HLE_TEXELS: texels})


def cells(got, api, cases):
    """each cell's pixels, the first of a renderer's several to one"""
    frame, w, h = got
    k, out = w // 320, []
    for n in range(len(cases)):
        x0, y0 = at(n)
        cell = []
        for y in range(y0 - 2, y0 + CELL - 4):
            for x in range(x0 - 2, x0 + CELL - 4):
                o = 4 * ((y + 1) * w + x * k) if api == "sw" else 4 * (y * k * w + x * k)
                cell.append(tuple(frame[o:o + 3] if api == "vk" else frame[o:o + 3][::-1]))
        out.append(cell)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--gl")
    ap.add_argument("--vk")
    ap.add_argument("--all", action="store_true", help="name all that is wrong")
    a = ap.parse_args()
    cpu_fpu.VI = [0x3302] + list(cpu_fpu.VI[1:])
    runs = [("sw", a.host, "angrylion", [])]
    runs += [(api, host, gfx, options) for api, host in (("gl", a.gl), ("vk", a.vk)) if host
             for gfx, options in (("gliden64", []), ("glide64", []), ("gln64", []),
                                  ("rice", ["parallel-n64-rice-API=" + {"gl": "opengl", "vk": "vulkan"}[api]]))]
    texels = b"".join(texel(s, t) for t in range(SIZE) for s in range(SIZE))
    want, failed = {}, 0
    with tempfile.TemporaryDirectory() as tmp:
        roms = {}
        for copy, (drawn_as, cases) in enumerate(SCENES):
            for kind, microcode in (("rdp", None), ("f3dex", F3DEX), ("s2dex", MICROCODES[0])):
                roms[copy, kind] = os.path.join(tmp, "%s%d.z64" % (kind, copy))
                cartridge(roms[copy, kind], scene(copy, cases), texels, microcode, True)
            roms[copy, "other"] = os.path.join(tmp, "other%d.z64" % copy)
            other_reader(roms[copy, "other"], scene(copy, cases), texels)
        for api, host, gfx, options in runs:
            for kind in ("rdp", "s2dex" if gfx == "gliden64" else "f3dex") + (("other",) if gfx == "rice" else ()):
                listed, wrong = kind != "rdp", []
                for copy, (drawn_as, cases) in enumerate(SCENES):
                    got = draw(host, a.core, roms[copy, kind], tmp, api, gfx, options, listed)
                    if isinstance(got, str):
                        wrong.append(got)
                        continue
                    drawn = cells(got, api, cases)
                    want.setdefault(copy, drawn)
                    for (y_part, x_part, width, height), mine, its in zip(cases, drawn, want[copy]):
                        if gfx not in ("angrylion", "rice") and not (gfx == "glide64" and copy in (2, 3)) and (y_part | x_part | width | height) & 3:
                            continue
                        bad = sum(any(abs(c - d) > NEAR for c, d in zip(p, q)) for p, q in zip(mine, its))
                        if bad:
                            wrong.append("%s %.2f by %.2f at %.2f, %.2f (%d pixels)" % (
                                drawn_as, width / 4, height / 4, x_part / 4, y_part / 4, bad))
                print("%s %-9s %-12s %s" % (api, gfx, "RDP list" if not listed else "its other" if kind == "other" else "display list",
                                            "WRONG: %d: %s" % (len(wrong), "; ".join(wrong[:None if a.all else 3])) if wrong else "ok"))
                failed += bool(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
