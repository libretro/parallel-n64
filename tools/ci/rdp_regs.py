#!/usr/bin/env python3
"""The RDP's registers as the CPU and the RSP see them, and the MI's repeat mode.

START is taken once and waits for END, a frozen RDP keeps a list and one more
until it is let go on, the status says what runs from where, and a sync full
interrupts whoever sent the list, with every renderer. A store in the repeat
mode fills up to 128 bytes, of one row, whatever its size.

What a console does is what n64-systemtest reads off one. The lists fill small
images; those are looked at with the renderers that draw into RDRAM.

  rdp_regs.py --core parallel_n64_libretro.so --host ./lrhost [--gl ./lrhost_gl] [--vk ./lrhost_vk]
"""
import argparse, os, struct, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cpu_run_length import CPUS, STATUS, addiu, beq, bne, li, lw, mfc0, mtc0, ori, sw  # noqa: E402
from cpu_fpu import FR, image, words  # noqa: E402
from cpu_bus import (BREAK, CLR_BROKE, CLR_INTR, CODE, DMEM, DONE, OUT, PATTERN, RSPS, SET_HALT, SP,  # noqa: E402
                     Script, andi, ld, sb, sd, sh, sp_mfc0, sp_mtc0)

LIST, IMAGE, AREA = 0x80120000, 0x80140000, 0x80150000
MI, DPC = 0xa4300000, 0xa4100000
START, END, CURRENT, STAT, CLOCK = (DPC + 4 * k for k in range(5))
XBUS, FREEZE, CLOCK_ON, PIPE, READY, END_VALID, START_VALID = 1, 2, 8, 0x20, 0x80, 0x200, 0x400
CLR_XBUS, SET_XBUS, CLR_FREEZE, SET_FREEZE, CLR_CLOCK = 1, 2, 4, 8, 0x200
BUSY = READY | PIPE | CLOCK_ON
CAUSE, IP2 = 13, 0x400
PHYS = 0x1fffffff
ROUTINES, JR_RA = 0x80130000, 0x03e00008
lh = lambda rt, off, base: 0x21 << 26 | base << 21 | rt << 16 | off


def fill(at, color, syncs=1):
    """fills 8x8 16-bit pixels at @at"""
    c = color << 16 | color
    return [0x3f100007, at & PHYS, 0x2d000000, 0x00020020, 0x2f300000, 0, 0x37000000, c,
            0x3601c01c, 0, 0x27000000, 0] + [0x29000000, 0] * syncs


def u(address):
    return address | 0x20000000


class Rdp(Script):
    def __init__(self, draws):
        Script.__init__(self)
        self.draws, self.lists, self.images = draws, [], 0

    def list(self, color, syncs=1):
        """-> its address, its end's and its image's"""
        at, img = LIST + 4 * len(self.lists), IMAGE + 0x100 * self.images
        self.images += 1
        self.lists += fill(img, color, syncs)
        end = LIST + 4 * len(self.lists)
        return at & PHYS, end & PHYS, img

    def pixel(self, name, img, value):
        if self.draws:
            self.load(name, value << 16 | value, u(img))

    def send(self, start, end):
        self.store(START, start)
        self.store(END, end)

    def interrupt(self, name, wait=20000):
        """The DP's interrupt line, looked at until it is there; and lets it go"""
        self.code += [ori(11, 0, wait), mfc0(2, CAUSE), 0, andi(2, 2, IP2), bne(2, 0, 3), addiu(11, 11, -1),
                      bne(11, 0, -6), 0]
        self.out(name, IP2)
        self.store(MI, 0x800)
        self.code += [0, 0, mfc0(2, CAUSE), 0, andi(2, 2, IP2)]
        self.out(name + ", cleared", 0)


def script(draws):
    s = Rdp(draws)
    s.code += li(2, FR) + [mtc0(2, STATUS), 0, 0] + li(21, OUT)
    s.store(MI + 0xc, 0x800)                                                # the DP's interrupt, nobody else's
    s.store(MI, 0x800)

    s.store(STAT, SET_FREEZE)
    for v in (0xfff, 0xffffff, 0x12ffffff, 0x12800000, 0xffffffff, 0):
        s.send(v, v)
        for name, reg in ("START", START), ("CURRENT", CURRENT), ("END", END):
            s.load("%s after %x" % (name, v), v & 0xfffff8, reg)
    s.store(START, 0x1238)
    s.load("the status with a START", FREEZE | READY | START_VALID, STAT)
    s.store(START, 0x123450)
    s.load("START after another", 0x1238, START)
    s.load("CURRENT before its END", 0, CURRENT)
    s.store(END, 0x1238)
    s.load("the status with its END", FREEZE | READY, STAT)
    s.load("CURRENT with its END", 0x1238, CURRENT)
    s.store(STAT, CLR_FREEZE)

    # one after the other, as far as END says
    a, end, img = s.list(0x1111, 2)
    s.send(a, a)
    s.load("the status with nothing in the list", BUSY, STAT)
    s.store(END, end - 16)
    s.load("the status without a sync full", BUSY, STAT)
    s.load("CURRENT there", end - 16, CURRENT)
    s.store(END, end - 8)
    s.load("the status after a sync full", READY, STAT)
    s.load("START after it", a, START)
    s.pixel("what it filled", img, 0x1111)
    s.interrupt("its interrupt")
    s.store(END, end)
    s.load("the status after another sync full", READY, STAT)
    s.interrupt("its interrupt as well")

    # frozen: one list, and one waiting for it, through some fields
    a, a_end, a_img = s.list(0x2222)
    b, b_end, b_img = s.list(0x3333)
    s.store(STAT, SET_FREEZE)
    s.send(a, a_end)
    s.load("CURRENT of a list a frozen RDP has", a, CURRENT)
    s.store(START, b)
    s.load("the status with the next START", FREEZE | READY | START_VALID, STAT)
    s.store(END, b_end)
    s.load("the status with the next END", FREEZE | READY | START_VALID | END_VALID, STAT)
    s.code += li(9, 3000000) + [addiu(9, 9, -1), bne(9, 0, -2), 0]
    s.load("the status some time after", FREEZE | READY | START_VALID | END_VALID, STAT)
    s.load("START with two lists", b, START)
    s.load("CURRENT with two lists", a, CURRENT)
    s.load("END with two lists", b_end, END)
    s.pixel("the first image while frozen", a_img, 0)
    s.pixel("the second image while frozen", b_img, 0)
    s.code += [mfc0(2, CAUSE), 0, andi(2, 2, IP2)]
    s.out("no interrupt while frozen", 0)
    s.store(STAT, CLR_FREEZE)
    s.load("the status after both", READY, STAT)
    s.load("CURRENT after both", b_end, CURRENT)
    s.pixel("the first image", a_img, 0x2222)
    s.pixel("the second image", b_img, 0x3333)
    s.interrupt("the interrupt of both")

    # from DMEM, also around its end
    for at in 0, 0x1000 - 56, 0xff0:
        a, end, img = s.list(0x4444 + at)
        for k in range(0, end - a, 4):
            s.code += li(8, u(a) | 0x80000000) + [lw(9, k, 8)] + li(8, DMEM + (at + k) % 0x1000) + [sw(9, 0, 8)]
        s.store(STAT, SET_XBUS)
        s.send(at, at + end - a)
        s.load("the status after a list at %x of DMEM" % at, READY | XBUS, STAT)
        s.load("CURRENT after it", at + end - a, CURRENT)
        s.store(STAT, CLR_XBUS)
        s.pixel("its image", img, 0x4444 + at)
        s.interrupt("its interrupt")

    # from the RSP, which the registers are the same for
    a, end, img = s.list(0x5555)
    s.store(SP + 0x10, SET_HALT | CLR_BROKE | CLR_INTR)
    s.store(DMEM + 0xfc0, 0)
    s.store(DMEM, a)
    s.store(DMEM + 4, end)
    s.store(STAT, CLR_CLOCK)
    s.run([lw(1, 0, 0), lw(2, 4, 0), sp_mtc0(1, 8), sp_mfc0(3, 11), sp_mtc0(2, 8), sp_mtc0(2, 9), sp_mfc0(4, 11),
           sp_mfc0(5, 8), sp_mfc0(6, 10), sp_mfc0(7, 12), sw(3, 8, 0), sw(4, 12, 0), sw(5, 16, 0), sw(6, 20, 0),
           sw(7, 24, 0), BREAK])
    for k, (name, value) in enumerate((("the status the RSP sees with a START", READY | START_VALID),
                                       ("the status it sees after the list", READY), ("START as it sees it", a),
                                       ("CURRENT as it sees it", end))):
        s.load(name, value, DMEM + 8 + 4 * k)
    s.code += li(8, DMEM) + [lw(2, 24, 8), 0x2b << 0 | 0 << 21 | 2 << 16 | 2 << 11]         # sltu v0, zero, v0
    s.out("the clock runs for the RSP", 1)
    s.pixel("the image of the RSP's list", img, 0x5555)
    s.interrupt("its interrupt")

    # and with the RDP frozen, when only the interrupt waits
    a, end, img = s.list(0x6666)
    s.store(DMEM, a)
    s.store(DMEM + 4, end)
    s.store(SP + 0x10, CLR_BROKE)
    s.store(STAT, SET_FREEZE)
    s.run([lw(1, 0, 0), lw(2, 4, 0), sp_mtc0(1, 8), sp_mtc0(2, 9), BREAK])
    s.load("CURRENT after the RSP's list to a frozen RDP", end, CURRENT)
    s.code += [ori(9, 0, 30000), addiu(9, 9, -1), bne(9, 0, -2), 0, mfc0(2, CAUSE), 0, andi(2, 2, IP2)]
    s.out("no interrupt of it while frozen", 0)
    s.store(STAT, CLR_FREEZE)
    s.interrupt("its interrupt once let go on")

    # the MI's repeat, first over code that has run
    s.code += li(16, ROUTINES)
    for value in 1, 2:
        s.code += li(8, MI) + li(10, JR_RA) + li(11, 0x34020000 | value) + li(12, PATTERN + 8)
        s.code += [sw(10, 0, 12), sw(11, 4, 12), ld(10, 0, 12), ori(9, 0, 0x17f), sw(9, 0, 8), sd(10, 0, 16)]
        s.code += [addiu(17, 16, 64), ori(18, 0, 50), 17 << 21 | 0xf809, addiu(18, 18, -1), bne(18, 0, -3), 0]
        s.out("code repeated in place, the %s time" % ("first", "second")[value - 1], value)
    at = AREA
    for op, size, name in (sb, 1, "byte"), (sh, 2, "halfword"), (sw, 4, "word"), (sd, 8, "doubleword"):
        for off, n in (0, 1), (0, 128), (size, 9), (size, 64), (8 - size, 5), (16 - size, 31), (0x7f8, 100):
            s.code += li(16, u(at)) + [ori(9, 0, 0x100 | n - 1)] + li(8, MI) + li(11, PATTERN) + [ld(10, 0, 11), 0]
            s.code += [addiu(16, 16, off), sw(9, 0, 8), op(10, 0, 16)]
            s.areas.append(("a %s at %x repeated for %d" % (name, off, n), repeated(off, size, n)))
            at += 0x800
    s.code += li(2, DONE)
    s.out("the end", DONE)
    s.code += [0x1000ffff, 0]
    return s


VALUE = 0x123456789abcdef1


def repeated(off, size, n):
    row = bytearray(0x800)
    if size == 8:
        bus = struct.pack(">Q", VALUE)
    else:
        bus = struct.pack(">I", VALUE << 8 * (4 - size - off % 4) & 0xffffffff) * 2
    for k in range(off, (off & ~7) + n):
        row[k & 0x7ff] = bus[k & 7]
    return bytes(row)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--gl")
    ap.add_argument("--vk")
    a = ap.parse_args()
    # every CPU core and RSP with one renderer, then every renderer with one of each
    runs = [("angrylion", cpu, rsp, a.host, {}) for cpu in CPUS for rsp in RSPS]
    runs += [("angrylion", CPUS[1], "cxd4", a.host, {"LRHOST_RUNAHEAD": "1"})]
    runs += [("parallel", CPUS[2], "parallel", a.vk, {})] if a.vk else []
    runs += [(gfx, CPUS[2], "cxd4", a.gl, {"EGL_PLATFORM": "surfaceless"}) for gfx in ("gliden64", "glide64", "gln64")
             ] if a.gl else []
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        rom, ram = os.path.join(tmp, "rdp.z64"), os.path.join(tmp, "ram")
        for gfx, cpu, rsp, host, env in runs:
            s = script(gfx in ("angrylion", "parallel"))
            blocks = [(CODE, words(s.code)), (LIST, words(s.lists)), (PATTERN, struct.pack(">Q", VALUE))]
            image(rom, b"RDP REGS", blocks, [], CODE)
            if os.path.exists(ram):
                os.remove(ram)
            what = "%-10s %-24s %-9s%s" % (gfx, cpu, rsp, "run-ahead " if "LRHOST_RUNAHEAD" in env else "")
            try:
                p = subprocess.run([os.path.abspath(host), os.path.abspath(a.core), rom, "60",
                                    "parallel-n64-gfxplugin=" + gfx, "parallel-n64-rspplugin=" + rsp,
                                    "parallel-n64-cpucore=" + cpu],
                                   env=dict(os.environ, LRHOST_SYSTEM_DIR=tmp, LRHOST_RAMDUMP=ram, **env),
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
            except subprocess.TimeoutExpired:
                print(what + "does not come to an end")
                failed += 1
                continue
            wrong = []
            if p.returncode or not os.path.exists(ram):
                wrong.append("exit %d" % p.returncode)
            else:
                with open(ram, "rb") as f:
                    f.seek(OUT & 0xffffff)
                    left = struct.unpack("<%dI" % len(s.want), f.read(4 * len(s.want)))
                    f.seek(AREA & 0xffffff)
                    n = 0x200 * len(s.areas)
                    areas = struct.pack(">%dI" % n, *struct.unpack("<%dI" % n, f.read(4 * n)))
                wrong += ["%s: %x, not %x" % (w, got, want) for got, (w, want) in zip(left, s.want) if got != want]
                wrong += [w for k, (w, want) in enumerate(s.areas) if areas[0x800 * k:0x800 * (k + 1)] != want]
            for line in wrong[:12]:
                print("  " + line)
            print("%s%d of %d wrong" % (what, len(wrong), len(s.want) + len(s.areas)))
            failed += len(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
