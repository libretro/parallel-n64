#!/usr/bin/env python3
"""GLideN64: a savestate has the picture on screen, and loading one shows it.

GLideN64's pictures are in the GPU's frame buffers. A state has them only
as the colour copy put them in RDRAM. With the copy at Async (the default)
or TripleBuffer a read was written to RDRAM at the next copy, so a picture
drawn once and left on screen was not there until another was drawn: a
state made over it had the picture before. And the reads in flight when a
state was loaded were written over the RDRAM it brought.

The cartridge moves its quads and draws them one frame in sixteen. With
every setting of the copy, on GL and with --vk on Vulkan:

  - RDRAM holds the picture on screen, with run-ahead too;
  - a state loaded before, at and after a frame that draws gives the
    picture it was made over, in RDRAM and on screen, whether it was made
    long before that frame or just before, as with a rewind;
  - so does one loaded in a new session.

  gliden64_state_load.py --core parallel_n64_libretro.so --gl ./lrhost_gl [--vk ./lrhost_vk]
"""
import argparse, os, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_hle_dl as dl  # noqa: E402

EVERY = 16
STEP = 16                   # pixels the quads move by each time
OPTIONS = ["parallel-n64-gfxplugin=gliden64", "parallel-n64-rspplugin=hle",
           "parallel-n64-gliden64-EnableFBEmulation=True",
           "parallel-n64-cpucore=cached_interpreter"]


def run(host, core, rom, tmp, api, copy, frames, **env):
    """the left edge of the quads in RDRAM after @frames, and the hash of
    the picture shown last"""
    ram, log = os.path.join(tmp, "ram"), os.path.join(tmp, "log")
    for f in (ram, log):
        if os.path.exists(f):
            os.remove(f)
    p = subprocess.run([host, core, rom, str(frames)] + OPTIONS +
                       ["parallel-n64-gliden64-API=" + api,
                        "parallel-n64-gliden64-EnableCopyColorToRDRAM=" + copy],
                       env=dict(os.environ, LRHOST_SYSTEM_DIR=tmp, LRHOST_RAMDUMP=ram, LRHOST_HASHLOG=log, **env),
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=300)
    if p.returncode:
        raise RuntimeError("exit %d: %s" % (p.returncode, p.stdout.decode(errors="replace")[-400:]))
    with open(ram, "rb") as f:
        f.seek(dl.FB + 100 * dl.WIDTH * 2)
        row = f.read(dl.WIDTH * 2)
    edge = next((x for x in range(dl.WIDTH)
                 if int.from_bytes(row[(x ^ 1) * 2:(x ^ 1) * 2 + 2], "little") & 0xfffe), None)
    with open(log) as f:
        shown = f.read().split()[-1]
    return edge, shown


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--core", required=True)
    ap.add_argument("--gl", required=True)
    ap.add_argument("--vk")
    a = ap.parse_args()
    core, fails, count = os.path.abspath(a.core), 0, 0

    with tempfile.TemporaryDirectory() as tmp:
        rom, state = os.path.join(tmp, "still.z64"), os.path.join(tmp, "state")
        dl.cartridge(rom, False, "STILL PICTURE", step=(dl.MTX + 64 + 24, STEP << 16), every=EVERY)
        for api, host in [("opengl", a.gl)] + ([("vulkan", a.vk)] if a.vk else []):
            host = os.path.abspath(host)

            def check(what, got, want):
                nonlocal fails, count
                count += 1
                if got != want:
                    fails += 1
                    print("%s: %s: %s, not %s" % (api, what, got, want))

            go = lambda copy, frames, **env: run(host, core, rom, tmp, api, copy, frames, **env)
            # the frames that draw: the picture shown changes
            go("Sync", 3 * EVERY)
            with open(os.path.join(tmp, "log")) as f:
                shown = dict((int(n), h) for _, n, _, h in (line.split() for line in f))
            draws = [n + 1 for n in sorted(shown) if n > EVERY / 2 and shown[n] != shown.get(n - 1)]
            draw = draws[1]
            before, after = go("Sync", draw - 1)[0], go("Sync", draw)[0]
            check("the cartridge's pictures", (draw - draws[0], after - before), (EVERY, STEP))
            save_at = draws[0] + 1
            # the state's picture as it was drawn, or as RDRAM has it: a
            # frame buffer that RDRAM still matches is kept
            saved = {"LRHOST_SAVE": state, "LRHOST_SAVE_AT": str(save_at)}
            drawn = go("Sync", draw - 1, **saved)[1]
            native = go("Sync", 4, LRHOST_STATE=state)[1]
            pictures = (drawn, native)
            check("the pictures differ", len({drawn, native, go("Sync", draw + 4)[1]}), 3)
            for copy in ("Sync", "Async", "TripleBuffer"):
                for n in (save_at, draw + 3):
                    for ahead in ({}, {"LRHOST_RUNAHEAD": "1"}):
                        check("%s, RDRAM after %d frames%s" % (copy, n, ", with run-ahead" if ahead else ""),
                              go(copy, n, **ahead)[0], before if n < draw else after)
                # (three frames run after the load: a state made any later
                # would draw again in them)
                for made in (draw - 5, save_at):
                    saved["LRHOST_SAVE_AT"] = str(made)
                    for at in (draw - 2, draw - 1, draw, draw + 3):
                        edge, shown = go(copy, at + 4, LRHOST_LOAD_AT=str(at), **saved)
                        what = "after a load at %d of the state of %d" % (at - draw, made - draw)
                        check("%s, RDRAM %s" % (copy, what), edge, before)
                        check("%s, the picture %s" % (copy, what), shown in pictures, True)
                edge, shown = go(copy, 4, LRHOST_STATE=state)
                check("%s, RDRAM in a new session" % copy, edge, before)
                check("%s, the picture in a new session" % copy, shown, native)
    print("gliden64_state_load: %d of %d as they should" % (count - fails, count))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
