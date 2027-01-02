/* test_alist_simd -- the audio lists' mixers and resamplers taken eight
 * samples at a time (alist_simd.h) leave what they do sample by sample.
 *
 * Each command is run both ways on the same machine, of random samples, loud
 * ones and the limits among them, with its buffers anywhere in DMEM: at each
 * other, just beside each other, over each other and round its end. All of the
 * audio state and RDRAM are compared after it.
 *
 * Built by `make check-core` (top-level Makefile). Exit status 0 on pass.
 */
static int s_simd_off;
#define ALIST_SIMD_OFF s_simd_off

#include "../mupen64plus-rsp-hle/src/alist.c"

#include <stdio.h>
#include <stdlib.h>

void HleVerboseMessage(void* user_defined, const char *message, ...) { (void)user_defined; (void)message; }
void HleWarnMessage(void* user_defined, const char *message, ...) { (void)user_defined; (void)message; }
void rsp_break(struct hle_t* hle, unsigned int setbits) { (void)hle; (void)setbits; }

static uint32_t s_seed = 1;
static uint32_t rnd(void)
{
    s_seed = s_seed * 1664525u + 1013904223u;
    return s_seed >> 8;
}
static uint32_t rnd32(void) { return rnd() << 16 ^ rnd(); }

static int16_t sample16(void)
{
    static const int16_t limits[] = { -32768, 32767, -32767, 0, 1, -1, 0x4000, -0x4000 };
    const uint32_t r = rnd();
    if (r % 5 == 0)
        return limits[(r >> 8) & 7];
    return (int16_t)((int16_t)rnd32() >> (r % 3 == 0 ? 6 : 0));
}

static struct hle_t s_start, s_one, s_eight;
static uint32_t s_ram[64], s_ram_one[64], s_ram_eight[64];

enum { RUNS = 60000 };

int main(void)
{
    static const char* const names[] = { "envmix_lin", "envmix_nead", "mix", "resample_audio", "resample_naudio" };
    unsigned failed[5] = { 0, 0, 0, 0, 0 };
    unsigned n, i, k;
    int fails = 0;

    for (n = 0; n < RUNS; ++n) {
        const unsigned what = n % 5;
        int16_t* const buffer = (int16_t*)s_start.alist_buffer;
        uint16_t at[5];
        uint16_t count;
        int16_t dry = sample16(), wet = sample16(), vol[2], target[2], xors[4];
        int32_t rate[2];
        uint16_t values[3], steps[3];
        const uint32_t pitch = rnd() % 3 ? rnd() & 0x1ffff : 0x10000;
        const int init = rnd() & 1, other = rnd() & 1;
        const enum alist_envmix_input input = (enum alist_envmix_input)(rnd() % 3);
        const unsigned granule = rnd() & 1 ? 16 : 8;

        for (i = 0; i < 0x800; ++i)
            buffer[i] = sample16();
        for (i = 0; i < 64; ++i)
            s_ram[i] = rnd32();
        for (i = 0; i < 2; ++i) {
            vol[i]    = sample16();
            target[i] = sample16();
            rate[i]   = rnd() & 1 ? (int32_t)rnd32() : (int32_t)rnd32() >> 12;
        }
        for (i = 0; i < 4; ++i)
            xors[i] = rnd() & 1 ? -1 : 0;
        for (i = 0; i < 3; ++i) {
            values[i] = (uint16_t)rnd32();
            steps[i]  = (uint16_t)rnd32();
        }
        count = (uint16_t)((rnd() % 24) * 16);
        for (i = 0; i < 5; ++i) {
            /* (the envelope mixers' whole buffers are in DMEM) */
            at[i] = (uint16_t)((rnd() % (what < 2 ? 0xe00 : 0x1000)) & ~1u);
            if (i && rnd() % 3 == 0)
                at[i] = at[rnd() % i];
            else if (i && rnd() % 4 == 0)
                at[i] = (uint16_t)((at[i - 1] + 2 * (rnd() % 24)) % 0xe00);
            else if (rnd() & 1)
                at[i] &= ~15;
        }

        for (k = 0; k < 2; ++k) {
            struct hle_t* const hle = k ? &s_eight : &s_one;
            uint32_t* const ram = k ? s_ram_eight : s_ram_one;
            uint16_t v[3];

            *hle = s_start;
            memcpy(ram, s_ram, sizeof(s_ram));
            memcpy(v, values, sizeof(v));
            hle->dram  = (uint8_t*)ram;
            s_simd_off = !k;
            switch (what) {
            case 0:
                alist_envmix_lin(hle, init, at[0], at[1], at[2], at[3], at[4], (uint16_t)(count & 0x1ff), dry, wet,
                        vol, target, rate, 0x10, input);
                break;
            case 1:
                alist_envmix_nead(hle, other, at[0], at[1], at[2], at[3], at[4], (count & 0x1ff) >> 1, v, steps, xors,
                        granule, init);
                memcpy(ram, v, sizeof(v));
                break;
            case 2:
                alist_mix(hle, at[0], at[1], count, dry);
                break;
            case 3:
                alist_resample_audio(hle, 0xf90, init, other, at[0], at[1], count, pitch, 0x20);
                break;
            default:
                alist_resample_naudio(hle, init, at[0], at[1], count, pitch, 0x20);
                break;
            }
            hle->dram = NULL;
        }
        if (memcmp(&s_one, &s_eight, sizeof(s_one)) || memcmp(s_ram_one, s_ram_eight, sizeof(s_ram))) {
            if (failed[what]++ == 0)
                printf("FAIL %s: run %u, %u bytes, buffers %x %x %x %x %x, init %d\n", names[what], n, count,
                        at[0], at[1], at[2], at[3], at[4], init);
        }
    }
    for (i = 0; i < 5; ++i) {
        printf("test_alist_simd: %s: %u differ\n", names[i], failed[i]);
        fails |= failed[i] != 0;
    }
    return fails;
}
