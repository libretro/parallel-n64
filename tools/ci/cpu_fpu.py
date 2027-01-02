#!/usr/bin/env python3
"""The FPU's results, cause and flag bits, condition and traps, on the interpreters.

The recompilers compile the FPU without its exceptions, and set no
cause or flag but of comparisons: they have the results to get right of what is no
invalid or unimplemented operation. An ARM has one bit to flush both results and
operands, so there comparisons take subnormal numbers for 0 with FS: --flushed.

A cartridge runs FPU instructions on corner and random operands, in every
rounding mode, with and without FCR31's FS and enables, and with Status' FR
bit set and clear, then stores what each left in its destination, FCR31 and
Cause. The same is worked out here with exact arithmetic (n64-systemtest
checks the rules on a console).

  cpu_fpu.py --core parallel_n64_libretro.so --host ./lrhost [--seed 1] [--cases 6000] [--cpu name] [--flushed]
"""
import argparse, os, random, struct, subprocess, sys, tempfile
from fractions import Fraction
from math import isqrt

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from cpu_run_length import EPC, STATUS, VI, addiu, bne, jr, li, lui, lw, mfc0, mtc0, ori, sw  # noqa: E402
from gliden64_hle_dl import mips  # noqa: E402

COMPILED = ("dynamic_recompiler", "dynamic_recompiler_ari64")
CPUS = ("pure_interpreter", "cached_interpreter") + COMPILED
CODE, DATA, OUT = 0x80010000, 0x80180000, 0x80300000
IN, TO, K0, K1 = 20, 21, 26, 27
CAUSE, ERET = 13, 0x42000018
FR, NO_FR, FS = 0x34000000, 0x30000000, 1 << 24
OLD = (0x0123456789abcdef, 0x1111222233334444)      # in f6 and f7
S, D, W, L = 16, 17, 20, 21
I, U, O, Z, V, E = (0x1000 << n for n in range(6))
KIND = {S: (24, -126, 127), D: (53, -1022, 1023)}   # precision, exponents of the first and last numbers
WIDTH = {S: 32, D: 64}
CONDITION = 1 << 23

ldc1 = lambda ft, off, base: mips(0x35, base, ft, off)
sdc1 = lambda ft, off, base: mips(0x3d, base, ft, off)
ctc1 = lambda rt: 0x44c00000 | rt << 16 | 31 << 11
cfc1 = lambda rt: 0x44400000 | rt << 16 | 31 << 11
cop1 = lambda fmt, fn, fs, ft, fd: 0x44000000 | fmt << 21 | ft << 16 | fs << 11 | fd << 6 | fn


def unpack(fmt, bits):
    """(class, sign, value): a class is one of 0 number, 1 subnormal, 2 infinity, 3 NaN that
    is invalid, 4 NaN that is not implemented"""
    width, (precision, low, _) = WIDTH[fmt], KIND[fmt]
    sign, fraction = bits >> width - 1 & 1, bits & (1 << precision - 1) - 1
    exponent = bits >> precision - 1 & (1 << width - precision) - 1
    if exponent == (1 << width - precision) - 1:
        return (2 if not fraction else 3 if fraction >> precision - 2 else 4), sign, None
    if not exponent:
        return (1 if fraction else 0), sign, Fraction(0) if not fraction else \
            Fraction(-fraction if sign else fraction) * Fraction(2) ** (low - precision + 1)
    value = Fraction(fraction | 1 << precision - 1) * Fraction(2) ** (exponent - 1 + low - precision + 1)
    return 0, sign, -value if sign else value


NAN = {S: 0x7fbfffff, D: 0x7ff7ffffffffffff}
infinity = lambda fmt, sign: ((sign << WIDTH[fmt] - KIND[fmt][0]) + (1 << WIDTH[fmt] - KIND[fmt][0]) - 1) \
    << KIND[fmt][0] - 1


def whole(value, mode):
    """@value to an integer"""
    down = value.numerator // value.denominator
    rest = value - down
    if mode == 0:
        return down + (rest > Fraction(1, 2) or rest == Fraction(1, 2) and down & 1)
    return down + (rest > 0 and (mode == 2 or mode == 1 and value < 0))


def pack(fmt, sign, value, fcr, sticky=False):
    """(bits, cause) of a result that is @value, or a bit further from zero if @sticky"""
    mode, (precision, low, high), top = fcr & 3, KIND[fmt], WIDTH[fmt] - 1
    if not value:
        return sign << top, 0
    size, exponent = abs(value), 0
    exponent = size.numerator.bit_length() - size.denominator.bit_length()
    if size < Fraction(2) ** exponent:
        exponent -= 1
    unit = Fraction(2) ** (exponent - precision + 1)
    scaled = (size + unit / (1 << 80) if sticky else size) / unit
    digits = whole(-scaled if sign else scaled, mode) * (-1 if sign else 1)
    cause = I if digits != scaled else 0
    if digits >> precision:
        digits, exponent = digits >> 1, exponent + 1
    if exponent < low:
        if not fcr & FS or fcr & 0x180:
            return None, E
        away = mode == (3 if sign else 2)
        return sign << top | (1 << precision - 1 if away else 0), U | I
    if exponent > high:
        if mode == 1 or mode == (2 if sign else 3):
            return infinity(fmt, sign) - 1, O | I
        return infinity(fmt, sign), O | I
    return sign << top | exponent - low + 1 << precision - 1 | digits & (1 << precision - 1) - 1, cause


def operation(fmt, fn, a_bits, b_bits, fcr):
    """(the destination's 64 bits, or None; cause; condition or None) of an instruction"""
    signed = lambda bits, width: bits - (1 << width) if bits >> width - 1 else bits
    if fn == 6 and fmt in KIND:
        return a_bits, 0, None
    if fmt in (W, L):
        value = signed(a_bits & 0xffffffff, 32) if fmt == W else signed(a_bits, 64)
        if fn not in (0x20, 0x21) or not -(1 << 55) <= value < 1 << 55:
            return None, E, None
        return pack((S, D)[fn & 1], int(value < 0), Fraction(value), fcr) + (None,)

    mask = (1 << WIDTH[fmt]) - 1
    a_bits, b_bits = a_bits & mask, b_bits & mask
    (a_class, a_sign, a), (b_class, b_sign, b) = unpack(fmt, a_bits), unpack(fmt, b_bits)
    if fn >= 0x30:
        classes = (a_class, b_class)
        if max(classes) > 2:
            return None, V if fn & 8 or 3 in classes else 0, fn & 1
        order = [(-1 if s else 1) * (1 << 2000) if c == 2 else v for c, s, v in
                 ((a_class, a_sign, a), (b_class, b_sign, b))]
        return None, 0, int(bool(fn & 4 and order[0] < order[1] or fn & 2 and order[0] == order[1]))

    classes = (a_class, b_class) if fn < 4 else (a_class,)
    if fn in (0x24, 0x25) or 8 <= fn < 16:
        mode = fn & 3 if fn < 16 else fcr & 3
        if a_class:
            return None, E, None
        result, wide = whole(a, mode), fn == 0x25 or 8 <= fn < 12
        if not (abs(a) < 1 << 53 if wide else -(1 << 31) <= result < 1 << 31):
            return None, E, None
        return result & (0xffffffffffffffff if wide else 0xffffffff), I if result != a else 0, None
    to = {0x20: S, 0x21: D}.get(fn, fmt)
    if fn in (0x20, 0x21) and to == fmt or 1 in classes or 4 in classes:
        return None, E, None
    invalid = (NAN[to], V, None)
    if 3 in classes:
        return invalid
    if fn in (5, 7):
        return a_bits & mask >> 1 if fn == 5 else a_bits ^ (mask + 1 >> 1), 0, None
    if fn in (0x20, 0x21):
        return (infinity(to, a_sign), 0, None) if a_class else pack(to, a_sign, a, fcr) + (None,)
    if fn == 4:
        if a_sign and (a_class or a):
            return invalid
        if a_class or not a:
            return a_bits, 0, None
        shift = 400 + max(0, a.denominator.bit_length())
        shift += shift & 1
        square = (a.numerator << shift) * a.denominator
        root = isqrt(square)
        return pack(fmt, 0, Fraction(root, a.denominator << shift // 2), fcr, root * root != square) + (None,)
    if fn == 1:
        b_sign, b, fn = b_sign ^ 1, None if b is None else -b, 0
    if fn == 0:
        if 2 in classes:
            if classes == (2, 2) and a_sign != b_sign:
                return invalid
            return infinity(fmt, a_sign if a_class else b_sign), 0, None
        value = a + b
        sign = int(value < 0) if value else a_sign if a_sign == b_sign else int(fcr & 3 == 3)
        if value or a or b:
            return pack(fmt, sign, value, fcr) + (None,)
        return sign << WIDTH[fmt] - 1, 0, None
    sign = a_sign ^ b_sign
    if fn == 2:
        if 2 in classes:
            return invalid if a == 0 or b == 0 else (infinity(fmt, sign), 0, None)
        return pack(fmt, sign, a * b, fcr) + (None,)
    if a_class or b_class:
        return invalid if classes == (2, 2) else (infinity(fmt, sign) if a_class else sign << WIDTH[fmt] - 1, 0, None)
    if not b:
        return (infinity(fmt, sign), Z, None) if a else invalid
    return pack(fmt, sign, a / b, fcr) + (None,)


def expected(fmt, fn, a, b, fcr):
    """(destination or None, FCR31, whether it traps)"""
    result, cause, condition = operation(fmt, fn, a, b, fcr)
    if fn == 6 and fmt in KIND:
        return result, fcr, False
    if cause & E or cause >> 5 & fcr & 0xf80:
        return None, fcr & ~0x3f000 | cause, True
    fcr = fcr & ~0x3f000 | cause | cause >> 10
    if condition is not None:
        fcr = fcr & ~CONDITION | condition * CONDITION
    return result, fcr, False


def corners(fmt):
    if fmt in KIND:
        precision, _, high = KIND[fmt]
        one = high << precision - 1
        some = [0, 1, one, one + 1, one - 1, one | 1 << precision - 2, one + (1 << precision - 1), infinity(fmt, 0),
                infinity(fmt, 0) - 1, infinity(fmt, 0) + 1, NAN[fmt], NAN[fmt] + 1, infinity(fmt, 1) - 1 &
                (1 << WIDTH[fmt] - 1) - 1, 1 << precision - 1, (1 << precision - 1) - 1, (1 << precision - 1) + 1]
        for value in (0.5, 1.5, 2.5, 3, 10, 0.1, 2147483647, 2147483647.5, 2147483648, 2147483649, 9007199254740991,
                      9007199254740992, 36028797018963968, 1e-20, 1e20, 1.2e-38, 1.17e-38, 3.4e38, 3.5e38):
            some.append(int.from_bytes(struct.pack(">f" if fmt == S else ">d", value), "big") if value < 3.45e38
                        or fmt == D else infinity(fmt, 0) - 1)
        return some + [bits | 1 << WIDTH[fmt] - 1 for bits in some]
    width = 32 if fmt == W else 64
    some = [0, 1, 0x7fffffff, 16777217, 16777219, (1 << 55) - 1, 1 << 55, (1 << 53) + 1, (1 << 53) + 3, 1 << 62]
    return [sign * v & (1 << width) - 1 for v in some for sign in (1, -1)] + [-(1 << 55) - 1 & (1 << width) - 1]


CORNERS = {fmt: corners(fmt) for fmt in (S, D, W, L)}


def operand(rng, fmt):
    pick = rng.random()
    if pick < .5:
        return rng.choice(CORNERS[fmt])
    width = 64 if fmt in (D, L) else 32
    if fmt in KIND and pick < .9:
        precision, _, high = KIND[fmt]
        spread = rng.choice((3, 30, 60, high - 1))
        fraction = rng.getrandbits(precision - 1) & rng.choice((-1, -1 << precision // 2))
        return rng.getrandbits(1) << width - 1 | high + rng.randint(-spread, spread) << precision - 1 | fraction
    return rng.getrandbits(width) >> (rng.randrange(width) if fmt not in KIND else 0)


INSTRUCTIONS = [(fmt, fn) for fmt in (S, D) for fn in
                [0, 1, 2, 3, 4] * 4 + [5, 6, 7] + list(range(8, 16)) + [0x20, 0x21] * 3 + [0x24, 0x25] * 2 +
                list(range(0x30, 0x40))] + [(fmt, fn) for fmt in (W, L) for fn in [0x20, 0x21] * 4 + [0x24, 0]]


def case(rng):
    fmt, fn = rng.choice(INSTRUCTIONS)
    registers = [operand(rng, fmt) for _ in range(4)]           # f2 to f5
    if fmt in (S, W):
        registers = [rng.getrandbits(32) << 32 | bits for bits in registers]
    fcr = rng.randrange(4) | rng.choice((0, FS)) | rng.choice((0, 0, 0, 0x800, 0xf80, 0x80, 1 << rng.randrange(7, 12)))
    fcr |= rng.choice((0, CONDITION)) | rng.choice((0, 0x7c)) & rng.getrandbits(7)
    full = rng.random() < .8
    return fmt, fn, registers, fcr, full, 2 + rng.getrandbits(1), 4 + rng.getrandbits(1), 6 + rng.getrandbits(1)


def compiled_case(rng):
    """one that is no invalid or unimplemented operation, or a comparison of any two"""
    while True:
        fmt, fn, registers, fcr, full, fs, ft, fd = case(rng)
        fcr &= 3 | CONDITION | FS
        x, y = registers[(fs if full else fs & ~1) - 2], registers[ft - 2]
        if fn < 0x30 and operation(fmt, fn, x, y, fcr)[1] & (E | V):
            continue
        return fmt, fn, registers, fcr, full, fs, ft, fd


def flushed(fmt, v):
    """zero for a subnormal number"""
    return v if unpack(fmt, v & (1 << WIDTH[fmt]) - 1)[0] != 1 else v & 1 << WIDTH[fmt] - 1


def compiled_expected(fmt, fn, a, b, fcr):
    """as expected's, without the cause and flags but for an invalid operation of the
    comparisons that signal NaNs, any of them; and what is too small is always 0"""
    result, cause, condition = operation(fmt, fn, a, b, fcr)
    if condition is None:
        if cause & U:
            result &= 1 << WIDTH[{0x20: S, 0x21: D}.get(fn, fmt)] - 1
        return result, fcr, False
    unordered = max(unpack(fmt, v & (1 << WIDTH[fmt]) - 1)[0] for v in (a, b)) > 2
    fcr = fcr & ~CONDITION | condition * CONDITION
    return None, fcr | (0x10040 if unordered and fn & 8 else 0), False


def image(path, name, blocks, handler, entry):
    """A cartridge that has the PI copy every (address, bytes) of @blocks to RDRAM, puts @handler
    where exceptions go and jumps to @entry"""
    prog = [lui(8, 0xA440)]
    for k, v in enumerate(VI):
        prog += li(10, v) + [sw(10, 4 * k, 8)]
    for k, word in enumerate(handler):
        prog += li(10, word) + [lui(8, 0xA000), sw(10, 0x180 + 4 * k, 8)]
    data = bytearray(0x1000)
    data[0:4], data[8:12] = (0x80371240).to_bytes(4, "big"), (0x80000400).to_bytes(4, "big")
    data[0x20:0x34] = name.ljust(20)
    for to, block in blocks:
        prog += [lui(8, 0xA460)] + li(9, to & 0xffffff) + [sw(9, 0, 8)] + li(9, 0x10000000 + len(data)) + [sw(9, 4, 8)]
        block += bytes(-len(block) % 8)
        prog += li(9, len(block) - 1) + [sw(9, 12, 8)]
        prog += [lw(9, 16, 8), mips(0xc, 9, 9, 3), bne(9, 0, -3), 0]
        data += block
    prog += li(8, entry) + [jr(8), 0]
    assert len(prog) * 4 <= 0xfc0
    data[0x40:0x40 + 4 * len(prog)] = words(prog)
    data += bytes(max(0, 0x100000 - len(data)))
    with open(path, "wb") as f:
        f.write(data)


def words(code):
    return b"".join(struct.pack(">I", w & 0xffffffff) for w in code)


def cartridge(path, cases):
    code = li(2, FR) + li(3, NO_FR) + li(IN, DATA) + li(TO, OUT) + [mtc0(2, STATUS), 0, 0]
    data = b"".join(struct.pack(">Q", v) for v in OLD)
    code += [ldc1(8, 0, IN), ldc1(9, 8, IN), addiu(IN, IN, 16)]
    for fmt, fn, registers, fcr, full, fs, ft, fd in cases:
        data += struct.pack(">4QII", *registers, fcr, 0)
        code += [ldc1(2 + k, 8 * k, IN) for k in range(4)] + [lw(4, 32, IN), addiu(IN, IN, 40)]
        code += [cop1(D, 6, 8, 0, 6), cop1(D, 6, 9, 0, 7), ctc1(4), ori(K1, 0, 0)]
        code += [] if full else [mtc0(3, STATUS), 0, 0]
        code += [0, cop1(fmt, fn, fs, ft if fn < 4 or fn >= 0x30 else 0, fd if fn < 0x30 else 0), 0, 0]
        code += [] if full else [mtc0(2, STATUS), 0, 0]
        code += [cfc1(5), sdc1(6, 0, TO), sdc1(7, 8, TO), sw(5, 16, TO), sw(K1, 20, TO), addiu(TO, TO, 24)]
    code += li(5, 0x600d600d) + [sw(5, 0, TO), 0x1000ffff, 0]
    assert 4 * len(code) <= DATA - CODE and len(data) <= OUT - DATA
    # an exception leaves Cause in k1 and goes on after its instruction
    image(path, b"CPU FPU", [(CODE, words(code)), (DATA, data)],
          [mfc0(K1, CAUSE), mfc0(K0, EPC), addiu(K0, K0, 4), mtc0(K0, EPC), 0, 0, ERET, 0], CODE)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--cases", type=int, default=6000)
    ap.add_argument("--cpu", choices=CPUS, action="append")
    ap.add_argument("--flushed", action="store_true")
    a = ap.parse_args()
    rng, failed = random.Random(a.seed), 0
    with tempfile.TemporaryDirectory() as tmp:
        rom, ram = os.path.join(tmp, "fpu.z64"), os.path.join(tmp, "ram")
        for first in range(0, a.cases, 6000):
            count = min(6000, a.cases - first)
            interpreted, compiled = ([make(rng) for _ in range(count)] for make in (case, compiled_case))
            for cpu in a.cpu or CPUS:
                cases, wanted = (compiled, compiled_expected) if cpu in COMPILED else (interpreted, expected)
                cartridge(rom, cases)
                if os.path.exists(ram):
                    os.remove(ram)
                p = subprocess.run([os.path.abspath(a.host), os.path.abspath(a.core), rom, "20",
                                    "parallel-n64-gfxplugin=angrylion", "parallel-n64-rspplugin=hle",
                                    "parallel-n64-cpucore=" + cpu],
                                   env=dict(os.environ, LRHOST_SYSTEM_DIR=tmp, LRHOST_RAMDUMP=ram),
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=120)
                wrong = 0
                if p.returncode:
                    print("%s: exit %d" % (cpu, p.returncode))
                    return 1
                with open(ram, "rb") as f:
                    f.seek(OUT & 0xffffff)
                    left = struct.unpack("<%dI" % (6 * len(cases) + 1), f.read(24 * len(cases) + 4))
                if left[-1] != 0x600d600d:
                    print("%s: the cartridge did not get to its end" % cpu)
                    return 1
                for k, (fmt, fn, registers, fcr, full, fs, ft, fd) in enumerate(cases):
                    f6h, f6l, f7h, f7l, status, cause = left[6 * k:6 * k + 6]
                    x, y = registers[(fs if full else fs & ~1) - 2], registers[ft - 2]
                    if a.flushed and cpu in COMPILED and fn >= 0x30 and fcr & FS:
                        x, y = flushed(fmt, x), flushed(fmt, y)
                    result, want_fcr, traps = wanted(fmt, fn, x, y, fcr)
                    want = list(OLD) + [want_fcr, 15 << 2 if traps else 0]
                    if result is not None:
                        want[fd - 6] = result
                    got = [f6h << 32 | f6l, f7h << 32 | f7l, status, cause & 0x7c]
                    if cpu in COMPILED and fn < 0x30:
                        # the last of a page is run as the interpreters do, and has them
                        got[2] &= ~0xf03c
                    if got != want:
                        wrong += 1
                        if wrong <= 8:
                            print("%s: %s.%s %x %x FCR31 %08x FR %d f%d,f%d,f%d: %s, not %s" % (
                                cpu, "%02x" % fn, {S: "S", D: "D", W: "W", L: "L"}[fmt], x, y, fcr, full, fd, fs, ft,
                                " ".join("%x" % v for v in got), " ".join("%x" % v for v in want)))
                print("%-20s %d of %d wrong" % (cpu, wrong, len(cases)))
                failed += wrong
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
