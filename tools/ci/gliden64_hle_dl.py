#!/usr/bin/env python3
"""GLideN64 drawing a display list, as the HLE RSP hands it over.

A cartridge built here starts an F3D graphics task every vertical blank,
which the HLE RSP passes to GLideN64 whole: two textured quads, each a
pair of triangles, lit white, the colour TEXEL0 * SHADE. Between the two
draws, one cartridge turns texturing off and on again (gSPTexture) without
setting the combine again, as Mario Kart 64 does; the other does not. On
the N64 that changes nothing, so the frames must be the same, on GL and on
Vulkan.

The option for SM64 editor hacks (on by default) used to set the combine
to SHADE whenever texturing was turned off, in every game: the second
quad, and Mario Kart's track and walls, came out white. It now applies
only to Super Mario 64 and the hacks made of it, so a third cartridge,
named SUPER MARIO 64, must still show the old behaviour: that the test
can tell.

Each frame ends with a half-transparent quad across the first quad's edge,
and the next begins with opaque draws that ask for blending too (their
render mode forces it), so GLideN64's cache holds blending on from one
frame to the next. It turned blending on for draw buffer 0 behind glsm,
which put the state back without it at each frame: from the second frame
on the quad was drawn unblended, as the clouds of Mario Kart 64 were, in
black boxes. The quad must show what is under it.

With --glide64 a fourth cartridge draws the quads with a combine Glide64
cannot give its combiner and works into the texture instead (TEXEL0 part
of the way to ENVIRONMENT). It did that on four bits a channel; the frame
must hold what the combine gives at eight.

Glide64 must also put each texel where the quad's coordinates put it, on
GL and on Vulkan, with textures that are not square: 32x16, 8x32, and
64x4, wider than the eighth Glide's textures went to (Glide64 makes that
one 64x8, the tile repeated into the rest). And 16-bit texels through
the palette, RGBA16 and IA16 colours: each texel's high byte picks its
colour, and the second quad, the same texture with another palette
loaded, must show that palette's colours, not the cached first's.

The same cartridge with a microcode Glide64 does not know must still
run to its end: Glide64 read such a list with another microcode's table,
never met its end, and went round RDRAM for ever.

With --glide64 and --vk, Glide64 on Vulkan must draw what it draws on GL,
within a step: these cartridges, one culling the second quad's back faces
and one changing the primitive colour between the quads and nothing else.
Every pipeline it draws with must have been built at load (strict: a draw
without one aborts), with blending as dynamic state where the device has
it, and in the pipelines; each combiner through its own shader, and
through the shared one; an IA16 texture too (Glide's AI88, taken as it
lies). The combiners a session met must be built at the
next session's load, its draws through their own shaders from the first.

With --vk, the frontend's device is taken away as a frontend does: at
content close, with nothing of GLideN64's left on it under the validation
layer, and twice mid-game (context_destroy, the device destroyed,
context_reset on a new one), after which GLideN64, and Glide64 with
--glide64, draw the frame they draw left alone.

A game can hand the RDP a list of its own beside its display lists
(Killer Instinct Gold's sky is one triangle of one): the triangle's
texture coordinates are the RDP's, in texels, and the scale the display
list's last G_TEXTURE left is not applied to them. The same frame with a
scale of a quarter left as with none.

  gliden64_hle_dl.py --core parallel_n64_libretro.so --gl ./lrhost_gl [--vk ./lrhost_vk] [--glide64]
"""
import argparse, os, re, struct, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from gliden64_ubershader import mips  # noqa: E402

OPTIONS = ["parallel-n64-rspplugin=hle",
           "parallel-n64-cpucore=cached_interpreter",
           "parallel-n64-gliden64-LegacySm64ToolsHacks=enabled"]
FB, DL, VTX, MTX, VP, TEX, UCODE, UDATA = (0x100000, 0x200000, 0x201000, 0x202000, 0x203000,
                                           0x204000, 0x205000, 0x206000)
PAL = 0x204C00  # two palettes, after the largest texture (2 KB)
OWN = 0x203800  # the cartridge's own list for the RDP
WIDTH, HEIGHT = 320, 240
PAYLOAD = 0x4000
FRAMES = 12
# the environment colour and the share of the way to it (of 255) for the
# combine Glide64 does by modifying the texture
INTER_ENV = (255, 0, 0)
INTER_SHARE = 128
# the texture's two values a channel, widened from 5 bits to 8
TEXEL = ((255, 66), (165, 33), (99, 16))


def matrix(rows):
    """an N64 Mtx: the integer halves, then the fractions, s15.16"""
    fixed = [int(round(v * 65536)) & 0xffffffff for row in rows for v in row]
    return (struct.pack(">16H", *[(f >> 16) & 0xffff for f in fixed]) +
            struct.pack(">16H", *[f & 0xffff for f in fixed]))


def vertex(x, y, s, t):
    """F3D: x y z, flag, s t (10.5), r g b a"""
    return struct.pack(">hhhHhhBBBB", x, y, 0, 0, s << 5, t << 5, 255, 255, 255, 255)


def load_palette(cmd, k):
    """palette @k, 256 RGBA16 colours, into the upper half of TMEM"""
    cmd(0xFD000000 | (2 << 19), PAL + 512 * k)                               # SETTIMG RGBA16
    cmd(0xE8000000)
    cmd(0xF5000000 | 256, 7 << 24)                                           # tile 7 at TMEM 0x800
    cmd(0xE6000000)
    cmd(0xF0000000, (7 << 24) | (255 << 14))                                 # LOADTLUT, 256
    cmd(0xE7000000)


def display_list(toggle, inter=False, cull=False, prim=False, two=False, ia=False, shape=None, tlut=False):
    c = []
    cmd = lambda w0, w1=0: c.extend([w0 & 0xffffffff, w1 & 0xffffffff])
    # Glide64 presents a frame when the colour image changes: another
    # image first, nothing drawn to it
    cmd(0xFF000000 | (0 << 21) | (2 << 19) | (WIDTH - 1), FB + 0x80000)
    cmd(0xFF000000 | (0 << 21) | (2 << 19) | (WIDTH - 1), FB)                # SETCIMG RGBA16
    cmd(0xED000000, ((WIDTH * 4) << 12) | (HEIGHT * 4))                     # SETSCISSOR
    # clear, as Mario Kart 64 does: a rectangle in one-cycle mode, opaque,
    # the colour PRIMITIVE. Its render mode forces blending, as that of
    # the quads after it does.
    cmd(0xE7000000)
    cmd(0xEF000000 | (1 << 19) | (6 << 9), 0x0F0A4000)
    cmd(0xFCFFFFFF, 0xFFFDF6FB)
    cmd(0xFA000000, 0x000000FF)
    cmd(0xF6000000 | ((WIDTH * 4) << 12) | (HEIGHT * 4), 0)                  # FILLRECT
    cmd(0xE7000000)
    # one cycle (with @two, two), perspective texturing, point sampled,
    # texels filtered not converted (G_TC_FILT); an opaque surface. With
    # @tlut the texels look their colours up: 2 RGBA16 ones (G_TT_RGBA16),
    # 3 IA16 ones (G_TT_IA16).
    cmd(0xEF000000 | (1 << 20 if two else 0) | (1 << 19) | (int(tlut) << 14) | (6 << 9), 0x0F0A4000)
    if two:
        # TEXEL0 * SHADE, then COMBINED * PRIMITIVE, the alpha likewise
        cmd(0xFC000000 | 0x121803, 0xFF0FFFFF)
        cmd(0xFA000000, 0xC080FFFF)
    elif inter:
        # TEXEL0 a share of the way to ENVIRONMENT, the share PRIMITIVE's
        # alpha: Glide64 works this one into the texture itself
        cmd(0xFC557EAA, 0x11FCFC7E)
        cmd(0xFB000000, (INTER_ENV[0] << 24) | (INTER_ENV[1] << 16) | (INTER_ENV[2] << 8) | 0xFF)
        cmd(0xFA000000, INTER_SHARE)
    elif prim:
        # TEXEL0 * PRIMITIVE, the second quad with another primitive colour
        # and nothing else changed
        cmd(0xFC000000 | 0x119823, 0xFF33FFFF)
        cmd(0xFA000000, 0xFFFFFFFF)
    else:
        cmd(0xFC000000 | 0x121824, 0xFF33FFFF)                               # TEXEL0 * SHADE
    cmd(0xB6000000, 0xFFFFFFFF)                                              # clear geometry mode
    # SHADE | SMOOTH, and with @cull CULL_BACK: the second quad is then
    # wound the other way and only the first is drawn
    cmd(0xB7000000, 0x00002204 if cull else 0x00000204)
    cmd(0x03800010, VP)                                                      # viewport
    cmd(0x01030040, MTX)                                                     # projection, load
    cmd(0x01020040, MTX + 64)                                                # modelview, load
    cmd(0xBB000001, 0xFFFFFFFF)                                              # texture on, tile 0
    # the texture: 32x32 RGBA16 (with @shape, w x h), one block
    # with @ia an IA16 texture (format 3) in place of the RGBA16 one
    tfmt = 3 if ia else 0
    tw, th = shape or (32, 32)
    words = tw // 4                                                          # 64-bit words a row
    cmd(0xFD000000 | (tfmt << 21) | (2 << 19), TEX)
    cmd(0xF5000000 | (tfmt << 21) | (2 << 19), 7 << 24)
    cmd(0xE6000000)
    cmd(0xF3000000, (7 << 24) | ((tw * th - 1) << 12) | ((2048 + words - 1) // words))
    cmd(0xE7000000)
    cmd(0xF5000000 | (tfmt << 21) | (2 << 19) | (words << 9),
        ((th.bit_length() - 1) << 14) | ((tw.bit_length() - 1) << 4))
    cmd(0xF2000000, (0 << 24) | (((tw - 1) * 4) << 12) | ((th - 1) * 4))
    if tlut:
        load_palette(cmd, 0)
    cmd(0x04300040, VTX)                                                     # four vertices
    cmd(0xBF000000, (0 << 16) | (10 << 8) | 20)
    cmd(0xBF000000, (0 << 16) | (20 << 8) | 30)
    if tlut:
        # the same texture, the other palette: the second quad its colours
        load_palette(cmd, 1)
    if toggle:
        cmd(0xBB000000, 0xFFFFFFFF)                                          # texture off
        cmd(0xBB000001, 0xFFFFFFFF)                                          # and on again
    if prim:
        cmd(0xFA000000, 0x8040FFFF)
    cmd(0x04300040, VTX + 64)
    if cull:
        cmd(0xBF000000, (0 << 16) | (20 << 8) | 10)
        cmd(0xBF000000, (0 << 16) | (30 << 8) | 20)
    else:
        cmd(0xBF000000, (0 << 16) | (10 << 8) | 20)
        cmd(0xBF000000, (0 << 16) | (20 << 8) | 30)
    # the frame's last draw: a half-transparent green quad (G_RM_XLU_SURF,
    # the colour PRIMITIVE) across the first quad's edge
    cmd(0xE7000000)
    cmd(0xEF000000 | (1 << 19) | (6 << 9), 0x00504240)
    cmd(0xFCFFFFFF, 0xFFFDF6FB)
    cmd(0xFA000000, 0x00FF0080)
    cmd(0x04300040, VTX + 128)
    cmd(0xBF000000, (0 << 16) | (10 << 8) | 20)
    cmd(0xBF000000, (0 << 16) | (20 << 8) | 30)
    cmd(0xE9000000)                                                          # FULLSYNC
    cmd(0xB8000000)                                                          # ENDDL
    return struct.pack(">%dI" % len(c), *c)


def own_list():
    """What a game hands the RDP itself, beside its display lists: the
    frame cleared, and one textured triangle command (0x0A) whose S and T
    step a quarter of a texel a pixel, a rectangle of the checker from
    (60, 40) to (260, 200)."""
    tex = [0, 0, 8 << 16, 0, 0, 0, 0, 0, 8, 0, 8, 0, 0, 0, 0, 0]
    c = [0x3F000000 | (2 << 19) | (WIDTH - 1), FB,
         0x2D000000, ((WIDTH * 4) << 12) | (HEIGHT * 4),
         0x27000000, 0,
         0x2F000000 | (3 << 20), 0,                                          # fill
         0x37000000, 0,
         0x36000000 | (((WIDTH - 1) * 4) << 12) | ((HEIGHT - 1) * 4), 0,
         0x27000000, 0,
         0x2F000000 | (6 << 9), 0x0F0A4000,                                  # one cycle, opaque
         0x3CFFFFFF, 0xFFFCF279,                                             # TEXEL0
         0x3D000000 | (2 << 19) | 31, TEX,
         0x35000000 | (2 << 19) | (8 << 9), 7 << 24,
         0x33000000, (7 << 24) | (1023 << 12) | 0x100,
         0x35000000 | (2 << 19) | (8 << 9), (5 << 14) | (5 << 4),
         0x32000000, ((31 * 4) << 12) | (31 * 4),
         # the major edge on the left (x 60), M and L at 260, YM at YL
         0x0A800000 | (200 * 4), ((200 * 4) << 16) | (40 * 4),
         260 << 16, 0, 60 << 16, 0, 260 << 16, 0] + tex
    c += [0x29000000, 0]
    return struct.pack(">%dI" % len(c), *c)


def shaped_texel(u, v):
    """the RGBA16 texel at (u, v) of a @shape texture: its own colour each"""
    return (((u * 7) & 31) << 11) | (((v * 5) & 31) << 6) | ((((u + v) * 3 + 4) & 31) << 1) | 1


def tlut_texel(u, v):
    """the 16-bit texel at (u, v) of the TLUT texture: the high byte the
    palette index, the low byte one that read as a colour gives another"""
    return (((u * 7 + v * 13) & 255) << 8) | 0x5a


def palette_colour(i, k):
    """colour @i of palette @k, RGBA5551, none dark, the palettes apart"""
    return ((16 | ((i + 5 * k) & 15)) << 11) | (((i * 5 + 7 * k) & 31) << 6) | ((((i >> 4) * 3 + 11 * k) & 31) << 1) | 1


def cartridge(path, toggle, name, inter=False, known=True, areas=None, step=None, cull=False, prim=False, two=False,
              ia=False, shape=None, tlut=False, vi=None, own=None, every=None, control=0x3002):
    """@areas: what to put in RDRAM in place of this file's own, by address.
    @step: (address, value), the value added to the word there before each
    frame's task, or a list of them. @shape: (w, h), a texture of that size, its texels each
    their own colour, spread over each quad. @vi: [(frame, [(offset,
    value), ...]), ...], VI registers written before that frame's task, as
    a game changing its video mode. @own: a list for the RDP (at OWN) the
    cartridge hands it itself after each frame's task. @every: a power of two,
    the task run in one frame of so many and the picture left as it is in the
    others."""
    t0, t1, t2, t3, t4, t5, s0 = 8, 9, 10, 11, 12, 13, 16
    lui = lambda rt, imm: mips(0x0f, 0, rt, imm)
    ori = lambda rt, rs, imm: mips(0x0d, rs, rt, imm)
    sw = lambda rt, off, base: mips(0x2b, base, rt, off)
    lw = lambda rt, off, base: mips(0x23, base, rt, off)
    bne = lambda rs, rt, off: mips(0x05, rs, rt, off)
    beq = lambda rs, rt, off: mips(0x04, rs, rt, off)
    li = lambda rt, v: [lui(rt, (v >> 16) & 0xffff), ori(rt, rt, v & 0xffff)]

    area = {}
    area[DL] = display_list(toggle, inter, cull, prim, two, ia, shape, tlut)
    tw, th = shape or (32, 32)
    area[VTX] = b"".join(vertex(x, y, s, t) for (x0, y0) in ((-120, -50), (20, -50))
                         for (x, y, s, t) in ((x0, y0, 0, th), (x0 + 100, y0, tw, th),
                                              (x0 + 100, y0 + 100, tw, 0), (x0, y0 + 100, 0, 0)))
    area[VTX] += b"".join(vertex(x, y, 0, 0) for (x, y) in ((-60, -20), (60, -20), (60, 20), (-60, 20)))
    area[MTX] = (matrix([[1 / 160.0, 0, 0, 0], [0, 1 / 120.0, 0, 0], [0, 0, 0.5, 0], [0, 0, 0, 1]]) +
                 matrix([[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0], [0, 0, 0, 1]]))
    area[VP] = struct.pack(">8h", WIDTH * 2, HEIGHT * 2, 0x1ff, 0, WIDTH * 2, HEIGHT * 2, 0x1ff, 0)
    # a checker of four colours, none of them white
    area[TEX] = b"".join(struct.pack(">H", ((0x1f if (u ^ v) & 8 else 0x08) << 11) |
                                     ((0x14 if u & 16 else 0x04) << 6) | ((0x0c if v & 16 else 0x02) << 1) | 1)
                         for v in range(32) for u in range(32))
    if ia:
        # intensity in the high byte, alpha in the low: a checker of four
        # intensities, the alpha a gradient across
        area[TEX] = b"".join(struct.pack(">BB", (0xe0 if (u ^ v) & 8 else 0x30) | (0x18 if u & 16 else 0), 8 * u + 4)
                             for v in range(32) for u in range(32))
    if shape:
        area[TEX] = b"".join(struct.pack(">H", (tlut_texel if tlut else shaped_texel)(u, v))
                             for v in range(th) for u in range(tw))
    if tlut:
        area[PAL] = b"".join(struct.pack(">H", palette_colour(i, k)) for k in (0, 1) for i in range(256))
    # Glide64 tells the microcode by the sum of its first 3072 bytes as
    # words: this is Fast3D's (Super Mario 64)
    area[UCODE] = struct.pack(">I", 0x006bd77f if known else 0).ljust(0x1000, b"\0")
    # how GLideN64 tells Fast3D
    area[UDATA] = (b"\0" * 0x40 + b"RSP SW Version: 2.0D, 04-01-96" + b"\0").ljust(0x800, b"\0")
    if own:
        area[OWN] = own
    area.update(areas or {})
    payload = bytearray(UDATA + 0x800 - DL)
    for addr, data in area.items():
        payload[addr - DL:addr - DL + len(data)] = data

    task = [1, 0, 0, 0, UCODE, 0x1000, UDATA, 0x800, 0, 0, 0, 0, DL, len(area[DL]), 0, 0]
    prog = []
    # PI DMA everything to RDRAM
    prog += li(t0, 0xA4600000) + li(t1, DL) + [sw(t1, 0, t0)]
    prog += li(t1, 0x10000000 + PAYLOAD) + [sw(t1, 4, t0)]
    prog += li(t1, len(payload) - 1) + [sw(t1, 0xC, t0)]
    prog += [lui(t0, 0xA440)]
    for k, v in enumerate([control, FB, WIDTH, 2, 0, 0x03E52239, 0x20D, 0xC15, 0x0C150C15,
                           0x006C02EC, 0x002501FF, 0x000E0204, 0x200, 0x400]):
        prog += li(t2, v) + [sw(t2, 4 * k, t0)]
    # the task, in DMEM where the RSP finds it
    prog += li(t0, 0xA4000FC0)
    for k, v in enumerate(task):
        prog += li(t1, v) + [sw(t1, 4 * k, t0)]
    prog += li(t0, 0xA4040010) + li(t2, 0xA4400010)
    if vi:
        prog += [ori(t4, 0, 0)]
    if every:
        prog += [ori(s0, 0, 0)]
    start = len(prog)
    prog += [lw(t1, 0, t2), ori(t3, 0, 0x200), bne(t1, t3, -3), 0]
    if vi:
        prog += [mips(0x09, t4, t4, 1)]                                              # addiu t4, t4, 1
    for at, registers in vi or ():
        body = [lui(t5, 0xA440)]
        for off, v in registers:
            body += li(t1, v) + [sw(t1, off, t5)]
        prog += [ori(t3, 0, at), bne(t4, t3, len(body) + 1), 0] + body
    if every:
        # to the end of the frame unless it is one of the task's
        gate = len(prog) + 3
        prog += [mips(0x09, s0, s0, 1), mips(0x0c, s0, t3, every - 1), ori(t1, 0, 1), 0, 0]
    # (t0 and t2 are the loop's: the word through t3)
    for address, value in ([step] if isinstance(step, tuple) else step or []):
        prog += li(t3, 0xA0000000 | address) + [lw(t1, 0, t3)]
        prog += li(t3, value) + [(t1 << 21) | (t3 << 16) | (t1 << 11) | 0x21]        # addu t1, t1, t3
        prog += li(t3, 0xA0000000 | address) + [sw(t1, 0, t3)]
    # clear halt and broke: the RSP runs the task
    prog += [ori(t1, 0, 0x5), sw(t1, 0, t0)]
    if own:
        # from RDRAM (XBUS cleared), DPC_START then DPC_END
        prog += li(t5, 0xA4100000) + [ori(t1, 0, 1), sw(t1, 0xC, t5)]
        prog += li(t1, OWN) + [sw(t1, 0, t5)] + li(t1, OWN + len(own)) + [sw(t1, 4, t5)]
    if every:
        prog[gate] = bne(t3, t1, len(prog) - gate - 1)
    prog += [lw(t1, 0, t2), ori(t3, 0, 0x200), beq(t1, t3, -3), 0]
    prog += [beq(0, 0, start - len(prog) - 1), 0]

    image = bytearray(max(0x100000, PAYLOAD + len(payload)))
    image[0:4] = (0x80371240).to_bytes(4, "big")
    image[8:12] = (0x80000400).to_bytes(4, "big")
    image[0x20:0x34] = name.ljust(20).encode("ascii")
    assert 0x40 + 4 * len(prog) <= 0x1000
    for k, word in enumerate(prog):
        image[0x40 + 4 * k:0x40 + 4 * k + 4] = (word & 0xffffffff).to_bytes(4, "big")
    image[PAYLOAD:PAYLOAD + len(payload)] = payload
    with open(path, "wb") as f:
        f.write(image)


def run(host, core, rom, tmp, api, plugin="gliden64", glide64_api="opengl", env_extra=None, quiet=False, options=()):
    dump = tempfile.mkdtemp(dir=tmp)
    env = dict(os.environ, EGL_PLATFORM="surfaceless", LRHOST_SYSTEM_DIR=os.path.join(tmp, "sys"),
               LRHOST_DUMPDIR=dump, LRHOST_DUMP_FROM=str(FRAMES - 4), LRHOST_DUMP_TO=str(FRAMES - 4))
    env.update(env_extra or {})
    # @glide64_api None: the option left out, as a frontend that never set it
    p = subprocess.run([host, core, rom, str(FRAMES)] + OPTIONS + ["parallel-n64-gliden64-API=" + api] +
                       (["parallel-n64-glide64-API=" + glide64_api] if glide64_api else []) +
                       ["parallel-n64-gfxplugin=" + plugin] + list(options),
                       env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
    if p.returncode != 0:
        if not quiet:
            out = p.stdout.decode("utf-8", "replace")
            # a sanitizer's report from its first line: its end alone is the stack
            at = min([i for i in (out.find(m) for m in ("runtime error:", "ERROR: AddressSanitizer",
                                                         "ERROR: LeakSanitizer")) if i >= 0] or [-1])
            sys.stdout.write(out[out.rfind("\n", 0, at) + 1:][:4000] if at >= 0 else out[-2000:])
        raise RuntimeError("exit %d" % p.returncode)
    raws = sorted(f for f in os.listdir(dump) if f.endswith(".raw"))
    if not raws:
        raise RuntimeError("%s presented nothing" % rom)
    with open(os.path.join(dump, raws[-1]), "rb") as f:
        return f.read()


def hazards(host, core, rom, tmp, plugin, options=(), api="opengl"):
    """@plugin on Vulkan under the Khronos validation layer with synchronization
    validation: the errors and hazards it reports, by name, to the host
    destroying its device at close (what is left on it then is an error);
    None without the layer."""
    layers = [d for d in os.environ.get("VK_LAYER_PATH", "").split(os.pathsep) if d]
    layers += ["/usr/share/vulkan/explicit_layer.d", "/usr/local/share/vulkan/explicit_layer.d", "/etc/vulkan/explicit_layer.d"]
    if not any(os.path.isdir(d) and any("khronos_validation" in f.lower() for f in os.listdir(d)) for d in layers):
        return None
    env = dict(os.environ, EGL_PLATFORM="surfaceless", LRHOST_SYSTEM_DIR=os.path.join(tmp, "sys"),
               VK_INSTANCE_LAYERS="VK_LAYER_KHRONOS_validation",
               VK_LAYER_ENABLES="VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT",
               VK_KHRONOS_VALIDATION_DEBUG_ACTION="VK_DBG_LAYER_ACTION_LOG_MSG",
               VK_KHRONOS_VALIDATION_REPORT_FLAGS="error,warn")
    p = subprocess.run([host, core, rom, str(FRAMES)] + OPTIONS + ["parallel-n64-gliden64-API=" + api,
                       "parallel-n64-gfxplugin=" + plugin] + list(options),
                       env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
    found = {}
    for m in re.findall(r"(VUID-[A-Za-z0-9_-]+|SYNC-HAZARD-[A-Z-]+)", p.stdout.decode("utf-8", "replace")):
        found[m] = found.get(m, 0) + 1
    if p.returncode != 0:
        found["exit %d" % p.returncode] = 1
    return found


def device_reset(host, core, rom, tmp, api, plugin="gliden64", glide64_api="opengl", options=()):
    """@plugin on Vulkan with its device taken away mid-game and another made,
    twice (LRHOST_VK_RESET_EVERY: context_destroy, the device destroyed,
    context_reset on a new one, as a frontend setting its video driver up
    again): whether it runs to its end and draws the frame it draws left
    alone, and a word on it."""
    try:
        want = run(host, core, rom, tmp, api, plugin, glide64_api, None, True, options)
        got = run(host, core, rom, tmp, api, plugin, glide64_api, {"LRHOST_VK_RESET_EVERY": "5"}, True, options)
    except RuntimeError as e:
        return False, str(e)
    return got == want, "the same frame" if got == want else "another frame"


def pixel(frame, x, y):
    """a pixel of the 640x480 frame, as three bytes"""
    return frame[(y * 640 + x) * 4:(y * 640 + x) * 4 + 3]


def modified_exactly(frame):
    """The first quad's top and bottom rows of texels, clear of the quad
    drawn over its middle: each channel is one of the two values the
    combine gives at eight bits, within a step, and both are there. With
    the texture cut to four bits a channel they are up to 8 off."""
    want = [[t + (e - t) * INTER_SHARE / 255.0 for t in ch] for ch, e in zip(TEXEL, INTER_ENV)]
    seen = [set(), set(), set()]
    worst = 0.0
    for y in (165, 315):
        for x in range(92, 280, 4):
            if (x - 80) % 50 < 8 or (x - 80) % 50 > 42:
                continue  # near a texel edge
            px = pixel(frame, x, y)
            for c in range(3):
                got = px[2 - c]  # the dump is BGRA
                off = [abs(got - w) for w in want[c]]
                worst = max(worst, min(off))
                seen[c].add(off.index(min(off)))
    return worst <= 1.0 and all(len(s) == 2 for s in seen), worst


def sampled_exactly(frame, shape, bgra, colour=shaped_texel, second=False):
    """The first quad (with @second, the second), its edges found in the
    frame (the background is black, no texel is), clear of the quad drawn
    over its middle and of texel edges: each pixel the colour (@colour of
    the texel's u, v) the quad's coordinates put there, within two steps.
    A texture made at another size, or its coordinates scaled for another,
    puts other texels there."""
    tw, th = shape
    dark = lambda x, y: max(pixel(frame, x, y)) < 8
    row, col = 160, (450 if second else 150)
    left = next((x for x in range(320 if second else 0, 640 if second else 320) if not dark(x, row)), None)
    top = next((y for y in range(0, 480) if not dark(col, y)), None)
    if left is None or top is None:
        return False, "no quad"
    right = next(x for x in range(left, 640) if dark(x, row))
    bottom = next(y for y in range(top, 480) if dark(col, y))
    worst, n = 0, 0
    for y in range(top, bottom):
        if 180 <= y <= 300:
            continue  # the quad drawn over the middle
        fv = (y - top + 0.5) * th / float(bottom - top)
        if fv % 1 < 0.25 or fv % 1 > 0.75:
            continue
        for x in range(left, right, 2):
            fu = (x - left + 0.5) * tw / float(right - left)
            if fu % 1 < 0.25 or fu % 1 > 0.75:
                continue
            t = colour(int(fu) % tw, int(fv) % th)
            # an RGBA5551 texel, or (an IA one) the three channels as they are
            want = t if isinstance(t, tuple) else [((t >> sh) & 31) << 3 | ((t >> sh) & 31) >> 2 for sh in (11, 6, 1)]
            px = pixel(frame, x, y)
            got = (px[2], px[1], px[0]) if bgra else (px[0], px[1], px[2])
            worst = max(worst, max(abs(g - w) for g, w in zip(got, want)))
            n += 1
    return worst <= 2 and n > 1000, "%d pixels, %d of 255 off at most" % (n, worst)


def same_frame(gl, vk):
    """GL's BGRA frame and Vulkan's RGBA one: every channel within a step,
    and something drawn"""
    if len(gl) != len(vk):
        return False, "sizes %d and %d" % (len(gl), len(vk))
    worst, colours = 0, set()
    for i in range(0, len(gl), 4):
        g = (gl[i + 2], gl[i + 1], gl[i])
        v = (vk[i], vk[i + 1], vk[i + 2])
        worst = max(worst, abs(g[0] - v[0]), abs(g[1] - v[1]), abs(g[2] - v[2]))
        if len(colours) < 16:
            colours.add(v)
    return worst <= 1 and len(colours) > 4, "%d of 255 off at most, %d colours" % (worst, len(colours))


def white_share(frame):
    """the share of pixels that are white, either channel order"""
    px = len(frame) // 4
    white = sum(1 for i in range(0, len(frame), 4) if frame[i] >= 0xf0 and frame[i + 1] >= 0xf0 and frame[i + 2] >= 0xf0)
    return white / float(px)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--gl", required=True)
    ap.add_argument("--vk")
    ap.add_argument("--glide64", action="store_true", help="Glide64's texture modifications too")
    a = ap.parse_args()
    a.core = os.path.abspath(a.core)
    failures = 0
    with tempfile.TemporaryDirectory() as tmp:
        roms = {}
        for label, toggle, name in (("plain", False, "GLIDEN64 HLE DL"), ("toggled", True, "GLIDEN64 HLE DL"),
                                    ("sm64", True, "SUPER MARIO 64")):
            roms[label] = os.path.join(tmp, label + ".z64")
            cartridge(roms[label], toggle, name)
        hosts = [("opengl", a.gl)] + ([("vulkan", a.vk)] if a.vk else [])
        for api, host in hosts:
            frames = dict((label, run(os.path.abspath(host), a.core, rom, tmp, api)) for label, rom in roms.items())
            plain_white = white_share(frames["plain"])
            checks = (("textured", plain_white < 0.01, "%.1f%% white" % (100 * plain_white)),
                      ("texture off and on", frames["toggled"] == frames["plain"], "same as without"),
                      ("SM64 editor hack, SM64 only", frames["sm64"] != frames["plain"], "differs on SUPER MARIO 64"),
                      # over the first quad and over the background beside it
                      ("blended at the frame's end", pixel(frames["plain"], 240, 240) != pixel(frames["plain"], 320, 240),
                       "%s over the quad, %s over the background" % (pixel(frames["plain"], 240, 240).hex(),
                                                                     pixel(frames["plain"], 320, 240).hex())))
            for what, ok, detail in checks:
                print("%-7s %-28s %s (%s)" % (api, what, "ok" if ok else "FAIL", detail))
                failures += 0 if ok else 1
            if api == "vulkan":
                # the frontend destroys its device at content close, at a
                # fullscreen toggle and when it is lost: GLideN64 must have
                # let go of all it made on it by then, and draw on with the
                # next. It kept its images, pipelines and command buffers
                # past context_destroy and freed them through a device
                # that was gone.
                found = hazards(os.path.abspath(host), a.core, roms["plain"], tmp, "gliden64", (), "vulkan")
                if found is None:
                    print("vulkan  validation skipped: the Khronos validation layer is not installed")
                else:
                    print("%-7s %-28s %s (%s)" % (api, "nothing left on the device", "ok" if not found else "FAIL",
                                                  " ".join("%s:%d" % kv for kv in sorted(found.items())) or "no error or hazard"))
                    failures += 0 if not found else 1
                ok, detail = device_reset(os.path.abspath(host), a.core, roms["plain"], tmp, api)
                print("%-7s %-28s %s (%s)" % (api, "a new device mid-game", "ok" if ok else "FAIL", detail))
                failures += 0 if ok else 1
            # texture enhancement (GLideNHQ, its filters on threads), and an
            # exit that frees its buffers once: each must draw and exit 0
            for enh in ("HQ2X", "4xBRZ"):
                try:
                    f = run(os.path.abspath(host), a.core, roms["plain"], tmp, api, quiet=True,
                            options=("parallel-n64-gliden64-txEnhancementMode=" + enh,
                                     "parallel-n64-gliden64-txFilterMode=Smooth filtering 1"))
                    ok, detail = f != frames["plain"], "drawn enhanced, exited 0" if f != frames["plain"] else "not enhanced"
                except RuntimeError as e:
                    ok, detail = False, str(e)
                print("%-7s %-28s %s (%s)" % (api, enh + " textures", "ok" if ok else "FAIL", detail))
                failures += 0 if ok else 1
        if a.glide64:
            # a microcode Glide64 does not know: it reads the list with
            # another's table, where this list's end is no end
            rom = os.path.join(tmp, "unknown.z64")
            cartridge(rom, False, "GLIDEN64 HLE DL", known=False)
            env = dict(os.environ, EGL_PLATFORM="surfaceless", LRHOST_SYSTEM_DIR=os.path.join(tmp, "sys"))
            try:
                p = subprocess.run([os.path.abspath(a.gl), a.core, rom, str(FRAMES)] + OPTIONS
                                   + ["parallel-n64-gfxplugin=glide64"], env=env, stdout=subprocess.PIPE,
                                   stderr=subprocess.STDOUT, timeout=60)
                ok, detail = p.returncode == 0, "exit %d" % p.returncode
            except subprocess.TimeoutExpired:
                ok, detail = False, "still running after 60 s"
            print("glide64 %-28s %s (%s)" % ("a list that never ends", "ok" if ok else "FAIL", detail))
            failures += 0 if ok else 1
            rom = os.path.join(tmp, "inter.z64")
            cartridge(rom, False, "GLIDEN64 HLE DL", inter=True)
            ok, worst = modified_exactly(run(os.path.abspath(a.gl), a.core, rom, tmp, "opengl", "glide64"))
            print("glide64 %-28s %s (%.1f of 255 off at most)" % ("texture modified at 8 bits", "ok" if ok else "FAIL", worst))
            failures += 0 if ok else 1
            # textures of other shapes than square: twice as wide, four
            # times as high, and sixteen times as wide, past the eighth
            # Glide's textures go to (made a quarter as high again as the
            # tile, it repeated into the rest)
            for shape in ((32, 16), (8, 32), (64, 4)):
                srom = os.path.join(tmp, "shape%dx%d.z64" % shape)
                cartridge(srom, False, "GLIDEN64 HLE DL", shape=shape)
                for api, host, extra in (("GL", a.gl, None),) + ((("Vulkan", a.vk, {"GLIDEN64_VULKAN_STRICT": "1"}),) if a.vk else ()):
                    frame = run(os.path.abspath(host), a.core, srom, tmp, "opengl", "glide64",
                                "vulkan" if api == "Vulkan" else "opengl", extra)
                    ok, detail = sampled_exactly(frame, shape, api == "GL")
                    print("glide64 %-28s %s (%s)" % ("%s, a %dx%d texture" % ((api,) + shape), "ok" if ok else "FAIL", detail))
                    failures += 0 if ok else 1
            # 16-bit texels through the palette (G_TT_RGBA16): each texel's
            # high byte picks the colour. The same texture again with
            # another palette must be looked up afresh, not taken from the
            # cache as the first quad's.
            # With IA16 colours (G_TT_IA16) the intensity is the palette
            # entry's high byte.
            looks = {2: lambda u, v, k: palette_colour(tlut_texel(u, v) >> 8, k),
                     3: lambda u, v, k: (palette_colour(tlut_texel(u, v) >> 8, k) >> 8,) * 3}
            for mode, kind in ((2, "RGBA16"), (3, "IA16")):
                trom = os.path.join(tmp, "tlut16_%d.z64" % mode)
                cartridge(trom, False, "GLIDEN64 HLE DL", shape=(32, 16), tlut=mode)
                for api, host, extra in (("GL", a.gl, None),) + ((("Vulkan", a.vk, {"GLIDEN64_VULKAN_STRICT": "1"}),) if a.vk else ()):
                    frame = run(os.path.abspath(host), a.core, trom, tmp, "opengl", "glide64",
                                "vulkan" if api == "Vulkan" else "opengl", extra)
                    for k in (0, 1):
                        look = lambda u, v, k=k, mode=mode: looks[mode](u, v, k)
                        ok, detail = sampled_exactly(frame, (32, 16), api == "GL", look, k == 1)
                        print("glide64 %-28s %s (%s)" % ("%s, %s TLUT, palette %d" % (api, kind, k), "ok" if ok else "FAIL", detail))
                        failures += 0 if ok else 1
            if a.vk:
                # Glide64 on Vulkan draws what it draws on GL
                # and back faces culled: the second quad's
                culling = os.path.join(tmp, "culling.z64")
                cartridge(culling, False, "GLIDEN64 HLE DL", cull=True)
                prims = os.path.join(tmp, "prim.z64")
                cartridge(prims, False, "GLIDEN64 HLE DL", prim=True)
                twos = os.path.join(tmp, "two.z64")
                cartridge(twos, False, "GLIDEN64 HLE DL", two=True)
                ias = os.path.join(tmp, "ia.z64")
                cartridge(ias, False, "GLIDEN64 HLE DL", ia=True)
                # strict: a draw whose pipeline was not built at load aborts;
                # blending as dynamic state where the device has it, and not
                strict = {"GLIDEN64_VULKAN_STRICT": "1"}
                # (some 160 pipelines there: those drawn with are built, and
                # a state that is not among them aborts)
                no_eds3 = {"GLIDEN64_VULKAN_STRICT": "1", "GLIDEN64_VULKAN_NO_EDS3": "1", "GLIDEN64_VULKAN_NO_PREWARM": "1"}
                # every combiner through the shared shader (by default each
                # draws through its own, waited for under lrhost)
                generic = {"GLIDEN64_VULKAN_STRICT": "1", "GLIDEN64_VULKAN": "generic"}
                for label, path, extra in (("plain", roms["plain"], strict), ("toggled", roms["toggled"], strict),
                                           ("inter", rom, strict), ("culling", culling, strict),
                                           ("primitive colour", prims, strict), ("blending in pipelines", roms["plain"], no_eds3),
                                           ("two cycles", twos, strict), ("IA texture", ias, strict),
                                           ("shared shader", roms["plain"], generic), ("shared shader, inter", rom, generic),
                                           ("shared shader, two cycles", twos, generic)):
                    gl = run(os.path.abspath(a.gl), a.core, path, tmp, "opengl", "glide64")
                    vk = run(os.path.abspath(a.vk), a.core, path, tmp, "opengl", "glide64", "vulkan", extra)
                    ok, detail = same_frame(gl, vk)
                    if label == "culling" and ok:
                        # the second quad's middle as the background, the first quad's not
                        ok = pixel(vk, 400, 300) == pixel(vk, 600, 50) and pixel(vk, 200, 300) != pixel(vk, 600, 50)
                        detail += ", second quad culled" if ok else ", the wrong quad culled"
                    if label == "primitive colour" and ok:
                        # each quad with its own
                        ok = pixel(vk, 200, 300) != pixel(vk, 400, 300)
                        detail += ", the quads differ" if ok else ", the quads the same"
                    print("glide64 %-28s %s (%s)" % ("on Vulkan, " + label, "ok" if ok else "FAIL", detail))
                    failures += 0 if ok else 1
                ok, detail = device_reset(os.path.abspath(a.vk), a.core, roms["plain"], tmp, "opengl", "glide64", "vulkan")
                print("glide64 %-28s %s (%s)" % ("on Vulkan, a new device", "ok" if ok else "FAIL", detail))
                failures += 0 if ok else 1
                # a frontend on Vulkan refuses OpenGL: Glide64 with the API
                # option left out (Automatic), and even set to OpenGL, must
                # still load, on Vulkan, and draw what it draws asked for it
                want = run(os.path.abspath(a.vk), a.core, roms["plain"], tmp, "opengl", "glide64", "vulkan")
                for label, opt in (("API option left out", None), ("API option OpenGL", "opengl")):
                    try:
                        got = run(os.path.abspath(a.vk), a.core, roms["plain"], tmp, "opengl", "glide64", opt, None, True)
                        ok, detail = got == want, "the frame Vulkan asked for gives" if got == want else "another frame"
                    except RuntimeError as e:
                        ok, detail = False, str(e)
                    print("glide64 %-28s %s (%s)" % ("Vulkan frontend, " + label, "ok" if ok else "FAIL", detail))
                    failures += 0 if ok else 1
                # the combiners a session met are asked for at the next one's
                # load, and nothing waits for them: as a frontend runs it, the
                # shared shaders are all there (strict "1"); a test host, which
                # waits for those asked for ahead, draws every one through its
                # own pipeline from the first frame (strict "own" aborts
                # otherwise), and a first run cannot; where blending is in
                # the pipelines, each asked for with the blend functions its
                # combiner drew with
                for label, sysdir, runs in (("next session's own shaders", "journal",
                                             (("1", True, True), ("own", False, True))),
                                            ("same, blending in pipelines", "journal_noeds3",
                                             (("1", True, True), ("own", False, True))),
                                            ("first session's, for contrast", "fresh", (("own", False, False),))):
                    ok = True
                    for mode, frontend, want in runs:
                        extra = {"LRHOST_SYSTEM_DIR": os.path.join(tmp, sysdir), "GLIDEN64_VULKAN_STRICT": mode}
                        if sysdir.endswith("noeds3"):
                            extra.update(GLIDEN64_VULKAN_NO_EDS3="1", GLIDEN64_VULKAN_NO_PREWARM="1")
                        if frontend:
                            extra["LRHOST_AS_FRONTEND"] = "1"
                        try:
                            run(os.path.abspath(a.vk), a.core, twos, tmp, "opengl", "glide64", "vulkan", extra, not want)
                            ran = True
                        except RuntimeError:
                            ran = False
                        ok = ok and ran == want
                    print("glide64 %-28s %s" % ("on Vulkan, " + label, "ok" if ok else "FAIL"))
                    failures += 0 if ok else 1
        # A display list that leaves a texture scale (G_TEXTURE, and
        # nothing drawn), then the cartridge's own triangle for the RDP:
        # its S and T are in texels whatever that scale is
        frames = {}
        for scale in (0, 0x4000):
            rom = os.path.join(tmp, "own%x.z64" % scale)
            dl = struct.pack(">4I", 0xBB000001, (scale << 16) | scale, 0xB8000000, 0)
            cartridge(rom, False, "GLIDEN64 HLE DL", areas={DL: dl}, own=own_list())
            for api, host in hosts:
                frames[scale, api] = run(host, a.core, rom, tmp, api)
        for api, host in hosts:
            f = frames[0, api]
            # the checker's colours inside the triangle, the clear around it
            inside = set(pixel(f, 2 * x, 2 * y) for y in range(50, 190, 7) for x in range(70, 250, 7))
            outside = set(pixel(f, 2 * x, 2 * y) for (x, y) in ((20, 20), (300, 120), (160, 220)))
            ok = f == frames[0x4000, api] and len(inside) >= 4 and outside == {b"\0\0\0"}
            print("%-8s %-7s an RDP triangle of the game's own after a texture scale %s (%d colours)"
                  % ("gliden64", api, "ok" if ok else "FAIL", len(inside)))
            failures += 0 if ok else 1
    print("%d failed" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
