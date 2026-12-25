#!/usr/bin/env python3
"""Load a savestate and run again: every frame must leave the same machine.

One synthetic cartridge has the RDP fill two more rows every field or so and
only sometimes ends its commands with SYNC_FULL. What it asked for must be
in RDRAM when a frame ends. Another starts an RSP task that keeps totals in
its registers and pauses whenever it has polled SP_STATUS for long enough. A
third reads through TLB entries that overlap, where the one written last
counts, and writes one of them again every time. Another has the HLE plugin
draw a display list that goes on while it is drawn, with vertices that are
loaded once and then gone. The last sets the RDP up and loads a texture
once, and draws with that; its commands come in halves. Another blends what
covers pixels only in part over what it drew before. An interlaced
picture must have each field on its own lines, and the first after a load
nothing of the one before it.
After a load, in the same session or in one that has just begun, each
frame's state must be the bytes it was before, and the task must go on from
the same registers on another RSP plugin.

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
DMEM = 448 + 0x800000  # in a savestate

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


def vector(func, vt, vs, vd, e=0):
    return 0x4a000000 | e << 21 | vt << 16 | vs << 11 | vd << 6 | func


def store(vt, offset):
    return 0xe9002000 | vt << 16 | offset >> 4  # sqv vt, offset(t0)


TOTALS = 0xf00
TASK = (
    0x24080000 | TOTALS,        # li    t0, TOTALS
    0x24010000, 0x24040000,     # li    at, 0; li a0, 0
    vector(0x2c, 1, 1, 1),      # vxor  $v1, $v1, $v1
    vector(0x2c, 3, 3, 3),      # vxor  $v3, $v3, $v3
    # again:
    0x24210001,                 # addiu at, at, 1
    0x48811000,                 # mtc2  at, $v2[0]
    vector(0x0e, 2, 2, 3, 8),   # vmadn $v3, $v2, $v2[0]  the accumulator
    vector(0x14, 3, 1, 1),      # vaddc $v1, $v1, $v3     VCO
    vector(0x32, 2, 0, 4, 8),   # vrcph $v4[0], $v2[0]    the divider
    0x40022000,                 # mfc0  v0, SP_STATUS     pauses here
    vector(0x31, 2, 1, 4, 8),   # vrcpl $v4[1], $v2[0]
    0x48430000,                 # cfc2  v1, $vco
    vector(0x20, 2, 1, 5),      # vlt   $v5, $v1, $v2     VCC, from VCO
    0x40022000,                 # mfc0  v0, SP_STATUS     or here
    0x00832021,                 # addu  a0, a0, v1
    0x48430800,                 # cfc2  v1, $vcc
    0x00832021,                 # addu  a0, a0, v1
    store(1, 0x00), store(3, 0x10), store(4, 0x20), store(5, 0x30),
    0xad010040,                 # sw    at, 64(t0)
    0xad040044,                 # sw    a0, 68(t0)
    0x1000ffec, 0,              # b     again
)


def mtc0(rt, rd):
    return 0x40800000 | rt << 16 | rd << 11


def entry_lo(physical, valid=True):
    return physical >> 12 << 6 | (0x1f if valid else 1)


def tlb_write(index, virtual, even, odd):
    words = []
    for value, register in ((virtual, 10), (even, 2), (odd, 3), (index, 0), (0, 5)):
        words += [0x3c090000 | value >> 16, 0x35290000 | value & 0xffff,
                  mtc0(9, register)]        # li t1, value; mtc0 t1, register
    return words + [0x42000002, 0, 0]       # tlbwi


READ, NONE = 0x320000, entry_lo(0, False)
PAGES = {0x310000: 0x100000, 0x312000: 0x1000, 0x314000: 0x10, 0x316000: 1}
MAPPED = (
    tlb_write(31, 0xffffe000, NONE, entry_lo(0x316000))  # the last page
    + tlb_write(5, 0x00400000, entry_lo(0x310000), NONE)
    + tlb_write(3, 0x00800000, entry_lo(0x316000), NONE)
    + [
        0x3c08a032,                 # lui   t0, 0xa032
        0x24100000, 0x24110000,     # li    s0, 0; li s1, 0
        # again:
        0x26100001,                 # addiu s0, s0, 1
        # (what the last round, or entry 5, mapped)
        0x3c0e0040, 0x8dcf0000,     # lw    t7, 0x00400000
        0x022f8821,                 # addu  s1, s1, t7
        0x3c0e0080, 0x8dcf0000,     # lw    t7, 0x00800000
        0x022f8821,                 # addu  s1, s1, t7
        *tlb_write(2, 0x00400000, entry_lo(0x312000), NONE)[:-3],
        0x320c0001, 0x000c61c0,     # andi  t4, s0, 1; sll t4, t4, 7
        0x3c0d0000 | entry_lo(0x312000) >> 16,
        0x35ad0000 | entry_lo(0x312000) & 0xffff,
        0x01ac6821, mtc0(13, 2),    # addu  t5, t5, t4; mtc0 t5, EntryLo0
        0x42000002, 0, 0,           # tlbwi: 0x312000 or 0x314000
        0xad100000, 0xad110004,     # sw    s0, 0(t0); sw s1, 4(t0)
        0x3c0b000f, 0x356b4241,     # li    t3, counts to wait
        0x400a4800,                 # mfc0  t2, Count
        0x014b5021,                 # addu  t2, t2, t3
        0x400b4800,                 # mfc0  t3, Count
        0x016a6023,                 # subu  t4, t3, t2
        0x0580fffd, 0,              # bltz  t4, back to mfc0
    ])
MAPPED += [0x10000000 | -(len(MAPPED) + 1 - MAPPED.index(0x26100001)) & 0xffff, 0]


def text_that_adds_up_to(total, first=()):
    """Microcode as the HLE plugin knows it, by the sum of its bytes."""
    total -= sum(sum(word.to_bytes(4, "big")) for word in first)
    full, rest = divmod(total, 4 * 255)
    tail = [min(255, max(0, rest - 255 * i)) for i in range(4)]
    return list(first), full, int.from_bytes(bytes(tail), "big")


def put(address, words):
    return [(0xa0000000 | address + 4 * i, word) for i, word in enumerate(words)]


TEXT, SETUP, CALLED, TRIANGLE = 0x340000, 0x350000, 0x351000, 0x352000


def task(kind, setup):
    return [(0xa4000fc0, kind), (0xa4000fd0, TEXT), (0xa4000fd4, 0x1000),
            (0xa4000fd8, 0x360000), (0xa4000ff0, setup),
            (0xa4080000, 0), (0xa4040010, 0x5)]


def going_on(core):
    first, full, last = text_that_adds_up_to(0x28b9e)
    assert not first
    steps = field(0x20d, False)
    steps.append([
        0x3c08a034, 0x35080100,     # li    t0, the text, past its start
        0x240a0000 | full,          # li    t2, words
        0x2409ffff,                 # li    t1, -1
        0xad090000, 0x254affff,     # sw    t1, 0(t0); addiu t2, t2, -1
        0x1540fffd, 0x25080004,     # bnez  t2, back; addiu t0, t0, 4
        0x3c090000 | last >> 16, 0x35290000 | last & 0xffff,
        0xad090000,                 # sw    t1, 0(t0)
    ])
    steps += put(TRIANGLE, (
        0xffceffce, 0, 0, 0xff2040ff,       # -50, -50
        0x0032ffd8, 0, 0, 0x20ff60ff,       #  50, -40
        0x00000032, 0, 0, 0x4060ffff,       #   0,  50
        0,
        0x00010000, 0, 1, 0, 0, 0x00010000, 0, 0x64,  # w is 100
        0x028001e0, 0x01ff0000, 0x028001e0, 0x01ff0000))
    matrix = TRIANGLE + 52
    steps += put(SETUP, (
        0xff100000 | WIDTH - 1, IMAGE, 0xed000000, (WIDTH * 4) << 12 | 240 * 4,
        0xda380007, matrix, 0xdc080008, matrix + 32,
        0xd9000000, 0x00200004, 0x01003006, TRIANGLE,
        0xde010000, SETUP + 48))
    steps += put(CALLED, (
        0xe7000000, 0, 0xef300000, 0, 0xf7000000, 0,
        0xf6000000 | 64 << 14 | 4 << 2, 0,
        0xe7000000, 0, 0xef000000, 0x0f0a4000, 0xfcffffff, 0xfffdf6fb,
        0xfa000000, 0, 0x05000204, 0, 0xe7000000, 0, 0xdf000000, 0))
    steps.append(4 * 811092)        # after a new session's first frames
    steps += task(1, SETUP)
    steps += [811092,                # by now they are loaded
              (0xa0000000 | TRIANGLE, 0), (0xa0000000 | TRIANGLE + 16, 0)]
    loop = [
        0x3c08a035,                 # lui   t0, 0xa035 (SETUP, uncached)
        0x35110030,                 # ori   s1, t0, 48 (the end of the list)
        0x24100000,                 # li    s0, 0
        # again:
        0x26100001,                 # addiu s0, s0, 1
        0x00105c00, 0x01705825,     # sll   t3, s0, 16; or t3, t3, s0
        0xad0b1014,                 # sw    t3, the fill colour
        0x00105ec0, 0xad0b103c,     # sll   t3, s0, 27; sw t3, the triangle's
        0x26320008,                 # addiu s2, s1, 8
        0x3c0bde01, 0xae4b0000,     # lui   t3, 0xde01; sw t3, 0(s2)
        0xae520004,                 # sw    s2, 4(s2)   a new end
        0x3c0b0035, 0x356b1000,     # li    t3, CALLED
        0xae2b0004,                 # sw    t3, 4(s1)
        0x3c0bde00, 0xae2b0000,     # lui   t3, 0xde00; sw t3, 0(s1)
        0x02408825,                 # move  s1, s2
        0x3c0b000f, 0x356b4241,     # li    t3, counts to wait
        0x400a4800,                 # mfc0  t2, Count
        0x014b5021,                 # addu  t2, t2, t3
        0x400b4800,                 # mfc0  t3, Count
        0x016a6023,                 # subu  t4, t3, t2
        0x0580fffd, 0,              # bltz  t4, back to mfc0
    ]
    loop += [0x10000000 | -(len(loop) + 1 - 3) & 0xffff, 0]
    core.options[b"parallel-n64-rspplugin"] = b"hle"
    session = replay_cartridge(core, "a list that goes on",
                               cartridge(steps + [loop], "E"), 16)
    count = session.word(CALLED + 20) & 0xffff
    assert count > 10, count
    middle = session.word(IMAGE + 120 * WIDTH * 2 + 320)
    drawn = (count & 31) * 0x8000800 | 0x10001      # red, in 5 bits
    assert middle == drawn, (count, hex(middle))
    core.core.retro_unload_game()


TEXELS, ONCE = 0x360000, 0x370000


def set_up_once_cartridge():
    steps = field(0x20d, False)
    texels = [0x01010101 * (2 * i + 1) for i in range(32)]
    steps += put(TEXELS, texels)
    steps += put(ONCE, (
        0xff100000 | WIDTH - 1, IMAGE, 0xed000000, (WIDTH * 4) << 12 | 240 * 4,
        0xfd100000 | 31, TEXELS, 0xf5101000, 0x07000000, 0xe6000000, 0,
        0xf4000000, 0x0707c004, 0xe7000000, 0, 0xf5101000, 0x00014150,
        0xf2000000, 0x0007c004, 0xef200000, 0,
        0xe9000000, 0))                 # drawn before the CPU goes on
    steps.append(4 * 811092)        # after a new session's first frames
    steps += [(0xa4100000, ONCE), (0xa4100004, ONCE + 88), 200000]
    steps += [(0xa0000000 | TEXELS + 4 * i, 0) for i in range(32)]
    loop = [
        0x3c08a030,                 # lui   t0, 0xa030 (LIST, uncached)
        0x3c09a410,                 # lui   t1, 0xa410 (DPC registers)
        0x24100000,                 # li    s0, 0
        # again:
        0x26100001,                 # addiu s0, s0, 1
        0x00105080,                 # sll   t2, s0, 2   a row down
        0x3c0be407, 0x356bc000,     # li    t3, TEXTURE_RECTANGLE, to x 31
        0x016a5825, 0xad0b0000,     # or    t3, t3, t2; sw t3, 0(t0)
        0xad0a0004,                 # sw    t2, 4(t0)
        0x00105d40, 0xad0b0008,     # sll   t3, s0, 21; sw t3, 8(t0)  s, t
        0x3c0b1000, 0x356b0400,     # li    t3, 4 texels a clock, 1 a row
        0xad0b000c,                 # sw    t3, 12(t0)
        0x3c0d0030, 0xad2d0000,     # lui   t5, 0x0030; sw t5, DPC_START
        0x25ad0008, 0xad2d0004,     # addiu t5, t5, 8;  sw t5, DPC_END
    ]
    wait = [0x3c0b0007, 0x356ba120,  # li    t3, counts to wait
            0x400a4800, 0x014b5021,  # mfc0  t2, Count; addu t2, t2, t3
            0x400b4800, 0x016a6023,  # mfc0  t3, Count; subu t4, t3, t2
            0x0580fffd, 0]           # bltz  t4, back to mfc0
    loop += wait + [0x25ad0008, 0xad2d0004] + wait  # the other half
    loop += [0x10000000 | -(len(loop) + 1 - 3) & 0xffff, 0]
    return cartridge(steps + [loop], "E")


def set_up_once(core, scale):
    session = replay_cartridge(core, f"set up once, at {scale}",
                               set_up_once_cartridge(), 16)
    count = session.word(LIST) >> 2 & 0x3ff
    assert count > 10, count
    drawn = {session.word(IMAGE + row * WIDTH * 2) for row in range(1, count)}
    assert len(drawn - {0}) > 5, (count, [hex(word) for word in drawn])
    core.core.retro_unload_game()


def combined(core):
    """Each pixel adds to the combined colour of the one before it."""
    commands = list(COMMANDS)
    commands[4:8] = (0xef0000f0, 0,         # SET_OTHER_MODES, one cycle
                     0xfa000000, 0)         # SET_PRIM_COLOR, set below
    # SET_COMBINE for the next: primitive * its alpha + combined
    commands[10:12] = (0xfc000000 | 3 << 5 | 10,
                       8 << 24 | 7 << 21 | 7 << 18 | 7 << 3 | 6)
    steps = field(0x20d, False)
    steps += [(0xa0000000 | LIST + 4 * i, word) for i, word in enumerate(commands)]
    session = replay_cartridge(core, "adding to the last pixel", cartridge(steps + [DRAW], "E"), 20)
    row = {session.word(IMAGE + 2 * (WIDTH * 2 * (session.word(LIST + 28) & 0xffff) + x))
           for x in range(0, 60, 2)}
    assert len(row) > 1, row
    core.core.retro_unload_game()


def edges_cartridge():
    """Blended rectangles whose edges cover pixels in part, one over another
    and never cleared: what they become depends on the coverage there was."""
    steps = field(0x20d, False)
    steps += put(ONCE, (
        0xff100000 | WIDTH - 1, IMAGE, 0xed000000, (WIDTH * 4) << 12 | 240 * 4,
        0xef300000, 0, 0xf7000000, 0x18c718c7,
        0xf6000000 | (128 * 4) << 12 | 80 * 4, 0, 0xe7000000, 0,
        0xef000000, 0x005049c8, 0xfcffffff, 0xfffdf6fb, 0xe9000000, 0))
    steps.append(4 * 811092)        # after a new session's first frames
    steps += [(0xa4100000, ONCE), (0xa4100004, ONCE + 72)]
    loop = [
        0x3c08a030,                 # lui   t0, 0xa030 (LIST, uncached)
        0x3c09a410,                 # lui   t1, 0xa410 (DPC registers)
        0x24100000,                 # li    s0, 0
        # again:
        0x26100001,                 # addiu s0, s0, 1
        0x24110035, 0x02110019,     # li    s1, 53; multu s0, s1
        0x00005012, 0x314a00ff,     # mflo  t2; andi t2, t2, 0xff   (x, in
        0x320b007f,                 # andi  t3, s0, 0x7f    fourths, and y)
        0x000a6300, 0x018b6025,     # sll   t4, t2, 12; or t4, t4, t3
        0xad0c000c,                 # sw    t4, 12(t0)
        0x3c0df605, 0x35ad5023,     # li    t5, FILL_RECTANGLE, 21.25 by 8.75
        0x018d6021, 0xad0c0008,     # addu  t4, t4, t5; sw t4, 8(t0)
        0x3c0dfa00, 0xad0d0000,     # lui   t5, SET_PRIM_COLOR; sw t5, 0(t0)
        0x00106540, 0x01906021,     # sll   t4, s0, 21; addu t4, t4, s0
        0x000c6200, 0x358c0070,     # sll   t4, t4, 8; ori t4, t4, 0x70
        0xad0c0004,                 # sw    t4, 4(t0)
        0x3c0de700, 0xad0d0010,     # lui   t5, SYNC_PIPE; sw t5, 16(t0)
        0x3c0de900, 0xad0d0018,     # lui   t5, SYNC_FULL; sw t5, 24(t0)
        0x3c0d0030, 0xad2d0000,     # lui   t5, 0x0030; sw t5, DPC_START
        0x25ad0020, 0xad2d0004,     # addiu t5, t5, 32; sw t5, DPC_END
        0x3c0b0002, 0x356ba120,     # li    t3, counts to wait
        0x400a4800, 0x014b5021,     # mfc0  t2, Count; addu t2, t2, t3
        0x400b4800, 0x016a6023,     # mfc0  t3, Count; subu t4, t3, t2
        0x0580fffd, 0,              # bltz  t4, back to mfc0
    ]
    loop += [0x10000000 | -(len(loop) + 1 - 3) & 0xffff, 0]
    return cartridge(steps + [loop], "E")


def edges(core):
    session = replay_cartridge(core, "edges over edges", edges_cartridge(), 16)
    colors = {session.word(IMAGE + 2 * (WIDTH * y + x))
              for y in range(20, 32) for x in range(0, 60, 2)}
    assert len(colors) > 100, len(colors)
    core.core.retro_unload_game()


def interlaced_cartridge():
    """Two interlaced pictures, 32 fields of the one and then of the other."""
    steps = field(0x20c, True)
    steps += [(0xa4400004, IMAGE), (0xa4400008, 2 * WIDTH)]
    steps.append([
        0x3c08a010, 0x24090001,     # lui   t0, IMAGE; li t1, 1
        0x3c0a000c, 0x354ab000,     # li    t2, bytes: up to the second's end
        0x01485021,                 # addu  t2, t2, t0
        0x000858c0, 0x012b4821,     # sll   t3, t0, 3; addu t1, t1, t3
        0xad090000, 0x25080004,     # sw    t1, 0(t0); addiu t0, t0, 4
        0x150afffb, 0,              # bne   t0, t2, back
        0x24100000, 0x24110000,     # li    s0, 0; li s1, 0
    ])
    # (each field from its own line, as the VI tells which it is at)
    loop = [
        0x3c08a440,                 # lui   t0, 0xa440 (VI registers)
        # again:
        0x8d090010,                 # lw    t1, VI_CURRENT
        0x31290001,                 # andi  t1, t1, 1
        0x1131fffd, 0,              # beq   t1, s1, again
        0x01208825,                 # move  s1, t1
        0x26100001,                 # addiu s0, s0, 1
        0x00105942,                 # srl   t3, s0, 5
        0x316b0001,                 # andi  t3, t3, 1
        0x000b5cc0,                 # sll   t3, t3, 19: the other is 0x80000 on
        0x3c0a0010,                 # lui   t2, IMAGE
        0x014b5021,                 # addu  t2, t2, t3
        0x00095823,                 # negu  t3, t1
        0x316b0000 | 2 * WIDTH,     # andi  t3, t3, a line
        0x014b5021,                 # addu  t2, t2, t3
        0x1000fff1, 0xad0a0004,     # b     again; sw t2, VI_ORIGIN
    ]
    return cartridge(steps + [loop], "E")


def field_alone(got, want, height):
    """Whether a picture is one field of another, each line of it twice."""
    pitch = len(want) // height
    rows = [(got[i:i + pitch], got[i + pitch:i + 2 * pitch],
             want[i:i + pitch], want[i + pitch:i + 2 * pitch])
            for i in range(0, len(want), 2 * pitch)]
    return (len(got) == len(want) and all(a == b for a, b, _, _ in rows)
            and any(all(row[0] == row[2 + field] for row in rows) for field in (0, 1)))


def interlaced(core, title="interlaced fields", woven=True):
    image = interlaced_cartridge()
    pictures = []

    def seen(pixels, _, height, pitch):
        # (or the one before again)
        pictures.append((C.string_at(pixels, pitch * height), height) if pixels else pictures[-1])
    seen = C.CFUNCTYPE(None, C.c_void_p, C.c_uint, C.c_uint, C.c_size_t)(seen)
    core.core.retro_set_video_refresh(seen)
    session = Session(core, image)

    def after(count):
        del pictures[:-1]
        session.run(count)
        return pictures[1:]

    session.run(16)
    after(2)
    start = session.save()
    want = after(1)
    # a field drawn again, as for a frame of run-ahead: nothing is different
    session.load(start)
    again = after(6)
    assert again[0] == want[0], "drawn again, the field is woven with something else"
    want = again
    if woven:
        assert not field_alone(want[0][0], *want[0]), "the fields are the same"
    # from the other picture, and in a session that has just begun
    first = []
    for new in (False, True):
        if new:
            core.core.retro_unload_game()
            session = Session(core, image)
            session.run(2)
        else:
            assert after(20)[-1] not in want, "the pictures are the same"
        session.load(start)
        got = after(6)
        if woven:
            assert field_alone(got[0][0], *want[0]), (new, "the first picture has something else in it")
            assert got[1:] == want[1:], new
        first.append(got[0])
        assert got[2:] == want[2:], new
    assert first[0] == first[1], "the first picture depends on the one before it"
    print(title + ": passed")
    core.core.retro_unload_game()
    core.core.retro_set_video_refresh(core.callbacks[1])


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

    def totals(self):
        """What the task left in DMEM, out of a savestate."""
        state = self.save()
        start = DMEM + TOTALS
        return state[start:start + 72]

    def replay(self, name, want):
        for frame, state in enumerate(want, 1):
            self.run()
            got = self.save()
            if got != state:
                apart = [i for i in range(len(state)) if got[i] != state[i]]
                raise AssertionError(f"{name}, frame {frame}: {len(apart)} "
                                     f"bytes differ, the first at {apart[0]}")
        print(f"{name}: passed")


def rsp_task(core, kind):
    steps = field(0x20d, False)
    steps += [(0xa4001000 + 4 * i, word) for i, word in enumerate(TASK)]
    steps += [(0xa4000fc0, kind), (0xa4080000, 0), (0xa4040010, 0x5)]
    image = cartridge(steps, "E")
    reached = {}
    # (the HLE plugin takes a graphics task as a display list)
    for rsp in (b"cxd4", b"parallel") + ((b"hle",) if kind == 2 else ()):
        name = f"{rsp.decode()}, a task of type {kind}"
        core.options[b"parallel-n64-rspplugin"] = rsp
        session = Session(core, image)
        session.run(10)
        start = session.save()
        want, totals = [], []
        for _ in range(FRAMES):
            session.run()
            want.append(session.save())
            totals.append(session.totals())
        counts = [struct.unpack_from("<I", t, 64)[0] for t in totals]
        assert sorted(set(counts)) == counts, (name, counts)
        reached[rsp] = start, totals
        session.run(3)
        session.load(start)
        session.replay(f"{name}, the same session", want)
        core.core.retro_unload_game()
        session = Session(core, image)
        session.run(2)
        session.load(start)
        session.replay(f"{name}, a new session", want)
        core.core.retro_unload_game()
    for rsp in reached:
        core.options[b"parallel-n64-rspplugin"] = rsp
        for other, (start, totals) in reached.items():
            session = Session(core, image)
            session.run(2)
            session.load(start)
            for frame, want in enumerate(totals, 1):
                session.run()
                assert session.totals() == want, (rsp, other, frame)
            core.core.retro_unload_game()
    print(f"tasks of type {kind} go on with any plugin: passed")


def replay_cartridge(core, name, image, before, warm_up=2):
    """Save after so many frames, and run on again from there."""
    session = Session(core, image)
    session.run(before)
    start = session.save()
    want = []
    for _ in range(FRAMES):
        session.run()
        want.append(session.save())
    session.run(3)
    session.load(start)
    session.replay(f"{name}, the same session", want)
    core.core.retro_unload_game()
    session = Session(core, image)
    session.run(warm_up)
    session.load(start)
    session.replay(f"{name}, a new session", want)
    return session


def mapped_reads(core):
    steps = field(0x20d, False)
    steps += [(0xa0000000 | page, value) for page, value in PAGES.items()]
    session = replay_cartridge(core, "overlapping TLB entries",
                               cartridge(steps + [6 * 811092, MAPPED], "E"), 20)
    count, total = session.word(READ), session.word(READ + 4)
    assert count > 10, count
    odd = count // 2
    assert total == (0x100000 + count + odd * 0x10
                     + (count - 1 - odd) * 0x1000), (count, hex(total))
    core.core.retro_unload_game()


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

        going_on(core)
        for scale in (b"1x", b"2x"):
            core.options[b"parallel-n64-upscaling"] = scale
            set_up_once(core, scale.decode())
        del core.options[b"parallel-n64-upscaling"]
        combined(core)
        edges(core)
        interlaced(core)
        core.options[b"parallel-n64-angrylion-vioverlay"] = b"Unfiltered"
        interlaced(core, "interlaced fields, unfiltered", False)
        del core.options[b"parallel-n64-angrylion-vioverlay"]
        mapped_reads(core)
        for kind in (1, 2):
            rsp_task(core, kind)
        core.core.retro_deinit()


if __name__ == "__main__":
    main()
