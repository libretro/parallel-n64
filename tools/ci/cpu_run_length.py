#!/usr/bin/env python3
"""A run of the core is one field, whatever the CPU is doing at the interrupt.

retro_run ends at the vertical interrupt's event, whether or not the CPU
takes the interrupt: code that polls the hardware with interrupts masked must
get one field a run, not two.

Cartridges built here wait for a line of the picture, in loops of different
shapes: with interrupts masked and not, and with Status and Count written in
the loop and in a delay slot, where the event may come due. Every CPU core
must see one field a run and, with interrupts on, take one interrupt a field
and come back from it to where it was.

  cpu_run_length.py --core parallel_n64_libretro.so --host ./lrhost
"""
import argparse, os, struct, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gliden64_hle_dl import mips  # noqa: E402

RUNS = 12
CPUS = ["pure_interpreter", "cached_interpreter", "dynamic_recompiler", "dynamic_recompiler_ari64"]
LOG, HANDLED = 0x200000, 0x202000
VI = [0x3002, 0x100000, 320, 2, 0, 0x03E52239, 0x20D, 0xC15, 0x0C150C15, 0x006C02EC, 0x002501FF, 0x000E0204,
      0x200, 0x400]
T0, T1, T2, T3, T4, S0, S1, S2, S3, K0 = 8, 9, 10, 11, 12, 16, 17, 18, 19, 26
COUNT, STATUS, EPC = 9, 12, 14


def machine(core):
    """what the core at this path is for, by ELF's number, or 0"""
    with open(core, "rb") as f:
        head = f.read(20)
    return head[18] if head[:4] == b"\x7fELF" else 0


def on_arm(core):
    return machine(core) in (40, 183)


def only_ari64(core):
    """whether the Ari64 recompiler is the core's only one: on ARM and 32-bit x86"""
    return machine(core) in (3, 40, 183)


def lui(rt, imm): return mips(0x0f, 0, rt, imm)
def ori(rt, rs, imm): return mips(0x0d, rs, rt, imm)
def addiu(rt, rs, imm): return mips(0x09, rs, rt, imm)
def sw(rt, off, base): return mips(0x2b, base, rt, off)
def lw(rt, off, base): return mips(0x23, base, rt, off)
def bne(rs, rt, off): return mips(0x05, rs, rt, off)
def beq(rs, rt, off): return mips(0x04, rs, rt, off)
def bnel(rs, rt, off): return mips(0x15, rs, rt, off)
def li(rt, v): return [lui(rt, v >> 16), ori(rt, rt, v & 0xffff)]
def mfc0(rt, rd): return (0x10 << 26) | (rt << 16) | (rd << 11)
def mtc0(rt, rd): return (0x10 << 26) | (4 << 21) | (rt << 16) | (rd << 11)
def jr(rs): return (rs << 21) | 8


def cartridge(path, status, wait):
    """@wait: the loop that waits for line 0x200, given the address it is at;
    @status: the Status register it runs with"""
    prog = [lui(T0, 0xA440)]
    for k, v in enumerate(VI):
        prog += li(T2, v) + [sw(T2, 4 * k, T0)]
    # the exception handler: counts itself in s2 first of all, writes that
    # down, clears the vertical interrupt
    handler = [addiu(S2, S2, 1), lui(K0, 0xA000 | HANDLED >> 16), sw(S2, HANDLED & 0xffff, K0),
               lui(K0, 0xA440), sw(0, 0x10, K0)]
    # an exception of the loop's own: on past the branch and its delay slot
    handler += [mfc0(K0, EPC), 0, addiu(K0, K0, 8), mtc0(K0, EPC), 0, 0] if status == RAISES else []
    handler += [0x42000018, 0]                                                       # ERET
    for k, word in enumerate(handler):
        prog += li(T2, word) + [lui(T0, 0xA000), sw(T2, 0x180 + 4 * k, T0)]
    prog += [ori(S2, 0, 0), lui(T0, 0xA430), ori(T2, 0, 0x80), sw(T2, 0xC, T0)]      # MI: the VI unmasked
    prog += li(T2, 0xA4400010) + li(S0, 0xA0000000 | LOG)
    prog += li(S1, status) + li(S3, MASKED) + [mtc0(S1, STATUS), 0, 0]
    start = len(prog)
    prog += wait(0xA4000040 + 4 * start)
    prog += [mfc0(T4, COUNT), 0, sw(T4, 0, S0), addiu(S0, S0, 4)]
    prog += [lw(T1, 0, T2), ori(T3, 0, 0x200), beq(T1, T3, -3), 0]
    prog += [beq(0, 0, start - len(prog) - 1), 0]
    image = bytearray(0x100000)
    image[0:4] = (0x80371240).to_bytes(4, "big")
    image[8:12] = (0x80000400).to_bytes(4, "big")
    image[0x20:0x34] = b"RUN LENGTH".ljust(20)
    for k, word in enumerate(prog):
        image[0x40 + 4 * k:0x44 + 4 * k] = (word & 0xffffffff).to_bytes(4, "big")
    with open(path, "wb") as f:
        f.write(image)


MASKED, ENABLED = 0x34000000, 0x34000401
RAISES = 0x50000000                     # interrupts masked, COP2 usable and the FPU not
LOOPS = [
    ("a branch", MASKED, lambda at: [lw(T1, 0, T2), ori(T3, 0, 0x200), bne(T1, T3, -3), 0]),
    ("a likely branch", MASKED, lambda at: [lw(T1, 0, T2), ori(T3, 0, 0x200), bnel(T1, T3, -2), lw(T1, 0, T2)]),
    ("a register jump", MASKED, lambda at: [lw(T1, 0, T2), ori(T3, 0, 0x200), beq(T1, T3, 5), 0] +
        li(T4, at) + [jr(T4), 0]),
    ("a Status write", MASKED,
        lambda at: [lw(T1, 0, T2), mtc0(S1, STATUS), ori(T3, 0, 0x200), bne(T1, T3, -4), 0]),
    ("Status writes, one branch", MASKED,
        lambda at: [mtc0(S1, STATUS)] * 24 + [lw(T1, 0, T2), ori(T3, 0, 0x200), bne(T1, T3, -27), 0]),
    ("a Status write in the delay slot", MASKED,
        lambda at: [lw(T1, 0, T2), ori(T3, 0, 0x200), bne(T1, T3, -3), mtc0(S1, STATUS)]),
    ("Count written back", MASKED,
        lambda at: [lw(T1, 0, T2), mfc0(T4, COUNT), mtc0(T4, COUNT), ori(T3, 0, 0x200), bne(T1, T3, -5), 0]),
    ("Count written in the delay slot", MASKED,
        lambda at: [lw(T1, 0, T2), mfc0(T4, COUNT), ori(T3, 0, 0x200), bne(T1, T3, -4), mtc0(T4, COUNT)]),
    ("a branch, interrupts on", ENABLED, lambda at: [lw(T1, 0, T2), ori(T3, 0, 0x200), bne(T1, T3, -3), 0]),
    ("Count written back, interrupts on", ENABLED,
        lambda at: [lw(T1, 0, T2), mfc0(T4, COUNT), mtc0(T4, COUNT), ori(T3, 0, 0x200), bne(T1, T3, -5), 0]),
    # a function's return turning them on, the usual way out of a critical
    # section: the interrupt it lets in must come back to the caller
    ("interrupts on in a return's delay slot", ENABLED,
        lambda at: li(T4, at + 24) + [jr(T4), mtc0(S1, STATUS), beq(0, 0, -1), 0] +
        [mtc0(S3, STATUS), lw(T1, 0, T2), ori(T3, 0, 0x200), bne(T1, T3, -10), 0]),
    # MFC2 in the slot has the recompilers leave the jump to the interpreter
    ("an exception after an interpreted jump", RAISES,
        lambda at: [lw(T1, 0, T2), ori(T3, 0, 0x200), bne(T1, T3, -3), 0] + li(T4, at + 32) +
        [jr(T4), 0x48000000, beq(0, 0, 1), 0xC4000000]),
]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    a = ap.parse_args()
    fails = 0
    with tempfile.TemporaryDirectory() as tmp:
        rom, ram = os.path.join(tmp, "run.z64"), os.path.join(tmp, "ram")

        def log(cpu):
            if os.path.exists(ram):
                os.remove(ram)
            try:
                p = subprocess.run([os.path.abspath(a.host), os.path.abspath(a.core), rom, str(RUNS),
                                    "parallel-n64-gfxplugin=angrylion", "parallel-n64-rspplugin=hle",
                                    "parallel-n64-cpucore=" + cpu],
                                   env=dict(os.environ, LRHOST_SYSTEM_DIR=tmp, LRHOST_RAMDUMP=ram),
                                   stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=10)
            except subprocess.TimeoutExpired:
                return "a run that does not end"
            if p.returncode:
                return "exit %d" % p.returncode
            with open(ram, "rb") as f:
                f.seek(LOG)
                words = struct.unpack("<1024I", f.read(4096))
                f.seek(HANDLED)
                return words[:words.index(0)], struct.unpack("<I", f.read(4))[0]

        for what, status, wait in LOOPS:
            cartridge(rom, status, wait)
            reference = None
            for cpu in CPUS:
                got = log(cpu)
                if isinstance(got, str):
                    why = got
                else:
                    # (the interrupt is taken before the line waited for)
                    fields, handled = len(got[0]), got[1]
                    takes = int(status & 1 or status == RAISES)
                    want = RUNS + 1
                    why = ("%d fields in %d runs" % (fields, RUNS) if fields != want else
                           "%d exceptions handled in %d fields" % (handled, fields)
                           if abs(handled - (fields if takes else 0)) > takes else "")
                    # what Count reads from line to line: writing it back
                    # loses a little each time, the same on every core
                    if not why:
                        steps = [(b - a) & 0xffffffff for a, b in zip(got[0], got[0][1:])]
                        reference = reference or steps
                        if any(abs(x - y) > max(y // 50, 64) for x, y in zip(steps, reference)):
                            why = "Count goes on by %d a field, not %d" % (steps[1], reference[1])
                fails += why != ""
                print("%-40s %-26s %s" % (what, cpu, "FAILED: " + why if why else "ok"))
    print("%d failed" % fails)
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
