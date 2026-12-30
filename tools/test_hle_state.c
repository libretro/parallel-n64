/* test_hle_state -- the HLE plugin's tasks in a savestate.
 *
 *  - what is saved has the size that savestates count on, and a state that
 *    was loaded is saved as the same bytes, whatever is in it;
 *  - a graphics task that pauses draws the same commands to its end when it
 *    was saved at any of its pauses and loaded over another task, or into a
 *    plugin that has just begun;
 *  - with nothing to go on with, it begins again.
 *
 * Built by `make check-core` (top-level Makefile). Exit status 0 on pass.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hle_state.h"
#include "rdp_emit_backend.h"
#include "rdp_emit_f3dex2.h"
#include "rdp_emit_hle.h"
#include "rdp_emit_s2dex.h"

/* ---- the core, reduced to what the plugin reaches ---------------------- */

int CoreDoCommand(int command, int param, void *data)
{
    (void)command; (void)param; (void)data;
    return 0;
}
unsigned int encoding_crc32(unsigned int crc, const unsigned char *data,
                            size_t size)
{
    (void)crc; (void)data; (void)size;
    return 0;
}

#define RDRAM_SIZE (4u * 1024u * 1024u)
#define LIST       0x1000u
#define SUB        0x2000u
#define DATA       0x3000u
#define TEXT       0x8000u
#define RING       0x20000u
#define MOST       4096u

static unsigned int rdram[RDRAM_SIZE / 4u];
static unsigned int dmem[0x1000u / 4u];
static unsigned int sp_status;

static unsigned int drawn[MOST], reference[MOST];
static unsigned int drawn_count;

static unsigned char *get_rdram(void)     { return (unsigned char *)rdram; }
static unsigned int   get_rdram_size(void) { return RDRAM_SIZE; }
static unsigned char *get_dmem(void)      { return (unsigned char *)dmem; }

static void submit(const unsigned char *storage, unsigned int base,
                   unsigned int bytes)
{
    if (storage == 0)
        storage = (const unsigned char *)rdram + base;
    if (drawn_count + bytes / 4u > MOST)
        return;
    memcpy(drawn + drawn_count, storage, bytes);
    drawn_count += bytes / 4u;
}

static const RdpEmitBackend backend =
    { get_rdram, get_rdram_size, get_dmem, submit };

static void put(unsigned int address, unsigned int w0, unsigned int w1)
{
    rdram[address / 4u]      = w0;
    rdram[address / 4u + 1u] = w1;
}

/* ---- three tasks that pause -------------------------------------------- */

#define PAUSES 3

struct task
{
    const char *name;
    int  (*slice)(int resume);
    void (*list)(void);
    void (*extend)(int pause);
};

static void header(void)
{
    memset(rdram, 0, sizeof(rdram));
    memset(dmem, 0, sizeof(dmem));
    dmem[0xfd0 / 4] = TEXT;
    dmem[0xfd8 / 4] = DATA + 0x400u;
    dmem[0xff0 / 4] = LIST;
}

/* An F3DEX2 list whose end branches to itself (Gauntlet Legends): the
 * matrices and vertices are loaded once, and what was read is gone. */
static int streaming(int resume)
{
    return angrylion_streaming_dlist(resume);
}

static void streaming_list(void)
{
    static const short vertices[3][8] = {
        { -50, -50, 0, 0, 0, 0, (short)0xff20, 0x40ff },
        {  50, -40, 0, 0, 0, 0, 0x20ff, 0x60ff },
        {   0,  50, 0, 0, 0, 0, 0x4060, (short)0xffff } };
    unsigned int at = LIST, i, k;
    header();
    for (i = 0; i < 3u; i++)
        for (k = 0; k < 4u; k++)
            rdram[(DATA + i * 16u) / 4u + k] =
                (unsigned int)(unsigned short)vertices[i][k * 2u] << 16
                | (unsigned short)vertices[i][k * 2u + 1u];
    /* x, y and z as they are, and w is 100 */
    rdram[(DATA + 0x40u) / 4u + 0u] = 0x00010000u;
    rdram[(DATA + 0x40u) / 4u + 2u] = 0x00000001u;
    rdram[(DATA + 0x40u) / 4u + 5u] = 0x00010000u;
    rdram[(DATA + 0x40u) / 4u + 7u] = 0x00000064u;
    rdram[(DATA + 0x80u) / 4u + 0u] = 0x00010000u;      /* identity */
    rdram[(DATA + 0x80u) / 4u + 2u] = 0x00000001u;
    rdram[(DATA + 0x80u) / 4u + 5u] = 0x00010000u;
    rdram[(DATA + 0x80u) / 4u + 7u] = 0x00000001u;
    rdram[(DATA + 0xc0u) / 4u + 0u] = 640u << 16 | 480u;
    rdram[(DATA + 0xc0u) / 4u + 1u] = 511u << 16;
    rdram[(DATA + 0xc0u) / 4u + 2u] = 640u << 16 | 480u;
    rdram[(DATA + 0xc0u) / 4u + 3u] = 511u << 16;
    put(0, 0xdf000000u, 0u);                        /* no list here */
    put(at, 0xda380007u, DATA + 0x40u); at += 8u;   /* projection */
    put(at, 0xda380003u, DATA + 0x80u); at += 8u;   /* modelview */
    put(at, 0xdc080008u, DATA + 0xc0u); at += 8u;   /* viewport */
    put(at, 0xd9000000u, 0x00200004u);  at += 8u;   /* smooth, shaded */
    put(at, 0x01003006u, DATA);         at += 8u;   /* three vertices */
    put(at, 0xde010000u, at);
    dmem[0xff4 / 4] = at;                           /* (the test's) */
}

static void streaming_extend(int pause)
{
    unsigned int at = dmem[0xff4 / 4];
    memset(rdram + DATA / 4u, 0x55, 0x100);
    memset(rdram + LIST / 4u, 0x00, at - LIST);
    if (pause + 1 < PAUSES)
        put(at + 16u, 0xde010000u, at + 16u);
    else
        put(at + 16u, 0xdf000000u, 0u);
    put(at + 8u, 0xf7000000u, (unsigned int)pause * 0x10001u);
    put(at, 0x05000204u, 0u);                       /* one triangle */
    dmem[0xff4 / 4] = at + 16u;
}

/* Rogue Squadron's pages, whose end is written over */
static int rogue(int resume)
{
    return angrylion_rs_dlist(resume);
}

static void rogue_list(void)
{
    header();
    rdram[TEXT / 4u + 0u] = 0x0d000497u;
    rdram[TEXT / 4u + 1u] = 0x34050000u;
    rdram[TEXT / 4u + 2u] = 0x0d000479u;
    put(LIST + 0x08u, 0xf7000000u, 0x12345678u);
    put(LIST + 0x10u, 0xe9000000u, 0u);             /* seen, and kept */
    put(LIST + 0x18u, 0xb8000000u, 0u);
    dmem[0xff4 / 4] = LIST + 0x18u;
}

static void rogue_extend(int pause)
{
    unsigned int at = dmem[0xff4 / 4];
    put(LIST + 0x08u, 0u, 0u);
    if (pause + 1 < PAUSES)
        put(at + 8u, 0xb8000000u, 0u);
    /* (or the page ends, and no other follows) */
    put(at, 0xf6000000u | (unsigned int)pause << 14, 0u);
    dmem[0xff4 / 4] = at + 8u;
    if (pause + 1 == PAUSES)
        rdram[LIST / 4u] = 0u;
}

/* ZSortBOSS: two waits for the CPU in the main list, one between the two */
static int zboss(int resume)
{
    return angrylion_zboss_dlist(resume, &sp_status);
}

static void zboss_list(void)
{
    header();
    dmem[0xfe8 / 4] = RING;
    dmem[0xfec / 4] = RING + 0x1000u;
    dmem[0xff8 / 4] = SUB;
    sp_status = 0;
    put(LIST + 0x00u, 0xe3000a01u, 0x00300000u);    /* other modes, high */
    put(LIST + 0x08u, 0x12000000u, 0u);             /* wait */
    put(LIST + 0x10u, 0xe200001cu, 0x00000050u);    /* other modes, low */
    put(LIST + 0x18u, 0x12000000u, 0u);             /* wait */
    put(LIST + 0x20u, 0xe200001cu, 0x000000a0u);
    put(LIST + 0x28u, 0x02000000u, 0u);             /* wait for the other */
    put(SUB + 0x00u, 0xe3000a01u, 0x00200000u);
    put(SUB + 0x08u, 0x1a000000u, 0u);
}

static void zboss_extend(int pause)
{
    put(LIST + (unsigned int)pause * 0x10u, 0x02000000u, 0u);
}

static const struct task tasks[] = {
    { "a list whose end branches to itself", streaming, streaming_list, streaming_extend },
    { "Rogue Squadron's pages", rogue, rogue_list, rogue_extend },
    { "ZSortBOSS's waits", zboss, zboss_list, zboss_extend }
};

/* ------------------------------------------------------------------------ */

static unsigned char fresh[HLE_STATE_SIZE + 64];
static unsigned char state[HLE_STATE_SIZE + 64];
static unsigned char other[HLE_STATE_SIZE + 64];
static unsigned int kept_rdram[RDRAM_SIZE / 4u], kept_dmem[0x1000u / 4u];
static unsigned char again[HLE_STATE_SIZE + 64];
static int failures;

static void check(int ok, const char *what, const char *name, int pause)
{
    if (ok)
        return;
    printf("FAIL: %s (%s, pause %d)\n", what, name, pause);
    failures++;
}

/* Another task, or the same one, as far as its last pause */
static void disturb(const struct task *t)
{
    unsigned int count = drawn_count, status = sp_status;
    int pause;
    memcpy(kept_rdram, rdram, sizeof(rdram));
    memcpy(kept_dmem, dmem, sizeof(dmem));
    t->list();
    t->slice(0);
    for (pause = 0; pause + 1 < PAUSES; pause++)
    {
        t->extend(pause);
        t->slice(1);
    }
    s2dex_set_scissor(0xed123456u, 0x00123456u);
    memcpy(rdram, kept_rdram, sizeof(rdram));
    memcpy(dmem, kept_dmem, sizeof(dmem));
    sp_status = status;
    drawn_count = count;
}

/* Runs a task; at pause `at` it is saved, another runs or the plugin is as
 * it was when it began, and it is loaded. */
static int run(const struct task *t, int resume, int at,
               const struct task *between)
{
    int pause = 0;
    int r;
    drawn_count = 0;
    t->list();
    r = t->slice(resume);
    while (r > 0 && pause < 16)
    {
        if (pause == at)
        {
            check(hleSaveState(state, sizeof(state)) == HLE_STATE_SIZE,
                  "the size is another", t->name, pause);
            if (between != 0)
                disturb(between);
            else
                hleLoadState(fresh, HLE_STATE_SIZE);
            hleLoadState(state, HLE_STATE_SIZE);
            hleSaveState(again, sizeof(again));
            check(memcmp(state, again, HLE_STATE_SIZE) == 0,
                  "it is not saved as it was loaded", t->name, pause);
        }
        t->extend(pause++);
        r = t->slice(1);
    }
    check(r == 0, "the task did not end", t->name, at);
    return pause;
}

static void test_tasks(void)
{
    const unsigned int count = sizeof(tasks) / sizeof(tasks[0]);
    unsigned int i, k, words;
    int pause;
    for (i = 0; i < count; i++)
    {
        const struct task *t = &tasks[i];
        hleLoadState(fresh, HLE_STATE_SIZE);
        check(run(t, 0, -1, 0) == PAUSES, "it did not pause as often", t->name, -1);
        words = drawn_count;
        memcpy(reference, drawn, sizeof(reference));
        check(words >= 8u, "it drew nothing", t->name, -1);
        for (pause = 0; pause < PAUSES; pause++)
            for (k = 0; k <= count; k++)
            {
                hleLoadState(fresh, HLE_STATE_SIZE);
                run(t, 0, pause, k < count ? &tasks[k] : 0);
                check(drawn_count == words
                      && memcmp(drawn, reference, words * 4u) == 0,
                      "it did not draw the same", t->name, pause);
            }

        /* an older state has no walk: from the top, with what is there */
        t->list();
        t->slice(0);
        hleLoadState(0, 0);
        if (t->slice != zboss)
        {
            run(t, 1, -1, 0);
            check(drawn_count == words
                  && memcmp(drawn, reference, words * 4u) == 0,
                  "it did not begin again", t->name, 0);
        }
        else
            check(t->slice(1) < 0, "it went on with nothing", t->name, 0);
    }
}

/* What a sprite list draws with may be from the task before it. */
static void test_scissor(void)
{
    static unsigned char storage[64];
    unsigned int words[2];
    RdpFifo fifo;
    hleLoadState(fresh, HLE_STATE_SIZE);
    s2dex_set_scissor(0xed000000u, 0x00a00780u);
    hleSaveState(state, sizeof(state));
    disturb(&tasks[0]);
    hleLoadState(state, HLE_STATE_SIZE);
    rdp_fifo_init(&fifo, storage, 0, sizeof(storage));
    s2dex_emit_scissor(&fifo);
    memcpy(words, storage, sizeof(words));
    check(fifo.used == 8u && words[0] == 0xed000000u && words[1] == 0x00a00780u,
          "the scissor is another", "S2DEX", 0);
}

/* Nothing is out of place, and an index is one whatever was in the state */
static void test_any_bytes(void)
{
    unsigned int seed = 1, i, round, apart;
    for (round = 0; round < 32u; round++)
    {
        for (i = 0; i < HLE_STATE_SIZE; i++)
        {
            seed = seed * 1103515245u + 12345u;
            other[i] = (unsigned char)(seed >> 16);
        }
        hleLoadState(other, HLE_STATE_SIZE);
        memset(state, 0xaa, sizeof(state));
        check(hleSaveState(state, sizeof(state)) == HLE_STATE_SIZE,
              "the size is another", "any bytes", (int)round);
        for (i = 0; i < 64u; i++)
            check(state[HLE_STATE_SIZE + i] == 0xaa, "more was written",
                  "any bytes", (int)round);
        for (i = 0, apart = 0; i < HLE_STATE_SIZE; i++)
            apart += state[i] != other[i];
        check(apart < 256u, "it is not what was loaded", "any bytes",
              (int)round);
        hleLoadState(state, HLE_STATE_SIZE);
        hleSaveState(again, sizeof(again));
        check(memcmp(state, again, HLE_STATE_SIZE) == 0,
              "it is not saved as it was loaded", "any bytes", (int)round);
        /* and each goes on from there without leaving its arrays */
        streaming_list();
        streaming(1);
        rogue_list();
        rogue(1);
        zboss_list();
        zboss(1);
    }
    /* a buffer that is too small is not written past */
    memset(state, 0xaa, sizeof(state));
    check(hleSaveState(state, 1000u) <= 1000u && state[1000] == 0xaa,
          "more was written", "a small buffer", 0);
}

/* The content is closed, and the next one's renderer has no walkers: the tasks
 * that go to them by themselves are the fallback's, not the last renderer's */
static void test_no_renderer(void)
{
    rdp_emit_set_backend(NULL);
    streaming_list();
    check(angrylion_streaming_dlist(0) == -1, "a list was walked", "streaming, no renderer", 0);
    rogue_list();
    check(angrylion_rs_dlist(0) == -1, "a list was walked", "Rogue Squadron, no renderer", 0);
    rdp_emit_set_backend(&backend);
}

int main(void)
{
    size_t size;
    rdp_emit_set_backend(&backend);
    size = hleSaveState(again, sizeof(again));
    if (size != HLE_STATE_SIZE)
    {
        printf("FAIL: %u bytes (%u of them the walkers'), not %u\n",
               (unsigned int)size,
               (unsigned int)rdp_emit_hle_save(again, sizeof(again)),
               (unsigned int)HLE_STATE_SIZE);
        return 1;
    }
    hleSaveState(fresh, sizeof(fresh));
    test_tasks();
    test_scissor();
    test_any_bytes();
    test_no_renderer();
    if (failures != 0)
        return 1;
    printf("test_hle_state: all checks passed\n");
    return 0;
}
