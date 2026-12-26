#!/usr/bin/env python3
"""parallel-RDP's shaders, translated to D3D12 DXIL, compute what the
originals compute.

A D3D12 renderer for parallel-RDP gives the device DXIL that spvg_dxil.c
writes from the SPIR-V in the shader bank. tools/test_rdp_dxil.c shows the
DXIL is well formed; this shows it means the same. Each ROM runs twice on
Vulkan: as it is, and under tools/vk_dxil_roundtrip_layer.c, which sends
every shader of every pipeline (compute, and the video interface's vertex
and fragment shaders) through spvg_dxil.c (specialization
constants folded) and back to SPIR-V through dxil-spirv, the reader
vkd3d-proton uses, before the driver sees it. The frames must be the same
bytes.

Both runs use the shader variants D3D12 gets (no 8- or 16-bit storage, no
subgroup operations, no small integer types): with the ubershader and
with the pipelines specialized per draw state, and, on the ROMS in MORE,
upscaled 2x with and without the super-sampled read-back (the upscaled
domain's shaders), with RDRAM copied to the device instead of shared
with it (the write masks' shaders; D3D12 shares no host memory),
downscaled (the VI's folded scale pass) and for a frontend's temporal
upscaler (its colour and motion passes; the motion vectors, depth and
masks the host dumps must be the same too). Two ROMs made here from
cube16 turn on what the others leave off in the VI.

Not run: clear_write_mask (only where the device's copy of RDRAM cannot be
mapped, which lavapipe's always can) and the VI's deinterlace shaders
(the core never asks for them).

A run under the layer that translated nothing fails, as does a shader the
translator refuses (the layer aborts). --modules N fails unless N modules
went through.

  parallel_rdp_dxil.py --core ./parallel_n64_libretro.so --host ./lrhost_vk \\
      --layer ./vk_dxil_roundtrip_layer.so --tool dxil-spirv-tools/dxil-spirv
  --rom FILE[:FRAMES] adds a ROM of your own (repeatable); --only-roms
  leaves the others out.
"""
import argparse, concurrent.futures, json, os, shutil, subprocess, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import parallel_rdp_regress as regress

VARIANT = {"PARALLEL_RDP_NO_STORAGE_8BIT": "1", "PARALLEL_RDP_NO_STORAGE_16BIT": "1",
           "PARALLEL_RDP_SUBGROUP": "0", "PARALLEL_RDP_SMALL_TYPES": "0"}
LAYER = "VK_LAYER_PARALLEL_dxil_roundtrip"
EVERY = 30
FRAMES = 60
LANES = (("ubershader", {"PARALLEL_RDP_UBERSHADER": "1"}, []),
         ("specialized", {"PARALLEL_RDP_UBERSHADER": "0"}, []))
MORE_LANES = (("upscaled", {"PARALLEL_RDP_UBERSHADER": "1"}, ["parallel-n64-upscaling=2x"]),
              ("upscaled, super-sampled read-back", {"PARALLEL_RDP_UBERSHADER": "0"},
               ["parallel-n64-upscaling=2x", "parallel-n64-parallel-rdp-super-sampled-read-back=enabled"]),
              ("copied RDRAM", {"PARALLEL_RDP_UBERSHADER": "0", "PARALLEL_RDP_ALLOW_EXTERNAL_HOST": "0"}, []),
              ("downscaled", {"PARALLEL_RDP_UBERSHADER": "1"},
               ["parallel-n64-upscaling=2x", "parallel-n64-parallel-rdp-downscaling=1/2"]),
              ("frontend upscaler", {"PARALLEL_RDP_UBERSHADER": "0", "LRHOST_UPSCALER": "640,480"}, []))
MORE = ("rottri32", "zbuf16", "tlut16", "pal8", "alphacov")
# cube16 with the divot filter, gamma and its dither on (VI_STATUS 0x1e for
# 0x02): the VI's divot shader. And with each line shown twice as well
# (VI_Y_SCALE 0x200 for 0x400): its other fetch and divot shaders, which
# emulate what the VI fetches then.
regress.DERIVED["cube16divot"] = ("cube16", (("3c08000035080002ac880000", "3c0800003508001eac880000"),))
regress.DERIVED["cube16lines"] = ("cube16", (("3c08000035080002ac880000", "3c0800003508001eac880000"),
                                             ("34080400ac880034", "34080200ac880034")))


def run(args, rom, frames, out, env_extra, options):
    shutil.rmtree(out, ignore_errors=True)
    os.makedirs(os.path.join(out, "frames"))
    # (a picture that stays is handed to an upscaler once: each of them)
    every = 1 if "LRHOST_UPSCALER" in env_extra else EVERY
    env = dict(os.environ, LRHOST_SYSTEM_DIR=os.path.join(out, "system"),
               LRHOST_DUMPDIR=os.path.join(out, "frames"), LRHOST_DUMP_FROM=str(every),
               LRHOST_DUMP_TO=str(frames), LRHOST_DUMP_EVERY=str(every), **VARIANT)
    env.update(env_extra)
    try:
        p = subprocess.run([args.host, args.core, rom, str(frames)] + regress.OPTIONS + options, env=env,
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=args.timeout)
    except subprocess.TimeoutExpired:
        return None, "timed out"
    with open(os.path.join(out, "log.txt"), "wb") as f:
        f.write(p.stdout)
    if p.returncode != 0:
        tail = p.stdout.decode("utf-8", "replace").strip().splitlines()[-1:]
        return None, "exit %d (%s)" % (p.returncode, tail[0] if tail else "")
    for n in (1,) if every == 1 else range(EVERY, frames + 1, EVERY):
        if not os.path.exists(os.path.join(out, "frames", "%04d.raw" % n)):
            return None, "frame %d was not presented" % n
    # every file the host dumped: the frames, and for a frontend upscaler
    # their motion vectors, depth and masks
    found = {}
    for name in sorted(os.listdir(os.path.join(out, "frames"))):
        with open(os.path.join(out, "frames", name), "rb") as f:
            found[name] = f.read()
    return found, None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--host", required=True)
    ap.add_argument("--layer", required=True, help="vk_dxil_roundtrip_layer.so")
    ap.add_argument("--tool", required=True, help="the dxil-spirv binary")
    ap.add_argument("--roms", default="krom-roms")
    ap.add_argument("--out", default="parallel_rdp_dxil")
    ap.add_argument("--rom", action="append", default=[])
    ap.add_argument("--only-roms", action="store_true", help="the --rom ones alone")
    ap.add_argument("--timeout", type=int, default=900)
    ap.add_argument("--modules", type=int, default=0)
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 1)
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)
    with open(os.path.join(args.out, "dxil_roundtrip.json"), "w") as f:
        json.dump({"file_format_version": "1.0.0",
                   "layer": {"name": LAYER, "type": "INSTANCE", "library_path": os.path.abspath(args.layer),
                             "api_version": "1.3.0", "implementation_version": "1",
                             "description": "compute shaders to DXIL and back"}}, f)

    cases = [(name, regress.fetch(args.roms, name), FRAMES, LANES + (MORE_LANES if name in MORE else ()))
             for name in ([] if args.only_roms else list(regress.ROMS) + ["cube16divot", "cube16lines"])]
    for spec in args.rom:
        path, _, frames = spec.partition(":")
        cases.append((os.path.splitext(os.path.basename(path))[0], path, int(frames or 300), LANES + MORE_LANES))

    def one(case):
        name, rom, frames, lane, lane_env, options = case
        tag = "%s, %s" % (name, lane)
        base = os.path.join(args.out, name, lane.replace(" ", "_").replace(",", ""))
        plain, err = run(args, rom, frames, os.path.join(base, "plain"), lane_env, options)
        if err:
            return "FAIL %s: without the layer: %s" % (tag, err), []
        log = os.path.join(os.path.abspath(base), "translated.txt")
        there, err = run(args, rom, frames, os.path.join(base, "dxil"),
                         dict(lane_env, VK_INSTANCE_LAYERS=LAYER, VK_LAYER_PATH=os.path.abspath(args.out),
                              DXIL_ROUNDTRIP_TOOL=os.path.abspath(args.tool), DXIL_ROUNDTRIP_LOG=log,
                              LD_LIBRARY_PATH=os.pathsep.join(filter(None, [
                                  os.path.dirname(os.path.abspath(args.tool)),
                                  os.environ.get("LD_LIBRARY_PATH")]))), options)
        if err:
            return "FAIL %s: under the layer: %s" % (tag, err), []
        lines = open(log).read().splitlines() if os.path.exists(log) else []
        if not lines:
            return "FAIL %s: the layer translated nothing" % tag, []
        bad = [n for n in sorted(set(plain) | set(there)) if plain.get(n) != there.get(n)]
        if bad:
            return "FAIL %s: %s differ (%d shaders translated)" % (tag, ", ".join(bad[:8]), len(lines)), lines
        shutil.rmtree(base)
        return "ok   %s: %d files the same, %d shaders translated" % (tag, len(plain), len(lines)), lines

    failed = 0
    shaders = set()
    work = [(name, rom, frames) + lane for name, rom, frames, lanes in cases for lane in lanes]
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.jobs) as pool:
        for line, lines in pool.map(one, work):
            print(line, flush=True)
            failed += line.startswith("FAIL")
            shaders.update(lines)
    modules = len(set(line.split()[0] for line in shaders))
    if args.modules and modules != args.modules:
        print("FAIL %d modules ran, not %d" % (modules, args.modules))
        failed += 1
    print("%d modules went through DXIL, as %d different shaders; %d failed"
          % (modules, len(shaders), failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
