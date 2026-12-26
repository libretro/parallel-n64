#!/usr/bin/env python3
"""ParaLLEl on a D3D12 frontend draws what it draws on Vulkan.

On a frontend whose video driver is D3D12 and gives no Vulkan, the core
runs parallel-RDP as it is, its Vulkan calls answered by the frontend's
D3D12 device (parallel-rdp/d3d12/vk_on_d3d12.c) and its shaders
translated to DXIL where a pipeline is made (spvg_dxil.c). This runs
krom's RDP tests through the Windows core under lrhost_d3d12.exe and
under lrhost_vk.exe, and every frame dumped must be the same bytes.

RDRAM is the core's own memory, imported as a buffer (a VirtualAlloc
allocation opened as a heap: nothing copied). Each ROM runs that way as a
device that shares the CPU's memory and as one that does not, whichever the
device is (PARALLEL_RDP_D3D12_UMA). Some also run with RDRAM not imported
(PARALLEL_RDP_ALLOW_EXTERNAL_HOST=0: a buffer of the device's, mapped on
the one kind of device and copied and read back through a ring on the
other, as where the import is refused), under a frontend that
names its driver and refuses to switch (RetroArch with driver switching
off), under interface version 1 (the frame handed over with no fence),
upscaled 2x with and without the super-sampled read-back, and downscaled:
by the scale pass itself, and by passes of their own as a frame the scale
pass does not take is (PARALLEL_RDP_TEST_NO_FOLD), which are scaled copies
between images, drawn on D3D12, which has no such copy. "frontend
upscaler" has the host offer a temporal upscaler (LRHOST_UPSCALER): the
frames are then drawn for it, and the motion vectors, depth and
translucency mask each frame hands it are dumped beside the frame and are
compared like it; switched off and on mid-run, which makes the renderer
again each time, over the console's memory as the game has it. The core
must have asked for the upscaler in retro_load_game: a frontend readies
none for one that did not.
A line of "[parallel-RDP on D3D12]" in a run's output is a call or a
shader the D3D12 side refused: it fails the run.

"from its pipeline cache" runs D3D12 again in the system folder of the
first run, which translated its shaders, compiled its pipelines and left
them in parallel-n64/parallel_rdp_d3d12.cache. Every session after draws the
same frames with pipelines out of that file, and one of the next few must
do so with no shader translated and no pipeline compiled (the core counts
them under PARALLEL_RDP_TEST_PIPELINE_COUNTS).

CI: under Wine, D3D12 through vkd3d-proton, both hosts on lavapipe.

  parallel_rdp_d3d12.py --core parallel_n64_libretro.dll --vk lrhost_vk.exe --d3d lrhost_d3d12.exe \\
      --wine /usr/lib/wine/wine64 [--roms krom-roms] [--rom FILE[:FRAMES]]
"""
import argparse, concurrent.futures, os, re, shlex, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import parallel_rdp_regress as regress

FRAMES = 40
EVERY = 20
ROMS = ("cube32", "zbuf16", "tlut16", "pal8", "alphacov", "rottri32")
MORE = ("zbuf16", "alphacov")
UMA = (("shared memory", {"PARALLEL_RDP_D3D12_UMA": "1"}, []), ("own memory", {"PARALLEL_RDP_D3D12_UMA": "0"}, []))
MORE_LANES = (("RDRAM not imported, shared memory",
               {"PARALLEL_RDP_ALLOW_EXTERNAL_HOST": "0", "PARALLEL_RDP_D3D12_UMA": "1"}, []),
              ("RDRAM not imported, own memory",
               {"PARALLEL_RDP_ALLOW_EXTERNAL_HOST": "0", "PARALLEL_RDP_D3D12_UMA": "0"}, []),
              ("driver not switched", {"LRHOST_DRIVER_SWITCH": "0"}, []),
              ("interface version 1", {"LRHOST_D3D12_VERSION": "1"}, []),
              ("upscaled", {}, ["parallel-n64-upscaling=2x"]),
              ("upscaled, super-sampled read-back", {},
               ["parallel-n64-upscaling=2x", "parallel-n64-parallel-rdp-super-sampled-read-back=enabled"]),
              ("downscaled", {}, ["parallel-n64-upscaling=2x", "parallel-n64-parallel-rdp-downscaling=1/2"]),
              ("downscaled by passes of their own", {"PARALLEL_RDP_TEST_NO_FOLD": "1"},
               ["parallel-n64-upscaling=4x", "parallel-n64-parallel-rdp-downscaling=1/4"]),
              ("frontend upscaler", {"LRHOST_UPSCALER": "640,480"}, []),
              ("frontend upscaler switched off and on",
               {"LRHOST_UPSCALER": "640,480", "LRHOST_UPSCALER_OFF": "8-23"}, []),
              ("from its pipeline cache", {"PARALLEL_RDP_TEST_PIPELINE_COUNTS": "1"}, []))
CACHED = "from its pipeline cache"
# what a lane sets for the renderer itself, on Vulkan as on D3D12
BOTH = ("PARALLEL_RDP_TEST_NO_FOLD", "LRHOST_UPSCALER", "LRHOST_UPSCALER_OFF")
SESSIONS = 8
COUNTS = re.compile(r"pipelines on D3D12: (\d+) shaders translated, (\d+) pipelines compiled, (\d+) out of the pipeline cache")
CACHE_FILE = os.path.join("parallel-n64", "parallel_rdp_d3d12.cache")


def run(a, host, rom, frames, out, env_extra, options, system=None):
    os.makedirs(os.path.join(out, "frames"))
    # (a picture that stays is handed to an upscaler once: each of them)
    every = 1 if "LRHOST_UPSCALER" in env_extra else EVERY
    env = dict(os.environ, LRHOST_SYSTEM_DIR=system or os.path.join(out, "system"),
               LRHOST_DUMPDIR=os.path.join(out, "frames"),
               LRHOST_DUMP_FROM=str(every), LRHOST_DUMP_TO=str(frames), LRHOST_DUMP_EVERY=str(every),
               PARALLEL_RDP_TEST_WAIT_PIPELINES="1")
    env.update(env_extra)
    # (vkd3d-proton's errors, for the one looked for below)
    env["VKD3D_DEBUG"] = "err"
    # (into a file, not a pipe: the first Wine process of a prefix starts
    # services that keep its output open for minutes after it has exited,
    # and the run would wait for them)
    try:
        with open(os.path.join(out, "log.txt"), "wb") as f:
            p = subprocess.run(shlex.split(a.wine) + [host, a.core, rom, str(frames)] + regress.OPTIONS + options,
                               env=env, stdout=f, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, timeout=a.timeout)
    except subprocess.TimeoutExpired:
        return None, "did not finish (a hang)"
    with open(os.path.join(out, "log.txt"), "rb") as f:
        log = f.read().decode("utf-8", "replace")
    if p.returncode != 0:
        return None, "exit %d" % p.returncode
    # an allocator reset before its lists had executed, which D3D12 itself
    # refuses or, without the debug layer, lets go wrong on the GPU
    if "d3d12_command_allocator_Reset" in log:
        return None, "%d command allocators reset before their lists had executed" % log.count("d3d12_command_allocator_Reset")
    if "upscaler: asked for in retro_load_game 0" in log:
        return None, "the upscaler was not asked for in retro_load_game"
    refused = [l for l in log.splitlines() if "[parallel-RDP on D3D12]" in l]
    if refused:
        return None, refused[0].strip()
    found = {}
    for name in sorted(os.listdir(os.path.join(out, "frames"))):
        if name.endswith(".raw"):
            with open(os.path.join(out, "frames", name), "rb") as f:
                found[name] = f.read()
    if len(found) < (1 if every == 1 else frames // EVERY):
        return None, "%d frames presented of %d" % (len(found), frames // EVERY)
    counts = COUNTS.search(log)
    if counts:
        found["counts"] = tuple(int(n) for n in counts.groups())
    return found, None


def cached(a, rom, frames, base, lane_env, options, first):
    """the run again where @first left its pipeline cache; what is wrong, or None"""
    system = os.path.join(base, "d3d12", "system")
    if not first.get("counts") or not first["counts"][0] or not first["counts"][1]:
        return "the first run did not count shaders and pipelines made"
    if not os.path.exists(os.path.join(system, CACHE_FILE)):
        return "the first run left no %s" % CACHE_FILE
    # (a session draws with pipelines the one before it had no use for:
    # variants it drew the general pipeline for meanwhile, built when
    # there was time. Those are new to the file, and the session after
    # has them; alphacov takes four sessions to have them all.)
    for attempt in range(1, SESSIONS + 1):
        again, err = run(a, a.d3d, rom, frames, os.path.join(base, "again%d" % attempt), lane_env, options, system)
        if err:
            return "from the cache: %s" % err
        counts = again.get("counts")
        if not counts or not counts[2]:
            return "from the cache: %s translated, compiled, out of the cache" % (counts,)
        bad = [n for n in sorted(first) if n != "counts" and first[n] != again.get(n)]
        if bad:
            return "from the cache: %s differ" % ", ".join(bad[:8])
        if not counts[0] and not counts[1]:
            return None
    return "from the cache: still %d shaders translated and %d pipelines compiled %d sessions on" % (counts[:2] + (SESSIONS,))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--vk", required=True)
    ap.add_argument("--d3d", required=True)
    ap.add_argument("--wine", default="wine")
    ap.add_argument("--roms", default="krom-roms")
    ap.add_argument("--rom", action="append", default=[])
    ap.add_argument("--only-roms", action="store_true", help="the --rom ones alone")
    ap.add_argument("--timeout", type=int, default=900)
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 1)
    a = ap.parse_args()

    cases = [] if a.only_roms else [(n, regress.fetch(a.roms, n), FRAMES, UMA + (MORE_LANES if n in MORE else ()))
                                    for n in ROMS]
    for spec in a.rom:
        path, _, frames = spec.partition(":")
        cases.append((os.path.splitext(os.path.basename(path))[0], path, int(frames or 300), UMA + MORE_LANES))

    with tempfile.TemporaryDirectory() as tmp:
        def one(case):
            name, rom, frames, lane, lane_env, options = case
            tag = "%s, %s" % (name, lane)
            base = os.path.join(tmp, name, lane.replace(" ", "_").replace(",", ""))
            vulkan, err = run(a, a.vk, rom, frames, os.path.join(base, "vk"),
                              {k: v for k, v in lane_env.items() if k in BOTH}, options)
            if err:
                return "FAIL %s: on Vulkan: %s" % (tag, err)
            d3d12, err = run(a, a.d3d, rom, frames, os.path.join(base, "d3d12"), lane_env, options)
            if err:
                return "FAIL %s: on D3D12: %s" % (tag, err)
            counts = d3d12.pop("counts", None)
            bad = [n for n in sorted(set(vulkan) | set(d3d12)) if vulkan.get(n) != d3d12.get(n)]
            if bad:
                return "FAIL %s: %s differ" % (tag, ", ".join(bad[:8]))
            if lane == CACHED:
                err = cached(a, rom, frames, base, lane_env, options, dict(d3d12, counts=counts))
                if err:
                    return "FAIL %s: %s" % (tag, err)
            return "ok   %s: %d frames the same" % (tag, len(vulkan))

        failed = 0
        work = [(n, rom, frames) + lane for n, rom, frames, lanes in cases for lane in lanes]
        with concurrent.futures.ThreadPoolExecutor(max_workers=a.jobs) as pool:
            for line in pool.map(one, work):
                print(line, flush=True)
                failed += line.startswith("FAIL")
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
