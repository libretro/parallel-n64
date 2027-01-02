#!/usr/bin/env python3
"""What the CPU does at a handful of corners, on every CPU core.

Each case is a cartridge that runs a few instructions and stores registers,
with what the hardware leaves there written next to it (n64-systemtest checks
the same rules on a console): the COP0 registers read and written with 64
bits, the registers an exception sets, instructions that only raise one,
return addresses, and the end of a block of code.

  cpu_rules.py --core parallel_n64_libretro.so --host ./lrhost
"""
import argparse, os, struct, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cpu_run_length import CPUS, EPC, STATUS, VI, addiu, beq, jr, li, lui, lw, mfc0, mtc0, ori, sw  # noqa: E402
from gliden64_hle_dl import mips  # noqa: E402

OUT = 0x80201000                    # the values of a case, then those of an exception
RAISED = 0x80
START = 0xA4000040
BASE, K0, K1, RA = 29, 26, 27, 31
CONTEXT, BADVADDR, ENTRYHI, CAUSE, XCONTEXT = 4, 8, 10, 13, 20
CAUSE_BITS = 0xb000007c             # BD, CE and the code

sd = lambda rt, off, base=BASE: mips(0x3f, base, rt, off)
dmfc0 = lambda rt, rd: (0x10 << 26) | (1 << 21) | (rt << 16) | (rd << 11)
dmtc0 = lambda rt, rd: (0x10 << 26) | (5 << 21) | (rt << 16) | (rd << 11)
special = lambda fn, rs=0, rt=0, rd=0, sa=0: (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | fn
or_ = lambda rd, rs, rt: special(0x25, rs, rt, rd)
jalr = lambda rd, rs: special(9, rs, 0, rd)
jal = lambda to: (3 << 26) | (to >> 2) & 0x3ffffff
END = [beq(0, 0, -1), 0]
LOADS = [("LB", 0x20, 7), ("LBU", 0x24, 7), ("LH", 0x21, 6), ("LHU", 0x25, 6), ("LW", 0x23, 4), ("LWU", 0x27, 4),
         ("LD", 0x37, 0)]
S = lambda v: v & 0xffffffff | (0xffffffff00000000 if v & 0x80000000 else 0)


def raised(code, epc, bad):
    """what the handler stores after an error in the address @bad"""
    return {RAISED: code << 2, RAISED + 8: epc, RAISED + 16: S(bad), RAISED + 24: bad >> 9 & 0x7ffff0,
            RAISED + 32: (0x180000000 if bad >> 31 else 0) | S(bad) >> 9 & 0x7ffffff0}


# (name, code given the address it is at, {offset: value})
CASES = [
    ("MTC0 to Status leaves its register alone",
        lambda at: li(1, 0x34080000) + [or_(2, 1, 0), mtc0(1, STATUS), 0, 0, mfc0(3, STATUS), sd(1, 0), sd(2, 8),
                                        sd(3, 16)],
        {0: 0x34080000, 8: 0x34080000, 16: 0x34000000}),
    ("DMTC0 and DMFC0",
        lambda at: li(1, 0x80123454) + [dmtc0(1, EPC), 0, 0, dmfc0(2, EPC), mfc0(3, EPC), sd(2, 0), sd(3, 8)],
        {0: S(0x80123454), 8: S(0x80123454)}),
    ("DMFC0 of Context",
        lambda at: [lui(1, 0x8000), mtc0(1, CONTEXT), 0, 0, dmfc0(2, CONTEXT), special(0x3b, 0, 2, 2, 23), sd(2, 0)],
        {0: (1 << 64) - 256}),
    ("COP0 functions there are none of",
        lambda at: [0x42800060, 0x42000004, ori(1, 0, 7), sd(1, 0)], {0: 7, RAISED + 8: 0}),
    ("a jump to an address not of a word",
        lambda at: li(1, 0x80234562) + [jr(1), ori(2, 0, 5), sd(1, 0)],
        {**raised(4, S(0x80234562), 0x80234562), 0: 0}),
    ("a call to an address not of a word",
        lambda at: li(1, 0x80234561) + [jalr(RA, 1), sd(RA, 0)],
        {**raised(4, S(0x80234561), 0x80234561), 0: lambda at: S(at + 16)}),
    ("a TLB miss keeps the address space",
        lambda at: [ori(1, 0, 0x55), mtc0(1, ENTRYHI), 0, ori(3, 0, 0x4000), lw(2, 0, 3), 0],
        {**raised(2, lambda at: S(at + 16), 0x4000), RAISED + 40: 0x4055}),
    ("CFC0 is reserved", lambda at: [0x40400000, 0], {RAISED: 10 << 2, RAISED + 8: lambda at: S(at)}),
    ("BC0F is reserved", lambda at: [0x41000001, 0, 0], {RAISED: 10 << 2, RAISED + 8: lambda at: S(at)}),
    ("LWC2 without COP2", lambda at: [0xC8000000, 0], {RAISED: 0x20000000 | 11 << 2, RAISED + 8: lambda at: S(at)}),
    ("DCFC2 without COP2", lambda at: [0x48600000, 0], {RAISED: 0x20000000 | 11 << 2, RAISED + 8: lambda at: S(at)}),
    ("DCFC2 with COP2", lambda at: li(1, 0x74000000) + [mtc0(1, STATUS), 0, 0, 0x48600000, 0],
        {RAISED: 0x20000000 | 10 << 2, RAISED + 8: lambda at: S(at + 20)}),
    *(("a branch likely%s taken over %s" % ("" if taken else " not", name),
        lambda at, op=op, last=last, taken=taken: [
            ori(1, 0, 1), sd(1, 0x40), ori(2, 0, 7), ori(3, 0, 5), mips(0x14, 0, 0 if taken else 1, 3),
            mips(op, BASE, 2, 0x40 + last), ori(3, 0, 9), 0, sd(2, 0), sd(3, 8)],
        {0: 1 if taken else 7, 8: 5 if taken else 9}) for name, op, last in LOADS for taken in (True, False)),
    ("JAL's delay slot reads the return address",
        lambda at: [ori(RA, 0, 3), jal(at + 16), sd(RA, 0), 0, ori(1, 0, 9), sd(1, 8)],
        {0: lambda at: S(at + 12), 8: 9}),
    ("JAL's delay slot writes the return address",
        lambda at: [jal(at + 12), ori(RA, 0, 3), 0, sd(RA, 0)], {0: 3}),
    ("JALR's delay slot reads the return address",
        lambda at: li(1, at + 24) + [ori(5, 0, 3), jalr(5, 1), sd(5, 0), 0, sd(5, 8)],
        {0: lambda at: S(at + 20), 8: lambda at: S(at + 20)}),
    ("JALR to r0",
        lambda at: li(1, at + 20) + [jalr(0, 1), 0, 0, ori(2, 0, 0), beq(0, 2, 2), 0, ori(2, 0, 1), sd(2, 0),
                                     ori(3, 0, 4), sd(3, 8)],
        {0: 0, 8: 4}),
    # RDRAM holds NOPs up to there. The recompilers and the cached interpreter
    # stop at this instruction when nothing else ended the block that started
    # at the page
    ("a branch at the very end of a block",
        lambda at: [w for k, i in enumerate([beq(0, 1, 5), addiu(2, 2, 1), addiu(2, 2, 2), sd(2, 0)] + END)
                    for w in li(3, i) + li(4, 0xA0211000 + 4 * (1278 + k)) + [sw(3, 0, 4)]] +
        [ori(1, 0, 1), ori(2, 0, 0)] + li(4, 0x80211000) + [jr(4), 0],
        {0: 3}),
    # from page to page and back, the page called written over in between, and
    # both through their other addresses
    ("calls into a page that changes",
        lambda at: [w for to, code in ((0xA0213000, [addiu(2, 2, 1), jr(RA), 0]),
                                       (0xA0212000, [or_(6, RA, 0), jal(0x80213000), 0, jal(0x80213000), 0, jr(6), 0]))
                    for k, i in enumerate(code) for w in li(3, i) + li(4, to + 4 * k) + [sw(3, 0, 4)]] +
        [ori(2, 0, 0)] + li(1, 0x80212000) + [jalr(RA, 1), 0] + li(3, addiu(2, 2, 16)) + li(4, 0xA0213000) +
        [sw(3, 0, 4), jalr(RA, 1), 0] + li(1, 0xA0212000) + [jalr(RA, 1), 0, sd(2, 0)],
        {0: 2 + 32 + 32}),
]


def cartridge(path, body):
    prog = [lui(8, 0xA440)]
    for k, v in enumerate(VI):
        prog += li(10, v) + [sw(10, 4 * k, 8)]
    handler = li(K0, OUT + RAISED) + [mfc0(K1, CAUSE), sd(K1, 0, K0)]
    for k, register in enumerate((EPC, BADVADDR, CONTEXT, XCONTEXT, ENTRYHI)):
        handler += [dmfc0(K1, register), sd(K1, 8 + 8 * k, K0)]
    for k, word in enumerate(handler + END):
        prog += li(10, word) + [lui(8, 0xA000), sw(10, 4 * k, 8), sw(10, 0x180 + 4 * k, 8)]
    prog += li(BASE, OUT) + li(10, 0x34000000) + [mtc0(10, STATUS), 0, 0]
    prog += [or_(n, 0, 0) for n in (1, 2, 3, 4, 5, RA)]
    at = START + 4 * len(prog)
    prog += body(at) + END
    assert len(prog) * 4 <= 0xfc0
    image = bytearray(0x100000)
    image[0:4], image[8:12] = (0x80371240).to_bytes(4, "big"), (0x80000400).to_bytes(4, "big")
    image[0x20:0x34] = b"CPU RULES".ljust(20)
    for k, word in enumerate(prog):
        image[0x40 + 4 * k:0x44 + 4 * k] = (word & 0xffffffff).to_bytes(4, "big")
    with open(path, "wb") as f:
        f.write(image)
    return at


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    a = ap.parse_args()
    fails = 0
    with tempfile.TemporaryDirectory() as tmp:
        rom, ram = os.path.join(tmp, "rules.z64"), os.path.join(tmp, "ram")

        def run(cpu):
            if os.path.exists(ram):
                os.remove(ram)
            try:
                p = subprocess.run([os.path.abspath(a.host), os.path.abspath(a.core), rom, "3",
                                    "parallel-n64-gfxplugin=angrylion", "parallel-n64-rspplugin=hle",
                                    "parallel-n64-cpucore=" + cpu],
                                   env=dict(os.environ, LRHOST_SYSTEM_DIR=tmp, LRHOST_RAMDUMP=ram),
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
            except subprocess.TimeoutExpired:
                return "a run that does not end"
            if p.returncode:
                return "exit %d" % p.returncode
            with open(ram, "rb") as f:
                f.seek(OUT & 0xffffff)
                words = struct.unpack("<64I", f.read(256))
            return {4 * k: words[k] << 32 | words[k + 1] for k in range(0, 64, 2)}

        for what, body, want in CASES:
            at = cartridge(rom, body)
            for cpu in CPUS:
                got = run(cpu)
                if isinstance(got, str):
                    why = got
                else:
                    got[RAISED] &= CAUSE_BITS
                    expected = {off: v(at) if callable(v) else v for off, v in want.items()}
                    why = ", ".join("%#x at %#x, not %#x" % (got[off], off, v)
                                    for off, v in sorted(expected.items()) if got[off] != v)
                fails += why != ""
                print("%-44s %-26s %s" % (what, cpu, "FAILED: " + why if why else "ok"))
    print("%d failed" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
