#!/usr/bin/env python3
"""GLideN64's Vulkan backend draws what its OpenGL backend draws.

The same content, frame by frame and pixel by pixel: the generated cartridge
of combine modes, and krom's ROMs that draw, on GL and on Vulkan, with every
combiner through the generic shader (generic) and with the combiners' own
pipelines (own). Any pixel off by more than one step fails.

lrhost_vk keeps the pointer set_image() is given and reads it at
video_refresh, as a frontend does: a run whose image is a local of the
renderer's, gone by then, ends there.

A card that is full: with each allocation after the renderer's own refused
in turn (lrhost_vk's LRHOST_VK_FAIL_ALLOC), the run goes on to its end.
With one of the renderer's own refused the game runs with nothing drawn,
and is drawn again on the frontend's next device.

The colour copy puts the same picture in RDRAM from both, at the N64's own
resolution, where the game's buffer is read as it is, and at twice that,
where it is scaled down first.

  gliden64_vulkan.py --core parallel_n64_libretro.so --gl ./lrhost_gl --vk ./lrhost_vk [--roms krom-roms]
"""
import argparse, os, re, struct, subprocess, sys, tempfile
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gliden64_ubershader as cart
import gliden64_hle_dl as dl

OPTIONS = ["parallel-n64-gfxplugin=gliden64", "parallel-n64-rspplugin=hle",
           "parallel-n64-cpucore=cached_interpreter"]
TOLERANCE = 1


def run(host, core, rom, tmp, name, frames, api, env_extra, options=()):
    # one directory, so that the pipeline cache warms up across the runs
    sysdir = os.path.join(tmp, "sys")
    dump = os.path.join(tmp, name)
    os.makedirs(sysdir, exist_ok=True)
    os.makedirs(dump, exist_ok=True)
    env = dict(os.environ, EGL_PLATFORM="surfaceless", LRHOST_SYSTEM_DIR=sysdir, LRHOST_DUMPDIR=dump, GLIDEN64_VULKAN_STRICT="1",
               LRHOST_DUMP_FROM="1", LRHOST_DUMP_TO=str(frames))
    env.update(env_extra)
    p = subprocess.run([host, core, rom, str(frames)] + OPTIONS + list(options) + ["parallel-n64-gliden64-API=" + api],
                       env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
    if p.returncode != 0:
        sys.stdout.write(p.stdout.decode("utf-8", "replace")[-2000:])
        raise RuntimeError("exit %d" % p.returncode)
    out = {}
    for f in sorted(os.listdir(dump)):
        if f.endswith(".raw"):
            with open(os.path.join(dump, f), "rb") as h:
                out[f] = h.read()
    return out


def culling_cartridge(path, resize=False, shadow=False, gamma=False, modes=False, feedback=False, levels=False):
    """An F3D task, run by the HLE RSP: triangles of both windings, under each
    cull mode, both faces culled among them. The other test content goes straight to the RDP and never culls.
    With resize the game's image changes width every few frames. With shadow
    the rows are depth tested at three depths and a texrect then reads the
    depth image, which a game named BEETLE draws as a shadow map through the
    z and palette lookup textures. With gamma the VI asks for gamma correction,
    which GLideN64 does as a post-processing pass. With modes, and shadow,
    sloped triangles come over the rows in each of the N64's depth modes,
    near enough to them for the slope to matter, writing depth or not and
    blended or not; one is drawn into the depth image itself; and more go
    through all of it, which show what depths it left; then rects of a depth
    of their own. (The texrect is left out.) With feedback two texrects read
    frame buffers: one drawn before this one, and this one itself. With levels
    there are none of the triangles but a floor and a wall that go off into
    the distance, of a texture with four levels of detail, each mostly of a
    colour of its own, mixed by the level as games mix them."""
    t0, t1, t2, t3, t4, t5, t6, t7 = 8, 9, 10, 11, 12, 13, 14, 15
    mips = cart.mips
    FB, FB2, ZB, DATA = 0x100000, 0x140000, 0x180000, 0x200000
    W, H = cart.WIDTH, cart.HEIGHT
    lui = lambda rt, imm: mips(0x0f, 0, rt, imm)
    ori = lambda rt, rs, imm: mips(0x0d, rs, rt, imm)
    sw = lambda rt, off, base: mips(0x2b, base, rt, off)
    lw = lambda rt, off, base: mips(0x23, base, rt, off)
    bne = lambda rs, rt, off: mips(0x05, rs, rt, off)
    beq = lambda rs, rt, off: mips(0x04, rs, rt, off)
    li = lambda rt, v: [lui(rt, (v >> 16) & 0xffff), ori(rt, rt, v & 0xffff)]

    UCODE_TEXT, PROJ, VIEWPORT, MODEL, VERTS, PAL, DLIST, TEXELS = 0x0, 0x1000, 0x1040, 0x1060, 0x1100, 0x2000, 0x2800, 0x6000
    text = b"RSP SW Version: 2.0D, 04-01-96\n".ljust(0x800, b"\0")
    proj = struct.pack(">32H", *([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 100] + [0] * 16))  # units of 1%
    model = struct.pack(">32H", *([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1] + [0] * 16))
    viewport = struct.pack(">8h", W * 2, H * 2, 511, 0, W * 2, H * 2, 511, 0)

    def vtx(x, y, r, g, b, z=0):
        return struct.pack(">3hH2h4B", x, y, z, 0, 0, 0, r, g, b, 255)

    # counter-clockwise on the left half, clockwise on the right, one row per cull mode
    verts = b""
    tris = []
    # (the last row culls both faces: nothing of it is drawn)
    rows = [(0, (255, 0, 0), (0, 255, 0)), (0x2000, (0, 0, 255), (255, 255, 0)), (0x1000, (255, 0, 255), (0, 255, 255)),
            (0x3000, (255, 128, 0), (128, 0, 255))]
    for r, (cull, left, right) in enumerate(rows):
        y0 = 70 - 60 * r
        for c, colour in enumerate((left, right)):
            x0 = -80 + 80 * c
            a, b, d = (x0 - 30, y0 - 20), (x0 + 30, y0 - 20), (x0, y0 + 20)
            if gamma:  # mid tones, which gamma changes
                colour = tuple(v * 120 // 255 for v in colour)
            for p in ((a, b, d) if c == 0 else (a, d, b)):
                verts += vtx(p[0], p[1], *colour, z=(40 * r - 40) if shadow else 0)
        tris.append(cull)
    if levels:
        # w is 100 more than z. (The texture's steps are across the screen
        # rather than down it: Vulkan's shader has the level of those alone,
        # and a sampler of either.)
        proj = struct.pack(">32H", *([1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 1, 0, 0, 0, 100] + [0] * 16))
        tris, verts = [], b""
        for corners in (((-1000, -90, 0, -1000, 0), (1000, -90, 0, 1000, 0), (1000, -90, 900, 1000, 20), (-1000, -90, 900, -1000, 20)),
                        ((-80, -40, 0, 0, 0), (-80, 90, 0, 0, 30), (300, 500, 900, 900, 30), (300, -40, 900, 900, 0))):
            for x, y, z, s, t in corners:
                verts += struct.pack(">3hH2h4B", x, y, z, 0, s * 32, t * 32, 255, 255, 255, 255)
    # over each row, a pair a layer: the planes of the row before, further or nearer by a little
    layers = []
    if modes:
        DEC, INTER, XLU, CMP, UPD, FORCE = 0xC00, 0x400, 0x800, 0x10, 0x20, 0x4000
        for layer, (dx, slope, away, blend) in enumerate((
                (0, 0, (0, 0), (0x00552008 | CMP | UPD,) * 4),
                (0, 0, (0, 0), (0x00552008 | DEC | CMP, 0x00552008 | DEC | CMP | UPD,
                                0x00552008 | INTER | CMP | UPD, 0x00552008 | INTER | CMP)),
                (9, 1, (1, -1), (0x00552008 | INTER | CMP | UPD, 0x00552008 | DEC | CMP,
                                 0x00500048 | FORCE | XLU | CMP | UPD, 0x005A0048 | FORCE | XLU | CMP | UPD)),
                (18, 1, (-2, 2), (0x005A0048 | FORCE | INTER | CMP | UPD, 0x00552008 | DEC | CMP | UPD,
                                  0x00552008 | UPD, 0x00500048 | FORCE | DEC | CMP)),
                (24, -1, (0, 1), (0x00552008 | CMP | UPD,) * 4))):
            for r in range(4):
                y0 = 70 - 60 * r
                for c in range(2):
                    x0 = -80 + 80 * c + dx
                    shade = [(60 * (layer + 1) + 40 * r) % 256, (90 * layer + 70 * c) % 256, (200 - 45 * layer) % 256]
                    for x, y in ((x0 - 30, y0 - 20), (x0 + 30, y0 - 20), (x0, y0 + 20)):
                        z = 40 * r - 60 + away[c] + slope * (x - x0) // 6
                        verts += vtx(x, y, *shade, z=z)[:-1] + bytes([255 if layer < 2 else 140])
                layers.append(blend[r])

    cmds = []
    if shadow:  # clear the depth image the way games do
        cmds += [0xFE000000, ZB,
                 0xFF100000 | (W - 1), ZB,
                 0xED000000, ((W * 4) << 12) | (H * 4),
                 0xEF300000, 0,
                 0xF7000000, 0xFFFCFFFC,
                 0xF6000000 | ((W - 1) << 14) | ((H - 1) << 2), 0,
                 0xE7000000, 0]
    if feedback:  # another frame buffer first: a colour, and a row of triangles
        cmds += [0xFF100000 | (W - 1), FB2,
                 0xED000000, ((W * 4) << 12) | (H * 4),
                 0xEF300000, 0,
                 0xF7000000, 0x18C718C7,
                 0xF6000000 | ((W - 1) << 14) | ((H - 1) << 2), 0,
                 0xE7000000, 0,
                 0xEF000000 | (2 << 12), 0,
                 0xFCFFFFFF, 0xFFFE793C,
                 0x03800010, DATA + VIEWPORT,
                 0x01030040, DATA + PROJ,
                 0x01020040, DATA + MODEL,
                 0xB6000000, 0xFFFFFFFF, 0xB7000000, 0x0204,
                 0x04000000 | (5 << 20) | 96, DATA + VERTS + 96,
                 0xBF000000, (0 << 16) | (10 << 8) | 20, 0xBF000000, (30 << 16) | (40 << 8) | 50,
                 0xE7000000, 0]
    cmds += [0xFF100000 | (W - 1), FB,
            0xED000000, ((W * 4) << 12) | (H * 4),
            0xEF300000, 0,
            0xF7000000, 0x00010001,
            0xF6000000 | ((W - 1) << 14) | ((H - 1) << 2), 0,
            0xE7000000, 0,
            0xEF000000 | (2 << 12), 0x00552078 if shadow else 0,
            0xFCFFFFFF, 0xFFFE793C,
            0x03800010, DATA + VIEWPORT,
            0x01030040, DATA + PROJ,
            0x01020040, DATA + MODEL]
    for r, cull in enumerate(tris):
        cmds += [0xB6000000, 0xFFFFFFFF,
                 0xB7000000, 0x0204 | cull | (1 if shadow else 0),
                 0x04000000 | (5 << 20) | 96, DATA + VERTS + r * 96]
        cmds += [0xBF000000, (0 << 16) | (10 << 8) | 20]
        cmds += [0xBF000000, (30 << 16) | (40 << 8) | 50]
    for k, low in enumerate(layers):
        if k == 3 * 4:  # a triangle's colour as depth, in the depth image
            cmds += [0xE7000000, 0, 0xFF100000 | (W - 1), ZB,
                     0xEF000000 | (2 << 12), 0x00552008,
                     0xB6000000, 0xFFFFFFFF, 0xB7000000, 0x0205,
                     0x04000000 | (5 << 20) | 96, DATA + VERTS + 96, 0xBF000000, (0 << 16) | (10 << 8) | 20,
                     0xE7000000, 0, 0xFF100000 | (W - 1), FB]
        cmds += [0xE7000000, 0, 0xEF000000 | (2 << 12), low,
                 0xB6000000, 0xFFFFFFFF, 0xB7000000, 0x0205,
                 0x04000000 | (5 << 20) | 96, DATA + VERTS + (4 + k) * 96,
                 0xBF000000, (0 << 16) | (10 << 8) | 20, 0xBF000000, (30 << 16) | (40 << 8) | 50]
    # rects of one depth and slope, in the same modes, across the rows' left halves
    for k, (low, z, dz) in enumerate((((0x0055200C | 0xC30), 0x3400, 0x200), (0x0055200C | 0x430, 0x3300, 0x400),
                                      (0x0055200C | 0x030, 0x3200, 0x100), (0x005A004C | 0x4830, 0x3000, 0x100),
                                      (0x0055200C | 0xC30, 0x3000, 0x080)) if modes else ()):
        x, y = 20 + 26 * k, 24 + 9 * k
        cmds += [0xE7000000, 0, 0xEF000000 | (2 << 12), low, 0xFCFFFFFF, 0xFFFDF6FB,
                 0xFA000000, (0x30D02080 + 0x28006600 * k) & 0xffffffff, 0xEE000000, (z << 16) | dz,
                 0xF6000000 | ((x + 40) * 4) << 12 | ((y + 150) * 4), (x * 4) << 12 | (y * 4)]
    # 32 by 32 pixels of each, about a triangle's edges, twice as large
    for k, (source, s, t) in enumerate(((FB2, 64, 96), (FB, 64, 24)) if feedback else ()):
        x = 40 + 120 * k
        area = ((s * 4) << 12) | (t * 4), (((s + 31) * 4) << 12) | ((t + 31) * 4)
        cmds += [0xE7000000, 0,
                 0xEF000000 | 0x2C00, 0x0F0A4000,
                 0xFCFFFFFF, 0xFFFCF279,
                 0xFD100000 | (W - 1), source,
                 0xF5101000, 0x07080200,
                 0xF4000000 | area[0], 0x07000000 | area[1],
                 0xF5101000, 0x00080200,
                 0xF2000000 | area[0], area[1],
                 0xE4000000 | (((x + 64) * 4) << 12) | (220 * 4), (x * 4) << 12 | (156 * 4),
                 0xB4000000, ((s * 32) << 16) | (t * 32),
                 0xB3000000, (0x200 << 16) | 0x200]
    texels = b""
    if levels:
        # each level a tile, half the size of the one before
        cmds += [0xE7000000, 0]
        words = 0
        for k in range(4):
            size = 32 >> k
            line = max(1, size // 4)
            cmds += [0xFD100000 | (size - 1), DATA + TEXELS + len(texels),
                     0xF5100000 | (line << 9) | words, 7 << 24, 0xE6000000, 0,
                     0xF4000000, (7 << 24) | ((size - 1) * 4) << 12 | (size - 1) * 4, 0xE7000000, 0,
                     0xF5100000 | (line << 9) | words, (k << 24) | (5 - k) << 14 | k << 10 | (5 - k) << 4 | k,
                     0xF2000000, (k << 24) | ((size - 1) * 4) << 12 | (size - 1) * 4]
            words += line * size
            r_, g_, b_ = ((28, 8, 6), (8, 26, 6), (6, 8, 29), (28, 26, 8))[k]
            texels += b"".join(struct.pack(">H", (r_ ^ (7 if (u ^ v) & 1 else 0)) << 11 | (g_ ^ (u * 7 // size)) << 6
                                           | (b_ ^ (v * 5 // size)) << 1 | 1) for v in range(size) for u in range(size))
            texels += b"\0" * (-len(texels) % 8)
        a, b, c, d = 2, 1, 13, 1  # (texel 1 - texel 0) * the level's fraction + texel 0, then as it is
        cmds += [0xEF000000 | 1 << 20 | 1 << 19 | 1 << 16 | 2 << 12 | 6 << 9, 0,
                 0xFC000000 | a << 20 | c << 15 | 7 << 12 | 7 << 9 | 15 << 5 | 31,
                 b << 28 | d << 15 | 7 << 12 | 6 << 9 | 15 << 24 | 7 << 21 | 7 << 18 | 0 << 6 | 7 << 3 | 0,
                 0xBB000000 | 3 << 11 | 1, 0xFFFFFFFF,
                 0xB6000000, 0xFFFFFFFF, 0xB7000000, 0x0204]
        for quad in range(2):
            cmds += [0x04000000 | (3 << 20) | 64, DATA + VERTS + 64 * quad,
                     0xBF000000, (0 << 16) | (10 << 8) | 20, 0xBF000000, (0 << 16) | (20 << 8) | 30]
    if shadow and not modes:
        cmds += [0xE7000000, 0,
                 0xFD100000, DATA + PAL,              # the TLUT, to TMEM's upper half
                 0xF5000100, 0x07000000,
                 0xF0000000, 0x073FC000,
                 0xE7000000, 0,
                 0xFD100000 | (W - 1), ZB,            # the depth image as the texture
                 0xF8000000, 0x2040C0FF,
                 0xE4000000 | ((280 * 4) << 12) | (200 * 4), (40 * 4) << 12 | (40 * 4),
                 0xB4000000, 0,
                 0xB3000000, (1 << 26) | (1 << 10)]
    cmds += [0xE7000000, 0, 0xE9000000, 0, 0xB8000000, 0]

    data = bytearray(DLIST + 8 * len(cmds))
    data[UCODE_TEXT:UCODE_TEXT + len(text)] = text
    data[PROJ:PROJ + len(proj)] = proj
    data[MODEL:MODEL + len(model)] = model
    data[VIEWPORT:VIEWPORT + len(viewport)] = viewport
    data[VERTS:VERTS + len(verts)] = verts
    data[PAL:PAL + 512] = struct.pack(">256H", *(((i * 7) & 0xff) << 8 | i for i in range(256)))
    data[DLIST:] = struct.pack(">%dI" % len(cmds), *cmds)
    if texels:
        assert len(data) <= TEXELS
        data += bytes(TEXELS - len(data)) + texels

    prog = li(t0, 0xA4600000) + li(t1, DATA) + [sw(t1, 0, t0)]
    prog += li(t1, 0x10000000 + cart.PAYLOAD) + [sw(t1, 4, t0)]
    prog += li(t1, len(data) - 1) + [sw(t1, 0xC, t0)]
    prog += [lui(t0, 0xA440)]
    for k, v in enumerate([0x300A if gamma else 0x3002, FB, W, 2, 0, 0x03E52239, 0x20D, 0xC15, 0x0C150C15,
                           0x006C02EC, 0x002501FF, 0x000E0204, 0x200, 0x400]):
        prog += li(t2, v) + [sw(t2, 4 * k, t0)]
    prog += li(t0, 0xA4000FC0)
    task = {0: 1, 0x10: DATA + 0x8000, 0x14: 0x1000, 0x18: DATA + UCODE_TEXT, 0x1C: 0x800,
            0x24: 0x400, 0x30: DATA + DLIST, 0x34: 8 * len(cmds)}
    for off, v in task.items():
        prog += li(t1, v) + [sw(t1, off, t0)]
    prog += li(t0, 0xA4040010) + li(t2, 0xA4400010)
    start = len(prog)
    prog += [lw(t1, 0, t2), ori(t3, 0, 0x200), bne(t1, t3, -3), 0]
    if resize:
        prog += [mips(0x09, t4, t4, 1), mips(0x0c, t4, t1, 8)]  # eight frames of each width
        prog += li(t5, 0xFF100000 | (W - 1)) + li(t6, W) + li(t7, FB)
        prog += [beq(t1, 0, 7), 0] + li(t5, 0xFF100000 | 255) + li(t6, 256) + li(t7, FB + 0x80000)
        prog += li(t1, 0xA0000000 | (DATA + DLIST)) + [sw(t5, 0, t1), sw(t7, 4, t1)]
        prog += li(t1, 0xA4400000) + [sw(t7, 4, t1), sw(t6, 8, t1)]
    prog += [ori(t1, 0, 0x125), sw(t1, 0, t0)]  # go, and ask for no interrupt
    prog += [lw(t1, 0, t2), ori(t3, 0, 0x200), beq(t1, t3, -3), 0]
    prog += [beq(0, 0, start - len(prog) - 1), 0]

    image = bytearray(max(0x100000, cart.PAYLOAD + len(data)))
    image[0:4] = (0x80371240).to_bytes(4, "big")
    image[8:12] = (0x80000400).to_bytes(4, "big")
    image[0x20:0x34] = b"BEETLE SHADOW MAP   " if shadow else b"GLIDEN64 CULLING    "
    assert 0x40 + 4 * len(prog) <= 0x1000
    for k, word in enumerate(prog):
        image[0x40 + 4 * k:0x40 + 4 * k + 4] = (word & 0xffffffff).to_bytes(4, "big")
    image[cart.PAYLOAD:cart.PAYLOAD + len(data)] = data
    with open(path, "wb") as f:
        f.write(image)


def validate(a, name, rom, frames, options=()):
    """Vulkan under the Khronos validation layer with synchronization validation:
    no validation error and no read or write hazard."""
    layers = [d for d in os.environ.get("VK_LAYER_PATH", "").split(os.pathsep) if d]
    layers += ["/usr/share/vulkan/explicit_layer.d", "/usr/local/share/vulkan/explicit_layer.d", "/etc/vulkan/explicit_layer.d"]
    if not any(os.path.isdir(d) and any("khronos_validation" in f.lower() for f in os.listdir(d)) for d in layers):
        print("%-10s validation skipped: the Khronos validation layer is not installed" % name)
        return 0
    with tempfile.TemporaryDirectory() as tmp:
        env = dict(os.environ, EGL_PLATFORM="surfaceless", LRHOST_SYSTEM_DIR=tmp,
                   VK_INSTANCE_LAYERS="VK_LAYER_KHRONOS_validation",
                   VK_LAYER_ENABLES="VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT",
                   VK_KHRONOS_VALIDATION_DEBUG_ACTION="VK_DBG_LAYER_ACTION_LOG_MSG",
                   VK_KHRONOS_VALIDATION_REPORT_FLAGS="error,warn")
        p = subprocess.run([a.vk, a.core, rom, str(frames)] + OPTIONS + list(options) + ["parallel-n64-gliden64-API=Vulkan"],
                           env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
    out = p.stdout.decode("utf-8", "replace")
    found = {}
    for m in re.findall(r"(VUID-[A-Za-z0-9_-]+|SYNC-HAZARD-[A-Z-]+)", out):
        found[m] = found.get(m, 0) + 1
    bad = p.returncode != 0 or found
    print("%-10s validation %s%s" % (name, "FAILED" if bad else "ok", "".join(" %s:%d" % kv for kv in sorted(found.items()))))
    return 1 if bad else 0


def worst(gl, vk):
    """Largest channel difference: GL's frames are BGRA, Vulkan's RGBA."""
    if len(gl) != len(vk):
        return 256
    m = 0
    for i in range(0, len(gl), 4):
        for j, k in ((0, 2), (1, 1), (2, 0)):
            d = abs(gl[i + j] - vk[i + k])
            if d > m:
                m = d
    return m


def compare(a, name, rom, frames, options=(), modes=(("generic", {"GLIDEN64_VULKAN": "generic"}), ("own", {}))):
    failures = 0
    with tempfile.TemporaryDirectory() as tmp:
        gl = run(a.gl, a.core, rom, tmp, "gl", frames, "opengl", {}, options)
        if not gl:
            print("FAILED: %s presented nothing" % name)
            return 1
        for label, env in modes:
            vk = run(a.vk, a.core, rom, tmp, label, frames, "vulkan", env, options)
            bad = 0
            top = 0
            # The first presented frame is a dupe (nothing latched yet): GL's
            # host then reads its framebuffer, Vulkan's has no image to read.
            common = sorted(set(gl) & set(vk))[1:]
            if len(common) != len(gl) - 1:
                bad = abs(len(gl) - 1 - len(common))
            for f in common:
                w = worst(gl[f], vk[f])
                top = max(top, w)
                if w > TOLERANCE:
                    bad += 1
            print("%-10s %-8s %s (%d frames, worst channel %d)" % (name, label, "ok" if not bad else "DIFFERENT", len(gl), top))
            failures += 1 if bad else 0
    return failures


# lrhost_vk's two sync indices: the renderer's two rings, its first
# allocations. A renderer that cannot be made at all is not this check's.
RINGS = 2


def out_of_memory(a, name, rom, frames, options):
    """With any one allocation after the renderer's own refused (a card
    that is full: the window's image, a read-back buffer, a block of the
    textures'), the run goes on to its end. With one of the renderer's own
    refused there is no renderer: the game runs on with nothing drawn, and
    the frontend's next device, half way, has it drawing again."""
    def go(k, reset=0):
        with tempfile.TemporaryDirectory() as tmp:
            env = dict(os.environ, EGL_PLATFORM="surfaceless", LRHOST_SYSTEM_DIR=tmp, LRHOST_VK_FAIL_ALLOC=str(k))
            if reset:
                env["LRHOST_VK_RESET_EVERY"] = str(reset)
            p = subprocess.run([a.vk, a.core, rom, str(frames)] + OPTIONS + list(options)
                               + ["parallel-n64-gliden64-API=vulkan"],
                               env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=600)
        out = p.stdout.decode("utf-8", "replace")
        m = re.search(r"memory allocations: (\d+)", out)
        shown = re.search(r"presented (\d+)", out)
        return p.returncode, int(m.group(1)) if m else 0, int(shown.group(1)) if shown else 0
    code, count, _ = go(1 << 30)
    bad = [] if code == 0 and count > RINGS else ["none refused: exit %d, %d allocations" % (code, count)]
    for k in range(RINGS + 1, count + 1):
        code, _, _ = go(k)
        if code != 0:
            bad.append("allocation %d refused: exit %d" % (k, code))
    for k in range(1, RINGS + 1):
        code, _, shown = go(k, frames // 2)
        if code != 0 or shown == 0:
            bad.append("allocation %d refused: exit %d, %d frames shown after the next device" % (k, code, shown))
    print("%-10s %-8s %s" % (name, "no-mem", "; ".join(bad) if bad else "ok (%d allocations)" % count))
    return 1 if bad else 0


def copies(a, tmp):
    """the frame buffer in RDRAM, on GL and on Vulkan"""
    rom, failures = os.path.join(tmp, "copies.z64"), 0
    dl.cartridge(rom, False, "COPIES")
    for size in ("320x240", "640x480"):
        for copy in ("Sync", "Async"):
            got = []
            for api, host in (("opengl", a.gl), ("vulkan", a.vk)):
                ram = os.path.join(tmp, "copies.ram")
                run(os.path.abspath(host), os.path.abspath(a.core), rom, tmp, "copies", 8, api, {"LRHOST_RAMDUMP": ram},
                    ["parallel-n64-gliden64-EnableFBEmulation=True", "parallel-n64-screensize=" + size,
                     "parallel-n64-gliden64-EnableCopyColorToRDRAM=" + copy])
                with open(ram, "rb") as f:
                    f.seek(dl.FB)
                    got.append(struct.unpack("<%dH" % (dl.WIDTH * 200), f.read(dl.WIDTH * 400)))
            drawn = sum(1 for p in got[0] if p & 0xfffe)
            # (an edge may fall a pixel to the side)
            off = sum(1 for p, q in zip(*got) if any(abs((p >> k & 31) - (q >> k & 31)) > 1 for k in (1, 6, 11)))
            bad = not drawn or off * 50 > drawn
            failures += bad
            print("copies %s %s: %d pixels in RDRAM, %d differ%s" % (size, copy, drawn, off, ": FAILED" if bad else ""))
    return failures


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--core", required=True)
    ap.add_argument("--gl", required=True)
    ap.add_argument("--vk", required=True)
    ap.add_argument("--roms", default="krom-roms")
    ap.add_argument("--quick", action="store_true", help="the cartridge and one ROM, for sanitizer builds")
    a = ap.parse_args()
    failures = 0
    with tempfile.TemporaryDirectory() as tmp:
        rom = os.path.join(tmp, "combiners0.z64")
        cart.cartridge(rom, 0)
        failures += compare(a, "cart0", rom, 8)
        rom = os.path.join(tmp, "culling.z64")
        culling_cartridge(rom)
        failures += compare(a, "culling", rom, 8)
        failures += compare(a, "culling fb", rom, 8, ["parallel-n64-gliden64-EnableFBEmulation=True"])
        # the overscan target follows the game's image: resizing replaces its texture
        culling_cartridge(rom, resize=True)
        failures += compare(a, "resize", rom, 40, ["parallel-n64-gliden64-EnableFBEmulation=True", "parallel-n64-gliden64-EnableOverscan=Enabled",
                                                  "parallel-n64-gliden64-EnableNativeResFactor=2"])
        # FXAA then gamma correction: each pass draws into a buffer the other reads
        culling_cartridge(rom, gamma=True)
        pp = ["parallel-n64-gliden64-EnableFBEmulation=True", "parallel-n64-gliden64-FXAA=1"]
        failures += compare(a, "fxaa gamma", rom, 8, pp)
        failures += validate(a, "fxaa gamma", rom, 8, pp)
        # the depth image read back through the z and palette lookup textures
        culling_cartridge(rom, shadow=True)
        failures += compare(a, "shadow", rom, 8, ["parallel-n64-gliden64-EnableFBEmulation=True"])
        failures += validate(a, "shadow", rom, 8, ["parallel-n64-gliden64-EnableFBEmulation=True"])
        # with MSAA the frame buffers are resolved before they are shown, and the
        # depth image before the shadow map reads it
        msaa = ["parallel-n64-gliden64-EnableFBEmulation=True", "parallel-n64-gliden64-MultiSampling=4"]
        failures += compare(a, "shadow ms", rom, 8, msaa, (("own", {}),))
        failures += validate(a, "shadow ms", rom, 8, msaa)
        # N64 depth compare: its depth images cleared, read and written draw after draw
        for fb in ("True", "False"):
            z = ["parallel-n64-gliden64-EnableFBEmulation=" + fb, "parallel-n64-gliden64-EnableN64DepthCompare=True"]
            failures += compare(a, "shadow z", rom, 8, z, (("own", {}),))
            failures += validate(a, "shadow z", rom, 8, z)
    with tempfile.TemporaryDirectory() as tmp:
        failures += copies(a, tmp)
    for name in (cart.KROM[:1] if a.quick else cart.KROM):
        failures += compare(a, name, cart.fetch(a.roms, name), 20 if a.quick else 60)
        failures += compare(a, name + " fb", cart.fetch(a.roms, name), 20,
                            ["parallel-n64-gliden64-EnableFBEmulation=True"])
    # a card with no memory left for one more allocation
    failures += out_of_memory(a, "cube32 fb", cart.fetch(a.roms, "cube32"), 20,
                              ["parallel-n64-gliden64-EnableFBEmulation=True",
                               "parallel-n64-gliden64-EnableCopyColorToRDRAM=Async",
                               "parallel-n64-gliden64-EnableCopyDepthToRDRAM=Software"])
    # a frame that spends the descriptor pool, with every draw that needs a set
    failures += compare(a, "few sets", cart.fetch(a.roms, "cube32"), 20,
                        modes=(("sets", {"GLIDEN64_VULKAN_SETS": "1"}),))
    with tempfile.TemporaryDirectory() as tmp:
        rom = os.path.join(tmp, "sets.z64")
        culling_cartridge(rom, shadow=True)
        failures += compare(a, "few sets sh", rom, 8, ["parallel-n64-gliden64-EnableFBEmulation=True"],
                            modes=(("sets", {"GLIDEN64_VULKAN_SETS": "1"}),))
    # GPUs without dynamic blending build a pipeline for each state instead,
    # and those without any dynamic state one for each depth test too, some
    # 160 and 520, megabytes each: of those a software driver is asked for
    # those drawn with (and one in so many at load). A draw whose state is not
    # among them aborts.
    if not a.quick:
        static = (("no-eds3", {"GLIDEN64_VULKAN_NO_EDS3": "1", "GLIDEN64_VULKAN_NO_PREWARM": "9"}),
                  ("no-eds", {"GLIDEN64_VULKAN_NO_EDS": "1", "GLIDEN64_VULKAN_NO_PREWARM": "97"}),
                  ("no-eds gen", {"GLIDEN64_VULKAN_NO_EDS": "1", "GLIDEN64_VULKAN_NO_PREWARM": "1",
                                  "GLIDEN64_VULKAN": "generic"}))
        failures += compare(a, "static", cart.fetch(a.roms, "cube32"), 20, modes=static)
        with tempfile.TemporaryDirectory() as tmp:
            rom = os.path.join(tmp, "static.z64")
            fb = ["parallel-n64-gliden64-EnableFBEmulation=True"]
            culling_cartridge(rom)
            failures += compare(a, "static cull", rom, 8, fb, modes=static)
            culling_cartridge(rom, shadow=True)
            failures += compare(a, "static shade", rom, 8, fb, modes=static)
            failures += compare(a, "static msaa", rom, 8, fb + ["parallel-n64-gliden64-MultiSampling=4"], modes=static)
    # what shapes the shaders and the targets
    for opt in () if a.quick else ("MultiSampling=4", "EnableN64DepthCompare=True", "BilinearMode=standard",
                "EnableCopyColorToRDRAM=Sync", "EnableCopyColorToRDRAM=Async"):
        failures += compare(a, opt.split("=")[0][:10], cart.fetch(a.roms, "cube32"), 8,
                            ["parallel-n64-gliden64-" + opt], (("own", {}),))
    print("%d failed" % failures)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
