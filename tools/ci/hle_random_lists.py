#!/usr/bin/env python3
"""Random display lists through each GPU renderer, for each microcode they know by
its checksum.

What a list says of a texture's format, a load's size, the number of lights or
a sprite's image went into tables and buffers unchecked. Nothing is compared:
the core must only come to the end of each list. Under a sanitized core
(SANITIZER=address,undefined) this finds what a plain one gets away with.

A list may branch in circles, as the RSP would: such a one is let go after a
while and counted apart.

    hle_random_lists.py --core X_libretro.so [--gl ./lrhost_gl] [--vk ./lrhost_vk]
                        [--lists 4] [--from 0] [--only DKR,PD] [--plugin gln64,rice]
"""
import argparse
import os
import random
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dkr_triangles as dkr
import gliden64_hle_dl as hle

MICROCODES = {"DKR": 0x8D91244F, "JFG": 0xBDE9D1FB, "PD": 0x1C4F7869, "CBFD": 0x1B4ACE88,
              "WRUS": 0xD17906E2, "SWSE": 0x94C4C833, "T3D": 0x2BDCFC8A}
PLUGINS = ["gln64", "glide64", "rice", "gliden64"]
AT = hle.UDATA + 0x800
JUNK = 0x4000

F3D = [0x01, 0x02, 0x03, 0x04, 0x05, 0x07, 0x09, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB9, 0xBA,
       0xBB, 0xBC, 0xBD, 0xBF, 0xE4, 0xF2, 0xF3, 0xF4, 0xF5, 0xFA, 0xFB, 0xFC, 0xFD]
F3DEX2 = [0x01, 0x05, 0x06, 0x07] + list(range(0x10, 0x20)) + [0xD7, 0xD9, 0xDA, 0xDB, 0xDC, 0xE2, 0xE3]


def random_list(name, seed):
    r = random.Random("%s %d" % (name, seed))

    def pointer():
        return r.choice([AT + r.randrange(0x800) * 8, 0x7FFFF0, 0x7FFFF8, r.randrange(1 << 24) & ~7, 0xFFFFF0])

    # what the pointers lead to: random too, but for the branches, which would mostly go in circles
    junk = bytes(0 if at % 8 == 0 and b == 6 else b for at, b in enumerate(r.randbytes(JUNK)))
    words = []
    if name == "T3D":
        for _ in range(60):
            words += [r.choice([0, pointer()]), pointer(), r.choice([0, pointer()]), r.choice([0, pointer()])]
        return junk, struct.pack(">%dI" % (len(words) + 4), *(words + [0] * 4))
    words += [0xFF10013F, hle.FB, 0xED000000, 0x005003C0]
    for _ in range(900):
        op = r.choice(F3DEX2 if name == "CBFD" else F3D)
        w0 = r.randrange(1 << 24)
        if op == 0xBC:
            w0 = r.choice([2, 4, 6, 8, 0xA, 0xE, 0x10, 0x406])
        elif r.random() < 0.5:
            w0 = r.choice([0x40, 0x10040, 0x110020, 0x180000, 0x8F0000, 0x1000, 0x4008])
        words += [op << 24 | w0, r.choice([pointer(), r.randrange(1 << 32) & ~7, 0x00020406])]
    words += [0xDF000000 if name == "CBFD" else 0xB8000000, 0]
    return junk, struct.pack(">%dI" % len(words), *words)


def rom(path, name, seed):
    junk, commands = random_list(name, seed)
    ex2 = name == "CBFD"
    first = commands if name == "T3D" else struct.pack(
        ">4I", 0xDE010000 if ex2 else 0x06010000, AT + JUNK, 0xDF000000 if ex2 else 0xB8000000, 0)
    hle.cartridge(path, False, "RANDOM", control=0x3302, areas={
        hle.DL: first,
        hle.MTX: hle.matrix([[1 / 160.0, 0, 0, 0], [0, 1 / 120.0, 0, 0], [0, 0, 0.001, 0], [0, 0, 0, 1]]),
        hle.UCODE: dkr.with_crc(bytes(0x1000), MICROCODES[name]),
        hle.UDATA: bytes(0x800), AT: junk + commands})


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--gl")
    ap.add_argument("--vk")
    ap.add_argument("--lists", type=int, default=4)
    ap.add_argument("--from", type=int, default=0, dest="first")
    ap.add_argument("--only")
    ap.add_argument("--plugin")
    a = ap.parse_args()
    plugins = a.plugin.split(",") if a.plugin else PLUGINS
    ran = failed = circles = 0
    for name in a.only.split(",") if a.only else MICROCODES:
        for seed in range(a.first, a.first + a.lists):
            for api, host in (("opengl", a.gl), ("vulkan", a.vk)):
                if not host:
                    continue
                with tempfile.TemporaryDirectory() as tmp:
                    path = os.path.join(tmp, "random.z64")
                    rom(path, name, seed)
                    for plugin in plugins:
                        ran += 1
                        try:
                            hle.run(host, os.path.abspath(a.core), path, tmp, api, plugin, api)
                        except subprocess.TimeoutExpired:
                            circles += 1
                            print("timeout %s %s list %d %s" % (plugin, name, seed, api))
                        except RuntimeError as e:
                            if "presented nothing" not in str(e):
                                failed += 1
                                print("FAIL %s %s list %d %s: %s" % (plugin, name, seed, api, e))
    print("hle_random_lists: %d run, %d in circles, %d failed" % (ran, circles, failed))
    return 1 if failed or not ran else 0


if __name__ == "__main__":
    sys.exit(main())
