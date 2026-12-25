/* angrylion_workers_test -- the same picture with any number of workers.
 *
 * Textured triangles, and rectangles, set up at random - tiles, combiner,
 * blender, levels of detail - are drawn by one worker, then by none, two,
 * three and seven. The image, the depth and RDRAM's ninth bits must be the
 * same: a worker draws only its own lines, but the last pixels of a line
 * take their texel and level of detail from where the next one starts, and
 * the combined colour of a first cycle is that of the pixel before, wherever
 * that was.
 *
 * Built by `make check-angrylion` (top-level Makefile). Exit status 0 on pass.
 */
#include "n64video.h"
#include "n64video_state.h"
#include "vdac.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void n64video_noise_load(const uint32_t* in);

#define RDRAM_SIZE (8u << 20)
#define IMAGES     0x100000u
#define DEPTH      0x140000u
#define TEXELS     0x180000u
#define LIST       0x200000u
#define WIDTH      64u
#define HEIGHT     48u
#define ROUNDS     600u

static uint32_t rdram[RDRAM_SIZE / 4u];
static uint8_t  dmem[4096];
static uint32_t dp_regs[8], vi_regs[16];
static uint32_t *dp_reg[8], *vi_reg[16];
static uint32_t mi_intr;
#define IMAGE      IMAGES
static uint32_t words, seed = 0x2545f491u;
static void intr_cb(void) {}

static uint32_t any(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static void emit(uint32_t w0, uint32_t w1)
{
    rdram[LIST / 4u + words++] = w0;
    rdram[LIST / 4u + words++] = w1;
}

static void run(uint32_t to)
{
    dp_regs[DP_STATUS] = 0;
    dp_regs[DP_START] = dp_regs[DP_CURRENT] = LIST;
    dp_regs[DP_END] = LIST + to * 4u;
    n64video_process_list();
}

static void begin(uint32_t workers, uint32_t scale)
{
    struct n64video_config cfg;
    n64video_config_init(&cfg);
    cfg.gfx.rdram       = (uint8_t*)rdram;
    cfg.gfx.rdram_size  = RDRAM_SIZE;
    cfg.gfx.dmem        = dmem;
    cfg.gfx.vi_reg      = vi_reg;
    cfg.gfx.dp_reg      = dp_reg;
    cfg.gfx.mi_intr_reg = &mi_intr;
    cfg.gfx.mi_intr_cb  = intr_cb;
    cfg.parallel        = workers > 0;
    cfg.num_workers     = workers;
    cfg.upscale         = scale;
    n64video_init(&cfg);
    n64video_state_reset();
}

/* Everything there is to set, but so that something is drawn */
static void set_up(void)
{
    uint32_t i, size = 2u + (any() & 1u), cycle = any() & 1u;
    emit(0x3f000000u | size << 19 | (WIDTH - 1u), IMAGE);
    emit(0x3e000000u, DEPTH);
    emit(0x2d000000u | (any() & 0xf) << 12 | (any() & 0xf),
         (WIDTH * 4u - (any() & 0xf)) << 12 | (HEIGHT * 4u - (any() & 0xf)));
    emit(0x2a000000u | (any() & 0xffffff), any());
    emit(0x2b000000u, any());
    emit(0x2c000000u | (any() & 0x3fffff), any());
    emit(0x2e000000u, any());
    for (i = 0x37; i <= 0x3b; i++)
        emit(i << 24 | (any() & 0x1fff), any());
    for (i = 0; i < 8u; i++)
    {
        uint32_t texel = any() % 3u + 1u, line = 4u + (any() & 4u);
        emit(0x3d000000u | texel << 19 | 31u, TEXELS + (any() & 0x3f8u));
        emit(0x35000000u | texel << 19 | line << 9 | (any() & 0xffu),
             i << 24 | (any() & 0xffffffu));
        switch (any() % 3u)
        {
        case 0:
            emit(0x34000000u, i << 24 | 60u << 12 | 28u);
            break;
        case 1:
            emit(0x33000000u, i << 24 | (any() & 0xffu) << 12 | (any() & 0x7ffu));
            break;
        default:
            emit(0x3d100000u, TEXELS);
            emit(0x35100000u | 0x100u | (any() & 0xf0u), i << 24);
            emit(0x30000000u, i << 24 | 60u << 12);
            break;
        }
        emit(0x35000000u | (any() & 0x7u) << 21 | (any() & 0x3u) << 19
             | line << 9 | (any() & 0xffu), i << 24 | (any() & 0xffffffu));
        if (any() & 1u)
            emit(0x32000000u | (any() & 0x3f03fu),
                 i << 24 | (any() & 0xffu) << 12 | (any() & 0xffu));
    }
    emit(0x3d100000u | 63u, TEXELS);
    /* (nothing of the pixel before: each worker has another one) */
    emit(0x3c000000u | (1u + any() % 5u) << 20 | (1u + any() % 5u) << 15
         | (1u + any() % 5u) << 12 | (1u + any() % 5u) << 9
         | (1u + any() % 5u) << 5 | (1u + any() % 5u),
         (1u + any() % 5u) << 28 | (1u + any() % 5u) << 24
         | (1u + any() % 5u) << 21 | (1u + any() % 5u) << 18
         | (1u + any() % 5u) << 15 | (1u + any() % 5u) << 12
         | (1u + any() % 5u) << 9 | (1u + any() % 5u) << 6
         | (1u + any() % 5u) << 3 | (1u + any() % 5u));
    /* (and the memory's colour of the pixel itself: the image is read, and
     * the first of two cycles, which has the last pixel's, does without) */
    i = any() & 0x0fff0000u;
    if (cycle)
    {
        i = (i & 0x0f33ffffu) | (any() & 1u) << 23 | (any() & 1u) << 19;
        i = (i & 0x3fffffffu) | (any() & 1u) << 31;
    }
    emit(0x2f000000u | cycle << 20 | (any() & 0xfff0u),
         i | 0x40u | (any() & 0xff3cu));
}

/* any combiner and blender there is, in one cycle or two, as it comes */
static void any_modes(void)
{
    const uint32_t mask = any();
    uint32_t w0 = any() & 0xfffffu, w1 = any();
    if (mask & 1u)
        w1 &= ~3u;                  /* no alpha compare */
    if (mask & 2u)
        w1 &= ~0x30u;               /* no depth */
    if (mask & 4u)
        w0 &= ~0x10000u;            /* no levels of detail */
    emit(0x3c000000u | (any() & 0xffffffu), any());
    emit(0x2f000000u | (any() & 1u) << 20 | w0, w1);
}

static void draw(uint32_t kind)
{
    const uint32_t x = any() % 20u, y = any() % 20u;
    const uint32_t box0 = (x + 30u) << 14 | (y + 20u) << 2;
    const uint32_t box1 = x << 14 | y << 2;
    uint32_t i;
    switch (kind)
    {
    case 0:
        emit(0x36000000u | box0, box1);
        break;
    case 1:
        emit(0x24000000u | box0, (any() & 7u) << 24 | box1);
        emit(any() & 0x03ff03ffu, 0x04000400u);
        break;
    default:
        /* shade, texture and depth */
        emit(0x0f800000u | (any() & 7u) << 16 | (y + 20u) << 2,
             (y + 10u) << 18 | y << 2);
        emit((x + 20u) << 16, 0xffff8000u);
        emit(x << 16, 0);
        emit((x + 5u) << 16, 0x00010000u);
        for (i = 0; i < 18u; i++)
            emit(any() & 0x00ff00ffu, any() & 0x00ff00ffu);
        break;
    }
}

/* A triangle has pixels with no coverage at its edges. They are not drawn,
 * and the next pixel goes on from their combined colour all the same: with
 * black from the primitive colour, texel 0 or texel 1, which are drawn by
 * different loops, the picture is one. */
static uint32_t edges_carry(uint32_t black)
{
    uint32_t i, h = 2166136261u;
    words = 0;
    seed = 77u;
    for (i = 0; i < WIDTH * HEIGHT; i++)
        rdram[IMAGE / 4u + i] = 0;
    for (i = 0; i < 64u; i++)
        rdram[TEXELS / 4u + i] = 0x00010001u;
    emit(0x3f180000u | (WIDTH - 1u), IMAGE);
    emit(0x2d000000u, (WIDTH * 4u) << 12 | HEIGHT * 4u);
    emit(0x3d100000u, TEXELS);
    emit(0x35100000u | 4u << 9, 7u << 24);
    emit(0x33000000u, 7u << 24 | 63u << 12);
    for (i = 0; i < 8u; i++)
    {
        emit(0x35100000u | 4u << 9, i << 24 | 3u << 14 | 3u << 4);
        emit(0x32000000u, i << 24 | 28u << 12 | 28u);
    }
    emit(0x3a000000u, 0x000000ffu);
    emit(0x2f0000f0u, 0);
    /* shade * combined alpha + black, shade * primitive + combined */
    emit(0x3c000000u | 4u << 5 | 7u, 8u << 24 | 4u << 21 | 3u << 18 | black << 6 | 7u << 3);
    for (i = 0; i < 6u; i++)
        draw(2);
    run(words);
    n64video_finish();
    for (i = 0; i < WIDTH * HEIGHT; i++)
        h = (h ^ rdram[IMAGE / 4u + i]) * 16777619u;
    return h;
}

/* the image, the depth, and the ninth bits of both */
static uint32_t sum(const uint8_t *hidden)
{
    uint32_t i, h = 2166136261u;
    for (i = 0; i < WIDTH * HEIGHT; i++)
        h = ((h ^ rdram[IMAGE / 4u + i]) * 16777619u ^ rdram[DEPTH / 4u + i]) * 16777619u;
    for (i = 0; i < WIDTH * HEIGHT * 2u; i++)
        h = ((h ^ hidden[IMAGE / 2u + i]) * 16777619u ^ hidden[DEPTH / 2u + i]) * 16777619u;
    return h;
}

int main(void)
{
    static const uint32_t counts[] = { 1, 0, 2, 3, 7 };
    static uint32_t want[ROUNDS];
    uint32_t scale, way, round, i, before, drew = 0, noise[2];
    uint8_t *hidden;
    size_t size = 0;
    int failures = 0;

    for (i = 0; i < 8u; i++)
        dp_reg[i] = &dp_regs[i];
    for (i = 0; i < 16u; i++)
        vi_reg[i] = &vi_regs[i];
    for (i = 0; i < 0x1000u; i++)
        rdram[TEXELS / 4u + i] = any();

    for (scale = 1; scale <= 2u; scale++)
        for (way = 0; way < 5u; way++)
        {
            uint32_t apart = 0, first = 0;
            begin(counts[way], scale);
            hidden = n64video_hidden_store(&size);
            for (round = 0; round < ROUNDS; round++)
            {
                seed = 0x9e3779b9u * (round + 1u);
                for (i = 0; i < WIDTH * HEIGHT; i++)
                {
                    rdram[IMAGE / 4u + i] = any();
                    rdram[DEPTH / 4u + i] = any();
                }
                memset(hidden + IMAGE / 2u, 3, WIDTH * HEIGHT * 2u);
                memset(hidden + DEPTH / 2u, 3, WIDTH * HEIGHT * 2u);
                before = sum(hidden);
                noise[0] = round;
                noise[1] = 0;
                n64video_noise_load(noise);
                words = 0;
                set_up();
                if (round & 1u)
                    any_modes();
                draw(round & 6u ? 2u : any() & 1u);
                if (round & 1u)
                {
                    draw(any() % 3u);
                    any_modes();
                    draw(any() % 3u);
                }
                else if (scale == 1 && (round & 0x1eu) == 0)
                {
                    /* one row again and again: each does not see the last,
                     * whichever combiner it is drawn with */
                    emit(0x3f100000u | (WIDTH - 1u), IMAGE);
                    emit(0x2f0000f0u, 0x00504040u);
                    for (i = 0; i < 6u; i++)
                    {
                        emit(0x3c000000u | (any() & 0xffffffu), any());
                        emit(0x36000000u | 20u << 14 | 8u << 2, 16u << 14 | 7u << 2);
                    }
                }
                run(words);
                n64video_finish();
                i = sum(hidden);
                if (way == 0)
                {
                    want[round] = i;
                    drew += i != before;
                }
                else if (i != want[round] && apart++ == 0)
                    first = round;
            }
            n64video_state_unused();
            n64video_close();
            if (apart != 0)
            {
                printf("FAIL: at %ux, with %u workers, %u of %u pictures are not"
                       " what one draws, the first of round %u\n", (unsigned)scale,
                       (unsigned)counts[way], (unsigned)apart, ROUNDS, (unsigned)first);
                failures++;
            }
        }
    for (scale = 1; scale <= 2u; scale++)
        for (way = 0; way < 5u; way++)
        {
            uint32_t sums[3];
            for (i = 0; i < 3u; i++)
            {
                begin(counts[way], scale);
                sums[i] = edges_carry(i ? i : 3u);
                n64video_state_unused();
                n64video_close();
            }
            if (sums[0] != sums[2] || sums[1] != sums[2])
            {
                printf("FAIL: at %ux, with %u workers, what comes after a pixel with"
                       " no coverage is another colour\n", (unsigned)scale,
                       (unsigned)counts[way]);
                failures++;
            }
        }
    if (drew < ROUNDS)
    {
        printf("FAIL: only %u rounds drew\n", (unsigned)drew);
        failures++;
    }
    if (failures)
        return 1;
    printf("angrylion_workers_test: all checks passed\n");
    return 0;
}

void vdac_write(struct frame_buffer *fb) { (void)fb; }
void msg_error(const char *err, ...) { va_list ap; va_start(ap, err); vfprintf(stderr, err, ap); va_end(ap); fputc('\n', stderr); exit(1); }
void msg_warning(const char *err, ...) { (void)err; }
void msg_debug(const char *err, ...) { (void)err; }
void vdac_init(struct n64video_config *config) { (void)config; }
struct rgba *vdac_acquire(uint32_t width, uint32_t height, uint32_t *pitch, bool need_read) { (void)width; (void)height; (void)pitch; (void)need_read; return NULL; }
void vdac_sync(bool invalid) { (void)invalid; }
void vdac_close(void) {}
int aleck64_e90_overlay(void *a, int b, int c, int d) { (void)a; (void)b; (void)c; (void)d; return 0; }
