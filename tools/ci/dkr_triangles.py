#!/usr/bin/env python3
"""Triangles of Diddy Kong Racing's microcode, by the renderers that know it.

They come as a table, each with texture coordinates of its own: two share an
edge here, one of red texels and one of blue ones. And two of the colours of
their vertices, the edge of those shared too. angrylion draws the latter for
the others to be held to. (The microcode is made up, of the checksums and the
table of commands by which each knows it: there is no more of it here.)

  dkr_triangles.py --core parallel_n64_libretro.so --host ./lrhost [--gl ./lrhost_gl] [--vk ./lrhost_vk]
"""
import argparse, os, struct, sys, tempfile, zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_hle_dl as hle  # noqa: E402

VERTICES = hle.UDATA + 0x800
TRIANGLES = VERTICES + 0x100
LIST = VERTICES + 0x200
QUADS = ((60, 60), (180, 60))
SIZE = 60
RGB = ((255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0))


def swapped(data):
    """RDRAM as the renderers have it, in words of the host"""
    return b"".join(data[i:i + 4][::-1] for i in range(0, len(data), 4))


def with_crc(data, wanted):
    """@data, its last word made for the CRC-32 of it all to be @wanted"""
    forward = [0] * 256
    for i in range(256):
        c = i
        for _ in range(8):
            c = c >> 1 ^ (0xEDB88320 if c & 1 else 0)
        forward[i] = c
    state = zlib.crc32(swapped(data[:-4])) ^ 0xFFFFFFFF
    # back from the end: which entry took it there, a byte at a time
    want, picks = wanted ^ 0xFFFFFFFF, []
    for _ in range(4):
        k = next(i for i in range(256) if forward[i] >> 24 == want >> 24)
        picks.append(k)
        want = (want ^ forward[k]) << 8 & 0xFFFFFFFF
    last = b""
    for k in reversed(picks):
        last += bytes([(state ^ k) & 0xFF])
        state = state >> 8 ^ forward[k]
    out = data[:-4] + last[::-1]
    assert zlib.crc32(swapped(out)) == wanted
    return out


def cartridge(path):
    out, vertices, triangles = [], b"", b""

    def cmd(a, b=0):
        out.extend([a & 0xFFFFFFFF, b & 0xFFFFFFFF])

    cmd(0xED000000, 0x005003C0)
    cmd(0xE7000000)
    cmd(0xFF10013F, hle.FB)
    cmd(0xEF300000)
    cmd(0xF7000000, 0x18C718C7)
    cmd(0xF64FC3BC)
    cmd(0xE7000000)
    cmd(0xEF0000F0, 0)
    cmd(0xFD100007, hle.TEX)
    cmd(0xF5100400, 0x05000000)
    cmd(0xE6000000)
    cmd(0xF4000000, 0x0501C01C)
    cmd(0xE7000000)
    cmd(0xF5100400, 0x000C0030)
    cmd(0xF2000000, 0x0001C01C)
    cmd(0xEF080CF0, 0)
    cmd(0x03800010, hle.VP)
    cmd(0x01000040, hle.MTX)
    cmd(0xBC00000E, 0xFFFF)
    cmd(0xB6000000, 0xFFFFFFFF)
    cmd(0xB7000000, 0x204)
    cmd(0xBB000001, 0xFFFFFFFF)
    for n, (x, y) in enumerate(QUADS):
        for k, (px, py) in enumerate(((x, y + SIZE), (x + SIZE, y + SIZE), (x + SIZE, y), (x, y))):
            vertices += struct.pack(">hhhBBBB", px - 160, 120 - py, 0, *(RGB[k] + (255,)))
        # texels 1 and 5, red and blue
        for corners, s in (((0, 1, 2), 48), ((0, 2, 3), 176)):
            triangles += struct.pack(">BBBB6h", 0x40, *(corners + (s, 48) * 3))
        cmd(0xE7000000)
        cmd(0xFCFFFFFF, 0xFFFE793C if n else 0xFFFCF279)      # SHADE, or TEXEL0
        cmd(0x04000000 | 3 << 19, VERTICES + 40 * n)
        cmd(0x05000000 | (1 << 4 | (not n)) << 16 | 32, TRIANGLES + 32 * n)
    cmd(0xE7000000)
    cmd(0xE9000000)
    cmd(0xB8000000)
    # the commands' table, by which angrylion knows it
    data = bytearray(0x800)
    struct.pack_into(">H", data, 0xBC, 0x1340)
    struct.pack_into(">HHHH", data, 0xBC + 10, 0x1358, 0, 0x145C, 0x146C)
    hle.cartridge(path, False, "DKR TRIANGLES", control=0x3302, areas={
        hle.DL: struct.pack(">4I", 0x06010000, LIST, 0xB8000000, 0),
        hle.MTX: hle.matrix([[1 / 160.0, 0, 0, 0], [0, 1 / 120.0, 0, 0], [0, 0, 0.001, 0], [0, 0, 0, 1]]),
        hle.TEX: struct.pack(">8H", *([0xF801] * 4 + [0x003F] * 4)) * 8,
        # Rice sums the first half of the code
        hle.UCODE: with_crc(with_crc(bytes(0x800), 0x6AEF74F8) + bytes(0x800), 0x8D91244F),
        hle.UDATA: bytes(data),
        VERTICES: vertices.ljust(0x100, b"\0") + triangles.ljust(0x100, b"\0") + struct.pack(">%dI" % len(out), *out)})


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
            runs += [(api, host, gfx, []) for gfx in ("gliden64", "gln64")]
            runs += [(api, host, "rice", ["parallel-n64-rice-API=" + {"gl": "opengl", "vk": "vulkan"}[api]])]
    want, failed = None, 0
    with tempfile.TemporaryDirectory() as tmp:
        rom = os.path.join(tmp, "dkr.z64")
        cartridge(rom)
        for api, host, gfx, options in runs:
            try:
                frame = hle.run(os.path.abspath(host), os.path.abspath(a.core), rom, tmp,
                                "vulkan" if api == "vk" else "opengl", gfx, options=options)
            except RuntimeError as e:
                print("%s %-9s %s" % (api, gfx, e))
                failed += 1
                continue
            h, got = len(frame) // (4 * 640), []
            for x, y in QUADS:
                for dx, dy in ((40, 40), (20, 20)):
                    o = 4 * ((y + dy) * h // 240 * 640 + (x + dx) * 2)
                    c = tuple(frame[o:o + 3])
                    got.append(c if api == "vk" else c[::-1])
            want = want or [(255, 0, 0), (0, 0, 255)] + got[2:]
            wrong = ["%s is %02x%02x%02x, not %02x%02x%02x" % ((what,) + g + w) for what, g, w in
                     zip(("the red one", "the blue one", "the first in colours", "the second"), got, want)
                     if max(abs(p - q) for p, q in zip(g, w)) > 24 or max(g) < 60]
            print("%s %-9s %s" % (api, gfx, "WRONG: " + "; ".join(wrong) if wrong else "ok"))
            failed += bool(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
