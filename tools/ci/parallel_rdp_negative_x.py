#!/usr/bin/env python3
"""parallel-RDP binning triangles whose edges start left of x = 0.

The tile binning shader walks each edge in 64 bits: the start X plus the
slope times the lines. It added the start X as unsigned, so for one left
of 0 the high word came out one too big wherever the edge reached x >= 0.
The edge then saturated to the full width and the triangle was binned to
every tile across its lines, more tile instances than the conservative
count the queue flushes by; the tiles past the limit came out black.

A cartridge built here hands the RDP, at each vertical blank, a fan of
thin strips from the top of the frame to the bottom, every edge starting
left of 0 and leaning right into the frame. The colour image left in RDRAM
must be angrylion's, every pixel, with the default shaders and the ones
for devices without 8-bit or 16-bit storage, threaded and not.

  parallel_rdp_negative_x.py --core parallel_n64_libretro.so --host ./lrhost_vk
"""
import argparse, os, struct, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gliden64_ubershader import mips  # noqa: E402

FB, LIST = 0x100000, 0x200000
WIDTH, HEIGHT = 320, 240
PAYLOAD = 0x4000
PRIM = (0xff, 0xc0, 0x40)
FRAMES = 12
OPTIONS = ["parallel-n64-rspplugin=hle", "parallel-n64-cpucore=cached_interpreter"]
# Forty strips: each fully binned is 40 x 30 tiles, 48000 instances in
# all, past the 32768 one flush holds; their real boxes stay under it.
STRIPS = 40
START = -8.0     # every edge's X at the top line, in pixels
STRIP = 4.0      # the strip's width
MODES = {"threaded": {}, "single-threaded": {"PARALLEL_RDP_SINGLE_THREADED_COMMAND": "1"},
         "no-8bit-storage": {"PARALLEL_RDP_NO_STORAGE_8BIT": "1"},
         "no-16bit-storage": {"PARALLEL_RDP_NO_STORAGE_16BIT": "1"}}


def strips():
    """(left at the top, right at the top, slope) of each strip"""
    out = []
    for k in range(STRIPS):
        bottom = 12.0 + k * (WIDTH - 20.0) / (STRIPS - 1)
        out.append((START - STRIP, START, (bottom - START) / HEIGHT))
    return out


def fixed(v):
    return int(round(v * 65536)) & 0xffffffff


def strip(left, right, slope):
    """a non-shaded triangle (0x08), the major edge on the right, from the
    first line to the last; M and L the same edge"""
    return [0x08000000 | ((HEIGHT * 4) & 0x3fff), 0,
            fixed(left), fixed(slope), fixed(right), fixed(slope), fixed(left), fixed(slope)]


def rdp_list():
    c = [0x3F000000 | (2 << 19) | (WIDTH - 1), FB,
         0x2D000000, ((WIDTH * 4) << 12) | (HEIGHT * 4),
         0x27000000, 0,
         0x2F000000 | (3 << 20), 0,                                          # fill
         0x37000000, 0,
         0x36000000 | (((WIDTH - 1) * 4) << 12) | ((HEIGHT - 1) * 4), 0,
         0x27000000, 0,
         0x2F000000 | (6 << 9), 0x0F0A4000,                                  # one cycle, opaque
         0x3CFFFFFF, 0xFFFDF6FB,                                             # PRIMITIVE
         0x3A000000, (PRIM[0] << 24) | (PRIM[1] << 16) | (PRIM[2] << 8) | 0xff]
    for s in strips():
        c += strip(*s)
    c += [0x29000000, 0]
    return c


def cartridge(path):
    t0, t1, t2, t3 = 8, 9, 10, 11
    lui = lambda rt, imm: mips(0x0f, 0, rt, imm)
    ori = lambda rt, rs, imm: mips(0x0d, rs, rt, imm)
    sw = lambda rt, off, base: mips(0x2b, base, rt, off)
    lw = lambda rt, off, base: mips(0x23, base, rt, off)
    bne = lambda rs, rt, off: mips(0x05, rs, rt, off)
    beq = lambda rs, rt, off: mips(0x04, rs, rt, off)
    li = lambda rt, v: [lui(rt, (v >> 16) & 0xffff), ori(rt, rt, v & 0xffff)]

    cmds = rdp_list()
    payload = struct.pack(">%dI" % len(cmds), *cmds)
    prog = []
    # PI DMA the list to RDRAM
    prog += li(t0, 0xA4600000) + li(t1, LIST) + [sw(t1, 0, t0)]
    prog += li(t1, 0x10000000 + PAYLOAD) + [sw(t1, 4, t0)]
    prog += li(t1, len(payload) - 1) + [sw(t1, 0xC, t0)]
    prog += [lui(t0, 0xA440)]
    for k, v in enumerate([0x3002, FB, WIDTH, 2, 0, 0x03E52239, 0x20D, 0xC15, 0x0C150C15,
                           0x006C02EC, 0x002501FF, 0x000E0204, 0x200, 0x400]):
        prog += li(t2, v) + [sw(t2, 4 * k, t0)]
    # the list again at each vertical blank
    prog += li(t0, 0xA4100000)
    prog += [ori(t1, 0, 1), sw(t1, 0xC, t0)]         # clear XBUS: from RDRAM
    prog += li(t2, 0xA4400010)
    start = len(prog)
    prog += [lw(t1, 0, t2), ori(t3, 0, 0x200), bne(t1, t3, -3), 0]
    prog += li(t1, LIST) + [sw(t1, 0, t0)]
    prog += li(t1, LIST + len(payload)) + [sw(t1, 4, t0)]
    prog += [lw(t1, 0, t2), ori(t3, 0, 0x200), beq(t1, t3, -3), 0]
    prog += [beq(0, 0, start - len(prog) - 1), 0]

    image = bytearray(max(0x100000, PAYLOAD + len(payload)))
    image[0:4] = (0x80371240).to_bytes(4, "big")
    image[8:12] = (0x80000400).to_bytes(4, "big")
    image[0x20:0x34] = b"PARALLEL RDP NEG X  "
    assert 0x40 + 4 * len(prog) <= 0x1000
    for k, word in enumerate(prog):
        image[0x40 + 4 * k:0x40 + 4 * k + 4] = (word & 0xffffffff).to_bytes(4, "big")
    image[PAYLOAD:PAYLOAD + len(payload)] = payload
    with open(path, "wb") as f:
        f.write(image)


def framebuffer(host, core, rom, tmp, plugin, env_extra):
    """the colour image in RDRAM after the last frame, as the guest sees it"""
    ram = os.path.join(tmp, "ram")
    env = dict(os.environ, LRHOST_SYSTEM_DIR=os.path.join(tmp, "sys"), LRHOST_RAMDUMP=ram)
    env.update(env_extra)
    p = subprocess.run([host, core, rom, str(FRAMES)] + OPTIONS + ["parallel-n64-gfxplugin=" + plugin],
                       env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
    if p.returncode != 0:
        sys.stdout.write(p.stdout.decode("utf-8", "replace")[-2000:])
        raise RuntimeError("exit %d" % p.returncode)
    with open(ram, "rb") as f:
        f.seek(FB)
        return f.read(WIDTH * HEIGHT * 2)


def drawn(fb):
    """pixels the strips drew"""
    return sum(1 for i in range(0, len(fb), 2) if fb[i] or fb[i + 1])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    a = ap.parse_args()
    core, host = os.path.abspath(a.core), os.path.abspath(a.host)
    failures = 0
    with tempfile.TemporaryDirectory() as tmp:
        rom = os.path.join(tmp, "negative_x.z64")
        cartridge(rom)
        want = framebuffer(host, core, rom, tmp, "angrylion", {})
        if drawn(want) < WIDTH * HEIGHT // 8:
            print("angrylion drew %d pixels: the cartridge is broken" % drawn(want))
            return 1
        for mode, env in MODES.items():
            got = framebuffer(host, core, rom, tmp, "parallel", env)
            bad = sum(1 for i in range(0, len(got), 2) if got[i:i + 2] != want[i:i + 2])
            print("parallel-RDP %-16s edges from x < 0 %s (%d of %d pixels unlike angrylion's)"
                  % (mode, "ok" if not bad else "FAIL", bad, WIDTH * HEIGHT))
            failures += 1 if bad else 0
    print("%d failed" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
