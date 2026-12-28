/* Rice's combiner programs as text (mupen64plus-video-rice/src/
 * RiceCombinerText.c): each decoded mux's GLSL, the texels it samples.
 *
 * The table is of each (stage, kind) a random search met, in two cycles,
 * with and without Simplify. (Its hashes are this writer's: what an equation
 * must give is held elsewhere, the simplifying by test_rice_decodedmux.c, the
 * decoding and the drawing by ci/rdp_combiners.py.)
 *
 * And RiceCombiner_Ops, what the one Vulkan program reads in their place:
 * its stages, run on the same inputs, give the colour and alpha the
 * text's statements give, for those muxes and 20000 more. */
#include <stdio.h>
#include <string.h>

#include "Config.h"
#include "DecodedMux.h"
#include "RenderBase.h"
#include "RiceCombinerText.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

RICE_ALIGN(16, RSP_Options gRSP);
GlobalOptions options;
GameSetting g_curRomInfo;

static const struct
{
    uint32_t mux0, mux1;
    int simplify;
    uint32_t hash;
    int tex0, tex1;
} cases[] = {
   { 0x00454419, 0x3c00f93a, 1, 0x8037133cu, 1, 1 },
   { 0x001122b8, 0x3081edfb, 0, 0x0707bf97u, 0, 0 },
   { 0x007ad14d, 0x0431dae4, 0, 0xa7dac913u, 0, 1 },
   { 0x00d488a1, 0x42d41de1, 1, 0x53e78933u, 1, 1 },
   { 0x008b2b13, 0x38c83507, 1, 0xfd2173b4u, 1, 1 },
   { 0x008a28ee, 0xca671005, 0, 0x965828c4u, 1, 1 },
   { 0x00759090, 0x879b4143, 0, 0xa815c672u, 1, 0 },
   { 0x0038fc0b, 0x4d8bbbb7, 1, 0x9fc84861u, 1, 0 },
   { 0x000c1d34, 0x8ef6fcc1, 0, 0xdec90f03u, 1, 1 },
   { 0x00fc5046, 0xe6696bbc, 1, 0x788261c5u, 1, 0 },
   { 0x00641e91, 0xac7e3a8a, 1, 0x7947acafu, 1, 0 },
   { 0x0035a89e, 0x2be7eead, 0, 0xc647af01u, 1, 1 },
   { 0x009e8cfb, 0x5f37dc1b, 1, 0x471b62eeu, 0, 1 },
   { 0x00860c03, 0x5bc84180, 0, 0x43ca0390u, 1, 0 },
   { 0x000fd1af, 0x5f79abf2, 1, 0xd794acc4u, 1, 0 },
   { 0x00432cae, 0x8202b865, 0, 0x7d95e885u, 1, 1 },
   { 0x004c1c81, 0x5f57830f, 0, 0x9390d373u, 1, 1 },
   { 0x0014b4e3, 0xca99adc7, 1, 0x0fcc3c6fu, 0, 1 },
   { 0x0028c415, 0xd4e88cc0, 0, 0x66d6c4e6u, 1, 1 },
   { 0x00ac6e87, 0x02e7df19, 1, 0x552ac50fu, 1, 1 },
   { 0x008a68d1, 0xd2953bb9, 0, 0x2ac4dc40u, 0, 1 },
   { 0x0073161a, 0x34bc8f02, 0, 0xbf80cf9fu, 1, 0 },
   { 0x009327cf, 0x3433a43a, 0, 0x3974bb66u, 1, 1 },
   { 0x00a31634, 0x1cd65ec6, 1, 0x6da2f4c0u, 1, 0 },
   { 0x00b437f0, 0x850c0b75, 0, 0xf23ac591u, 0, 0 },
   { 0x003974e6, 0xfa11d534, 1, 0xf0c94a25u, 0, 1 },
   { 0x009fcb34, 0xc5d9cf48, 0, 0xd62ca9c3u, 0, 1 },
   { 0x0023a75c, 0x97c80738, 1, 0x04052366u, 1, 1 },
   { 0x006d5447, 0x0d503a15, 0, 0x2a1b43f5u, 1, 1 },
   { 0x0024be06, 0xa26c6ff4, 1, 0xd8263acfu, 1, 1 },
   { 0x00cd2d66, 0xcf562616, 0, 0xf64d34b9u, 0, 0 },
   { 0x00619ed0, 0x4fcde32d, 1, 0xd299c862u, 0, 0 },
};

static uint32_t fnv(const char *s)
{
    uint32_t h = 2166136261u;
    while (*s)
    {
        h ^= (unsigned char)*s++;
        h *= 16777619u;
    }
    return h;
}

/* the stack the text is built on left dirty, so text that is not
 * cleared first shows */
static void dirty_stack(void)
{
    volatile char junk[3 * RICE_COMBINER_TEXT_SIZE];
    unsigned i;
    for (i = 0; i < sizeof(junk); i++)
        junk[i] = (char)('a' + i % 26);
}

static void text_of(uint32_t mux0, uint32_t mux1, int simplify, char *out, bool *t0, bool *t1)
{
    DecodedMux mux;
    dirty_stack();
    DecodedMux_Init(&mux);
    DecodedMux_Decode(&mux, mux0 | MUX_TWO_CYCLES, mux1);
    if (simplify)
        DecodedMux_Simplify(&mux);
    RiceCombiner_ProgramText(&mux, out, t0, t1);
}

/* ---- RiceCombiner_Ops held to the text: the same colour from each ---- */

/* each source's value: distinct, some past 1 when added */
static const float in_rgba[13][4] = {
    { 0.f, 0.f, 0.f, 0.f },          /* (comb, set as it runs) */
    { 0.11f, 0.83f, 0.37f, 0.41f },  /* texel 0, as it reads (t0.bgr) */
    { 0.72f, 0.19f, 0.64f, 0.93f },  /* texel 1 */
    { 0.31f, 0.57f, 0.89f, 0.26f },  /* prim */
    { 0.68f, 0.44f, 0.13f, 0.79f },  /* shade */
    { 0.95f, 0.06f, 0.52f, 0.34f },  /* env */
    { 0.47f, 0.47f, 0.47f, 0.47f },  /* env frac */
    { 0.58f, 0.58f, 0.58f, 0.58f },  /* prim frac */
    { 0.f, 0.f, 0.f, 0.f },          /* (comb2) */
    { 0.23f, 0.23f, 0.23f, 0.23f },  /* K5 */
    { 0.77f, 0.77f, 0.77f, 0.77f },  /* K4 */
    { 0.16f, 0.61f, 0.86f, 0.f },    /* the key's center */
    { 0.91f, 0.28f, 0.49f, 0.f }     /* its scale */
};

typedef struct { float c[3]; } v3;

static v3 splat(float f) { v3 r; r.c[0] = r.c[1] = r.c[2] = f; return r; }

/* the shader's inputs by MUX_ (RiceVkShaders.c), comb as it is */
static void input(int i, const float *comb, float out[4])
{
    static const int src[MUX_INPUTS] = { -1, -2, 0, 1, 2, 3, 4, 5, 0, 1, 2, 3, 4, 5, 6, 7, 9, -1, 10, 11, 12 };
    int k;
    for (k = 0; k < 4; k++)
        out[k] = src[i] == -1 ? 0.f : src[i] == -2 ? 1.f : src[i] == 0 ? comb[k] : in_rgba[src[i]][k];
}

/* what the Vulkan program computes from @ops and @flags */
static void eval_ops(const int *ops, int flags, float comb[4])
{
    int st, i, k;
    comb[0] = comb[1] = comb[2] = comb[3] = 0.f;
    for (st = 0; st < 4; st++)
    {
        float v[4][4], r[3];
        if (!(flags & (1 << st)))
            continue;
        for (i = 0; i < 4; i++)
        {
            int op = ops[4 * st + i];
            CHECK(op >= 0 && op < 2 * MUX_INPUTS);
            input(op % MUX_INPUTS, comb, v[i]);
            if (op >= MUX_INPUTS)
                v[i][0] = v[i][1] = v[i][2] = v[i][3];
        }
        for (k = 0; k < 3; k++)
        {
            int c = (st & 1) ? 3 : k;
            r[k] = (v[0][c] - v[1][c]) * v[2][c] + v[3][c];
            if (flags & (16 << st))
                r[k] = r[k] < 0.f ? 0.f : r[k] > 1.f ? 1.f : r[k];
        }
        if (st & 1)
            comb[3] = r[0];
        else
            comb[0] = r[0], comb[1] = r[1], comb[2] = r[2];
    }
}

/* the text's statements, read back: "comb.rgb = <expr>;" and comb2's */
static const char *at;
static float tcomb[4], tcomb2[4];
static v3 expr(int alpha);

static v3 atom(int alpha)
{
    static const struct { const char *name; int src, comp; } names[] = {
        { "vec3(0.0)", -1, 0 }, { "0.0", -1, 0 }, { "vec3(1.0)", -2, 0 }, { "1.0", -2, 0 },
        { "comb.rgb", 0, 9 }, { "comb.a", 0, 3 }, { "vec3(comb.a)", 0, 3 },
        { "comb2.rgb", 8, 9 }, { "comb2.a", 8, 3 },
        { "t0.bgr", 1, 9 }, { "t0.a", 1, 3 }, { "vec3(t0.a)", 1, 3 },
        { "t1.bgr", 2, 9 }, { "t1.a", 2, 3 }, { "vec3(t1.a)", 2, 3 },
        { "PrimColor.rgb", 3, 9 }, { "PrimColor.a", 3, 3 }, { "vec3(PrimColor.a)", 3, 3 },
        { "vShadeColor.rgb", 4, 9 }, { "vShadeColor.a", 4, 3 }, { "vec3(vShadeColor.a)", 4, 3 },
        { "EnvColor.rgb", 5, 9 }, { "EnvColor.a", 5, 3 }, { "vec3(EnvColor.a)", 5, 3 },
        { "vec3(EnvFrac.a)", 6, 3 }, { "EnvFrac.a", 6, 3 }, { "vec3(PrimFrac.a)", 7, 3 }, { "PrimFrac.a", 7, 3 },
        { "vec3(KeyScale.a)", 9, 3 }, { "KeyScale.a", 9, 3 }, { "vec3(KeyCenter.a)", 10, 3 }, { "KeyCenter.a", 10, 3 },
        { "KeyCenter.rgb", 11, 9 }, { "KeyScale.rgb", 12, 9 }
    };
    unsigned i, best = 0, bestlen = 0;
    v3 r = splat(0.f);
    (void)alpha;
    if (*at == '(')
    {
        at++;
        r = expr(alpha);
        CHECK(*at == ')');
        at++;
        return r;
    }
    if (!strncmp(at, "saturate(", 9))
    {
        int k;
        at += 9;
        r = expr(alpha);
        CHECK(*at == ')');
        at++;
        for (k = 0; k < 3; k++)
            r.c[k] = r.c[k] < 0.f ? 0.f : r.c[k] > 1.f ? 1.f : r.c[k];
        return r;
    }
    /* the longest name that matches */
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
    {
        size_t n = strlen(names[i].name);
        if (!strncmp(at, names[i].name, n) && n > bestlen)
            best = i, bestlen = (unsigned)n;
    }
    CHECK(bestlen > 0);
    if (!bestlen)
    {
        at += strlen(at);
        return r;
    }
    at += bestlen;
    {
        const int src = names[best].src, comp = names[best].comp;
        const float *v = src == 0 ? tcomb : src == 8 ? tcomb2 : src > 0 ? in_rgba[src] : NULL;
        int k;
        for (k = 0; k < 3; k++)
            r.c[k] = src == -1 ? 0.f : src == -2 ? 1.f : comp == 9 ? v[k] : v[3];
    }
    return r;
}

static void spaces(void) { while (*at == ' ') at++; }

static v3 term(int alpha)
{
    v3 r = atom(alpha);
    spaces();
    while (*at == '*')
    {
        v3 b;
        int k;
        at++;
        spaces();
        b = atom(alpha);
        spaces();
        for (k = 0; k < 3; k++)
            r.c[k] *= b.c[k];
    }
    return r;
}

static v3 expr(int alpha)
{
    v3 r = term(alpha);
    spaces();
    while (*at == '+' || *at == '-')
    {
        const int sub = *at == '-';
        v3 b;
        int k;
        at++;
        spaces();
        b = term(alpha);
        spaces();
        for (k = 0; k < 3; k++)
            r.c[k] = sub ? r.c[k] - b.c[k] : r.c[k] + b.c[k];
    }
    return r;
}

/* the text's statements run, as GL runs them */
static void eval_text(const char *text, float comb[4])
{
    const char *line = text;
    memset(tcomb, 0, sizeof(tcomb));
    memset(tcomb2, 0, sizeof(tcomb2));
    while ((line = strstr(line, "\ncomb")) != NULL)
    {
        float *dst;
        int alpha;
        v3 r;
        line++;
        at = line;
        dst = !strncmp(at, "comb2.", 6) ? tcomb2 : tcomb;
        at = strchr(at, '.') + 1;
        alpha = *at == 'a';
        at = strstr(at, "= ") + 2;
        r = expr(alpha);
        CHECK(*at == ';');
        if (alpha)
            dst[3] = r.c[0];
        else
            dst[0] = r.c[0], dst[1] = r.c[1], dst[2] = r.c[2];
    }
    memcpy(comb, tcomb, sizeof(tcomb));
}

static int ops_match(uint32_t mux0, uint32_t mux1, int simplify)
{
    static char text[RICE_COMBINER_TEXT_SIZE];
    DecodedMux mux;
    int ops[16], flags, k;
    float a[4], b[4];

    text_of(mux0, mux1, simplify, text, NULL, NULL);
    DecodedMux_Init(&mux);
    DecodedMux_Decode(&mux, mux0 | MUX_TWO_CYCLES, mux1);
    if (simplify)
        DecodedMux_Simplify(&mux);
    RiceCombiner_Ops(&mux, ops, &flags);
    eval_text(text, a);
    eval_ops(ops, flags, b);
    for (k = 0; k < 4; k++)
        if (a[k] - b[k] > 1e-5f || b[k] - a[k] > 1e-5f)
        {
            printf("FAILED ops of %08x %08x %d: channel %d text %f ops %f\n", mux0, mux1, simplify, k, a[k], b[k]);
            return 0;
        }
    return 1;
}

int main(void)
{
    static char text[RICE_COMBINER_TEXT_SIZE];
    unsigned i;
    bool t0, t1;

    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        text_of(cases[i].mux0, cases[i].mux1, cases[i].simplify, text, &t0, &t1);
        if (fnv(text) != cases[i].hash || t0 != cases[i].tex0 || t1 != cases[i].tex1)
        {
            printf("FAILED case %u (%08x %08x %d): hash %08x tex %d %d\n", i,
                  cases[i].mux0, cases[i].mux1, cases[i].simplify, fnv(text), t0, t1);
            failures++;
        }
        CHECK((strstr(text, "#define NEED_TEX0\n") == text) == t0);
        CHECK((strstr(text, "#define NEED_TEX1\n") != NULL) == t1);
    }

    /* TEXEL0 * SHADE, then alpha TEXEL0 of the second cycle, which is tile 1's,
     * times the first's, then SHADE * COMBINED */
    text_of(0x00127e04, 0xff07f3ff, 1, text, &t0, &t1);
    CHECK(t0 && t1);
    CHECK(strstr(text, "comb.rgb = t0.bgr * vShadeColor.rgb;\n"
                       "comb.a = t1.a * t0.a;\n"
                       "comb.rgb = vShadeColor.rgb * comb.rgb;\n") != NULL);
    CHECK(strstr(text, "#ifdef FOG") != NULL && strstr(text, "#ifdef ALPHA_TEST") != NULL);
    CHECK(strspn(strrchr(text, '}') + 1, " \n") == strlen(strrchr(text, '}') + 1));
    /* either texel flag pointer may be NULL */
    text_of(0x00127e04, 0xff07f3ff, 1, text, NULL, NULL);
    CHECK(fnv(text) != 0);

    /* the ops give what the text gives: the cases, and muxes at random */
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        if (!ops_match(cases[i].mux0, cases[i].mux1, cases[i].simplify))
            failures++;
    {
        uint32_t x = 12345u;
        for (i = 0; i < 20000; i++)
        {
            uint32_t m0, m1;
            x = x * 1103515245u + 12345u; m0 = (x >> 8) & 0x00ffffffu;
            x = x * 1103515245u + 12345u; m1 = x ^ (x << 7);
            if (!ops_match(m0, m1, (int)(i & 1)))
                failures++;
        }
    }

    printf("test_rice_combiner_text: %s (%u cases)\n", failures ? "FAILED" : "ok",
          (unsigned)(sizeof(cases) / sizeof(cases[0])));
    return failures != 0;
}
