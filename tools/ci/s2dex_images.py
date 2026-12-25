#!/usr/bin/env python3
"""S2DEX's backgrounds and sprites, texel for texel.

A cartridge built here hands the HLE RSP an S2DEX display list (its microcode
told by its name): a background in one cycle and in copy mode, one of 8 bits
through the palette, one read from its middle on, a sprite and a rectangle,
each a texel to the N64's pixel. GLideN64 (the backgrounds) and glN64, on GL and
on Vulkan, must show every texel's own color where it goes. glN64 drew every background as
what memory it was given happened to hold: it gathered the image's bytes on
top of each other.

  s2dex_images.py --core parallel_n64_libretro.so --gl ./lrhost_gl [--vk ./lrhost_vk]
"""
import argparse, os, struct, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_hle_dl as g  # noqa: E402

BG, SPRITE, MATRIX, IMAGE, PALETTE = 0x203100, 0x203200, 0x203300, 0x203400, 0x203d00
X, Y, W, H = 40, 40, 32, 32
KINDS = ("one cycle", "copy", "copy, filtering", "8-bit", "from its middle", "sprite", "rectangle")


def color(x, y):
    """RGBA5551, each texel its own"""
    return (x * 31 // (W - 1)) << 11 | (y * 31 // (H - 1)) << 6 | ((x // 4 ^ y // 4) & 1) * 31 << 1 | 1


def display_list(kind):
    c = []
    cmd = lambda a, b=0: c.extend((a, b))
    cmd(0xE7000000)
    cmd(0xBA001402, 3 << 20)                                                 # fill: black
    cmd(0xFF10013F, g.FB)
    cmd(0xF7000000, 0x00010001)
    cmd(0xF64FC3BC)
    cmd(0xE7000000)
    cmd(0xED000000, 0x005003C0)
    cmd(0xBA001402, 2 << 20 if "copy" in kind else 0)
    cmd(0xBA000C02, 0x2000 if "filtering" in kind else 0)                    # point sampled, or a filter copies ignore
    cmd(0xB900031D, 0 if "copy" in kind else 0x0F0A4000)
    cmd(0xFCFFFFFF, 0xFFFCF279)                                              # TEXEL0
    if kind == "8-bit":
        cmd(0xFD100000, PALETTE)
        cmd(0xF5000100, 7 << 24)
        cmd(0xF0000000, 7 << 24 | 255 << 14)
        cmd(0xBA000E02, 2 << 14)
    if kind in ("sprite", "rectangle"):
        cmd(0xFD100001, IMAGE)
        cmd(0xF5100000, 7 << 24)
        cmd(0xF3000000, 7 << 24 | (W * H - 1) << 12 | 2048 // (W // 4))
        cmd(0x05000017, MATRIX)
        cmd(0x04000017 if kind == "sprite" else 0x03000017, SPRITE)
    else:
        cmd(0x02000017 if "copy" in kind else 0x0100001B, BG)
    cmd(0xE9000000)
    cmd(0xB8000000)
    return struct.pack(">%dI" % len(c), *c)


def cartridge(path, kind):
    ci8 = kind == "8-bit"
    at = 16 if kind == "from its middle" else 0
    bg = struct.pack(">HHhHHHhHIHBBHHHHiI", at << 5, W << 2, X << 2, W << 2, 0, H << 2, Y << 2, H << 2,
                     IMAGE, 0, 2 if ci8 else 0, 1 if ci8 else 2, 0, 0, 1024, 1024, 0, 0)
    sprite = struct.pack(">hHHHhHHHHHBBBB", X << 2, 1024, W << 5, 0, Y << 2, 1024, H << 5, 0, W // 4, 0, 0, 2, 0, 0)
    texels = [(x, y) for y in range(H) for x in range(W)]
    image = b"".join(struct.pack(">B" if ci8 else ">H", index(x, y) if ci8 else color(x, y)) for x, y in texels)
    areas = {g.DL: display_list(kind), BG: bg, SPRITE: sprite, IMAGE: image,
             MATRIX: struct.pack(">iiiihhHH", 0x10000, 0, 0, 0x10000, 0, 0, 1024, 1024),
             PALETTE: b"".join(struct.pack(">H", indexed(i)) for i in range(256)),
             g.UDATA: (b"\0" * 0x40 + b"RSP Gfx ucode S2DEX  1.06 Yoshitaka Yasumoto Nintendo." + b"\0").ljust(0x800, b"\0")}
    g.cartridge(path, False, "S2DEX IMAGES", areas=areas)


def index(x, y):
    return (x * 7 + y * 13) & 255


def indexed(i):
    return (i & 31) << 11 | (i >> 3) << 6 | (31 - (i & 31)) << 1 | 1


def wrong(frame, kind, bgra):
    """the texels, of W x H, not shown in all of their pixel"""
    bad = 0
    for y in range(H):
        for x in range(W):
            u = (x + 16) % W if kind == "from its middle" else x
            c = indexed(index(u, y)) if kind == "8-bit" else color(u, y)
            want = [(v << 3 | v >> 2) for v in (c >> 11 & 31, c >> 6 & 31, c >> 1 & 31)]
            for k in range(4):
                px = g.pixel(frame, 2 * (X + x) + (k & 1), 2 * (Y + y) + (k >> 1))
                got = (px[2], px[1], px[0]) if bgra else px[:3]
                if any(abs(a - b) > 2 for a, b in zip(got, want)):
                    bad += 1
                    break
    return bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--gl", required=True)
    ap.add_argument("--vk")
    a = ap.parse_args()
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        for kind in KINDS:
            rom = os.path.join(tmp, "%d.z64" % KINDS.index(kind))
            cartridge(rom, kind)
            for api, host in (("opengl", a.gl), ("vulkan", a.vk)):
                for gfx in ("gliden64", "gln64") if host else ():
                    # (GLideN64 puts sprites where the microcode's corrections do)
                    if gfx == "gliden64" and kind in ("sprite", "rectangle"):
                        continue
                    try:
                        bad = wrong(g.run(os.path.abspath(host), os.path.abspath(a.core), rom, tmp, api, gfx,
                                          options=("parallel-n64-gln64-API=" + api,)), kind, api == "opengl")
                    except RuntimeError as e:
                        bad = str(e)[:80]
                    print("%-16s %-8s %-7s %s" % (kind, gfx, api, "%s of %d texels wrong" % (bad, W * H) if bad else "ok"))
                    failed += bool(bad)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
