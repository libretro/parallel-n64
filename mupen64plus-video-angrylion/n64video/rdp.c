#include <stdio.h>
#include <stdlib.h>
int angrylion_sync_full_seen;
// bit constants for DP_STATUS
#define DP_STATUS_XBUS_DMA      0x001   // DMEM DMA mode is set
#define DP_STATUS_FREEZE        0x002   // Freeze has been set
#define DP_STATUS_FLUSH         0x004   // Flush has been set
#define DP_STATUS_START_GCLK    0x008   // Unknown
#define DP_STATUS_TMEM_BUSY     0x010   // TMEM is in use on the RDP
#define DP_STATUS_PIPE_BUSY     0x020   // Graphics pipe is in use on the RDP
#define DP_STATUS_CMD_BUSY      0x040   // RDP is currently executing a command
#define DP_STATUS_CBUF_BUSY     0x080   // RDRAM RDP command buffer is in use
#define DP_STATUS_DMA_BUSY      0x100   // DMEM RDP command buffer is in use
#define DP_STATUS_END_VALID     0x200   // Unknown
#define DP_STATUS_START_VALID   0x400   // Unknown

#define PIXEL_SIZE_4BIT         0
#define PIXEL_SIZE_8BIT         1
#define PIXEL_SIZE_16BIT        2
#define PIXEL_SIZE_32BIT        3

#define CYCLE_TYPE_1            0
#define CYCLE_TYPE_2            1
#define CYCLE_TYPE_COPY         2
#define CYCLE_TYPE_FILL         3


#define FORMAT_RGBA             0
#define FORMAT_YUV              1
#define FORMAT_CI               2
#define FORMAT_IA               3
#define FORMAT_I                4


#define TEXEL_RGBA4             0
#define TEXEL_RGBA8             1
#define TEXEL_RGBA16            2
#define TEXEL_RGBA32            3
#define TEXEL_YUV4              4
#define TEXEL_YUV8              5
#define TEXEL_YUV16             6
#define TEXEL_YUV32             7
#define TEXEL_CI4               8
#define TEXEL_CI8               9
#define TEXEL_CI16              0xa
#define TEXEL_CI32              0xb
#define TEXEL_IA4               0xc
#define TEXEL_IA8               0xd
#define TEXEL_IA16              0xe
#define TEXEL_IA32              0xf
#define TEXEL_I4                0x10
#define TEXEL_I8                0x11
#define TEXEL_I16               0x12
#define TEXEL_I32               0x13


#define SP_INTERRUPT    0x1
#define SI_INTERRUPT    0x2
#define AI_INTERRUPT    0x4
#define VI_INTERRUPT    0x8
#define PI_INTERRUPT    0x10
#define DP_INTERRUPT    0x20

struct color
{
    int32_t r, g, b, a;
};

struct rectangle
{
    uint16_t xl, yl, xh, yh;
};

struct other_modes
{
    int atomic_prim;
    int cycle_type;
    int persp_tex_en;
    int detail_tex_en;
    int sharpen_tex_en;
    int tex_lod_en;
    int en_tlut;
    int tlut_type;
    int sample_type;
    int mid_texel;
    int bi_lerp0;
    int bi_lerp1;
    int convert_one;
    int key_en;
    int rgb_dither_sel;
    int alpha_dither_sel;
    int blend_m1a_0;
    int blend_m1a_1;
    int blend_m1b_0;
    int blend_m1b_1;
    int blend_m2a_0;
    int blend_m2a_1;
    int blend_m2b_0;
    int blend_m2b_1;
    int force_blend;
    int alpha_cvg_select;
    int cvg_times_alpha;
    int z_mode;
    int cvg_dest;
    int color_on_cvg;
    int image_read_en;
    int z_update_en;
    int z_compare_en;
    int antialias_en;
    int z_source_sel;
    int dither_alpha_en;
    int alpha_compare_en;

    struct
    {
        int stalederivs;
        int dolod;
        int partialreject_1cycle;
        int partialreject_2cycle;
        int rgb_alpha_dither;
        int realblendershiftersneeded;
        int interpixelblendershiftersneeded;
        int getditherlevel;
        int textureuselevel0;
        int blend0_memory;      // two cycles, and the first blends with the image
        int textureuselevel1;
        int combined_carries;   // one cycle, which has the last pixel's combined colour
    } f;
};

/* One span's FILL-mode triangle write plan (see rdp/fill_tri.c): 64-bit
 * word runs relative to the framebuffer row, with byte enables whose bit 7
 * is the word's first byte. m_fill_plan == 0 means no plan. */
struct fill_tri_plan
{
    uint8_t m_fill_plan;
    uint8_t m_fill_open;
    uint8_t m_fill_close;
    uint8_t m_fill_pm;
    uint8_t m_fill_t2close;
    int16_t m_fill_b1lo;
    int16_t m_fill_b1hi;
    int16_t m_fill_pw;
    int16_t m_fill_t2lo;
    int16_t m_fill_t2hi;
};

/* DPS Test-Mode span-buffer stream model, one per worker (rdp/dps.c) */
#define RDP_DPS_WIN  40u
#define RDP_DPS_ROWS 1024u
struct dps_model
{
    uint32_t valid, total, base, pend_pos1, pend_alive;
    int cap_on;                     /* the primitive in progress is scheduled */
    uint8_t  sched[RDP_DPS_WIN];    /* 0 none, 1 pixel, 2 residual */
    uint32_t val[RDP_DPS_WIN];
    uint8_t  val_set[RDP_DPS_WIN];
    uint32_t seed_val[4];
    uint8_t  seed_set[4];
    uint32_t nrows;
    int16_t  row_x0[RDP_DPS_ROWS], row_x1[RDP_DPS_ROWS], row_span[RDP_DPS_ROWS];
};

struct spansigs
{
    int endspan;
    int preendspan;
    int nextspan;
    int midspan;
    int longspan;
    int onelessthanmid;
    int allvalid;
};

struct tile
{
    int format;
    int size;
    int line;
    int tmem;
    int palette;
    int ct, mt, cs, ms;
    int mask_t, shift_t, mask_s, shift_s;

    uint16_t sl, tl, sh, th;

    struct
    {
        int clampdiffs, clampdifft;
        int clampens, clampent;
        int masksclamped, masktclamped;
        int notlutswitch, tlutswitch;
    } f;
};

/* Upscaling renders the same geometry on a grid this many times finer in
 * each axis, so the scanline and column spaces the spans and the coverage
 * buffer are indexed by grow with it. */
#define AL_SCALE_MAX 4

static uint32_t al_scale = 1;
static uint32_t al_scale_log2;

struct span
{
    int lx, rx;
    int unscrx;
    int validline;
    int32_t r, g, b, a, s, t, w, z;
    int32_t majorx[4];
    int32_t minorx[4];
    int32_t invalyscan[4];
    struct fill_tri_plan fplan;
    /* span-buffer test model (rdp/dps.c): which of this span's pixels to
     * capture, and where in the scheduled window they land */
    uint8_t dps_cap, dps_seed_n;
    int16_t dps_cap_x0, dps_cap_x1;
    int32_t dps_voff;
    int16_t dps_seed_x[4];
    uint8_t dps_seed_k[4];
};

struct combiner_inputs
{
    int sub_a_rgb0;
    int sub_b_rgb0;
    int mul_rgb0;
    int add_rgb0;
    int sub_a_a0;
    int sub_b_a0;
    int mul_a0;
    int add_a0;

    int sub_a_rgb1;
    int sub_b_rgb1;
    int mul_rgb1;
    int add_rgb1;
    int sub_a_a1;
    int sub_b_a1;
    int mul_a1;
    int add_a1;
};

struct rdp_state
{
    uint32_t stride;
    uint32_t offset;

    int blshifta;
    int blshiftb;
    int pastblshifta;
    int pastblshiftb;

    struct span span[1024 * AL_SCALE_MAX];

    // span states
    int spans_ds;
    int spans_dt;
    int spans_dw;
    int spans_dr;
    int spans_dg;
    int spans_db;
    int spans_da;
    int spans_dz;
    int spans_dzpix;

    int spans_drdy;
    int spans_dgdy;
    int spans_dbdy;
    int spans_dady;
    int spans_dzdy;
    int spans_cdr;
    int spans_cdg;
    int spans_cdb;
    int spans_cda;
    int spans_cdz;

    int spans_dsdy;
    int spans_dtdy;
    int spans_dwdy;

    struct other_modes other_modes;

    struct color combined_color;
    struct color texel0_color;
    struct color texel1_color;
    struct color nexttexel_color;
    struct color shade_color;
    int32_t noise;
    int32_t primitive_lod_frac;

    struct color pixel_color;
    struct color memory_color;
    struct color pre_memory_color;

    struct tile tile[8];

    int32_t k0_tf;
    int32_t k1_tf;
    int32_t k2_tf;
    int32_t k3_tf;
    int32_t k4;
    int32_t k5;
    int32_t lod_frac;

    uint32_t max_level;
    int32_t min_level;

    // irand
    uint32_t rseed;
    // per-primitive counter for the per-span noise seed; every worker
    // walks every primitive, so this advances in lockstep across workers
    uint32_t noise_seq;
    // the primitives there have been, and the last of them this worker drew
    // a pixel of, with the line: whose combined_color is the RDP's
    uint32_t prim_seq, drew_prim;
    int drew_line;

    // blender
    int32_t *blender1a_r[2];
    int32_t *blender1a_g[2];
    int32_t *blender1a_b[2];
    int32_t *blender1b_a[2];
    int32_t *blender2a_r[2];
    int32_t *blender2a_g[2];
    int32_t *blender2a_b[2];
    int32_t *blender2b_a[2];

    int32_t blender_shade_alpha;

    struct color blend_color;
    struct color fog_color;
    struct color inv_pixel_color;
    struct color blended_pixel_color;

    // combiner
    struct combiner_inputs combine;

    int32_t *combiner_rgbsub_a_r[2];
    int32_t *combiner_rgbsub_a_g[2];
    int32_t *combiner_rgbsub_a_b[2];
    int32_t *combiner_rgbsub_b_r[2];
    int32_t *combiner_rgbsub_b_g[2];
    int32_t *combiner_rgbsub_b_b[2];
    int32_t *combiner_rgbmul_r[2];
    int32_t *combiner_rgbmul_g[2];
    int32_t *combiner_rgbmul_b[2];
    int32_t *combiner_rgbadd_r[2];
    int32_t *combiner_rgbadd_g[2];
    int32_t *combiner_rgbadd_b[2];

    int32_t *combiner_alphasub_a[2];
    int32_t *combiner_alphasub_b[2];
    int32_t *combiner_alphamul[2];
    int32_t *combiner_alphaadd[2];

    struct color prim_color;
    struct color env_color;
    struct color key_scale;
    struct color key_center;
    struct color key_width;

    int32_t keyalpha;

    // tcoord
    void (*tcdiv_ptr)(int32_t, int32_t, int32_t, int32_t*, int32_t*);

    // fbuffer
    void (*fbread1_ptr)(uint32_t, uint32_t, uint32_t*);
    void (*fbread2_ptr)(uint32_t, uint32_t, uint32_t*);
    void (*fbwrite_ptr)(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);

    int fb_format;
    int fb_size;
    int fb_width;
    uint32_t fb_address;
    uint32_t fill_color;
    /* FILL-mode triangle in progress: 0 none, 1 write law only, 2 plans
     * attached to the spans as well (rdp/fill_tri.c) */
    int fill_tri;
    struct dps_model dps;
    /* stale-read hazard of back-to-back identical rectangles (rdp_fill_rect) */
    struct
    {
        uint32_t w0, w1;        /* last eligible rectangle's command words */
        uint32_t idx[32];       /* its footprint, 16-bit RDRAM indices */
        uint16_t pre[32];       /* and the memory image from before it */
        uint8_t n, valid;
    } rect_stale;

    // rasterizer
    struct rectangle clip;
    int scfield;
    int sckeepodd;

    uint32_t primitive_z;
    uint16_t primitive_delta_z;

    // tex
    int ti_format;
    int ti_size;
    int ti_width;
    uint32_t ti_address;

    // coverage
    uint8_t cvgbuf[1024 * AL_SCALE_MAX];
    uint32_t combine_raw0, combine_raw1;   /* SET_COMBINE words, for the pipeline key */

    // tmem
    uint8_t tmem[0x1000];

    // zbuffer
    uint32_t zb_address;
    int32_t pastrawdzmem;

    // two cache lines, so that what this worker writes above is in none that
    // has the start of the next one's state, wherever the array begins
    uint8_t apart[128];
};

struct rdp_state state[PARALLEL_MAX_WORKERS];

static int32_t one_color = 0x100;
static int32_t zero_color = 0x00;

void rdp_init(uint32_t wid, uint32_t num_workers);
void rdp_invalid(uint32_t wid, const uint32_t* args);
void rdp_noop(uint32_t wid, const uint32_t* args);
void rdp_tri_noshade(uint32_t wid, const uint32_t* args);
void rdp_tri_noshade_z(uint32_t wid, const uint32_t* args);
void rdp_tri_tex(uint32_t wid, const uint32_t* args);
void rdp_tri_tex_z(uint32_t wid, const uint32_t* args);
void rdp_tri_shade(uint32_t wid, const uint32_t* args);
void rdp_tri_shade_z(uint32_t wid, const uint32_t* args);
void rdp_tri_texshade(uint32_t wid, const uint32_t* args);
void rdp_tri_texshade_z(uint32_t wid, const uint32_t* args);
void rdp_tex_rect(uint32_t wid, const uint32_t* args);
void rdp_tex_rect_flip(uint32_t wid, const uint32_t* args);
void rdp_sync_load(uint32_t wid, const uint32_t* args);
void rdp_sync_pipe(uint32_t wid, const uint32_t* args);
void rdp_sync_tile(uint32_t wid, const uint32_t* args);
void rdp_sync_full(uint32_t wid, const uint32_t* args);
void rdp_set_key_gb(uint32_t wid, const uint32_t* args);
void rdp_set_key_r(uint32_t wid, const uint32_t* args);
void rdp_set_convert(uint32_t wid, const uint32_t* args);
void rdp_set_scissor(uint32_t wid, const uint32_t* args);
void rdp_set_prim_depth(uint32_t wid, const uint32_t* args);
void rdp_set_other_modes(uint32_t wid, const uint32_t* args);
void rdp_set_tile_size(uint32_t wid, const uint32_t* args);
void rdp_load_block(uint32_t wid, const uint32_t* args);
void rdp_load_tlut(uint32_t wid, const uint32_t* args);
void rdp_load_tile(uint32_t wid, const uint32_t* args);
void rdp_set_tile(uint32_t wid, const uint32_t* args);
void rdp_fill_rect(uint32_t wid, const uint32_t* args);
void rdp_set_fill_color(uint32_t wid, const uint32_t* args);
void rdp_set_fog_color(uint32_t wid, const uint32_t* args);
void rdp_set_blend_color(uint32_t wid, const uint32_t* args);
void rdp_set_prim_color(uint32_t wid, const uint32_t* args);
void rdp_set_env_color(uint32_t wid, const uint32_t* args);
void rdp_set_combine(uint32_t wid, const uint32_t* args);
void rdp_set_texture_image(uint32_t wid, const uint32_t* args);
void rdp_set_mask_image(uint32_t wid, const uint32_t* args);
void rdp_set_color_image(uint32_t wid, const uint32_t* args);
void rdp_cmd(uint32_t wid, const uint32_t* args);

static const struct
{
    // command handler function pointer
    void (*handler)(uint32_t wid, const uint32_t*);
    // command data length in bytes
    uint32_t length;
} rdp_commands[] = {
    {rdp_noop,                8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_tri_noshade,        32},
    {rdp_tri_noshade_z,      48},
    {rdp_tri_tex,            96},
    {rdp_tri_tex_z,         112},
    {rdp_tri_shade,          96},
    {rdp_tri_shade_z,       112},
    {rdp_tri_texshade,      160},
    {rdp_tri_texshade_z,    176},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_invalid,             8},
    {rdp_tex_rect,           16},
    {rdp_tex_rect_flip,      16},
    {rdp_sync_load,           8},
    {rdp_sync_pipe,           8},
    {rdp_sync_tile,           8},
    {rdp_sync_full,           8},
    {rdp_set_key_gb,          8},
    {rdp_set_key_r,           8},
    {rdp_set_convert,         8},
    {rdp_set_scissor,         8},
    {rdp_set_prim_depth,      8},
    {rdp_set_other_modes,     8},
    {rdp_load_tlut,           8},
    {rdp_invalid,             8},
    {rdp_set_tile_size,       8},
    {rdp_load_block,          8},
    {rdp_load_tile,           8},
    {rdp_set_tile,            8},
    {rdp_fill_rect,           8},
    {rdp_set_fill_color,      8},
    {rdp_set_fog_color,       8},
    {rdp_set_blend_color,     8},
    {rdp_set_prim_color,      8},
    {rdp_set_env_color,       8},
    {rdp_set_combine,         8},
    {rdp_set_texture_image,   8},
    {rdp_set_mask_image,      8},
    {rdp_set_color_image,     8}
};

static void deduce_derivatives(uint32_t wid);

/* set by n64video_set_native_lod(): see AL_LOD_MUL in rdp/tcoord.c */
static int al_lod_native;

#include "rdp/al_select.h"

/* census of the distinct per-pixel pipelines the content uses */
#define AL_KEYMAX 512
static uint64_t al_keys[AL_KEYMAX];
static long al_keyhit[AL_KEYMAX];
static uint32_t al_keyn;
static long al_keyprims;
static int al_key_census;   /* set from AL_KEY_CENSUS at init */

static uint64_t al_selector_of(uint32_t wid);

static void al_key_note(uint32_t wid)
{
    uint64_t k = al_selector_of(wid);
    uint32_t i;
    al_keyprims++;
    for (i = 0; i < al_keyn; i++)
        if (al_keys[i] == k) { al_keyhit[i]++; return; }
    if (al_keyn < AL_KEYMAX) { al_keys[al_keyn] = k; al_keyhit[al_keyn] = 1; al_keyn++; }
}

static void al_key_report(void)
{
    long h[AL_KEYMAX], tot = 0, cum = 0;
    uint32_t i, j;
    if (!al_keyprims) return;
    for (i = 0; i < al_keyn; i++) { h[i] = al_keyhit[i]; tot += h[i]; }
    for (i = 0; i < al_keyn; i++)
        for (j = i + 1; j < al_keyn; j++)
            if (h[j] > h[i]) { long t = h[i]; h[i] = h[j]; h[j] = t; }
    fprintf(stderr, "[keys] %u pipelines over %ld primitives:", al_keyn, al_keyprims);
    for (i = 0; i < al_keyn && i < 5; i++) { cum += h[i];
        fprintf(stderr, " %.1f%%", 100.0 * h[i] / tot); }
    fprintf(stderr, "  (top5 cumulative %.1f%%)\n", 100.0 * cum / tot);
}

#include "rdp/rdram.c"
#include "rdp/dither.c"
#include "rdp/blender.c"
#include "rdp/combiner.c"
#include "rdp/coverage.c"
#include "rdp/zbuffer.c"
#include "rdp/fbuffer.c"
#include "rdp/tmem.c"
#include "rdp/tcoord.c"
#include "rdp/tex.c"
#include "rdp/fill_tri.c"
#include "rdp/dps.c"
#include "rdp/rasterizer.c"

static uint64_t al_selector_of(uint32_t wid)
{
    uint64_t k = 0;
    uint32_t ch;
    AL_SEL_PUT(k, AL_SEL_CYCLE_TYPE,    state[wid].other_modes.cycle_type,       2);
    AL_SEL_PUT(k, AL_SEL_EN_TLUT,       state[wid].other_modes.en_tlut,          1);
    AL_SEL_PUT(k, AL_SEL_TLUT_TYPE,     state[wid].other_modes.tlut_type,        1);
    AL_SEL_PUT(k, AL_SEL_SAMPLE_TYPE,   state[wid].other_modes.sample_type,      1);
    AL_SEL_PUT(k, AL_SEL_MID_TEXEL,     state[wid].other_modes.mid_texel,        1);
    AL_SEL_PUT(k, AL_SEL_BI_LERP0,      state[wid].other_modes.bi_lerp0,         1);
    AL_SEL_PUT(k, AL_SEL_BI_LERP1,      state[wid].other_modes.bi_lerp1,         1);
    AL_SEL_PUT(k, AL_SEL_CONVERT_ONE,   state[wid].other_modes.convert_one,      1);
    AL_SEL_PUT(k, AL_SEL_KEY_EN,        state[wid].other_modes.key_en,           1);
    AL_SEL_PUT(k, AL_SEL_RGB_DITHER,    state[wid].other_modes.rgb_dither_sel,   2);
    AL_SEL_PUT(k, AL_SEL_ALPHA_DITHER,  state[wid].other_modes.alpha_dither_sel, 2);
    AL_SEL_PUT(k, AL_SEL_FORCE_BLEND,   state[wid].other_modes.force_blend,      1);
    AL_SEL_PUT(k, AL_SEL_ALPHA_CVG_SEL, state[wid].other_modes.alpha_cvg_select, 1);
    AL_SEL_PUT(k, AL_SEL_CVG_TIMES_A,   state[wid].other_modes.cvg_times_alpha,  1);
    AL_SEL_PUT(k, AL_SEL_Z_MODE,        state[wid].other_modes.z_mode,           2);
    AL_SEL_PUT(k, AL_SEL_CVG_DEST,      state[wid].other_modes.cvg_dest,         2);
    AL_SEL_PUT(k, AL_SEL_COLOR_ON_CVG,  state[wid].other_modes.color_on_cvg,     1);
    AL_SEL_PUT(k, AL_SEL_IMAGE_READ,    state[wid].other_modes.image_read_en,    1);
    AL_SEL_PUT(k, AL_SEL_Z_UPDATE,      state[wid].other_modes.z_update_en,      1);
    AL_SEL_PUT(k, AL_SEL_Z_COMPARE,     state[wid].other_modes.z_compare_en,     1);
    AL_SEL_PUT(k, AL_SEL_ANTIALIAS,     state[wid].other_modes.antialias_en,     1);
    AL_SEL_PUT(k, AL_SEL_Z_SOURCE,      state[wid].other_modes.z_source_sel,     1);
    AL_SEL_PUT(k, AL_SEL_DITHER_ALPHA,  state[wid].other_modes.dither_alpha_en,  1);
    AL_SEL_PUT(k, AL_SEL_ALPHA_COMPARE, state[wid].other_modes.alpha_compare_en, 1);
    AL_SEL_PUT(k, AL_SEL_FB_SIZE,       state[wid].fb_size,                      2);
    AL_SEL_PUT(k, AL_SEL_FB_FORMAT,     state[wid].fb_format,                    3);
    ch = state[wid].combine_raw0 * 2654435761u ^ state[wid].combine_raw1;
    ch ^= ch >> 15;
    AL_SEL_PUT(k, AL_SEL_COMBINE_HASH, ch, 30);
    return k;
}

/* whether a cycle of the combiner has the combined colour for an input that
 * can be told from the result */
static bool cycle_reads_combined(const uint32_t *w, int cycle, bool key)
{
    const uint32_t a  = cycle ? w[0] >> 5  : w[0] >> 20, b  = cycle ? w[1] >> 24 : w[1] >> 28;
    const uint32_t c  = cycle ? w[0]       : w[0] >> 15, d  = cycle ? w[1] >> 6  : w[1] >> 15;
    const uint32_t aa = cycle ? w[1] >> 21 : w[0] >> 12, ab = cycle ? w[1] >> 3  : w[1] >> 12;
    const uint32_t ac = cycle ? w[1] >> 18 : w[0] >> 9,  ad = cycle ? w[1]       : w[1] >> 9;
    if (!(d & 7) || !(ad & 7) || (key && !(a & 0xf)))
        return true;
    if (!(c & 0x10) && (!(a & 0xf) || !(b & 0xf) || !(c & 0x1f) || (c & 0x1f) == 7))
        return true;
    return (ac & 7) != 7 && (!(aa & 7) || !(ab & 7));
}

static void deduce_derivatives(uint32_t wid)
{
    int special_bsel0, special_bsel1;


    state[wid].other_modes.f.partialreject_1cycle = (state[wid].blender2b_a[0] == &state[wid].inv_pixel_color.a && state[wid].blender1b_a[0] == &state[wid].pixel_color.a);
    state[wid].other_modes.f.partialreject_2cycle = (state[wid].blender2b_a[1] == &state[wid].inv_pixel_color.a && state[wid].blender1b_a[1] == &state[wid].pixel_color.a);


    special_bsel0 = (state[wid].blender2b_a[0] == &state[wid].memory_color.a);
    special_bsel1 = (state[wid].blender2b_a[1] == &state[wid].memory_color.a);


    state[wid].other_modes.f.realblendershiftersneeded = (special_bsel0 && state[wid].other_modes.cycle_type == CYCLE_TYPE_1) || (special_bsel1 && state[wid].other_modes.cycle_type == CYCLE_TYPE_2);
    state[wid].other_modes.f.interpixelblendershiftersneeded = (special_bsel0 && state[wid].other_modes.cycle_type == CYCLE_TYPE_2);

    state[wid].other_modes.f.blend0_memory = state[wid].other_modes.cycle_type == CYCLE_TYPE_2
        && (special_bsel0 || state[wid].blender1a_r[0] == &state[wid].memory_color.r
            || state[wid].blender2a_r[0] == &state[wid].memory_color.r);

    state[wid].other_modes.f.rgb_alpha_dither = (state[wid].other_modes.rgb_dither_sel << 2) | state[wid].other_modes.alpha_dither_sel;

    state[wid].tcdiv_ptr = tcdiv_func[state[wid].other_modes.persp_tex_en];


    int texel1_used_in_cc1 = 0, texel0_used_in_cc1 = 0, texel0_used_in_cc0 = 0, texel1_used_in_cc0 = 0;
    int texels_in_cc0 = 0, texels_in_cc1 = 0;
    int lod_frac_used_in_cc1 = 0, lod_frac_used_in_cc0 = 0;
    int texels_or_lf_used_in_ac0 = 0, texel0_used_in_ac0 = 0, texel1_used_in_ac0 = 0;

    if ((state[wid].combiner_rgbmul_r[1] == &state[wid].lod_frac) || (state[wid].combiner_alphamul[1] == &state[wid].lod_frac))
        lod_frac_used_in_cc1 = 1;
    if ((state[wid].combiner_rgbmul_r[0] == &state[wid].lod_frac) || (state[wid].combiner_alphamul[0] == &state[wid].lod_frac))
        lod_frac_used_in_cc0 = 1;

    if (state[wid].combiner_rgbmul_r[1] == &state[wid].texel1_color.r || state[wid].combiner_rgbsub_a_r[1] == &state[wid].texel1_color.r || state[wid].combiner_rgbsub_b_r[1] == &state[wid].texel1_color.r || state[wid].combiner_rgbadd_r[1] == &state[wid].texel1_color.r || \
        state[wid].combiner_alphamul[1] == &state[wid].texel1_color.a || state[wid].combiner_alphasub_a[1] == &state[wid].texel1_color.a || state[wid].combiner_alphasub_b[1] == &state[wid].texel1_color.a || state[wid].combiner_alphaadd[1] == &state[wid].texel1_color.a || \
        state[wid].combiner_rgbmul_r[1] == &state[wid].texel1_color.a)
        texel1_used_in_cc1 = 1;
    if (state[wid].combiner_rgbmul_r[1] == &state[wid].texel0_color.r || state[wid].combiner_rgbsub_a_r[1] == &state[wid].texel0_color.r || state[wid].combiner_rgbsub_b_r[1] == &state[wid].texel0_color.r || state[wid].combiner_rgbadd_r[1] == &state[wid].texel0_color.r || \
        state[wid].combiner_alphamul[1] == &state[wid].texel0_color.a || state[wid].combiner_alphasub_a[1] == &state[wid].texel0_color.a || state[wid].combiner_alphasub_b[1] == &state[wid].texel0_color.a || state[wid].combiner_alphaadd[1] == &state[wid].texel0_color.a || \
        state[wid].combiner_rgbmul_r[1] == &state[wid].texel0_color.a)
        texel0_used_in_cc1 = 1;
    if (state[wid].combiner_alphamul[0] == &state[wid].texel1_color.a || state[wid].combiner_alphasub_a[0] == &state[wid].texel1_color.a || state[wid].combiner_alphasub_b[0] == &state[wid].texel1_color.a || state[wid].combiner_alphaadd[0] == &state[wid].texel1_color.a)
        texel1_used_in_ac0 = 1;
    if (state[wid].combiner_alphamul[0] == &state[wid].texel0_color.a || state[wid].combiner_alphasub_a[0] == &state[wid].texel0_color.a || state[wid].combiner_alphasub_b[0] == &state[wid].texel0_color.a || state[wid].combiner_alphaadd[0] == &state[wid].texel0_color.a)
        texel0_used_in_ac0 = 1;
    if (state[wid].combiner_rgbmul_r[0] == &state[wid].texel1_color.r || state[wid].combiner_rgbsub_a_r[0] == &state[wid].texel1_color.r || state[wid].combiner_rgbsub_b_r[0] == &state[wid].texel1_color.r || state[wid].combiner_rgbadd_r[0] == &state[wid].texel1_color.r || \
        texel1_used_in_ac0 || state[wid].combiner_rgbmul_r[0] == &state[wid].texel1_color.a)
        texel1_used_in_cc0 = 1;
    if (state[wid].combiner_rgbmul_r[0] == &state[wid].texel0_color.r || state[wid].combiner_rgbsub_a_r[0] == &state[wid].texel0_color.r || state[wid].combiner_rgbsub_b_r[0] == &state[wid].texel0_color.r || state[wid].combiner_rgbadd_r[0] == &state[wid].texel0_color.r || \
        texel0_used_in_ac0 || state[wid].combiner_rgbmul_r[0] == &state[wid].texel0_color.a)
        texel0_used_in_cc0 = 1;
    texels_or_lf_used_in_ac0 = texel0_used_in_ac0 || texel1_used_in_ac0 || (state[wid].combiner_alphamul[0] == &state[wid].lod_frac);
    texels_in_cc0 = texel0_used_in_cc0 || texel1_used_in_cc0;
    texels_in_cc1 = texel0_used_in_cc1 || texel1_used_in_cc1;


    if (texel1_used_in_cc1)
        state[wid].other_modes.f.textureuselevel0 = 0;
    else if (texel0_used_in_cc1 || lod_frac_used_in_cc1)
        state[wid].other_modes.f.textureuselevel0 = 1;
    else
        state[wid].other_modes.f.textureuselevel0 = 2;

    if (texel1_used_in_cc1 || (state[wid].other_modes.alpha_compare_en && texels_or_lf_used_in_ac0))
        state[wid].other_modes.f.textureuselevel1 = 0;
    else if (texel1_used_in_cc0 || texel0_used_in_cc1)
        state[wid].other_modes.f.textureuselevel1 = 1;
    else if (texel0_used_in_cc0 || lod_frac_used_in_cc0 || lod_frac_used_in_cc1)
        state[wid].other_modes.f.textureuselevel1 = 2;
    else
        state[wid].other_modes.f.textureuselevel1 = 3;


    {
        uint32_t words[2];
        words[0] = state[wid].combine_raw0;
        words[1] = state[wid].combine_raw1;
        state[wid].other_modes.f.combined_carries = state[wid].other_modes.cycle_type == CYCLE_TYPE_1
            && cycle_reads_combined(words, 1, state[wid].other_modes.key_en != 0);
    }

    int lodfracused = 0;

    if ((state[wid].other_modes.cycle_type == CYCLE_TYPE_2 && (lod_frac_used_in_cc0 || lod_frac_used_in_cc1)) || \
        (state[wid].other_modes.cycle_type == CYCLE_TYPE_1 && lod_frac_used_in_cc1))
        lodfracused = 1;

    if ((state[wid].other_modes.cycle_type == CYCLE_TYPE_1 && state[wid].combiner_rgbsub_a_r[1] == &state[wid].noise) || \
        (state[wid].other_modes.cycle_type == CYCLE_TYPE_2 && (state[wid].combiner_rgbsub_a_r[0] == &state[wid].noise || state[wid].combiner_rgbsub_a_r[1] == &state[wid].noise)) || \
        state[wid].other_modes.alpha_dither_sel == 2)
        state[wid].other_modes.f.getditherlevel = 0;
    else if (state[wid].other_modes.f.rgb_alpha_dither != 0xf)
        state[wid].other_modes.f.getditherlevel = 1;
    else
        state[wid].other_modes.f.getditherlevel = 2;

    state[wid].other_modes.f.dolod = state[wid].other_modes.tex_lod_en || lodfracused;
}

void rdp_init(uint32_t wid, uint32_t num_workers)
{
    state[wid].stride = num_workers;
    state[wid].offset = wid;
    state[wid].rseed = 3 + wid * 13;
    state[wid].noise_seq = 0;

    uint32_t tmp[2] = { 0 };
    rdp_set_other_modes(wid, tmp);
}

void rdp_invalid(uint32_t wid, const uint32_t* args)
{
}

void rdp_noop(uint32_t wid, const uint32_t* args)
{
}

void rdp_sync_load(uint32_t wid, const uint32_t* args)
{
}

void rdp_sync_pipe(uint32_t wid, const uint32_t* args)
{
}

void rdp_sync_tile(uint32_t wid, const uint32_t* args)
{
}

/* Advances once per SYNC_FULL, which executes exactly once on the main
 * thread in both threaded and synchronous modes. Read-only while spans
 * are in flight. Combined with the per-primitive counter and the span
 * scanline, it seeds the RDP noise stream per span so noise output is
 * a pure function of the command stream - identical for every worker
 * count and across runs - while still varying over time. */
uint32_t rdp_noise_field;

void rdp_sync_full(uint32_t wid, const uint32_t* args)
{
    uint32_t k;

    angrylion_sync_full_seen = 1;
    rdp_noise_field++;

    /* The per-primitive noise counter restarts every frame, so noise
     * depends only on (frame, primitive index within the frame,
     * scanline). Before, the counter ran for the whole session, so any
     * difference in how many primitives earlier frames drew (an HLE
     * list versus the LLE microcode, or a skipped frame) moved the
     * noise of every later frame. SYNC_FULL runs on the main thread
     * after cmd_flush(), so no worker is reading the counters here. */
    for (k = 0; k < PARALLEL_MAX_WORKERS; k++)
        state[k].noise_seq = 0;

    // signal DP interrupt
    *config.gfx.mi_intr_reg |= DP_INTERRUPT;
    config.gfx.mi_intr_cb();
}

void rdp_set_other_modes(uint32_t wid, const uint32_t* args)
{
    state[wid].other_modes.atomic_prim         = (args[0] >> 23) & 1;
    state[wid].other_modes.cycle_type          = (args[0] >> 20) & 3;
    state[wid].rect_stale.valid = 0;
    state[wid].other_modes.persp_tex_en        = (args[0] >> 19) & 1;
    state[wid].other_modes.detail_tex_en       = (args[0] >> 18) & 1;
    state[wid].other_modes.sharpen_tex_en      = (args[0] >> 17) & 1;
    state[wid].other_modes.tex_lod_en          = (args[0] >> 16) & 1;
    state[wid].other_modes.en_tlut             = (args[0] >> 15) & 1;
    state[wid].other_modes.tlut_type           = (args[0] >> 14) & 1;
    state[wid].other_modes.sample_type         = (args[0] >> 13) & 1;
    state[wid].other_modes.mid_texel           = (args[0] >> 12) & 1;
    state[wid].other_modes.bi_lerp0            = (args[0] >> 11) & 1;
    state[wid].other_modes.bi_lerp1            = (args[0] >> 10) & 1;
    state[wid].other_modes.convert_one         = (args[0] >>  9) & 1;
    state[wid].other_modes.key_en              = (args[0] >>  8) & 1;
    state[wid].other_modes.rgb_dither_sel      = (args[0] >>  6) & 3;
    state[wid].other_modes.alpha_dither_sel    = (args[0] >>  4) & 3;
    state[wid].other_modes.blend_m1a_0         = (args[1] >> 30) & 3;
    state[wid].other_modes.blend_m1a_1         = (args[1] >> 28) & 3;
    state[wid].other_modes.blend_m1b_0         = (args[1] >> 26) & 3;
    state[wid].other_modes.blend_m1b_1         = (args[1] >> 24) & 3;
    state[wid].other_modes.blend_m2a_0         = (args[1] >> 22) & 3;
    state[wid].other_modes.blend_m2a_1         = (args[1] >> 20) & 3;
    state[wid].other_modes.blend_m2b_0         = (args[1] >> 18) & 3;
    state[wid].other_modes.blend_m2b_1         = (args[1] >> 16) & 3;
    state[wid].other_modes.force_blend         = (args[1] >> 14) & 1;
    state[wid].other_modes.alpha_cvg_select    = (args[1] >> 13) & 1;
    state[wid].other_modes.cvg_times_alpha     = (args[1] >> 12) & 1;
    state[wid].other_modes.z_mode              = (args[1] >> 10) & 3;
    state[wid].other_modes.cvg_dest            = (args[1] >>  8) & 3;
    state[wid].other_modes.color_on_cvg        = (args[1] >>  7) & 1;
    state[wid].other_modes.image_read_en       = (args[1] >>  6) & 1;
    state[wid].other_modes.z_update_en         = (args[1] >>  5) & 1;
    state[wid].other_modes.z_compare_en        = (args[1] >>  4) & 1;
    state[wid].other_modes.antialias_en        = (args[1] >>  3) & 1;
    state[wid].other_modes.z_source_sel        = (args[1] >>  2) & 1;
    state[wid].other_modes.dither_alpha_en     = (args[1] >>  1) & 1;
    state[wid].other_modes.alpha_compare_en    = (args[1] >>  0) & 1;

    set_blender_input(wid, 0, 0, &state[wid].blender1a_r[0], &state[wid].blender1a_g[0], &state[wid].blender1a_b[0], &state[wid].blender1b_a[0],
                      state[wid].other_modes.blend_m1a_0, state[wid].other_modes.blend_m1b_0);
    set_blender_input(wid, 0, 1, &state[wid].blender2a_r[0], &state[wid].blender2a_g[0], &state[wid].blender2a_b[0], &state[wid].blender2b_a[0],
                      state[wid].other_modes.blend_m2a_0, state[wid].other_modes.blend_m2b_0);
    set_blender_input(wid, 1, 0, &state[wid].blender1a_r[1], &state[wid].blender1a_g[1], &state[wid].blender1a_b[1], &state[wid].blender1b_a[1],
                      state[wid].other_modes.blend_m1a_1, state[wid].other_modes.blend_m1b_1);
    set_blender_input(wid, 1, 1, &state[wid].blender2a_r[1], &state[wid].blender2a_g[1], &state[wid].blender2a_b[1], &state[wid].blender2b_a[1],
                      state[wid].other_modes.blend_m2a_1, state[wid].other_modes.blend_m2b_1);

    state[wid].other_modes.f.stalederivs = 1;
}

void rdp_cmd(uint32_t wid, const uint32_t* args)
{
    uint32_t cmd_id = CMD_ID(args);
    rdp_commands[cmd_id].handler(wid, args);
}
