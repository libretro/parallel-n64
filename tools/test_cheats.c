/* test_cheats -- the cheat engine (main/cheat.c).
 *
 *  - a code whose value is in RDRAM already, as at every VI but the first,
 *    throws no compiled code away; one the game wrote over is written again;
 *  - a write throws the code away at both of the addresses it runs from,
 *    whatever the type of the cheat's address;
 *  - nothing is read or written past the RDRAM there is;
 *  - taking the player's cheats out leaves the ROM database's;
 *  - a disabled cheat puts back what was there;
 *  - a line of codes is read whatever its separators and its length.
 *
 * Built by `make check-core` (top-level Makefile). Exit status 0 on pass.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "api/callbacks.h"
#include "device/memory/m64p_memory.h"
#include "device/r4300/r4300_core.h"
#include "device/rdram/rdram.h"
#include "main/cheat.h"

#define RAM 0x400000

static struct r4300_core s_r4300;
static struct rdram s_rdram;
static uint32_t s_ram[RAM / 4 + 4];
static unsigned s_calls;
static uint32_t s_at[4];
static int s_button, s_failures;

int event_gameshark_active(void) { return s_button; }

void invalidate_r4300_cached_code(struct r4300_core* r4300, uint32_t address, size_t size)
{
    (void)r4300; (void)size;
    if (s_calls < 4)
        s_at[s_calls] = address;
    ++s_calls;
}

static void check(int ok, const char* what)
{
    if (!ok)
    {
        printf("FAIL %s\n", what);
        ++s_failures;
    }
}

static uint32_t half(uint32_t at) { return (s_ram[at >> 2] >> (at & 2 ? 0 : 16)) & 0xffff; }

static unsigned vi(struct cheat_ctx* ctx)
{
    s_calls = 0;
    cheat_apply_cheats(ctx, &s_r4300, ENTRY_VI);
    return s_calls;
}

static void add(struct cheat_ctx* ctx, const char* name, const char* line)
{
    m64p_cheat_code codes[8];
    cheat_add_new(ctx, name, codes, cheat_parse_codes(line, codes, 8));
}

int main(void)
{
    struct cheat_ctx ctx;
    m64p_cheat_code codes[4];
    char* line;
    int i;

    s_rdram.dram      = s_ram;
    s_rdram.dram_size = RAM;
    s_r4300.rdram     = &s_rdram;
    cheat_init(&ctx);

    /* the ROM database's for Mario Kart 64, in short */
    s_ram[0x1a38 >> 2] = 0x12345678;
    cheat_add_hacks(&ctx, "81001A38 2409,81001A3A 0002");
    check(vi(&ctx) == 4, "the first VI: two writes");
    check(s_ram[0x1a38 >> 2] == 0x24090002, "the game's code written");
    check(vi(&ctx) == 0, "the next VI: nothing thrown away");
    s_ram[0x1a38 >> 2] = 0x12340002;
    check(vi(&ctx) == 2, "written over by the game: written again");
    check(s_ram[0x1a38 >> 2] == 0x24090002, "the game's code written again");

    /* each type's page */
    add(&ctx, "a", "80002001 0007");
    vi(&ctx);
    check(s_ram[0x2000 >> 2] == 0x00070000, "a byte");
    check(s_at[0] == 0x80002001u && s_at[1] == 0xa0002001u, "a byte: both addresses");
    s_button = 1;
    add(&ctx, "a", "89003002+BEEF");
    vi(&ctx);
    check(half(0x3002) == 0xbeef, "the button's halfword");
    check(s_at[0] == 0x80003002u && s_at[1] == 0xa0003002u, "the button's halfword: both addresses");
    s_button = 0;
    add(&ctx, "a", "A1004000 1234");
    vi(&ctx);
    check(s_at[0] == 0x80004000u && s_at[1] == 0xa0004000u, "an uncached halfword: both addresses");

    /* off when its condition is */
    add(&ctx, "a", "D1004000 1235 81004004 1111 D3004000 1235 81004008 2222");
    vi(&ctx);
    check(half(0x4004) == 0 && half(0x4008) == 0x2222, "conditions");

    /* put back */
    s_ram[0x5000 >> 2] = 0xabcd0000;
    add(&ctx, "b", "81005000 0001");
    vi(&ctx);
    check(half(0x5000) == 1, "on");
    cheat_set_enabled(&ctx, "b", 0);
    vi(&ctx);
    check(half(0x5000) == 0xabcd, "off: put back");

    /* past the RDRAM there is */
    add(&ctx, "b", "81400000 1234 80FFFFFF 0012");
    check(vi(&ctx) == 0 && s_ram[RAM / 4] == 0, "past RDRAM");

    /* the player's out, the game's in */
    s_ram[0x1a38 >> 2] = 0;
    s_ram[0x4008 >> 2] = 0;
    cheat_delete_added(&ctx);
    check(vi(&ctx) == 4 && s_ram[0x1a38 >> 2] == 0x24090002, "the game's stays");
    check(half(0x4008) == 0, "the player's is gone");
    cheat_delete_all(&ctx);
    s_ram[0x1a38 >> 2] = 0;
    check(vi(&ctx) == 0, "all gone");

    /* lines */
    check(cheat_parse_codes("", codes, 4) == 0, "no code");
    check(cheat_parse_codes("8109a8c8", codes, 4) == 0, "an address alone");
    check(cheat_parse_codes("8109a8C8 0320+D109F908\n00FF ", codes, 4) == 2
            && codes[0].address == 0x8109a8c8u && codes[0].value == 0x320
            && codes[1].address == 0xd109f908u && codes[1].value == 0xff, "two codes");
    line = (char*)malloc(14 * 1000 + 1);
    for (i = 0; i < 1000; ++i)
        memcpy(line + 14 * i, "81001000 0001+", 14);
    line[14 * 1000] = '\0';
    check(cheat_parse_codes(line, codes, 4) == 4, "a long line");
    free(line);

    cheat_uninit(&ctx);
    printf("%d failed\n", s_failures);
    return s_failures != 0;
}
