#!/usr/bin/env python3
"""The RDP's modes set a part at a time, as the microcodes do it.

G_SETOTHERMODE_H and _L clear a field of the modes and put their whole second
word over it. A cartridge built here, once as Fast3D and once as F3DEX2, fills
four boxes, each after one such command, and must show the frame that the
whole modes (G_RDPSETOTHERMODE) of the same values give:

  field     the cycle type changed, as every game does
  beside    bits beside the field set as well, in the high word
  beside L  and in the low one. Top Gear Rally's dust depends on it; Glide64,
            and Rice with F3DEX2, dropped them
  32 bits   F3DEX2 changes all of the word, which Rice did not. Fast3D shifts
            by the length's low five bits: it clears nothing, where glN64,
            GLideN64 and Glide64 cleared it all

  othermode_parts.py --core parallel_n64_libretro.so --gl ./lrhost_gl [--vk ./lrhost_vk] [--host ./lrhost]

--host has the angrylion renderer's own microcodes draw it too.
"""
import argparse, os, struct, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_hle_dl as g  # noqa: E402

FILL = 3 << 20                         # cycle type fill; 0 is one cycle
OPAQUE, BLENDED = 0x0F0A4000, 0x00504240
BOXES = ("field", "beside", "beside L", "32 bits")
F3DEX = b"RSP Gfx ucode F3DEX         1.23 Yoshitaka Yasumoto Nintendo."
F3DEX2 = b"RSP Gfx ucode F3DEX       fifo 2.05  Yoshitaka Yasumoto 1998 Nintendo."


def modes(box, ex2):
    """the modes before the command, its (high word?, place, length, data),
    and the modes after it"""
    if box == "field":
        return (FILL, OPAQUE), (True, 20, 2, 0), (0, OPAQUE)
    if box == "beside":
        return (0, OPAQUE), (True, 4, 2, FILL), (FILL, OPAQUE)
    if box == "beside L":
        return (0, 0), (False, 0, 2, BLENDED), (0, BLENDED)
    # (the high word's top byte is the command the microcode sends the RDP)
    return (FILL, OPAQUE), (True, 0, 32, 0xEF000000), (0 if ex2 else FILL, OPAQUE)


def display_list(ex2, whole):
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
    cmd(0xEF000000 | FILL)
    cmd(0xF7000000, 0x003F003F)                                              # the background: blue
    rect(0, 0, 319, 239)
    cmd(0xE7000000)
    cmd(0xF7000000, 0xF801F801)                                              # fills: red
    cmd(0xFCFFFFFF, 0xFFFDF6FB)                                              # PRIMITIVE
    cmd(0xFA000000, 0x00FF0080)                                              # green, half there
    for k, box in enumerate(BOXES):
        before, command, after = modes(box, ex2)
        cmd(0xE7000000)
        if whole:
            cmd(0xEF000000 | after[0], after[1])
        else:
            # what there is before in parts too: Fast3D sends the RDP the
            # whole modes and does not itself go on from them
            part(True, 0, 16, before[0] & 0xFFFF)
            part(True, 16, 8, before[0] & 0xFF0000)
            part(False, 0, 16, before[1] & 0xFFFF)
            part(False, 16, 16, before[1] & 0xFFFF0000)
            part(*command)
        rect(20 + 72 * k, 100, 72 + 72 * k, 140)
    cmd(0xE9000000)
    cmd(0xDF000000 if ex2 else 0xB8000000)
    return struct.pack(">%dI" % len(c), *c)


def cartridge(path, ex2, whole, named=False):
    """@named: the commands Fast3D has, under F3DEX 1.23's name"""
    areas = {g.DL: display_list(ex2, whole)}
    if ex2:
        # (Glide64 tells F-Zero X's by its sum)
        areas[g.UCODE] = struct.pack(">I", 0x9551177B).ljust(0x1000, b"\0")
    if ex2 or named:
        areas[g.UDATA] = (b"\0" * 0x40 + (F3DEX2 if ex2 else F3DEX) + b"\0").ljust(0x800, b"\0")
    g.cartridge(path, False, "OTHER MODES", areas=areas)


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
        for ex2 in (False, True):
            for api, host, gfx in runs:
                soft = api == "software"
                roms = []
                for whole in (True, False):
                    roms.append(os.path.join(tmp, "%d%d.z64" % (ex2, whole)))
                    # (angrylion's Fast3D goes by its code, F3DEX by its name)
                    cartridge(roms[-1], ex2, whole, soft)
                options = ["parallel-n64-gln64-API=" + api, "parallel-n64-rice-API=" + api] if not soft else []
                try:
                    want, got = (g.run(os.path.abspath(host), os.path.abspath(a.core), rom, tmp,
                                       "opengl" if soft else api, gfx, "opengl" if soft else api, options=options)
                                 for rom in roms)
                except RuntimeError as e:
                    print("%-7s %-9s %-8s %s" % ("F3DEX2" if ex2 else "Fast3D", gfx, api, str(e)[:80]))
                    failed += 1
                    continue
                bad = []
                # 640 a line; angrylion's has the N64's own 240 lines
                line = 120 if soft else 240
                pixel = lambda frame, k: frame[(line * 640 + 2 * (46 + 72 * k)) * 4:][:3]
                # the whole modes' boxes must be of three looks, or nothing is shown
                if len(set(pixel(want, k) for k in range(4))) != 3:
                    bad.append("the whole modes too")
                bad += [box for k, box in enumerate(BOXES) if pixel(want, k) != pixel(got, k)]
                if not bad and want != got:
                    bad.append("elsewhere")
                print("%-7s %-9s %-8s %s" % ("F3DEX2" if ex2 else "Fast3D", gfx, api, "wrong: " + ", ".join(bad) if bad else "ok"))
                failed += bool(bad)
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
