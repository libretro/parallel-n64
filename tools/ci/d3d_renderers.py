#!/usr/bin/env python3
"""The renderer on D3D9, on D3D11 and on D3D12 draws what it draws on Vulkan.

GLideN64, Glide64, Rice and glN64 all draw through the vkr_* renderer; on a
frontend whose driver is D3D9, D3D11 or D3D12 it runs on that device, its
SPIR-V shaders translated to shader model 3 (or 2), DXBC or DXIL. The Windows core runs the same content
under tools/lrhost_d3d11.exe or lrhost_d3d12.exe and under lrhost_vk.exe
(tools/lrhost.c built for Windows), and each presented frame must match
the Vulkan one to within one step per channel, the first frame presented
aside (what of the window nothing drew is cleared on D3D, and left as it
was on Vulkan). CI runs both under Wine, D3D11 through DXVK and D3D12
through vkd3d-proton, all on Mesa's lavapipe.

The content is gliden64_vulkan.py's: the combine modes' cartridge, the
culling cartridge with frame buffer emulation, resizing, FXAA and gamma,
the shadow map with MSAA and with N64 depth compare, and krom's ROMs. Each
D3D run is checked with every combiner through the generic shader and
with their own shaders, the krom ROMs through Glide64, Rice and glN64 too,
and the D3D renderer also with its rings shrunk to go round many times
(GLIDEN64_RING_BYTES), and under interface version 1: on D3D11 the frame
left at pixel shader slot 0 with no lock or sync index, on D3D12 the frame
handed over with no fence. Each plugin also runs once ("noswitch") under a
frontend that answers RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER as
RetroArch does with driver switching off: it names its driver and returns
false, and the core must still ask for that driver's context (it asked for
OpenGL and Vulkan only, and no content loaded). And once ("parallel") with
ParaLLEl as the RDP plugin, the default, which has no D3D11, and on D3D12
is told to keep off it (PARALLEL_N64_NO_RDP_D3D12): GLideN64 must draw in
its place, the frames GLideN64 draws. lrhost_d3d11 reports a renderer that holds the
context's lock across video_refresh or a return from retro_run, or waits
for a sync index with it: any such line fails.

On D3D12 a pipeline state not built yet is waited for
(PARALLEL_RDP_TEST_WAIT_PIPELINES), so each frame is what it is with every
pipeline built, and the ones built at creation are left to one run
("prewarm"): lavapipe keeps megabytes for each. One more run ("base") is
as a device without dynamic depth bias or copies of any row pitch draws.
And one ("garbage") has the queue of images waiting to be released a
single place long (GLIDEN64_D3D12_GARBAGE) and none kept for reuse: the
queue once waited for ever when it filled while no command list was open,
which with its 4096 places took a game's worth of textures deleted at
once, so closing content hung.
The runs of one host share a system folder, so each but the first starts
from the cache the one before handed back.

On D3D9 there is no generic shader, so none of its runs, and one interface
version. Its pixels'
centres are half a pixel off, which the vertex shader makes good in floats:
an edge that passes a centre by less than they hold may fall on its other
side, so a frame may have EDGE pixels that differ. For the same reason
lavapipe clips what is drawn at half of the first column's pixels, which
shows where they are multisampled: that column is left out then. On Wine's
own Direct3D 9 no multisampled depth buffer is resolved, so there is no
multisampling to compare (--quick has none of it). The host leaves the
device in another state after every frame ("tidy": as the core left it),
and one run ("reset") loses the device and resets it every third frame,
which fails where the core kept anything of it; the plugin starts over
then, and a game's frame may come a few later. (settles: the frame after
the reset is not compared. The depth modes' second draws are missing from
that one through DXVK on lavapipe, not on Wine's own Direct3D 9 nor when
anything is read back in between; why is not known.)

And each is drawn by a device of shader model 2 ("sm2.0"), which the host
makes of the one there is (LRHOST_D3D9_SM2): it tells of nothing better in
its capabilities, and complains of anything asked of it that such a one has
not, which fails. The frames are held to the same rules: what does not fit
the model's few instructions does not come up in this content. Some are
drawn by the two that had more of the model (2.b, 2.a), and by one without a
depth buffer that is a texture ("bare"). It has no N64 depth compare, so
the runs of that are left out. And "levels", whose texture has levels of
detail: of plain shader model 2 and 2.b a shader has no derivatives, a
sampler finds the level, and that goes by the steps down the screen too,
so there only the wall's look is compared, where those are the smaller.

  d3d_renderers.py --api 9 --core parallel_n64_libretro.dll --vk lrhost_vk.exe --d3d lrhost_d3d9.exe
  d3d_renderers.py --api 11 --core parallel_n64_libretro.dll --vk lrhost_vk.exe --d3d lrhost_d3d11.exe
  d3d_renderers.py --api 12 --core parallel_n64_libretro.dll --vk lrhost_vk.exe --d3d lrhost_d3d12.exe
                   [--wine wine] [--roms krom-roms] [--quick]
"""
import argparse, os, shlex, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_ubershader as cart  # noqa: E402
from gliden64_vulkan import culling_cartridge  # noqa: E402

BASE = ["parallel-n64-rspplugin=hle", "parallel-n64-cpucore=cached_interpreter"]
TOLERANCE = 1
EDGE = 16
LOOK = 12
ALL_SM2 = ("2.0", "2.b", "2.a")
WIDTH = 640
SMALL_RING = "65536"
FB = ["parallel-n64-gliden64-EnableFBEmulation=True"]
D3D_MODES = (("own", {}), ("generic", {"GLIDEN64_VULKAN": "generic"}))
# what every D3D12 run has: no pipeline left out while it is built, none
# built but those drawn with, and an abort at a draw whose state is not among
# those a load without GLIDEN64_D3D12_NO_PREWARM builds, which are hundreds
D3D12_ENV = {"PARALLEL_RDP_TEST_WAIT_PIPELINES": "1", "GLIDEN64_D3D12_NO_PREWARM": "1", "GLIDEN64_VULKAN_STRICT": "1"}


def run(a, host, rom, tmp, name, frames, options, env_extra):
    sysdir = os.path.join(tmp, "sys-" + os.path.basename(host))
    dump = os.path.join(tmp, name)
    os.makedirs(sysdir, exist_ok=True)
    os.makedirs(dump, exist_ok=True)
    env = dict(os.environ, LRHOST_SYSTEM_DIR=sysdir, LRHOST_DUMPDIR=dump,
               LRHOST_DUMP_FROM="1", LRHOST_DUMP_TO=str(frames))
    if host == a.d3d and a.api == 12:
        env.update(D3D12_ENV)
    for k, v in env_extra.items():
        if v is None:
            env.pop(k, None)
        else:
            env[k] = v
    args = shlex.split(a.wine) + [host, a.core, rom, str(frames)] + BASE + list(options)
    try:
        p = subprocess.run(args, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=900)
    except subprocess.TimeoutExpired:
        print("%s: did not finish (a hang)" % name)
        return None
    out = p.stdout.decode("utf-8", "replace")
    broken = [l for l in out.splitlines()
              if "with the lock" in l or "without the lock" in l or "inside a scene" in l
              or "cannot be reset" in l or "left a frame handed over" in l or "sm2 device:" in l]
    # (a renderer that refused the device of shader model 2 drew nothing on it)
    if "LRHOST_D3D9_SM2" in env_extra and ("pixel shaders made" not in out or " 0 draws" in out):
        broken.append("no draw on a device of shader model 2")
    if p.returncode != 0 or broken:
        sys.stdout.write(out[-2000:])
        print("%s: exit code %d %s" % (name, p.returncode, " ".join(broken[:1])))
        return None
    frames_out = {}
    for f in sorted(os.listdir(dump)):
        if f.endswith(".raw"):
            with open(os.path.join(dump, f), "rb") as h:
                frames_out[f] = h.read()
    return frames_out


def worst(a, b):
    if len(a) != len(b):
        return 256
    m = 0
    for i in range(len(a)):
        if i & 3 == 3:
            continue
        d = abs(a[i] - b[i])
        if d > m:
            m = d
    return m


def edges(a, b, left):
    """how many pixels are further apart than the tolerance; those of the
    first column aside, unless @left"""
    return sum(1 for i in range(0, len(a), 4)
               if (left or i % (WIDTH * 4)) and worst(a[i:i + 3], b[i:i + 3]) > TOLERANCE)


def same(a, vk, d3d, ms, part=None):
    """the worst channel, and whether the frame passes"""
    if part:
        return near(vk, d3d, part)
    w = worst(vk, d3d)
    return w, w <= TOLERANCE or (a.api == 9 and len(vk) == len(d3d) and edges(vk, d3d, not ms) <= EDGE)


def near(vk, d3d, part):
    """Whether the frames are of one look inside @part (left, top, right,
    bottom): no channel apart by more than LOOK in the mean of eight by
    eight pixels."""
    if len(vk) != len(d3d):
        return 256, False
    top = 0
    for y0 in range(part[1], part[3], 8):
        for x0 in range(part[0], part[2], 8):
            for c in range(3):
                d = 0
                for y in range(y0, y0 + 8):
                    at = (y * WIDTH + x0) * 4 + c
                    d += sum(vk[at:at + 32:4]) - sum(d3d[at:at + 32:4])
                top = max(top, abs(d) // 64)
    return top, top <= LOOK


def compare(a, name, rom, frames, plugin, options=(), modes=D3D_MODES, small=True, v1=True, prewarm=False,
            noswitch=False, garbage=False, settles=False, sm2=("2.0",), part=None):
    opts = ["parallel-n64-gfxplugin=" + plugin] + list(options)
    ms = any("MultiSampling" in o for o in options)
    failures = 0
    with tempfile.TemporaryDirectory() as tmp:
        vk = run(a, a.vk, rom, tmp, "vk", frames, opts, {})
        if not vk:
            print("FAILED: %s on Vulkan presented nothing" % name)
            return 1
        runs = [m for m in modes if a.api != 9 or m[0] != "generic"]
        if a.api == 9 and v1:
            runs.append(("tidy", {"LRHOST_D3D9_TIDY": "1"}))
            runs.append(("reset", {"LRHOST_D3D9_RESET_EVERY": "3"}))
        if small:
            runs.append(("rings", {"GLIDEN64_RING_BYTES": SMALL_RING}))
        if v1 and a.api != 9:
            runs.append(("v1", {"LRHOST_D3D%d_VERSION" % a.api: "1"}))
        if garbage and a.api == 12:
            runs.append(("garbage", {"GLIDEN64_D3D12_GARBAGE": "1"}))
        if noswitch:
            runs.append(("noswitch", {"LRHOST_DRIVER_SWITCH": "0"}))
            # ParaLLEl, the default plugin, has no D3D: GLideN64 draws for it
            # (on D3D12 where it is told not to run there itself, as it
            # does now: tools/ci/parallel_rdp_d3d12.py)
            if plugin == "gliden64":
                runs.append(("parallel", {"LRHOST_DRIVER_SWITCH": "0", "PARALLEL_N64_NO_RDP_D3D12": "1"}))
        if v1 and a.api == 12:
            runs.append(("base", {"GLIDEN64_D3D12_BASE": "1"}))
        if prewarm and a.api == 12:
            runs.append(("prewarm", {"GLIDEN64_D3D12_NO_PREWARM": "97"}))
        if a.api == 9:
            runs += [("sm" + model, {"LRHOST_D3D9_SM2": model}) for model in sm2]
            if "2.0" in sm2 and small and v1:
                runs.append(("sm2.0 rings", {"LRHOST_D3D9_SM2": "2.0", "GLIDEN64_RING_BYTES": SMALL_RING}))
                runs.append(("sm2.0 reset", {"LRHOST_D3D9_SM2": "2.0", "LRHOST_D3D9_RESET_EVERY": "3"}))
        seen = {}  # frames that are another run's to the byte are compared once

        def judged(v, d, within):
            key = (v, d, bool(within))
            if key not in seen:
                seen[key] = same(a, v, d, ms, within)
            return seen[key]

        for label, env in runs:
            d3d = run(a, a.d3d, rom, tmp, label, frames,
                      ["parallel-n64-gfxplugin=parallel"] + list(options) if label == "parallel" else opts, env)
            if d3d is None:
                print("%-12s %-8s %-11s FAILED" % (name, plugin, label))
                failures += 1
                continue
            # (a plugin that starts over presents a little later)
            late = frames // 3 if label.endswith("reset") else 0
            # (without derivatives a level of detail is what a sampler finds)
            within = part if label[:5] in ("sm2.0", "sm2.b") else None
            bad = max(0, abs(len(vk) - len(d3d)) - late)
            top = 0
            # (the first frame presented: what of the window nothing drew
            # is cleared on D3D and left as it was on Vulkan)
            for n, f in enumerate(sorted(set(vk) & set(d3d))):
                if n == 0 or (settles and label.endswith("reset") and n % 3 == 0):
                    continue
                w, ok = judged(vk[f], d3d[f], within)
                order = sorted(vk)
                for later in order[order.index(f) + 1:order.index(f) + 1 + late]:
                    if ok:
                        break
                    w, ok = judged(vk[later], d3d[f], within)
                top = max(top, w)
                if not ok:
                    bad += 1
            print("%-12s %-8s %-11s %s (%d frames, worst channel %d)" % (name, plugin, label,
                  "ok" if not bad else "DIFFERENT", len(vk), top))
            failures += 1 if bad else 0
    return failures


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--vk", required=True)
    ap.add_argument("--d3d", required=True)
    ap.add_argument("--api", type=int, choices=(9, 11, 12), default=11)
    ap.add_argument("--wine", default="wine")
    ap.add_argument("--roms", default="krom-roms")
    ap.add_argument("--quick", action="store_true")
    a = ap.parse_args()
    failures = 0
    with tempfile.TemporaryDirectory() as tmp:
        rom = os.path.join(tmp, "combiners0.z64")
        cart.cartridge(rom, 0)
        failures += compare(a, "cart0", rom, 8, "gliden64", prewarm=True, noswitch=True, sm2=ALL_SM2 + ("2.0,bare",))
        rom = os.path.join(tmp, "culling.z64")
        culling_cartridge(rom)
        failures += compare(a, "culling", rom, 8, "gliden64")
        failures += compare(a, "culling fb", rom, 8, "gliden64", FB, sm2=("2.0", "2.0,bare"))
        failures += compare(a, "culling", rom, 8, "gln64", (), (("own", {}),), small=False, v1=False)
        if not a.quick:
            culling_cartridge(rom, resize=True)
            failures += compare(a, "resize", rom, 40, "gliden64",
                                FB + ["parallel-n64-gliden64-EnableOverscan=Enabled",
                                      "parallel-n64-gliden64-EnableNativeResFactor=2"], small=False, v1=False)
            culling_cartridge(rom, gamma=True)
            failures += compare(a, "fxaa gamma", rom, 8, "gliden64", FB + ["parallel-n64-gliden64-FXAA=1"])
        # a floor and a wall whose texture has levels of detail
        culling_cartridge(rom, levels=True)
        failures += compare(a, "levels", rom, 8, "gliden64", FB + ["parallel-n64-gliden64-EnableLODEmulation=True"],
                            (("own", {}),), small=False, v1=False, sm2=ALL_SM2, part=(72, 128, 408, 248))
        culling_cartridge(rom, shadow=True)
        failures += compare(a, "shadow", rom, 8, "gliden64", FB)
        ms = ["parallel-n64-gliden64-MultiSampling=4"]
        if a.api != 9 or not a.quick:
            failures += compare(a, "shadow ms", rom, 8, "gliden64", FB + ms, (("own", {}),), small=False, v1=a.api == 9)
        # texrects that read frame buffers, the one drawn into among them
        culling_cartridge(rom, feedback=True)
        failures += compare(a, "feedback", rom, 8, "gliden64", FB, (("own", {}),), small=False, v1=False)
        if a.api != 9 or not a.quick:
            failures += compare(a, "feedback ms", rom, 8, "gliden64", FB + ms, (("own", {}),), small=False, v1=False)
        culling_cartridge(rom, shadow=True)
        for fb in ("True", "False"):
            failures += compare(a, "shadow z", rom, 8, "gliden64",
                                ["parallel-n64-gliden64-EnableFBEmulation=" + fb,
                                 "parallel-n64-gliden64-EnableN64DepthCompare=True"], (("own", {}),),
                                small=False, v1=False, sm2=())
        # each of the N64's depth modes, by slope and in order: on D3D9 by the
        # depth buffer, by copies and by a second draw
        culling_cartridge(rom, shadow=True, modes=True)
        failures += compare(a, "depth modes", rom, 8, "gliden64",
                            FB + ["parallel-n64-gliden64-EnableN64DepthCompare=True"], (("own", {}),), v1=a.api == 9, settles=True, sm2=())
        failures += compare(a, "depth off", rom, 8, "gliden64", FB, (("own", {}),), small=False, v1=False)
    for name in (cart.KROM[:1] if a.quick else cart.KROM):
        rom = cart.fetch(a.roms, name)
        failures += compare(a, name, rom, 20 if a.quick else 40, "gliden64", small=not a.quick, v1=not a.quick)
        failures += compare(a, name + " fb", rom, 20, "gliden64", FB, (("own", {}),), small=False, v1=False,
                            garbage=name == cart.KROM[0])
        for plugin in ("glide64", "rice", "gln64"):
            failures += compare(a, name, rom, 20, plugin, (), (("own", {}),), small=False, v1=False,
                                noswitch=name == cart.KROM[0])
    print("%d failed" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
