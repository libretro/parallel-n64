/*
Copyright (C) 2002 Rice1964

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.
*/
/* Rice's combiner programs as text (RiceCombinerText.h). C89. */
#include <stdio.h>
#include <string.h>

#include "RiceCombinerText.h"
#include "../../Graphics/RDP/rdp_edge.h"

#define ALPHA_TEST "    if(gl_FragColor.a < edgeLeast(gl_FragColor.a, AlphaRef, AlphaEdge)) discard; \n"

static const char *fragmentHeader =
"#define saturate(x) clamp( x, 0.0, 1.0 )                   \n"
#if !defined(HAVE_OPENGLES)
"#define lowp                                               \n"
"#define mediump                                            \n"
"#define highp                                              \n"
#else
RDP_EDGE_EXTENSION
"precision lowp float;                                      \n"
#endif
RDP_EDGE_GLSL
"#ifdef NEED_TEX0                                           \n"
"uniform sampler2D uTex0;                                   \n"
"#endif                                                     \n"
"                                                           \n"
"#ifdef NEED_TEX1                                           \n"
"uniform sampler2D uTex1;                                   \n"
"#endif                                                     \n"
"                                                           \n"
"uniform vec4 EnvColor;                                     \n"
"uniform vec4 PrimColor;                                    \n"
"uniform vec4 EnvFrac;                                      \n"
"uniform vec4 PrimFrac;                                     \n"
"uniform vec4 KeyCenter;                                    \n"
"uniform vec4 KeyScale;                                     \n"
"uniform highp float AlphaRef;                              \n"
"uniform highp vec2 AlphaEdge;                              \n"
"uniform vec4 FogColor;                                     \n"
"                                                           \n"
"varying highp vec4 vShadeColorW;                           \n"
"varying mediump vec2  vTexCoord0;                          \n"
"varying lowp vec2  vTexCoord1;                             \n"
"varying highp vec2 vFogW;                                  \n"
"#define vShadeColor (vShadeColorW / vFogW.y)               \n"
"#define vFog (vFogW.x / vFogW.y)                           \n"
"                                                           \n"
"void main()                                                \n"
"{                                                          \n"
"    vec4 comb,comb2;                                       \n"
"                                                           \n"
"#ifdef NEED_TEX0                                           \n"
"    vec4 t0 = texture2D(uTex0,vTexCoord0);                 \n"
"#endif                                                     \n"
"                                                           \n"
"#ifdef NEED_TEX1                                           \n"
"    vec4 t1 = texture2D(uTex1,vTexCoord1);                 \n"
"#endif                                                     \n";

static const char *fragmentFooter =
"                                                           \n"
"#ifdef FOG                                                 \n"
"   gl_FragColor.rgb = mix(comb.rgb, FogColor.rgb, vFog);             \n"
"   gl_FragColor.a = comb.a;                                                \n"
"#else                                                                      \n"
"   gl_FragColor = comb;                                                    \n"
"#endif                                                                     \n"
"                                                                           \n"
"#ifdef ALPHA_TEST                                                          \n"
   ALPHA_TEST
"#endif                                                                     \n"
"}                                                                          \n";

/* color -- alpha -- alpha as a color, each MUX_ */
static const char *const muxToFP_Maps[][3] = {
{"vec3(0.0)", "0.0", "vec3(0.0)"},                          /* MUX_0 */
{"vec3(1.0)", "1.0", "vec3(1.0)"},                          /* MUX_1 */
{"comb.rgb", "comb.a", "vec3(comb.a)"},                     /* MUX_COMBINED */
{"t0.bgr", "t0.a", "vec3(t0.a)"},                           /* MUX_TEXEL0 */
{"t1.bgr", "t1.a", "vec3(t1.a)"},                           /* MUX_TEXEL1 */
{"PrimColor.rgb", "PrimColor.a", "vec3(PrimColor.a)"},      /* MUX_PRIM */
{"vShadeColor.rgb", "vShadeColor.a", "vec3(vShadeColor.a)"},/* MUX_SHADE */
{"EnvColor.rgb", "EnvColor.a", "vec3(EnvColor.a)"},         /* MUX_ENV */
{"comb.rgb", "comb.a", "vec3(comb.a)"},                     /* MUX_COMBALPHA */
{"t0.bgr", "t0.a", "vec3(t0.a)"},                           /* MUX_T0_ALPHA */
{"t1.bgr", "t1.a", "vec3(t1.a)"},                           /* MUX_T1_ALPHA */
{"PrimColor.rgb", "PrimColor.a", "vec3(PrimColor.a)"},      /* MUX_PRIM_ALPHA */
{"vShadeColor.rgb", "vShadeColor.a", "vec3(vShadeColor.a)"},/* MUX_SHADE_ALPHA */
{"EnvColor.rgb", "EnvColor.a", "vec3(EnvColor.a)"},         /* MUX_ENV_ALPHA */
{"vec3(EnvFrac.a)", "EnvFrac.a", "vec3(EnvFrac.a)"},        /* MUX_LODFRAC */
{"vec3(PrimFrac.a)", "PrimFrac.a", "vec3(PrimFrac.a)"},     /* MUX_PRIMLODFRAC */
{"vec3(KeyScale.a)", "KeyScale.a", "vec3(KeyScale.a)"},     /* MUX_K5 */
{"vec3(0.0)", "0.0", "vec3(0.0)"},                          /* MUX_UNK, not used */
{"vec3(KeyCenter.a)", "KeyCenter.a", "vec3(KeyCenter.a)"},  /* MUX_K4 */
{"KeyCenter.rgb", "0.0", "vec3(0.0)"},                      /* MUX_CENTER */
{"KeyScale.rgb", "0.0", "vec3(0.0)"},                       /* MUX_SCALE */
};

/* for the colour channel */
static const char *MuxToOC(uint8_t val)
{
    if (val & MUX_ALPHAREPLICATE)
        return muxToFP_Maps[val & 0x1F][2];
    return muxToFP_Maps[val & 0x1F][0];
}

/* for the alpha channel */
static const char *MuxToOA(uint8_t val)
{
    return muxToFP_Maps[val & 0x1F][1];
}

static void CheckFpVars(uint8_t MuxVar, bool *bNeedT0, bool *bNeedT1)
{
    MuxVar &= 0x1f;
    if (MuxVar == MUX_TEXEL0 || MuxVar == MUX_T0_ALPHA)
        *bNeedT0 = true;
    if (MuxVar == MUX_TEXEL1 || MuxVar == MUX_T1_ALPHA)
        *bNeedT1 = true;
}

void RiceCombiner_ProgramText(DecodedMux *mux, char *out, bool *needT0, bool *needT1)
{
    char tempstr[500], newFPBody[RICE_COMBINER_TEXT_SIZE];
    bool bNeedT0 = false, bNeedT1 = false;
    int cycle, channel;

    mux->splitType[0] = mux->splitType[1] = mux->splitType[2] = mux->splitType[3] = CM_FMT_TYPE_NOT_CHECKED;
    DecodedMux_Reformat(mux, false);

    newFPBody[0] = 0;

    for (cycle = 0; cycle < 2; cycle++)
    {
        for (channel = 0; channel < 2; channel++)
        {
            const char *(*func)(uint8_t) = channel == 0 ? MuxToOC : MuxToOA;
            const char *dst = channel == 0 ? "rgb" : "a";
            const N64CombinerType *m = &mux->m_n64Combiners[cycle*2+channel];
            switch (mux->splitType[cycle*2+channel])
            {
            case CM_FMT_TYPE_NOT_USED:
                tempstr[0] = 0;
                break;
            case CM_FMT_TYPE_D:
                sprintf(tempstr, "comb.%s = %s;\n", dst, func(m->d));
                CheckFpVars(m->d, &bNeedT0, &bNeedT1);
                break;
            case CM_FMT_TYPE_A_MOD_C:
                sprintf(tempstr, "comb.%s = %s * %s;\n", dst, func(m->a), func(m->c));
                CheckFpVars(m->a, &bNeedT0, &bNeedT1);
                CheckFpVars(m->c, &bNeedT0, &bNeedT1);
                break;
            case CM_FMT_TYPE_A_ADD_D:
                sprintf(tempstr, "comb.%s = saturate(%s + %s);\n", dst, func(m->a), func(m->d));
                CheckFpVars(m->a, &bNeedT0, &bNeedT1);
                CheckFpVars(m->d, &bNeedT0, &bNeedT1);
                break;
            case CM_FMT_TYPE_A_SUB_B:
                sprintf(tempstr, "comb.%s = %s - %s;\n", dst, func(m->a), func(m->b));
                CheckFpVars(m->a, &bNeedT0, &bNeedT1);
                CheckFpVars(m->b, &bNeedT0, &bNeedT1);
                break;
            case CM_FMT_TYPE_A_MOD_C_ADD_D:
                sprintf(tempstr, "comb.%s = saturate(%s * %s + %s);\n", dst, func(m->a), func(m->c), func(m->d));
                CheckFpVars(m->a, &bNeedT0, &bNeedT1);
                CheckFpVars(m->c, &bNeedT0, &bNeedT1);
                CheckFpVars(m->d, &bNeedT0, &bNeedT1);
                break;
            case CM_FMT_TYPE_A_LERP_B_C:
                /* mix() orders its arguments differently from a lerp */
                sprintf(tempstr, "comb.%s = (%s - %s) * %s + %s;\n", dst, func(m->a), func(m->b), func(m->c), func(m->b));
                CheckFpVars(m->a, &bNeedT0, &bNeedT1);
                CheckFpVars(m->b, &bNeedT0, &bNeedT1);
                CheckFpVars(m->c, &bNeedT0, &bNeedT1);
                break;
            default:
                sprintf(tempstr, "comb2.%s = %s - %s;\ncomb.%s = saturate(comb2.%s * %s + %s);\n", dst, func(m->a), func(m->b), dst, dst, func(m->c), func(m->d));
                CheckFpVars(m->a, &bNeedT0, &bNeedT1);
                CheckFpVars(m->b, &bNeedT0, &bNeedT1);
                CheckFpVars(m->c, &bNeedT0, &bNeedT1);
                CheckFpVars(m->d, &bNeedT0, &bNeedT1);
                break;
            }
            strcat(newFPBody, tempstr);
        }
    }

    out[0] = 0;
    if (bNeedT0)
        strcat(out, "#define NEED_TEX0\n");
    if (bNeedT1)
        strcat(out, "#define NEED_TEX1\n");
    strcat(out, fragmentHeader);
    strcat(out, newFPBody);
    strcat(out, fragmentFooter);
    if (needT0)
        *needT0 = bNeedT0;
    if (needT1)
        *needT1 = bNeedT1;
}

/* as RiceVkShaders.h has them */
#define VK_INPUTS     MUX_INPUTS
#define VK_USED0      1
#define VK_SAT0       16

/* an input as the Vulkan program reads it: what MuxToOC or MuxToOA picks */
static int vk_input(uint8_t val, int channel)
{
    int i = val & 0x1F;
    if (i >= VK_INPUTS)
        i = MUX_UNK;
    if (channel == 0 && (val & MUX_ALPHAREPLICATE))
        i += VK_INPUTS;
    return i;
}

void RiceCombiner_Ops(DecodedMux *mux, int ops[16], int *flags)
{
    int stage;

    mux->splitType[0] = mux->splitType[1] = mux->splitType[2] = mux->splitType[3] = CM_FMT_TYPE_NOT_CHECKED;
    DecodedMux_Reformat(mux, false);

    *flags = 0;
    for (stage = 0; stage < 4; stage++)
    {
        const N64CombinerType *m = &mux->m_n64Combiners[stage];
        const int ch = stage & 1;
        /* each kind as (A - B) * C + D, the GL text's operations in its order */
        int a = vk_input(m->a, ch), b = vk_input(m->b, ch), c = vk_input(m->c, ch), d = vk_input(m->d, ch);
        int sat = 0;
        int *op = &ops[4 * stage];
        switch (mux->splitType[stage])
        {
        case CM_FMT_TYPE_NOT_USED:
            op[0] = op[1] = op[2] = op[3] = MUX_0;
            continue;
        case CM_FMT_TYPE_D:
            a = b = c = MUX_0;
            break;
        case CM_FMT_TYPE_A_MOD_C:
            b = d = MUX_0;
            break;
        case CM_FMT_TYPE_A_ADD_D:
            b = MUX_0; c = MUX_1; sat = 1;
            break;
        case CM_FMT_TYPE_A_SUB_B:
            c = MUX_1; d = MUX_0;
            break;
        case CM_FMT_TYPE_A_MOD_C_ADD_D:
            b = MUX_0; sat = 1;
            break;
        case CM_FMT_TYPE_A_LERP_B_C:
            d = b;
            break;
        default:
            sat = 1;
            break;
        }
        op[0] = a; op[1] = b; op[2] = c; op[3] = d;
        *flags |= VK_USED0 << stage;
        if (sat)
            *flags |= VK_SAT0 << stage;
    }
}

/* the shared program's own, after the header's declarations: each of the
 * inputs RiceCombiner_Ops gives as MuxToOC (.rgb) and MuxToOA (.a) read
 * it, the alpha replicated in the colour from VK_INPUTS on */
static const char *sharedInputs =
"uniform int uOps[16];                                      \n"
"uniform vec4 uUsed;                                        \n"
"uniform vec4 uSat;                                         \n"
"uniform vec4 uTest;                                        \n"
"vec4 pick0(int s, vec4 comb, vec4 t0, vec4 t1)             \n"
"{                                                          \n"
"    if (s == 1) return vec4(1.0);                          \n"
"    if (s == 2 || s == 8) return comb;                     \n"
"    if (s == 3 || s == 9) return t0.bgra;                  \n"
"    if (s == 4 || s == 10) return t1.bgra;                 \n"
"    if (s == 5 || s == 11) return PrimColor;               \n"
"    if (s == 6 || s == 12) return vShadeColor;             \n"
"    if (s == 7 || s == 13) return EnvColor;                \n"
"    if (s == 14) return vec4(EnvFrac.a);                   \n"
"    if (s == 15) return vec4(PrimFrac.a);                  \n"
"    if (s == 16) return vec4(KeyScale.a);                  \n"
"    if (s == 18) return vec4(KeyCenter.a);                 \n"
"    if (s == 19) return vec4(KeyCenter.rgb, 0.0);          \n"
"    if (s == 20) return vec4(KeyScale.rgb, 0.0);           \n"
"    return vec4(0.0);                                      \n"
"}                                                          \n"
"vec4 pick(int s, vec4 comb, vec4 t0, vec4 t1)              \n"
"{                                                          \n"
"    if (s >= 21) return vec4(pick0(s - 21, comb, t0, t1).a); \n"
"    return pick0(s, comb, t0, t1);                         \n"
"}                                                          \n";

#define SHARED_STAGE(i, sw, used, sat) \
"    if (" used " > 0.5)                                    \n" \
"    {                                                      \n" \
"        comb2." sw " = (pick(uOps[" #i "*4], comb, t0, t1)." sw " - pick(uOps[" #i "*4+1], comb, t0, t1)." sw ") * " \
"pick(uOps[" #i "*4+2], comb, t0, t1)." sw " + pick(uOps[" #i "*4+3], comb, t0, t1)." sw ";\n" \
"        comb." sw " = " sat " > 0.5 ? saturate(comb2." sw ") : comb2." sw ";\n" \
"    }                                                      \n"

static const char *sharedBody =
"    comb = vec4(0.0);                                      \n"
"    comb2 = vec4(0.0);                                     \n"
SHARED_STAGE(0, "rgb", "uUsed.x", "uSat.x")
SHARED_STAGE(1, "a", "uUsed.y", "uSat.y")
SHARED_STAGE(2, "rgb", "uUsed.z", "uSat.z")
SHARED_STAGE(3, "a", "uUsed.w", "uSat.w")
"    if (uTest.x > 0.5)                                     \n"
"    {                                                      \n"
"        gl_FragColor.rgb = mix(comb.rgb, FogColor.rgb, vFog); \n"
"        gl_FragColor.a = comb.a;                           \n"
"    }                                                      \n"
"    else                                                   \n"
"        gl_FragColor = comb;                               \n"
"    if (uTest.y > 0.5)                                     \n"
"    {                                                      \n"
   ALPHA_TEST
"    }                                                      \n"
"}                                                          \n";

void RiceCombiner_SharedText(char *out)
{
    const char *main_at = strstr(fragmentHeader, "void main()");
    strcpy(out, "#define NEED_TEX0\n#define NEED_TEX1\n");
    strncat(out, fragmentHeader, (size_t)(main_at - fragmentHeader));
    strcat(out, sharedInputs);
    strcat(out, main_at);
    strcat(out, sharedBody);
}
