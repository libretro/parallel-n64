/* Standalone self-check for libretro/aleck64_mame.c
 * (zip and 7z loading, game table, dipswitch defaults, mahjong flag).
 *
 * Build & run from the repo root:
 *   cc -Imupen64plus-core/src -Ilibretro-common/include -o /tmp/test_a64 \
 *      tools/test_aleck64_zip.c libretro/aleck64_mame.c \
 *      mupen64plus-core/src/device/aleck64/aleck64.c \
 *      libretro-common/encodings/encoding_deflate.c \
 *      libretro-common/formats/zip/rzip_archive.c \
 *      libretro-common/formats/7z/r7z_archive.c \
 *      libretro-common/formats/7z/r7z_lzma.c \
 *      libretro-common/formats/7z/r7z_lzma_stream.c \
 *      libretro-common/formats/7z/r7z_lzma2.c \
 *      libretro-common/formats/7z/r7z_bcj2.c \
 *      libretro-common/formats/7z/r7z_filters.c \
 *      libretro-common/formats/rar/rrar_ppmd7.c \
 *      libretro-common/encodings/encoding_crc32.c \
 *      libretro-common/encodings/encoding_utf.c \
 *      libretro-common/features/features_cpu.c \
 *      libretro-common/streams/file_stream.c \
 *      libretro-common/vfs/vfs_implementation.c \
 *      libretro-common/compat/compat_strl.c \
 *      libretro-common/file/file_path.c libretro-common/file/file_path_io.c \
 *      libretro-common/time/rtime.c libretro-common/string/rstrtod.c \
 *      libretro-common/string/stdstring.c libretro-common/compat/fopen_utf8.c \
 *      && /tmp/test_a64
 */
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <encodings/crc32.h>
#include <encodings/deflate.h>
#include <streams/file_stream.h>
#include <libretro.h>

#include "device/aleck64/aleck64.h"
#include "test_aleck64_7z_fixtures.h"

/* aleck64.c is linked in for the E90 overlay checks, so it brings the
 * g_aleck64_* globals with it; only the frontend callbacks are stubbed. */
retro_environment_t environ_cb;  /* NULL -> aleck64_apply_dips uses defaults */
retro_input_state_t input_cb;    /* NULL -> the io ports read as idle */

/* ---- minimal in-memory zip writer (enough for the loader under test) ---- */

struct zipw { uint8_t buf[0x3000000]; size_t len; size_t cd[16]; int n; };

static void w16(uint8_t* p, uint16_t v) { p[0] = v & 0xff; p[1] = v >> 8; }
static void w32(uint8_t* p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

static void zip_add(struct zipw* z, const char* name, const uint8_t* data, uint32_t usize, int deflate_it)
{
    uint8_t* p = z->buf + z->len;
    uint32_t csize = usize;
    uint16_t method = 0;
    uint16_t nlen = (uint16_t)strlen(name);
    uint8_t* payload = p + 30 + nlen;

    if (deflate_it) {
        /* Bare deflate stream, no wrapper - negative window bits, as zip
         * requires and as the reader expects. */
        void  *stream = rdeflate_new(6, -15);
        size_t produced = 0;

        assert(stream != NULL);
        rdeflate_set_in(stream, data, usize);
        rdeflate_set_out(stream, payload, usize + 0x1000);
        rdeflate_finish(stream);

        for (;;) {
            size_t rd = 0, wn = 0;
            const int st = rdeflate_process(stream, &rd, &wn);

            produced += wn;
            if (st == RDEFLATE_PROCESS_END)
                break;
            assert(st != RDEFLATE_PROCESS_ERROR && (rd != 0 || wn != 0));
        }

        rdeflate_free(stream);
        csize = (uint32_t)produced;
        method = 8;
    }
    else {
        memcpy(payload, data, usize);
    }

    memset(p, 0, 30);
    w32(p, 0x04034b50);
    w16(p + 8, method);
    w32(p + 14, encoding_crc32(0, data, usize));
    w32(p + 18, csize);
    w32(p + 22, usize);
    w16(p + 26, nlen);
    memcpy(p + 30, name, nlen);

    z->cd[z->n++] = z->len;
    z->len += 30 + nlen + csize;
}

static void zip_finish(struct zipw* z)
{
    size_t cd_start = z->len;
    int i;
    for (i = 0; i < z->n; ++i) {
        const uint8_t* lh = z->buf + z->cd[i];
        uint16_t nlen = (uint16_t)(lh[26] | (lh[27] << 8));
        uint8_t* p = z->buf + z->len;
        memset(p, 0, 46);
        w32(p, 0x02014b50);
        w16(p + 10, (uint16_t)(lh[8] | (lh[9] << 8)));          /* method */
        memcpy(p + 16, lh + 14, 4);                              /* crc32 */
        w32(p + 20, lh[18] | (lh[19]<<8) | ((uint32_t)lh[20]<<16) | ((uint32_t)lh[21]<<24)); /* csize */
        w32(p + 24, lh[22] | (lh[23]<<8) | ((uint32_t)lh[24]<<16) | ((uint32_t)lh[25]<<24)); /* usize */
        w16(p + 28, nlen);
        w32(p + 42, (uint32_t)z->cd[i]);
        memcpy(p + 46, lh + 30, nlen);
        z->len += 46 + nlen;
    }
    {
        uint8_t* p = z->buf + z->len;
        memset(p, 0, 22);
        w32(p, 0x06054b50);
        w16(p + 10, (uint16_t)z->n);
        w32(p + 12, (uint32_t)(z->len - cd_start));
        w32(p + 16, (uint32_t)cd_start);
        z->len += 22;
    }
}

static uint8_t* v64_file(uint32_t size)
{
    uint8_t* d = calloc(1, size);
    d[0] = 0x37; d[1] = 0x80; d[2] = 0x40; d[3] = 0x12; /* byte-swapped z64 header */
    d[0x100] = 'A'; d[0x101] = 'B';
    return d;
}

/* The E90 overlay decodes an RGB555 palette out of packed 32-bit words and
 * stretches 8-pixel-wide blocks to whatever width the VI scaled the frame to.
 * Both are easy to get subtly wrong, so pin them down on a known sprite. */
#define FB_W 640u
#define FB_H 240u
#define SRC_W 320u

static uint8_t* e90_setup(struct aleck64* a64, uint8_t* fb, uint32_t attr)
{
    uint32_t* sdram = a64->sdram;   /* init_aleck64 keeps an existing one */

    memset(fb, 0, FB_W * FB_H * 4);
    memset(a64, 0, sizeof(*a64));
    a64->sdram = sdram;
    init_aleck64(a64);
    poweron_aleck64(a64);

    g_aleck64_enabled = 1;
    g_aleck64_e90 = 1;
    a64->e90_enable = 1;

    /* one sprite at source (16,16); pal index 0, so shade[0]=8 selects the
     * high half of palette word 4 */
    a64->e90_vram[0] = attr;
    a64->e90_vram[1] = (UINT32_C(0x0020) << 16) | UINT32_C(0x0010);
    a64->e90_pal[4] = UINT32_C(0x7c1f0000); /* r=31 g=0 b=31 in the high half */

    /* empty-cell separator greys: with attr=0x20 the pal bits all come out 0,
     * so the shade_empty indices 0x0d/0x0e/0x0f land in words 6 and 7 (index
     * po sits in e90_pal[po>>1], high half when even).  0x0e and 0x0f get
     * clearly different levels so "0x0f is brighter" is a real assertion. */
    a64->e90_pal[6] = UINT32_C(0x00001084); /* 0x0d = grey 4 in the low half */
    a64->e90_pal[7] = UINT32_C(0x21084210); /* 0x0e = grey 8, 0x0f = grey 16 */

    aleck64_e90_overlay(fb, FB_W, FB_W, FB_H, SRC_W, 0, FB_W);
    return fb;
}

static void e90_overlay_checks(void)
{
    static uint8_t fb[FB_W * FB_H * 4];
    static struct aleck64 a64;
    const unsigned scale = FB_W / SRC_W;
    /* MAME's fixed +4/+7 sprite origin, then the horizontal stretch */
    const unsigned x0 = (16 + 4) * scale;
    const unsigned y0 = 16 + 7;
    const uint8_t* px;
    unsigned n;

    e90_setup(&a64, fb, 0);

    /* the block's first source column lands as 'scale' identical pixels... */
    for (n = 0; n < scale; ++n) {
        px = fb + (y0 * FB_W + x0 + n) * 4;
        assert(px[0] == 0xff && px[1] == 0x00 && px[2] == 0xff && px[3] == 0xff);
    }
    /* ...and nothing spills to the left of it */
    px = fb + (y0 * FB_W + x0 - 1) * 4;
    assert(px[0] == 0 && px[1] == 0 && px[2] == 0 && px[3] == 0);
    /* nor above it */
    px = fb + ((y0 - 1) * FB_W + x0) * 4;
    assert(px[3] == 0);

    /* the 8x8 block covers 8*scale columns and 8 rows, with no gap between
     * adjacent source columns (a rounding bug in the stretch shows up here) */
    for (n = 0; n < 8 * scale; ++n) {
        px = fb + ((y0 + 7) * FB_W + x0 + n) * 4;
        assert(px[3] == 0xff);
    }
    px = fb + ((y0 + 8) * FB_W + x0) * 4;
    assert(px[3] == 0);
    px = fb + ((y0 + 7) * FB_W + x0 + 8 * scale) * 4;
    assert(px[3] == 0);

    /* attribute bit 5 marks an empty playfield cell: instead of a block it
     * draws the soft-edged column separator (shade_empty in aleck64.c),
     * identical on every row.  Edge columns paint, the middle stays
     * transparent so the GL overlay path shows through. */
    e90_setup(&a64, fb, 0x20);
    px = fb + (y0 * FB_W + x0) * 4;              /* xi=0: index 0x0e */
    assert(px[3] == 0xff);
    for (n = 2; n <= 4; ++n) {                   /* xi=2..4: skipped */
        px = fb + (y0 * FB_W + x0 + n * scale) * 4;
        assert(px[3] == 0);
    }
    px = fb + (y0 * FB_W + x0 + 7 * scale) * 4;  /* xi=7: index 0x0f */
    assert(px[3] == 0xff);
    /* 0x0f is the lighter grey, so xi=7 must beat xi=0; the greys are equal
     * across channels, comparing red is enough */
    assert(px[2] > fb[(y0 * FB_W + x0) * 4 + 2]);

    /* the chip-level enable does turn everything off */
    memset(fb, 0, sizeof(fb));
    a64.e90_enable = 0;
    aleck64_e90_overlay(fb, FB_W, FB_W, FB_H, SRC_W, 0, FB_W);
    px = fb + (y0 * FB_W + x0) * 4;
    assert(px[3] == 0);

    g_aleck64_enabled = 0;
    g_aleck64_e90 = 0;
    free(a64.sdram);
}

/* pattern(size, seed) as test_aleck64_7z_fixtures.h describes it */
static int pattern_is(const uint8_t* d, size_t size, unsigned seed, const uint8_t magic[4])
{
    size_t i;
    if (memcmp(d, magic, 4) != 0)
        return 0;
    for (i = 4; i < size; ++i)
        if (d[i] != (uint8_t)(i * 31 + (i >> 8) + seed))
            return 0;
    return 1;
}

static const uint8_t magic_v64[4] = { 0x37, 0x80, 0x40, 0x12 };
static const uint8_t magic_z64[4] = { 0x80, 0x37, 0x12, 0x40 };

/* The cartridge's memory, lent to the loader */
static uint8_t* lend;
static size_t   lend_size;

/* What the core does with an archive on disk: sniff the head through the
 * handle, then let the loader read the rest in place. */
static int load_file(const char* path, const uint8_t* data, size_t len,
                     const char* prefer, uint8_t** rom, size_t* rom_size)
{
    uint8_t head[8];
    RFILE*  fp = filestream_open(path, RETRO_VFS_FILE_ACCESS_WRITE,
                                 RETRO_VFS_FILE_ACCESS_HINT_NONE);
    int64_t got;
    int     ret;

    assert(fp != NULL);
    assert(filestream_write(fp, data, (int64_t)len) == (int64_t)len);
    filestream_close(fp);

    fp = filestream_open(path, RETRO_VFS_FILE_ACCESS_READ,
                         RETRO_VFS_FILE_ACCESS_HINT_NONE);
    assert(fp != NULL);
    got = filestream_read(fp, head, sizeof(head));
    assert(got == (int64_t)sizeof(head));
    ret = aleck64_load_archive_file(fp, (uint64_t)filestream_get_size(fp),
                                    aleck64_archive_kind(head, (size_t)got),
                                    prefer, lend, lend_size, rom, rom_size);
    filestream_close(fp);
    filestream_delete(path);
    return ret;
}

static void archive_7z_checks(void)
{
    static const char tmp_path[] = "test_aleck64_tmp.bin";
    uint8_t* rom;
    size_t   rom_size;

    assert(aleck64_archive_kind(a64_7z_solid, sizeof(a64_7z_solid)) == A64_ARCHIVE_7Z);

    /* non-solid: the rom member found past a non-rom one, by extension and
     * by name, handed over as its own decoded folder */
    assert(aleck64_load_archive(a64_7z_nonsolid, sizeof(a64_7z_nonsolid), NULL,
                                &rom, &rom_size) == 1);
    assert(g_aleck64_enabled == 0);
    assert(rom_size == 0x3000 && pattern_is(rom, rom_size, 1, magic_v64));
    free(rom);
    assert(aleck64_load_archive(a64_7z_nonsolid, sizeof(a64_7z_nonsolid), "sub/game.v64",
                                &rom, &rom_size) == 1);
    assert(rom_size == 0x3000 && pattern_is(rom, rom_size, 1, magic_v64));
    free(rom);

    /* solid: the named member, not the first, out of a shared folder */
    assert(aleck64_load_archive(a64_7z_solid, sizeof(a64_7z_solid), "B.Z64",
                                &rom, &rom_size) == 1);
    assert(rom_size == 0x2800 && pattern_is(rom, rom_size, 3, magic_z64));
    free(rom);
    assert(aleck64_load_archive(a64_7z_solid, sizeof(a64_7z_solid), "missing.z64",
                                &rom, &rom_size) == 1);
    assert(rom_size == 0x2000 && pattern_is(rom, rom_size, 2, magic_z64));
    free(rom);

    /* a two-chip MAME set packed as 7z */
    assert(aleck64_load_archive(a64_7z_mame, sizeof(a64_7z_mame), NULL,
                                &rom, &rom_size) == 1);
    assert(g_aleck64_enabled == 1);
    assert(rom_size == 0x1000000 + 0x2000);
    assert(pattern_is(rom, 0x2000, 4, magic_v64));
    assert(pattern_is(rom + 0x1000000, 0x2000, 5, magic_v64));
    assert(rom[0x2000] == 0 && rom[0xffffff] == 0);
    free(rom);

    /* a 7z member into memory lent for it: its folder's only one, decoded
     * there, and one of a solid folder */
    {
        static const struct { const uint8_t* data; size_t len; const char* name; } arcs[2] = {
            { a64_7z_nonsolid, sizeof(a64_7z_nonsolid), "sub/game.v64" },
            { a64_7z_solid,    sizeof(a64_7z_solid),    "b.z64" }
        };
        int k;

        for (k = 0; k < 2; ++k) {
            uint8_t* got;
            size_t   got_size;

            assert(aleck64_load_archive(arcs[k].data, arcs[k].len, arcs[k].name,
                                        &rom, &rom_size) == 1);
            lend_size = rom_size;
            lend      = (uint8_t*)malloc(rom_size);
            assert(lend != NULL);
            assert(load_file(tmp_path, arcs[k].data, arcs[k].len, arcs[k].name,
                             &got, &got_size) == 1);
            assert(got == lend && got_size == rom_size && memcmp(got, rom, rom_size) == 0);
            free(rom);
            free(lend);
        }
        lend      = NULL;
        lend_size = 0;
    }

    /* read in place from disk, positioned after the sniffed head */
    assert(load_file(tmp_path, a64_7z_solid, sizeof(a64_7z_solid), "b.z64",
                     &rom, &rom_size) == 1);
    assert(rom_size == 0x2800 && pattern_is(rom, rom_size, 3, magic_z64));
    free(rom);
    assert(load_file(tmp_path, a64_7z_mame, sizeof(a64_7z_mame), NULL,
                     &rom, &rom_size) == 1);
    assert(g_aleck64_enabled == 1 && rom_size == 0x1000000 + 0x2000);
    assert(pattern_is(rom + 0x1000000, 0x2000, 5, magic_v64));
    free(rom);

    /* not an archive: left to the caller */
    {
        uint8_t plain[0x40];
        memcpy(plain, magic_z64, 4);
        memset(plain + 4, 0, sizeof(plain) - 4);
        assert(aleck64_load_archive(plain, sizeof(plain), NULL, &rom, &rom_size) == 0);
    }

    /* a recognised archive that is broken is a failure, never content: a
     * 7z the core could not read used to be booted as a 64DD disk */
    {
        uint8_t bad[sizeof(a64_7z_solid)];
        memcpy(bad, a64_7z_solid, sizeof(bad));
        memset(bad + 12, 0xff, 20);  /* start header: next-header offset/size/crc */
        assert(aleck64_load_archive(bad, sizeof(bad), NULL, &rom, &rom_size) == -1);
        assert(load_file(tmp_path, bad, sizeof(bad), NULL, &rom, &rom_size) == -1);
    }
}

int main(void)
{
    static struct zipw z;
    uint8_t* rom;
    size_t rom_size;
    uint8_t* f;

    /* 1: single-file set, deflate entries (vivdolls) */
    memset(&z, 0, sizeof(z)); f = v64_file(0x10000);
    zip_add(&z, "nus-zsaj-0.u3", f, 0x10000, 1);
    zip_finish(&z); free(f);
    assert(aleck64_load_archive(z.buf, z.len, NULL, &rom, &rom_size) == 1);
    assert(g_aleck64_enabled == 1 && g_aleck64_e90 == 0 && g_aleck64_mahjong == 0);
    assert(rom_size == 0x10000);
    assert(rom[0] == 0x37 && rom[1] == 0x80 && rom[2] == 0x40 && rom[3] == 0x12);
    assert(rom[0x100] == 'A' && rom[0x101] == 'B');
    /* vivdolls dip defaults (ares): everything stays 1 */
    assert(g_aleck64_dipswitch[0] == 0xff && g_aleck64_dipswitch[1] == 0xff);
    free(rom);

    /* 2: starsldr, stored entry; dip defaults differ from 0xff */
    memset(&z, 0, sizeof(z)); f = v64_file(0x10000);
    zip_add(&z, "nus-zhbj-0.u3", f, 0x10000, 0);
    zip_finish(&z); free(f);
    assert(aleck64_load_archive(z.buf, z.len, NULL, &rom, &rom_size) == 1);
    assert(g_aleck64_enabled == 1);
    /* d0: coin=7, players 3 (3<<3), autolevel 3<<5, joystick 2D (bit7=0) = 0x7f
     * d1: diff 3, extend 3<<2, rapid 0, demo on (bit5=0), english (bit6=1), test off (bit7=1) = 0xcf */
    assert(g_aleck64_dipswitch[0] == 0x7f);
    assert(g_aleck64_dipswitch[1] == 0xcf);
    free(rom);

    /* 3: two-file set at offsets 0x0/0x1000000 (doncdoon) */
    memset(&z, 0, sizeof(z)); f = v64_file(0x10000);
    zip_add(&z, "ua3003-all01.u3", f, 0x10000, 0);
    f[0] = 'H'; f[1] = 'I';
    zip_add(&z, "ua3003-alh01.u4", f, 0x10000, 0);
    zip_finish(&z); free(f);
    assert(aleck64_load_archive(z.buf, z.len, NULL, &rom, &rom_size) == 1);
    assert(rom_size == 0x1000000 + 0x10000);
    assert(rom[0] == 0x37);
    assert(rom[0x1000000] == 'H' && rom[0x1000001] == 'I');
    free(rom);

    /* 4: mahjong game (hipai): flag + dip defaults */
    memset(&z, 0, sizeof(z)); f = v64_file(0x10000);
    zip_add(&z, "ua2011-all02.u3", f, 0x10000, 0);
    zip_add(&z, "ua2011-alh02.u4", f, 0x10000, 0);
    zip_finish(&z); free(f);
    assert(aleck64_load_archive(z.buf, z.len, NULL, &rom, &rom_size) == 1);
    assert(g_aleck64_mahjong == 1);
    /* d0: coin 7, freeplay off (bit7=1) = 0xff
     * d1: diff Normal=7, kuitan 0, continue 0, demo on (bit5=0), bit6=1, test off = 0xc7 */
    assert(g_aleck64_dipswitch[0] == 0xff);
    assert(g_aleck64_dipswitch[1] == 0xc7);
    free(rom);

    /* 5: plain z64 inside a zip (block_extract compatibility path) */
    memset(&z, 0, sizeof(z));
    f = calloc(1, 0x2000);
    f[0] = 0x80; f[1] = 0x37; f[2] = 0x12; f[3] = 0x40;
    zip_add(&z, "somegame.z64", f, 0x2000, 1);
    zip_finish(&z); free(f);
    assert(aleck64_load_archive(z.buf, z.len, NULL, &rom, &rom_size) == 1);
    assert(g_aleck64_enabled == 0);
    assert(rom_size == 0x2000 && rom[0] == 0x80 && rom[1] == 0x37);
    free(rom);
    /* the same zip read in place from disk */
    assert(load_file("test_aleck64_tmp.bin", z.buf, z.len, "somegame.z64",
                     &rom, &rom_size) == 1);
    assert(rom_size == 0x2000 && rom[0] == 0x80 && rom[1] == 0x37);
    free(rom);

    /* and unpacked into the memory lent for it, not where it is too small */
    lend      = (uint8_t*)malloc(0x2000);
    lend_size = 0x2000;
    assert(lend != NULL);
    assert(load_file("test_aleck64_tmp.bin", z.buf, z.len, NULL, &rom, &rom_size) == 1);
    assert(rom == lend && rom_size == 0x2000 && rom[0] == 0x80 && rom[1] == 0x37);
    lend_size = 0x1fff;
    assert(load_file("test_aleck64_tmp.bin", z.buf, z.len, NULL, &rom, &rom_size) == 1);
    assert(rom != lend && rom_size == 0x2000);
    free(rom);
    free(lend);

    /* a two-chip set too, the gap between the chips cleared */
    lend_size = 0x1000000 + 0x2000;
    lend      = (uint8_t*)malloc(lend_size);
    assert(lend != NULL);
    memset(lend, 0xa5, lend_size);
    assert(load_file("test_aleck64_tmp.bin", a64_7z_mame, sizeof(a64_7z_mame), NULL,
                     &rom, &rom_size) == 1);
    assert(rom == lend && rom_size == lend_size);
    assert(pattern_is(rom, 0x2000, 4, magic_v64));
    assert(pattern_is(rom + 0x1000000, 0x2000, 5, magic_v64));
    assert(rom[0x2000] == 0 && rom[0xffffff] == 0);
    free(lend);
    lend      = NULL;
    lend_size = 0;

    /* 6: unrelated zip -> rejected */
    memset(&z, 0, sizeof(z));
    zip_add(&z, "readme.txt", (const uint8_t*)"hello", 5, 0);
    zip_finish(&z);
    assert(aleck64_load_archive(z.buf, z.len, NULL, &rom, &rom_size) == -1);
    assert(g_aleck64_enabled == 0);

    /* 7: a single-file dump (No-Intro) carries no chip names, so the zip
     * loader hands it back as a plain rom and the header CRCs identify it,
     * in whichever byte order the file is stored */
    {
        /* Magical Tetris Challenge: an E90 board */
        static const uint8_t z64_head[24] = {
            0x80, 0x37, 0x12, 0x40, 0, 0, 0, 0x0f, 0x80, 0x10, 0x04, 0x00, 0, 0, 0x14, 0x49,
            0xe6, 0xfc, 0xb4, 0x68, 0xcf, 0xac, 0x75, 0x28 };
        uint8_t img[0x40];
        int order, k;

        memset(&z, 0, sizeof(z));
        f = calloc(1, 0x2000);
        memcpy(f, z64_head, sizeof(z64_head));
        zip_add(&z, "Magical Tetris Challenge (Japan).z64", f, 0x2000, 1);
        zip_finish(&z); free(f);
        assert(aleck64_load_archive(z.buf, z.len, NULL, &rom, &rom_size) == 1);
        assert(g_aleck64_enabled == 0);
        assert(aleck64_identify_rom(rom, rom_size) == 1);
        assert(g_aleck64_enabled == 1 && g_aleck64_e90 == 1 && g_aleck64_mahjong == 0);
        free(rom);

        for (order = 0; order < 3; ++order) {
            memset(img, 0, sizeof(img));
            for (k = 0; k < (int)sizeof(z64_head); ++k) {
                int at = order == 0 ? k : order == 1 ? (k ^ 1) : (k ^ 3); /* z64, v64, n64 */
                img[at] = z64_head[k];
            }
            g_aleck64_enabled = 0;
            assert(aleck64_identify_rom(img, sizeof(img)) == 1);
            assert(g_aleck64_enabled == 1 && g_aleck64_e90 == 1);
        }

        /* any other cartridge stays a cartridge */
        memcpy(img, z64_head, sizeof(z64_head));
        img[0x10] ^= 0xff;
        g_aleck64_enabled = 0;
        assert(aleck64_identify_rom(img, sizeof(img)) == 0);
        assert(g_aleck64_enabled == 0);
        assert(aleck64_identify_rom(NULL, 0) == 0);
    }

    e90_overlay_checks();
    archive_7z_checks();

    printf("aleck64 archive loader: all checks passed\n");
    return 0;
}
