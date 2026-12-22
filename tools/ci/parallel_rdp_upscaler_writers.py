#!/usr/bin/env python3
"""parallel-RDP's motion vectors go by what each primitive wrote.

For a frontend's temporal upscaler the renderer draws each frame's
primitives again into motion vectors and depth. A primitive covers pixels
it does not write (texels its alpha cuts out, as every sprite has around
its picture), and those must keep the motion and depth of what is seen
there. The renderer therefore keeps, for each pixel, the primitive that
last wrote its colour, and the motion pass goes by it.

This builds a cartridge that hands the RDP a list of its own: a blended
triangle over the whole frame as a backdrop, a triangle moving across it and then,
over the whole frame, a rectangle that writes nothing: its alpha is
below the alpha compare's threshold on every pixel. The frame shows the
triangle moving; tools/ci/upscaler_check.py --moving then wants the motion
vectors to take each pixel that changed to where the frame before had its
colour. Drawn last and standing still, the rectangle would have every
pixel stand still. So would the backdrop, a translucent primitive and so
no pixel's writer, if it were drawn over the triangle that covers it
(Mario Kart 64's sky is such a backdrop). With --alone the backdrop and
the rectangle are left out: the cartridge itself, which must pass whatever the renderer
does about writers.

--moving excuses a pixel the translucency mask has (a blend has no one
motion), so the mask is looked at too: the backdrop's pixels have it and
the moving triangle's do not.

  parallel_rdp_upscaler_writers.py --core parallel_n64_libretro.so --host ./lrhost_vk
"""
import argparse, os, struct, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_hle_dl as hle  # noqa: E402
import gliden64_upscaler as moving  # noqa: E402
import upscaler_check  # noqa: E402


QUAD = (0xE0, 0x40, 0x20)
BACKDROP = (0x10, 0x20, 0x40)
BACK = 0x10214107  # RGBA5551 twice: fill colour
STEP = 4           # pixels a frame


def own_list():
    """The frame cleared; a triangle (0x08, the major edge on the left)
    with its corners at (40, 60), (120, 120) and (40, 180), and where the
    words its three edges begin at are; then the rectangle over the whole
    frame that writes nothing."""
    c = [0x3F000000 | (2 << 19) | (hle.WIDTH - 1), hle.FB,
         0x2D000000, ((hle.WIDTH * 4) << 12) | (hle.HEIGHT * 4),
         0x27000000, 0,
         0x2F000000 | (3 << 20), 0,                                          # fill
         0x37000000, BACK,
         0x36000000 | (((hle.WIDTH - 1) * 4) << 12) | ((hle.HEIGHT - 1) * 4), 0,
         0x27000000, 0,
         0x2F000000 | (6 << 9), 0x00504240,                                  # one cycle, blended over memory
         0x3CFFFFFF, 0xFFFDF6FB,                                             # PRIMITIVE
         0x3A000000, (BACKDROP[0] << 24) | (BACKDROP[1] << 16) | (BACKDROP[2] << 8) | 0xff]
    backdrop = len(c)
    # (over the whole frame, its slanted edges beyond the right of it: a
    # blended edge inside the frame would change with the jitter)
    c += [0x08800000 | (hle.HEIGHT * 4), ((120 * 4) << 16) | 0,
         520 << 16, -(1 << 16) & 0xffffffff, 0, 0, 400 << 16, 1 << 16,
         0x27000000, 0,
         0x2F000000 | (6 << 9), 0x0F0A0000,                                  # one cycle, not blended
         0x3CFFFFFF, 0xFFFDF6FB,                                             # PRIMITIVE
         0x3A000000, (QUAD[0] << 24) | (QUAD[1] << 16) | (QUAD[2] << 8) | 0xff,
         0x08800000 | (180 * 4), ((120 * 4) << 16) | (60 * 4)]
    edges = len(c)
    slope = (80 << 16) // 60
    c += [120 << 16, -slope & 0xffffffff, 40 << 16, 0, 40 << 16, slope,
          0x27000000, 0,
          0x39000000, 0x00000080,                                            # SETBLENDCOLOR: the threshold
          0x3A000000, 0xFFFFFF00,                                            # SETPRIMCOLOR: alpha 0
          0x2F000000 | (6 << 9), 0x0F0A0001,                                 # one cycle, alpha compare
          0x36000000 | ((hle.WIDTH * 4) << 12) | (hle.HEIGHT * 4), 0,        # the whole frame
          0x29000000, 0]
    return struct.pack(">%dI" % len(c), *c), [hle.OWN + 4 * (edges + k) for k in (0, 2, 4)], 4 * backdrop


def cartridge(path, alone=False):
    own, edges, backdrop = own_list()
    if alone:
        # (the backdrop's command and the rectangle's become ones that do nothing)
        own = own[:backdrop] + bytes(32) + own[backdrop + 32:-16] + bytes(8) + own[-8:]
    # (the frame's display list draws nothing: the frame is the list above)
    hle.cartridge(path, False, "RDP UPSCALER WRITERS", areas={hle.DL: struct.pack(">2I", 0xB8000000, 0)}, own=own,
                  step=[(e, STEP << 16) for e in edges])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--alone", action="store_true")
    a = ap.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        rom, dump, log = os.path.join(tmp, "writers.z64"), os.path.join(tmp, "dump"), os.path.join(tmp, "upscaler.log")
        os.mkdir(dump)
        cartridge(rom, a.alone)
        env = dict(os.environ, LRHOST_SYSTEM_DIR=os.path.join(tmp, "sys"), LRHOST_DUMPDIR=dump,
                   LRHOST_DUMP_FROM=str(moving.FIRST - 1), LRHOST_DUMP_TO=str(moving.LAST), LRHOST_DUMP_EVERY="1",
                   LRHOST_UPSCALER="640,480", LRHOST_UPSCALER_LOG=log)
        p = subprocess.run([os.path.abspath(a.host), os.path.abspath(a.core), rom, str(moving.FRAMES)] + hle.OPTIONS
                           + ["parallel-n64-gfxplugin=parallel"], env=env, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=300)
        if p.returncode != 0:
            sys.stdout.write(p.stdout.decode("utf-8", "replace")[-2000:])
            print("FAIL: exit %d" % p.returncode)
            return 1
        check = subprocess.run([sys.executable, upscaler_check.__file__, dump, log, str(moving.FIRST),
                                str(moving.LAST), "--moving"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        text = check.stdout.decode("utf-8", "replace").strip()
        print(text.splitlines()[-1] if text else "")
        print("a triangle under a rectangle that writes nothing keeps its motion: %s"
              % ("ok" if check.returncode == 0 else "FAIL"))
        if check.returncode != 0 or a.alone:
            return check.returncode
        width, height = upscaler_check.read_log(log)[moving.LAST]["size"]
        with open(os.path.join(dump, "%04d.raw" % moving.LAST), "rb") as f:
            colour = f.read()
        with open(os.path.join(dump, "%04d.mask.raw" % moving.LAST), "rb") as f:
            mask = f.read()
        counts = {QUAD: [0, 0], BACKDROP: [0, 0]}
        for at in range(width * height):
            of = counts.get(tuple(colour[4 * at:4 * at + 3]))
            if of:
                of[0] += 1
                of[1] += mask[at] >= 128
        (moved, moved_masked), (behind, behind_masked) = counts[QUAD], counts[BACKDROP]
        ok = moved > 1000 and behind > 1000 and moved_masked * 100 < moved and behind_masked * 100 > behind * 99
        print("the backdrop is translucent (%d of its %d pixels) and the triangle over it is not (%d of %d): %s"
              % (behind_masked, behind, moved_masked, moved, "ok" if ok else "FAIL"))
        return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
