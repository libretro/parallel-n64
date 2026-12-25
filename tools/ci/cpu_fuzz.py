#!/usr/bin/env python3
"""Every CPU core computes what the pure interpreter does.

A cartridge built here runs random instruction sequences from RDRAM: 64-bit
registers loaded from a table, a dozen integer instructions, loads, stores
and short branches among them, and all the registers stored. The pure
interpreter's results are the reference for the others. A sequence that
differs is printed as the shortest part of it that still does.

What the architecture leaves undefined is not generated: the multiplications
and divisions of 32 bits get operands that are sign-extended words first.

  cpu_fuzz.py --core parallel_n64_libretro.so --host ./lrhost [--seed 1] [--count 3000]

The Ari64 recompiler shifts copies of a word's sign into SRA and SRAV, whatever
is above it, so what it runs has their operands sign-extended first.
"""
import argparse, os, random, struct, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cpu_run_length import VI, addiu, beq, bne, li, lui, lw, mtc0, ori, sw  # noqa: E402
from gliden64_hle_dl import mips  # noqa: E402

CODE, DATA, OUT = 0x80010000, 0x80400000, 0x80600000
REGS = range(1, 16)
SCRATCH = 0x4000                     # after the values, in DATA
BASE, RESULT, T0, T1, T2 = 28, 30, 8, 9, 10
ARI64 = "dynamic_recompiler_ari64"
CORES = ["cached_interpreter", "dynamic_recompiler", ARI64]

ld = lambda rt, off, base: mips(0x37, base, rt, off)
sd = lambda rt, off, base: mips(0x3f, base, rt, off)
special = lambda fn, rs=0, rt=0, rd=0, sa=0: (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | fn

THREE = dict(addu=0x21, subu=0x23, and_=0x24, or_=0x25, xor=0x26, nor=0x27, slt=0x2a, sltu=0x2b,
             daddu=0x2d, dsubu=0x2f, sllv=0x04, srlv=0x06, dsllv=0x14, dsrlv=0x16, dsrav=0x17)
SHIFT = dict(sll=0x00, srl=0x02, dsll=0x38, dsrl=0x3a, dsra=0x3b, dsll32=0x3c, dsrl32=0x3e, dsra32=0x3f)
IMMEDIATE = dict(addiu=0x09, slti=0x0a, sltiu=0x0b, andi=0x0c, ori=0x0d, xori=0x0e, daddiu=0x19)
MULTIPLY = dict(dmult=0x1c, dmultu=0x1d, ddiv=0x1e, ddivu=0x1f)
MULTIPLY32 = dict(mult=0x18, multu=0x19, div=0x1a, divu=0x1b)
LOAD = dict(lb=0x20, lh=0x21, lwl=0x22, lw=0x23, lbu=0x24, lhu=0x25, lwr=0x26, lwu=0x27, ld=0x37, ldl=0x1a, ldr=0x1b)
STORE = dict(sb=0x28, sh=0x29, swl=0x2a, sw=0x2b, sdl=0x2c, sdr=0x2d, swr=0x2e, sd=0x3f)
SIZE = dict(lh=2, lhu=2, sh=2, lw=4, lwu=4, sw=4, ld=8, sd=8)
BRANCH = dict(beq=0x04, bne=0x05, blez=0x06, bgtz=0x07, beql=0x14, bnel=0x15, blezl=0x16, bgtzl=0x17)


def instruction(r):
    """a list of (name, word)"""
    # mostly a few registers, for them to depend on each other
    reg = lambda: 0 if r.random() < 0.08 else r.randrange(1, 6) if r.random() < 0.75 else r.randrange(1, 16)
    kind = r.random()
    word = lambda x: ("sll %d,%d,0" % (x, x), special(0, 0, x, x)) if x else ("nop", 0)
    if kind < 0.34:
        name = r.choice(sorted(THREE))
        rd, rs, rt = reg(), reg(), reg()
        return [("%s %d,%d,%d" % (name, rd, rs, rt), special(THREE[name], rs, rt, rd))]
    if kind < 0.56:
        name = r.choice(sorted(SHIFT))
        rd, rt, sa = reg(), reg(), r.choice([0, 1, 15, 31, r.randrange(32)])
        return [("%s %d,%d,%d" % (name, rd, rt, sa), special(SHIFT[name], 0, rt, rd, sa))]
    if kind < 0.60:
        rd, rt, rs = reg(), reg(), reg()
        if r.random() < 0.5:
            return [("sra %d,%d,%d" % (rd, rt, rs), special(3, 0, rt, rd, rs))]
        return [("srav %d,%d,%d" % (rd, rt, rs), special(7, rs, rt, rd))]
    if kind < 0.72:
        name = r.choice(sorted(IMMEDIATE))
        rt, rs, imm = reg(), reg(), r.choice([0, 1, 0x7fff, 0x8000, 0xffff, r.randrange(0x10000)])
        return [("%s %d,%d,%#x" % (name, rt, rs, imm), mips(IMMEDIATE[name], rs, rt, imm))]
    if kind < 0.75:
        rt, imm = reg(), r.randrange(0x10000)
        return [("lui %d,%#x" % (rt, imm), lui(rt, imm))]
    if kind < 0.82:
        rs, rt, a, b = reg(), reg(), reg(), reg()
        if r.random() < 0.5:
            name = r.choice(sorted(MULTIPLY))
            out = [("%s %d,%d" % (name, rs, rt), special(MULTIPLY[name], rs, rt))]
        else:
            name = r.choice(sorted(MULTIPLY32))
            out = [word(rs), word(rt), ("%s %d,%d" % (name, rs, rt), special(MULTIPLY32[name], rs, rt))]
        return out + [("mflo %d" % a, special(0x12, rd=a)), ("mfhi %d" % b, special(0x10, rd=b)), ("nop", 0), ("nop", 0)]
    if kind < 0.93:
        load = r.random() < 0.6
        table = LOAD if load else STORE
        name, rt = r.choice(sorted(table)), reg()
        off = r.randrange(64) & -SIZE.get(name, 1)
        return [("%s %d,%d(base)" % (name, rt, off), mips(table[name], BASE, rt, SCRATCH + off))]
    name, rs, rt = r.choice(sorted(BRANCH)), reg(), reg()
    if "z" in name:
        rt = 0
    # over one instruction, the delay slot not one of those above that come
    # with others
    slot = r.choice([("nop", 0), ("daddu %d,%d,%d" % (rs, rt, rs), special(0x2d, rt, rs, rs))])
    return [("%s %d,%d,+2" % (name, rs, rt), mips(BRANCH[name], rs, rt, 2)), slot]


def sign_extended(body):
    """@body with the operands of SRA and SRAV sign-extended words"""
    out = []
    for k, (name, word) in enumerate(body):
        if name.startswith("sra"):
            # not where the branch before the last instruction jumps over it
            if k > 1 and body[k - 2][0].startswith("b"):
                out.append(("nop", 0))
            rt = word >> 16 & 31
            out.append(("sll %d,%d,0" % (rt, rt), special(0, 0, rt, rt)))
        out.append((name, word))
    return out


def value(r):
    k = r.random()
    if k < 0.35:
        return r.getrandbits(64)
    if k < 0.70:
        v = r.getrandbits(32)
        return v | (0xffffffff00000000 if v >> 31 else 0)
    if k < 0.80:
        return r.getrandbits(32)
    return r.choice([0, 1, 31, 32, 63, 64, 0x7fffffff, 0xffffffff80000000, 1 << 63, (1 << 64) - 1, 0xffffffff,
                     1 << 32])


def cartridge(path, sequences):
    """@sequences: [(values, [(name, word), ...]), ...]"""
    code, data = [], []
    for k, (values, body) in enumerate(sequences):
        # the scratch area is written afresh, then the registers are loaded
        code += li(BASE, DATA + len(values) * 8 * k & 0xffffffff) + li(RESULT, OUT + 128 * k)
        code += [ld(n, 8 * (n - 1), BASE) for n in REGS]
        code += li(BASE, DATA + 0x100000 - SCRATCH)
        code += [sd(n, SCRATCH + 8 * (n - 1), BASE) for n in range(1, 10)]
        code += [w for _, w in body] + [0]
        code += [sd(n, 8 * (n - 1), RESULT) for n in REGS]
        code += [ld(1, SCRATCH, BASE), 0, sd(1, 120, RESULT)]
        data += values
    code += [beq(0, 0, -1), 0]
    payload = struct.pack(">%dI" % len(code), *[w & 0xffffffff for w in code])
    table = struct.pack(">%dQ" % len(data), *data)
    prog = [lui(T0, 0xA440)]
    for k, v in enumerate(VI):
        prog += li(T2, v) + [sw(T2, 4 * k, T0)]
    prog += li(T2, 0x34000000) + [mtc0(T2, 12), lui(T0, 0xA460)]
    at = 0x4000
    for to, part in ((CODE, payload), (DATA, table)):
        size = (len(part) + 15) & ~15
        prog += li(T1, to & 0xffffff) + [sw(T1, 0, T0)] + li(T1, 0x10000000 + at) + [sw(T1, 4, T0)]
        prog += li(T1, size - 1) + [sw(T1, 0xC, T0)]
        prog += [lw(T1, 0x10, T0), ori(T2, 0, 3), special(0x24, T1, T2, T1), bne(T1, 0, -4), 0]
        at += size + 16
    prog += li(T1, CODE) + [special(8, T1), 0]
    image = bytearray(max(0x100000, at + 64))
    image[0:4], image[8:12] = (0x80371240).to_bytes(4, "big"), (0x80000400).to_bytes(4, "big")
    image[0x20:0x34] = b"CPU FUZZ".ljust(20)
    for k, w in enumerate(prog):
        image[0x40 + 4 * k:0x44 + 4 * k] = (w & 0xffffffff).to_bytes(4, "big")
    at = 0x4000
    for part in (payload, table):
        image[at:at + len(part)] = part
        at += ((len(part) + 15) & ~15) + 16
    with open(path, "wb") as f:
        f.write(image)


class Runner:
    def __init__(self, args, tmp):
        self.args, self.tmp, self.words = args, tmp, False

    def run(self, cpu, sequences):
        rom, ram = os.path.join(self.tmp, "fuzz.z64"), os.path.join(self.tmp, "ram")
        cartridge(rom, [(values, sign_extended(body)) for values, body in sequences] if self.words else sequences)
        if os.path.exists(ram):
            os.remove(ram)
        p = subprocess.run([self.args.host, self.args.core, rom, "6", "parallel-n64-gfxplugin=angrylion",
                            "parallel-n64-rspplugin=hle", "parallel-n64-cpucore=" + cpu],
                           env=dict(os.environ, LRHOST_SYSTEM_DIR=self.tmp, LRHOST_RAMDUMP=ram),
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
        if p.returncode:
            return None
        with open(ram, "rb") as f:
            f.seek(OUT & 0xffffff)
            words = struct.unpack("<%dI" % (32 * len(sequences)), f.read(128 * len(sequences)))
        return [tuple(words[32 * k + 2 * n] << 32 | words[32 * k + 2 * n + 1] for n in range(16))
                for k in range(len(sequences))]

    def differs(self, cpu, sequence):
        want, got = self.run("pure_interpreter", [sequence]), self.run(cpu, [sequence])
        return got is None or got[0] != want[0]

    def shortest(self, cpu, sequence):
        values, body = sequence
        n = 0
        while n < len(body):
            less = body[:n] + body[n + 1:]
            if self.differs(cpu, (values, less)):
                body = less
            else:
                n += 1
        return values, body


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--count", type=int, default=3000)
    ap.add_argument("--cpu", action="append", help="a CPU core to run, by its option's value")
    ap.add_argument("--show", type=int, default=3, help="how many to print for each core")
    a = ap.parse_args()
    a.core, a.host = os.path.abspath(a.core), os.path.abspath(a.host)
    r = random.Random(a.seed)
    sequences = []
    for _ in range(a.count):
        body = []
        while len(body) < 12:
            body += instruction(r)
        sequences.append(([value(r) for _ in REGS], body))
    fails = 0
    with tempfile.TemporaryDirectory() as tmp:
        runner = Runner(a, tmp)
        for cpu in a.cpu or CORES:
            runner.words = cpu == ARI64
            want = runner.run("pure_interpreter", sequences)
            assert want and any(want[-1]), "the cartridge did not run to its end"
            got = runner.run(cpu, sequences)
            bad = [k for k in range(a.count) if got is None or got[k] != want[k]]
            fails += bool(bad)
            print("%-26s %s" % (cpu, "ok" if not bad else "%d of %d sequences differ" % (len(bad), a.count)))
            for k in bad[:a.show]:
                values, body = runner.shortest(cpu, sequences[k])
                one, ref = runner.run(cpu, [(values, body)]), runner.run("pure_interpreter", [(values, body)])
                used = sorted({int(x) for n, _ in body for x in n.replace(",", " ").split()[1:] if x.isdigit() and int(x) < 16})
                print("   " + "; ".join(n for n, _ in (sign_extended(body) if runner.words else body)))
                print("     with " + " ".join("r%d=%x" % (n, values[n - 1]) for n in used if n))
                if one:
                    print("     gives " + " ".join("r%d=%x not %x" % (n + 1, x, y)
                                                   for n, (x, y) in enumerate(zip(one[0], ref[0])) if x != y))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
