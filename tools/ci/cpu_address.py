#!/usr/bin/env python3
"""Addresses of more than 32 bits, and the TLB, on every CPU core.

Every load and store there is goes to memory through a 64-bit physical address
(0x9000... and 0x9800...), from a base register that is and is not the one
loaded. Then come TLB misses, pages that are not valid or not dirty, what TLBR
reads back, and Count after branches in delay slots, and COP0's 64-bit registers,
loads and stores of an address that is not a multiple of their size, loads to
r0, and exceptions of a delay slot in the page after its branch's. The
interpreters also find pages at any 64-bit address and raise what those without
a segment do; compiled code goes by the lower half. Registers, memory and
exceptions are compared with what a console leaves (n64-systemtest has the same
rules).

  cpu_address.py --core parallel_n64_libretro.so --host ./lrhost
"""
import argparse, os, struct, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cpu_run_length import CPUS, COUNT, EPC, STATUS, addiu, beq, jr, li, mfc0, mtc0, only_ari64, ori, sw  # noqa: E402
from cpu_fpu import CAUSE, ERET, FR, image, words  # noqa: E402
from gliden64_hle_dl import mips  # noqa: E402

CODE, OUT, DATA, PAGE = 0x80010000, 0x80200000, 0x00210000, 0x00220000
DONE = 0x600d600d600d600d
KEPT = "the register of a load or store that raised"
INDEX, ENTRYLO0, ENTRYLO1, CONTEXT, PAGEMASK, BADVADDR, ENTRYHI, XCONTEXT, ERROREPC = 0, 2, 3, 4, 5, 8, 10, 20, 30
OLD, NEW = 0x1122334455667788, 0x99aabbccddeeff00
PATTERN = 0xbaddecaf01234567
KX = 0x80
VECTOR, SEEN, BAD, TO, IN, DELAYED, BACK, KEEP, HOME = 22, 23, 24, 20, 21, 19, 18, 17, 30      # registers
SPAN = 0x00230000   # where pages of code are

special = lambda fn, rs=0, rt=0, rd=0, sa=0: (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | fn
move = lambda rd, rs: special(0x25, rs, 0, rd)
memory = lambda op, rt, off, base: mips(op, base, rt, off)
sd = lambda rt, off, base: mips(0x3f, base, rt, off)
ld = lambda rt, off, base: mips(0x37, base, rt, off)
mfc1 = lambda rt, fs: 0x44000000 | rt << 16 | fs << 11
dmfc1 = lambda rt, fs: 0x44200000 | rt << 16 | fs << 11
dmtc1 = lambda rt, fs: 0x44a00000 | rt << 16 | fs << 11
dmfc0 = lambda rt, rd: 0x40200000 | rt << 16 | rd << 11
dmtc0 = lambda rt, rd: 0x40a00000 | rt << 16 | rd << 11
TLBR, TLBWI, TLBP = 0x42000001, 0x42000002, 0x42000008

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
    """at each vector: which one it is to VECTOR, Cause and BadVAddr to registers, and on after the instruction;
    DELAYED counts those of a delay slot.
    On is BACK bytes after EPC, and register 3 has the bits of KEEP left"""
    code = []
    for at in (0x000, 0x080, 0x180):
        body = [ori(VECTOR, 0, at), mfc0(SEEN, CAUSE), mfc0(BAD, BADVADDR), mfc0(26, EPC), special(2, 0, SEEN, 27, 31),
                special(0x21, 27, DELAYED, DELAYED), mips(0xc, SEEN, SEEN, 0x7c), special(0x21, 26, BACK, 26), special(0x24, 3, KEEP, 3), mtc0(26, EPC), 0, 0, ERET, 0]
        for k, word in enumerate(body):
            code += li(8, word) + li(9, 0xa0000000 + at + 4 * k) + [sw(8, 0, 9)]
    return code + [ori(BACK, 0, 4), addiu(KEEP, 0, -1)]


def misaligned(s, pages):
    """an address error, of the instruction itself, that leaves registers and memory alone"""
    ops = [("LH", 0x21, 2), ("LHU", 0x25, 2), ("LW", 0x23, 4), ("LWU", 0x27, 4), ("LD", 0x37, 8), ("LL", 0x30, 4), ("LLD", 0x34, 8),
           ("LWC1", 0x31, 4), ("LDC1", 0x35, 8), ("SH", 0x29, 2), ("SW", 0x2b, 4), ("SD", 0x3f, 8), ("SWC1", 0x39, 4), ("SDC1", 0x3d, 8)]
    s.code += li(7, 0xa0000000 | DATA) + [sd(5, 0, 7), sd(5, 8, 7)]
    # RDRAM both ways, a register, a page there is none of; the last word of RDRAM and the first past it
    for at in 0x80000000 | DATA, 0xa0000000 | DATA, 0xa4300000, 0x00500000, 0x807ffff8, 0x80800000:
        # a base a recompiler knows, and one it has just loaded
        for how in "a constant", "a loaded":
            base = li(3, at) if how == "a constant" else li(3, at) + [sw(3, 0x20, 7), memory(0x23, 3, 0x20, 7)]
            for name, op, size in ops:
                store = name[0] == "S"
                for off in [o for o in (1, 2, 4, 7) if o % size]:
                    what = "%s from %s %x + %d" % (name, how, at, off)
                    bad = (at + off) - ((at & 0x80000000) << 1)
                    s.code += base + [dmtc1(4, 6), ori(2, 0, 9)]
                    s.raises(what, [memory(op, 6, off, 3)] if store or op & 0xf9 == 0x31 else [memory(op, 2, off, 3)], 0x180, 5 if store else 4, bad)
                    s.out(KEPT, 9)
                    if op in (0x31, 0x35):
                        s.code += [dmfc1(2, 6)]
                        s.out(what + ": the register", OLD)
                off = size - 1
                what = "%s from %s %x + %d in a delay slot" % (name, how, at, off)
                s.code += base + [ori(DELAYED, 0, 0)]
                s.raises(what, [beq(0, 0, 1), memory(op, 6 if store or op & 0xf9 == 0x31 else 2, off, 3)], 0x180, 5 if store else 4,
                         (at + off) - ((at & 0x80000000) << 1))
                s.out(what + ": how many of one", 1, DELAYED)
            if at & 0xffffff == DATA:
                # to the base itself, and what the stores left
                s.code += base
                s.raises("LW from %s %x to its base" % (how, at), [memory(0x23, 3, 1, 3)], 0x180, 4, at + 1 - (1 << 32))
                for k in 0, 8:
                    s.code += [ld(2, k, 7)]
                    s.out("memory after those", PATTERN)
    if not pages:
        return
    # a page there is, with nothing of RDRAM's segment about its address
    s.code += [mtc0(0, INDEX), mtc0(0, PAGEMASK)] + li(2, PAGE >> 6 | 7) + [mtc0(2, ENTRYLO0), mtc0(2, ENTRYLO1)] + \
        li(3, 0x00500000) + [mtc0(3, ENTRYHI), 0, 0, TLBWI, 0, 0]
    for name, op, size in ops:
        s.raises("%s from a page" % name, [memory(op, 6, size - 1, 3)], 0x180, 5 if name[0] == "S" else 4, 0x00500000 + size - 1)
    s.code += li(3, 0x80000000) + [mtc0(3, ENTRYHI), mtc0(0, ENTRYLO0), mtc0(0, ENTRYLO1), 0, 0, TLBWI, 0, 0, mtc0(0, ENTRYHI)]


def spanning(s):
    """a branch that is the last instruction of a page and a delay slot that is the first of the next, which is
    not the next one of memory: what the slot raises is of the branch, which runs again after it"""
    pages, k = [], 0
    branches = [("BEQ", beq(0, 0, 0x10), True), ("BNE that goes on", mips(5, 0, 0, 0x10), False), ("BEQL", mips(0x14, 0, 0, 0x10), True),
                ("JAL", None, True), ("JR", jr(28), True)]
    # (name, instruction, register 3, vector, code; a code of 0 is for what raises nothing)
    slots = [("ADDIU", addiu(2, 0, 9), 0, 1, 0), ("LW", memory(0x23, 2, 0, 3), 0x80000001 | DATA, 0x180, 4),
             ("SW", memory(0x2b, 4, 0, 3), 0x80000001 | DATA, 0x180, 5), ("LL", memory(0x30, 2, 0, 3), 0x80000001 | DATA, 0x180, 4),
             ("LWL where there is no page", memory(0x22, 2, 0, 3), 0x00f00000, 0, 2), ("SWL where there is no page", memory(0x2a, 4, 0, 3), 0x00f00000, 0, 3),
             ("SYSCALL", 0x0000000c, 0, 0x180, 8), ("BREAK", 0x0000000d, 0, 0x180, 9), ("TEQ", special(0x34), 0, 0x180, 13),
             ("LWC1 without CU1", memory(0x31, 6, 0, 7), 0, 0x180, 11), ("ADD.S without CU1", 0x46000000, 0, 0x180, 11), ("MFC1 without CU1", mfc1(2, 6), 0, 0x180, 11)]
    for branch, word, taken in branches:
        for slot, instruction, base, vector, code in slots:
            for again in (False, True) if base & 1 and code else (False,):
                va = 0x00600000 + k * 0x2000
                first, second = SPAN + (k * 2 + 1) * 0x1000, SPAN + k * 2 * 0x1000    # (the second below the first)
                to = va + 0x1040
                jump = word if word is not None else 0x0c000000 | to >> 2 & 0x3ffffff
                pages += [words([instruction, ori(25, 25, 1), special(8, HOME), 0]).ljust(0x40, b"\0") +
                          words([ori(25, 25, 2), special(8, HOME), 0]), words([0, jump]).rjust(0x1000, b"\0")]
                what = "%s and %s across pages%s" % (branch, slot, ", again" if again else "")
                s.code += [mtc0(0, INDEX), mtc0(0, PAGEMASK)] + li(2, first >> 6 | 7) + [mtc0(2, ENTRYLO0)] + li(2, second >> 6 | 7) + \
                    [mtc0(2, ENTRYLO1)] + li(3, va) + [mtc0(3, ENTRYHI), 0, 0, TLBWI, 0, 0]
                s.code += li(2, FR & ~0x20000000 if "CU1" in slot else FR) + [mtc0(2, STATUS), 0, 0]
                s.code += [ori(BACK, 0, 0 if again else 4), addiu(KEEP, 0, -4 if again else -1), ori(DELAYED, 0, 0), ori(25, 0, 0)]
                s.code += [ori(VECTOR, 0, 1), ori(SEEN, 0, 0)] + li(28, to) + li(3, base) + li(2, va + 0xff8) + [special(9, 2, 0, HOME), 0]
                s.out(what + ": vector", vector, VECTOR)
                s.out(what + ": cause", code << 2, SEEN)
                s.out(what + ": how many of a slot", 1 if code else 0, DELAYED)
                # past a branch that ran again, or on after the slot
                s.out(what + ": where it went", (2 if taken else 1) if again or not code else 1, 25)
                k += 1
    # every branch, by each register there is a case for: r0, one that is negative by its upper half alone, and one
    # that is positive by it; what it links, and where it goes
    minus, plus = 0xffffffff00000001, 0x0000000180000000
    regimm = lambda kind: lambda rs: mips(1, rs, kind, 0x10)
    ways = [("BEQ", lambda rs: mips(4, rs, 0, 0x10), lambda v: v == 0), ("BNE", lambda rs: mips(5, rs, 0, 0x10), lambda v: v != 0),
            ("BEQ of r0 and", lambda rs: mips(4, 0, rs, 0x10), lambda v: v == 0), ("BNEL of itself", lambda rs: mips(0x15, rs, rs, 0x10), lambda v: False),
            ("BLEZ", lambda rs: mips(6, rs, 0, 0x10), lambda v: v <= 0), ("BGTZ", lambda rs: mips(7, rs, 0, 0x10), lambda v: v > 0),
            ("BEQL", lambda rs: mips(0x14, rs, 0, 0x10), lambda v: v == 0), ("BNEL", lambda rs: mips(0x15, rs, 0, 0x10), lambda v: v != 0),
            ("BLEZL", lambda rs: mips(0x16, rs, 0, 0x10), lambda v: v <= 0), ("BGTZL", lambda rs: mips(0x17, rs, 0, 0x10), lambda v: v > 0),
            ("BLTZ", regimm(0), lambda v: v < 0), ("BGEZ", regimm(1), lambda v: v >= 0), ("BLTZL", regimm(2), lambda v: v < 0),
            ("BGEZL", regimm(3), lambda v: v >= 0), ("BLTZAL", regimm(0x10), lambda v: v < 0), ("BGEZAL", regimm(0x11), lambda v: v >= 0),
            ("BLTZALL", regimm(0x12), lambda v: v < 0), ("BGEZALL", regimm(0x13), lambda v: v >= 0),
            ("JAL", None, lambda v: True), ("JALR to r9", lambda rs: special(9, 28, 0, 9), lambda v: True)]
    for name, make, takes in ways:
        for rs, value in (0, 0), (8, 0), (8, 5), (8, minus), (8, plus), (8, (1 << 64) - 5):
            if name[0] == "J" and value != 5:
                continue
            va, taken = 0x00600000 + k * 0x2000, takes(value - (value >> 63 << 64))
            to, likely = va + 0x1040, name.split()[0] in ("BNEL", "BEQL", "BLEZL", "BGTZL", "BLTZL", "BGEZL", "BLTZALL", "BGEZALL")
            jump = make(rs) if make else 0x0c000000 | to >> 2 & 0x3ffffff
            pages += [words([ori(25, 25, 4), ori(25, 25, 1), special(8, HOME), 0]).ljust(0x40, b"\0") + words([ori(25, 25, 2), special(8, HOME), 0]),
                      # (the register is one it has just made, and has been written to memory before)
                      words([special(0x2d, 8, 0, 8), jump]).rjust(0x1000, b"\0")]
            first, second = SPAN + (k * 2 + 1) * 0x1000, SPAN + k * 2 * 0x1000
            s.code += [mtc0(0, INDEX), mtc0(0, PAGEMASK)] + li(2, first >> 6 | 7) + [mtc0(2, ENTRYLO0)] + li(2, second >> 6 | 7) + \
                [mtc0(2, ENTRYLO1)] + li(3, va) + [mtc0(3, ENTRYHI), 0, 0, TLBWI, 0, 0, ori(25, 0, 0)] + li(28, to) + wide(8, value)
            s.code += [move(9, 4), move(31, 4)] + li(2, va + 0xff8) + [special(9, 2, 0, HOME), 0]
            what = "%s r%d, %x at the end of a page" % (name, rs, value)
            s.out(what + ": where it went", (4 if taken or not likely else 0) | (2 if taken else 1), 25)
            s.out(what + ": r31", va + 0x1004 if name.split()[0][-2:] == "AL" or name.endswith("ALL") else OLD, 31)
            s.out(what + ": r9", va + 0x1004 if name.startswith("JALR") else OLD, 9)
            k += 1
    # there is no page for the slot: on from the call then, as nothing else could be run
    for name, jump in ("BEQ", beq(0, 0, 0x10)), ("BNE", mips(5, 0, 0, 0x10)), ("BGEZAL", mips(1, 0, 0x11, 0x10)), ("JR", jr(28)):
        va, first = 0x00600000 + k * 0x2000, SPAN + (k * 2 + 1) * 0x1000
        pages += [b"", words([special(0x23, HOME, 28, BACK), jump]).rjust(0x1000, b"\0")]
        s.code += [mtc0(0, INDEX), mtc0(0, PAGEMASK)] + li(2, first >> 6 | 7) + [mtc0(2, ENTRYLO0), mtc0(0, ENTRYLO1)] + li(3, va) + \
            [mtc0(3, ENTRYHI)] + li(3, 0x80000000) + [0, 0, TLBWI, 0, 0, ori(DELAYED, 0, 0)] + li(28, va + 0xffc) + li(2, va + 0xff8)
        s.raises("%s, and an invalid page for its delay slot" % name, [special(9, 2, 0, HOME), 0], 0x180, 2, va + 0x1000)
        s.out("%s, and an invalid page for its delay slot: how many of one" % name, 1, DELAYED)
        k += 1
    s.pages = b"".join(page.ljust(0x1000, b"\0") for page in pages)
    s.code += li(2, FR) + [mtc0(2, STATUS), 0, 0, ori(BACK, 0, 4), addiu(KEEP, 0, -1)]
    s.code += li(3, 0x80000000) + [mtc0(3, ENTRYHI), mtc0(0, ENTRYLO0), mtc0(0, ENTRYLO1), 0, 0, TLBWI, 0, 0, mtc0(0, ENTRYHI)]


def wide_registers(s, interpreter):
    """COP0's registers of 64 bits, the TLB's region, and addresses that need them"""
    # what a write leaves, of 64 bits and of 32, also after some fields and a register written since
    writes = [(EPC, "EPC", 0xf765432189abcdef, 0xf765432189abcdef), (ERROREPC, "ErrorEPC", 0x123456789abcdef, 0x123456789abcdef),
              (ENTRYHI, "EntryHi", 0x1234567ffffffff, 0x67ffffe0ff), (ENTRYHI, "EntryHi", 0xffffffffffffffff, 0xc00000ffffffe0ff),
              (CONTEXT, "Context", 0xf234567887ffffff, 0xf234567887800000), (XCONTEXT, "XContext", 0xf1234567ffffffff, 0xf123456600000000)]
    s.code += wide(5, PATTERN) + [mtc0(0, CONTEXT), dmtc0(0, XCONTEXT)]
    # (Context and XContext keep the page of the last exception)
    s.raises("LW from address 0", [memory(0x23, 2, 0, 0)], 0x180, 2, 0)
    for register, name, wrote, read in writes:
        s.code += wide(2, wrote) + [dmtc0(2, register), 0, 0, dmfc0(2, register), 0]
        s.out("%s written as %x" % (name, wrote), read)
        s.code += [mfc0(2, register), 0]
        s.out("%s, its lower half" % name, (read & 0xffffffff) - ((read & 0x80000000) << 1))
        keep = {ENTRYHI: 0xc00000ffffffe0ff, CONTEXT: ~0x7fffff, XCONTEXT: ~0x1ffffffff}.get(register, -1)
        for half in 0x7b000000, 0x8b000000:
            s.code += li(2, half) + [mtc0(2, register), 0, 0, dmfc0(2, register), 0]
            s.out("%s after %x to its lower half" % (name, half), (half - ((half & 0x80000000) << 1)) & keep)
    held = [w for w in writes if w[2] != 0x1234567ffffffff]
    for register, name, wrote, read in held:
        s.code += wide(2, wrote) + [dmtc0(2, register)]
    s.code += li(9, 2000000) + [addiu(9, 9, -1), 0x1520fffe, 0]
    for register, name, wrote, read in held:
        s.code += [dmfc0(2, register), 0]
        s.out("%s some fields later" % name, read)
    s.code += [dmtc0(0, CONTEXT), dmtc0(0, XCONTEXT)]

    # an error's address has a sign, and its page and region go to XContext
    s.code += li(3, 0xc0a00000) + [mtc0(0, ENTRYHI)]
    s.raises("LW from 0xc0a00004", [memory(0x23, 2, 4, 3)], 0, 2, 0xffffffffc0a00004)
    for register, name, value in ((XCONTEXT, "XContext", 3 << 31 | (0xffffffffc0a00004 >> 13 & 0x7ffffff) << 4),
                                  (BADVADDR, "BadVAddr", 0xffffffffc0a00004), (ENTRYHI, "EntryHi", 0xc00000ffc0a00000)):
        s.code += [dmfc0(2, register), 0]
        s.out("its " + name, value)

    # TLBP and TLBR go by all of EntryHi
    def entry(index, address, lo0=0, lo1=0, mask=0):
        return [ori(3, 0, index), mtc0(3, INDEX)] + li(2, mask) + [mtc0(2, PAGEMASK)] + li(2, lo0) + [mtc0(2, ENTRYLO0)] + \
            li(2, lo1) + [mtc0(2, ENTRYLO1)] + wide(2, address) + [dmtc0(2, ENTRYHI), 0, 0, TLBWI, 0, 0]
    at = 0x400000001bd46000
    s.code += entry(4, at | 1, mask=0x6000)
    s.code += [mtc0(0, ENTRYHI), 0, 0, TLBR, 0, 0, dmfc0(2, ENTRYHI), 0]
    s.out("EntryHi of an entry of 16K pages", at & ~0x6000 | 1)
    for name, probe, found in (("the entry", at | 1, 4), ("the other half of its mask", at ^ 0x4000 | 1, 4),
                               ("another region", at ^ 1 << 62 | 1, 0xffffffff80000000), ("bits above the 32nd", at | 1 << 35 | 1, 0xffffffff80000000),
                               ("another address space", at | 2, 0xffffffff80000000)):
        s.code += wide(2, probe) + [dmtc0(2, ENTRYHI), 0, 0, TLBP, 0, 0, mfc0(2, INDEX), 0]
        s.out("TLBP for " + name, found)
    s.code += entry(4, 0x80000000)
    misaligned(s, True)
    spanning(s)
    if not interpreter:
        return

    s.code += li(3, 0x80000000 | DATA)
    s.raises("LW from an odd address", [memory(0x23, 2, 1, 3)], 0x180, 4, 0xffffffff80000001 | DATA)
    s.code += [dmfc0(2, XCONTEXT), 0]
    s.out("its XContext", (3 << 31 | ((0xffffffff80000001 | DATA) >> 13 & 0x7ffffff) << 4))
    s.code += wide(3, 0x80000000 | DATA)
    s.raises("LW from an address with no sign", [memory(0x23, 2, 0, 3)], 0x180, 4, 0xffffffff80000000 | DATA)
    s.code += [dmfc0(2, BADVADDR), 0]
    s.out("its BadVAddr", 0x80000000 | DATA)
    s.raises("SW to an address with no sign", [sw(2, 0, 3)], 0x180, 5, 0xffffffff80000000 | DATA)
    s.code += li(2, FR | KX) + [mtc0(2, STATUS), 0, 0]
    frame = PAGE >> 6
    s.code += li(7, 0xa0000000 | PAGE) + [sd(5, 0x10, 7), sd(5, 0x1010, 7)]
    for page in 0x80a00000, 0xfff0000000, 0x40000012c0000000, 0xc00000abc0ea0000:
        s.code += entry(4, page, frame | 7, (PAGE + 0x1000) >> 6 | 3)
        s.code += wide(3, page) + [ld(2, 0x10, 3)]
        s.out("LD from %x" % page, PATTERN)
        s.code += wide(2, NEW) + [sd(2, 0x18, 3), ld(2, 0x18, 7)]
        s.out("what SD left at %x" % page, NEW)
        s.raises("SD to the page after %x, not dirty" % page, [sd(4, 0x1010, 3)], 0x180, 1, (page + 0x1010 & 0xffffffff) - ((page & 0x80000000) << 1))
        s.code += wide(3, page ^ 1 << 38) + [dmtc0(0, ENTRYHI)]
        s.raises("LW from %x, no page" % (page ^ 1 << 38), [memory(0x23, 2, 8, 3)], 0x080, 2, (page + 8 & 0xffffffff) - ((page & 0x80000000) << 1))
        s.code += [dmfc0(2, ENTRYHI), 0]
        s.out("its EntryHi", (page ^ 1 << 38) & 0xc00000ffffffe000)
        s.code += [dmfc0(2, XCONTEXT), 0]
        s.out("its XContext", (page >> 62) << 31 | ((page ^ 1 << 38) >> 13 & 0x7ffffff) << 4)
    for address in 0x10000000000, 0x4000010000000000, 0x9000000100000000, 0xc00000ff80000000, 0xfffffffe80000000:
        s.code += wide(3, address)
        s.raises("LW from %x, no segment" % address, [memory(0x23, 2, 0, 3)], 0x180, 4, (address & 0xffffffff) - ((address & 0x80000000) << 1))
        s.code += [dmfc0(2, BADVADDR), 0]
        s.out("its BadVAddr", address)
    s.code += li(2, FR) + [mtc0(2, STATUS), 0, 0] + entry(4, 0x80000000)


def script(interpreter):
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

    # a linked pair, each in a delay slot
    for name, load, store, value, left in (("LL and SC", 0x30, 0x38, 0xffffffffbaddecaf, 0xddeeff0001234567), ("LLD and SCD", 0x34, 0x3c, PATTERN, NEW)):
        s.code += li(3, 0x80000000 | DATA) + [sd(5, 0, 7), move(8, 6), move(2, 0), beq(0, 0, 1), memory(load, 2, 0, 3),
                                              beq(0, 0, 1), memory(store, 8, 0, 3), ld(9, 0, 7)]
        s.out(name + " in delay slots: loaded", value)
        s.out("whether it stored", 1, 8)
        s.out("what it left", left, 9)
    s.code += [sd(5, 0, 7)]

    # to r0: stored as what it is, never written, and read for what reading does (the RSP's semaphore)
    for name, load, store, left in (("SC", 0x30, 0x38, 0x01234567), ("SCD", 0x34, 0x3c, 0)):
        s.code += li(3, 0x80000000 | DATA) + [sd(5, 0, 7), memory(load, 2, 0, 3), memory(store, 0, 0, 3), move(8, 0), ld(9, 0, 7)]
        s.out(name + " of r0: what it left", left, 9)
        s.out("r0 after it", 0, 8)
    s.code += [sd(5, 0, 7)]
    for name, op, off, left in LOADS:
        s.code += li(3, 0x80000000 | DATA) + [memory(op, 0, off, 3), move(8, 0)]
        s.out("r0 after %s to it" % name, 0, 8)
        s.code += li(3, 0x00500000)
        s.raises("%s to r0 where there is no page" % name, [memory(op, 0, off, 3)], 0, 2, 0x00500000 + off)
        if name in ("LH", "LHU", "LW", "LWU", "LD", "LL", "LLD"):
            s.code += li(3, 0x80000000 | DATA)
            s.raises("%s to r0 from an odd address" % name, [memory(op, 0, 1, 3)], 0x180, 4, 0xffffffff80000001 | DATA)
    s.code += li(3, 0xa4040000) + [sw(0, 0x1c, 3), memory(0x23, 0, 0x1c, 3), memory(0x23, 2, 0x1c, 3), sw(0, 0x1c, 3)]
    s.out("SP_SEMAPHORE after a load of it to r0", 1)

    # (before the TLB has an entry, and again when it has: Ari64 compiles RDRAM's test in two ways)
    misaligned(s, False)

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
                                    ("SWL", 0x2a, 4, 1, 3), ("SWR", 0x2e, 4, 2, 3), ("LDL", 0x1a, 2, 5, 2), ("LDR", 0x1b, 2, 6, 2),
                                    ("SDL", 0x2c, 4, 1, 3), ("SDR", 0x2d, 4, 2, 3), ("LWC1", 0x31, 6, 8, 2)):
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
    wide_registers(s, interpreter)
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
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        rom, ram = os.path.join(tmp, "address.z64"), os.path.join(tmp, "ram")
        for cpu, env in [(cpu, {}) for cpu in a.cpu or CPUS] + ([] if a.cpu else [(CPUS[1], {"LRHOST_RUNAHEAD": "1"})]):
            s = script(cpu in CPUS[:2])
            image(rom, b"CPU ADDRESS", [(CODE, words(s.code)), (0x80000000 | SPAN, s.pages)], [], CODE)
            if os.path.exists(ram):
                os.remove(ram)
            try:
                p = subprocess.run([os.path.abspath(a.host), os.path.abspath(a.core), rom, "30",
                                    "parallel-n64-gfxplugin=angrylion", "parallel-n64-rspplugin=hle",
                                    "parallel-n64-cpucore=" + cpu],
                                   env=dict(os.environ, LRHOST_SYSTEM_DIR=tmp, LRHOST_RAMDUMP=ram, **env),
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
            except subprocess.TimeoutExpired:
                print("%-26s does not come to an end" % cpu)
                failed += 1
                continue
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
                    if got != want and not (what == KEPT and ("ari64" in cpu or cpu == "dynamic_recompiler" and only_ari64(a.core))):
                        wrong.append("%s: %x, not %x" % (what, got, want))
            for line in wrong[:16]:
                print("  " + line)
            print("%-26s %d of %d wrong%s" % (cpu, len(wrong), len(s.want), ", with run-ahead" if env else ""))
            failed += len(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
