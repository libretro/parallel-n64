#!/usr/bin/env python3
"""glN64 on Vulkan drawing a display list, as the HLE RSP hands it over.

glN64 on Vulkan (gln64Vk.c) is held to glN64 on GL, on gliden64_hle_dl.py's
cartridges (textured quads and a half-transparent one across the first's
edge, with each of their combines, IA16 texels, textures that are not
square and 16-bit texels through the palette):

  * glN64 on GL draws each of them;
  * on GL with its shared shader option on, the same frame to the byte:
    through the shared program alone (GLN64_COMBINER=uber), and as a
    first session runs, each combiner's own program linked behind it;
  * on Vulkan every channel of every pixel within a step of GL's, with
    every pipeline built at load (GLIDEN64_VULKAN_STRICT aborts a draw that
    has none): each combiner through its own program (waited for under
    lrhost), and through the shared one alone (GLIDEN64_VULKAN=generic);
  * the combiners a session met are asked for at the next one's load,
    waited for by nothing: as a frontend runs it, the shared program's
    pipelines are all there (strict "1"); a test host, which waits for
    those asked for ahead, draws every one through its own from the first
    frame (strict "own" aborts otherwise), and a first session cannot;
  * a frontend on Vulkan, which refuses OpenGL, loads glN64 with its API
    option left out or set to OpenGL, on Vulkan, drawing the frame it
    draws asked for Vulkan. Before, glN64 named in the options was not the
    plugin that loaded: another drew in its place;
  * on Vulkan under synchronization validation, no error or hazard. Before,
    a copy into an image already a copy's destination did not wait for the
    one that wrote it last;
  * its device taken away mid-game and another made, twice (context_destroy,
    the device destroyed, context_reset on a new one, as a frontend setting
    its video driver up again): the frame it draws left alone. Before, what
    glN64 let go of at the reset went to GL calls a Vulkan frontend has
    none of.

  gln64_hle_dl.py --core parallel_n64_libretro.so --gl ./lrhost_gl --vk ./lrhost_vk
"""
import argparse, os, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_hle_dl as g  # noqa: E402

CARTS = [("plain", {}), ("toggle", {"toggle": True}), ("inter", {"inter": True}), ("cull", {"cull": True}),
         ("prim", {"prim": True}), ("two", {"two": True}), ("ia", {"ia": True}),
         ("s3216", {"shape": (32, 16)}), ("s832", {"shape": (8, 32)}), ("s644", {"shape": (64, 4)}),
         ("tlut", {"shape": (32, 32), "tlut": True})]
VK_OPT = ("parallel-n64-gln64-API=vulkan",)
SHARED_OPT = ("parallel-n64-gln64-shared-shader=enabled",)


def drawn(frame):
    """the share of the frame GL drew something on (BGRA)"""
    px = len(frame) // 4
    return sum(1 for i in range(0, len(frame), 4) if max(frame[i], frame[i + 1], frame[i + 2]) >= 8) / float(px)


def same(gl, vk):
    """GL's BGRA frame and Vulkan's RGBA one: every channel within a step"""
    if len(gl) != len(vk):
        return False, "sizes %d and %d" % (len(gl), len(vk))
    worst = 0
    for i in range(0, len(gl), 4):
        worst = max(worst, abs(gl[i + 2] - vk[i]), abs(gl[i + 1] - vk[i + 1]), abs(gl[i] - vk[i + 2]))
    return worst <= 1, "%d of 255 off at most" % worst


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--gl", required=True)
    ap.add_argument("--vk", required=True)
    a = ap.parse_args()
    core, gl, vk = os.path.abspath(a.core), os.path.abspath(a.gl), os.path.abspath(a.vk)
    failures = []

    def check(ok, what):
        print("%-60s %s" % (what, "ok" if ok else "FAILED"))
        sys.stdout.flush()
        if not ok:
            failures.append(what)

    with tempfile.TemporaryDirectory() as tmp:
        for name, kw in CARTS:
            kw = dict(kw)
            toggle = kw.pop("toggle", False)
            rom = os.path.join(tmp, name + ".z64")
            g.cartridge(rom, toggle, "GLN64 " + name.upper(), **kw)
            # glN64's own programs, its shared shader option off (on by
            # default on desktop GL)
            ref = g.run(gl, core, rom, tmp, "opengl", "gln64", options=("parallel-n64-gln64-shared-shader=disabled",))
            share = drawn(ref)
            check(share > 0.05, "%s: glN64 on GL draws it (%.3f drawn)" % (name, share))
            # each a first session: no keys built at load
            for label, sysdir, env in (("shared program alone", "uber_", {"GLN64_COMBINER": "uber"}),
                                       ("own programs linked behind", "behind_", {})):
                env = dict(env, LRHOST_SYSTEM_DIR=os.path.join(tmp, sysdir + name))
                try:
                    ok = g.run(gl, core, rom, tmp, "opengl", "gln64", "opengl", env, options=SHARED_OPT) == ref
                except RuntimeError:
                    ok = False
                check(ok, "%s: on GL with the %s, the same frame" % (name, label))
            for label, env in (("", {"GLIDEN64_VULKAN_STRICT": "1"}),
                               (", shared program", {"GLIDEN64_VULKAN_STRICT": "1", "GLIDEN64_VULKAN": "generic"})):
                try:
                    ok, detail = same(ref, g.run(vk, core, rom, tmp, "opengl", "gln64", "opengl", env, options=VK_OPT))
                except RuntimeError as e:
                    ok, detail = False, str(e)
                check(ok, "%s: on Vulkan as on GL%s (%s)" % (name, label, detail))
            if name == "two":
                for label, sysdir, runs in (("the next session's own programs", "gln64_next",
                                             (("1", True, True), ("own", False, True))),
                                            ("a first session's, for contrast", "gln64_first",
                                             (("own", False, False),))):
                    ok = True
                    for mode, frontend, want in runs:
                        env = {"LRHOST_SYSTEM_DIR": os.path.join(tmp, sysdir), "GLIDEN64_VULKAN_STRICT": mode}
                        if frontend:
                            env["LRHOST_AS_FRONTEND"] = "1"
                        try:
                            g.run(vk, core, rom, tmp, "opengl", "gln64", "opengl", env, not want, options=VK_OPT)
                            ran = True
                        except RuntimeError:
                            ran = False
                        ok = ok and ran == want
                    check(ok, "two: on Vulkan, %s" % label)
            if name == "plain":
                found = g.hazards(vk, core, rom, tmp, "gln64", VK_OPT)
                if found is None:
                    print("plain: on Vulkan, validation skipped: the Khronos validation layer is not installed")
                else:
                    check(not found, "plain: on Vulkan, no validation error or hazard%s" %
                          "".join(" %s:%d" % kv for kv in sorted(found.items())))
                ok, detail = g.device_reset(vk, core, rom, tmp, "opengl", "gln64", "opengl", VK_OPT)
                check(ok, "plain: on Vulkan, a new device mid-game (%s)" % detail)
                want = g.run(vk, core, rom, tmp, "opengl", "gln64", "opengl", None, options=VK_OPT)
                for label, opt in (("its API option left out", ()),
                                   ("its API option OpenGL", ("parallel-n64-gln64-API=opengl",))):
                    try:
                        ok = g.run(vk, core, rom, tmp, "opengl", "gln64", "opengl", None, options=opt) == want
                    except RuntimeError:
                        ok = False
                    check(ok, "a Vulkan frontend, %s: glN64 on Vulkan" % label)

    print("gln64 hle dl: %s" % ("ok" if not failures else "%d FAILED" % len(failures)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
