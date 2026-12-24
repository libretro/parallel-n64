#!/usr/bin/env python3
"""Check the timing a core declares while a synthetic cartridge runs.

A frontend may start its video over for a new frame rate, so the first
sound and a change between progressive and interlaced fields must leave it
alone, while a frame keeps as many samples as the declared rates give it.

  python3 tools/ci/timing_declared.py --core ./parallel_n64_libretro.so
"""

import argparse
import ctypes as C
import struct
import tempfile

from content_reload import Game, Variable

VI, AI = 0xa4400000, 0xa4500000
SOUND_DIVIDER = 1519
NTSC, PAL = (48681812, 60), (49656530, 50)


class AvInfo(C.Structure):
    _fields_ = [
        ("base_width", C.c_uint), ("base_height", C.c_uint),
        ("max_width", C.c_uint), ("max_height", C.c_uint),
        ("aspect_ratio", C.c_float),
        ("fps", C.c_double), ("sample_rate", C.c_double),
    ]


def field(v_sync, interlaced):
    return [(VI + 0x00, 0x3242 if interlaced else 0x3202),
            (VI + 0x04, 0x100000), (VI + 0x08, 320), (VI + 0x0c, 2),
            (VI + 0x18, v_sync), (VI + 0x1c, 0xc15), (VI + 0x20, 0x0c150c15),
            (VI + 0x24, 0x006c02ec), (VI + 0x28, 0x002501ff),
            (VI + 0x2c, 0x000e0204), (VI + 0x30, 0x200),
            (VI + 0x34, 0x800 if interlaced else 0x400)]


def sound(divider=SOUND_DIVIDER):
    return [(AI + 0x10, divider - 1), (AI + 0x00, 0x200000), (AI + 0x08, 1),
            (AI + 0x14, 15), (AI + 0x04, 0x2000)]


def cartridge(steps, country):
    """Steps are (address, value) writes, a number of counts to wait, or a
    list of instructions."""
    words = []
    for step in steps:
        if isinstance(step, list):
            words += step
        elif isinstance(step, tuple):
            address, value = step
            words += [0x3c080000 | address >> 16, 0x35080000 | address & 0xffff,
                      0x3c090000 | value >> 16, 0x35290000 | value & 0xffff,
                      0xad090000]           # sw t1, 0(t0)
        else:
            words += [0x400a4800,           # mfc0 t2, Count
                      0x3c0b0000 | step >> 16, 0x356b0000 | step & 0xffff,
                      0x014b5021,           # addu t2, t2, t3
                      0x400b4800,           # mfc0 t3, Count
                      0x016a6023,           # subu t4, t3, t2
                      0x0580fffd, 0]        # bltz t4, back to mfc0
    words += [0x1000ffff, 0]                # spin
    assert len(words) * 4 <= 0xfc0          # the PIF loads no more
    image = bytearray(2 * 1024 * 1024)
    struct.pack_into(">4I", image, 0, 0x80371240, 0, 0x80000400, 0)
    image[0x20:0x34] = b"DECLARED TIMING TEST"
    image[0x3b] = ord("N")
    image[0x3e] = ord(country)
    struct.pack_into(f">{len(words)}I", image, 0x40, *words)
    return bytes(image)


class Core:
    def __init__(self, path, cpu, directory):
        self.core = C.CDLL(path)
        self.told = []
        self.pictures = 0
        self.options = options = {
            b"parallel-n64-gfxplugin": b"angrylion",
            b"parallel-n64-rspplugin": b"hle",
            b"parallel-n64-cpucore": cpu.encode(),
            b"parallel-n64-angrylion-async": b"disabled",
        }
        folder = directory.encode()

        def environment(command, data):
            if command in (9, 31):  # GET_SYSTEM_DIRECTORY, GET_SAVE_DIRECTORY
                C.cast(data, C.POINTER(C.c_char_p))[0] = folder
            elif command == 15:     # GET_VARIABLE
                var = C.cast(data, C.POINTER(Variable)).contents
                var.value = options.get(var.key)
                return var.value is not None
            elif command == 32:     # SET_SYSTEM_AV_INFO
                info = AvInfo()
                C.memmove(C.byref(info), data, C.sizeof(info))
                self.told.append((self.pictures, info))
            elif command not in (10, 37):  # SET_PIXEL_FORMAT, SET_GEOMETRY
                return False
            return True

        def video(pixels, *_):
            if pixels:
                self.pictures += 1

        self.callbacks = []
        for name, result, args, callback in (
            ("environment", C.c_bool, (C.c_uint, C.c_void_p), environment),
            ("video_refresh", None,
             (C.c_void_p, C.c_uint, C.c_uint, C.c_size_t), video),
            ("audio_sample_batch", C.c_size_t, (C.c_void_p, C.c_size_t),
             lambda _, frames: frames),
            ("input_poll", None, (), lambda: None),
            ("input_state", C.c_int16, (C.c_uint,) * 4, lambda *_: 0),
        ):
            self.callbacks.append(C.CFUNCTYPE(result, *args)(callback))
            getattr(self.core, "retro_set_" + name)(self.callbacks[-1])
        self.core.retro_load_game.restype = C.c_bool
        self.core.retro_init()

    def play(self, steps, runs, country="E"):
        """What was declared at load, and what was told while it ran."""
        image = cartridge(steps, country)
        media = Game(b"timing.z64", image, len(image), None)
        self.told, self.pictures = [], 0
        assert self.core.retro_load_game(C.byref(media))
        info = AvInfo()
        self.core.retro_get_system_av_info(C.byref(info))
        for _ in range(runs):
            self.core.retro_run()
        self.core.retro_unload_game()
        return info, self.told


def field_rate(standard, v_sync):
    clock, nominal = standard
    lines = v_sync + 1
    return clock / (clock // nominal // lines * lines)


def check(name, played, standard, v_sync, dividers):
    declared, told = played
    clock, nominal = standard
    usual = field_rate(standard, 0x20d if nominal == 60 else 0x271)
    assert abs(declared.fps - usual) < 1e-9, (name, declared.fps, usual)
    assert declared.sample_rate == 32040.0, (name, declared.sample_rate)
    assert len(told) == len(dividers), (name, len(told))
    for (pictures, info), divider in zip(told, dividers):
        assert pictures > 0, name
        assert info.fps == declared.fps, (name, declared.fps, info.fps)
        given = clock / divider / field_rate(standard, v_sync)
        assert abs(info.sample_rate / info.fps - given) < 1e-6, (
            name, info.sample_rate / info.fps, given)
    print(f"{name}: passed")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--core", required=True)
    parser.add_argument("--cpu", default="cached_interpreter")
    args = parser.parse_args()
    wait = 5 * 811092
    with tempfile.TemporaryDirectory() as directory:
        core = Core(args.core, args.cpu, directory)
        check("progressive", core.play(field(0x20d, False) + [wait] + sound(), 12),
              NTSC, 0x20d, [SOUND_DIVIDER])
        check("interlaced", core.play(field(0x20c, True) + [wait] + sound(), 12),
              NTSC, 0x20c, [SOUND_DIVIDER])
        check("interlaced, then a new sample rate",
              core.play(field(0x20d, False) + field(0x20c, True) + [wait]
                        + sound() + [wait] + sound(2208), 18),
              NTSC, 0x20c, [SOUND_DIVIDER, 2208])
        check("PAL after NTSC",
              core.play(field(0x271, False) + [wait] + sound(), 12, "P"),
              PAL, 0x271, [SOUND_DIVIDER])
        core.core.retro_deinit()


if __name__ == "__main__":
    main()
