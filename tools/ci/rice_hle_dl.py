#!/usr/bin/env python3
"""Rice drawing a display list, as the HLE RSP hands it over.

Rice only draws what an F3D task gives it (krom's ROMs, straight to the
RDP, it shows nothing of), so it is held here to gliden64_hle_dl.py's
cartridges: two textured quads and a half-transparent one across the
first's edge, with each of their combines (TEXEL0 * SHADE, texturing
turned off and on again between them, TEXEL0 a share of the way to
ENVIRONMENT, TEXEL0 * PRIMITIVE with the primitive colour changed between
the quads, two cycles, back faces culled), IA16 texels, textures that are
not square, and a microcode Rice does not know. GLideN64, drawing the same
cartridges, is the reference:

  * every cartridge runs to its end and is drawn;
  * each quad where GLideN64 draws it: the bounds of what is drawn, within
    two pixels;
  * the combines: where the texture is a checker of four colours (no
    texel edge in sight of a pixel that is not one of them), at least
    the share of pixels it draws now within eight steps of GLideN64's;
  * textures that are not square, and 16-bit texels through the palette:
    the share of pixels within eight steps of GLideN64's too (lower:
    Rice samples these half a texel off, and its 16-bit texels through
    the palette look up other colours than the hardware);
  * LOD_FRACTION and PRIM_LOD_FRAC, in the colour and the alpha, and the
    blend color, by Rice and by glN64: the
    pixel in the middle of both quads within eight steps of GLideN64's;
  * the frames the same from one run to the next;
  * on GL with Rice's shared shader option on, the same frame to the
    byte: through the shared program alone (RICE_COMBINER=uber), and as a
    first session runs, each combiner's own program linked behind it.

With --vk, Rice on Vulkan (RiceVk.c) draws each cartridge as Rice on GL
does, every channel within a step, with every pipeline built at load
(GLIDEN64_VULKAN_STRICT aborts a draw that has none): each combiner
through its own program (waited for under lrhost), and through the shared
one alone (GLIDEN64_VULKAN=generic). The combiners a session met are asked
for at the next one's load, waited for by nothing: as a frontend runs it,
the shared program's pipelines are all there (strict "1"); a test host,
which waits for those asked for ahead, draws every one through its own
from the first frame (strict "own" aborts otherwise), and a first session
cannot. A frontend on Vulkan, which refuses OpenGL, loads Rice with its API
option left out or set to OpenGL, on Vulkan, drawing the frame it draws
asked for Vulkan. On Vulkan under synchronization validation, the plain
cartridge brings no error or hazard (before, a copy into an image already
a copy's destination did not wait for the one that wrote it last), and
with its device taken away mid-game and another made, twice, Rice draws
the frame it draws left alone.

  rice_hle_dl.py --core parallel_n64_libretro.so --gl ./lrhost_gl [--vk ./lrhost_vk]
"""
import argparse, os, struct, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_hle_dl as g  # noqa: E402
from rdp_lists import combine  # noqa: E402

# the share of pixels within eight steps of GLideN64's, as Rice draws them
# (the rest along texel and quad edges, which Rice samples half a texel
# off), less a margin
COMBINES = [("plain", {}, 0.94), ("toggle", {"toggle": True}, 0.94), ("inter", {"inter": True}, 0.94),
            ("cull", {"cull": True}, 0.96), ("prim", {"prim": True}, 0.94), ("two", {"two": True}, 0.94),
            ("ia", {"ia": True}, 0.94)]
SHAPES = [("s3216", {"shape": (32, 16)}, 0.75), ("s832", {"shape": (8, 32)}, 0.75),
          ("s644", {"shape": (64, 4)}, 0.74), ("tlut", {"shape": (32, 32), "tlut": True}, 0.71)]


# what LOD_FRACTION and PRIM_LOD_FRAC multiply. In the color: ENVIRONMENT from
# TEXEL0, all the way for a texture of one level (1) and not at all for one of
# two drawn larger than it is (0). In the alpha of a surface that blends.
LOD_COLOR = combine((5, 1, 13, 1), (7, 7, 7, 6))
LOD_ALPHA, PRIM_LOD_ALPHA = (combine((15, 15, 31, 1), (6, 7, k, 7)) for k in (0, 6))
HALF = combine((15, 15, 31, 1), (7, 7, 7, 3))
OPAQUE, BLENDED = 0x0F0A4000, 0x00504240
FRACTIONS = [("lod", LOD_COLOR, 0, OPAQUE), ("lod levels", LOD_COLOR, 1, OPAQUE), ("lod alpha", LOD_ALPHA, 0, BLENDED),
             ("lod alpha levels", LOD_ALPHA, 1, BLENDED), ("prim lod alpha", PRIM_LOD_ALPHA, 0, BLENDED),
             # the blender's blend color, half: over the image, and from TEXEL0 to it
             ("blend color over", HALF, 0, 0x80504240), ("blend color from", HALF, 0, 0x80004200)]


def fractions(mux, level, mode):
    """the plain cartridge's list, its quads drawn so"""
    c = list(struct.unpack(">%dI" % (len(g.display_list(False)) // 4), g.display_list(False)))
    at = c.index(0xFC121824)
    c[at - 1] = mode
    c[at:at + 2] = [0xC0000000 | mux[0], mux[1]]
    c[c.index(0xBB000001)] |= level << 11
    # (the colors, before the combine's own list goes on)
    c[at:at] = [0xFB000000, 0xFF0000FF, 0xFA000060, 0xFFFFFF80, 0xF9000000, 0x00FF00FF]
    return {g.DL: struct.pack(">%dI" % len(c), *c)}


def close_share(a, b):
    n = len(a) // 4
    close = sum(1 for i in range(0, len(a), 4) if max(abs(a[i + c] - b[i + c]) for c in range(3)) <= 8)
    return close / float(n)


def bounds(frame):
    """the bounds of what is drawn in the quads' rows, left and right half"""
    out = []
    for lo, hi in ((0, 320), (320, 640)):
        xs, ys = [], []
        for y in range(0, 480, 2):
            for x in range(lo, hi, 2):
                if max(g.pixel(frame, x, y)) >= 8:
                    xs.append(x)
                    ys.append(y)
        out.append((min(xs), min(ys), max(xs), max(ys)) if xs else None)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--gl", required=True)
    ap.add_argument("--vk")
    a = ap.parse_args()
    core, gl = os.path.abspath(a.core), os.path.abspath(a.gl)
    vk = os.path.abspath(a.vk) if a.vk else None
    failures = []

    def check(ok, what):
        print("%-60s %s" % (what, "ok" if ok else "FAILED"))
        if not ok:
            failures.append(what)

    with tempfile.TemporaryDirectory() as tmp:
        def both(name, kw):
            kw = dict(kw)
            toggle = kw.pop("toggle", False)
            rom = os.path.join(tmp, name + ".z64")
            g.cartridge(rom, toggle, "RICE " + name.upper(), **kw)
            # Rice's own programs, its shared shader option off (on by
            # default on desktop GL)
            return (g.run(gl, core, rom, tmp, "opengl", "rice", options=("parallel-n64-rice-shared-shader=disabled",)),
                    g.run(gl, core, rom, tmp, "opengl", "gliden64"),
                    rom)

        RICE_VK = ("parallel-n64-rice-API=vulkan",)

        def on_vulkan(name, rice, rom, flat=False):
            if not vk:
                return
            for label, env in (("", {"GLIDEN64_VULKAN_STRICT": "1"}),
                               (", shared program", {"GLIDEN64_VULKAN_STRICT": "1", "GLIDEN64_VULKAN": "generic"})):
                try:
                    frame = g.run(vk, core, rom, tmp, "opengl", "rice", "opengl", env, options=RICE_VK)
                    ok, detail = g.same_frame(rice, frame)
                    # (a picture of few colours: only that they are the same)
                    ok = ok or flat and detail.startswith(("0 ", "1 "))
                except RuntimeError as e:
                    ok, detail = False, str(e)
                check(ok, "%s: on Vulkan as on GL%s (%s)" % (name, label, detail))

        def shared_gl(name, rice, rom):
            # each a first session: no keys built at load
            for label, sysdir, env in (("shared program alone", "uber_", {"RICE_COMBINER": "uber"}),
                                       ("own programs linked behind", "behind_", {})):
                env = dict(env, LRHOST_SYSTEM_DIR=os.path.join(tmp, sysdir + name))
                try:
                    ok = g.run(gl, core, rom, tmp, "opengl", "rice", "opengl", env,
                               options=("parallel-n64-rice-shared-shader=enabled",)) == rice
                except RuntimeError:
                    ok = False
                check(ok, "%s: on GL with the %s, the same frame" % (name, label))

        def next_session(rom):
            for label, sysdir, runs in (("the next session's own programs", "rice_next",
                                         (("1", True, True), ("own", False, True))),
                                        ("a first session's, for contrast", "rice_first", (("own", False, False),))):
                ok = True
                for mode, frontend, want in runs:
                    env = {"LRHOST_SYSTEM_DIR": os.path.join(tmp, sysdir), "GLIDEN64_VULKAN_STRICT": mode}
                    if frontend:
                        env["LRHOST_AS_FRONTEND"] = "1"
                    try:
                        g.run(vk, core, rom, tmp, "opengl", "rice", "opengl", env, not want, options=RICE_VK)
                        ran = True
                    except RuntimeError:
                        ran = False
                    ok = ok and ran == want
                check(ok, "two: on Vulkan, %s" % label)

        for name, kw, least in COMBINES:
            rice, ref, rom = both(name, kw)
            share = close_share(rice, ref)
            rb, gb = bounds(rice), bounds(ref)
            check(all(r and n and max(abs(p - q) for p, q in zip(r, n)) <= 2 for r, n in zip(rb, gb)),
                  "%s: the quads where GLideN64 draws them" % name)
            check(share >= least, "%s: %.3f of the pixels within 8 of GLideN64's (%.2f)" % (name, share, least))
            if name == "plain":
                check(g.run(gl, core, rom, tmp, "opengl", "rice") == rice, "plain: the same frame again")
            shared_gl(name, rice, rom)
            on_vulkan(name, rice, rom)
            if name == "two" and vk:
                next_session(rom)
            if name == "plain" and vk:
                found = g.hazards(vk, core, rom, tmp, "rice", RICE_VK)
                if found is None:
                    print("plain: on Vulkan, validation skipped: the Khronos validation layer is not installed")
                else:
                    check(not found, "plain: on Vulkan, no validation error or hazard%s" %
                          "".join(" %s:%d" % kv for kv in sorted(found.items())))
                ok, detail = g.device_reset(vk, core, rom, tmp, "opengl", "rice", "opengl", RICE_VK)
                check(ok, "plain: on Vulkan, a new device mid-game (%s)" % detail)
                want = g.run(vk, core, rom, tmp, "opengl", "rice", "opengl", None,
                             options=("parallel-n64-rice-API=vulkan",))
                for label, opt in (("its API option left out", ()), ("its API option OpenGL", ("parallel-n64-rice-API=opengl",))):
                    try:
                        got = g.run(vk, core, rom, tmp, "opengl", "rice", "opengl", None, options=opt)
                        ok = got == want
                    except RuntimeError:
                        ok = False
                    check(ok, "a Vulkan frontend, %s: Rice on Vulkan" % label)

        for name, mux, level, mode in FRACTIONS:
            rice, ref, rom = both(name.replace(" ", "_"), {"areas": fractions(mux, level, mode)})
            pairs = [(g.pixel(rice, x, 230), g.pixel(ref, x, 230)) for x in (100, 500)]
            check(all(abs(p - q) <= 8 for r, n in pairs for p, q in zip(r, n)),
                  "%s: %s" % (name, " ".join("%s for %s" % (tuple(r[:3]), tuple(n[:3])) for r, n in pairs)))
            if name.startswith("blend"):
                other = g.run(gl, core, rom, tmp, "opengl", "gln64")
                check(all(abs(p - q) <= 8 for x in (100, 500) for p, q in zip(g.pixel(other, x, 230), g.pixel(ref, x, 230))),
                      "%s: glN64 too" % name)
            on_vulkan(name, rice, rom, True)

        for name, kw, least in SHAPES:
            rice, ref, rom = both(name, kw)
            share = close_share(rice, ref)
            rb, gb = bounds(rice), bounds(ref)
            check(all(r and n and max(abs(p - q) for p, q in zip(r, n)) <= 2 for r, n in zip(rb, gb)),
                  "%s: the quads where GLideN64 draws them" % name)

            check(share >= least, "%s: %.3f of the pixels within 8 of GLideN64's (%.2f)" % (name, share, least))
            shared_gl(name, rice, rom)
            on_vulkan(name, rice, rom)

        rom = os.path.join(tmp, "unknown.z64")
        g.cartridge(rom, False, "RICE UNKNOWN", known=False)
        try:
            g.run(gl, core, rom, tmp, "opengl", "rice")
            ran = True
        except RuntimeError:
            ran = False
        check(ran, "unknown microcode: ran to its end")

    print("rice hle dl: %s" % ("ok" if not failures else "%d FAILED" % len(failures)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
