#!/usr/bin/env python3
"""The Metal renderer draws what the Vulkan one draws.

GLideN64, Glide64, Rice and glN64 all draw through the vkr_* renderer; a
core built with HAVE_VKR_METAL=1 has it on Metal, its SPIR-V shaders as AIR
the core makes itself. There is no Mac here: tools/lrhost_metal.c gives that
core a stand-in for Metal in software, which has air_native.py take each
library apart, check it and make it this machine's code, runs what is
committed as late as a frontend with three frames under way sees it, and
complains of what Metal's validation would: any complaint fails the run, and
so does the core waiting for the GPU where no option asks for a readback, and
a draw in a state no pipeline was built for at load (GLIDEN64_VULKAN_STRICT).
Each frame presented must match, to within one step per channel, the frame
lrhost_vk presents on Mesa's lavapipe with the same sources built for Vulkan,
the first one aside (what of the window nothing drew is cleared on Metal and
left as it was on Vulkan). A pixel further off fails the run: the stand-in
cuts a triangle at the viewport's sides where that driver does, without which
an edge lies up to 1/256 of a pixel elsewhere, and a sample that near to it
changes sides (in krom's rottri32 up to six pixels of a frame).

It does not show that Apple's Metal takes the AIR, nor what only a GPU does:
its filtering's and interpolation's last bits, its speed.

The runs: every combiner with its own shader, all through the generic one,
the chunks shrunk to go round many times (GLIDEN64_RING_BYTES), a machine
without Apple's 16-bit formats, and the context destroyed and made anew in
the middle, whose own frame is not compared.

On a Mac lrhost_metal has the machine's own device, and there is no lavapipe:
--keep has the runs above leave Vulkan's pictures in a folder, and --reference
takes them from there. A GPU rounds as it likes, so --gpu lets a channel be 24
apart, and a pixel in fifty be further than that.

  metal_renderers.py --metal-core build-metal/parallel_n64_libretro.so --vk-core parallel_n64_libretro.so
                     [--metal ./lrhost_metal] [--vk ./lrhost_vk] [--roms krom-roms] [--quick] [--only NAME]
                     [--keep DIR | --reference DIR] [--gpu]
"""
import argparse, os, re, subprocess, sys, tempfile, zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_ubershader as cart  # noqa: E402
import glide64_blender  # noqa: E402
import glide64_convert  # noqa: E402
import gliden64_hle_dl as lists  # noqa: E402
from gln64_hle_dl import CARTS as LISTS  # noqa: E402
from gliden64_vulkan import culling_cartridge  # noqa: E402

BASE = ["parallel-n64-rspplugin=hle", "parallel-n64-cpucore=cached_interpreter",
        "parallel-n64-screensize=320x240"]
TOLERANCE = 1
EDGE = 0
WIDTH = 320
TIES = 0
FB = ["parallel-n64-gliden64-EnableFBEmulation=True"]
# The N64's own depth compare, which an Apple GPU draws; any other, and a
# system that does not take the shaders, has the plain depth test: what Vulkan
# draws without the option.
ZCOMPARE = ["parallel-n64-gliden64-EnableN64DepthCompare=True"]
OWN = ("own", {})
GENERIC = ("generic", {"GLIDEN64_VULKAN": "generic"})
RINGS = ("rings", {"GLIDEN64_RING_BYTES": "65536"})
RESET = ("reset", {"LRHOST_RESET_AT": "4"})
# what the undefined behaviour sanitizer says of the renderer fails the run
TURNED_DOWN = re.compile(r"Metal: .*(refused|gave up|not translated|no function|could not be made)|in this renderer's place|"
                         r"gave this renderer no context")
# (what Metal's validation says as it ends the run)
VALIDATION = re.compile(r"failed assertion|validat|MTLDebug|\bassert", re.I)
OURS = re.compile(r"MetalContext|vkr_dispatch|spv_parse|dx_quads")
AMD = ("amd", {"MTLSIM_GPU": "amd"})
NO_FETCH = ("no fetch", {"MTLSIM_NO_FETCH": "1"})
ALL = (OWN, GENERIC, RINGS)
UNVALIDATED = []  # the runs that Metal's validation ended, and that ended well without it


def run(host, core, rom, tmp, name, frames, options, env_extra):
    sysdir = os.path.join(tmp, "sys-" + os.path.basename(host))
    dump = os.path.join(tmp, name)
    os.makedirs(sysdir, exist_ok=True)
    os.makedirs(dump, exist_ok=True)
    env = dict(os.environ, LRHOST_SYSTEM_DIR=sysdir, LRHOST_DUMPDIR=dump, LRHOST_DUMP_FROM="1",
               LRHOST_DUMP_TO=str(frames), PARALLEL_RDP_TEST_WAIT_PIPELINES="1", GLIDEN64_VULKAN_STRICT="1", **env_extra)
    env.setdefault("ASAN_OPTIONS", "detect_leaks=0")  # (what a session keeps to its end is no news)
    p = subprocess.run([host, core, rom, str(frames)] + BASE + options, env=env,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=1800)
    found = [l for l in p.stdout.decode("utf-8", "replace").splitlines()
             if "AddressSanitizer" in l or ("runtime error" in l and OURS.search(l))]
    if found:
        print("\n".join(found[:20]))
        return None
    # What Metal turned down, each once, in its own words; and a core that drew
    # by other means than Metal has shown nothing of it.
    turned_down = []
    for line in p.stdout.decode("utf-8", "replace").splitlines():
        if TURNED_DOWN.search(line) and line not in turned_down:
            turned_down.append(line)
    if turned_down and "Metal" in os.path.basename(host).title() and "MTLSIM_NO_FETCH" not in env_extra:
        print("\n".join("FAIL " + l for l in turned_down))
        return None
    if p.returncode != 0:
        said = p.stdout.decode("utf-8", "replace")
        sys.stdout.write(said[-2000:])
        # (the reason is among what it said last, unless validation gave one;
        # a line that begins with FAIL is read on a run's page without the log)
        reasons = [l for l in said.splitlines() if VALIDATION.search(l) and "Validation Enabled" not in l][:6]
        for line in reasons or [l for l in said.splitlines() if l.strip()][-8:]:
            print(line if line.startswith("FAIL") else "FAIL   " + line)
        print("FAIL %s: exit code %d" % (name, p.returncode))
        if env.get("MTL_DEBUG_LAYER", "0") != "0":
            # (whether the GPU draws it, and right, is worth knowing too)
            again = run(host, core, rom, tmp, name + " unvalidated", frames, options, dict(env_extra, MTL_DEBUG_LAYER="0"))
            if again is not None:
                UNVALIDATED.append(name)
            return again
        return None
    for line in p.stdout.decode("utf-8", "replace").splitlines():
        # (a Mac that turns down shaders of its own GPU's kind: to be looked at)
        if "depth compare is not taken" in line and "MTLSIM_NO_FETCH" not in env_extra:
            print("::warning::" + line)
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


def kept(folder, name, plugin, opts):
    """where the Vulkan pictures of a run are kept"""
    said = "%s %s %08x" % (name, plugin, zlib.crc32(" ".join(opts).encode()))
    return os.path.join(folder, re.sub(r"[^A-Za-z0-9]+", "-", said))


def keep(folder, frames):
    os.makedirs(folder, exist_ok=True)
    for f, data in frames.items():
        with open(os.path.join(folder, f + ".z"), "wb") as h:
            h.write(zlib.compress(data))


def taken(folder):
    out = {}
    for f in os.listdir(folder):
        with open(os.path.join(folder, f), "rb") as h:
            out[f[:-2]] = zlib.decompress(h.read())
    return out


def compare(a, name, rom, frames, plugin, options=(), modes=(OWN,), empty=False, plain=None):
    """@plain: Vulkan's is drawn without the N64 depth compare. Not said, on a
    Mac: either, by what its GPU has."""
    if a.only and a.only not in name + " " + plugin:
        return 0
    if a.gpu and plain is None and ZCOMPARE[0] in options:
        return (compare(a, name, rom, frames, plugin, options, modes, empty, False)
                and compare(a, name, rom, frames, plugin, options, modes, empty, True))
    opts = ["parallel-n64-gfxplugin=" + plugin] + list(options)
    failures = 0
    with tempfile.TemporaryDirectory() as tmp:
        vk_opts = [o for o in opts if not plain or o not in ZCOMPARE]
        if a.reference:
            vk = taken(kept(a.reference, name, plugin, vk_opts))
        else:
            vk = run(a.vk, a.vk_core, rom, tmp, "vk", frames, vk_opts, {})
        if vk is not None and a.keep:
            keep(kept(a.keep, name, plugin, vk_opts), vk)
            if plain is None and ZCOMPARE[0] in options:  # (a Mac may need either)
                vk_opts = [o for o in opts if o not in ZCOMPARE]
                either = run(a.vk, a.vk_core, rom, tmp, "vk plain", frames, vk_opts, {})
                if either:
                    keep(kept(a.keep, name, plugin, vk_opts), either)
        if vk is None or (not vk and not empty):
            print("FAILED: %s on Vulkan presented nothing" % name)
            return 1
        for label, env in modes:
            if a.gpu and label in ("amd", "no fetch"):
                continue  # (the stand-in's)
            if label == "rings" and plugin == "glide64":
                # (it opens its vertices all at once, a quarter of the ring at most)
                env = {"GLIDEN64_RING_BYTES": "2097152"}
            mt = run(a.metal, a.metal_core, rom, tmp, label, frames, opts, env)
            if mt is None:
                print("%-14s %-8s %-8s FAILED" % (name, plugin, label))
                failures += 1
                continue
            # (a plugin that starts over presents a little later)
            late = 3 if label == "reset" else 0
            bad = max(0, abs(len(vk) - len(mt)) - late)
            top = seen = most = 0
            order = sorted(vk)
            for n, f in enumerate(order):
                if n == 0 or f not in mt or (late and n in range(3, 8)):
                    continue
                w, far = min(worst(vk[g], mt[f]) for g in order[n:n + 1 + late])
                top = max(top, far)
                most = max(most, w)
                seen += 1
                bad += w > EDGE
            # a run that compared nothing shows nothing, unless Vulkan's has no picture either
            bad += not seen and not empty
            if UNVALIDATED:
                del UNVALIDATED[:]
                bad += 1
                print("FAIL %s %s %s: Metal's validation ended it; what follows is without" % (name, plugin, label))
            print("%-14s %-8s %-8s %s (%d frames, worst channel %d, %d pixels)" % (name, plugin, label,
                  "DIFFERENT" if bad else "ok" if seen else "no picture on either", seen, top, most), flush=True)
            failures += 1 if bad else 0
    return failures


def software(a):
    """Angrylion's picture is the CPU's, whether the frontend has a Metal
    context to give or not; and a GPU renderer's is not the CPU's."""
    failures = 0
    rom = cart.fetch(a.roms, "rottri32")
    with tempfile.TemporaryDirectory() as tmp:
        shown = [run(a.metal, a.metal_core, rom, tmp, name, 12, ["parallel-n64-gfxplugin=" + plugin], env)
                 for name, plugin, env in (("with", "angrylion", {}), ("without", "angrylion", {"LRHOST_NO_METAL": "1"}),
                                           ("gpu", "gliden64", {}))]
        ok = all(shown) and shown[0] == shown[1] != shown[2] and any(any(f[:-4]) for f in shown[0].values())
        print("%-14s %-8s %s" % ("software", "angrylion", "ok" if ok else "DIFFERENT"), flush=True)
        failures += not ok
    return failures


def refused(a):
    """A Metal that takes none of the shaders: every plugin runs on, without
    a picture, and says why."""
    failures = 0
    rom = cart.fetch(a.roms, "rottri32")
    with tempfile.TemporaryDirectory() as tmp:
        for plugin in ("gliden64", "glide64", "rice", "gln64"):
            env = dict(os.environ, LRHOST_SYSTEM_DIR=tmp, MTLSIM_REFUSE="1")
            # (as in run(): and a host that ends over a leak loses what it said last)
            env.setdefault("ASAN_OPTIONS", "detect_leaks=0")
            p = subprocess.run([a.metal, a.metal_core, rom, "8", "parallel-n64-gfxplugin=" + plugin] + BASE, env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            ok = b"frames: 0 presented" in p.stdout and b"Metal: the renderer could not be made" in p.stdout
            print("%-14s %-8s %s" % ("refused", plugin, "ok" if ok else "FAILED: exit code %d" % p.returncode), flush=True)
            failures += not ok
    return failures


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--metal-core", required=True)
    ap.add_argument("--vk-core")
    ap.add_argument("--metal", default="./lrhost_metal")
    ap.add_argument("--vk", default="./lrhost_vk")
    ap.add_argument("--roms", default="krom-roms")
    ap.add_argument("--quick", action="store_true")
    ap.add_argument("--only", help="the runs whose name and plugin have this in them")
    ap.add_argument("--keep", help="leave Vulkan's pictures in this folder")
    ap.add_argument("--reference", help="take Vulkan's pictures from this folder")
    ap.add_argument("--gpu", action="store_true", help="a real GPU's rounding is let pass")
    a = ap.parse_args()
    if not a.vk_core and not a.reference:
        ap.error("--vk-core or --reference")
    if a.gpu:
        global TOLERANCE, EDGE, TIES
        TOLERANCE, EDGE, TIES = 24, 320 * 240 // 50, 320 * 240 // 50
    for k in ("metal_core", "vk_core", "metal", "vk"):
        if getattr(a, k):
            setattr(a, k, os.path.abspath(getattr(a, k)))
    failures = 0
    if a.gpu and subprocess.run([a.metal, "", "", "0"], stderr=subprocess.DEVNULL).returncode == 77:
        print("there is no Metal device here: nothing was drawn")
        return 77
    if not a.only or a.only == "software":
        failures += software(a)
        if not a.gpu:
            failures += refused(a)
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
                                ["parallel-n64-gliden64-EnableFBEmulation=" + fb] + ZCOMPARE, ALL)
            failures += compare(a, "shadow z", rom, 8, "gliden64",
                                ["parallel-n64-gliden64-EnableFBEmulation=" + fb] + ZCOMPARE, (AMD, NO_FETCH), plain=True)
        # texrects that read frame buffers, the one drawn into among them
        culling_cartridge(rom, feedback=True)
        failures += compare(a, "feedback", rom, 8, "gliden64", FB, (OWN, RINGS))
        culling_cartridge(rom, shadow=True, modes=True)
        failures += compare(a, "depth modes", rom, 8, "gliden64", FB + ZCOMPARE, ALL)
        failures += compare(a, "depth modes", rom, 8, "gliden64", FB + ZCOMPARE, (AMD,), plain=True)
        failures += compare(a, "depth off", rom, 8, "gliden64", FB)
        culling_cartridge(rom, shadow=True)
        failures += compare(a, "msaa", rom, 8, "gliden64", FB + ["parallel-n64-gliden64-MultiSampling=4"], (OWN, GENERIC))
        # display lists as a game hands them over, which all four draw
        for name, kw in ([LISTS[0], LISTS[-1]] if a.quick else LISTS):
            kw = dict(kw)
            toggle = kw.pop("toggle", False)
            lists.cartridge(rom, toggle, "METAL " + name.upper(), **kw)
            for plugin in ("gliden64", "glide64", "rice", "gln64"):
                failures += compare(a, "list " + name, rom, 12, plugin, (), ALL + (RESET, AMD) if name == "plain" else (OWN, GENERIC))
            failures += compare(a, "list %s z" % name, rom, 12, "gliden64", FB + ZCOMPARE, (OWN, GENERIC))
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
            failures += compare(a, name, rom, 16, plugin, (), (OWN, RINGS, RESET, AMD), empty=plugin in ("glide64", "gln64"))
        failures += compare(a, name + " fb", rom, 16, "gliden64", FB, (OWN, GENERIC))
        failures += compare(a, name + " z", rom, 16, "gliden64", FB + ZCOMPARE)
        failures += compare(a, name + " msaa", rom, 16, "gliden64", FB + ["parallel-n64-gliden64-MultiSampling=4"])
    print("%d failed" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
