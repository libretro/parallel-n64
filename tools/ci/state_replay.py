#!/usr/bin/env python3
"""Load a savestate and run again: every frame must leave the same machine.

A synthetic cartridge has the RDP fill two more rows every field or so and
only sometimes ends its commands with SYNC_FULL. What it asked for must be
in RDRAM when a frame ends, and after a load, in the same session or in one
that has just begun, each frame's state must be the bytes it was before.

  python3 tools/ci/state_replay.py --core ./parallel_n64_libretro.so
"""

import argparse
import ctypes as C
import struct
import tempfile

from content_reload import Game
from timing_declared import Core, cartridge, field

LIST, IMAGE, WIDTH = 0x300000, 0x100000, 320
FRAMES = 14

COMMANDS = (
    0xff100000 | WIDTH - 1, IMAGE,          # SET_COLOR_IMAGE, 16-bit
    0xed000000, (WIDTH * 4) << 12 | 240 * 4,  # SET_SCISSOR
    0xef300000, 0,                          # SET_OTHER_MODES, fill
    0xf7000000, 0,                          # SET_FILL_COLOR, set below
    0, 0,                                   # FILL_RECTANGLE, set below
    0xe7000000, 0,                          # SYNC_PIPE
    0xe9000000, 0,                          # SYNC_FULL, every fourth time
)

DRAW = [
    0x3c08a030,         # lui   t0, 0xa030 (the list, uncached)
    0x3c09a410,         # lui   t1, 0xa410 (DPC registers)
    0x24100000,         # li    s0, 0
    # again:
    0x26100001,         # addiu s0, s0, 1
    0x00105c00,         # sll   t3, s0, 16
    0x01705825,         # or    t3, t3, s0
    0xad0b001c,         # sw    t3, 28(t0)   the colour is the count
    0x001050c0,         # sll   t2, s0, 3    two rows down
    0x3c0bf610,         # lui   t3, 0xf610   64 pixels
    0x016a5821,         # addu  t3, t3, t2
    0x256b0004,         # addiu t3, t3, 4
    0xad0b0020,         # sw    t3, 32(t0)
    0xad0a0024,         # sw    t2, 36(t0)
    0x3c0d0030,         # lui   t5, 0x0030
    0xad2d0000,         # sw    t5, 0(t1)    DPC_START
    0x320c0003,         # andi  t4, s0, 3
    0x2d8c0001,         # sltiu t4, t4, 1
    0x000c60c0,         # sll   t4, t4, 3
    0x25ad0030,         # addiu t5, t5, 48
    0x01ac6821,         # addu  t5, t5, t4
    0xad2d0004,         # sw    t5, 4(t1)    DPC_END
    0x3c0b000f,         # lui   t3, 0x000f   counts to wait
    0x356b4241,         # ori   t3, t3, 0x4241
    0x400a4800,         # mfc0  t2, Count
    0x014b5021,         # addu  t2, t2, t3
    0x400b4800,         # mfc0  t3, Count
    0x016a6023,         # subu  t4, t3, t2
    0x0580fffd, 0,      # bltz  t4, back to mfc0
    0x1000ffe5, 0,      # b     again
]


class Session:
    def __init__(self, core, image):
        self.core = core.core
        media = Game(b"replay.z64", image, len(image), None)
        assert self.core.retro_load_game(C.byref(media))
        self.core.retro_get_memory_data.restype = C.c_void_p
        self.core.retro_serialize_size.restype = C.c_size_t
        self.core.retro_serialize.argtypes = [C.c_void_p, C.c_size_t]
        self.core.retro_serialize.restype = C.c_bool
        self.core.retro_unserialize.argtypes = [C.c_void_p, C.c_size_t]
        self.core.retro_unserialize.restype = C.c_bool

    def run(self, frames=1):
        for _ in range(frames):
            self.core.retro_run()

    def save(self):
        state = C.create_string_buffer(self.core.retro_serialize_size())
        assert self.core.retro_serialize(state, len(state))
        return state.raw

    def load(self, state):
        assert self.core.retro_unserialize(state, len(state))

    def word(self, address):
        ram = self.core.retro_get_memory_data(2)
        return C.cast(ram + address, C.POINTER(C.c_uint32))[0]

    def replay(self, name, want):
        for frame, state in enumerate(want, 1):
            self.run()
            got = self.save()
            if got != state:
                apart = [i for i in range(len(state)) if got[i] != state[i]]
                raise AssertionError(f"{name}, frame {frame}: {len(apart)} "
                                     f"bytes differ, the first at {apart[0]}")
        print(f"{name}: passed")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--core", required=True)
    parser.add_argument("--cpu", default="cached_interpreter")
    args = parser.parse_args()
    steps = field(0x20d, False)
    steps += [(0xa0000000 | LIST + 4 * i, word) for i, word in enumerate(COMMANDS)]
    image = cartridge(steps + [DRAW], "E")
    with tempfile.TemporaryDirectory() as directory:
        core = Core(args.core, args.cpu, directory)
        session = Session(core, image)
        session.run(15)
        for _ in range(8):
            session.run()
            count = session.word(LIST + 28) & 0xffff
            assert count > 4, count
            drawn = session.word(IMAGE + count * 2 * WIDTH * 2)
            assert drawn == count * 0x10001, (count, hex(drawn))
        print("drawn by the end of the frame: passed")
        start = session.save()
        want = []
        for _ in range(FRAMES):
            session.run()
            want.append(session.save())
        session.run(3)
        session.load(start)
        session.replay("the same session", want)
        core.core.retro_unload_game()
        session = Session(core, image)
        session.run(2)
        session.load(start)
        session.replay("a new session", want)
        core.core.retro_unload_game()
        core.core.retro_deinit()


if __name__ == "__main__":
    main()
