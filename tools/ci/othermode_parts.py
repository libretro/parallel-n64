#!/usr/bin/env python3
"""The RDP's modes set a part at a time, as the microcodes do it.

G_SETOTHERMODE_H and _L clear a field of the modes and put their whole second
word over it. A cartridge built here, for each family of microcodes, fills
boxes, each after one such command, and must show the frame that the whole
modes (G_RDPSETOTHERMODE) of the same values give:

  (all)     the background is filled in the modes a list starts with: but for
            S2DEX 1.x's, those the microcode's data has, sent with the first
            such command. The plugins had what the last list left there
  start     the first after the whole modes. Fast3D and F3DEX 1.x go on from
            a copy of their own, which those do not set; the others from them
  whole     one after the whole modes: Fast3D and F3DEX 1.x bring back those
            of their copy, and all four plugins went on from the whole ones
  field     the cycle type changed, as every game does
  beside    bits beside the field set as well, in the high word
  beside L  and in the low one. Top Gear Rally's dust depends on it; Glide64,
            and Rice with F3DEX2, dropped them
  32 bits   F3DEX2 and S2DEX change all of the word, which Rice did not with
            F3DEX2. Fast3D and F3DEX 1.x clear nothing, where glN64, GLideN64
            and Glide64 cleared it all

  othermode_parts.py --core parallel_n64_libretro.so --gl ./lrhost_gl [--vk ./lrhost_vk] [--host ./lrhost]

--host has the angrylion renderer's own microcodes draw it too.
"""
import argparse, os, struct, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_hle_dl as g  # noqa: E402

FILL = 3 << 20                         # cycle type fill; 0 is one cycle
OPAQUE, BLENDED = 0x0F0A4000, 0x00504240
BOXES = ("start", "whole", "field", "beside", "beside L", "32 bits")
# the microcodes: their name, the sum Glide64 tells them by (Fast3D's, Super
# Mario 64; two of its list; F-Zero X), and whether they
# keep a copy of their own
MICROCODES = {
    "Fast3D": (b"RSP SW Version: 2.0D, 04-01-96", 0x006BD77F, True),
    "F3DEX": (b"RSP Gfx ucode F3DEX         1.23 Yoshitaka Yasumoto Nintendo.", 0x8D5735B2, True),
    "S2DEX": (b"RSP Gfx ucode S2DEX  1.06 Yoshitaka Yasumoto Nintendo.", 0x74AF0A74, False),
    "F3DEX2": (b"RSP Gfx ucode F3DEX       fifo 2.05  Yoshitaka Yasumoto 1998 Nintendo.", 0x9551177B, False),
}


def modes(box, own):
    """the modes before the command (None: whatever there is), the whole
    modes set between, the command (high word?, place, length, data), and the
    modes after it"""
    if box == "start":
        return None, (0, OPAQUE), (False, 0, 2, 0), (FILL if own else 0, OPAQUE)
    if box == "whole":
        return (FILL, OPAQUE), (0, OPAQUE), (False, 0, 2, 0), (FILL if own else 0, OPAQUE)
    if box == "field":
        return (FILL, OPAQUE), None, (True, 20, 2, 0), (0, OPAQUE)
    if box == "beside":
        return (0, OPAQUE), None, (True, 4, 2, FILL), (FILL, OPAQUE)
    if box == "beside L":
        return (0, 0), None, (False, 0, 2, BLENDED), (0, BLENDED)
    # (the high word's top byte is the command the microcode sends the RDP)
    return (FILL, OPAQUE), None, (True, 0, 32, 0xEF000000), (FILL if own else 0, OPAQUE)


def display_list(kind, whole):
    ex2 = kind == "F3DEX2"
    c = []
    cmd = lambda a, b=0: c.extend((a, b))

    def part(high, place, length, data):
        if ex2:
            cmd((0xE3000000 if high else 0xE2000000) | (32 - place - length) << 8 | length - 1, data)
        else:
            cmd((0xBA000000 if high else 0xB9000000) | place << 8 | length, data)

    def rect(x0, y0, x1, y1):
        cmd(0xF6000000 | (x1 * 4) << 12 | y1 * 4, (x0 * 4) << 12 | y0 * 4)

    cmd(0xFF10013F, g.FB + 0x80000)                                          # (Glide64: a frame ends here)
    cmd(0xFF10013F, g.FB)
    cmd(0xED000000, 0x005003C0)
    cmd(0xE7000000)
    if whole or kind == "S2DEX":
        cmd(0xEF000000 | FILL, OPAQUE)
    else:
        part(False, 0, 2, 0)
    cmd(0xF7000000, 0x003F003F)                                              # the background: blue
    rect(0, 0, 319, 239)
    cmd(0xE7000000)
    cmd(0xF7000000, 0xF801F801)                                              # fills: red
    cmd(0xFCFFFFFF, 0xFFFDF6FB)                                              # PRIMITIVE
    cmd(0xFA000000, 0x00FF0080)                                              # green, half there
    for k, box in enumerate(BOXES):
        before, between, command, after = modes(box, MICROCODES[kind][2])
        cmd(0xE7000000)
        if whole:
            cmd(0xEF000000 | after[0], after[1])
        else:
            if before:
                # in parts too, for a copy to have it
                part(True, 0, 16, before[0] & 0xFFFF)
                part(True, 16, 8, before[0] & 0xFF0000)
                part(False, 0, 16, before[1] & 0xFFFF)
                part(False, 16, 16, before[1] & 0xFFFF0000)
            if between:
                cmd(0xEF000000 | between[0], between[1])
            part(*command)
        rect(16 + 48 * k, 100, 48 + 48 * k, 140)
    # not what the next list is to start with
    part(True, 20, 2, 0)
    part(False, 0, 16, 0)
    part(False, 16, 16, 0)
    cmd(0xE9000000)
    cmd(0xDF000000 if ex2 else 0xB8000000)
    return struct.pack(">%dI" % len(c), *c)


def cartridge(path, kind, whole):
    name, total, own = MICROCODES[kind]
    data = bytearray((b"\0" * 0x40 + name + b"\0").ljust(0x800, b"\0"))
    if kind != "S2DEX":
        at = 0x118 if own else 0xC8
        data[at:at + 8] = struct.pack(">2I", 0xEF000000 | FILL, OPAQUE)
    g.cartridge(path, False, "OTHER MODES", areas={g.DL: display_list(kind, whole), g.UDATA: bytes(data),
                                                   g.UCODE: struct.pack(">I", total).ljust(0x1000, b"\0")})


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--gl", required=True)
    ap.add_argument("--vk")
    ap.add_argument("--host")
    a = ap.parse_args()
    failed = 0
    runs = [("opengl", a.gl, x) for x in ("gliden64", "glide64", "gln64", "rice")]
    runs += [("vulkan", a.vk, x) for x in ("gliden64", "glide64", "gln64", "rice") if a.vk]
    runs += [("software", a.host, "angrylion")] if a.host else []
    with tempfile.TemporaryDirectory() as tmp:
        for kind in MICROCODES:
            for api, host, gfx in runs:
                soft = api == "software"
                if soft and kind == "Fast3D":
                    continue                                                 # (it goes by its code)
                roms = []
                for whole in (True, False):
                    roms.append(os.path.join(tmp, "%s%d.z64" % (kind, whole)))
                    cartridge(roms[-1], kind, whole)
                options = ["parallel-n64-gln64-API=" + api, "parallel-n64-rice-API=" + api] if not soft else []
                try:
                    want, got = (g.run(os.path.abspath(host), os.path.abspath(a.core), rom, tmp,
                                       "opengl" if soft else api, gfx, "opengl" if soft else api, options=options)
                                 for rom in roms)
                except RuntimeError as e:
                    print("%-7s %-9s %-8s %s" % (kind, gfx, api, str(e)[:80]))
                    failed += 1
                    continue
                bad = []
                # 640 a line; angrylion's has the N64's own 240 lines
                line = 120 if soft else 240
                pixel = lambda frame, k: frame[(line * 640 + 2 * (32 + 48 * k)) * 4:][:3]
                # the whole modes' boxes must be of three looks, or nothing is shown
                if len(set(pixel(want, k) for k in range(len(BOXES)))) != 3:
                    bad.append("the whole modes too")
                bad += [box for k, box in enumerate(BOXES) if pixel(want, k) != pixel(got, k)]
                if not bad and want != got:
                    bad.append("elsewhere")
                print("%-7s %-9s %-8s %s" % (kind, gfx, api, "wrong: " + ", ".join(bad) if bad else "ok"))
                failed += bool(bad)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
