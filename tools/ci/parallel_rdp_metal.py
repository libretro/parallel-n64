#!/usr/bin/env python3
"""ParaLLEl on a Metal frontend draws what it draws on Vulkan.

On a frontend whose video driver is Metal and gives no Vulkan, the core runs
parallel-RDP as it is, its Vulkan calls answered by the frontend's Metal
device (parallel-rdp/metal/vk_on_metal.c) and its shaders translated to AIR
where a pipeline is made (spvg_air.c). This runs krom's RDP tests through a
core built with HAVE_VKR_METAL=1 under lrhost_metal and through one built for
Vulkan under lrhost_vk (lavapipe will do), and every frame dumped must be the
same bytes.

There is no Mac here: lrhost_metal has a stand-in for Metal in software
(tools/metal/mtlsim.h), which complains of what Metal's validation would and of
a word read past a buffer's end, and runs the dispatches of an encoder that
may run side by side the last one first, so a barrier that is missing shows.
Any complaint fails the run, and so does a line of "[parallel-RDP on Metal]", a
call or a shader that side refused. It does not show that Apple's Metal takes
the shaders (tools/test_rdp_metal.c), nor how fast any of it is.

Each ROM runs as a GPU that shares the CPU's memory and as one that does not.
Some also run with RDRAM not imported, on macOS 10.11's Metal (MTLSIM_GPU=old:
dispatches one after another), on a GPU that dispatches nothing indirectly,
upscaled with and without the super-sampled read-back, downscaled by the scale
pass and by passes of their own (scaled copies, which are drawn), with the
context destroyed and made again in the middle (whose own frame is not
compared), and once more from the shaders the first run kept, when none may be
translated again.

The scaled copies are filtered, and each may round a channel the other way
than lavapipe does: the two of that lane together, by 2.

On a Mac lrhost_metal has the machine's own device, and there is no lavapipe:
--keep has the runs above leave Vulkan's frames in a folder, and --reference
takes them from there. What the RDP draws is integers and has to be the same
there too; a GPU's filter in the video interface's scaling may not be, so --gpu
lets a channel be 2 apart, and a pixel in a hundred be further than that.

  parallel_rdp_metal.py --metal-core metal/parallel_n64_libretro.so --vk-core parallel_n64_libretro.so
                        [--metal ./lrhost_metal] [--vk ./lrhost_vk] [--roms krom-roms] [--rom FILE[:FRAMES]]
                        [--keep DIR | --reference DIR] [--gpu]
"""
import argparse, concurrent.futures, os, re, subprocess, sys, tempfile, zlib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import parallel_rdp_regress as regress

HERE = os.path.dirname(os.path.abspath(__file__))
FRAMES = 40
EVERY = 10
RESET = 15
ROMS = ("cube32", "zbuf16", "tlut16", "pal8", "alphacov", "rottri32")
MORE = ("zbuf16", "alphacov")
CACHED = "from its pipeline cache"
LANES = (("shared memory", {"PARALLEL_RDP_METAL_UMA": "1"}, []),
         ("own memory", {"PARALLEL_RDP_METAL_UMA": "0"}, []))
MORE_LANES = (("RDRAM not imported, shared memory",
               {"PARALLEL_RDP_ALLOW_EXTERNAL_HOST": "0", "PARALLEL_RDP_METAL_UMA": "1"}, []),
              ("RDRAM not imported, own memory",
               {"PARALLEL_RDP_ALLOW_EXTERNAL_HOST": "0", "PARALLEL_RDP_METAL_UMA": "0"}, []),
              ("macOS 10.11", {"MTLSIM_GPU": "old"}, []),
              ("no indirect dispatch", {"PARALLEL_RDP_METAL_INDIRECT": "0"}, []),
              ("upscaled", {}, ["parallel-n64-upscaling=2x"]),
              ("upscaled, no indirect dispatch", {"PARALLEL_RDP_METAL_INDIRECT": "0"}, ["parallel-n64-upscaling=2x"]),
              ("upscaled, super-sampled read-back", {},
               ["parallel-n64-upscaling=2x", "parallel-n64-parallel-rdp-super-sampled-read-back=enabled"]),
              ("downscaled", {}, ["parallel-n64-upscaling=2x", "parallel-n64-parallel-rdp-downscaling=1/2"]),
              ("downscaled by passes of their own", {"PARALLEL_RDP_TEST_NO_FOLD": "1"},
               ["parallel-n64-upscaling=4x", "parallel-n64-parallel-rdp-downscaling=1/4"]),
              ("context made again", {"LRHOST_RESET_AT": str(RESET)}, []),
              (CACHED, {}, []))
# what a lane sets for the renderer itself, on Vulkan as on Metal
BOTH = ("PARALLEL_RDP_TEST_NO_FOLD",)
FILTERED = "downscaled by passes of their own"
COUNTS = re.compile(r"pipelines on Metal: (\d+) shaders translated, (\d+) pipelines made, (\d+) shaders out of the pipeline cache")
SESSIONS = 8
NO_DEVICE = "there is no Metal device"


def run(a, host, core, rom, frames, out, env_extra, options, system=None):
    os.makedirs(os.path.join(out, "frames"))
    env = dict(os.environ, LRHOST_SYSTEM_DIR=system or os.path.join(out, "system"),
               LRHOST_DUMPDIR=os.path.join(out, "frames"),
               LRHOST_DUMP_FROM=str(EVERY), LRHOST_DUMP_TO=str(frames), LRHOST_DUMP_EVERY=str(EVERY),
               PARALLEL_RDP_TEST_WAIT_PIPELINES="1", PARALLEL_RDP_TEST_PIPELINE_COUNTS="1",
               # (it waits for the RDP where the game does)
               LRHOST_WAITS="1000000",
               MTLSIM_CACHE=a.cache, MTLSIM_NATIVE=os.path.join(HERE, "..", "metal", "air_native.py"))
    env.update(env_extra)
    try:
        p = subprocess.run([host, core, rom, str(frames)] + regress.OPTIONS + options, env=env, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL, timeout=a.timeout)
    except subprocess.TimeoutExpired:
        return None, "did not finish (a hang)"
    log = p.stdout.decode("utf-8", "replace")
    wrong = [l for l in log.splitlines() if "[parallel-RDP on Metal]" in l or (l.startswith("mtlsim: ") and " passes, " not in l)]
    if wrong:
        return None, wrong[0].strip()
    if p.returncode == 77:
        return None, NO_DEVICE
    if p.returncode != 0:
        return None, "exit %d: %s" % (p.returncode, " / ".join(log.splitlines()[-2:]))
    found = {}
    for name in sorted(os.listdir(os.path.join(out, "frames"))):
        if name.endswith(".raw"):
            with open(os.path.join(out, "frames", name), "rb") as f:
                found[name] = f.read()
    if len(found) < frames // EVERY:
        return None, "%d frames presented of %d" % (len(found), frames // EVERY)
    counts = COUNTS.findall(log)
    if counts:
        found["counts"] = tuple(int(n) for n in counts[-1])
    return found, None


def differ(one, other, by=0, of=0.0):
    """the frames that are not the same: a channel may be @by apart, and
    @of of the pixels further"""
    bad = []
    for n in sorted(n for n in set(one) | set(other) if n != "counts"):
        a, b = one.get(n), other.get(n)
        if a == b:
            continue
        if not a or not b or len(a) != len(b):
            bad.append("%s (of another size)" % n)
            continue
        far = {i // 4 for i in range(len(a)) if abs(a[i] - b[i]) > by}
        if len(far) > of * (len(a) // 4):
            bad.append("%s (%d pixels, by up to %d)" % (n, len(far), max(abs(x - y) for x, y in zip(a, b))))
    return bad


def reference_of(base, name, lane):
    return os.path.join(base, "%s-%s" % (name, re.sub(r"\W+", "_", lane)))


def keep(folder, frames):
    os.makedirs(folder, exist_ok=True)
    for name, data in frames.items():
        if name != "counts":
            with open(os.path.join(folder, name + ".z"), "wb") as f:
                f.write(zlib.compress(data))


def kept(folder):
    found = {}
    for name in sorted(os.listdir(folder)) if os.path.isdir(folder) else ():
        with open(os.path.join(folder, name), "rb") as f:
            found[name[:-2]] = zlib.decompress(f.read())
    return (found, None) if found else (None, "no frames in %s" % folder)


def cached(a, rom, frames, base, lane_env, options, first):
    """the run again where @first left its shaders; what is wrong, or None"""
    if not first.get("counts") or not first["counts"][0]:
        return "the first run did not count the shaders it translated"
    # (a session draws with variants the one before it had no use for)
    for attempt in range(1, SESSIONS + 1):
        again, err = run(a, a.metal, a.metal_core, rom, frames, os.path.join(base, "again%d" % attempt), lane_env, options,
                         os.path.join(base, "metal", "system"))
        if err:
            return "again: %s" % err
        bad = differ(first, again, *a.apart)
        if bad:
            return "again: %s differ" % ", ".join(bad)
        if not again["counts"][0] and again["counts"][2]:
            return None
    return "still %d shaders translated %d sessions on" % (again["counts"][0], SESSIONS)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--metal-core", required=True)
    ap.add_argument("--vk-core")
    ap.add_argument("--metal", default="./lrhost_metal")
    ap.add_argument("--vk", default="./lrhost_vk")
    ap.add_argument("--roms", default="krom-roms")
    ap.add_argument("--rom", action="append", default=[])
    ap.add_argument("--only-roms", action="store_true", help="the --rom ones alone")
    ap.add_argument("--cache", default="mtlsim-cache")
    ap.add_argument("--timeout", type=int, default=900)
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 1)
    ap.add_argument("--keep")
    ap.add_argument("--reference")
    ap.add_argument("--gpu", action="store_true")
    a = ap.parse_args()
    if not a.reference and not a.vk_core:
        ap.error("--vk-core or --reference")
    a.apart = (2, 0.01) if a.gpu else (0, 0.0)
    a.cache = os.path.abspath(a.cache)

    cases = [] if a.only_roms else [(n, regress.fetch(a.roms, n), FRAMES, LANES + (MORE_LANES if n in MORE else ()))
                                    for n in ROMS]
    for spec in a.rom:
        path, _, frames = spec.partition(":")
        cases.append((os.path.splitext(os.path.basename(path))[0], path, int(frames or 100), LANES + MORE_LANES))

    with tempfile.TemporaryDirectory() as tmp:
        def one(case):
            name, rom, frames, lane, lane_env, options = case
            tag = "%s, %s" % (name, lane)
            base = os.path.join(tmp, name, lane.replace(" ", "_").replace(",", ""))
            if a.reference:
                vulkan, err = kept(reference_of(a.reference, name, lane))
            else:
                vulkan, err = run(a, a.vk, a.vk_core, rom, frames, os.path.join(base, "vk"),
                                  {k: v for k, v in lane_env.items() if k in BOTH}, options)
            if err:
                return "FAIL %s: on Vulkan: %s" % (tag, err)
            if a.keep:
                keep(reference_of(a.keep, name, lane), vulkan)
            metal, err = run(a, a.metal, a.metal_core, rom, frames, os.path.join(base, "metal"), lane_env, options)
            if err:
                return "FAIL %s: on Metal: %s" % (tag, err)
            if not metal.get("counts"):
                return "FAIL %s: parallel-RDP did not run on Metal" % tag
            bad = differ(vulkan, metal, *(max(x, y) for x, y in zip(a.apart, (2 if lane == FILTERED else 0, 0.0))))
            if bad:
                return "FAIL %s: %s differ" % (tag, ", ".join(bad[:8]))
            if lane == CACHED:
                err = cached(a, rom, frames, base, lane_env, options, metal)
                if err:
                    return "FAIL %s: %s" % (tag, err)
            return "ok   %s: %d frames the same" % (tag, len(vulkan))

        failed = 0
        work = [(n, rom, frames) + lane for n, rom, frames, lanes in cases for lane in lanes]
        with concurrent.futures.ThreadPoolExecutor(max_workers=a.jobs) as pool:
            for line in pool.map(one, work):
                if NO_DEVICE in line:
                    print(NO_DEVICE)
                    os._exit(77)
                print(line, flush=True)
                failed += line.startswith("FAIL")
    print("%d failed" % failed)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
