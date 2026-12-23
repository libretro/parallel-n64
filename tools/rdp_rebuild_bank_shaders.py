#!/usr/bin/env python3
"""Compiles shaders of parallel-RDP's bank again, after a change to them.

The bank (shaders/slangmosh.h, shader_bank.[ch]) holds slangmosh's
binaries, and tools/rdp_no_storage_8bit_bank.py adds the builds for
devices without 8- or 16-bit storage. This compiles every variant of the
shaders named, as slangmosh.json lists them, with glslangValidator and
spirv-opt (the compiler the fallbacks are built with), puts the binaries
where the old ones were asked for, leaves every other binary as it is,
and has the fallbacks built again. A shader's new binary is written as a
small change to its old one (spirv_rebase.py).

  rdp_rebuild_bank_shaders.py            the shaders built this way so far (BUILT)
  rdp_rebuild_bank_shaders.py NAME...    those, with --uniform-buffer as they need
  rdp_rebuild_bank_shaders.py --check    the bank has what BUILT compile to: a
                                         change to one of them, or to a header
                                         it includes, without this run again
                                         fails. Used by CI.

--uniform-buffer NAME:SET:BINDING adds a uniform buffer to the resource
layouts recorded for shader NAME, for a shader that came to read one it
did not.
"""
import argparse, json, os, re, shutil, struct, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import slangmosh_to_c
import rdp_no_storage_8bit_bank as fallbacks
import spirv_rebase

# The shaders this has built, and the uniform buffers added to their
# layouts: ubershader and depth_blend keep each pixel's writer for a
# frontend's temporal upscaler (memory_interfacing.h), which depth_blend
# reads the global constants for.
BUILT = ("ubershader", "depth_blend")
BUILT_UNIFORM_BUFFERS = [("depth_blend", 2, 0)]

REQUEST = re.compile(r"((?:if \([^{]*\{\s*)?)(layout\.unserialize\(reflection_bank \+ (\d+), \d+\);\s*"
                     r"this->(\w+)(?:\[\d+\])? = device\.request_\w+\()spirv_bank \+ (\d+), (\d+)")
# a set's record in a resource layout: nine words of binding masks, the
# third the uniform buffers', then eight bytes and a count a binding
SET_UNIFORM_MASK, SET_ARRAY_SIZES = 2 * 4, 9 * 4 + 8


def compile_variant(tmp, path, defines):
    spv, opt = os.path.join(tmp, "out.spv"), os.path.join(tmp, "opt.spv")
    subprocess.run(["glslangValidator", "-V", "--target-env", "vulkan1.1", "-I" + tmp]
                   + ["-D%s=%d" % d for d in sorted(defines.items())] + ["-o", spv, os.path.join(tmp, path)],
                   check=True, stdout=subprocess.DEVNULL)
    subprocess.run(["spirv-opt", "-O", "--strip-debug", "--target-env=vulkan1.1", spv, "-o", opt], check=True)
    with open(opt, "rb") as f:
        data = f.read()
    return list(struct.unpack("<%dI" % (len(data) // 4), data))


def rebuild(src, names, uniform_buffers):
    base, _ = fallbacks.unmerge(fallbacks.parse(src))
    spec = dict((s["name"], s) for s in json.load(open(os.path.join(fallbacks.SHADERS, "slangmosh.json")))["shaders"])
    for name in names:
        if name not in spec:
            raise SystemExit("%s is not a shader of slangmosh.json" % name)
    refl = list(base["refl"])
    spirv, moved, done = [], {}, []
    tmp = tempfile.mkdtemp()
    try:
        for f in os.listdir(fallbacks.SHADERS):
            if f.endswith((".comp", ".h", ".frag", ".vert")):
                text = open(os.path.join(fallbacks.SHADERS, f)).read()
                text = re.sub(r"^(#version[^\n]*\n)", r"\1#extension GL_GOOGLE_include_directive : require\n",
                              text, count=1)
                open(os.path.join(tmp, f), "w").write(text)

        def request(m):
            name, off, size = m.group(4), int(m.group(5)), int(m.group(6))
            if name in names:
                defines = dict((v["define"], 0) for v in spec[name].get("variants", []))
                defines.update((k, int(v)) for k, v in re.findall(r'"(\w+)"\) == (\d)', m.group(1)))
                words = compile_variant(tmp, spec[name]["path"], defines)
                at = len(spirv)
                spirv.extend(words)
                done.append((name, defines, len(words)))
                for shader, s, b in uniform_buffers:
                    if shader == name:
                        record = int(m.group(3)) + 8 + 80 * s
                        refl[record + SET_UNIFORM_MASK + b // 8] |= 1 << (b % 8)
                        refl[record + SET_ARRAY_SIZES + b] = 1
            else:
                # (as it was; two requests of one binary still share it)
                if (off, size) not in moved:
                    moved[(off, size)] = len(spirv)
                    spirv.extend(base["spirv"][off:off + size // 4])
                at, words = moved[(off, size)], base["spirv"][off:off + size // 4]
            return "%s%sspirv_bank + %d, %d" % (m.group(1), m.group(2), at, 4 * len(words))

        body = REQUEST.sub(request, base["body"])
    finally:
        shutil.rmtree(tmp)
    for name, defines, words in done:
        print("%s %s: %d words" % (name, " ".join("%s=%d" % d for d in sorted(defines.items())), words))
    plain = fallbacks.emit(fallbacks.with_fallback(dict(base, body=body, refl=refl), spirv, {}))
    return fallbacks.like(src, fallbacks.build(plain))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("shaders", nargs="*")
    ap.add_argument("--uniform-buffer", action="append", default=[])
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args()
    if a.check:
        if not (shutil.which("glslangValidator") and shutil.which("spirv-opt")):
            print("glslangValidator or spirv-opt not found, the bank's shaders were not compiled again")
            return 0
        src = slangmosh_to_c.read_hpp()
        if rebuild(src, BUILT, BUILT_UNIFORM_BUFFERS) != src:
            print("the bank does not have what %s compile to: run tools/rdp_rebuild_bank_shaders.py"
                  % " and ".join(BUILT))
            return 1
        print("ok")
        return 0
    if not a.shaders:
        slangmosh_to_c.write(rebuild(slangmosh_to_c.read_hpp(), BUILT, BUILT_UNIFORM_BUFFERS))
        return 0
    buffers = []
    for u in a.uniform_buffer:
        name, s, b = u.split(":")
        buffers.append((name, int(s), int(b)))
    slangmosh_to_c.write(rebuild(slangmosh_to_c.read_hpp(), a.shaders, buffers))
    print("wrote", slangmosh_to_c.TABLES, slangmosh_to_c.BANK_H, slangmosh_to_c.BANK_C)
    return 0


if __name__ == "__main__":
    sys.exit(main())
