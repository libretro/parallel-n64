#!/usr/bin/env python3
"""The Switch's renderer draws what the Vulkan one draws.

GLideN64, Glide64, Rice and glN64 all draw through the vkr_* renderer; a
core built with HAVE_DEKO3D=1 has it on deko3d, its SPIR-V shaders as
Maxwell machine code. There is no Switch here: tools/lrhost_deko3d.c gives
that core a deko3d in software, which runs the machine code for every vertex
and pixel, runs what is submitted late, and complains of a missing barrier
or of a use deko3d's debug build refuses: any complaint fails the run.
Each frame presented must match, to within one step per channel, the frame
lrhost_vk presents on Mesa's lavapipe with the same sources built for Vulkan,
the first one aside (what of the window nothing drew is cleared on deko3d
and left as it was on Vulkan). The window's rows go the other way up, so
where an edge or a texel's border runs through the middle of a pixel exactly,
the pixel can fall on its other side: one that has its neighbour's colour is
let pass, up to a hundredth of the picture (TIES), and EDGE others.

It does not show what only the GPU does: its filtering's and
interpolation's last bits, compressed depth, its speed.

The runs: every combiner with its own shader, all through the generic one,
the ring shrunk to go round many times (GLIDEN64_RING_BYTES), and the
context destroyed and made anew in the middle, whose own frame is not
compared.

The display lists' runs also fail where draws were made to wait for the ones
before them more than WAITS times a frame: every draw with a depth image it
neither tested nor wrote once did, hundreds a frame in a 2D game.

  deko3d_renderers.py --deko3d-core build-deko3d/parallel_n64_libretro.so --vk-core parallel_n64_libretro.so
                      [--deko3d ./lrhost_deko3d] [--vk ./lrhost_vk] [--roms krom-roms] [--quick]
"""
import argparse, os, re, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_ubershader as cart  # noqa: E402
import glide64_blender  # noqa: E402
import glide64_convert  # noqa: E402
import gliden64_hle_dl as lists  # noqa: E402
from gln64_hle_dl import CARTS as LISTS  # noqa: E402
from gliden64_vulkan import culling_cartridge  # noqa: E402

BASE = ["parallel-n64-rspplugin=hle", "parallel-n64-cpucore=cached_interpreter",
        "parallel-n64-screensize=320x240"]  # (a pixel takes hundreds of instructions, each interpreted)
TOLERANCE = 1
EDGE = 16
WAITS = 3
WIDTH = 320
TIES = 320 * 240 // 100
FB = ["parallel-n64-gliden64-EnableFBEmulation=True"]
ZCOMPARE = ["parallel-n64-gliden64-EnableN64DepthCompare=True"]
OWN = ("own", {})
GENERIC = ("generic", {"GLIDEN64_VULKAN": "generic"})
RINGS = ("rings", {"GLIDEN64_RING_BYTES": "65536"})
RESET = ("reset", {"LRHOST_RESET_AT": "4"})
ALL = (OWN, GENERIC, RINGS)


def run(host, core, rom, tmp, name, frames, options, env_extra, waits=None):
    """the frames presented; @waits, a list, has how many waits there were added"""
    sysdir = os.path.join(tmp, "sys-" + os.path.basename(host))
    dump = os.path.join(tmp, name)
    os.makedirs(sysdir, exist_ok=True)
    os.makedirs(dump, exist_ok=True)
    env = dict(os.environ, LRHOST_SYSTEM_DIR=sysdir, LRHOST_DUMPDIR=dump, LRHOST_DUMP_FROM="1",
               LRHOST_DUMP_TO=str(frames), PARALLEL_RDP_TEST_WAIT_PIPELINES="1", **env_extra)
    p = subprocess.run([host, core, rom, str(frames)] + BASE + options, env=env,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=1800)
    if p.returncode != 0:
        sys.stdout.write(p.stdout.decode("utf-8", "replace")[-2000:])
        print("%s: exit code %d" % (name, p.returncode))
        return None
    if waits is not None:
        waits += [int(n) for n in re.findall(rb"^waits between draws: (\d+)", p.stdout, re.M)]
    out = {}
    for f in sorted(os.listdir(dump)):
        if f.endswith(".raw"):
            with open(os.path.join(dump, f), "rb") as h:
                out[f] = h.read()
    return out


def worst(a, b):
    """how many pixels are further apart than the tolerance, alpha aside, and
    the furthest two channels are. One that is what @a has right beside it is
    not counted, while they are few (TIES)."""
    if len(a) != len(b):
        return len(a), 256
    if a == b:
        return 0, 0
    apart = list(map(max, *(map(abs, map(int.__sub__, a[c::4], b[c::4])) for c in range(3))))
    off = [i for i, v in enumerate(apart) if v > TOLERANCE]
    if len(off) <= TIES:
        def beside(i):
            return any(0 <= k < len(apart) and max(abs(a[4 * k + c] - b[4 * i + c]) for c in range(3)) <= TOLERANCE
                       for k in (i - 1, i + 1, i - WIDTH, i + WIDTH))
        off = [i for i in off if not beside(i)]
    return len(off), max(apart)


def compare(a, name, rom, frames, plugin, options=(), modes=(OWN,), empty=False, waits=False):
    opts = ["parallel-n64-gfxplugin=" + plugin] + list(options)
    failures = 0
    with tempfile.TemporaryDirectory() as tmp:
        vk = run(a.vk, a.vk_core, rom, tmp, "vk", frames, opts, {})
        if vk is None or (not vk and not empty):
            print("FAILED: %s on Vulkan presented nothing" % name)
            return 1
        for label, env in modes:
            if label == "rings" and plugin == "glide64":
                # (it opens its vertices all at once, a quarter of the ring at most)
                env = {"GLIDEN64_RING_BYTES": "2097152"}
            waited = []
            dk = run(a.deko3d, a.deko3d_core, rom, tmp, label, frames, opts, env, waited)
            if dk is None:
                print("%-14s %-8s %-8s FAILED" % (name, plugin, label))
                failures += 1
                continue
            # (a plugin that starts over presents a little later)
            late = 3 if label == "reset" else 0
            bad = max(0, abs(len(vk) - len(dk)) - late)
            top = seen = most = 0
            order = sorted(vk)
            for n, f in enumerate(order):
                if n == 0 or f not in dk or (late and n in range(3, 8)):
                    continue
                w, far = min(worst(vk[g], dk[f]) for g in order[n:n + 1 + late])
                top = max(top, far)
                most = max(most, w)
                seen += 1
                bad += w > EDGE
            if waits and (not waited or waited[0] > WAITS * frames):
                print("%-14s %-8s %-8s draws waited %s times in %d frames" % (name, plugin, label, waited, frames))
                bad += 1
            # a run that compared nothing shows nothing, unless Vulkan's has no picture either
            bad += not seen and not empty
            print("%-14s %-8s %-8s %s (%d frames, worst channel %d, %d pixels)" % (name, plugin, label,
                  "DIFFERENT" if bad else "ok" if seen else "no picture on either", seen, top, most), flush=True)
            failures += 1 if bad else 0
    return failures


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--deko3d-core", required=True)
    ap.add_argument("--vk-core", required=True)
    ap.add_argument("--deko3d", default="./lrhost_deko3d")
    ap.add_argument("--vk", default="./lrhost_vk")
    ap.add_argument("--roms", default="krom-roms")
    ap.add_argument("--quick", action="store_true")
    a = ap.parse_args()
    for k in ("deko3d_core", "vk_core", "deko3d", "vk"):
        setattr(a, k, os.path.abspath(getattr(a, k)))
    failures = 0
    with tempfile.TemporaryDirectory() as tmp:
        for bank in range(1 if a.quick else 3):
            rom = os.path.join(tmp, "combiners%d.z64" % bank)
            cart.cartridge(rom, bank)
            failures += compare(a, "cart%d" % bank, rom, 8, "gliden64", (), ALL if bank == 0 else (OWN, GENERIC))
        rom = os.path.join(tmp, "culling.z64")
        culling_cartridge(rom)
        failures += compare(a, "culling", rom, 8, "gliden64", (), ALL)
        failures += compare(a, "culling fb", rom, 8, "gliden64", FB, ALL)
        # (display lists sent straight to the RDP: it presents nothing)
        failures += compare(a, "culling", rom, 8, "gln64", empty=True)
        culling_cartridge(rom, resize=True)
        failures += compare(a, "resize", rom, 40, "gliden64", FB + ["parallel-n64-gliden64-EnableOverscan=Enabled",
                            "parallel-n64-gliden64-EnableNativeResFactor=2"])
        culling_cartridge(rom, gamma=True)
        failures += compare(a, "fxaa gamma", rom, 8, "gliden64", FB + ["parallel-n64-gliden64-FXAA=1"], (OWN, GENERIC))
        culling_cartridge(rom, shadow=True)
        failures += compare(a, "shadow", rom, 8, "gliden64", FB, ALL)
        for fb in ("True", "False"):
            failures += compare(a, "shadow z", rom, 8, "gliden64",
                                ["parallel-n64-gliden64-EnableFBEmulation=" + fb] + ZCOMPARE, (OWN, GENERIC))
        # texrects that read frame buffers, the one drawn into among them
        culling_cartridge(rom, feedback=True)
        failures += compare(a, "feedback", rom, 8, "gliden64", FB, (OWN, RINGS))
        culling_cartridge(rom, shadow=True, modes=True)
        failures += compare(a, "depth modes", rom, 8, "gliden64", FB + ZCOMPARE, (OWN, GENERIC))
        failures += compare(a, "depth off", rom, 8, "gliden64", FB)
        # display lists as a game hands them over, which all four draw
        for name, kw in ([LISTS[0], LISTS[-1]] if a.quick else LISTS):
            kw = dict(kw)
            toggle = kw.pop("toggle", False)
            lists.cartridge(rom, toggle, "DEKO3D " + name.upper(), **kw)
            for plugin in ("gliden64", "glide64", "rice", "gln64"):
                failures += compare(a, "list " + name, rom, 12, plugin, (),
                                    ALL + (RESET,) if name == "plain" else (OWN, GENERIC), waits=True)
        # Glide64's blend modes, and texels converted
        glide64_blender.cartridge(rom)
        failures += compare(a, "blender", rom, 8, "glide64", (), (OWN, GENERIC))
        glide64_convert.cartridge(rom, b"GLIDE64 CONVERT",
                                  glide64_convert.rdp_list(glide64_convert.LIST + 4 * len(glide64_convert.rdp_list(0))),
                                  glide64_convert.texture())
        failures += compare(a, "convert", rom, 8, "glide64", (), (OWN, GENERIC))
    for name in (cart.KROM[:1] if a.quick else cart.KROM):
        rom = cart.fetch(a.roms, name)
        for plugin in ("gliden64", "glide64", "rice", "gln64"):
            failures += compare(a, name, rom, 16, plugin, (), (OWN, RINGS, RESET), empty=plugin in ("glide64", "gln64"))
        failures += compare(a, name + " fb", rom, 16, "gliden64", FB, (OWN, GENERIC))
    print("%d failed" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
