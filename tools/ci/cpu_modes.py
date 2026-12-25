#!/usr/bin/env python3
"""Address spaces, supervisor and user mode, reverse endian, and jumps in the
delay slot of a jump, on every CPU core.

Programs of a few instructions run in each mode, from a page of the TLB, and
end with a SYSCALL or with the exception that is looked for: that of a segment
or an instruction the mode does not have. Others load and store with Status.RE
set, are left and gone back to by interrupts for some frames, or jump from a
delay slot. Before that, two address spaces have different memory at the same
address, which is loaded, stored and run from one and the other in turn. The
recompilers have neither the modes nor those jumps, and only do the TLB here.
Registers, memory and exceptions are compared
with what a console leaves (n64-systemtest has the same rules).

  cpu_modes.py --core parallel_n64_libretro.so --host ./lrhost
"""
import argparse, os, struct, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cpu_run_length import CPUS, EPC, STATUS, addiu, beq, jr, li, mfc0, mtc0, ori, sw  # noqa: E402
from cpu_fpu import CAUSE, ERET, image, words  # noqa: E402
from cpu_address import (BADVADDR, CODE, DONE, ENTRYHI, ENTRYLO0, ENTRYLO1, INDEX, OUT, PAGEMASK, TLBWI,  # noqa: E402
                         Script, dmfc0, dmtc1, ld, memory, move, sd, special, wide)
from gliden64_hle_dl import mips  # noqa: E402

PROGRAMS, DATA, SPACES = 0x00240000, 0x00250000, 0x00260000     # in memory
USER, SUPERVISOR = 0x00400000, 0xffffffffc0400000   # and where either is, with DATA 16 KB after PROGRAMS
MEMORY = 0x4000
K, S, U = 0x00, 0x08, 0x10
EXL, RE, FR, CU0, CU1 = 2, 0x02000000, 0x04000000, 0x10000000, 0x20000000
X = {K: 0x80, S: 0x40, U: 0x20}                     # 64-bit addresses and instructions
COUNT, COMPARE = 9, 11
VECTOR, CODE_OF, BAD, HIGH, TO, INTERRUPTS, HOME = 22, 23, 24, 25, 20, 21, 30     # registers
SYSCALL = 0x0000000c
PATTERN = 0x0011223344556677
FILL = 0xaaaaaaaaaaaaaaaa
cache = lambda what, off, base: mips(0x2f, base, what, off)
jal = lambda to: 0x0c000000 | to >> 2 & 0x3ffffff
j = lambda to: 0x08000000 | to >> 2 & 0x3ffffff
jalr = lambda rs, rd: special(9, rs, 0, rd)


def handlers():
    """an exception leaves what it was, and ends the program in kernel mode at HOME; an interrupt is counted"""
    code = []
    for at in 0x000, 0x080, 0x180:
        body = [mfc0(26, CAUSE), mips(0xc, 26, 26, 0x7c), 0, 0,
                move(CODE_OF, 26), ori(VECTOR, 0, at), dmfc0(BAD, BADVADDR), dmfc0(HIGH, ENTRYHI),
                mtc0(HOME, EPC)] + li(26, FR | CU1 | EXL) + [mtc0(26, STATUS), 0, 0, ERET, 0]
        body[2] = beq(26, 0, len(body) - 3)
        body += [mfc0(26, COUNT), mips(0xf, 0, 27, 1), special(0x21, 26, 27, 26), mtc0(26, COMPARE), addiu(INTERRUPTS, INTERRUPTS, 1), ERET, 0]
        assert len(body) <= 32
        for k, word in enumerate(body):
            code += li(8, word) + li(9, 0xa0000000 + at + 4 * k) + [sw(8, 0, 9)]
    return code


class Modes(Script):
    def __init__(self):
        super().__init__()
        self.programs = b""

    def program(self, mode, instructions, status=0):
        """run them in that mode"""
        code = instructions + [SYSCALL, 0]
        code += [0] * (len(code) & 1)
        if status & RE:
            code = [code[k ^ 1] for k in range(len(code))]
        at = len(self.programs)
        self.programs += words(code)
        base = USER if mode != S else SUPERVISOR & 0xffffffff
        self.code += [ori(VECTOR, 0, 1), ori(CODE_OF, 0, 0), ori(2, 0, 0)] + li(26, FR | CU1 | EXL | mode | status) + li(27, base + at)
        self.code += [mtc0(26, STATUS), mtc0(27, EPC), 0]
        self.code += [0x04110002, 0, 0, addiu(HOME, 31, 12), ERET, 0]    # BGEZAL past the next two: where that is, to r31

    def ends(self, name, code, vector=0x180, bad=None, high=None):
        self.out(name + ": cause", code << 2, CODE_OF)
        self.out(name + ": vector", vector, VECTOR)
        if bad is not None:
            self.out(name + ": BadVAddr", bad, BAD)
        if high is not None:
            self.out(name + ": EntryHi", high, HIGH)


def address_spaces(s):
    """what is at an address goes by EntryHi's address space, whatever writes that"""
    at, everywhere = 0x00600000, 0x00700000
    space = lambda asid: [ori(2, 0, asid), mtc0(2, ENTRYHI), 0, 0]
    entry = lambda k, asid, even, odd, address=at: li(2, address | asid) + [ori(3, 0, k), mtc0(3, INDEX), mtc0(0, PAGEMASK), mtc0(2, ENTRYHI)] + \
        li(2, even) + [mtc0(2, ENTRYLO0)] + li(2, odd) + [mtc0(2, ENTRYLO1), 0, TLBWI, 0]
    lo = lambda page, bits: SPACES + 0x1000 * page >> 6 | bits
    call = lambda address: li(3, address) + [jalr(3, 31), ori(2, 0, 0)]
    # each page: a function that has its number, and one that goes on into the next page; its number at 0x800
    s.spaces = b"".join(words([ori(2, 2, 0x10 + n), jr(31), 0, 0]).ljust(0x800, b"\0") + words([0x100 + n, 0]).ljust(0x7f8, b"\0") +
                        words([ori(2, 2, 0x100 << n), 0]) for n in range(6))
    s.code += entry(8, 5, lo(0, 6), lo(1, 6)) + entry(9, 7, lo(2, 6), lo(3, 2)) + entry(10, 5, lo(4, 7), lo(5, 7), everywhere)
    want = {5: (0, 1), 7: (2, 3)}

    def look(what, asid):
        for odd in 0, 1:
            for how in "a constant", "a loaded":
                s.code += li(3, at + 0x1000 * odd) + ([] if how == "a constant" else li(8, 0xa0000000 | DATA) + [sw(3, 0x40, 8), memory(0x23, 3, 0x40, 8)])
                s.code += [memory(0x23, 2, 0x800, 3)]
                s.out("%s: LW from %s address of page %d in space %d" % (what, how, odd, asid), 0x100 + want[asid][odd])
            s.code += call(at + 0x1000 * odd)
            s.out("%s: a call to page %d in space %d" % (what, odd, asid), 0x10 + want[asid][odd])
        s.code += call(at + 0xff8)
        s.out("%s: a call that goes from page to page in space %d" % (what, asid), 0x100 << want[asid][0] | 0x10 + want[asid][1])
        s.code += li(3, everywhere) + [memory(0x23, 6, 0x800, 3)] + call(everywhere + 0x1000) + [special(0x25, 2, 6, 2)]
        s.out("%s: a call to a page of every space, in space %d" % (what, asid), 0x104 | 0x15)

    def misses(what, asid, code=2, vector=0, op=0x23, page=0):
        s.code += li(3, at + 0x1000 * page) + [ori(VECTOR, 0, 1), 0x04110002, 0, 0, addiu(HOME, 31, 12), memory(op, 4, 0x804, 3), move(9, HOME), 0]
        s.ends("%s in space %d" % (what, asid), code, vector, at + 0x1000 * page + 0x804, at | asid)

    for turn in 0, 1, 2:
        for asid in 5, 7:
            s.code += space(asid)
            look("turn %d" % turn, asid)
        s.code += space(9)
        misses("LW", 9)
        misses("SW", 9, 3, 0, 0x2b, 1)
    # a page that one space may write and the other may not, and what a store leaves
    s.code += space(5) + li(3, at + 0x1000) + li(4, 0x12345678) + [sw(4, 0x810, 3)] + space(7)
    misses("SW to a page not dirty", 7, 1, 0x180, 0x2b, 1)
    s.code += [mtc0(0, ENTRYHI)] + li(3, 0xa0000000 | SPACES)
    for page, value in (1, 0x12345678), (3, 0):
        s.code += [memory(0x23, 2, 0x1000 * page + 0x810, 3)]
        s.out("page %d after a store in space 5" % page, value)
    # other code there while the space is another
    s.code += space(7) + li(3, 0x80000000 | SPACES) + li(4, ori(2, 2, 0x77)) + [sw(4, 0, 3), cache(0x19, 0, 3), cache(0x10, 0, 3)] + space(5) + call(at)
    s.out("a call after its code changed in another space", 0x77)
    s.code += li(3, 0x80000000 | SPACES) + li(4, ori(2, 2, 0x10)) + [sw(4, 0, 3), cache(0x19, 0, 3), cache(0x10, 0, 3)] + call(at)
    s.out("a call after its code changed back", 0x10)
    # TLBR leaves the entry's space in EntryHi; DMTC0 writes it too
    for k, asid in (9, 7), (8, 5):
        s.code += [ori(2, 0, k), mtc0(2, INDEX), 0, 0x42000001, 0, 0]
        look("after TLBR", asid)
    s.code += [ori(2, 0, 7), 0x40a00000 | 2 << 16 | ENTRYHI << 11, 0, 0]
    look("after DMTC0", 7)
    # an entry of the other space that goes leaves this one's alone, and the one that comes is not of it
    s.code += entry(8, 6, lo(4, 6), lo(5, 6)) + space(7)
    look("after the other's entry was replaced", 7)
    s.code += space(5)
    misses("LW", 5)
    s.code += entry(8, 5, lo(0, 6), lo(1, 6))
    look("after its entry came back", 5)
    for k in 8, 9, 10:
        s.code += entry(k, 0, 0, 0, 0x80000000)
    s.code += [mtc0(0, ENTRYHI)] + wide(4, PATTERN)


def page_of(address):
    return address & 0xc00000ffffffe000


def segments(s):
    """what each mode has, by a load of a byte: 8 is a SYSCALL after it, 4 an address error, 2 a TLB miss"""
    compat = lambda a: a | 0xffffffff00000000
    cases = [(K, 0, 0x1000, 2), (K, 0, compat(0x80001000), 8), (K, 0, compat(0xa0001000), 8), (K, 0, compat(0xc0001000), 2), (K, 0, compat(0xe0001000), 2),
             (S, 0, 0x1000, 2), (S, 0, compat(0x80001000), 4), (S, 0, compat(0xa0001000), 4), (S, 0, compat(0xc0001000), 2), (S, 0, compat(0xe0001000), 4),
             (U, 0, 0x1000, 2), (U, 0, 0x7ffff000, 2), (U, 0, compat(0x80001000), 4), (U, 0, compat(0xc0001000), 4), (U, 0, compat(0xe0001000), 4),
             (S, 1, 0x1000, 2), (S, 1, 0x10000000000, 4), (S, 1, 0x4000000000001000, 2), (S, 1, 0x4000010000000000, 4),
             (S, 1, compat(0xc0001000), 2), (S, 1, compat(0x80001000), 4), (S, 1, compat(0xe0001000), 4), (S, 1, 0x9000000000001000, 4),
             (U, 1, 0x1000, 2), (U, 1, 0x80001000, 2), (U, 1, 0x10000000000, 4), (U, 1, 0x4000000000001000, 4), (U, 1, compat(0x80001000), 4),
             (U, 1, 0x9000000000001000, 4)]
    for mode, long, address, code in cases:
        for store in 0, 1:
            name = "%s to %x in mode %x%s" % ("SB" if store else "LB", address, mode, " of 64 bits" if long else "")
            if store and code == 8:
                continue
            s.code += wide(3, address)
            s.program(mode, [memory(0x28 if store else 0x20, 2, 0, 3)], X[mode] if long else 0)
            if code == 8:
                s.ends(name, 8)
            else:
                s.ends(name, code + store, 0x180 if code == 4 else 0x080 if long else 0, address, page_of(address))
    # to go to one
    for mode, target in (U, 0x80010000), (S, 0x80010000), (S, 0xe0010000), (U, 0xc0400000):
        s.code += li(3, target)
        s.program(mode, [jr(3), 0])
        s.ends("a jump to %x in mode %x" % (target, mode), 4, 0x180, compat(target))


def instructions(s):
    dwords = [("DADD", special(0x2c, 4, 5, 2)), ("DADDU", special(0x2d, 4, 5, 2)), ("DSUB", special(0x2e, 4, 5, 2)), ("DSUBU", special(0x2f, 4, 5, 2)),
              ("DADDI", mips(0x18, 4, 2, 1)), ("DADDIU", mips(0x19, 4, 2, 1)), ("DSLL", special(0x38, 0, 4, 2, 1)), ("DSRL", special(0x3a, 0, 4, 2, 1)),
              ("DSRA", special(0x3b, 0, 4, 2, 1)), ("DSLL32", special(0x3c, 0, 4, 2, 1)), ("DSRL32", special(0x3e, 0, 4, 2, 1)),
              ("DSRA32", special(0x3f, 0, 4, 2, 1)), ("DSLLV", special(0x14, 4, 5, 2)), ("DSRLV", special(0x16, 4, 5, 2)), ("DSRAV", special(0x17, 4, 5, 2)),
              ("DMULT", special(0x1c, 4, 5)), ("DMULTU", special(0x1d, 4, 5)), ("DDIV", special(0x1e, 4, 5)), ("DDIVU", special(0x1f, 4, 5)),
              ("LD", memory(0x37, 2, 0, 7)), ("LDL", memory(0x1a, 2, 0, 7)), ("LDR", memory(0x1b, 2, 7, 7)), ("LWU", memory(0x27, 2, 0, 7)),
              ("LLD", memory(0x34, 2, 0, 7)), ("SD", sd(4, 0x10, 7)), ("SDL", memory(0x2c, 4, 0x10, 7)), ("SDR", memory(0x2d, 4, 0x17, 7)), ("SCD", memory(0x3c, 2, 0x10, 7))]
    others = [("ADDU", special(0x21, 4, 5, 2)), ("SLL", special(0, 0, 4, 2, 1)), ("SRAV", special(7, 5, 4, 2)), ("MULT", special(0x18, 4, 5)), ("DIVU", special(0x1b, 4, 5)),
              ("SYNC", 0x0000000f), ("ADDIU", addiu(2, 4, 1)), ("LUI", mips(0xf, 0, 2, 1)), ("LW", memory(0x23, 2, 0, 7)), ("LWL", memory(0x22, 2, 0, 7)),
              ("LWR", memory(0x26, 2, 3, 7)), ("LBU", memory(0x24, 2, 0, 7)), ("LHU", memory(0x25, 2, 0, 7)), ("LL", memory(0x30, 2, 0, 7)), ("SC", memory(0x38, 2, 0x10, 7)),
              ("SW", memory(0x2b, 4, 0x10, 7)), ("SWL", memory(0x2a, 4, 0x10, 7)), ("SWR", memory(0x2e, 4, 0x13, 7)), ("LDC1", memory(0x35, 4, 0, 7)), ("SDC1", memory(0x3d, 4, 0x10, 7))]
    system = [("MFC0", mfc0(2, STATUS)), ("DMFC0", dmfc0(2, STATUS)), ("MTC0", mtc0(0, INDEX)), ("TLBP", 0x42000008), ("ERET", ERET), ("CACHE", cache(0, 0, 7))]
    for mode in K, S, U:
        s.code += li(7, 0x80000000 | DATA if mode == K else (USER if mode == U else SUPERVISOR & 0xffffffff) + MEMORY) + [ori(4, 0, 100), ori(5, 0, 3)]
        for name, op in dwords:
            for long in 0, 1:
                s.program(mode, [op], X[mode] * long)
                s.ends("%s in mode %x%s" % (name, mode, " of 64 bits" if long else ""), 8 if long or mode == K else 10)
        for name, op in others:
            s.program(mode, [op])
            s.ends("%s in mode %x" % (name, mode), 8)
        for name, op in system:
            if name != "ERET":
                s.program(mode, [op], CU0)
                s.ends("%s in mode %x with CU0" % (name, mode), 8)
            if mode != K:
                s.program(mode, [op])
                s.ends("%s in mode %x" % (name, mode), 11)
    # in a delay slot, and out of the mode and on, by a write to Status
    s.program(U, [beq(0, 0, 1), mfc0(2, STATUS)])
    s.ends("MFC0 in a delay slot", 11)
    s.code += li(3, FR | CU1 | CU0)
    s.program(U, [ori(2, 0, 1), mtc0(3, STATUS), 0, 0, special(0x2d, 2, 2, 2)], CU0)
    s.ends("DADDU after MTC0 of Status", 8)
    s.out("what it added", 2)


def reverse(data, at, size):
    """@size bytes of the doublewords as reverse endian has them"""
    value = int.from_bytes(data, "big")
    return value >> 8 * at & (1 << 8 * size) - 1


def reverse_endian(s):
    """the lowest address is the lowest byte of a doubleword"""
    data = PATTERN.to_bytes(8, "big")
    signed = lambda v, size: v | (-1 << 8 * size) if v >> 8 * size - 1 else v
    old = 0xffffffffdeadbeef
    s.code += li(7, USER + MEMORY) + li(8, 0xa0000000 | DATA) + wide(4, PATTERN)
    for long in 0, X[U]:
        for name, op, size in (("LB", 0x20, 1), ("LBU", 0x24, 1), ("LH", 0x21, 2), ("LHU", 0x25, 2), ("LW", 0x23, 4), ("LWU", 0x27, 4), ("LD", 0x37, 8)):
            if (size == 8 or name == "LWU") and not long:
                continue
            for off in range(0, 8, size):
                s.code += [sd(4, 0, 8)]
                s.program(U, [memory(op, 2, off, 7)], RE | long)
                want = reverse(data, off, size)
                s.out("%s of %d, reverse endian" % (name, off), want if name[-1] == "U" else signed(want, size))
        for name, op, size in (("SB", 0x28, 1), ("SH", 0x29, 2), ("SW", 0x2b, 4), ("SD", 0x3f, 8), ("SWC1", 0x39, 4)):
            if size == 8 and not long:
                continue
            for off in range(0, 8, size):
                s.code += [sd(5, 0, 8), dmtc1(4, 4)]
                s.program(U, [memory(op, 4, off, 7)], RE | long)
                mask = ((1 << 8 * size) - 1) << 8 * off
                s.code += [ld(2, 0, 8)]
                s.out("%s to %d, reverse endian" % (name, off), FILL & ~mask | (PATTERN << 8 * off) & mask)
        for off in range(8):
            word = PATTERN >> 32 * (off >> 2) & 0xffffffff
            n = off & 3
            left = (word << 8 * (3 - n) | old & (1 << 8 * (3 - n)) - 1) & 0xffffffff
            right = word >> 8 * n | old & 0xffffffff & ~(0xffffffff >> 8 * n)
            for name, op, want in (("LWL", 0x22, signed(left, 4)), ("LWR", 0x26, signed(right, 4) if n == 0 else old & ~0xffffffff | right)):
                s.code += [sd(4, 0, 8)] + li(6, 0xdeadbeef)
                s.program(U, [special(0x21, 6, 0, 2), memory(op, 2, off, 7)], RE | long)
                s.out("%s of %d, reverse endian" % (name, off), want)
            if long:
                every = (1 << 64) - 1
                for name, op, want in (("LDL", 0x1a, PATTERN << 8 * (7 - off) & every | old & (1 << 8 * (7 - off)) - 1),
                                       ("LDR", 0x1b, PATTERN >> 8 * off | old & ~(every >> 8 * off) & every)):
                    s.program(U, [special(0x21, 6, 0, 2), memory(op, 2, off, 7)], RE | long)
                    s.out("%s of %d, reverse endian" % (name, off), want)
        s.code += li(3, 0x00500000)
        for name, op, size, code in (("LB", 0x20, 1, 2), ("LH", 0x21, 2, 2), ("LW", 0x23, 4, 2), ("SB", 0x28, 1, 3), ("SW", 0x2b, 4, 3)):
            s.program(U, [memory(op, 4 if code == 3 else 2, 0, 3)], RE | long)
            s.ends("%s where there is no page, reverse endian" % name, code, 0x080 if long else 0, 0x00500000)
        # branches, and Status.RE in the other modes, which do not go by it
        s.program(U, [ori(2, 0, 0), beq(0, 0, 2), ori(2, 2, 1), ori(2, 2, 2), beq(2, 0, 2), ori(2, 2, 4), ori(2, 2, 8)], RE | long)
        s.out("a branch, reverse endian", 13)
        s.code += [sd(4, 0, 8)] + li(3, 0xa0000000 | DATA)
    s.programs += b"\0" * (-len(s.programs) % 8)


def nested_jumps(s):
    """a jump in the delay slot of one that is taken goes, and links, from where the first one goes"""
    # (name, instruction); where a J goes is by instruction, for now
    first = [("J", j(7 * 4)), ("BEQ", beq(0, 0, 6)), ("JALR", jalr(3, 9))]
    # (name, instruction, where it goes in instructions from where the first one does, 0 if on, or -1 if past the one
    # there; the register it links to)
    second = [("J", j(10 * 4), 3, 0), ("JAL", jal(10 * 4), 3, 31), ("JR", jr(10), 3, 0), ("JALR", jalr(10, 11), 3, 11), ("BEQ", beq(0, 0, 8), 8, 0),
              ("BGEZAL", mips(1, 0, 0x11, 8), 8, 31), ("BEQL", mips(0x14, 0, 0, 8), 8, 0), ("BNE that goes on", mips(5, 0, 0, 8), 0, 0),
              ("BLTZAL that goes on", mips(1, 0, 0x10, 8), 0, 31), ("BNEL that goes on", mips(0x15, 0, 0, 8), -1, 0)]
    ran = [ori(2, 2, 1 << k) for k in range(10)]
    everything = (1 << 10) - 1
    for a, one in first:
        for b, two, to, link in second:
            want = everything if to == 0 else everything & ~1 if to < 0 else 1 | everything & ~((1 << to) - 1)
            for mode in K, U:
                start = USER + len(s.programs)
                place = lambda op: op + (start >> 2) if op >> 26 in (2, 3) else op
                s.code += li(3, start + 4 * 7) + li(10, start + 4 * 10) + [ori(11, 0, 0)]
                s.program(mode, [place(one), place(two), ori(2, 2, 0x4000), ori(2, 2, 0x4000), 0, 0, 0] + ran)
                name = "%s in the delay slot of %s, mode %x" % (b, a, mode)
                s.out(name + ": what ran", want)
                if link:
                    s.out(name + ": link", start + 4 * 8, link)
    # three in a row: the third is in the second's delay slot
    start = USER + len(s.programs)
    s.program(K, [j(start + 4 * 4), beq(0, 0, 3), ori(2, 2, 0x4000), ori(2, 2, 0x4000), mips(1, 0, 0x11, 2), ori(2, 2, 0x4000), ori(2, 2, 0x4000),
                  ori(2, 2, 1), ori(2, 2, 2), ori(2, 2, 4), ori(2, 2, 8)])
    s.out("a BGEZAL in the delay slot of a BEQ in that of a J: what ran", 1 | 4 | 8)
    s.out("a BGEZAL in the delay slot of a BEQ in that of a J: link", start + 4 * 8, 31)


def script(interpreter):
    s = Modes()
    s.code += li(2, FR | CU1) + [mtc0(2, STATUS), 0, 0] + handlers() + li(TO, OUT) + wide(4, PATTERN) + wide(5, FILL)
    # no page anywhere, then 16 KB of programs and 16 KB of data in a user and a supervisor segment
    for k in range(32):
        s.code += li(2, 0x80000000 + k * 0x2000) + [ori(3, 0, k), mtc0(3, INDEX), mtc0(0, PAGEMASK), mtc0(2, ENTRYHI), mtc0(0, ENTRYLO0), mtc0(0, ENTRYLO1), 0, TLBWI, 0]
    for k, at in enumerate((USER, SUPERVISOR & 0xffffffff)):
        s.code += li(2, at) + [ori(3, 0, k), mtc0(3, INDEX), ori(3, 0, 0x6000), mtc0(3, PAGEMASK), mtc0(2, ENTRYHI)]
        s.code += li(2, PROGRAMS >> 6 | 7) + [mtc0(2, ENTRYLO0)] + li(2, DATA >> 6 | 7) + [mtc0(2, ENTRYLO1), 0, TLBWI, 0]

    address_spaces(s)
    # an entry of another address space is none, one of this that is not valid is not. (What the handler goes back to is
    # used after it as well: a recompiler need not have a register right that nothing here reads again.)
    for name, own, valid, vector, code in (("no entry", None, 0, 0, 2), ("one of another address space", 5, 2, 0, 2), ("one that is not valid", 7, 0, 0x180, 2)):
        if own is not None:
            s.code += [ori(3, 0, 5), mtc0(3, INDEX), mtc0(0, PAGEMASK)] + li(2, 0x00600000 | own) + [mtc0(2, ENTRYHI), ori(2, 0, valid)] + \
                [mtc0(2, ENTRYLO0), mtc0(2, ENTRYLO1), 0, TLBWI, 0]
        for store in 0, 1:
            s.code += [ori(2, 0, 7), mtc0(2, ENTRYHI)] + li(3, 0x00600000) + \
                [ori(VECTOR, 0, 1), 0x04110002, 0, 0, addiu(HOME, 31, 12), memory(0x2b if store else 0x23, 2, 4, 3), move(9, HOME), 0]
            s.ends("%s, %s" % ("SW" if store else "LW", name), code + store, vector, 0x00600004, 0x00600007)
    s.code += [mtc0(0, ENTRYHI)] + li(3, 0x00600000) + [ori(VECTOR, 0, 1), 0x04110002, 0, 0, addiu(HOME, 31, 12), memory(0x23, 2, 5, 3), move(9, HOME), 0]
    s.ends("LW from an odd address", 4, 0x180, 0x00600005, 0x00600000)
    if interpreter:
        segments(s)
        instructions(s)
        s.code += [dmtc1(0, 4)] + wide(4, PATTERN) + wide(5, FILL)
        reverse_endian(s)
        # interrupts for some frames, each back to user mode, and what the program does the same as without
        s.code += [ori(INTERRUPTS, 0, 0), mfc0(2, COUNT), mips(0xf, 0, 3, 1), special(0x21, 2, 3, 2), mtc0(2, COMPARE)] + li(3, 3000000)
        s.program(U, [addiu(2, 2, 1), special(0x21, 6, 2, 6), special(0x2a, 2, 3, 9), mips(5, 9, 0, 0x10000 - 4), 0], 0x8001)
        s.out("a loop of three million", 3000000)
        s.code += [special(0x2b, 0, INTERRUPTS, 2)]
        s.out("whether it was interrupted", 1)
        nested_jumps(s)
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
        rom, ram = os.path.join(tmp, "modes.z64"), os.path.join(tmp, "ram")
        for cpu, env in [(cpu, {}) for cpu in a.cpu or CPUS] + ([] if a.cpu else [(cpu, {"LRHOST_RUNAHEAD": "1"}) for cpu in CPUS]):
            s = script(cpu in CPUS[:2])
            assert len(s.programs) <= MEMORY and OUT + 8 * len(s.want) <= 0x80000000 + PROGRAMS
            image(rom, b"CPU MODES", [(CODE, words(s.code)), (0x80000000 | PROGRAMS, s.programs or bytes(8)), (0x80000000 | SPACES, s.spaces)], [], CODE)
            if os.path.exists(ram):
                os.remove(ram)
            try:
                p = subprocess.run([os.path.abspath(a.host), os.path.abspath(a.core), rom, "60",
                                    "parallel-n64-gfxplugin=angrylion", "parallel-n64-rspplugin=hle",
                                    "parallel-n64-cpucore=" + cpu],
                                   env=dict(os.environ, LRHOST_SYSTEM_DIR=tmp, LRHOST_RAMDUMP=ram, **env),
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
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
                    if got != want:
                        wrong.append("%s: %x, not %x" % (what, got, want))
            for line in wrong[:16]:
                print("  " + line)
            print("%-26s %d of %d wrong%s" % (cpu, len(wrong), len(s.want), ", with run-ahead" if env else ""))
            failed += len(wrong)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
