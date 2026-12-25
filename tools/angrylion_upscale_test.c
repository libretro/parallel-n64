/* angrylion_upscale_test -- what is drawn at 2x and 4x reaches RDRAM.
 *
 * Flat rectangles that lie on whole pixels are the same at any resolution,
 * so memory must end up as it does at 1x: with several images drawn in one
 * go, more of them than are kept track of, one drawn over another with
 * other dimensions, and a scissor that opens between two draws.
 *
 * A savestate has RDRAM only. After a load the finer picture is made of it,
 * and a rectangle drawn over a part must leave the rest as it was saved.
 *
 * Interlaced and unfiltered, one field is shown twice, but not one of before
 * a load.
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

#define RDRAM_SIZE (8u << 20)
#define IMAGES     0x100000u
#define APART      0x4000u
#define LIST       0x200000u

static uint32_t rdram[RDRAM_SIZE / 4u], want[RDRAM_SIZE / 4u];
static uint8_t  hidden_want[RDRAM_SIZE / 2u];
static uint8_t  dmem[4096];
static uint32_t dp_regs[8], vi_regs[16];
static uint32_t *dp_reg[8], *vi_reg[16];
static uint32_t mi_intr, words;
static struct rgba shown;                /* in the middle of the picture */
static void intr_cb(void) {}

static void emit(uint32_t w0, uint32_t w1)
{
    rdram[LIST / 4u + words++] = w0;
    rdram[LIST / 4u + words++] = w1;
}

static void image(uint32_t address, uint32_t width)
{
    emit(0x3f100000u | (width - 1u), address);
}

static void scissor(uint32_t width, uint32_t rows)
{
    emit(0x2d000000u, (width * 4u) << 12 | rows * 4u);
}

static void fill(uint32_t color, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
{
    emit(0x37000000u, color << 16 | color);
    emit(0x36000000u | (x1 * 4u) << 12 | y1 * 4u, (x0 * 4u) << 12 | y0 * 4u);
    emit(0x27000000u, 0);
}

static void begin(uint32_t scale, uint32_t workers)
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
    memset(rdram, 0, sizeof(rdram));
    n64video_init(&cfg);
    n64video_state_reset();
}

static void run(void)
{
    dp_regs[DP_STATUS] = 0;
    dp_regs[DP_START] = dp_regs[DP_CURRENT] = LIST;
    dp_regs[DP_END] = LIST + words * 4u;
    n64video_process_list();
    n64video_finish();
}

static void draw(int what)
{
    uint32_t i;
    words = 0;
    emit(0x2f300000u, 0);
    scissor(64, 48);
    switch (what)
    {
    case 0:                             /* two, and the first again */
        image(IMAGES, 64);
        fill(0x1235, 0, 0, 63, 47);
        image(IMAGES + APART, 64);
        fill(0x4321, 0, 0, 63, 47);
        image(IMAGES, 64);
        fill(0x5679, 8, 8, 20, 30);
        break;
    case 1:                             /* more than are kept track of */
        for (i = 0; i < 24u; i++)
        {
            image(IMAGES + i * APART, 64);
            fill(0x1111u * (i & 7u) + 2u * i + 1u, i, i, 40, 40);
        }
        break;
    case 2:                             /* one over another */
        image(IMAGES, 64);
        fill(0x1235, 0, 0, 63, 47);
        image(IMAGES, 32);
        fill(0x4321, 0, 0, 31, 47);
        image(IMAGES + 32u * 2u * 8u, 32);
        fill(0x5679, 4, 0, 20, 7);
        break;
    default:                            /* more rows of the same one */
        image(IMAGES, 64);
        scissor(64, 8);
        fill(0x1235, 0, 0, 63, 47);
        scissor(64, 48);
        fill(0x4321, 10, 4, 50, 40);
        break;
    }
}

/* The first drawing is saved, and loaded over the last or in a new session;
 * then a part of the image is drawn. */
static uint32_t load(uint32_t scale, uint32_t workers, int fresh)
{
    static uint32_t saved_rdram[RDRAM_SIZE / 4u];
    static uint8_t packed[RDP_HIDDEN_SIZE];
    static struct rdp_saved_state saved;
    static struct rdp_saved_images images;
    uint32_t i, apart = 0;
    uint8_t *hidden;
    size_t size;
    begin(scale, workers);
    draw(0);
    run();
    n64video_state_save(&saved);
    n64video_hidden_save(packed, &images);
    memcpy(saved_rdram, rdram, sizeof(rdram));
    if (fresh)
    {
        n64video_close();
        begin(scale, workers);
    }
    else
    {
        draw(3);
        run();
    }
    memcpy(rdram, saved_rdram, sizeof(rdram));
    n64video_state_load(&saved);
    n64video_hidden_load(packed, &images);
    words = 0;
    fill(0x2469, 30, 12, 50, 20);
    run();
    hidden = n64video_hidden_store(&size);
    if (scale == 1u && workers == 0 && !fresh)
    {
        memcpy(want, rdram, sizeof(want));
        memcpy(hidden_want, hidden, size);
    }
    for (i = 0; i < RDRAM_SIZE / 4u; i++)
        apart += rdram[i] != want[i];
    for (i = 0; i < size; i++)
        apart += hidden[i] != hidden_want[i];
    n64video_close();
    return apart;
}

/* a picture of one colour, and the red, green and blue of what is shown */
static uint32_t show(uint32_t color, uint32_t field)
{
    words = 0;
    image(IMAGES, 320);
    scissor(320, 240);
    emit(0x2f300000u, 0);
    fill(color, 0, 0, 319, 239);
    run();
    vi_regs[VI_V_CURRENT_LINE] = field;
    n64video_update_screen();
    return (shown.r ? 4u : 0u) | (shown.g ? 2u : 0u) | (shown.b ? 1u : 0u);
}

static int fields(uint32_t scale, uint32_t workers)
{
    struct rdp_saved_state saved;
    uint32_t i;
    int failures = 0;
    begin(scale, workers);
    vi_regs[VI_STATUS]  = 0x342u;        /* 16 bits, interlaced, no filter */
    vi_regs[VI_ORIGIN]  = IMAGES;
    vi_regs[VI_WIDTH]   = 320u;
    vi_regs[VI_V_SYNC]  = 525u;
    vi_regs[VI_H_START] = 108u << 16 | 748u;
    vi_regs[VI_V_START] = 34u << 16 | 514u;
    vi_regs[VI_X_SCALE] = 512u;
    vi_regs[VI_Y_SCALE] = 1024u;
    failures += show(0xf801u, 1) != 4u;  /* (the first is shown whichever it is) */
    failures += show(0xf801u, 0) != 4u;
    n64video_state_save(&saved);
    failures += show(0x07c1u, 1) != 4u;
    failures += show(0x07c1u, 0) != 2u;
    n64video_state_load(&saved);         /* a field or two back: as it goes on */
    failures += show(0x003fu, 1) != 2u;
    for (i = 0; i < 8u; i++)
        show(0x07c1u, i & 1u);
    n64video_state_load(&saved);
    failures += show(0x003fu, 1) != 1u;
    n64video_state_unused();
    n64video_close();
    return failures;
}

int main(void)
{
    uint32_t i, scale, workers, apart;
    uint8_t *hidden;
    size_t size;
    int what, failures = 0;

    for (i = 0; i < 8u; i++)
        dp_reg[i] = &dp_regs[i];
    for (i = 0; i < 16u; i++)
        vi_reg[i] = &vi_regs[i];

    for (what = 0; what < 4; what++)
        for (scale = 1; scale <= 4u; scale *= 2u)
            for (workers = 0; workers <= 3u; workers++)
            {
                begin(scale, workers);
                draw(what);
                run();
                hidden = n64video_hidden_store(&size);
                if (scale == 1u && workers == 0)
                {
                    memcpy(want, rdram, sizeof(want));
                    memcpy(hidden_want, hidden, size);
                }
                for (i = 0, apart = 0; i < RDRAM_SIZE / 4u; i++)
                    apart += rdram[i] != want[i];
                for (i = 0; i < size; i++)
                    apart += hidden[i] != hidden_want[i];
                if (apart || want[(IMAGES + 64u * 2u * 10u + 24u) / 4u] == 0)
                {
                    printf("FAIL: drawing %d at %ux, %u workers: %u differ\n",
                           what, (unsigned)scale, (unsigned)workers, (unsigned)apart);
                    failures++;
                }
                n64video_close();
            }
    for (scale = 1; scale <= 4u; scale *= 2u)
        for (workers = 0; workers <= 3u; workers++)
            for (what = 0; what < 2; what++)
            {
                apart = load(scale, workers, what);
                if (apart || want[(IMAGES + 64u * 2u * 10u + 24u) / 4u] == 0)
                {
                    printf("FAIL: loaded %s at %ux, %u workers: %u differ\n",
                           what ? "in a new session" : "over another drawing",
                           (unsigned)scale, (unsigned)workers, (unsigned)apart);
                    failures++;
                }
            }
    for (scale = 2; scale <= 4u; scale *= 2u)
        for (workers = 0; workers <= 3u; workers++)
            if ((what = fields(scale, workers)) != 0)
            {
                printf("FAIL: %d fields shown at %ux, %u workers, are others\n",
                       what, (unsigned)scale, (unsigned)workers);
                failures++;
            }
    if (failures)
        return 1;
    printf("angrylion_upscale_test: all checks passed\n");
    return 0;
}

void vdac_write(struct frame_buffer *fb) { shown = fb->pixels[fb->pitch * (fb->height / 2u) + fb->width / 2u]; }
void msg_error(const char *err, ...) { va_list ap; va_start(ap, err); vfprintf(stderr, err, ap); va_end(ap); fputc('\n', stderr); exit(1); }
void msg_warning(const char *err, ...) { (void)err; }
void msg_debug(const char *err, ...) { (void)err; }
void vdac_init(struct n64video_config *config) { (void)config; }
struct rgba *vdac_acquire(uint32_t width, uint32_t height, uint32_t *pitch, bool need_read) { (void)width; (void)height; (void)pitch; (void)need_read; return NULL; }
void vdac_sync(bool invalid) { (void)invalid; }
void vdac_close(void) {}
int aleck64_e90_overlay(void *a, int b, int c, int d) { (void)a; (void)b; (void)c; (void)d; return 0; }
