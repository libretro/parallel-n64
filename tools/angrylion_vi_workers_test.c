/* angrylion_vi_workers_test -- the VI's picture does not depend on how many
 * workers draw it.
 *
 * The filter fetches the lines around a row differently after a row that
 * ended on the framebuffer line it started on, as the console does. Each
 * worker takes every n-th row, so none can tell that from the row it drew
 * last. A random image goes through the filter at several vertical scales
 * with one worker and with more, and must come out the same.
 *
 * Built by `make check-angrylion` (top-level Makefile). Exit status 0 on pass.
 */
#include "n64video.h"
#include "vdac.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RDRAM_SIZE (8u << 20)
#define FB_ADDR    0x100000u
#define FB_WIDTH   320u
#define MAX_WIDTH  640u
#define MAX_HEIGHT 480u

static uint8_t *rdram;
static uint8_t dmem[4096];
static uint32_t dp_regs[8], vi_regs[16];
static uint32_t *dp_reg[8], *vi_reg[16];
static uint32_t mi_intr;
static uint32_t shown[MAX_WIDTH * MAX_HEIGHT];
static uint32_t shown_width, shown_height;
static void intr_cb(void) {}

static uint32_t random_word(uint32_t *seed)
{
    *seed ^= *seed << 13;
    *seed ^= *seed >> 17;
    *seed ^= *seed << 5;
    return *seed;
}

static void draw(uint32_t workers, uint32_t type, uint32_t y_scale)
{
    struct n64video_config cfg;
    uint8_t *hidden;
    size_t size = 0;
    uint32_t i, seed = 0x2545f491u;

    n64video_config_init(&cfg);
    cfg.gfx.rdram       = rdram;
    cfg.gfx.rdram_size  = RDRAM_SIZE;
    cfg.gfx.dmem        = dmem;
    cfg.gfx.vi_reg      = vi_reg;
    cfg.gfx.dp_reg      = dp_reg;
    cfg.gfx.mi_intr_reg = &mi_intr;
    cfg.gfx.mi_intr_cb  = intr_cb;
    cfg.num_workers     = workers;
    n64video_init(&cfg);

    hidden = n64video_hidden_store(&size);
    for (i = 0; i < RDRAM_SIZE / 4; i++)
        ((uint32_t*)rdram)[i] = random_word(&seed);
    for (i = 0; i < size; i++)
        hidden[i] = (uint8_t)(random_word(&seed) & 3);

    vi_regs[VI_STATUS]  = 0x10000u | type;  /* AA, dither filter */
    vi_regs[VI_ORIGIN]  = FB_ADDR;
    vi_regs[VI_WIDTH]   = FB_WIDTH;
    vi_regs[VI_V_SYNC]  = 0x20d;
    vi_regs[VI_H_SYNC]  = 0xc15;
    vi_regs[VI_H_START] = 0x006c02ec;
    vi_regs[VI_V_START] = 0x002501ff;
    vi_regs[VI_X_SCALE] = 0x200;
    vi_regs[VI_Y_SCALE] = y_scale;
    shown_width = shown_height = 0;
    n64video_update_screen();
    n64video_close();
}

int main(void)
{
    static const uint32_t scales[] = { 0x200, 0x2ab, 0x355, 0x3c0, 0x400, 0x01000300 };
    static uint32_t want[MAX_WIDTH * MAX_HEIGHT];
    uint32_t i, type, workers, x;
    int failures = 0;

    rdram = (uint8_t*)calloc(RDRAM_SIZE, 1);
    if (!rdram)
        return 1;
    for (i = 0; i < 8; i++)
        dp_reg[i] = &dp_regs[i];
    for (i = 0; i < 16; i++)
        vi_reg[i] = &vi_regs[i];

    for (type = 2; type <= 3; type++)
        for (i = 0; i < sizeof(scales) / sizeof(scales[0]); i++)
        {
            draw(1, type, scales[i]);
            if (!shown_width || !shown_height)
            {
                printf("FAIL: no picture\n");
                return 1;
            }
            memcpy(want, shown, sizeof(want));
            for (workers = 2; workers <= 5; workers++)
            {
                uint32_t apart = 0;
                draw(workers, type, scales[i]);
                for (x = 0; x < shown_width * shown_height; x++)
                    apart += want[x] != shown[x];
                if (apart)
                {
                    printf("FAIL: %u-bit, scale %x, %u workers: %u pixels differ\n",
                           (unsigned)(type == 2 ? 16 : 32), (unsigned)scales[i],
                           (unsigned)workers, (unsigned)apart);
                    failures++;
                }
            }
        }
    free(rdram);
    if (failures)
        return 1;
    printf("angrylion_vi_workers_test: all checks passed\n");
    return 0;
}

void vdac_write(struct frame_buffer *fb)
{
    uint32_t y;
    if (fb->width > MAX_WIDTH || fb->height > MAX_HEIGHT)
        return;
    shown_width  = fb->width;
    shown_height = fb->height;
    for (y = 0; y < fb->height; y++)
        memcpy(shown + (size_t)y * fb->width, fb->pixels + (size_t)y * fb->pitch,
               fb->width * sizeof(*shown));
}

void msg_error(const char *err, ...) { va_list ap; va_start(ap, err); vfprintf(stderr, err, ap); va_end(ap); fputc('\n', stderr); exit(1); }
void msg_warning(const char *err, ...) { (void)err; }
void msg_debug(const char *err, ...) { (void)err; }
void vdac_init(struct n64video_config *config) { (void)config; }
struct rgba *vdac_acquire(uint32_t width, uint32_t height, uint32_t *pitch, bool need_read) { (void)width; (void)height; (void)pitch; (void)need_read; return NULL; }
void vdac_sync(bool invalid) { (void)invalid; }
void vdac_close(void) {}
int aleck64_e90_overlay(void *a, int b, int c, int d) { (void)a; (void)b; (void)c; (void)d; return 0; }
