//
// rdram.c: RDRAM memory interface
//

#define RDRAM_MASK 0x00ffffff

// macros used to interface with AL's code
#define RREADADDR8(rdst, in) {(rdst) = rdram_read_idx8((in));}
#define RREADIDX16(rdst, in) {(rdst) = rdram_read_idx16((in));}
#define RREADIDX32(rdst, in) {(rdst) = rdram_read_idx32((in));}

#define FBREADADDR8(rdst, in) {(rdst) = px_read_idx8((in));}
#define FBREADIDX16(rdst, in) {(rdst) = px_read_idx16((in));}
#define FBREADIDX32(rdst, in) {(rdst) = px_read_idx32((in));}

#define RWRITEADDR8(in, val) rdram_write_idx8((in), (val))
#define RWRITEIDX16(in, val) rdram_write_idx16((in), (val))
#define RWRITEIDX32(in, val) rdram_write_idx32((in), (val))

#define PAIRREAD16(rdst, hdst, in) rdram_read_pair16(&rdst, &hdst, (in))

#define PAIRWRITE16(in, rval, hval) rdram_write_pair16((in), (rval), (hval))

#define PAIRWRITE32(in, rval, hval0, hval1) rdram_write_pair32((in), (rval), (hval0), (hval1))

#define PAIRWRITE8(in, rval, hval) rdram_write_pair8((in), (rval), (hval))

// pointer indexing limits for aliasing RDRAM reads and writes
static uint32_t idxlim8;
static uint32_t idxlim16;
static uint32_t idxlim32;

static uint32_t* rdram32;
static uint16_t* rdram16;
static uint8_t* rdram8;
static uint8_t rdram_hidden[RDRAM_MAX_SIZE / 2];

/* The pixel domain: what the colour and depth buffers are read from and
 * written to. It is RDRAM itself at 1x, and a buffer of its own holding
 * a factor-by-factor block of subpixels per RDRAM pixel when the
 * renderer is upscaling - the same arrangement parallel-RDP uses, an
 * RDRAM-shaped domain rather than a framebuffer-shaped one, so an
 * address in it is the RDRAM address with the subpixel index folded in.
 * Texture loads and everything else keep reading RDRAM through the
 * plain index accessors below. At 1x these pointers are the RDRAM
 * pointers and the limits are the RDRAM limits, so nothing about the
 * pixel path changes and nothing extra is allocated. */
static uint32_t* px32;
static uint16_t* px16;
static uint8_t* px8;
static uint8_t* px_hidden;
static uint32_t pxlim8, pxlim16, pxlim32;
static uint32_t px_mask8, px_mask16, px_mask32;   /* also read by the VI */

static uint16_t* px_alloc16;
static uint8_t* px_alloc_hidden;
static uint32_t px_scale = 1;

static void rdram_close(void)
{
    if (px_alloc16)
        free(px_alloc16);
    if (px_alloc_hidden)
        free(px_alloc_hidden);
    px_alloc16 = NULL;
    px_alloc_hidden = NULL;
    px_scale = 1;
}

static void rdram_init(void)
{
    uint32_t scale = config.upscale ? config.upscale : 1;

    idxlim8 = config.gfx.rdram_size - 1;
    idxlim16 = (idxlim8 >> 1) & 0xffffffu;
    idxlim32 = (idxlim8 >> 2) & 0xffffffu;

    rdram32 = (uint32_t*)config.gfx.rdram;
    rdram16 = (uint16_t*)config.gfx.rdram;
    rdram8 = config.gfx.rdram;

    memset(rdram_hidden, 3, sizeof(rdram_hidden));

    rdram_close();
    px_scale = scale;

    if (scale > 1)
    {
        size_t samples = (size_t)scale * scale;
        size_t bytes   = (size_t)config.gfx.rdram_size * samples;

        px_alloc16      = (uint16_t*)calloc(bytes, 1);
        px_alloc_hidden = (uint8_t*)malloc(bytes >> 1);

        if (px_alloc16 && px_alloc_hidden)
        {
            memset(px_alloc_hidden, 3, bytes >> 1);
            px32      = (uint32_t*)px_alloc16;
            px16      = px_alloc16;
            px8       = (uint8_t*)px_alloc16;
            px_hidden = px_alloc_hidden;
            pxlim8    = (uint32_t)(bytes - 1);
            pxlim16   = (uint32_t)((bytes >> 1) - 1);
            pxlim32   = (uint32_t)((bytes >> 2) - 1);
            /* RDRAM_MASK covers the console's address space; the pixel
             * domain is that many samples times the factor squared */
            px_mask8  = (RDRAM_MASK + 1) * (uint32_t)samples - 1;
            px_mask16 = px_mask8 >> 1;
            px_mask32 = px_mask8 >> 2;
            return;
        }
        /* out of memory: render at 1x rather than not at all */
        rdram_close();
    }

    px32      = rdram32;
    px16      = rdram16;
    px8       = rdram8;
    px_hidden = rdram_hidden;
    pxlim8    = idxlim8;
    pxlim16   = idxlim16;
    pxlim32   = idxlim32;
    px_mask8  = RDRAM_MASK;
    px_mask16 = RDRAM_MASK >> 1;
    px_mask32 = RDRAM_MASK >> 2;
}

void *n64video_pixel_domain(void)
{
    return px16;
}

/* Resolve: bring a rectangle of console pixels back from the pixel
 * domain into RDRAM, each as the average of its factor-by-factor block
 * of samples - a supersampled pixel - with the hidden bits of the first
 * sample. This is how the video interface, which reads RDRAM, and a
 * game that reads its own framebuffer see an upscaled render. The rows
 * are split across the worker pool. */
static struct
{
    uint32_t addr;      /* console byte address of the image */
    uint32_t width;     /* console pixels per row */
    uint32_t rows;
    uint32_t size;      /* pixel size code: 2 = 16-bit, 3 = 32-bit */
} px_resolve_job;

/* One console pixel out of its block of samples, and its hidden bits */
static STRICTINLINE uint16_t px_average16(uint32_t block, uint32_t stride, uint8_t* hidden)
{
    const uint32_t f = px_scale, shift = f == 4 ? 4 : 2, half = f * f >> 1;
    uint32_t r = 0, g = 0, b = 0, cvg = 0, sx, sy;
    for (sy = 0; sy < f; sy++)
        for (sx = 0; sx < f; sx++)
        {
            uint32_t di = (block + stride * sy + sx) & px_mask16;
            uint16_t v = px16[di ^ WORD_ADDR_XOR];
            r += (v >> 11) & 31; g += (v >> 6) & 31; b += (v >> 1) & 31;
            /* three-bit coverage: the word's low bit above the
             * two hidden bits */
            cvg += ((v & 1) << 2) | (px_hidden[di] & 3);
        }
    r = (r + half) >> shift; g = (g + half) >> shift; b = (b + half) >> shift;
    /* the block's coverage is what the video interface's edge
     * filter keys on: the average, so a pixel whose colour is
     * already the supersampled blend of an edge is not blurred
     * a second time as a partly covered one */
    cvg = (cvg + half) >> shift;
    *hidden = (uint8_t)(cvg & 3);
    return (uint16_t)((r << 11) | (g << 6) | (b << 1) | ((cvg >> 2) & 1));
}

static STRICTINLINE uint32_t px_average32(uint32_t block, uint32_t stride)
{
    const uint32_t f = px_scale, shift = f == 4 ? 4 : 2, half = f * f >> 1;
    uint32_t r = 0, g = 0, b = 0, a = 0, sx, sy;
    for (sy = 0; sy < f; sy++)
        for (sx = 0; sx < f; sx++)
        {
            uint32_t v = px32[(block + stride * sy + sx) & px_mask32];
            r += v >> 24; g += (v >> 16) & 0xff; b += (v >> 8) & 0xff; a += v & 0xff;
        }
    r = (r + half) >> shift; g = (g + half) >> shift;
    b = (b + half) >> shift; a = (a + half) >> shift;
    return (r << 24) | (g << 16) | (b << 8) | a;
}

static void px_resolve_rows(uint32_t wid)
{
    const uint32_t f = px_scale, samples = f * f;
    const uint32_t width = px_resolve_job.width;
    const uint32_t stride = width * f;     /* domain pixels per domain row */
    const uint32_t nw = parallel_num_workers();
    uint32_t x, y;

    if (px_resolve_job.size == 2)
    {
        const uint32_t base16 = (px_resolve_job.addr * samples) >> 1;
        for (y = wid; y < px_resolve_job.rows; y += nw)
        {
            uint32_t idx16 = (px_resolve_job.addr >> 1) + y * width;
            const uint32_t row0 = base16 + stride * (y * f);
            for (x = 0; x < width; x++, idx16++)
            {
                const uint32_t i = idx16 & (RDRAM_MASK >> 1);
                uint8_t hidden;
                const uint16_t v = px_average16(row0 + x * f, stride, &hidden);
                if (i <= idxlim16)
                {
                    rdram16[i ^ WORD_ADDR_XOR] = v;
                    rdram_hidden[i] = hidden;
                }
            }
        }
    }
    else if (px_resolve_job.size == 3)
    {
        const uint32_t base32 = (px_resolve_job.addr * samples) >> 2;
        for (y = wid; y < px_resolve_job.rows; y += nw)
        {
            uint32_t idx32 = (px_resolve_job.addr >> 2) + y * width;
            const uint32_t row0 = base32 + stride * (y * f);
            for (x = 0; x < width; x++, idx32++)
            {
                const uint32_t i = idx32 & (RDRAM_MASK >> 2);
                const uint32_t first = row0 + x * f;
                const uint32_t v = px_average32(first, stride);
                if (i <= idxlim32)
                {
                    rdram32[i] = v;
                    rdram_hidden[i << 1]       = px_hidden[(first << 1) & (px_mask16)];
                    rdram_hidden[(i << 1) + 1] = px_hidden[((first << 1) + 1) & (px_mask16)];
                }
            }
        }
    }
}

/* The other way, after RDRAM was replaced by a savestate's: a pixel that
 * is not what its samples come to gets samples that are all like it. The
 * others keep theirs, and with them the higher resolution. */
static void px_refresh_rows(uint32_t wid)
{
    const uint32_t f = px_scale, samples = f * f;
    const uint32_t width = px_resolve_job.width;
    const uint32_t stride = width * f;
    const uint32_t nw = parallel_num_workers();
    uint32_t x, y, sx, sy;

    if (px_resolve_job.size == 2)
    {
        const uint32_t base16 = (px_resolve_job.addr * samples) >> 1;
        for (y = wid; y < px_resolve_job.rows; y += nw)
        {
            uint32_t idx16 = (px_resolve_job.addr >> 1) + y * width;
            const uint32_t row0 = base16 + stride * (y * f);
            for (x = 0; x < width; x++, idx16++)
            {
                const uint32_t i = idx16 & (RDRAM_MASK >> 1);
                const uint32_t first = row0 + x * f;
                uint8_t hidden;
                if (i > idxlim16 || (px_average16(first, stride, &hidden) == rdram16[i ^ WORD_ADDR_XOR]
                                     && hidden == rdram_hidden[i]))
                    continue;
                for (sy = 0; sy < f; sy++)
                    for (sx = 0; sx < f; sx++)
                    {
                        const uint32_t di = (first + stride * sy + sx) & px_mask16;
                        px16[di ^ WORD_ADDR_XOR] = rdram16[i ^ WORD_ADDR_XOR];
                        px_hidden[di] = rdram_hidden[i];
                    }
            }
        }
    }
    else
    {
        const uint32_t base32 = (px_resolve_job.addr * samples) >> 2;
        for (y = wid; y < px_resolve_job.rows; y += nw)
        {
            uint32_t idx32 = (px_resolve_job.addr >> 2) + y * width;
            const uint32_t row0 = base32 + stride * (y * f);
            for (x = 0; x < width; x++, idx32++)
            {
                const uint32_t i = idx32 & (RDRAM_MASK >> 2);
                const uint32_t first = row0 + x * f;
                if (i > idxlim32 || (px_average32(first, stride) == rdram32[i]
                                     && px_hidden[(first << 1) & px_mask16] == rdram_hidden[i << 1]
                                     && px_hidden[((first << 1) + 1) & px_mask16] == rdram_hidden[(i << 1) + 1]))
                    continue;
                for (sy = 0; sy < f; sy++)
                    for (sx = 0; sx < f; sx++)
                    {
                        const uint32_t di = (first + stride * sy + sx) & px_mask32;
                        px32[di] = rdram32[i];
                        px_hidden[di << 1]       = rdram_hidden[i << 1];
                        px_hidden[(di << 1) + 1] = rdram_hidden[(i << 1) + 1];
                    }
            }
        }
    }
}

static void px_run_rows(uint32_t addr, uint32_t width, uint32_t rows, uint32_t size,
                        void (*run)(uint32_t))
{
    if (px_scale == 1 || !width || !rows || (size != 2 && size != 3))
        return;
    px_resolve_job.addr  = addr & 0xffffff;
    px_resolve_job.width = width;
    px_resolve_job.rows  = rows;
    px_resolve_job.size  = size;
    parallel_run(run);
}

void n64video_resolve(uint32_t addr, uint32_t width, uint32_t rows, uint32_t size)
{
    px_run_rows(addr, width, rows, size, px_resolve_rows);
}

static void n64video_refresh(uint32_t addr, uint32_t width, uint32_t rows, uint32_t size)
{
    px_run_rows(addr, width, rows, size, px_refresh_rows);
}

static STRICTINLINE bool px_valid_idx8(uint32_t in)
{
    return in <= pxlim8;
}

static STRICTINLINE bool px_valid_idx16(uint32_t in)
{
    return in <= pxlim16;
}

static STRICTINLINE bool px_valid_idx32(uint32_t in)
{
    return in <= pxlim32;
}

static STRICTINLINE bool rdram_valid_idx8(uint32_t in)
{
    return in <= idxlim8;
}

static STRICTINLINE bool rdram_valid_idx16(uint32_t in)
{
    return in <= idxlim16;
}

static STRICTINLINE bool rdram_valid_idx32(uint32_t in)
{
    return in <= idxlim32;
}

static STRICTINLINE uint8_t rdram_read_idx8(uint32_t in)
{
    in &= RDRAM_MASK;
    return rdram_valid_idx8(in) ? rdram8[in ^ BYTE_ADDR_XOR] : 0;
}

static STRICTINLINE uint8_t rdram_read_idx8_fast(uint32_t in)
{
    return rdram8[in ^ BYTE_ADDR_XOR];
}

static STRICTINLINE uint16_t rdram_read_idx16(uint32_t in)
{
    in &= RDRAM_MASK >> 1;
    return rdram_valid_idx16(in) ? rdram16[in ^ WORD_ADDR_XOR] : 0;
}

static STRICTINLINE uint16_t rdram_read_idx16_fast(uint32_t in)
{
    return rdram16[in ^ WORD_ADDR_XOR];
}

static STRICTINLINE uint32_t rdram_read_idx32(uint32_t in)
{
    in &= RDRAM_MASK >> 2;
    return rdram_valid_idx32(in) ? rdram32[in] : 0;
}

static STRICTINLINE uint32_t rdram_read_idx32_fast(uint32_t in)
{
    return rdram32[in];
}

static STRICTINLINE void rdram_write_idx8(uint32_t in, uint8_t val)
{
    in &= RDRAM_MASK;
    if (rdram_valid_idx8(in)) {
        rdram8[in ^ BYTE_ADDR_XOR] = val;
    }
}

static STRICTINLINE void rdram_write_idx16(uint32_t in, uint16_t val)
{
    in &= RDRAM_MASK >> 1;
    if (rdram_valid_idx16(in)) {
        rdram16[in ^ WORD_ADDR_XOR] = val;
    }
}

static STRICTINLINE void rdram_write_idx32(uint32_t in, uint32_t val)
{
    in &= RDRAM_MASK >> 2;
    if (rdram_valid_idx32(in)) {
        rdram32[in] = val;
    }
}

static STRICTINLINE void rdram_read_pair16(uint16_t* rdst, uint8_t* hdst, uint32_t in)
{
    in &= px_mask16;
    if (px_valid_idx16(in)) {
        *rdst = px16[in ^ WORD_ADDR_XOR];
        *hdst = px_hidden[in];
    } else {
        *rdst = *hdst = 0;
    }
}

/* Framebuffer reads. The colour image lives in the pixel domain - the
 * framebuffer writes above go there - so the memory colour has to be
 * read back from it as well. At 1x the domain is RDRAM itself and these
 * are the plain RDRAM reads; at a resolution scale the framebuffer
 * address is a domain address, and reading RDRAM with it returns some
 * unrelated part of memory, or zero past its end. */
static STRICTINLINE uint8_t px_read_idx8(uint32_t in)
{
    in &= px_mask8;
    return px_valid_idx8(in) ? px8[in ^ BYTE_ADDR_XOR] : 0;
}

static STRICTINLINE uint16_t px_read_idx16(uint32_t in)
{
    in &= px_mask16;
    return px_valid_idx16(in) ? px16[in ^ WORD_ADDR_XOR] : 0;
}

static STRICTINLINE uint32_t px_read_idx32(uint32_t in)
{
    in &= px_mask32;
    return px_valid_idx32(in) ? px32[in] : 0;
}

static STRICTINLINE void rdram_write_pair8(uint32_t in, uint8_t rval, uint8_t hval)
{
    in &= px_mask8;
    if (px_valid_idx8(in)) {
        px8[in ^ BYTE_ADDR_XOR] = rval;
        if (in & 1) {
            px_hidden[in >> 1] = hval;
        }
    }
}

static STRICTINLINE void rdram_write_pair16(uint32_t in, uint16_t rval, uint8_t hval)
{
    in &= px_mask16;
    if (px_valid_idx16(in)) {
        px16[in ^ WORD_ADDR_XOR] = rval;
        px_hidden[in] = hval;
    }
}

static STRICTINLINE void rdram_write_pair32(uint32_t in, uint32_t rval, uint8_t hval0, uint8_t hval1)
{
    in &= px_mask32;
    if (px_valid_idx32(in)) {
        px32[in] = rval;
        px_hidden[in << 1] = hval0;
        px_hidden[(in << 1) + 1] = hval1;
    }
}
