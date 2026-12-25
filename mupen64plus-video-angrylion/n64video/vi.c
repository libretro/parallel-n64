// anamorphic NTSC resolution
#define H_RES_NTSC 640
#define V_RES_NTSC 480

// anamorphic PAL resolution
#define H_RES_PAL 768
#define V_RES_PAL 576

// typical VI_V_SYNC values for NTSC and PAL
#define V_SYNC_NTSC 525
#define V_SYNC_PAL 625

// maximum possible size of the prescale area
#define PRESCALE_WIDTH H_RES_NTSC
#define PRESCALE_HEIGHT V_SYNC_PAL

#ifdef HAVE_RDP_SYNC
#include "../rdp_dump.h"
#endif

#include "device/aleck64/aleck64.h"

enum vi_type
{
    VI_TYPE_BLANK,      // no data, no sync
    VI_TYPE_RESERVED,   // unused, should never be set
    VI_TYPE_RGBA5551,   // 16 bit color (internally 18 bit RGBA5553)
    VI_TYPE_RGBA8888    // 32 bit color
};

enum vi_aa
{
    VI_AA_RESAMP_EXTRA_ALWAYS,  // resample and AA (always fetch extra lines)
    VI_AA_RESAMP_EXTRA,         // resample and AA (fetch extra lines if needed)
    VI_AA_RESAMP_ONLY,          // only resample (treat as all fully covered)
    VI_AA_REPLICATE             // replicate pixels, no interpolation
};

struct vi_reg_ctrl
{
    uint8_t type;
    bool gamma_dither_enable;
    bool gamma_enable;
    bool divot_enable;
    bool vbus_clock_enable;
    bool serrate;
    bool test_mode;
    uint8_t aa_mode;
    bool reserved;
    bool kill_we;
    uint8_t pixel_advance;
    bool dither_filter_enable;
};

typedef void(*vi_fetch_filter_func)(struct rgba*, uint32_t, uint32_t, struct vi_reg_ctrl, uint32_t, uint32_t);

/* The image the video interface reads: RDRAM at 1x, the pixel domain
 * when the renderer is upscaling. Set once per frame; the reads below
 * are what rdram.c's are, through these pointers, so the 1x path pays
 * nothing it did not already pay. */
static const uint16_t *vi_src16;
static const uint32_t *vi_src32;
static const uint8_t  *vi_src_hidden;
static uint32_t vi_mask16, vi_mask32, vi_lim16, vi_lim32;

/* bounds against the image the VI reads: RDRAM at 1x, the domain when
 * upscaling. The filters gate their neighbour fetches on these. */
static STRICTINLINE bool vi_valid_idx16(uint32_t in) { return (in & vi_mask16) <= vi_lim16; }
static STRICTINLINE bool vi_valid_idx32(uint32_t in) { return (in & vi_mask32) <= vi_lim32; }

static STRICTINLINE uint16_t vi_read_idx16(uint32_t in)
{
    in &= vi_mask16;
    return in <= vi_lim16 ? vi_src16[in ^ WORD_ADDR_XOR] : 0;
}
static STRICTINLINE uint16_t vi_read_idx16_fast(uint32_t in)
{
    return vi_src16[(in & vi_mask16) ^ WORD_ADDR_XOR];
}
static STRICTINLINE uint32_t vi_read_idx32(uint32_t in)
{
    in &= vi_mask32;
    return in <= vi_lim32 ? vi_src32[in] : 0;
}
static STRICTINLINE uint32_t vi_read_idx32_fast(uint32_t in)
{
    return vi_src32[in & vi_mask32];
}
static STRICTINLINE void vi_read_pair16(uint16_t* rdst, uint8_t* hdst, uint32_t in)
{
    in &= vi_mask16;
    if (in <= vi_lim16) {
        *rdst = vi_src16[in ^ WORD_ADDR_XOR];
        *hdst = vi_src_hidden[in];
    } else {
        *rdst = *hdst = 0;
    }
}

#include "vi/vi_simd.h"
#include "vi/gamma.c"
#include "vi/lerp.c"
#include "vi/divot.c"
#include "vi/video.c"
#include "vi/restore.c"
#include "vi/fetch.c"
#include "vi/fill.c"

// states
static uint32_t prevvicurrent;
static int32_t emucontrolsvicurrent;
static bool prevserrate;
static bool lowerfield;
static int32_t oldvstart;
static bool prevwasblank;
static int32_t vactivelines;
static bool ispal;
static int32_t minhpass;
static int32_t maxhpass;
static uint32_t x_add;
static uint32_t x_start;
static uint32_t y_add;
static uint32_t y_start;
static int32_t v_sync;
static int32_t vi_width_low;
static uint32_t frame_buffer;
static uint32_t tvfadeoutstate[PRESCALE_HEIGHT];

/* Advances once per processed field (single-threaded section). Each
 * scanline seeds its gamma-dither stream from (vi_field_count, y), so
 * the noise varies over time but is a pure function of field and line:
 * identical for every worker count, including the synchronous mode. */
static uint32_t vi_field_count;
/* Which path the persistent buffers have a field of, and in what size: the
 * next is woven with it, or it is shown again */
enum { VI_KEPT_NONE = 0, VI_KEPT_FULL, VI_KEPT_FAST, VI_KEPT_UPSCALED };
static uint32_t vi_kept_size;
static int vi_kept_by;
#define VI_IS_KEPT(by, size) (vi_kept_by == (by) && vi_kept_size == (size))
#define VI_KEEP(by, size) { vi_kept_by = (by); vi_kept_size = (size); }
static uint32_t zb_address;

// prescale buffer
struct rgba prescale[PRESCALE_WIDTH * PRESCALE_HEIGHT];
/* where the filter loop writes: the fixed buffer, or the upscaled one */
static struct rgba *vi_out = prescale;

/* Output buffer for the upscaled path: hres_raw * vres_raw pixels of
 * the finer grid, allocated only when the renderer is upscaling. */
static uint32_t vi_domain_index(uint32_t addr, uint32_t f, uint32_t bpp)
{
    uint32_t base, w, rel, r, c;
    if (!n64video_drawn_image_for(addr, &base, &w))
        return (addr * f * f) / bpp;
    rel = (addr - base) / bpp;
    r = rel / w; c = rel % w;
    return (base * f * f) / bpp + (r * f) * (w * f) + c * f;
}

static struct rgba *prescale_up;
static size_t prescale_up_pixels;
/* where the upscaled frame is written, and its row stride in pixels: the
 * buffer above, or one of the host's (vdac_acquire) so that presenting the
 * frame copies nothing */
static struct rgba *vi_up_out;
static size_t vi_up_stride;
/* the same for the unfiltered modes */
static struct rgba *vi_fast_out;
static uint32_t vi_fast_pitch;
/* the same for the 1x filtered path; when the frame is cropped to the
 * overscan, the lent buffer holds only the columns [minhpass, maxhpass)
 * of each row, and the rows' other pixels are not written */
static struct rgba *vi_direct;
static uint32_t vi_direct_w, vi_direct_h, vi_direct_pitch;
static bool vi_out_cropped;
static uint32_t prescale_ptr;
static int32_t linecount;

// parsed VI registers
static uint32_t** vi_reg_ptr;
static struct vi_reg_ctrl ctrl;
static int32_t hres, vres;
static int32_t hres_raw, vres_raw;
static int32_t v_start;
static int32_t h_start;
static int32_t v_current_line;

static void vi_init(void)
{
    vdac_init(&config);

    vi_gamma_init();
    vi_restore_init();

    memset(prescale, 0, sizeof(prescale));

    prevvicurrent = 0;
    emucontrolsvicurrent = -1;
    prevserrate = false;
    oldvstart = 1337;
    prevwasblank = false;
    zb_address = 0;

    vi_field_count = 0;
    vi_kept_by = VI_KEPT_NONE;
}

static void vi_process_full_parallel(uint32_t worker_id)
{
    int32_t y;
    struct rgba viaa_array[0xa10 << 1];
    struct rgba divot_array[0xa10 << 1];

    int32_t cache_marker = 0, cache_next_marker = 0, divot_cache_marker = 0, divot_cache_next_marker = 0;
    int32_t cache_marker_init = (x_start >> 10) - 1;

    struct rgba *viaa_cache = &viaa_array[0];
    struct rgba *viaa_cache_next = &viaa_array[0xa10];
    struct rgba *divot_cache = &divot_array[0];
    struct rgba *divot_cache_next = &divot_array[0xa10];

    struct rgba color, nextcolor, scancolor, scannextcolor;

    vi_fetch_filter_func vi_fetch_filter_ptr = ctrl.type & 1 ? vi_fetch_filter32 : vi_fetch_filter16;

    uint32_t pixels = 0, nextpixels = 0, fetchbugstate;

    int32_t xfrac = 0, yfrac = 0;
    int32_t line_x = 0, next_line_x = 0, prev_line_x = 0, far_line_x = 0;
    int32_t prev_scan_x = 0, scan_x = 0, next_scan_x = 0, far_scan_x = 0;
    int32_t prev_x = 0, cur_x = 0, next_x = 0, far_x = 0;

    bool cache_init = false;

    pixels = 0;

    int32_t y_begin = 0;
    int32_t y_end = vres;
    int32_t y_inc = 1;

    if (config.parallel) {
        y_begin = worker_id;
        y_inc = parallel_num_workers();
    }

    for (y = y_begin; y < y_end; y += y_inc) {
        int32_t x;
        uint32_t x_offs = x_start;
        uint32_t curry = y_start + y * y_add;
        uint32_t nexty = y_start + (y + 1) * y_add;
        uint32_t prevy = curry >> 10;
        uint32_t line_rseed = (vi_field_count * 0x9e3779b9u)
                            ^ ((uint32_t)y * 0x85ebca6bu) ^ 3u;

        cache_marker = cache_next_marker = cache_marker_init;
        if (ctrl.divot_enable) {
            divot_cache_marker = divot_cache_next_marker = cache_marker_init;
        }

        struct rgba* pixel_row = &vi_out[prescale_ptr + linecount * y];

        yfrac = (curry >> 5) & 0x1f;
        pixels = vi_width_low * prevy;
        nextpixels = vi_width_low + pixels;

        /* 1 on the row after one that ends on the line it started on: told
         * from the row itself, the one before may be another worker's */
        if (prevy == (nexty >> 10)) {
            fetchbugstate = 2;
        } else {
            fetchbugstate = y > 0 && ((curry - y_add) >> 10) == prevy;
        }

        if (hres > 0 && !(ctrl.type & 1)) {
            int32_t row_max = (int32_t)((x_offs + (uint32_t)(hres - 1) * x_add) >> 10) + (ctrl.divot_enable ? 3 : 2);
            int need_next = ctrl.aa_mode != VI_AA_REPLICATE && yfrac != 0;
            if (row_max > cache_marker) {
                vi_fill_cache16(viaa_cache, cache_marker + 1, row_max, frame_buffer, pixels, ctrl, vi_width_low, 0);
                cache_marker = row_max;
            }
            if (need_next && row_max > cache_next_marker) {
                vi_fill_cache16(viaa_cache_next, cache_next_marker + 1, row_max, frame_buffer, nextpixels, ctrl, vi_width_low, fetchbugstate);
                cache_next_marker = row_max;
            }
            if (ctrl.divot_enable) {
                int32_t dlo = (int32_t)(x_offs >> 10) + 1;
                int32_t dhi = row_max - 1;
                if (dhi > divot_cache_marker) {
                    int32_t from = divot_cache_marker + 1 > dlo ? divot_cache_marker + 1 : dlo;
                    vi_fill_divot_row(divot_cache, viaa_cache, from, dhi);
                    divot_cache_marker = dhi;
                }
                if (need_next && dhi > divot_cache_next_marker) {
                    int32_t from = divot_cache_next_marker + 1 > dlo ? divot_cache_next_marker + 1 : dlo;
                    vi_fill_divot_row(divot_cache_next, viaa_cache_next, from, dhi);
                    divot_cache_next_marker = dhi;
                }
            }

            {
                const struct rgba* lsrc = ctrl.divot_enable ? divot_cache : viaa_cache;
                const struct rgba* lsrcn = ctrl.divot_enable ? divot_cache_next : viaa_cache_next;
                if (vi_out_cropped)
                    /* the row from minhpass, which is where it starts */
                    vi_lerp_row(pixel_row, maxhpass - minhpass, 0, maxhpass - minhpass, lsrc, lsrcn,
                                x_offs + (uint32_t)minhpass * x_add, x_add, (uint32_t)yfrac, ctrl.aa_mode != VI_AA_REPLICATE);
                else
                    vi_lerp_row(pixel_row, hres, minhpass, maxhpass, lsrc, lsrcn, x_offs, x_add, (uint32_t)yfrac, ctrl.aa_mode != VI_AA_REPLICATE);
            }

            if (ctrl.gamma_enable || ctrl.gamma_dither_enable) {
                int32_t gx_hi = maxhpass < hres ? maxhpass : hres;
                if (vi_out_cropped)
                    vi_gamma_row(pixel_row, 0, maxhpass - minhpass, ctrl.gamma_enable, ctrl.gamma_dither_enable, &line_rseed);
                else
                    vi_gamma_row(pixel_row, minhpass > 0 ? minhpass : 0, gx_hi, ctrl.gamma_enable, ctrl.gamma_dither_enable, &line_rseed);
            }
        } else
        for (x = 0; x < hres; x++, x_offs += x_add) {
            line_x = x_offs >> 10;
            prev_line_x = line_x - 1;
            next_line_x = line_x + 1;
            far_line_x = line_x + 2;

            cur_x = pixels + line_x;
            prev_x = pixels + prev_line_x;
            next_x = pixels + next_line_x;
            far_x = pixels + far_line_x;

            scan_x = nextpixels + line_x;
            prev_scan_x = nextpixels + prev_line_x;
            next_scan_x = nextpixels + next_line_x;
            far_scan_x = nextpixels + far_line_x;

            line_x++;
            prev_line_x++;
            next_line_x++;
            far_line_x++;

            xfrac = (x_offs >> 5) & 0x1f;

            if (prev_line_x > cache_marker) {
                vi_fetch_filter_ptr(&viaa_cache[prev_line_x], frame_buffer, prev_x, ctrl, vi_width_low, 0);
                vi_fetch_filter_ptr(&viaa_cache[line_x], frame_buffer, cur_x, ctrl, vi_width_low, 0);
                vi_fetch_filter_ptr(&viaa_cache[next_line_x], frame_buffer, next_x, ctrl, vi_width_low, 0);
                cache_marker = next_line_x;
            } else if (line_x > cache_marker) {
                vi_fetch_filter_ptr(&viaa_cache[line_x], frame_buffer, cur_x, ctrl, vi_width_low, 0);
                vi_fetch_filter_ptr(&viaa_cache[next_line_x], frame_buffer, next_x, ctrl, vi_width_low, 0);
                cache_marker = next_line_x;
            } else if (next_line_x > cache_marker) {
                vi_fetch_filter_ptr(&viaa_cache[next_line_x], frame_buffer, next_x, ctrl, vi_width_low, 0);
                cache_marker = next_line_x;
            }

            if (prev_line_x > cache_next_marker) {
                vi_fetch_filter_ptr(&viaa_cache_next[prev_line_x], frame_buffer, prev_scan_x, ctrl, vi_width_low, fetchbugstate);
                vi_fetch_filter_ptr(&viaa_cache_next[line_x], frame_buffer, scan_x, ctrl, vi_width_low, fetchbugstate);
                vi_fetch_filter_ptr(&viaa_cache_next[next_line_x], frame_buffer, next_scan_x, ctrl, vi_width_low, fetchbugstate);
                cache_next_marker = next_line_x;
            } else if (line_x > cache_next_marker) {
                vi_fetch_filter_ptr(&viaa_cache_next[line_x], frame_buffer, scan_x, ctrl, vi_width_low, fetchbugstate);
                vi_fetch_filter_ptr(&viaa_cache_next[next_line_x], frame_buffer, next_scan_x, ctrl, vi_width_low, fetchbugstate);
                cache_next_marker = next_line_x;
            } else if (next_line_x > cache_next_marker) {
                vi_fetch_filter_ptr(&viaa_cache_next[next_line_x], frame_buffer, next_scan_x, ctrl, vi_width_low, fetchbugstate);
                cache_next_marker = next_line_x;
            }

            if (ctrl.divot_enable) {
                if (far_line_x > cache_marker) {
                    vi_fetch_filter_ptr(&viaa_cache[far_line_x], frame_buffer, far_x, ctrl, vi_width_low, 0);
                    cache_marker = far_line_x;
                }

                if (far_line_x > cache_next_marker) {
                    vi_fetch_filter_ptr(&viaa_cache_next[far_line_x], frame_buffer, far_scan_x, ctrl, vi_width_low, fetchbugstate);
                    cache_next_marker = far_line_x;
                }

                if (line_x > divot_cache_marker) {
                    divot_filter(&divot_cache[line_x], viaa_cache[line_x], viaa_cache[prev_line_x], viaa_cache[next_line_x]);
                    divot_filter(&divot_cache[next_line_x], viaa_cache[next_line_x], viaa_cache[line_x], viaa_cache[far_line_x]);
                    divot_cache_marker = next_line_x;
                } else if (next_line_x > divot_cache_marker) {
                    divot_filter(&divot_cache[next_line_x], viaa_cache[next_line_x], viaa_cache[line_x], viaa_cache[far_line_x]);
                    divot_cache_marker = next_line_x;
                }

                if (line_x > divot_cache_next_marker) {
                    divot_filter(&divot_cache_next[line_x], viaa_cache_next[line_x], viaa_cache_next[prev_line_x], viaa_cache_next[next_line_x]);
                    divot_filter(&divot_cache_next[next_line_x], viaa_cache_next[next_line_x], viaa_cache_next[line_x], viaa_cache_next[far_line_x]);
                    divot_cache_next_marker = next_line_x;
                } else if (next_line_x > divot_cache_next_marker) {
                    divot_filter(&divot_cache_next[next_line_x], viaa_cache_next[next_line_x], viaa_cache_next[line_x], viaa_cache_next[far_line_x]);
                    divot_cache_next_marker = next_line_x;
                }

                color = divot_cache[line_x];
            } else {
                color = viaa_cache[line_x];
            }

            bool lerping = ctrl.aa_mode != VI_AA_REPLICATE && (xfrac || yfrac);

            if (lerping) {
                if (ctrl.divot_enable) {
                    nextcolor = divot_cache[next_line_x];
                    scancolor = divot_cache_next[line_x];
                    scannextcolor = divot_cache_next[next_line_x];
                } else {
                    nextcolor = viaa_cache[next_line_x];
                    scancolor = viaa_cache_next[line_x];
                    scannextcolor = viaa_cache_next[next_line_x];
                }

                vi_vl_lerp(&color, scancolor, yfrac);
                vi_vl_lerp(&nextcolor, scannextcolor, yfrac);
                vi_vl_lerp(&color, nextcolor, xfrac);
            }

            if (x >= minhpass && x < maxhpass) {
                struct rgba* pixel = &pixel_row[vi_out_cropped ? x - minhpass : x];
                *pixel = color;
                gamma_filters(pixel, ctrl.gamma_enable, ctrl.gamma_dither_enable, &line_rseed);
            } else if (!vi_out_cropped) {
                struct rgba* pixel = &pixel_row[x];
                pixel->r = pixel->g = pixel->b = 0;
            }
        }

        if (!cache_init && y_add == 0x400) {
            cache_marker = cache_next_marker;
            cache_next_marker = cache_marker_init;

            struct rgba* tempccvgptr = viaa_cache;
            viaa_cache = viaa_cache_next;
            viaa_cache_next = tempccvgptr;
            if (ctrl.divot_enable) {
                divot_cache_marker = divot_cache_next_marker;
                divot_cache_next_marker = cache_marker_init;
                tempccvgptr = divot_cache;
                divot_cache = divot_cache_next;
                divot_cache_next = tempccvgptr;
            }

            cache_init = true;
        }
    }
}

static bool vi_process_full(void)
{
    bool isblank = (ctrl.type & 2) == 0;
    bool validinterlace = !isblank && ctrl.serrate;

    if (validinterlace) {
        if (prevserrate && emucontrolsvicurrent < 0) {
            emucontrolsvicurrent = v_current_line != prevvicurrent;
        }

        if (emucontrolsvicurrent == 1) {
            lowerfield = v_current_line ^ 1;
        } else if (!emucontrolsvicurrent) {
            if (v_start == oldvstart) {
                lowerfield ^= true;
            } else {
                lowerfield = v_start < oldvstart;
            }
        }

        prevvicurrent = v_current_line;
        oldvstart = v_start;
    }

    prevserrate = validinterlace;

    /* with no field before this one to weave it with, it has every line */
    const bool bob = ctrl.serrate && (config.vi.bob_deinterlace || !VI_IS_KEPT(VI_KEPT_FULL, 0));

    bool validh = hres > 0 && h_start < PRESCALE_WIDTH;
    int32_t h_end = hres + h_start; // note: the result appears to be different to VI_H_END
    int32_t hrightblank = PRESCALE_WIDTH - h_end;

    if (isblank && prevwasblank) {
        return false;
    }

    prevwasblank = isblank;

    linecount = PRESCALE_WIDTH << ctrl.serrate;
    prescale_ptr = v_start * linecount + h_start + (lowerfield ? PRESCALE_WIDTH : 0);

    /* Render straight into the host's buffer when it lends one, so that
     * presenting the frame copies nothing. The fixed buffer is persistent -
     * its borders are cleared once and an interlaced field leaves the other
     * field's lines in place - and the host's is not, so this is for a frame
     * every line of which is drawn this frame: a progressive one, or an
     * interlaced one under bob deinterlacing, which fills the other field's
     * lines from this one's. Its picture has to lie wholly inside the
     * presented area. Uncropped, the buffer's borders are cleared here every
     * frame; cropped to the overscan, the buffer is the crop, and the rows
     * write only the columns in it. The loop lerps and gamma-corrects its
     * rows in place, so the memory has to be readable. */
    vi_direct = NULL;
    vi_out = prescale;
    vi_out_cropped = false;
    if (!isblank && validh && (!ctrl.serrate || config.vi.bob_deinterlace)
        && v_start >= 0 && vres > 0 && h_start >= 0 && hres > 0 && h_start + hres <= PRESCALE_WIDTH)
    {
        const int32_t full_h = ispal ? V_RES_PAL : V_RES_NTSC;
        const int32_t field = ctrl.serrate ? lowerfield : 0;
        bool fits;
        uint32_t host_pitch = 0;

        if (config.vi.hide_overscan) {
            /* the crop as presented below: rows from v_start, columns
             * [minhpass, maxhpass) of the active picture */
            fits = minhpass >= 0 && minhpass < maxhpass && maxhpass <= hres
                && !(emucontrolsvicurrent && lowerfield)
                && ((v_start + vres) << ctrl.serrate) <= full_h;
            vi_direct_w = (uint32_t)(maxhpass - minhpass);
            vi_direct_h = (uint32_t)(vres << ctrl.serrate);
        } else {
            fits = ((v_start + vres) << ctrl.serrate) <= (full_h >> !ctrl.serrate);
            vi_direct_w = PRESCALE_WIDTH;
            vi_direct_h = (uint32_t)(full_h >> !ctrl.serrate);
        }
        if (fits)
            vi_direct = vdac_acquire(vi_direct_w, vi_direct_h, &host_pitch, true);
        if (vi_direct && config.vi.hide_overscan)
        {
            vi_direct_pitch = host_pitch;
            vi_out = vi_direct;
            vi_out_cropped = true;
            linecount = (int32_t)(host_pitch << ctrl.serrate);
            prescale_ptr = (uint32_t)field * host_pitch;
        }
        else if (vi_direct)
        {
            int32_t lo = h_start + (minhpass > 0 ? minhpass : 0);
            int32_t hi = h_start + (maxhpass < hres ? maxhpass : hres);
            int32_t top = v_start << ctrl.serrate, bottom = (v_start + vres) << ctrl.serrate;
            uint32_t r;
            if (lo > hi) lo = hi;
            for (r = 0; r < vi_direct_h; r++)
            {
                struct rgba *row = &vi_direct[(size_t)r * host_pitch];
                if ((int32_t)r < top || (int32_t)r >= bottom)
                    memset(row, 0, PRESCALE_WIDTH * sizeof(*row));
                else
                {
                    memset(row, 0, (size_t)lo * sizeof(*row));
                    memset(row + hi, 0, (size_t)(PRESCALE_WIDTH - hi) * sizeof(*row));
                }
            }
            vi_direct_pitch = host_pitch;
            vi_out = vi_direct;
            linecount = (int32_t)(host_pitch << ctrl.serrate);
            prescale_ptr = (uint32_t)(top + field) * host_pitch + (uint32_t)h_start;
        }
    }

    int32_t i;
    if (isblank) {
        // blank signal, clear entire screen buffer
        vi_kept_by = VI_KEPT_NONE;
        memset(tvfadeoutstate, 0, PRESCALE_HEIGHT * sizeof(uint32_t));
        memset(prescale, 0, sizeof(prescale));
    } else {
        // clear left border
        int32_t j;
        if (h_start > 0 && h_start < PRESCALE_WIDTH) {
            for (i = 0; i < vactivelines; i++) {
                memset(&prescale[i * PRESCALE_WIDTH], 0, h_start * sizeof(uint32_t));
            }
        }

        // clear right border
        if (h_end >= 0 && h_end < PRESCALE_WIDTH) {
            for (i = 0; i < vactivelines; i++) {
                memset(&prescale[i * PRESCALE_WIDTH + h_end], 0, hrightblank * sizeof(uint32_t));
            }
        }

        // clear top border
        for (i = 0; i < ((v_start << ctrl.serrate) + lowerfield); i++) {
            if (tvfadeoutstate[i]) {
                tvfadeoutstate[i]--;
                if (!tvfadeoutstate[i]) {
                    if (validh) {
                        memset(&prescale[i * PRESCALE_WIDTH + h_start], 0, hres * sizeof(uint32_t));
                    } else {
                        memset(&prescale[i * PRESCALE_WIDTH], 0, PRESCALE_WIDTH * sizeof(uint32_t));
                    }
                }
            }
        }

        if (!ctrl.serrate) {
            for(j = 0; j < vres; j++) {
                if (validh) {
                    tvfadeoutstate[i] = 2;
                } else if (tvfadeoutstate[i]) {
                    tvfadeoutstate[i]--;
                    if (!tvfadeoutstate[i]) {
                        memset(&prescale[i * PRESCALE_WIDTH], 0, PRESCALE_WIDTH * sizeof(uint32_t));
                    }
                }

                i++;
            }
        } else {
            for(j = 0; j < vres; j++) {
                if (validh) {
                    tvfadeoutstate[i] = 2;
                } else if (tvfadeoutstate[i]) {
                    tvfadeoutstate[i]--;
                    if (!tvfadeoutstate[i]) {
                        memset(&prescale[i * PRESCALE_WIDTH], 0, PRESCALE_WIDTH * sizeof(uint32_t));
                    }
                }

                if (tvfadeoutstate[i + 1]) {
                    tvfadeoutstate[i + 1]--;
                    if (!tvfadeoutstate[i + 1]) {
                        if (validh) {
                            memset(&prescale[(i + 1) * PRESCALE_WIDTH + h_start], 0, hres * sizeof(uint32_t));
                        } else {
                            memset(&prescale[(i + 1) * PRESCALE_WIDTH], 0, PRESCALE_WIDTH * sizeof(uint32_t));
                        }
                    }
                }

                i += 2;
            }
        }

        // clear bottom border
        for (; i < vactivelines; i++) {
            if (tvfadeoutstate[i]) {
                tvfadeoutstate[i]--;
            }
            if (!tvfadeoutstate[i]) {
                if (validh) {
                    memset(&prescale[i * PRESCALE_WIDTH + h_start], 0, hres * sizeof(uint32_t));
                } else {
                    memset(&prescale[i * PRESCALE_WIDTH], 0, PRESCALE_WIDTH * sizeof(uint32_t));
                }
            }
        }
    }

    if (!validh) {
        return false;
    }

    // run filter update in parallel if enabled
    if (config.parallel) {
        parallel_run(vi_process_full_parallel);
    } else {
        vi_process_full_parallel(0);
    }

    if (ctrl.serrate && !vi_direct)
        VI_KEEP(VI_KEPT_FULL, 0)
    else
        vi_kept_by = VI_KEPT_NONE;

    // bob deinterlacing: overwrite the stale sibling lines with the field
    // just rendered instead of leaving the previous field woven in
    if (bob) {
        int32_t sibling_off = lowerfield ? -1 : 1;
        int32_t n;
        if (vi_direct) {
            /* the field's lines are every other row of the buffer, from the
             * one prescale_ptr starts on */
            const size_t pitch = vi_direct_pitch;
            const size_t width = vi_out_cropped ? vi_direct_w : PRESCALE_WIDTH;
            int32_t row = (int32_t)(prescale_ptr / pitch);
            for (n = 0; n < vres; n++, row += 2) {
                int32_t sib = row + sibling_off;
                if (sib < 0 || (uint32_t)sib >= vi_direct_h)
                    continue;
                memcpy(&vi_direct[(size_t)sib * pitch], &vi_direct[(size_t)row * pitch],
                       width * sizeof(vi_direct[0]));
            }
        } else {
            int32_t row = (v_start << 1) + lowerfield;
            for (n = 0; n < vres; n++, row += 2) {
                int32_t sib = row + sibling_off;
                if (row < 0 || row >= PRESCALE_HEIGHT || sib < 0 || sib >= PRESCALE_HEIGHT)
                    continue;
                memcpy(&prescale[sib * PRESCALE_WIDTH], &prescale[row * PRESCALE_WIDTH],
                       PRESCALE_WIDTH * sizeof(prescale[0]));
            }
        }
    }

    // the E90 board draws mtetrisc's playfield with a sprite chip of its own,
    // over the finished VI frame and in the active picture's coordinates
    if (vi_out_cropped)
        aleck64_e90_overlay(vi_direct, vi_direct_pitch, hres, vres << ctrl.serrate,
                            (uint32_t)x_add * hres / 1024, (uint32_t)minhpass, (uint32_t)maxhpass);
    else
        aleck64_e90_overlay(vi_direct ? &vi_direct[((size_t)v_start << ctrl.serrate) * vi_direct_pitch + h_start]
                                      : &prescale[((uint32_t)v_start << ctrl.serrate) * PRESCALE_WIDTH + h_start],
                            vi_direct ? vi_direct_pitch : PRESCALE_WIDTH, hres, vres << ctrl.serrate,
                            (uint32_t)x_add * hres / 1024, 0, (uint32_t)hres);

    // finish and send buffer to screen
    struct frame_buffer fb;
    fb.pixels = prescale;
    fb.pitch = PRESCALE_WIDTH;
    if (vi_direct)
    {
        fb.pixels = vi_direct;
        fb.pitch = vi_direct_pitch;
        vi_out = prescale;
    }

    if (vi_out_cropped) {
        // the lent buffer is the crop
        fb.width = vi_direct_w;
        fb.height = vi_direct_h;
        fb.height_out = (vres << 1) * V_SYNC_NTSC / v_sync;
        vi_out_cropped = false;
    } else if (config.vi.hide_overscan) {
        // crop away overscan area from prescale
        fb.width = maxhpass - minhpass;
        fb.height = vres << ctrl.serrate;
        fb.height_out = (vres << 1) * V_SYNC_NTSC / v_sync;
        int32_t x = h_start + minhpass;
        int32_t y = (v_start + (emucontrolsvicurrent ? lowerfield : 0)) << ctrl.serrate;
        fb.pixels += x + y * fb.pitch;
    } else {
        // use entire prescale buffer
        fb.width = PRESCALE_WIDTH;
        fb.height = (ispal ? V_RES_PAL : V_RES_NTSC) >> !ctrl.serrate;
        fb.height_out = V_RES_NTSC;
    }

    // convert to 16:9 if enabled
    if (config.vi.widescreen) {
        fb.height_out = fb.height_out * 3 / 4;
    }

    vdac_write(&fb);

    return fb.width > 0 && fb.height > 0;
}

static void vi_process_fast_parallel(uint32_t worker_id)
{
    int32_t y;
    int32_t y_begin = 0;
    int32_t y_end = vres_raw;
    int32_t y_inc = 1;

    if (config.parallel) {
        y_begin = worker_id;
        y_inc = parallel_num_workers();
    }

    for (y = y_begin; y < y_end; y += y_inc) {
        int32_t x;
        int32_t line = y * vi_width_low;
        uint32_t line_rseed = (vi_field_count * 0x9e3779b9u)
                            ^ ((uint32_t)y * 0x85ebca6bu) ^ 3u;

        struct rgba* pixel_row = &vi_fast_out[(size_t)y * vi_fast_pitch];

        for (x = 0; x < hres_raw; x++) {
            struct rgba* pixel = &pixel_row[x];

            switch (config.vi.mode) {
                case VI_MODE_COLOR:
                    switch (ctrl.type) {
                        case VI_TYPE_RGBA5551: {
                            uint16_t pix = vi_read_idx16((frame_buffer >> 1) + line + x);
                            pixel->r = RGBA16_R(pix);
                            pixel->g = RGBA16_G(pix);
                            pixel->b = RGBA16_B(pix);
                            break;
                        }

                        case VI_TYPE_RGBA8888: {
                            uint32_t pix = vi_read_idx32((frame_buffer >> 2) + line + x);
                            pixel->r = RGBA32_R(pix);
                            pixel->g = RGBA32_G(pix);
                            pixel->b = RGBA32_B(pix);
                            break;
                        }

                        default:
                            return;
                    }

                    gamma_filters(pixel, ctrl.gamma_enable, false, &line_rseed);
                    break;

                case VI_MODE_DEPTH: {
                    if (zb_address) {
                        pixel->r = pixel->g = pixel->b = vi_read_idx16((zb_address >> 1) + line + x) >> 8;
                    }
                    break;
                }

                case VI_MODE_COVERAGE: {
                    // TODO: incorrect for RGBA8888?
                    uint8_t hval;
                    uint16_t pix;
                    vi_read_pair16(&pix, &hval, (frame_buffer >> 1) + line + x);
                    pixel->r = pixel->g = pixel->b = (((pix & 1) << 2) | hval) << 5;
                    break;
                }

                default:
                    return;
            }
        }
    }
}

/* Upscaled output: the framebuffer the VI points at, straight out of
 * the pixel domain at the renderer's finer resolution, converted like
 * the unfiltered path converts colour. The video interface's own
 * filters - anti-aliasing, divot, gamma dither - work in console
 * pixels and are not applied on this grid. The rows are split across
 * the worker pool. */
static void vi_process_upscaled_parallel(uint32_t worker_id)
{
    uint32_t f = al_scale, samples = f * f;
    int32_t y, y_begin = 0, y_inc = 1;
    int32_t width  = hres_raw;            /* scaled */
    uint32_t stride = vi_width_low * f;   /* domain pixels per domain row */
    const uint16_t *dom16 = (const uint16_t*)n64video_pixel_domain();
    const uint32_t *dom32 = (const uint32_t*)dom16;
    uint32_t base16 = vi_domain_index(frame_buffer, f, 2);
    uint32_t base32 = vi_domain_index(frame_buffer, f, 4);

    if (config.parallel) {
        y_begin = worker_id;
        y_inc = parallel_num_workers();
    }
    for (y = y_begin; y < vres_raw; y += y_inc) {
        struct rgba *pixel_row = &vi_up_out[(size_t)y * vi_up_stride];
        uint32_t line = stride * (uint32_t)y;
        int32_t x;
        if (ctrl.type == VI_TYPE_RGBA5551) {
            for (x = 0; x < width; x++) {
                uint16_t pix = dom16[((base16 + line + (uint32_t)x) & px_mask16) ^ WORD_ADDR_XOR];
                pixel_row[x].r = RGBA16_R(pix);
                pixel_row[x].g = RGBA16_G(pix);
                pixel_row[x].b = RGBA16_B(pix);
            }
        } else {
            for (x = 0; x < width; x++) {
                uint32_t pix = dom32[(base32 + line + (uint32_t)x) & px_mask32];
                pixel_row[x].r = RGBA32_R(pix);
                pixel_row[x].g = RGBA32_G(pix);
                pixel_row[x].b = RGBA32_B(pix);
            }
        }
    }
}

static bool vi_process_upscaled(void)
{
    struct frame_buffer fb;
    int32_t filtered_width, filtered_height;
    int32_t up_w, up_h;
    bool up_filtered;
    size_t need;
    uint32_t f = al_scale;

    /* Output geometry: the console's, scaled. x_add and y_add are source
     * samples per output pixel and stay as they are - the source has a
     * factor more samples and the output a factor more pixels. */
    hres_raw = (int32_t)x_add * hres / 1024 * (int32_t)f;
    vres_raw = (int32_t)y_add * vres / 1024 * (int32_t)f;
    if (hres_raw <= 0 || vres_raw <= 0 || !(ctrl.type & 2))
        return false;

    /* the filtered loop writes the VI's output width per row - hres,
     * which the console's VI doubles for a 320-wide image - so the
     * buffer is sized for the larger of the two shapes */
    need = (size_t)hres_raw * vres_raw;
    if ((size_t)hres * f * (size_t)vres * f > need)
        need = (size_t)hres * f * (size_t)vres * f;
    if (need > prescale_up_pixels) {
        free(prescale_up);
        prescale_up = (struct rgba*)malloc(need * sizeof(*prescale_up));
        prescale_up_pixels = prescale_up ? need : 0;
        if (!prescale_up)
            return false;
    }

    up_filtered = config.vi.mode == VI_MODE_NORMAL
        && (ctrl.aa_mode != VI_AA_REPLICATE || ctrl.divot_enable || ctrl.gamma_enable);
    up_w = up_filtered ? hres * (int32_t)f : hres_raw;
    up_h = up_filtered ? vres * (int32_t)f : vres_raw;
    /* Render straight into the host's buffer when it lends one. Both loops
     * write every pixel of the frame, so nothing of an earlier frame is
     * needed - except in interlaced modes, where a field leaves the other
     * field's lines as they were. The filtered loop lerps and gamma-corrects
     * its rows in place, so it needs memory it can read back. */
    vi_up_out = NULL;
    if (!ctrl.serrate)
    {
        uint32_t host_pitch = 0;
        vi_up_out = vdac_acquire((uint32_t)up_w, (uint32_t)up_h, &host_pitch, up_filtered);
        vi_up_stride = host_pitch;
    }
    if (!vi_up_out)
    {
        vi_up_out = prescale_up;
        vi_up_stride = (size_t)up_w;
    }

    if (up_filtered)
    {
        /* Filtered: the full loop - anti-aliasing, divot, gamma, lerp -
         * with its geometry scaled: hres and vres in output pixels, the
         * start offsets and the row stride in source samples, the
         * framebuffer at its domain address. Output rows are dense. */
        hres        = hres * (int32_t)f;
        vres        = vres * (int32_t)f;
        x_start    *= f;
        y_start    *= f;
        vi_width_low = vi_width_low * f;
        frame_buffer = vi_domain_index(frame_buffer, f, (ctrl.type == VI_TYPE_RGBA8888) ? 4 : 2) * ((ctrl.type == VI_TYPE_RGBA8888) ? 4 : 2);
        vi_out      = vi_up_out;
        prescale_ptr = 0;
        linecount   = (int32_t)vi_up_stride;
        minhpass = 0;
        maxhpass = hres;
        /* The supersampling has already anti-aliased the edges. The VI's
         * coverage-driven blend, run again on this grid, would instead
         * mix a fully-covered sample with a fully-covered neighbour of
         * another surface wherever they meet - the moat bleeding into
         * the sand along their shared edge. Treat every sample as fully
         * covered: the resample for scaling still runs, the coverage AA
         * does not. */
        ctrl.aa_mode = VI_AA_RESAMP_ONLY;
        if (config.parallel)
            parallel_run(vi_process_full_parallel);
        else
            vi_process_full_parallel(0);
        vi_out = prescale;
        /* the filtered loop writes hres x vres output pixels */
        hres_raw = hres;
        vres_raw = vres;
    }
    /* (every other interlaced frame is the one before) */
    else if (!ctrl.serrate || !v_current_line
             || !VI_IS_KEPT(VI_KEPT_UPSCALED, (uint32_t)hres_raw << 16 | (uint32_t)vres_raw))
    {
        if (config.parallel)
            parallel_run(vi_process_upscaled_parallel);
        else
            vi_process_upscaled_parallel(0);
        if (ctrl.serrate)
            VI_KEEP(VI_KEPT_UPSCALED, (uint32_t)hres_raw << 16 | (uint32_t)vres_raw)
    }
    if (up_filtered || !ctrl.serrate)
        vi_kept_by = VI_KEPT_NONE;

    fb.pixels = vi_up_out;
    fb.width  = hres_raw;
    fb.height = vres_raw;
    fb.pitch  = (uint32_t)vi_up_stride;
    filtered_width  = maxhpass - minhpass;
    filtered_height = (vres << 1) * V_SYNC_NTSC / v_sync;
    fb.height_out = fb.width * filtered_height / filtered_width;
    if (config.vi.widescreen)
        fb.height_out = fb.height_out * 3 / 4;
    vdac_write(&fb);
    return fb.width > 0 && fb.height > 0;
}

static bool vi_process_fast(void)
{
    // note: this is probably a very, very crude method to get the frame size,
    // but should hopefully work most of the time
    hres_raw = (int32_t)x_add * hres / 1024;
    vres_raw = (int32_t)y_add * vres / 1024;

    // skip invalid frame sizes
    if (hres_raw <= 0 || vres_raw <= 0) {
        return false;
    }

    // skip blank/invalid modes
    if (!(ctrl.type & 2)) {
        return false;
    }

    // drop every other interlaced frame to avoid "wobbly" output due to the
    // vertical offset: the frame before is shown again
    if (ctrl.serrate && v_current_line && VI_IS_KEPT(VI_KEPT_FAST, 0)) {
        return false;
    }
    VI_KEEP(VI_KEPT_FAST, 0)

    /* Into the host's buffer when it lends one, so that presenting the
     * frame copies nothing: every pixel is written each frame, except the
     * depth view's with no depth buffer, which keeps what was there. The
     * gamma filters read back what they write. */
    vi_fast_out = prescale;
    vi_fast_pitch = (uint32_t)hres_raw;
    if (config.vi.mode != VI_MODE_DEPTH || zb_address) {
        uint32_t host_pitch = 0;
        struct rgba *host = vdac_acquire((uint32_t)hres_raw, (uint32_t)vres_raw, &host_pitch, true);
        if (host) {
            vi_fast_out = host;
            vi_fast_pitch = host_pitch;
        }
    }

    // run filter update in parallel if enabled
    if (config.parallel) {
        parallel_run(vi_process_fast_parallel);
    } else {
        vi_process_fast_parallel(0);
    }

    // finish and send buffer to screen
    struct frame_buffer fb;
    fb.pixels = vi_fast_out;
    fb.width = hres_raw;
    fb.height = vres_raw;
    fb.pitch = vi_fast_pitch;

    // get display size of filtered mode
    int32_t filtered_width = maxhpass - minhpass;
    int32_t filtered_height = (vres << 1) * V_SYNC_NTSC / v_sync;

/*  TOFIX it's cropping the right side atm, bypass to show the full width instead
    // re-calculate cropped 8 pixel area on the left and right from filtered mode
    int32_t border_width = (hres - filtered_width) * hres_raw / hres;
    fb.pixels += (border_width / 2) + 1;
    fb.width -= border_width;
*/

    // force aspect ratio of filtered mode
    fb.height_out = fb.width * filtered_height / filtered_width;

    // convert to 16:9 if enabled
    if (config.vi.widescreen) {
        fb.height_out = fb.height_out * 3 / 4;
    }

    vdac_write(&fb);

    return fb.width > 0 && fb.height > 0;
}

void vi_set_zbuffer_address(uint32_t address)
{
    zb_address = address;
}

/* What tells the fields apart, and the count that seeds their dither */
static void vi_field_save(uint32_t* out)
{
    out[0] = vi_field_count;
    out[1] = prevvicurrent;
    out[2] = (uint32_t)emucontrolsvicurrent;
    out[3] = (uint32_t)oldvstart;
    out[4] = prevserrate;
    out[5] = lowerfield;
}

/* The buffers have another picture than the one that comes next goes with */
static void vi_field_lost(void)
{
    memset(tvfadeoutstate, 0, sizeof(tvfadeoutstate));
    memset(prescale, 0, sizeof(prescale));
    vi_kept_by = VI_KEPT_NONE;
}

static void vi_field_load(const uint32_t* in)
{
    if (!RDP_FIELD_NEAR(in[0] + 1u, vi_field_count))
        vi_field_lost();
    else
    {
        /* a field may be drawn again: the other one's lines do not fade */
        uint32_t i;
        for (i = 0; i < PRESCALE_HEIGHT; i++)
            if (tvfadeoutstate[i])
                tvfadeoutstate[i] = 2;
    }
    vi_field_count       = in[0];
    prevvicurrent        = in[1];
    emucontrolsvicurrent = (int32_t)in[2];
    oldvstart            = (int32_t)in[3];
    prevserrate          = in[4] != 0;
    lowerfield           = in[5] != 0;
}

void n64video_update_screen(void)
{
    // check for configuration errors
    if (config.vi.mode >= VI_MODE_NUM) {
        msg_error("Invalid VI mode: %d", config.vi.mode);
    }

    // parse and check some common registers
    vi_reg_ptr = config.gfx.vi_reg;

    /* the image to read from: RDRAM, or the pixel domain when upscaling */
    if (al_scale > 1) {
        vi_src16 = px16; vi_src32 = px32; vi_src_hidden = px_hidden;
        vi_mask16 = px_mask16; vi_mask32 = px_mask32; vi_lim16 = pxlim16; vi_lim32 = pxlim32;
    } else {
        vi_src16 = rdram16; vi_src32 = rdram32; vi_src_hidden = rdram_hidden;
        vi_mask16 = RDRAM_MASK >> 1; vi_mask32 = RDRAM_MASK >> 2; vi_lim16 = idxlim16; vi_lim32 = idxlim32;
    }

    /* On a ROM reload the plugin is reconnected in two steps: initiateGFX runs
     * n64video_config_init() which memsets config (clearing gfx.vi_reg), and
     * romOpen later restores gfx.vi_reg = plugin_get_vi_registers(). If a VI
     * interrupt fires in that window the resumed CPU calls updateScreen() with
     * gfx.vi_reg still NULL, so vi_reg_ptr[...] dereferences NULL. Nothing is
     * ready to present yet -- skip this update rather than crash. */
    if (vi_reg_ptr == NULL)
        return;

    n64video_finish();

    al_cap_vi++;
    al_capture_vi();

#ifdef HAVE_RDP_DUMP
    rdp_dump_flush_dram(config.gfx.rdram, config.gfx.rdram_size);
    rdp_dump_flush_hidden_dram(rdram_hidden, sizeof(rdram_hidden));
    for (unsigned i = 0; i < VI_NUM_REG; i++)
        rdp_dump_set_vi_register(i, *vi_reg_ptr[i]);
    rdp_dump_end_frame();
#endif

    v_start = (*vi_reg_ptr[VI_V_START] >> 16) & 0x3ff;
    h_start = (*vi_reg_ptr[VI_H_START] >> 16) & 0x3ff;

    int32_t v_end = *vi_reg_ptr[VI_V_START] & 0x3ff;
    int32_t h_end = *vi_reg_ptr[VI_H_START] & 0x3ff;

    hres =  h_end - h_start;
    vres = (v_end - v_start) >> 1; // vertical is measured in half-lines

    x_add = *vi_reg_ptr[VI_X_SCALE] & 0xfff;
    x_start = (*vi_reg_ptr[VI_X_SCALE] >> 16) & 0xfff;

    y_add = *vi_reg_ptr[VI_Y_SCALE] & 0xfff;
    y_start = (*vi_reg_ptr[VI_Y_SCALE] >> 16) & 0xfff;

    v_sync = *vi_reg_ptr[VI_V_SYNC] & 0x3ff;
    v_current_line = *vi_reg_ptr[VI_V_CURRENT_LINE] & 1;

    vi_width_low = *vi_reg_ptr[VI_WIDTH] & 0xfff;
    frame_buffer = *vi_reg_ptr[VI_ORIGIN] & 0xffffff;

    // cancel if the frame buffer contains no valid address
    if (!frame_buffer) {
        vdac_sync(true);
        return;
    }

    // split up VI_CONTROL bits
    uint32_t vi_control = *vi_reg_ptr[VI_STATUS];
    ctrl.type = vi_control & 3;

    /* an upscaled render lives in the pixel domain. The normal mode
     * shows it from there at its own resolution; the debug modes read
     * RDRAM, so for them the drawn image is resolved first. */
    if (config.vi.mode != VI_MODE_NORMAL)
        n64video_resolve_for_display(frame_buffer);
    ctrl.gamma_dither_enable = (vi_control >> 2) & 1;
    ctrl.gamma_enable = (vi_control >> 3) & 1;
    ctrl.divot_enable = (vi_control >> 4) & config.vi.vi_blur;
    ctrl.vbus_clock_enable = (vi_control >> 5) & 1;
    ctrl.serrate = (vi_control >> 6) & 1;
    ctrl.test_mode = (vi_control >> 7) & 1;
    ctrl.aa_mode = (vi_control >> 8) & 3;
    ctrl.reserved = (vi_control >> 9) & 1;
    ctrl.kill_we = (vi_control >> 10) & 1;
    ctrl.pixel_advance = (vi_control >> 12) & 0xf;
    ctrl.dither_filter_enable = (vi_control >> 16) & config.vi.vi_dedither;

    // check for unexpected VI type bits set
    if (ctrl.type & ~3) {
        msg_error("Unknown framebuffer format %d", ctrl.type);
    }

    // warn about AA glitches in certain cases
    if (ctrl.aa_mode == VI_AA_REPLICATE && ctrl.type == VI_TYPE_RGBA5551 &&
        h_start < 0x80 && x_add <= 0x200 && !onetimewarnings.nolerp) {
        msg_warning("vi_update: Disabling VI interpolation in 16-bit color "
                    "modes causes glitches on hardware if h_start is less than "
                    "128 pixels and x_scale is less or equal to 0x200.");
        onetimewarnings.nolerp = true;
    }

    // check for the dangerous vbus_clock_enable flag. it was introduced to
    // configure Ultra 64 prototypes and enabling it on final hardware will
    // enable two output drivers on the same bus at the same time
    if (ctrl.vbus_clock_enable && !onetimewarnings.vbusclock) {
        msg_warning("vi_update: vbus_clock_enable bit set in VI_CONTROL_REG "
                    "register. Never run this code on your N64! It's rumored "
                    "that turning this bit on will result in permanent damage "
                    "to the hardware! Emulation will now continue.");
        onetimewarnings.vbusclock = true;
    }

    // adjust sizes and offsets
    ispal = v_sync > (V_SYNC_NTSC + 25);
    h_start -= (ispal ? 128 : 108);

    bool h_start_clamped = false;

    if (h_start < 0) {
        x_start += (x_add * (-h_start));
        hres += h_start;

        h_start = 0;
        h_start_clamped = true;
    }

    int32_t vstartoffset = ispal ? 44 : 34;
    v_start = (v_start - vstartoffset) / 2;

    if (v_start < 0) {
        y_start += (y_add * (uint32_t)(-v_start));
        v_start = 0;
    }

    bool hres_clamped = false;

    if ((hres + h_start) > PRESCALE_WIDTH) {
        hres = PRESCALE_WIDTH - h_start;
        hres_clamped = true;
    }

    if ((vres + v_start) > PRESCALE_HEIGHT) {
        vres = PRESCALE_HEIGHT - v_start;
        msg_warning("vres = %d v_start = %d v_video_start = %d", vres, v_start, (*vi_reg_ptr[VI_V_START] >> 16) & 0x3ff);
    }

    vactivelines = v_sync - vstartoffset;

    if (vactivelines > PRESCALE_HEIGHT) {
        msg_error("VI_V_SYNC_REG too big");
    }

    bool valid = true;

    if (vactivelines >= 0) {
        uint32_t lineshifter = !ctrl.serrate;
        vactivelines >>= lineshifter;

        minhpass = h_start_clamped ? 0 : 8;
        maxhpass = hres_clamped ? hres : (hres - 7);

        // advance the gamma-dither seed once per processed field;
        // single-threaded here, before the workers are dispatched
        vi_field_count++;

        // run filter update in parallel if enabled
        if (al_scale > 1 && config.vi.mode == VI_MODE_NORMAL) {
            valid = vi_process_upscaled();
        } else if (config.vi.mode == VI_MODE_NORMAL) {
            valid = vi_process_full();
        } else {
            valid = vi_process_fast();
        }
    }

    // render frame to screen or blank screen if the frame is invalid
    vdac_sync(!valid);
}

static void vi_close(void)
{
    free(prescale_up);
    prescale_up = NULL;
    prescale_up_pixels = 0;
    vdac_close();
}
