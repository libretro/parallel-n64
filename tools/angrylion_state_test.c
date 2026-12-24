/* angrylion_state_test -- the RDP in a savestate.
 *
 * The RDP is set up at random - every register, all the tiles, textures and
 * palettes - and saved. Then it is set up in another way, or closed and
 * begun again, and the state is loaded. What is drawn next, which sets
 * nothing itself, must be in memory as if none of that had been:
 * rectangles, textured ones and triangles, one of them sent in two parts
 * with the save between them, and rectangles that read what was there
 * before the last. RDRAM's ninth bits must all be what they were.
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

void n64video_noise_save(uint32_t* out);
void n64video_noise_load(const uint32_t* in);

#define RDRAM_SIZE (8u << 20)
#define IMAGES     0x100000u
#define DEPTH      0x140000u
#define TEXELS     0x180000u
#define LIST       0x200000u
#define WIDTH      64u
#define HEIGHT     48u
#define ROUNDS     200u

static uint32_t rdram[RDRAM_SIZE / 4u], at_save[RDRAM_SIZE / 4u];
static uint32_t want[RDRAM_SIZE / 4u];
static uint8_t  hidden_at_save[RDRAM_SIZE / 2u];
static uint8_t  dmem[4096];
static uint32_t dp_regs[8], vi_regs[16];
static uint32_t *dp_reg[8], *vi_reg[16];
static uint32_t mi_intr;
/* (across the ends of what is noted as drawn in one, too) */
static uint32_t image_at = IMAGES;
#define IMAGE      image_at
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

/* what there is of the list, or its first words only */
static void run(uint32_t from, uint32_t to)
{
    dp_regs[DP_STATUS] = 0;
    dp_regs[DP_START] = dp_regs[DP_CURRENT] = LIST + from * 4u;
    dp_regs[DP_END] = LIST + to * 4u;
    n64video_process_list();
}

static void begin(uint32_t workers)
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
    case 2:
        /* shade, texture and depth */
        emit(0x0f800000u | (any() & 7u) << 16 | (y + 20u) << 2,
             (y + 10u) << 18 | y << 2);
        emit((x + 20u) << 16, 0xffff8000u);
        emit(x << 16, 0);
        emit((x + 5u) << 16, 0x00010000u);
        for (i = 0; i < 18u; i++)
            emit(any() & 0x00ff00ffu, any() & 0x00ff00ffu);
        break;
    default:
        /* one row, twice: the second does not see the first */
        emit(0x36000000u | (x + 3u) << 14 | (y + 1u) << 2, box1);
        break;
    }
}

int main(void)
{
    static const uint32_t counts[] = { 1, 3, 0, 2 };
    struct rdp_saved_state saved, again;
    struct rdp_saved_images images, images_again;
    static uint8_t packed[RDP_HIDDEN_SIZE], packed_again[RDP_HIDDEN_SIZE];
    uint32_t round, i, kind, half, noise[2], drew = 0, apart = 0, unloaded = 0;
    uint8_t *hidden;
    size_t size = 0;
    int failures = 0;

    for (i = 0; i < 8u; i++)
        dp_reg[i] = &dp_regs[i];
    for (i = 0; i < 16u; i++)
        vi_reg[i] = &vi_regs[i];
    for (i = 0; i < 0x4000u; i++)
        rdram[TEXELS / 4u + i] = any();
    begin(1);
    hidden = n64video_hidden_store(&size);

    for (round = 0; round < ROUNDS && failures < 5; round++)
    {
        uint32_t list, end, way;
        if ((round & 7u) == 0)
        {
            n64video_state_unused();
            n64video_close();
            begin(counts[round >> 3 & 3u]);
        }
        words = 0;
        image_at = IMAGES + 0x7ff8u * (any() & 3u);
        for (i = 0; i < WIDTH * HEIGHT; i++)
            rdram[IMAGE / 4u + i] = any();
        set_up();
        kind = round & 3u;
        if (kind == 3u)
        {
            /* what such a rectangle takes: it reads, 16 bits, one cycle */
            emit(0x3f100000u | (WIDTH - 1u), IMAGE);
            emit(0x2f0000f0u, 0x00504040u);
            seed = seed * 2u | 1u;
            i = seed;
            draw(3);
            seed = i;                       /* and the same again */
            list = words;
            draw(3);
            seed = i;
            draw(3);
            half = list;
        }
        else
        {
            list = words;
            draw(kind);
            half = list + (round & 4u ? 1u + (words - list) / 2u : 0u);
            draw(any() % 3u);
            draw(any() % 3u);
        }
        end = words;
        run(0, half);
        n64video_state_save(&saved);
        n64video_hidden_save(packed, &images);
        n64video_noise_save(noise);
        memcpy(at_save, rdram, sizeof(rdram));
        memcpy(hidden_at_save, hidden, size);
        run(half, end);
        n64video_finish();
        memcpy(want, rdram, sizeof(rdram));
        drew += memcmp(want, at_save, sizeof(want)) != 0;

        for (way = 0; way < 3u; way++)
        {
            /* over another set-up; in a new session; and, to see that it
             * matters, over another set-up and with nothing loaded */
            if (way == 1u)
            {
                n64video_state_unused();
                n64video_close();
                begin(counts[round >> 3 & 3u]);
            }
            else
            {
                memcpy(rdram, at_save, sizeof(rdram));
                words = 0;
                set_up();
                draw(0);
                run(0, words - (round & 1u));
            }
            memcpy(rdram, at_save, sizeof(rdram));
            n64video_noise_load(noise);
            if (way < 2u)
            {
                n64video_state_load(&saved);
                n64video_hidden_load(packed, &images);
                if (memcmp(hidden, hidden_at_save, size) != 0)
                {
                    printf("FAIL: round %u, way %u: not the ninth bits there were\n",
                           (unsigned)round, (unsigned)way);
                    failures++;
                }
                n64video_state_save(&again);
                n64video_hidden_save(packed_again, &images_again);
                if (memcmp(&saved, &again, sizeof(saved)) != 0
                    || memcmp(packed, packed_again, sizeof(packed)) != 0
                    || memcmp(&images, &images_again, sizeof(images)) != 0)
                {
                    printf("FAIL: round %u, way %u: not saved as it was loaded\n",
                           (unsigned)round, (unsigned)way);
                    failures++;
                }
            }
            run(half, end);
            n64video_finish();
            for (i = 0, apart = 0; i < RDRAM_SIZE / 4u; i++)
                apart += rdram[i] != want[i];
            if (way == 2u)
                unloaded += apart != 0;
            else if (apart != 0)
            {
                printf("FAIL: round %u, way %u, kind %u: %u words differ\n",
                       (unsigned)round, (unsigned)way, (unsigned)kind,
                       (unsigned)apart);
                failures++;
            }
        }
    }
    if (drew < ROUNDS / 2u || unloaded < ROUNDS / 2u)
    {
        printf("FAIL: %u rounds drew, and %u did otherwise with no state\n",
               (unsigned)drew, (unsigned)unloaded);
        failures++;
    }

    /* whatever is in a state, it is loaded into the RDP and nowhere else */
    for (round = 0; round < 200u; round++)
    {
        for (i = 0; i < RDP_STATE_WORDS; i++)
            ((uint32_t*)&saved)[i] = any();
        n64video_state_load(&saved);
        n64video_state_save(&again);
        for (i = 0; i < sizeof(images) / 4u; i++)
            ((uint32_t*)&images)[i] = any() >> (any() & 31u);
        n64video_hidden_load(packed, &images);
        n64video_hidden_save(packed_again, &images_again);
    }
    /* and with none, they are as where nothing was drawn */
    n64video_hidden_load(NULL, NULL);
    for (i = 0, apart = 0; i < size; i++)
        apart += hidden[i] != 3;
    if (apart != 0)
    {
        printf("FAIL: %u of the ninth bits stayed\n", (unsigned)apart);
        failures++;
    }
    n64video_close();
    if (failures)
        return 1;
    printf("angrylion_state_test: all checks passed\n");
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
