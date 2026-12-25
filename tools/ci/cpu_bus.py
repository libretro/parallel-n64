#!/usr/bin/env python3
"""What the CPU finds on the other side of its bus: PI transfers to RDRAM at any
address, the cartridge after a write to it, stores of less and more than a word
to the RSP's memory and PIF RAM, and the RSP's status when it breaks, halts
itself or waits, with nothing to interrupt the CPU, for it or for the semaphore.

Run on every CPU core, with each RSP that runs microcode, against what a
console does (n64-systemtest checks the same rules there).

  cpu_bus.py --core parallel_n64_libretro.so --host ./lrhost [--seed 1]
"""
import argparse, os, random, struct, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cpu_run_length import CPUS, STATUS, addiu, beq, bne, li, lw, mtc0, ori, sw  # noqa: E402
from cpu_fpu import FR, image, words  # noqa: E402
from gliden64_hle_dl import mips  # noqa: E402

RSPS = ("cxd4", "parallel")
CODE, PATTERN, OUT, AREA = 0x80010000, 0x80100000, 0x80110000, 0x80200000
ON_CART, FILL_ON_CART = 0x1000, 0x2000      # what is copied, and what is there before
AREAS, SIZE = 400, 0x1000
CART, PI, SP, DMEM, IMEM, SP_PC, PIF = 0xb0000000, 0xa4600000, 0xa4040000, 0xa4000000, 0xa4001000, 0xa4080000, 0xbfc007c0
SI_STATUS = 0xa4800018
OLD = 0xaa
DONE = 0x600d600d

sb = lambda rt, off, base: mips(0x28, base, rt, off)
sh = lambda rt, off, base: mips(0x29, base, rt, off)
sd = lambda rt, off, base: mips(0x3f, base, rt, off)
ld = lambda rt, off, base: mips(0x37, base, rt, off)
andi = lambda rt, rs, imm: mips(0xc, rs, rt, imm)
# the RSP's own
sp_mtc0 = lambda rt, rd: 0x40800000 | rt << 16 | rd << 11
sp_mfc0 = lambda rt, rd: 0x40000000 | rt << 16 | rd << 11
BREAK = 0xd
CLR_HALT, SET_HALT, CLR_BROKE, CLR_INTR, CLR_INTR_BREAK = 1, 2, 4, 8, 0x80
SET_SIG0, SET_SIG1, SIG0, SIG1, CLR_SIGS = 0x400, 0x1000, 0x80, 0x100, 0xaaaa00
GO = CLR_HALT | CLR_INTR | CLR_INTR_BREAK


def transfer(memory, cart, dram, length):
    """What the PI makes of a transfer, buffer by buffer; returns the two addresses it ends with"""
    source, largest, first = 0, 128, True
    while length > 0:
        off, row = dram & 7, 0x800 - (dram & 0x7ff)
        size = min(largest - off, row)
        taken = min(length, size)
        put = taken if first and taken < 127 - off else taken + 1 & ~1
        for k in range(max(0, put - off)):
            memory[dram + k] = cart[source + k]
        source += taken + 1 & ~1
        dram = dram + max(0, put - off) + 7 & ~7
        length -= taken + 1 & ~1
        largest, first = 128 - off if row < 8 else 128, False
    return source, dram


def transfers(rng):
    lengths = [1, 2, 3, 5, 6, 7, 8, 9, 16, 50, 51, 52, 53, 57, 58, 63, 64, 66, 119, 120, 121, 122, 123, 124, 125, 126,
               127, 128, 129, 130, 131, 132, 133, 134, 135, 224, 255, 256, 284, 401]
    every = [(row, off, n) for row in (8, 16, 64, 136, 0x800) for off in (0, 2, 4, 6) for n in lengths]
    return rng.sample(every, AREAS)


class Script:
    """Code whose results go one word after another to OUT, with what they are to be"""

    def __init__(self):
        self.code, self.want, self.areas = [], [], []

    def out(self, name, value, register=2):
        self.code += [sw(register, 0, 21), addiu(21, 21, 4)]
        self.want.append((name, value))

    def load(self, name, value, address):
        self.code += li(8, address) + [lw(2, 0, 8)]
        self.out(name, value)

    def store(self, address, value, op=sw, off=0):
        self.code += li(8, address) + li(9, value) + [op(9, off, 8)]

    def wait(self, address, bits, value):
        self.code += li(8, address) + [lw(9, 0, 8), andi(9, 9, bits), ori(10, 0, value), bne(9, 10, -4), 0]

    def run(self, program, status=GO, halts=True):
        """has the RSP run @program from the start; at most some thousand looks at whether it is done"""
        for k, word in enumerate(program):
            self.store(IMEM + 4 * k, word)
        self.store(SP_PC, 0)
        self.store(SP + 0x10, status)
        if halts:
            self.halted()

    def halted(self):
        self.code += li(8, SP + 0x10) + [ori(11, 0, 20000), lw(2, 0, 8), andi(9, 2, 1), bne(9, 0, 3), addiu(11, 11, -1),
                                         bne(11, 0, -5), 0]


def script(cases):
    s = Script()
    s.code += li(2, FR) + [mtc0(2, STATUS), 0, 0] + li(21, OUT)

    # transfers, each to an area of its own
    s.store(PI + 0x10, 3)
    s.code += li(20, PI) + li(16, AREA) + li(17, 0x10000000 + ON_CART) + li(18, 0x10000000 + FILL_ON_CART)
    idle = [lw(9, 16, 20), andi(9, 9, 3), bne(9, 0, -3), 0]
    for k, (row, off, n) in enumerate(cases):
        at = 0x800 - row + off if row < 0x800 else off
        s.code += [sw(16, 0, 20), sw(18, 4, 20), ori(9, 0, SIZE - 1), sw(9, 12, 20)] + idle
        s.code += [addiu(9, 16, at), sw(9, 0, 20), sw(17, 4, 20), ori(9, 0, n - 1), sw(9, 12, 20)] + idle
        memory = bytearray([OLD]) * (2 * SIZE)
        source, end = transfer(memory, PATTERN_BYTES, at, n)
        what = "%d bytes to %d + %d before a row's end" % (n, row, off)
        s.code += [lw(2, 4, 20)]
        s.out(what + ": cartridge address", 0x10000000 + ON_CART + source)
        s.code += [lw(2, 0, 20)]
        s.out(what + ": RDRAM address", AREA % 0x1000000 + SIZE * k + end)
        s.areas.append((what, bytes(memory[:SIZE])))
        s.code += [addiu(16, 16, SIZE)]
    s.store(PI + 0x10, 3)

    # the cartridge after a write
    here = CART + ON_CART
    first = struct.unpack(">I", PATTERN_BYTES[:4])[0]
    for what, op, off, latched in (("a word", sw, 0, 0x123456ba), ("a halfword", sh, 0, 0x56ba0000),
                                   ("a byte", sb, 0, 0xba000000), ("a byte at 1", sb, 1, 0x56ba0000),
                                   ("a halfword at 2", sh, 2, 0x123456ba)):
        s.store(CART, 0x123456ba, op, off)
        s.code += li(8, here) + li(9, 0xdecaf) + li(10, PI)
        s.code += [sw(9, 0, 8), lw(3, 16, 10), lw(4, 0, 8), lw(5, 16, 10), lw(6, 0, 8)]
        s.code += [andi(3, 3, 3), andi(5, 5, 3)]
        s.out("the bus after %s to the cartridge" % what, 2, 3)
        s.out("the cartridge read after %s to it" % what, latched, 4)
        s.out("the bus after that", 0, 5)
        s.out("the cartridge read again", first, 6)
        s.store(PI + 0x10, 3)
    s.code += li(8, PATTERN) + [ld(9, 0, 8)] + li(8, here + 8) + [sd(9, 0, 8), lw(2, 0, 8), lw(3, 16, 10)]
    s.out("the cartridge read after a doubleword to it", first)
    s.code += [andi(3, 3, 7)]
    s.out("the bus after that", 0, 3)
    s.store(CART, 0x123456ba)
    s.code += [ori(9, 0, 2000), addiu(9, 9, -1), bne(9, 0, -2), 0, lw(3, 16, 10), andi(3, 3, 3)]
    s.out("the bus some time after a write", 0, 3)
    s.load("the cartridge some time after a write", first, here)

    # stores of other sizes
    for off in range(4):
        s.store(DMEM + 4 * off, 0xdeadbeef)
        s.store(DMEM + 4 * off, 0x12345678, sb, off)
        s.load("DMEM after a byte at %d" % off, 0x12345678 << 24 - 8 * off & 0xffffffff, DMEM + 4 * off)
    for off in (0, 2):
        s.store(IMEM, 0xdeadbeef)
        s.store(IMEM, 0x12345678, sh, off)
        s.load("IMEM after a halfword at %d" % off, 0x12345678 << 16 - 8 * off & 0xffffffff, IMEM)
    s.store(DMEM, 0x11111111)
    s.store(DMEM + 4, 0x22222222)
    s.code += li(8, PATTERN) + [ld(9, 0, 8)] + li(8, DMEM) + [sd(9, 0, 8)]
    s.load("DMEM after a doubleword", first, DMEM)
    s.load("the word after it", 0x22222222, DMEM + 4)
    s.store(DMEM + 0x3e000, 0x76543210)
    s.load("DMEM after a store to its last mirror", 0x76543210, DMEM)
    for what, op, off, left in (("a byte at 1", sb, 1, 0x56780000), ("a halfword at 0", sh, 0, 0x56780000),
                                ("a halfword at 2", sh, 2, 0x12345678)):
        s.store(PIF, 0x55555555)
        s.wait(SI_STATUS, 3, 0)
        s.store(PIF, 0x12345678, op, off)
        s.load("PIF RAM after " + what, left, PIF)
        s.wait(SI_STATUS, 3, 0)

    # the RSP, with nothing to interrupt
    count = [lw(1, 0, 0), addiu(1, 1, 1), sw(1, 0, 0), BREAK]
    s.store(DMEM, 0)
    s.store(DMEM + 0xfc0, 0)
    s.store(SP + 0x10, SET_HALT | CLR_BROKE | CLR_INTR | CLR_SIGS)
    s.run(count)
    s.out("the RSP's status after a break", 3)
    s.load("its PC", 0x10, SP_PC)
    s.run(count)
    s.out("after another run with BROKE left set", 3)
    s.load("the runs there were", 2, DMEM)
    s.store(SP + 0x10, CLR_BROKE)
    s.load("the status after clearing BROKE", 1, SP + 0x10)
    s.run([addiu(2, 0, SET_HALT), sp_mtc0(2, 4), 0, 0, addiu(1, 0, 77), sw(1, 0, 0), BREAK])
    s.out("the status after the RSP halts itself", 1)
    s.load("what comes after the halt", 2, DMEM)
    s.store(SP + 0x10, GO)
    s.halted()
    s.out("the status once it was let go on", 3)
    s.load("what it did then", 77, DMEM)
    # it says it runs, and waits for an answer: with BROKE of before still set
    s.run([addiu(2, 0, SET_SIG0), sp_mtc0(2, 4), sp_mfc0(3, 4), andi(3, 3, SIG1), beq(3, 0, -3), 0,
           addiu(1, 0, 78), sw(1, 0, 0), BREAK], halts=False)
    s.wait(SP + 0x10, SIG0, SIG0)
    s.store(SP + 0x10, SET_SIG1)
    s.halted()
    s.out("the status after an answer the RSP waited for", 3 | SIG0 | SIG1)
    s.load("what it did then", 78, DMEM)
    # the CPU has the semaphore, and the RSP waits for it to let go
    s.store(SP + 0x10, CLR_BROKE | CLR_SIGS)
    s.store(SP + 0x1c, 0)
    s.load("the semaphore when free", 0, SP + 0x1c)
    s.run([addiu(2, 0, SET_SIG0), sp_mtc0(2, 4), sp_mfc0(3, 7), bne(3, 0, -2), 0, sp_mfc0(4, 7),
           addiu(1, 0, 79), sw(1, 0, 0), sw(4, 4, 0), BREAK], halts=False)
    s.wait(SP + 0x10, SIG0, SIG0)
    s.load("DMEM while the RSP waits for the semaphore", 78, DMEM)
    s.store(SP + 0x1c, 0)
    s.halted()
    s.out("the status once it had the semaphore", 3 | SIG0)
    s.load("what it did then", 79, DMEM)
    s.load("the semaphore the RSP read again", 1, DMEM + 4)
    s.load("the semaphore it left taken", 1, SP + 0x1c)
    s.store(SP + 0x10, CLR_BROKE | CLR_SIGS)

    s.code += li(2, DONE)
    s.out("the end", DONE)
    s.code += [0x1000ffff, 0]
    return s


PATTERN_BYTES = bytes((37 * k + (k >> 8)) & 0xff for k in range(0x1000))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--cpu", choices=CPUS, action="append")
    ap.add_argument("--rsp", choices=RSPS, action="append")
    a = ap.parse_args()
    cases, failed = transfers(random.Random(a.seed)), 0
    with tempfile.TemporaryDirectory() as tmp:
        rom, ram = os.path.join(tmp, "bus.z64"), os.path.join(tmp, "ram")
        s = script(cases)
        image(rom, b"CPU BUS", [(PATTERN, PATTERN_BYTES + bytes([OLD]) * SIZE), (CODE, words(s.code))], [], CODE)
        for cpu in a.cpu or CPUS:
            for rsp in a.rsp or RSPS:
                if os.path.exists(ram):
                    os.remove(ram)
                try:
                    p = subprocess.run([os.path.abspath(a.host), os.path.abspath(a.core), rom, "60",
                                        "parallel-n64-gfxplugin=angrylion", "parallel-n64-rspplugin=" + rsp,
                                        "parallel-n64-cpucore=" + cpu],
                                       env=dict(os.environ, LRHOST_SYSTEM_DIR=tmp, LRHOST_RAMDUMP=ram),
                                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
                except subprocess.TimeoutExpired:
                    print("%-26s %-10s does not come to an end" % (cpu, rsp))
                    failed += 1
                    continue
                wrong = []
                if p.returncode:
                    wrong.append("exit %d" % p.returncode)
                else:
                    with open(ram, "rb") as f:
                        f.seek(OUT & 0xffffff)
                        left = struct.unpack("<%dI" % len(s.want), f.read(4 * len(s.want)))
                        f.seek(AREA & 0xffffff)
                        areas = f.read(SIZE * len(s.areas))
                    areas = struct.pack(">%dI" % (len(areas) // 4), *struct.unpack("<%dI" % (len(areas) // 4), areas))
                    wrong += ["%s: %x, not %x" % (what, got, want) for got, (what, want) in zip(left, s.want) if got != want]
                    for k, (what, want) in enumerate(s.areas):
                        got = areas[SIZE * k:SIZE * (k + 1)]
                        if got != want:
                            at = next(i for i in range(SIZE) if got[i] != want[i])
                            wrong.append("%s: %02x at %#x, not %02x" % (what, got[at], at, want[at]))
                for line in wrong[:12]:
                    print("  " + line)
                print("%-26s %-10s %d of %d wrong" % (cpu, rsp, len(wrong), len(s.want) + len(s.areas)))
                failed += len(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
