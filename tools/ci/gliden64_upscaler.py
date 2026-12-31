#!/usr/bin/env python3
"""GLideN64 on Vulkan drawing for a frontend's temporal upscaler
(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE), as parallel-RDP does.

tools/lrhost_vk offers one (LRHOST_UPSCALER) that asks for 640x480 frames
and dumps what each frame brings: its colour, motion vectors, depth and
translucency mask. Two cartridges, each an F3D display list the HLE RSP
hands GLideN64 every vertical blank, with frame buffer emulation on and
off:

still   a rectangle of one colour drawn as two triangles, its left and top
        edges half way through a pixel of the frame. Each frame is moved
        by a sub-pixel jitter, so the pixel on either edge is drawn in the
        frames whose jitter is to the left (or up) and not in the others:
        that is how the jitter reported is known to be the jitter drawn,
        and the right way round. The jitter must follow the Halton (2, 3)
        sequence.

moving  the same seen through a perspective projection, its right edge
        twice as far as its left, sliding to the right: the motion vectors
        must take each pixel it newly covers to where it was a frame ago
        (tools/ci/upscaler_check.py --moving).

cut     the moving one, and over it a rectangle of the whole frame that alpha
        compare rejects everywhere: nothing of it is seen, and the motion
        vectors must be those of what is. (A sprite's texels cut out by
        their alpha once had the sprite's motion and depth.)

veil    the still one, and over the rectangle the same one again, white and
        translucent. Where both stand still one motion is right for both,
        and there must be no mask; where the veil slides down over the
        rectangle the mask must say how much is seen there of the one
        that is less of it, twice over: at an alpha of a quarter, a half;
        where nothing is seen of the veil, nothing; and where the veil is
        all but solid, what it lets through. (It was all of a sprite's box,
        whatever was seen of it.)

Every frame from the first one checked must come with all three inputs, of
the frame's size, which must be the size asked for. GLIDEN64_VULKAN_STRICT
is set: a pipeline built while drawing, rather than at load, aborts.

The moving cartridge also runs under the Khronos validation layer, with
synchronization validation, where that is installed: the pass that draws
the inputs must bring no validation error and no hazard.

With multisampling chosen, which GLideN64 leaves out while an upscaler takes
its frames, the inputs must be as good as without it. (The renderer made again without it once lost the textures and the
frame buffer state made just before, and parts of the picture with them.)

The upscaler is switched off mid-run and on again, with multisampling
chosen, which goes and comes with it, and without: every frame handed over
has the picture, those while it is off that of a run without one, and the
inputs are back with it. (The frame buffers went with the switch: a black
frame was shown, then the console's memory, until the game had drawn.)

A game changes its video mode mid-run, from 320x240 to 640x480, under a
request for 640x480 frames and no larger: the frames are of the size they
were, through another factor (2, then 1), and every one of them must come
with its inputs. Before, the window was made again for the size it had,
every program deleted and the pipeline worker waited for mid-game, and the
frame of the change was not shown.

Where the veil has slid off, the mask must be what it was under it for one
frame, and a frame shown again must have the mask it had.

A request no whole factor of the N64's frame fits (900 to 1100 wide: 640
is too small, 1280 too large) must leave the frames as they are without
one, and without inputs.

The renderer's D3D12 backend draws the same inputs for a D3D12 frontend's
upscaler: --d3d12 runs all of it but the validation layer's part with the
Windows core under tools/lrhost_d3d12.exe (--wine: what runs it; CI has
vkd3d-proton on lavapipe under it).

  gliden64_upscaler.py --core parallel_n64_libretro.so --vk ./lrhost_vk
  gliden64_upscaler.py --core parallel_n64_libretro.dll --d3d12 lrhost_d3d12.exe [--wine wine]
"""
import argparse, os, re, shlex, struct, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_hle_dl as hle  # noqa: E402
import upscaler_check  # noqa: E402

FRAMES = 30
FIRST, LAST = 12, 27
QUAD = (0xE0, 0x40, 0x20)
BACK = (0x10, 0x20, 0x60)
# the modelview's translation: the integer halves of x and y share a word
MODELVIEW_XY = hle.MTX + 64 + 24
MODELVIEW_XY_FRACTION = hle.MTX + 64 + 32 + 24
STEP = 8


# the scissor of a scene with black round it: left, top, right, bottom
SCENE = (8, 16, 304, 220)
# and what is drawn over it last, in front of it
# and one the quad goes past the edge of
ASIDE = (8, 16, 230, 220)
FLOOR = -50
SCORE = (140, 100, 180, 130)


def display_list(cut_out=False, veil=None, slides=False, bars=False, blender=False, panel=None):
    c = []
    cmd = lambda w0, w1=0: c.extend([w0 & 0xffffffff, w1 & 0xffffffff])
    cmd(0xFF000000 | (2 << 19) | (hle.WIDTH - 1), hle.FB)                    # SETCIMG RGBA16
    cmd(0xED000000, ((hle.WIDTH * 4) << 12) | (hle.HEIGHT * 4))             # SETSCISSOR
    cmd(0xE7000000)
    # one cycle, opaque; the colour PRIMITIVE
    cmd(0xEF000000 | (1 << 19) | (6 << 9), 0x0F0A4000)
    cmd(0xFCFFFFFF, 0xFFFDF6FB)
    cmd(0xFA000000, (BACK[0] << 24) | (BACK[1] << 16) | (BACK[2] << 8) | 0xFF)
    cmd(0xF6000000 | ((hle.WIDTH * 4) << 12) | (hle.HEIGHT * 4), 0)          # FILLRECT, the whole frame
    cmd(0xE7000000)
    cmd(0xFA000000, (QUAD[0] << 24) | (QUAD[1] << 16) | (QUAD[2] << 8) | 0xFF)
    cmd(0xB6000000, 0xFFFFFFFF)                                              # clear geometry mode
    if bars:
        left, top, right, bottom = SCENE if bars is True else bars
        cmd(0xED000000 | (left << 14) | (top << 2), (right << 14) | (bottom << 2))
        cmd(0xFE000000, hle.FB + 0x40000)                                    # SETZIMG
        cmd(0xEF000000 | (1 << 19) | (6 << 9), 0x0F0A0020)                   # writes depth
        cmd(0xB7000000, 0x00000001)                                          # with a z-buffer
    if blender:
        # what is solid through the blender, over what is there by its alpha of
        # 255, and writes its depth, as a game has its ground
        cmd(0xFE000000, hle.FB + 0x40000)                                    # SETZIMG
        cmd(0xEF000000 | (1 << 19) | (6 << 9), 0x0F0A0020)                   # writes depth
        cmd(0xB7000000, 0x00000001)                                          # with a z-buffer
    cmd(0x03800010, hle.VP)                                                  # viewport
    cmd(0x01030040, hle.MTX)                                                 # projection, load
    cmd(0x01020040, hle.MTX + 64)                                            # modelview, load
    cmd(0xBB000000, 0xFFFFFFFF)                                              # texture off
    cmd(0x04300040, hle.VTX)                                                 # four vertices
    cmd(0xBF000000, (0 << 16) | (10 << 8) | 20)
    cmd(0xBF000000, (0 << 16) | (20 << 8) | 30)
    if blender:
        # (over what is solid without: alone it would be the frame's backdrop)
        cmd(0xE7000000)
        cmd(0xEF000000 | (1 << 19) | (6 << 9), 0x00504A60)
        cmd(0xB7000000, 0x00000204)                                          # shaded: a draw of all that follow
        cmd(0x04700080, hle.VTX)                                             # eight vertices
        for at in (0, 40):                                                   # and the second four over the first
            cmd(0xBF000000, (at << 16) | (at + 10 << 8) | at + 20)
            cmd(0xBF000000, (at << 16) | (at + 20 << 8) | at + 30)
    if cut_out:
        cmd(0xE7000000)
        cmd(0xEF000000 | (1 << 19) | (6 << 9), 0x0F0A4001)                   # alpha compare, by threshold
        cmd(0xF9000000, 0x00000080)                                          # the threshold
        cmd(0xFA000000, 0xFFFFFF00)                                          # PRIMITIVE without alpha
        cmd(0xF6000000 | ((hle.WIDTH * 4) << 12) | (hle.HEIGHT * 4), 0)      # FILLRECT, the whole frame
    if veil is not None:
        cmd(0xE7000000)
        cmd(0xEF000000 | (1 << 19) | (6 << 9), 0x00504240)                   # over what is there, no depth
        cmd(0xFA000000, 0xFFFFFF00 | veil)                                   # PRIMITIVE, white
        if slides:
            cmd(0x01020040, hle.MTX + 128)                                   # its own modelview, load
            cmd(0x04300040, hle.VTX)
        cmd(0xBF000000, (0 << 16) | (10 << 8) | 20)
        cmd(0xBF000000, (0 << 16) | (20 << 8) | 30)
    if bars:
        cmd(0xE7000000)
        cmd(0xEF000000 | (1 << 19) | (6 << 9), 0x0F0A0000 if panel is None else 0x00504240)  # a score: no depth
        cmd(0xFA000000, 0x20E02000 | (0xFF if panel is None else panel))
        cmd(0xF6000000 | (SCORE[2] << 14) | (SCORE[3] << 2), (SCORE[0] << 14) | (SCORE[1] << 2))
    cmd(0xE9000000)                                                          # FULLSYNC
    cmd(0xB8000000)                                                          # ENDDL
    return struct.pack(">%dI" % len(c), *c)


def vertex(x, y, z):
    return struct.pack(">hhhHhhBBBB", x, y, z, 0, 0, 0, 255, 255, 255, 255)


def cartridge(path, moving, vi=None, cut_out=False, veil=None, slides=False, bars=False, every=None, blender=False,
              floor=False, panel=None):
    areas = {hle.DL: display_list(cut_out, veil, slides, bars, blender, panel)}
    if moving:
        # x over -z, a right angle wide: the left edge 200 away, the right 400
        near, far = 10.0, 1000.0
        projection = [[1, 0, 0, 0], [0, 4 / 3.0, 0, 0],
                      [0, 0, -(far + near) / (far - near), -1], [0, 0, -2 * far * near / (far - near), 0]]
        areas[hle.VTX] = (vertex(-100, -50, -200) + vertex(100, -50, -400) +
                          vertex(100, 50, -400) + vertex(-100, 50, -200))
        if floor:
            # from behind the eye to far ahead; the eye goes back over it
            areas[hle.VTX] = (vertex(-1000, FLOOR, 500) + vertex(1000, FLOOR, 500) +
                              vertex(1000, FLOOR, -600) + vertex(-1000, FLOOR, -600))
        areas[hle.MTX] = hle.matrix(projection) + hle.matrix([[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0],
                                                              [0, 0, 0, 1]])
        hle.cartridge(path, False, "GLIDEN64 UPSCALER", areas=areas,
                      step=(MODELVIEW_XY + 4, -STEP << 16) if floor else (MODELVIEW_XY, STEP << 16), every=every)
    else:
        # 128 units half the frame either way (an exact scale, where a
        # unit a pixel is not, in a 16.16 matrix): a fifth of a unit to the
        # right and three fifths up put the left edge at 40.25 pixels and
        # the top at 69.75, half way through a pixel at twice the size
        corners = ((-96, -50), (-16, -50), (-16, 53), (-96, 53))
        areas[hle.VTX] = b"".join(vertex(x, y, z) for z in ((1, -1) if blender else (0,)) for (x, y) in corners)
        areas[hle.MTX] = (hle.matrix([[1 / 128.0, 0, 0, 0], [0, 1 / 128.0, 0, 0], [0, 0, 0.5, 0], [0, 0, 0, 1]]) +
                          hle.matrix([[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0], [0.2, 0.6, 0, 1]]))
        # (a unit a frame down, from 40 above to where it still covers the middle)
        areas[hle.MTX] += hle.matrix([[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0], [0.2, -39.4, 0, 1]])
        hle.cartridge(path, False, "GLIDEN64 UPSCALER", areas=areas, vi=vi,
                      step=(MODELVIEW_XY + 64, 1) if slides else None)


WINE = []
# as d3d_renderers.py runs the D3D12 backend: no pipeline left out while it
# is built, and none built but those drawn with
D3D12_ENV = {"PARALLEL_RDP_TEST_WAIT_PIPELINES": "1", "GLIDEN64_D3D12_NO_PREWARM": "1"}
ENV = {}


def run(host, core, rom, tmp, request, fb_emulation, validate=False, options=(), off=None, frames=None):
    dump = tempfile.mkdtemp(dir=tmp)
    log = os.path.join(dump, "upscaler.log")
    env = dict(os.environ, LRHOST_SYSTEM_DIR=os.path.join(tmp, "sys"), LRHOST_DUMPDIR=dump,
               LRHOST_DUMP_FROM=str(FIRST - 1), LRHOST_DUMP_TO=str(LAST), LRHOST_DUMP_EVERY="1",
               LRHOST_UPSCALER=request or "", LRHOST_UPSCALER_LOG=log, GLIDEN64_VULKAN_STRICT="1")
    env.update(ENV)
    if request is None:
        del env["LRHOST_UPSCALER"], env["LRHOST_UPSCALER_LOG"]
    if off:
        env["LRHOST_UPSCALER_OFF"] = off
    if validate:
        env.update(VK_INSTANCE_LAYERS="VK_LAYER_KHRONOS_validation",
                   VK_LAYER_ENABLES="VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT",
                   VK_KHRONOS_VALIDATION_DEBUG_ACTION="VK_DBG_LAYER_ACTION_LOG_MSG",
                   VK_KHRONOS_VALIDATION_REPORT_FLAGS="error,warn")
    p = subprocess.run(WINE + [host, core, rom, str(frames or FRAMES)] + hle.OPTIONS +
                       ["parallel-n64-gliden64-API=vulkan", "parallel-n64-gfxplugin=gliden64",
                        "parallel-n64-gliden64-EnableFBEmulation=" + ("True" if fb_emulation else "False")] + list(options),
                       env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600 if WINE else 120)
    if p.returncode != 0:
        sys.stdout.write(p.stdout.decode("utf-8", "replace")[-2000:])
        raise RuntimeError("exit %d" % p.returncode)
    if validate:
        found = {}
        for m in re.findall(r"(VUID-[A-Za-z0-9_-]+|SYNC-HAZARD-[A-Z-]+)", p.stdout.decode("utf-8", "replace")):
            found[m] = found.get(m, 0) + 1
        return dump, log, found
    return dump, log


def have_validation():
    layers = [d for d in os.environ.get("VK_LAYER_PATH", "").split(os.pathsep) if d]
    layers += ["/usr/share/vulkan/explicit_layer.d", "/usr/local/share/vulkan/explicit_layer.d",
               "/etc/vulkan/explicit_layer.d"]
    return any(os.path.isdir(d) and any("khronos_validation" in f.lower() for f in os.listdir(d)) for d in layers)


def frame(dump, n):
    with open("%s/%04d.raw.size" % (dump, n)) as f:
        w, h = map(int, f.read().split())
    with open("%s/%04d.raw" % (dump, n), "rb") as f:
        return w, h, f.read()


def veiled(dump, alpha, slides):
    """the mask inside the rectangle is of the veil's @alpha where that slides, and none outside"""
    share = alpha / 255.0
    seen = min(1.0, 2.0 * min(share, 1.0 - share)) * 255.0 if slides else 0.0
    seen = min(seen, 230.0) # (the most it goes to)
    want = tuple(round(c + (255 - c) * share) for c in QUAD)
    for n in range(FIRST, LAST + 1):
        w, _, px = frame(dump, n)
        with open("%s/%04d.mask.raw" % (dump, n), "rb") as f:
            mask = f.read()
        inside = 240 * w + 180
        got = px[inside * 4:inside * 4 + 3]
        if any(abs(a - b) > 10 for a, b in zip(got, want)):
            return "frame %d: the veil's colour is %s, not %s" % (n, tuple(got), want)
        if abs(mask[inside] - seen) > 3:
            return "frame %d: the mask is %d under the veil, not %d" % (n, mask[inside], seen)
        if mask[240 * w + 40]:
            return "frame %d: the mask is %d where there is no veil" % (n, mask[240 * w + 40])
    return None


def trusted(dump):
    """what stands still, solid though the blender draws it, has the history
    it has, and so has what is by it: what is hidden behind it in the same
    draw did not come out"""
    for n in range(FIRST, LAST + 1):
        w, h, px = frame(dump, n)
        at = (240 * w + 180) * 4
        if tuple(px[at:at + 3]) != tuple(QUAD):
            return "frame %d: the rectangle is not where it is drawn" % n
        with open("%s/%04d.mask.raw" % (dump, n), "rb") as f:
            mask = f.read()
        with open("%s/%04d.depth.raw" % (dump, n), "rb") as f:
            f.seek(4 * (240 * w + 180))
            depth = struct.unpack("<f", f.read(4))[0]
        if not 0.2 < depth < 0.3:
            return "frame %d: a depth of %f, not of the one in front" % (n, depth)
        told = sum(1 for m in mask if m)
        if told:
            return "frame %d: a mask on %d pixels" % (n, told)
    return None


def floor_near(dump):
    """A floor that goes on under the eye is as far away all over as it is,
    though the corners it is cut at are nearer than can be; and has a history
    where the eye goes back over it by more than a twentieth of that."""
    near, far = 10.0, 1000.0
    for n in range(FIRST, LAST + 1):
        w, h, px = frame(dump, n)
        with open("%s/%04d.mask.raw" % (dump, n), "rb") as f:
            mask = f.read()
        with open("%s/%04d.depth.raw" % (dump, n), "rb") as f:
            depth = struct.unpack("<%df" % (w * h), f.read())
        for y in range(h // 2 + h // 8, h - h // 40, 7):
            for x in (w // 10, w // 2, w - w // 10):
                at = y * w + x
                if tuple(px[4 * at:4 * at + 3]) != tuple(QUAD):
                    return "frame %d: no floor at %d, %d" % (n, x, y)
                away = -FLOOR * 4 / 3.0 * (h / 2.0) / (y + 0.5 - h / 2.0)
                want = 1.0 - 0.5 * (1.0 + (far + near) / (far - near) - 2 * far * near / (far - near) / away)
                if not want * 0.92 < 1.0 - depth[at] < want * 1.08:
                    return "frame %d: a depth of %f at %d, %d, not %f" % (n, depth[at], x, y, 1.0 - want)
                if mask[at]:
                    return "frame %d: a mask of %d at %d, %d" % (n, mask[at], x, y)
    return None


def uncovered(dump):
    """what the veil has slid off has, for one frame, the mask it had under
    it: a level more, which is odd and goes no further; and a frame shown
    again has its mask"""
    kept = again = 0
    before = colour = None
    for n in range(FIRST - 1, LAST + 1):
        w, h, px = frame(dump, n)
        with open("%s/%04d.mask.raw" % (dump, n), "rb") as f:
            mask = f.read()
        with open("%s/%04d.mv.raw" % (dump, n), "rb") as f:
            moved = struct.unpack("<%de" % (w * h * 2), f.read())
        if before and px == colour:
            again += 1
            if mask != before:
                return "frame %d: shown again with another mask" % n
        elif before:
            for at in range(w * h):
                x = int(at % w + 0.5 + moved[2 * at])
                y = int(at // w + 0.5 + moved[2 * at + 1])
                was = before[y * w + x] if 0 <= x < w and 0 <= y < h else 0
                was = was if was % 2 == 0 else 0
                if mask[at] % 2:
                    kept += 1
                    if mask[at] != was + 1:
                        return "frame %d: the mask is %d at %d, %d, where it was %d" % (n, mask[at], at % w, at // w, was)
                elif was and not mask[at]:
                    return "frame %d: no mask at %d, %d, where it was %d" % (n, at % w, at // w, was)
        before, colour = mask, px
    return None if kept else "nothing was uncovered"


def switched(dump, without):
    """the rectangle is in every frame handed over; those drawn with no
    upscaler are the ones of the run that had none; and both kinds are there"""
    off = after = 0
    names = sorted(n for n in os.listdir(dump) if re.match(r"\d+\.raw$", n))
    with open(os.path.join(without, "%04d.raw" % LAST), "rb") as f:
        plain = f.read()
    for name in names:
        n = int(name[:4])
        w, h, px = frame(dump, n)
        at = (h // 2 * w + w * 9 // 32) * 4
        if any(abs(a - b) > 8 for a, b in zip(px[at:at + 3], QUAD)):
            return "frame %d is without the picture" % n
        if not os.path.exists(os.path.join(dump, "%04d.mask.raw" % n)):
            off += 1
            if px == plain:
                after += 1
        elif after:
            after += 100
    if not off or after < 100:
        return "%d frames without inputs, %d of them the plain ones, and then with them again: %s" % (
            off, after % 100, "yes" if after >= 100 else "no")
    return None


def jitter_drawn(dump, log):
    """the pixel on the rectangle's left edge, and the one on its top edge,
    are the rectangle's in the frames jittered left, or up, and no others"""
    frames = upscaler_check.read_log(log)
    quad = bytes(QUAD)
    seen = set()
    for n in range(FIRST, LAST + 1):
        fr = frames.get(n)
        if not fr:
            return "frame %d: no inputs" % n
        w, h, px = frame(dump, n)
        if (w, h) != (640, 480):
            return "frame %d: %dx%d, asked for 640x480" % (n, w, h)
        jx, jy = fr["jitter"]
        at = lambda x, y: px[(y * w + x) * 4:(y * w + x) * 4 + 3]
        if at(180, 240) != quad or at(40, 240) == quad:
            return "frame %d: the rectangle is not where it is drawn" % n
        for axis, j, drawn in (("left", jx, at(80, 240) == quad), ("top", jy, at(180, 139) == quad)):
            if abs(j) < 0.02:
                continue  # on the pixel's centre: either
            if drawn != (j < 0):
                return ("frame %d: jitter %+.3f, the %s edge's pixel is %sdrawn"
                        % (n, j, axis, "" if drawn else "not "))
            seen.add((axis, drawn))
    if len(seen) != 4:
        return "the jitter never went both ways on both axes"
    return None


def in_front(dump):
    """What is beside the scene has the nearest depth there is and nothing in
    it has: an upscaler has a pixel go as the nearest thing by it does."""
    with open(os.path.join(dump, "%04d.depth.raw" % LAST), "rb") as f:
        depth = struct.unpack("<%df" % (640 * 480), f.read(4 * 640 * 480))
    left, top, right, bottom = (2 * v for v in SCENE)
    s_left, s_top, s_right, s_bottom = (2 * v for v in SCORE)
    for y in range(480):
        for x in range(640):
            # (its edges go with the jitter)
            if s_left - 1 <= x <= s_right and s_top - 1 <= y <= s_bottom:
                continue
            bar = not (left <= x < right and top <= y < bottom)
            if (depth[y * 640 + x] == 0.0) != bar:
                return "depth %f at %d,%d" % (depth[y * 640 + x], x, y)
    return None


def stands_still(dump, scene):
    """What is beside the scene does not move with what goes past its edge
    there, though that has no depth test to lose to the bars by."""
    left, top, right, bottom = (2 * v for v in scene)
    moves = 0
    for n in range(FIRST, LAST + 1):
        w, h = frame(dump, n)[:2]
        with open("%s/%04d.mv.raw" % (dump, n), "rb") as f:
            moved = struct.unpack("<%de" % (w * h * 2), f.read())
        for y in range(h):
            for x in range(w):
                if max(abs(moved[2 * (y * w + x)]), abs(moved[2 * (y * w + x) + 1])) < 0.5:
                    continue
                if not (left <= x < right and top <= y < bottom):
                    return "frame %d: a motion of %.1f, %.1f at %d, %d" % (
                        (n,) + moved[2 * (y * w + x):2 * (y * w + x) + 2] + (x, y))
                # (and what does go past it, or this shows nothing)
                moves += x in (left, right - 1)
    return None if moves > 100 else "%d pixels moved at the scene's edge" % moves


def came_out(dump, count=lambda n: n > 100):
    """What comes out from behind a score has no history: the score's is
    there. The score has all of its own."""
    seen = 0
    before = colour = None
    for n in range(FIRST - 1, LAST + 1):
        w, h, px = frame(dump, n)
        with open("%s/%04d.mask.raw" % (dump, n), "rb") as f:
            mask = f.read()
        with open("%s/%04d.mv.raw" % (dump, n), "rb") as f:
            moved = struct.unpack("<%de" % (w * h * 2), f.read())
        if mask[h // 2 * w - h // 100 * w + w // 2] != 2:
            return "frame %d: the score has a mask of %d" % (n, mask[h // 2 * w - h // 100 * w + w // 2])
        if before and px != colour:
            for at in range(w * h):
                mx, my = moved[2 * at], moved[2 * at + 1]
                if mask[at] == 2 or max(abs(mx), abs(my)) < 0.5:
                    continue
                x, y = int(at % w + 0.5 + mx), int(at // w + 0.5 + my)
                if 0 <= x < w and 0 <= y < h and before[y * w + x] == 2:
                    seen += 1
                    if mask[at] != 231:
                        return "frame %d: a mask of %d at %d, %d, which was behind the score" % (n, mask[at], at % w, at // w)
        before, colour = mask, px
    return None if count(seen) else "%d pixels came out from behind the score" % seen


def came_from_panel(dump):
    """Nor what comes out from behind a panel of one colour that is
    seen through a little: it is most of what is there."""
    seen = 0
    before = colour = None
    for n in range(FIRST - 1, LAST + 1):
        w, h, px = frame(dump, n)
        with open("%s/%04d.mask.raw" % (dump, n), "rb") as f:
            mask = f.read()
        with open("%s/%04d.mv.raw" % (dump, n), "rb") as f:
            moved = struct.unpack("<%de" % (w * h * 2), f.read())
        x0, y0, x1, y1 = [v * w // hle.WIDTH for v in SCORE]
        inside = lambda x, y: x0 + 2 <= x < x1 - 2 and y0 + 2 <= y < y1 - 2
        if before and px != colour:
            for at in range(w * h):
                mx, my = moved[2 * at], moved[2 * at + 1]
                if max(abs(mx), abs(my)) < 0.5 or inside(at % w, at // w):
                    continue
                if inside(int(at % w + 0.5 + mx), int(at // w + 0.5 + my)):
                    seen += 1
                    if mask[at] < 230:
                        return "frame %d: a mask of %d at %d, %d, which was behind the panel" % (n, mask[at], at % w, at // w)
        before, colour = mask, px
    return None if seen > 100 else "%d pixels came out from behind the panel" % seen


def shown_once(dump):
    """A picture is handed over once: for the frames it stays the frontend is
    told to show its last one again, which it has upscaled."""
    before = None
    for n in range(FIRST - 1, LAST + 1):
        px = frame(dump, n)[2]
        if px == before:
            return "frame %d: the picture before again" % n
        before = px
    return None


def beside(dump):
    """An upscaler has a pixel go as the nearest of those around it does:
    where that takes it to what was at another distance in the frame before,
    it has no history."""
    around = ((1, 0), (0, 1), (0, -1), (-1, 0), (-1, 1), (1, 1), (-1, -1), (1, -1))
    seen = 0
    before = colour = None
    for n in range(FIRST - 1, LAST + 1):
        w, h, px = frame(dump, n)
        with open("%s/%04d.mask.raw" % (dump, n), "rb") as f:
            mask = f.read()
        with open("%s/%04d.mv.raw" % (dump, n), "rb") as f:
            moved = struct.unpack("<%de" % (w * h * 2), f.read())
        with open("%s/%04d.depth.raw" % (dump, n), "rb") as f:
            depth = struct.unpack("<%df" % (w * h), f.read())
        if before and px != colour:
            for at in range(w + 1, w * (h - 1) - 1):
                if depth[at] <= depth[at - 1] and depth[at] <= depth[at + 1] and depth[at] <= depth[at - w] \
                        and depth[at] <= depth[at + w]:
                    continue
                whose = at
                for x, y in around:
                    if depth[at + y * w + x] < depth[whose]:
                        whose = at + y * w + x
                mx, my = moved[2 * whose], moved[2 * whose + 1]
                if max(abs(mx - moved[2 * at]), abs(my - moved[2 * at + 1])) < 0.5:
                    continue
                x, y = at % w + 0.5 + mx, at // w + 0.5 + my
                if not (0 <= x < w and 0 <= y < h):
                    continue
                now, then = 1.0 - depth[at], 1.0 - before[int(y) * w + int(x)]
                # (both are in steps here)
                if then < 1.0 and max(now, then) > min(now, then) * 1.2 + 0.0001:
                    seen += 1
                    if mask[at] < 230:
                        return "frame %d: a mask of %d at %d, %d, which goes with what is beside it" \
                            % (n, mask[at], at % w, at // w)
        before, colour = depth, px
    return None if seen > 20 else "%d pixels went with what is beside them" % seen


def came_into_view(dump, quad=QUAD):
    """What the moving quad has just left has no history, the quad's is
    there; what stands still by its edge and what it moves away from
    keep theirs."""
    seen = wrong = missed = 0
    before = colour = None
    for n in range(FIRST - 1, LAST + 1):
        w, h, px = frame(dump, n)
        with open("%s/%04d.mask.raw" % (dump, n), "rb") as f:
            mask = f.read()
        now = [tuple(px[4 * at:4 * at + 3]) == tuple(quad) for at in range(w * h)]
        if before and px != colour:
            for at in range(w + 1, w * (h - 1) - 1):
                if now[at] or now[at - 1] or now[at + 1] or now[at - w] or now[at + w]:
                    continue
                covered = [before[at + d] for d in (0, -1, 1, -w, w)]
                if all(covered):
                    seen += 1
                    # (a sloping edge may be a pixel off where its depth is)
                    missed += mask[at] != 231
                elif not covered[0] and mask[at] == 231:
                    wrong += 1
        before, colour = now, px
    if seen < 100 or wrong * 50 > seen or missed * 20 > seen:
        return "%d pixels were uncovered, %d of them not told, %d others were" % (seen, missed, wrong)
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--vk")
    ap.add_argument("--d3d12")
    ap.add_argument("--wine", default="wine")
    a = ap.parse_args()
    if bool(a.vk) == bool(a.d3d12):
        ap.error("one of --vk and --d3d12")
    core, host = os.path.abspath(a.core), os.path.abspath(a.vk or a.d3d12)
    if a.d3d12:
        WINE.extend(shlex.split(a.wine))
        ENV.update(D3D12_ENV)
    failures = 0

    def report(what, error):
        print("%-44s %s" % (what, "ok" if not error else "FAIL (%s)" % error))
        return 0 if not error else 1

    def checker(dump, log, *more):
        p = subprocess.run([sys.executable, upscaler_check.__file__, dump, log, str(FIRST), str(LAST),
                            "--repeats"] + list(more), stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        return None if p.returncode == 0 else p.stdout.decode("utf-8", "replace").strip().splitlines()[-1]

    with tempfile.TemporaryDirectory() as tmp:
        still, moving = os.path.join(tmp, "still.z64"), os.path.join(tmp, "moving.z64")
        cartridge(still, False)
        cartridge(moving, True)
        cut = os.path.join(tmp, "cut.z64")
        cartridge(cut, True, cut_out=True)
        multisampled = ["parallel-n64-gliden64-MultiSampling=4"]
        for fb in (False, True):
            mode = "frame buffer emulation %s" % ("on" if fb else "off")
            dump, log = run(host, core, still, tmp, "640,480", fb)
            failures += report("%s: inputs, jitter sequence" % mode, checker(dump, log))
            failures += report("%s: jitter drawn" % mode, jitter_drawn(dump, log))
            dump, log = run(host, core, moving, tmp, "640,480", fb)
            failures += report("%s: motion vectors" % mode, checker(dump, log, "--moving"))
            dump, log = run(host, core, moving, tmp, "640,480", fb, options=multisampled)
            failures += report("%s: with multisampling" % mode, checker(dump, log, "--moving"))
            dump, log = run(host, core, cut, tmp, "640,480", fb)
            failures += report("%s: under a cut-out" % mode, checker(dump, log, "--moving"))
            barred = os.path.join(tmp, "bars.z64")
            cartridge(barred, True, bars=True)
            ENV["LRHOST_SYNC_SLOTS"] = "3,0,1"
            dump, log = run(host, core, barred, tmp, "640,480", fb)
            del ENV["LRHOST_SYNC_SLOTS"]
            failures += report("%s: black round the scene is in front" % mode, in_front(dump))
            failures += report("%s: what comes out from behind a score" % mode, came_out(dump))
            failures += report("%s: what the scene uncovers" % mode, came_into_view(dump))
            failures += report("%s: what goes with something nearer" % mode, beside(dump))
            # (as good as nothing over it does not give it a history)
            faint = os.path.join(tmp, "faint.z64")
            cartridge(faint, True, bars=True, veil=8)
            failures += report("%s: from behind a score, under a haze" % mode,
                               came_out(run(host, core, faint, tmp, "640,480", fb)[0]))
            panel = os.path.join(tmp, "panel.z64")
            cartridge(panel, True, bars=True, panel=0xB0)
            ENV["LRHOST_SYNC_SLOTS"] = "3,0,1"
            failures += report("%s: from behind a panel seen through" % mode,
                               came_from_panel(run(host, core, panel, tmp, "640,480", fb)[0]))
            del ENV["LRHOST_SYNC_SLOTS"]
            aside = os.path.join(tmp, "aside.z64")
            cartridge(aside, True, bars=ASIDE)
            failures += report("%s: black beside the scene stands still" % mode,
                               stands_still(run(host, core, aside, tmp, "640,480", fb)[0], ASIDE))
            if fb:
                # a game that draws a frame in every four
                slow = os.path.join(tmp, "slow.z64")
                cartridge(slow, True, bars=True, every=4)
                dump, log = run(host, core, slow, tmp, "640,480", fb, frames=4 * FRAMES)
                failures += report("%s: a picture is handed over once" % mode, shown_once(dump))
                failures += report("%s: motion since the picture before" % mode, checker(dump, log, "--moving"))
                failures += report("%s: from behind a score since then" % mode, came_out(dump))
            for alpha in (0x00, 0x40, 0xF0):
                for slides in (False, True):
                    veil = os.path.join(tmp, "veil%02x%d.z64" % (alpha, slides))
                    cartridge(veil, False, veil=alpha, slides=slides)
                    dump, log = run(host, core, veil, tmp, "640,480", fb)
                    failures += report("%s: under a %s veil of %d" % (mode, "sliding" if slides else "still", alpha),
                                       veiled(dump, alpha, slides))

            floor = os.path.join(tmp, "floor.z64")
            cartridge(floor, True, bars=(0, 0, hle.WIDTH, hle.HEIGHT), floor=True)
            ENV["LRHOST_SYNC_SLOTS"] = "3,0,1"
            failures += report("%s: a floor under the eye" % mode, floor_near(run(host, core, floor, tmp, "640,480", fb)[0]))
            del ENV["LRHOST_SYNC_SLOTS"]

            ground = os.path.join(tmp, "ground.z64")
            cartridge(ground, False, blender=True)
            ENV["LRHOST_SYNC_SLOTS"] = "3,0,1"
            failures += report("%s: solid through the blender" % mode, trusted(run(host, core, ground, tmp, "640,480", fb)[0]))
            del ENV["LRHOST_SYNC_SLOTS"]

            veil = os.path.join(tmp, "uncovered.z64")
            cartridge(veil, False, veil=0x40, slides=True)
            ENV["LRHOST_SYNC_SLOTS"] = "3,0,1"
            failures += report("%s: what a veil slid off" % mode, uncovered(run(host, core, veil, tmp, "640,480", fb)[0]))
            del ENV["LRHOST_SYNC_SLOTS"]

        if a.d3d12:
            pass
        elif have_validation():
            # (and with what may be seen through, whose passes come after)
            veil = os.path.join(tmp, "veil.z64")
            cartridge(veil, False, veil=0x40, slides=True)
            for rom, what, fb, options in ((moving, "", False, []), (moving, "", True, []),
                                           (moving, ", multisampling", True, multisampled), (veil, ", veiled", True, []),
                                           (barred, ", bars", True, [])):
                # (a frontend's index goes round: the frame before is there to be read)
                ENV["LRHOST_SYNC_SLOTS"] = "3,0,1"
                dump, log, found = run(host, core, rom, tmp, "640,480", fb, validate=True, options=options)
                del ENV["LRHOST_SYNC_SLOTS"]
                frames = upscaler_check.read_log(log)
                error = "".join(" %s:%d" % kv for kv in sorted(found.items())).strip() or None
                if not error and not frames.get(LAST):
                    error = "no inputs under the layer"
                failures += report("frame buffer emulation %s%s: validation" % ("on" if fb else "off", what), error)
        else:
            print("validation skipped: the Khronos validation layer is not installed")

        for options in ([], multisampled):
            dump = run(host, core, still, tmp, "640,480", True, options=options, off="16-20")[0]
            without = run(host, core, still, tmp, None, True, options=options)[0]
            failures += report("switched off and on%s" % (", multisampling" if options else ""), switched(dump, without))

        # the VI's width, and its vertical scale doubled, before frame 18's task
        mode = os.path.join(tmp, "mode.z64")
        cartridge(mode, False, vi=[(18, [(0x08, 640), (0x34, 0x800)])])
        dump, log = run(host, core, mode, tmp, "640,480,160,120,640,480", True)
        frames = upscaler_check.read_log(log)
        error = None
        for n in range(FIRST, LAST + 1):
            if frames.get(n) is None:
                error = "frame %d without inputs" % n
                break
            if frames[n]["size"] != (640, 480):
                error = "frame %d of %dx%d" % ((n,) + frames[n]["size"])
                break
        if not error and not any(frames[n]["flags"] & 8 for n in range(FIRST, LAST + 1)):
            error = "the mode did not change"
        failures += report("a video mode of the window's size: inputs", error)

        # nothing fits: as without an upscaler
        dump, log = run(host, core, still, tmp, "1000,700,900,650,1100,750", True)
        frames = upscaler_check.read_log(log)
        error = None
        if not frames or any(fr is not None for fr in frames.values()):
            error = "inputs handed over"
        elif frame(dump, LAST)[:2] != (640, 480):
            error = "frames of %dx%d" % frame(dump, LAST)[:2]
        failures += report("a size no factor fits: not upscaled", error)
    print("%d failed" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
