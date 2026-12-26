#!/usr/bin/env python3
"""Frames that come as RDP lists, with no display list, are shown by the renderers of display lists.

A program that draws into the one image it shows, with and without a sync full:
once and never again, before the first vertical interrupt or after it, or in
another color every field, the image of 16 bits or of 32; one that draws into two images in turn; a list that
ends within a command, and one in DMEM.

  rdp_frames.py --core parallel_n64_libretro.so [--gl ./lrhost_gl] [--vk ./lrhost_vk]
"""
import argparse, os, sys, tempfile, subprocess

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cpu_run_length import CPUS, addiu, beq, bne, li, lw, ori, sw  # noqa: E402
from cpu_fpu import image, words  # noqa: E402
from cpu_bus import CODE  # noqa: E402

# clear of the image, which a renderer may fill in RDRAM too
LIST, IMAGE, BACK, DPC, VI, DMEM = 0x80180000, 0x100000, 0x140000, 0xa4100000, 0xa4400000, 0xa4000000
T0, T1, T2 = 8, 9, 10
RED, GREEN, BLUE = 0xf801, 0x07c1, 0x003f
SHOWN = {RED: 0xf80000, GREEN: 0x00f800, BLUE: 0x0000f8}
FRAMES = 40


def fill(color, sync=True, to=IMAGE):
    """fills a 320x240 16-bit image"""
    return [0x3f10013f, to, 0x2d000000, 0x005003c0, 0x2f300000, 0, 0x37000000, color << 16 | color,
            0x364fc3bc, 0, 0x27000000, 0] + ([0x29000000, 0] if sync else [])


def fill32(rgb):
    """fills a 320x240 32-bit image"""
    return [0x3f18013f, IMAGE, 0x2d000000, 0x005003c0, 0x2f300000, 0, 0x37000000, rgb << 8 | 0xff,
            0x364fc3bc, 0, 0x27000000, 0, 0x29000000, 0]


def kick(start, end):
    return li(T0, DPC) + li(T1, start) + [sw(T1, 0, T0)] + li(T1, end) + [sw(T1, 4, T0)]


def field():
    """waits for the vertical blank to come round"""
    wait = lambda branch: [lw(T1, 0x10, T0), addiu(T2, 0, 0x1e0), branch(T1, T2, -3), 0]
    return li(T0, VI) + wait(beq) + wait(bne)


def program(lists, wait=0, every=False, dmem=False, cut=0, flip=False, deep=False):
    data, at = [], []
    for each in lists:
        at.append((LIST + 4 * len(data), LIST + 4 * (len(data) + len(each))))
        data += each
    code = li(T0, DPC) + [ori(T1, 0, 2 if dmem else 1), sw(T1, 0xc, T0)]
    if deep:
        # the VI's image too: its mode the one of before, of 32 bits
        code += li(T0, VI) + [lw(T1, 0, T0), ori(T1, T1, 3), sw(T1, 0, T0)]
    code += field() * wait
    if dmem:
        code += li(T0, 0xa0000000 | at[0][0] & 0x1fffffff) + li(T1, DMEM)
        for k in range(len(lists[0])):
            code += [lw(T2, 4 * k, T0), sw(T2, 4 * k, T1)]
        code += kick(0, 4 * len(lists[0]))
        at = []
    loop = len(code)
    for k, (start, end) in enumerate(at):
        if cut:
            code += kick(start, start + cut) + kick(start + cut, end)
        else:
            code += kick(start, end)
        if flip:
            code += li(T0, VI) + li(T1, BACK if k & 1 else IMAGE) + [sw(T1, 4, T0)]
        if every:
            code += field()
    if every:
        code += [beq(0, 0, loop - len(code) - 1), 0]
    return code + [beq(0, 0, -1), 0], data


COLORS = [RED, GREEN, BLUE]
# a triangle of no lines, a word of which is a jump to the list's start for
# whoever takes it for a display list
JUMP = [0x08000000, 0, 0x06010000, LIST & 0x1fffffff] + [0] * 4
CASES = [
    ("once, before the first interrupt", program([fill(RED)]), [RED]),
    ("once, after a few", program([fill(GREEN)], wait=4), [GREEN]),
    ("once, with no sync full", program([fill(BLUE, False)], wait=4), [BLUE]),
    ("cut within a command", program([fill(RED)], wait=4, cut=0x24), [RED]),
    ("after what a display list jumps by", program([JUMP + fill(RED)], wait=4), [RED]),
    ("from DMEM", program([fill(GREEN)], wait=4, dmem=True), [GREEN]),
    ("another every field", program([fill(c) for c in COLORS], every=True), COLORS),
    ("the same with no sync full", program([fill(c, False) for c in COLORS], every=True), COLORS),
    ("another of 32 bits every field", program([fill32(SHOWN[c]) for c in COLORS], every=True, deep=True), COLORS),
    ("in two images in turn", program([fill(c, to=k & 1 and BACK or IMAGE) for k, c in enumerate(COLORS * 2)],
                                      every=True, flip=True), COLORS),
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--gl")
    ap.add_argument("--vk")
    a = ap.parse_args()
    failed = 0
    for what, (code, data), want in CASES:
        for host, gfx in [(host, gfx) for host in (a.gl, a.vk) if host for gfx in ("gliden64", "glide64", "gln64", "rice")]:
            with tempfile.TemporaryDirectory() as tmp:
                rom, out = os.path.join(tmp, "frames.z64"), os.path.join(tmp, "out")
                os.mkdir(out)
                image(rom, b"RDP FRAMES", [(CODE, words(code)), (LIST, words(data))], [], CODE)
                env = dict(os.environ, EGL_PLATFORM="surfaceless", LRHOST_SYSTEM_DIR=tmp, LRHOST_DUMPDIR=out,
                           LRHOST_DUMP_FROM="1", LRHOST_DUMP_TO=str(FRAMES))
                try:
                    status = subprocess.run([os.path.abspath(host), os.path.abspath(a.core), rom, str(FRAMES),
                                            "parallel-n64-gfxplugin=" + gfx, "parallel-n64-rspplugin=cxd4",
                                            "parallel-n64-cpucore=" + CPUS[-1]],
                                           env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60).returncode
                except subprocess.TimeoutExpired:
                    status = "never"
                seen = []
                for name in sorted(n for n in os.listdir(out) if n.endswith(".raw")):
                    with open(os.path.join(out, name), "rb") as f:
                        frame = f.read()
                    # the pixel in the middle, to the RDP's five bits
                    with open(os.path.join(out, name + ".size")) as f:
                        w, h = (int(v) for v in f.read().split())
                    middle = 4 * (h // 2 * w + w // 2)
                    # Vulkan's images have red first
                    order = "big" if host == a.vk else "little"
                    seen.append(int.from_bytes(frame[middle:middle + 3], order) & 0xf8f8f8)
            wanted = [SHOWN[c] for c in want]
            if status:
                ok, got = False, "exit %s" % status
            elif len(want) == 1:
                ok, got = seen[-1:] == wanted, "the last is %s" % ["%06x" % c for c in seen[-1:]]
            else:
                # one of three every field, in turn: a boot's worth may be missing
                turns = sum(a in wanted and b == wanted[(wanted.index(a) + 1) % 3] for a, b in zip(seen, seen[1:]))
                ok, got = turns >= FRAMES * 3 // 4, "%d of %d follow on" % (turns, FRAMES - 1)
            print("%-3s %-8s %-34s %s%s" % ("gl" if host == a.gl else "vk", gfx, what, "ok" if ok else "WRONG: ", "" if ok else got))
            failed += not ok
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
