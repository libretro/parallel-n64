#!/usr/bin/env python3
"""The reset button, pressed while everything is at work.

A cartridge built here counts its boots and keeps the controller port, the
RSP's DMA and a program of the RSP's going without a pause. After a reset the
boot must find none of them busy, a transfer it then starts must come to an
end, and the RSP, told to go on by one instruction into a loop without an end
(what the games' own boot code does to stop it), must halt. More presses until
the reset comes make it no more than one.

Each CPU core with each RSP runs in a process of its own: what went wrong here
did so by never coming back.

  soft_reset.py --core parallel_n64_libretro.so
"""
import argparse, ctypes as C, os, struct, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from content_reload import Game, Variable  # noqa: E402
from cpu_bus import CODE, DMEM, IMEM, SIG0, SIG1, SP, SP_PC, andi, sp_mfc0, sp_mtc0  # noqa: E402
from cpu_fpu import image, words  # noqa: E402
from cpu_run_length import CPUS, addiu, beq, bne, li, lw, ori, sw  # noqa: E402

RSPS = ("cxd4", "parallel", "hle")
OUT, SI = 0xa0110000, 0xa4800000
BOOTS, FOUND, AFTER, DONE = 0, 1, 4, 7
SPIN = [0, 0x1000ffff, 0]
FIELDS = 45                                 # more than the half second a reset takes to come


def cartridge(path):
    code = li(21, OUT) + li(16, SI) + li(17, SP) + li(18, DMEM) + li(19, IMEM) + li(20, SP_PC)
    code += [lw(8, 4 * BOOTS, 21), addiu(8, 8, 1), sw(8, 4 * BOOTS, 21), sw(0, 4 * DONE, 21)]
    # as the boot finds them: the controller port, the RSP's DMA, its status
    code += [lw(2, 0x18, 16), andi(2, 2, 3), sw(2, 4 * FOUND, 21)]
    code += [lw(2, 0x18, 17), lw(3, 0x14, 17), addiu(2, 2, 0), sw(2, 4 * FOUND + 4, 21), sw(3, 4 * FOUND + 8, 21)]
    # one step into a loop
    for k, word in enumerate(SPIN):
        code += li(9, word) + [sw(9, 4 * k, 19)]
    code += [sw(0, 0, 20), ori(9, 0, 0x41), sw(9, 0x10, 17), 0, 0, 0, 0]
    code += [lw(2, 0x10, 17), andi(2, 2, 1), sw(2, 4 * AFTER, 21), lw(2, 0, 20), andi(2, 2, 0xfff), sw(2, 4 * AFTER + 4, 21)]
    code += li(9, 0xaaaaae) + [sw(9, 0x10, 17)]
    # a controller transfer from start to end, looked at so many times at most
    transfer = li(9, 0x120000) + [sw(9, 0, 16)] + li(9, 0x1fc007c0) + [sw(9, 4, 16)]
    code += transfer + li(11, 200000) + [lw(2, 0x18, 16), andi(2, 2, 3), beq(2, 0, 3), addiu(11, 11, -1),
                                        bne(11, 0, -5), 0]
    code += [sw(2, 4 * AFTER + 8, 21), ori(9, 0, 0x600d), sw(9, 4 * DONE, 21)]
    # now the work that the next reset is to catch: the RSP waits for a signal that nobody sends
    for k, word in enumerate([sp_mfc0(3, 4), andi(3, 3, SIG1), beq(3, 0, -3), 0, 0xd]):
        code += li(9, word) + [sw(9, 4 * k, 19)]
    code += [sw(0, 0xfc0, 18), sw(0, 0, 20), ori(9, 0, 1), sw(9, 0x10, 17)]
    loop = transfer + li(9, 0x130000) + [sw(9, 4, 17), sw(0, 0, 17), ori(9, 0, 0xfff), sw(9, 8, 17), sw(9, 8, 17)]
    code += loop + [beq(0, 0, -len(loop) - 1), 0]
    image(path, b"RESET", [(CODE, words(code))], [], CODE)


def run(core_path, rom, cpu, rsp, directory):
    core = C.CDLL(os.path.abspath(core_path))
    options = {b"parallel-n64-gfxplugin": b"angrylion", b"parallel-n64-rspplugin": rsp.encode(),
               b"parallel-n64-cpucore": cpu.encode()}

    def environment(command, data):
        if command in (9, 31):              # GET_SYSTEM_DIRECTORY, GET_SAVE_DIRECTORY
            C.cast(data, C.POINTER(C.c_char_p))[0] = directory.encode()
        elif command == 15:                 # GET_VARIABLE
            var = C.cast(data, C.POINTER(Variable)).contents
            var.value = options.get(var.key)
            return var.value is not None
        elif command != 10:                 # SET_PIXEL_FORMAT
            return False
        return True

    kept = []
    for name, result, args, callback in (
            ("environment", C.c_bool, (C.c_uint, C.c_void_p), environment),
            ("video_refresh", None, (C.c_void_p, C.c_uint, C.c_uint, C.c_size_t), lambda *_: None),
            ("audio_sample_batch", C.c_size_t, (C.c_void_p, C.c_size_t), lambda _, frames: frames),
            ("input_poll", None, (), lambda: None),
            ("input_state", C.c_int16, (C.c_uint,) * 4, lambda *_: 0)):
        kept.append(C.CFUNCTYPE(result, *args)(callback))
        getattr(core, "retro_set_" + name)(kept[-1])
    core.retro_load_game.argtypes = [C.POINTER(Game)]
    core.retro_load_game.restype = C.c_bool
    core.retro_get_memory_data.restype = C.c_void_p
    core.retro_init()
    with open(rom, "rb") as f:
        data = f.read()
    if not core.retro_load_game(C.byref(Game(rom.encode(), data, len(data), None))):
        print("not loaded")
        return 1

    def look(what, boots):
        at = core.retro_get_memory_data(2) + (OUT & 0xffffff)
        left = struct.unpack("<8I", C.string_at(at, 32))
        wrong = []
        for k, name, want in ((BOOTS, "boots", boots), (FOUND, "the controller port busy", 0),
                              (FOUND + 1, "the RSP's DMA busy", 0), (FOUND + 2, "the RSP's DMA full", 0),
                              (AFTER, "the RSP halted after a step", 1), (AFTER + 1, "its PC", 4),
                              (AFTER + 2, "the controller port after a transfer", 0), (DONE, "the end", 0x600d)):
            if left[k] != want:
                wrong.append("  %s: %s is %x, not %x" % (what, name, left[k], want))
        for line in wrong:
            print(line)
        return len(wrong)

    def fields(count):
        for _ in range(count):
            core.retro_run()

    fields(6)
    wrong = look("from power on", 1)
    core.retro_reset()
    fields(FIELDS)
    wrong += look("after a reset", 2)
    for _ in range(4):
        core.retro_reset()
        fields(4)
    fields(2 * FIELDS)
    wrong += look("after four presses", 3)
    core.retro_unload_game()
    core.retro_deinit()
    return 1 if wrong else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--core", required=True)
    ap.add_argument("--cpu", choices=CPUS, action="append")
    ap.add_argument("--rsp", choices=RSPS, action="append")
    ap.add_argument("--one", nargs=2, help=argparse.SUPPRESS)
    a = ap.parse_args()
    if a.one:
        return run(a.core, a.one[0], a.cpu[0], a.rsp[0], a.one[1])
    failed = 0
    with tempfile.TemporaryDirectory() as tmp:
        rom = os.path.join(tmp, "reset.z64")
        cartridge(rom)
        for cpu in a.cpu or CPUS:
            for rsp in a.rsp or RSPS:
                try:
                    p = subprocess.run([sys.executable, os.path.abspath(__file__), "--core", a.core, "--cpu", cpu,
                                        "--rsp", rsp, "--one", rom, tmp], stdout=subprocess.PIPE,
                                       stderr=subprocess.STDOUT, timeout=60)
                    code, text = p.returncode, p.stdout.decode(errors="replace")
                except subprocess.TimeoutExpired:
                    code, text = 1, "  does not come back\n"
                failed += code != 0
                print("%-26s %-10s %s" % (cpu, rsp, "wrong (%d)" % code if code else "ok"))
                if code:
                    sys.stdout.write(text[-1500:])
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
