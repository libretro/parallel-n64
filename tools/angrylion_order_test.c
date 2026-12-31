/* angrylion_order_test -- however many workers draw, what is drawn is what
 * one draws.
 *
 * The workers go through a batch of commands at a pace of their own, each
 * with every so many-th row. Rows of one image are never two workers', but
 * those of two images over the same memory are, and so is what a texture
 * load reads of an image: such work is not to share a batch. Random lists
 * here draw into images that lie over each other - another width, another
 * size, another start, depth over colour - and load textures from them, with
 * one worker and with several. RDRAM and its hidden bits are to be the same.
 *
 * Built by `make check-angrylion` (top-level Makefile). Exit status 0 on pass.
 */
#include "n64video.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RDRAM_SIZE (8u << 20)
#define CMD_ADDR   0x200000u
#define IMG_ADDR   0x100000u
#define IMG_SPAN   0x6000u
#define LISTS      1500
#define STEPS      60

static uint8_t *rdram, *single;
static uint8_t *single_hidden;
static uint8_t dmem[4096];
static uint32_t regs[8];
static uint32_t *dp_reg[8];
static uint32_t *vi_reg[16];
static uint32_t vi_regs[16];
static uint32_t mi_intr;
static void intr_cb(void) {}
static uint32_t ncmd;
static uint32_t seed;

static uint32_t rnd(uint32_t below)
{
    seed = seed * 0x343fdu + 0x269ec3u;
    return ((seed >> 16) & 0x7fff) % below;
}

static void emit(uint32_t w0, uint32_t w1)
{
    uint32_t *cmd = (uint32_t*)(rdram + CMD_ADDR);
    cmd[ncmd++] = w0;
    cmd[ncmd++] = w1;
}

static uint32_t image_at(void)
{
    /* (often the same one again) */
    return IMG_ADDR + (rnd(3) ? rnd(3) * 0x1000u : rnd(IMG_SPAN / 64) * 64u);
}

static void build(void)
{
    static const uint32_t widths[4] = { 32, 40, 64, 80 };
    uint32_t step, fill = 1, width = 64;
    ncmd = 0;
    emit(0x3f000000u | (2u << 19) | (width - 1u), IMG_ADDR);
    emit(0x3e000000u, IMG_ADDR + 0x2000u);
    emit(0x2d000000u, (width << 2 << 12) | (48u << 2));
    emit(0x2f300000u, 0);
    emit(0x3cfcfffcu, 0xfffcf279u);                  /* combine: the texel */
    emit(0x2e000000u, 0x12340000u);                  /* primitive depth */
    for (step = 0; step < STEPS; step++)
    {
        uint32_t x = rnd(24), y = rnd(24), w = 8 + rnd(40), h = 8 + rnd(23);
        switch (rnd(8))
        {
        case 0:
            width = widths[rnd(4)];
            emit(0x27000000u, 0);
            emit(0x3f000000u | ((1u + rnd(3)) << 19) | (width - 1u), image_at());
            emit(0x2d000000u, (width << 2 << 12) | ((16u + rnd(33)) << 2));
            break;
        case 1:
            emit(0x27000000u, 0);
            emit(0x3e000000u, image_at());
            break;
        case 2:
            emit(0x27000000u, 0);
            fill = rnd(3) == 0;
            if (fill)
                emit(0x2f300000u, 0);
            else    /* 1 cycle, with the depth of the primitive or none */
                emit(0x2f000000u, rnd(2) ? 0x00000074u : 0x00000040u);
            break;
        case 3:
            /* 16 bits a texel, 16 to a line */
            emit(0x26000000u, 0);
            emit(0x3d000000u | (2u << 19) | (64u - 1u), image_at());
            emit(0x35000000u | (2u << 19) | (4u << 9), 0);
            emit(0x34000000u, (15u << 2 << 12) | (15u << 2));
            break;
        default:
            if (fill)
            {
                emit(0x27000000u, 0);
                emit(0x37000000u, ((uint32_t)rnd(0x7fff) << 17) ^ rnd(0x7fff) * 3u);
                emit(0x36000000u | ((x + w) << 2 << 12) | ((y + h) << 2), (x << 2 << 12) | (y << 2));
            }
            else
            {
                emit(0x24000000u | ((x + w) << 2 << 12) | ((y + h) << 2), (x << 2 << 12) | (y << 2));
                emit(rnd(512) << 16 | rnd(512), (0x200u << 16) | 0x200u);
            }
            break;
        }
    }
    emit(0x29000000u, 0);
}

static void draw(struct n64video_config *cfg, uint32_t list, uint32_t workers)
{
    uint8_t *hidden;
    size_t hidden_size;
    uint32_t i;
    (void)cfg;
    (void)workers;
    hidden = n64video_hidden_store(&hidden_size);
    memset(hidden, 3, hidden_size);
    for (i = 0; i < IMG_SPAN + 0x8000u; i++)
        rdram[IMG_ADDR + i] = (uint8_t)(i * 7u + (i >> 8) + list);
    regs[DP_STATUS] = 0;
    regs[DP_START] = regs[DP_CURRENT] = CMD_ADDR;
    regs[DP_END] = CMD_ADDR + ncmd * 4u;
    n64video_process_list();
}

int main(void)
{
    static const uint32_t counts[3] = { 1, 2, 5 };
    struct n64video_config cfg;
    uint32_t i, n, list, bad = 0;
    size_t hidden_size;
    const uint32_t span = IMG_SPAN + 0x8000u;

    rdram = (uint8_t*)calloc(RDRAM_SIZE, 1);
    single = (uint8_t*)malloc((size_t)span * LISTS);
    n64video_hidden_store(&hidden_size);
    single_hidden = (uint8_t*)malloc((size_t)(span / 2) * LISTS);
    for (i = 0; i < 8; i++) dp_reg[i] = &regs[i];
    for (i = 0; i < 16; i++) vi_reg[i] = &vi_regs[i];
    for (n = 0; n < 3; n++)
    {
        n64video_config_init(&cfg);
        cfg.gfx.rdram = rdram; cfg.gfx.rdram_size = RDRAM_SIZE; cfg.gfx.dmem = dmem;
        cfg.gfx.vi_reg = vi_reg; cfg.gfx.dp_reg = dp_reg;
        cfg.gfx.mi_intr_reg = &mi_intr; cfg.gfx.mi_intr_cb = intr_cb;
        cfg.parallel = n != 0;
        cfg.num_workers = counts[n];
        n64video_init(&cfg);
        n64video_state_reset();
        for (list = 0; list < LISTS; list++)
        {
            const uint8_t *hidden = n64video_hidden_store(&hidden_size) + IMG_ADDR / 2;
            seed = 0x1234567u + list * 7919u;
            build();
            draw(&cfg, list, counts[n]);
            if (n == 0)
            {
                memcpy(single + (size_t)list * span, rdram + IMG_ADDR, span);
                memcpy(single_hidden + (size_t)list * (span / 2), hidden, span / 2);
            }
            else if (memcmp(single + (size_t)list * span, rdram + IMG_ADDR, span)
                  || memcmp(single_hidden + (size_t)list * (span / 2), hidden, span / 2))
            {
                if (bad++ < 5)
                    printf("FAIL: list %u is another picture with %u workers\n", (unsigned)list, (unsigned)counts[n]);
            }
        }
        printf("%u worker(s): %u batches so far\n", (unsigned)counts[n], (unsigned)n64video_flush_count());
        n64video_close();
    }
    free(single_hidden);
    free(single);
    free(rdram);
    if (bad)
    {
        printf("angrylion_order_test: %u of %u failed\n", (unsigned)bad, 2u * LISTS);
        return 1;
    }
    printf("angrylion_order_test: all checks passed\n");
    return 0;
}

void msg_error(const char *err, ...) { va_list ap; va_start(ap, err); vfprintf(stderr, err, ap); va_end(ap); fputc('\n', stderr); exit(1); }
void msg_warning(const char *err, ...) { (void)err; }
void msg_debug(const char *err, ...) { (void)err; }
void vdac_init(struct n64video_config *c) { (void)c; }
void vdac_write(void *fb, int w, int h, int p, int o) { (void)fb; (void)w; (void)h; (void)p; (void)o; }
void *vdac_acquire(unsigned width, unsigned height, unsigned *pitch, int need_read) { (void)width; (void)height; (void)pitch; (void)need_read; return 0; }
void vdac_sync(int i) { (void)i; }
void vdac_close(void) {}
int aleck64_e90_overlay(void *a, int b, int c, int d) { (void)a; (void)b; (void)c; (void)d; return 0; }
