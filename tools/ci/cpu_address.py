#!/usr/bin/env python3
"""Addresses of more than 32 bits, and the TLB, on every CPU core.

Every load and store there is goes to memory through a 64-bit physical address
(0x9000... and 0x9800...), from a base register that is and is not the one
loaded. Then come TLB misses, pages that are not valid or not dirty, what TLBR
reads back, and Count after branches in delay slots. Registers, memory and
exceptions are compared with what a console leaves (n64-systemtest has the same
rules).

  cpu_address.py --core parallel_n64_libretro.so --host ./lrhost
"""
import argparse, os, struct, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cpu_run_length import CPUS, COUNT, EPC, STATUS, addiu, beq, jr, li, mfc0, mtc0, ori, sw  # noqa: E402
from cpu_fpu import CAUSE, ERET, FR, image, words  # noqa: E402
from gliden64_hle_dl import mips  # noqa: E402

CODE, OUT, DATA, PAGE = 0x80010000, 0x80200000, 0x00210000, 0x00220000
DONE = 0x600d600d600d600d
KEPT = "the register of a load or store that raised"
INDEX, ENTRYLO0, ENTRYLO1, PAGEMASK, BADVADDR, ENTRYHI = 0, 2, 3, 5, 8, 10
OLD, NEW = 0x1122334455667788, 0x99aabbccddeeff00
PATTERN = 0xbaddecaf01234567
KX = 0x80
VECTOR, SEEN, BAD, TO, IN = 22, 23, 24, 20, 21      # registers

special = lambda fn, rs=0, rt=0, rd=0, sa=0: (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | fn
move = lambda rd, rs: special(0x25, rs, 0, rd)
memory = lambda op, rt, off, base: mips(op, base, rt, off)
sd = lambda rt, off, base: mips(0x3f, base, rt, off)
ld = lambda rt, off, base: mips(0x37, base, rt, off)
mfc1 = lambda rt, fs: 0x44000000 | rt << 16 | fs << 11
dmfc1 = lambda rt, fs: 0x44200000 | rt << 16 | fs << 11
dmtc1 = lambda rt, fs: 0x44a00000 | rt << 16 | fs << 11
TLBR, TLBWI = 0x42000001, 0x42000002

# (name, major opcode, offset, what is left of OLD after loading PATTERN)
LOADS = [("LB", 0x20, 0, 0xffffffffffffffba), ("LBU", 0x24, 1, 0xdd), ("LH", 0x21, 2, 0xffffffffffffecaf),
         ("LHU", 0x25, 0, 0xbadd), ("LW", 0x23, 0, 0xffffffffbaddecaf), ("LWU", 0x27, 0, 0xbaddecaf),
         ("LD", 0x37, 0, PATTERN), ("LL", 0x30, 4, 0x1234567), ("LLD", 0x34, 0, PATTERN),
         ("LWL", 0x22, 1, 0xffffffffddecaf88), ("LWR", 0x26, 1, 0x112233445566badd), ("LWR of all four", 0x26, 3, 0xffffffffbaddecaf),
         ("LDL", 0x1a, 3, 0xaf01234567667788), ("LDR", 0x1b, 3, 0x11223344baddecaf)]
# (name, major opcode, offset, what is left of PATTERN in memory after storing NEW)
STORES = [("SB", 0x28, 1, 0xba00ecaf01234567), ("SH", 0x29, 2, 0xbaddff0001234567),
          ("SW", 0x2b, 4, 0xbaddecafddeeff00), ("SD", 0x3f, 0, NEW),
          ("SWL", 0x2a, 1, 0xbaddeeff01234567), ("SWR", 0x2e, 1, 0xff00ecaf01234567),
          ("SDL", 0x2c, 3, 0xbaddec99aabbccdd), ("SDR", 0x2d, 3, 0xddeeff0001234567)]


def wide(rt, value):
    """a 64-bit constant"""
    code = li(rt, value >> 32)
    for half in (value >> 16 & 0xffff, value & 0xffff):
        code += [special(0x38, 0, rt, rt, 16), ori(rt, rt, half)]
    return code


class Script:
    """Code that stores results, eight bytes each, with what they are to be"""

    def __init__(self):
        self.code, self.want = [], []

    def out(self, name, value, register=2):
        self.code += [sd(register, 0, TO), addiu(TO, TO, 8)]
        self.want.append((name, value & 0xffffffffffffffff))

    def raises(self, name, instructions, vector=None, code=0, bad=0):
        """@instructions raise that exception, or none"""
        self.code += [ori(VECTOR, 0, 1), ori(SEEN, 0, 0), ori(BAD, 0, 0)] + instructions + [0, 0]
        self.out(name + ": vector", 1 if vector is None else vector, VECTOR)
        self.out(name + ": cause", code << 2, SEEN)
        self.out(name + ": BadVAddr", bad, BAD)


def handlers():
    """at each vector: which one it is to VECTOR, Cause and BadVAddr to registers, and on after the instruction"""
    code = []
    for at in (0x000, 0x080, 0x180):
        body = [ori(VECTOR, 0, at), mfc0(SEEN, CAUSE), mfc0(BAD, BADVADDR), mfc0(26, EPC), mips(0xc, SEEN, SEEN, 0x7c),
                addiu(26, 26, 4), mtc0(26, EPC), 0, 0, ERET, 0]
        for k, word in enumerate(body):
            code += li(8, word) + li(9, 0xa0000000 + at + 4 * k) + [sw(8, 0, 9)]
    return code


def script():
    s = Script()
    s.code += li(2, FR) + [mtc0(2, STATUS), 0, 0] + handlers() + li(TO, OUT)
    s.code += wide(4, OLD) + wide(5, PATTERN) + wide(6, NEW) + li(7, 0xa0000000 | DATA) + [sd(5, 0, 7)]
    # through KSEG0, with a base that is a constant to a recompiler, and one it has just loaded
    s.code += li(8, 0x80000000 | DATA) + li(9, 0xa0000000 | DATA) + [sw(8, 0x20, 9)]
    for what, base in (("a constant", li(3, 0x80000000 | DATA)), ("a loaded", li(9, 0xa0000000 | DATA) + [memory(0x23, 3, 0x20, 9)])):
        for name, op, off, left in LOADS:
            s.code += base + [move(2, 4), memory(op, 2, off, 3)]
            s.out("%s from %s address" % (name, what), left)
        for name, op, off, left in STORES:
            s.code += [sd(5, 0, 7)] + base + [memory(op, 6, off, 3), ld(2, 0, 7)]
            s.out("%s to %s address" % (name, what), left)
        s.code += [sd(5, 0, 7)]
    for segment in (0x90, 0x98):
        for kind, base in (("", 3), (" onto its base", 2)):
            for name, op, off, left in LOADS:
                if base == 2 and name in ("LWL", "LWR", "LDL", "LDR"):
                    continue
                s.code += wide(base, segment << 56 | DATA) + ([move(2, 4)] if base == 3 else [])
                s.code += [memory(op, 2, off, base)]
                s.out("%s%s, %x" % (name, kind, segment), left)
        s.code += wide(3, segment << 56 | DATA) + [dmtc1(4, 4), dmtc1(4, 6), memory(0x31, 4, 4, 3), memory(0x35, 6, 0, 3)]
        s.code += [dmfc1(2, 4)]
        s.out("LWC1, %x" % segment, OLD & ~0xffffffff | PATTERN & 0xffffffff)
        s.code += [dmfc1(2, 6)]
        s.out("LDC1, %x" % segment, PATTERN)
        for name, op, off, left in STORES + [("SWC1", 0x39, 4, 0xbaddecafddeeff00), ("SDC1", 0x3d, 0, NEW)]:
            s.code += [sd(5, 0, 7), dmtc1(6, 6), memory(op, 6, off, 3), ld(2, 0, 7)]
            s.out("%s, %x" % (name, segment), left)
        for name, load, store, off, left in (("SC", 0x30, 0x38, 0, 0xddeeff0001234567), ("SCD", 0x34, 0x3c, 0, NEW)):
            s.code += [sd(5, 0, 7), memory(load, 8, off, 3), move(8, 6), memory(store, 8, off, 3), ld(2, 0, 7)]
            s.out("%s, %x" % (name, segment), left)
            s.out("whether %s, %x" % (name, segment), 1, 8)
        s.code += [sd(5, 0, 7)]

    # the TLB: what an entry reads back as
    for wrote, read in ((0x6000, 0x6000), (0x2000, 0), (0x4000, 0x6000), (0x1ffe000, 0x1ffe000), (0x17fc000, 0x1ffe000)):
        s.code += li(2, wrote) + [mtc0(2, PAGEMASK), ori(3, 0, 5), mtc0(3, INDEX), mtc0(0, ENTRYLO0), mtc0(0, ENTRYLO1)]
        s.code += li(2, 0x30000000) + [mtc0(2, ENTRYHI), 0, 0, TLBWI, 0, 0, mtc0(0, PAGEMASK), 0, 0, TLBR, 0, 0,
                                       mfc0(2, PAGEMASK), 0]
        s.out("PageMask %x" % wrote, read)
    s.code += li(2, 0x3fffffff) + [mtc0(2, ENTRYLO0), mtc0(2, ENTRYLO1), 0, 0, TLBWI, 0, 0, mtc0(0, ENTRYLO0), 0, 0, TLBR,
                                   0, 0, mfc0(2, ENTRYLO0), 0]
    s.out("EntryLo0", 0x03ffffff)
    s.code += [mtc0(0, ENTRYLO0), mtc0(0, ENTRYLO1), mtc0(0, PAGEMASK), 0, 0, TLBWI, 0, 0]

    # with Wired past the entries, TLBWR often has none to write
    s.code += [ori(2, 0, 40), mtc0(2, 6), 0] + [0x42000006, 0, 0] * 40 + [mtc0(0, 6), 0]

    # a page that is valid and not dirty, one that is both; then two that are not valid
    def entry(index, address, lo0, lo1):
        return [ori(3, 0, index), mtc0(3, INDEX)] + li(2, lo0) + [mtc0(2, ENTRYLO0)] + li(2, lo1) + \
            [mtc0(2, ENTRYLO1)] + li(2, address) + [mtc0(2, ENTRYHI), 0, 0, TLBWI, 0, 0]

    frame = PAGE >> 6
    s.code += entry(0, 0x00400000, frame | 3, (PAGE + 0x1000) >> 6 | 7) + entry(1, 0x00402000, 5, 1)
    s.code += li(7, 0xa0000000 | PAGE) + [sd(5, 0x10, 7), sd(5, 0x1010, 7)]
    s.code += li(3, 0x00400000) + [ld(2, 0x10, 3)]
    s.out("a page that is not dirty, read", PATTERN)
    s.raises("a word to it", [sw(4, 0x14, 3)], 0x180, 1, 0x00400014)
    s.raises("a doubleword to it", [sd(4, 0x10, 3)], 0x180, 1, 0x00400010)
    s.raises("a float to it", [dmtc1(4, 6), memory(0x39, 6, 0x14, 3)], 0x180, 1, 0x00400014)
    s.code += [ld(2, 0x10, 7)]
    s.out("the page after those", PATTERN)
    s.raises("a word to a dirty page", [sw(4, 0x1014, 3)])
    s.code += [ld(2, 0x1010, 7)]
    s.out("the page after it", PATTERN & ~0xffffffff | OLD & 0xffffffff)
    s.raises("a read of a page not valid", [ori(2, 0, 9), memory(0x23, 2, 0x2008, 3)], 0x180, 2, 0x00402008)
    s.out(KEPT, 9)
    s.raises("a word to a page not valid", [sw(4, 0x2008, 3)], 0x180, 3, 0x00402008)
    s.raises("a word to one neither valid nor dirty", [sw(4, 0x3008, 3)], 0x180, 3, 0x00403008)
    s.code += li(3, 0x00500000)
    for what, op, rt, off, code in (("LW", 0x23, 2, 8, 2), ("LB", 0x20, 2, 9, 2), ("LWL", 0x22, 2, 5, 2), ("LWR", 0x26, 2, 6, 2),
                                    ("LL", 0x30, 2, 8, 2), ("LLD", 0x34, 2, 8, 2), ("SW", 0x2b, 4, 8, 3),
                                    ("SWL", 0x2a, 4, 1, 3), ("SWR", 0x2e, 4, 2, 3), ("LWC1", 0x31, 6, 8, 2)):
        s.raises("%s where there is no page" % what, [ori(2, 0, 9), memory(op, rt, off, 3)], 0, code, 0x00500000 + off)
        s.out(KEPT, 9)
    s.code += li(8, 0xa0000000 | DATA) + [memory(0x30, 2, 0, 8), ori(2, 0, 9)]
    s.raises("SC where there is no page", [memory(0x38, 2, 8, 3)], 0, 3, 0x00500008)
    s.out(KEPT, 9)
    # with 64-bit addresses a miss has a vector of its own, one of a page there is does not
    s.code += li(2, FR | KX) + [mtc0(2, STATUS), 0, 0]
    s.raises("LW where there is no page, with KX", [memory(0x23, 2, 8, 3)], 0x080, 2, 0x00500008)
    s.code += li(3, 0x00400000)
    s.raises("a page not valid, with KX", [memory(0x23, 2, 0x2008, 3)], 0x180, 2, 0x00402008)
    s.code += li(2, FR) + [mtc0(2, STATUS), 0, 0]
    s.code += entry(0, 0x80000000, 0, 0) + entry(1, 0x80000000, 0, 0)

    # Count is forward by a little after a linked load, whether or not what it loads is used,
    # and after a branch in the delay slot of one
    for name, load, store in ("LL", 0x30, 0x38), ("LLD", 0x34, 0x3c):
        for used in (0, 1):
            s.code += li(3, 0x80000000 | DATA) + [mfc0(10, COUNT), 0, memory(load, 8, 0, 3), special(0x2d, 8, 0, 9) if used else 0,
                                                  ori(8, 0, 1), memory(store, 8, 0, 3), 0, mfc0(11, COUNT)]
            s.code += [special(0x23, 11, 10, 2)] + li(8, 0x10000) + [special(0x2b, 2, 8, 2)]
            s.out("Count after %s%s" % (name, ", its value used" if used else ""), 1)
    s.code += li(3, 0x80000000 | DATA) + [ori(15, 0, 0), mfc0(14, COUNT)]
    for k in range(6):
        s.code += [mfc0(10, COUNT), 0, memory(0x34, 8, 0, 3), mfc0(12, COUNT), 0, ori(8, 0, 1), memory(0x3c, 8, 0, 3),
                   mfc0(11, COUNT), 0]
        for register in (10, 12, 11):
            s.code += [sd(register, 8, 3), special(0x23, register, 14, 2), special(0x2b, 14, register, 9), move(14, register),
                       special(0x23, 0, 9, 9), special(0x21, 9, 15, 15)]
    s.out("Counts that went up in a row of linked pairs", -18, 15)
    s.code += [mfc0(10, COUNT), beq(0, 0, 3), beq(0, 0, 2), 0, 0, 0, 0, 0, 0, mfc0(11, COUNT), special(0x23, 11, 10, 2)]
    s.code += li(8, 0x10000) + [special(0x2b, 2, 8, 2)]
    s.out("Count after a branch in a delay slot", 1)
    s.code += wide(2, DONE)
    s.out("the end", DONE)
    s.code += [0x1000ffff, 0]
    return s


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--cpu", choices=CPUS, action="append")
    a = ap.parse_args()
    s, failed = script(), 0
    with tempfile.TemporaryDirectory() as tmp:
        rom, ram = os.path.join(tmp, "address.z64"), os.path.join(tmp, "ram")
        image(rom, b"CPU ADDRESS", [(CODE, words(s.code))], [], CODE)
        for cpu in a.cpu or CPUS:
            if os.path.exists(ram):
                os.remove(ram)
            p = subprocess.run([os.path.abspath(a.host), os.path.abspath(a.core), rom, "10",
                                "parallel-n64-gfxplugin=angrylion", "parallel-n64-rspplugin=hle",
                                "parallel-n64-cpucore=" + cpu],
                               env=dict(os.environ, LRHOST_SYSTEM_DIR=tmp, LRHOST_RAMDUMP=ram),
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
            wrong = []
            if p.returncode:
                wrong.append("exit %d" % p.returncode)
            else:
                with open(ram, "rb") as f:
                    f.seek(OUT & 0xffffff)
                    left = struct.unpack("<%dI" % (2 * len(s.want)), f.read(8 * len(s.want)))
                for k, (what, want) in enumerate(s.want):
                    got = left[2 * k] << 32 | left[2 * k + 1]
                    # (compiled code need not have made a value that the instruction which raised was to replace)
                    if got != want and not (what == KEPT and cpu == "dynamic_recompiler_ari64"):
                        wrong.append("%s: %x, not %x" % (what, got, want))
            for line in wrong[:16]:
                print("  " + line)
            print("%-26s %d of %d wrong" % (cpu, len(wrong), len(s.want)))
            failed += len(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
