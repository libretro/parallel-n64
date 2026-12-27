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
pixel stand still. So would the backdrop, a translucent primitive, if it
were drawn over the triangle that covers it
(Mario Kart 64's sky is such a backdrop). With --alone the backdrop and
the rectangle are left out: the cartridge itself, which must pass whatever the renderer
does about writers.

--moving excuses a pixel the translucency mask has (a blend has no one
motion), so the mask is looked at too: the moving triangle's pixels have
none of it, nor have the backdrop's where it and what is behind it stand
still; where it moves over that, how much is seen of what is less of the
pixel, twice over: at an alpha of a quarter, half of the mask; where it is
all but solid, what it lets through; where it is solid, nothing.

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
ALPHAS = (0xFF, 0x40, 0xF0)  # the backdrop's
STEP = 4           # pixels a frame
SCORE = (140, 100, 180, 130)
ASIDE = (8, 16, 120, 220)  # a scene the triangle goes past the edge of


def own_list(alpha, slides=False, score=False, aside=False, faint=False):
    """The frame cleared; a triangle (0x08, the major edge on the left)
    with its corners at (40, 60), (120, 120) and (40, 180), and where the
    words its three edges begin at are; then the rectangle over the whole
    frame that writes nothing. @slides: the backdrop moves with the
    triangle. @score: the triangle writes depth, a scene, and the rectangle is
    small, and drawn. @faint: with a haze over
    all but the score. @aside: the scene ends at ASIDE, and
    so does what is cleared: nothing is drawn beside it. (To go without the
    backdrop, which would be.)"""
    clear = (ASIDE[0], ASIDE[1], ASIDE[2] - 1, ASIDE[3] - 1) if aside else (0, 0, hle.WIDTH - 1, hle.HEIGHT - 1)
    scene = [0x2D000000 | (ASIDE[0] << 14) | (ASIDE[1] << 2), (ASIDE[2] << 14) | (ASIDE[3] << 2)] if aside else [0, 0]
    c = [0x3F000000 | (2 << 19) | (hle.WIDTH - 1), hle.FB,
         0x2D000000, ((hle.WIDTH * 4) << 12) | (hle.HEIGHT * 4),
         0x27000000, 0,
         0x2F000000 | (3 << 20), 0,                                          # fill
         0x37000000, BACK,
         0x36000000 | ((clear[2] * 4) << 12) | (clear[3] * 4), ((clear[0] * 4) << 12) | (clear[1] * 4),
         0x27000000, 0,
         # (a speck of the same colour: a backdrop over a cleared screen
         # alone has nothing behind it that could move apart from it)
         0x2F000000 | (6 << 9), 0x0F0A0000,
         0x3CFFFFFF, 0xFFFDF6FB,
         0x3A000000, 0x100084FF,
         0x08800000 | (210 * 4), ((205 * 4) << 16) | (200 * 4),
         260 << 16, -(1 << 16) & 0xffffffff, 250 << 16, 0, 250 << 16, 1 << 16,
         0x27000000, 0,
         0x2F000000 | (6 << 9) | 0xF0, 0x00504240,                           # one cycle, blended over memory, no dither
         0x3CFFFFFF, 0xFFFDF6FB,                                             # PRIMITIVE
         0x3A000000, (BACKDROP[0] << 24) | (BACKDROP[1] << 16) | (BACKDROP[2] << 8) | alpha]
    backdrop = len(c)
    # (over the whole frame, its slanted edges beyond the right of it: a
    # blended edge inside the frame would change with the jitter)
    c += [0x08800000 | (hle.HEIGHT * 4), ((120 * 4) << 16) | 0,
         520 << 16, -(1 << 16) & 0xffffffff, (-200 << 16) & 0xffffffff if slides else 0, 0, 400 << 16, 1 << 16,
         0x27000000, 0] + scene + [
         0x3E000000, hle.FB + 0x40000,                                       # SETZIMG
         0x2F000000 | (6 << 9), 0x0F0A0020 if score else 0x0F0A0000,         # one cycle, not blended
         0x3CFFFFFF, 0xFFFDF6FB,                                             # PRIMITIVE
         0x3A000000, (QUAD[0] << 24) | (QUAD[1] << 16) | (QUAD[2] << 8) | 0xff,
         (0x09800000 if score else 0x08800000) | (180 * 4), ((120 * 4) << 16) | (60 * 4)]
    edges = len(c)
    slope = (80 << 16) // 60
    c += [120 << 16, -slope & 0xffffffff, 40 << 16, 0, 40 << 16, slope]
    if score:
        c += [0x40000000, 0, 0, 0,                                           # half way off
              0x27000000, 0]
        if faint:                                                            # a haze over the whole frame
            c += [0x2F000000 | (6 << 9) | 0xF0, 0x00504240, 0x3A000000, 0xFFFFFF08,
                  0x36000000 | ((hle.WIDTH * 4) << 12) | (hle.HEIGHT * 4), 0, 0x27000000, 0]
        c += [0x2F000000 | (6 << 9), 0x0F0A0000,
              0x3A000000, 0x20E020FF,
              0x36000000 | ((SCORE[2] * 4) << 12) | (SCORE[3] * 4), ((SCORE[0] * 4) << 12) | (SCORE[1] * 4)]
    else:
        c += [
          0x27000000, 0,
          0x39000000, 0x00000080,                                            # SETBLENDCOLOR: the threshold
          0x3A000000, 0xFFFFFF00,                                            # SETPRIMCOLOR: alpha 0
          0x2F000000 | (6 << 9), 0x0F0A0001,                                 # one cycle, alpha compare
          0x36000000 | ((hle.WIDTH * 4) << 12) | (hle.HEIGHT * 4), 0]        # the whole frame
    c += [0x29000000, 0]
    moves = [edges] + ([backdrop + 2] if slides else [])
    return struct.pack(">%dI" % len(c), *c), [hle.OWN + 4 * (e + k) for e in moves for k in (0, 2, 4)], 4 * backdrop


def cartridge(path, alone=False, alpha=0xFF, slides=False, score=False, every=None, aside=False, faint=False):
    own, edges, backdrop = own_list(alpha, slides, score, aside, faint)
    if alone:
        # (the backdrop's command and the rectangle's become ones that do nothing)
        own = own[:backdrop] + bytes(32) + own[backdrop + 32:-16] + bytes(8) + own[-8:]
    # (the frame's display list draws nothing: the frame is the list above)
    hle.cartridge(path, False, "RDP UPSCALER WRITERS", areas={hle.DL: struct.pack(">2I", 0xB8000000, 0)}, own=own,
                  step=[(e, STEP << 16) for e in edges], every=every)


def run(core, host, alone, alpha, slides=False, score=False, every=None, aside=False, faint=False):
    """@every: the game draws a frame in so many, and each picture is to be
    handed over once, with the inputs for what the one before was"""
    with tempfile.TemporaryDirectory() as tmp:
        rom, dump, log = os.path.join(tmp, "writers.z64"), os.path.join(tmp, "dump"), os.path.join(tmp, "upscaler.log")
        os.mkdir(dump)
        cartridge(rom, alone, alpha, slides, score, every, aside, faint)
        env = dict(os.environ, LRHOST_SYSTEM_DIR=os.path.join(tmp, "sys"), LRHOST_DUMPDIR=dump,
                   LRHOST_DUMP_FROM=str(moving.FIRST - 1), LRHOST_DUMP_TO=str(moving.LAST), LRHOST_DUMP_EVERY="1",
                   LRHOST_UPSCALER="640,480", LRHOST_UPSCALER_LOG=log)
        p = subprocess.run([os.path.abspath(host), os.path.abspath(core), rom, str(moving.FRAMES * (every or 1))] + hle.OPTIONS
                           + ["parallel-n64-gfxplugin=parallel"], env=env, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=300)
        if p.returncode != 0:
            sys.stdout.write(p.stdout.decode("utf-8", "replace")[-2000:])
            print("FAIL: exit %d" % p.returncode)
            return 1
        if aside:
            error = moving.stands_still(dump, ASIDE)
            print("black beside the scene stands still: %s" % ("FAIL (%s)" % error if error else "ok"))
            return 1 if error else 0
        if faint:
            error = moving.came_out(dump)
            print("nor under a haze what comes out from behind a score: %s" % ("FAIL (%s)" % error if error else "ok"))
            return 1 if error else 0
        if score:
            error = moving.came_out(dump)
            print("what comes out from behind a score has no history: %s" % ("FAIL (%s)" % error if error else "ok"))
            bared = moving.came_into_view(dump)
            print("what a triangle uncovers has no history: %s" % ("FAIL (%s)" % bared if bared else "ok"))
            taken = moving.beside(dump)
            print("what goes with something nearer has no history: %s" % ("FAIL (%s)" % taken if taken else "ok"))
            twice = moving.shown_once(dump) if every else None
            if every:
                print("a picture that stays is handed over once: %s" % ("FAIL (%s)" % twice if twice else "ok"))
            return 1 if error or bared or taken or twice else 0
        check = subprocess.run([sys.executable, upscaler_check.__file__, dump, log, str(moving.FIRST),
                                str(moving.LAST), "--moving"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        text = check.stdout.decode("utf-8", "replace").strip()
        print(text.splitlines()[-1] if text else "")
        print("a triangle under a rectangle that writes nothing keeps its motion: %s"
              % ("ok" if check.returncode == 0 else "FAIL"))
        if check.returncode != 0 or alone:
            return check.returncode
        width, height = upscaler_check.read_log(log)[moving.LAST]["size"]
        with open(os.path.join(dump, "%04d.raw" % moving.LAST), "rb") as f:
            colour = f.read()
        with open(os.path.join(dump, "%04d.mask.raw" % moving.LAST), "rb") as f:
            mask = f.read()
        with open(os.path.join(dump, "%04d.depth.raw" % moving.LAST), "rb") as f:
            depth = struct.unpack("<%df" % (width * height), f.read(4 * width * height))
        # (it and the cleared frame behind it standing still, one motion is right for both)
        want = min(2 * min(alpha, 255 - alpha), 230) if slides else 0
        moved = moved_masked = behind = behind_masked = 0
        # (what the VI blanks is in front of all else: an upscaler has a pixel
        # go as the nearest thing by it does, and black would go with the scene)
        blank = [depth[y * width + x] for y in range(height)
                 for x in list(range(width // 80)) + list(range(width - 3 * width // 320, width))]
        front = not any(blank)
        print("what is black beside the picture is in front of it: %s" % ("ok" if front else "FAIL"))
        for at in range(width * height):
            # (the VI blanks the sides: 4 columns of the N64's on the left, 3 on the right)
            if not width // 80 <= at % width < width - width // 80:
                continue
            if tuple(colour[4 * at:4 * at + 3]) == QUAD:
                moved += 1
                # (odd: what the backdrop's was, along the edge it moved from)
                moved_masked += mask[at] != 0 and mask[at] % 2 == 0
            else:
                behind += 1
                behind_masked += abs(mask[at] - want) <= 1
        ok = front and moved > 1000 and behind > 1000 and moved_masked * 100 < moved and behind_masked * 100 > behind * 98
        print("a %s backdrop of alpha %d has a mask of %d (%d of its %d pixels) and the triangle over it none (all but %d of %d): %s"
              % ("moving" if slides else "still", alpha, want, behind_masked, behind, moved_masked, moved, "ok" if ok else "FAIL"))
        return 0 if ok else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--alone", action="store_true")
    a = ap.parse_args()
    if a.alone:
        return run(a.core, a.host, True, ALPHAS[0])
    return max([run(a.core, a.host, False, ALPHAS[0], score=True, every=every) for every in (None, 4)]
               + [run(a.core, a.host, True, ALPHAS[0], score=True, aside=True)]
               + [run(a.core, a.host, False, ALPHAS[0], score=True, faint=True)]
               + [run(a.core, a.host, False, alpha, slides) for alpha in ALPHAS for slides in (False, True)])


if __name__ == "__main__":
    sys.exit(main())
