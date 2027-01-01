/*
Copyright (C) 2003 Rice1964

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

/* The renderer's state and what it asks of GL for it (RiceRender.h).
   C89. */
#include <stdint.h>
#include <string.h>

#include "../../Graphics/RSP/gSP_state.h"
#include "osal_opengl.h"

#include "m64p_plugin.h"
#include "Config.h"
#include "FrameBuffer.h"
#include "GraphicsContext.h"
#include "OGLBlender.h"
#include "RenderBase.h"
#include "RiceCombiner.h"
#include "RiceGLDraw.h"
#include "RiceGLState.h"
#include "RiceGLTex.h"
#include "RiceImage.h"
#include "RiceRender.h"
#include "RiceVk.h"
#include "RSP_Parser.h"
#include "Video.h"

RiceRenderState rice_render;

void RiceRender_Reset(void)
{
    rice_render.zBias = 0;
    rice_render.alpha = rice_render.alphaCut = 0xFF;
    rice_render.goes = false;
    rice_render.mux = 0;
    rice_render.blender = OGLBlender_Get();
    rice_render.filter = FILTER_POINT;
}

void RiceRender_Initialize(void)
{
    RiceGL_ViewportDisplay();
    RiceGL_InitVertexArrays();
    RiceGLTex_Init();
}

void RiceRender_SetZBias(int bias)
{
    rice_render.zBias = bias;
    RiceGL_ApplyZBias(bias);
}

void RiceRender_SetAlphaRef(uint32_t alpha)
{
    rice_render.alpha = alpha;
}

void RiceRender_SetAlphaTestEnable(int enable)
{
    rice_combiner.alphaTest = enable != 0;
}

void RiceRender_InitOtherModes(void)
{
    bool edge;

    /* What the alpha has to be. The compare's, where the alpha is not the
     * coverage, which is whole: the blend color's, or a chance, that none is
     * not given. (0 is none here too.) And the coverage times the alpha's. */
    rice_render.alphaCut = 0;
    if ( (gRDP.otherMode.alpha_compare & 1) && (!gRDP.otherMode.alpha_cvg_sel || gRDP.otherMode.cvg_x_alpha) )
        rice_render.alphaCut = gRDP.otherMode.alpha_compare == 1 && rice_render.alpha ? rice_render.alpha : 1;
    if ( GDP_CVG_ALPHA_CUTS(gDP.otherMode) && rice_render.alphaCut < GDP_CVG_ALPHA_LEAST )
        rice_render.alphaCut = GDP_CVG_ALPHA_LEAST;
    edge = GDP_CVG_ALPHA_EDGE(gDP.otherMode);
    rice_render.edge[0] = edge ? windowSetting.fMultX : 0.0f;
    rice_render.edge[1] = edge ? windowSetting.fMultY : 0.0f;
    rice_combiner.alphaTest = rice_render.alphaCut != 0;

    if( options.enableHackForGames == HACK_FOR_SOUTH_PARK_RALLY && rice_render.mux == UINT64_C(0x00121824ff33ffff) &&
        gRSP.bCullFront && gRDP.otherMode.aa_en && gRDP.otherMode.z_cmp && gRDP.otherMode.z_upd )
    {
        RiceGL_SetZCompare(false);
    }

    /* a decal is in front of the surface it is on */
    RiceRender_SetZBias(gRDP.otherMode.zmode == 3 ? 2 : 0);

    if( gRDP.otherMode.cycle_type  >= G_CYC_COPY )
    {
        /* Disable zbuffer for COPY and FILL mode */
        RiceGL_SetZCompare(false);
    }
    else
    {
        RiceGL_SetZCompare(gRDP.otherMode.z_cmp);
        RiceGL_SetZUpdate(gRDP.otherMode.z_upd);
    }
}

/* LOD_FRACTION: of a texture of one level, as a rectangle's is, 1. A
 * triangle's of more is not worked out (but by ComputeLOD, which a game's
 * settings ask for): it is 0, the first level alone. */
static void RiceRender_InitLODFraction(void)
{
    const bool triangle = status.primitiveType <= PRIM_LINE3D;

    if (!(triangle && gSP.texture.level) && !gRDP.otherMode.text_sharpen && !gRDP.otherMode.text_detail)
        gRDP.LODFrac = 255;
    else if (!(g_curRomInfo.bEnableTxtLOD && gRDP.otherMode.text_lod))
        gRDP.LODFrac = 0;
}

/* The blender's blend color, which only it has: what it makes of it, to be
 * done by the combiner. */
enum
{
    BLENDCOLOR_NOT,
    BLENDCOLOR_ALONE,       /* the blend color */
    BLENDCOLOR_OVER,        /* it over the image, by the combiner's alpha */
    BLENDCOLOR_FROM,        /* from the combiner's color to it, by that alpha */
    BLENDCOLOR_TO           /* from it to the combiner's color */
};

static int RiceRender_BlendColor(void)
{
    enum { FROM_COMBINER, FROM_MEMORY, FROM_BLEND };
    /* P * A + M * B, each two bits, the first cycle's above the second's */
    const bool two = gRDP.otherMode.cycle_type == G_CYC_2CYCLE;
    const uint32_t first = gRDP.otherMode.blender >> 2, last = two ? gRDP.otherMode.blender : first;
    const uint32_t p = last >> 12 & 3, m = last >> 4 & 3;
    const uint32_t p1 = first >> 12 & 3, m1 = first >> 4 & 3;
    /* a cycle by the alpha and what it leaves of 1 */
    const uint32_t factors = 0x0303;
    /* the coverage in the alpha's place: a whole pixel's is 1 */
    const bool one = gRDP.otherMode.alpha_cvg_sel && !gRDP.otherMode.cvg_x_alpha;

    if (gRDP.otherMode.cycle_type >= G_CYC_COPY)
        return BLENDCOLOR_NOT;
    if (p == FROM_BLEND)
    {
        /* it is P that is written where nothing makes it blend */
        if (!gRDP.otherMode.force_bl || m == FROM_BLEND)
            return BLENDCOLOR_ALONE;
        if (!(last & factors) && one)
            return BLENDCOLOR_ALONE;
        if (!(last & factors) && m == FROM_MEMORY)
            return BLENDCOLOR_OVER;
    }
    /* (the first of two cycles always blends) */
    if ((!two && !gRDP.otherMode.force_bl) || (first & factors) || one)
        return BLENDCOLOR_NOT;
    return p1 == FROM_BLEND && m1 == FROM_COMBINER ? BLENDCOLOR_FROM : p1 == FROM_COMBINER && m1 == FROM_BLEND ? BLENDCOLOR_TO : BLENDCOLOR_NOT;
}

/* The combiner's equations @mux0 and @mux1 with the blend color in them, in
 * the place of a color that they do not take: the primitive's or the
 * environment's, NULL where they take both or have no cycle to spare for it. */
static float *RiceRender_BlendColorMux(int kind, uint32_t *mux0, uint32_t *mux1)
{
    enum { COMBINED = 0, PRIMITIVE = 3, ENVIRONMENT = 5, COMBINED_ALPHA = 7 };
    const uint32_t w0 = *mux0, w1 = *mux1;
    /* the second cycle's equations: one cycle is by them */
    uint32_t ca = w0 >> 5 & 15, cb = w1 >> 24 & 15, cc = w0 & 31, cd = w1 >> 6 & 7;
    uint32_t aa = w1 >> 21 & 7, ab = w1 >> 3 & 7, ac = w1 >> 18 & 7, ad = w1 & 7;
    uint32_t color = PRIMITIVE, from, to;

    if (kind == BLENDCOLOR_ALONE || kind == BLENDCOLOR_OVER)
    {
        /* the color of both cycles (0 - 0) * 0 + PRIMITIVE, the alphas as they are */
        *mux0 = (w0 & (0x00007e00 | MUX_TWO_CYCLES | MUX_TEXEL1_IS_0)) | 15 << 20 | 31 << 15 | 15 << 5 | 31;
        *mux1 = (w1 & 0x00fc7e3f) | 0xff000000 | (PRIMITIVE << 15 | PRIMITIVE << 6);
        return gRDP.fvPrimitiveColor;
    }

    if ((w0 & MUX_TWO_CYCLES)
          && (ca == COMBINED || cb == COMBINED || cc == COMBINED || cc == COMBINED_ALPHA || cd == COMBINED
             || aa == COMBINED || ab == COMBINED || ad == COMBINED))
    {
        /* the second reads the first: spare only if it passes it on */
        if (cd != COMBINED || ad != COMBINED || !(cc >= 16 || ca == cb) || !(ac == 7 || aa == ab))
            return NULL;
        ca = w0 >> 20 & 15; cb = w1 >> 28 & 15; cc = w0 >> 15 & 31; cd = w1 >> 15 & 7;
        aa = w0 >> 12 & 7;  ab = w1 >> 12 & 7;  ac = w0 >> 9 & 7;   ad = w1 >> 9 & 7;
    }
    else if (w0 & MUX_TWO_CYCLES)
    {
        /* put first, where the texels are not the other way about */
        static const uint8_t swapped[10] = { 0, 2, 1, 3, 4, 5, 6, 7, 9, 8 };
        ca = ca < 3 ? swapped[ca] : ca;
        cb = cb < 3 ? swapped[cb] : cb;
        cc = cc < 10 ? swapped[cc] : cc;
        cd = swapped[cd];
        aa = swapped[aa];
        ab = swapped[ab];
        ac = swapped[ac];
        ad = swapped[ad];
    }
    if (ca == color || cb == color || cc == color || cd == color)
    {
        color = ENVIRONMENT;
        if (ca == color || cb == color || cc == color || cd == color)
            return NULL;
    }
    /* them first, then (to - from) * COMBINED_ALPHA + from */
    from  = kind == BLENDCOLOR_FROM ? COMBINED : color;
    to    = kind == BLENDCOLOR_FROM ? color : COMBINED;
    *mux0 = MUX_TWO_CYCLES | (w0 & MUX_TEXEL1_IS_0) | ca << 20 | cc << 15 | aa << 12 | ac << 9 | to << 5 | COMBINED_ALPHA;
    *mux1 = cb << 28 | from << 24 | 7 << 21 | 7 << 18 | cd << 15 | ab << 12 | ad << 9 | from << 6 | 7 << 3 | COMBINED;
    return color == PRIMITIVE ? gRDP.fvPrimitiveColor : gRDP.fvEnvColor;
}

/* The combiner set with those, the blend color in @slot's place: the alpha
 * there stays. */
static void RiceRender_InitBlendColorCombiner(float *slot, uint32_t mux0, uint32_t mux1)
{
    RiceCombiner *c = &rice_combiner;
    const uint32_t own0 = c->mux.m_dwMux0, own1 = c->mux.m_dwMux1;
    float saved[3];
    int i;

    for (i = 0; i < 3; i++)
    {
        saved[i] = slot[i];
        slot[i]  = (gRDP.blendColor >> (24 - 8 * i) & 0xFF) / 255.0f;
    }
    /* the fog is the blender's too, in the same cycle */
    c->fog = false;
    RiceCombiner_Update(mux0, mux1);
    RiceCombiner_InitMode(rice_render.alphaCut);
    RiceCombiner_Update(own0, own1);
    for (i = 0; i < 3; i++)
        slot[i] = saved[i];
}

/* Whether the blender goes from the combiner's color to the fog's by the
 * shade's alpha, where the RSP has the fog (G_RM_FOG_SHADE_A) */
static bool RiceRender_BlenderFogs(void)
{
    /* FOG * A_SHADE + IN * 1MA, each cycle's fields at every fourth bit */
    const uint32_t fields = 0xCCCC, fogs = 3 << 14 | 2 << 10;
    const bool two = gRDP.otherMode.cycle_type == G_CYC_2CYCLE;
    const uint32_t blender = gRDP.otherMode.blender;

    if (gRDP.otherMode.cycle_type >= G_CYC_COPY)
        return false;
    /* (the first of two cycles always blends) */
    if ((two || gRDP.otherMode.force_bl) && (blender & fields) == fogs)
        return true;
    return two && gRDP.otherMode.force_bl && (blender << 2 & fields) == fogs;
}

static void RiceRender_SetCombinerFor(bool triangles)
{
    uint32_t mux0 = rice_combiner.mux.m_dwMux0, mux1 = rice_combiner.mux.m_dwMux1;
    float *slot = NULL;
    int kind = BLENDCOLOR_NOT;
    rdp_blender solved;
    const bool rdp = !g_curRomInfo.bDisableBlender && !currentRomOptions.bNormalBlender && Blender_Solve(&solved);

    rice_combiner.fog = triangles && (options.fogMethod == 2 || RiceRender_BlenderFogs());
    rice_render.goes  = rdp && solved.goes;
    if( rice_render.goes )
    {
        /* as the fog is drawn: every vertex of it has the one amount */
        memcpy(rice_render.toward, solved.toward, sizeof(rice_render.toward));
        rice_combiner.fog = true;
        if( !RICE_ON_VK )
            glVertexAttrib4f(VS_FOG, solved.toward[3], 0.0f, 0.0f, 1.0f);
    }

    RiceRender_InitLODFraction();
    RiceRender_InitOtherModes();

    if( !rice_render.goes && !g_curRomInfo.bDisableBlender && !currentRomOptions.bNormalBlender && !currentRomOptions.bNormalCombiner )
    {
        kind = RiceRender_BlendColor();
        if( kind != BLENDCOLOR_NOT )
            slot = RiceRender_BlendColorMux(kind, &mux0, &mux1);
    }

    if( g_curRomInfo.bDisableBlender || (slot && (kind == BLENDCOLOR_ALONE
                || (kind != BLENDCOLOR_OVER && gRDP.otherMode.cycle_type == G_CYC_1CYCLE))) )
        Blender_DisableAlphaBlender(rice_render.blender);
    else if( currentRomOptions.bNormalBlender || (slot && kind == BLENDCOLOR_OVER) )
        Blender_NormalAlphaBlender(rice_render.blender);
    else if( rdp )
        Blender_InitSolved(rice_render.blender, &solved);
    else
        Blender_InitBlenderMode(rice_render.blender);

    if( slot )
        RiceRender_InitBlendColorCombiner(slot, mux0, mux1);
    else
        RiceCombiner_InitMode(rice_render.alphaCut);
    /* to the textures that has bound: a copy takes the texel as it is */
    RiceGLTex_ApplyFilter(gRDP.otherMode.cycle_type == G_CYC_COPY && options.forceTextureFilter == FORCE_DEFAULT_FILTER
          ? FILTER_POINT : rice_render.filter);
}

void RiceRender_SetCombinerAndBlender(void)
{
    RiceRender_SetCombinerFor(true);
}

void RiceRender_SetRectCombinerAndBlender(void)
{
    RiceRender_SetCombinerFor(false);
}

void RiceRender_SetTextureFilter(uint32_t dwFilter)
{
    if( options.forceTextureFilter == FORCE_DEFAULT_FILTER )
    {
        switch(dwFilter)
        {
            case RDP_TFILTER_AVERAGE:
            case RDP_TFILTER_BILERP:
                rice_render.filter = FILTER_LINEAR;
                break;
            default:
                rice_render.filter = FILTER_POINT;
                break;
        }
    }
    else
    {
        switch( options.forceTextureFilter )
        {
        case FORCE_POINT_FILTER:
            rice_render.filter = FILTER_POINT;
            break;
        case FORCE_LINEAR_FILTER:
            rice_render.filter = FILTER_LINEAR;
            break;
        }
    }

    RiceGLTex_ApplyFilter(rice_render.filter);
}

void RiceRender_SetFogEnable(bool enable)
{
    /* the ROM's fog, or fog forced on */
    gRSP.bFogEnabled = enable || options.fogMethod == 2;
}

void RiceRender_SetCurrentTexture(int tile, CTexture *handler,
      uint32_t width, uint32_t height, TxtrCacheEntry *entry)
{
    RenderTexture *texture = &g_textures[tile];
    texture->pTextureEntry = entry;

    if (handler != NULL)
    {
        LPRICETEXTURE tex = CTexture_GetTexture(handler);
        if (texture->m_lpsTexturePtr != tex)
        {
            /* an enhanced texture is drawn at the size of the entry's */
            const CTexture *sized = handler->m_bIsEnhancedTexture
                  ? entry->pTexture : handler;

            texture->m_pCTexture     = handler;
            texture->m_lpsTexturePtr = tex;
            texture->m_dwTileWidth   = width;
            texture->m_dwTileHeight  = height;
            texture->m_fTexWidth     = (float)sized->m_dwCreatedTextureWidth;
            texture->m_fTexHeight    = (float)sized->m_dwCreatedTextureHeight;
        }
    }
}

void RiceRender_SetCurrentTextureEntry(int tile, TxtrCacheEntry *entry)
{
    if (entry != NULL && entry->pTexture != NULL)
        RiceRender_SetCurrentTexture(tile, entry->pTexture,
              entry->ti.WidthToCreate, entry->ti.HeightToCreate, entry);
    else
        RiceRender_SetCurrentTexture(tile, NULL, 64, 64, NULL);
}

/* both matrix stacks down to the identity */
static void rr_reset_matrices(void)
{
    XMATRIX mat;

    memset(&mat, 0, sizeof(mat));
    mat.m[0][0] = mat.m[1][1] = mat.m[2][2] = mat.m[3][3] = 1.0f;

    gRSP.projectionMtxTop  = 0;
    gRSP.modelViewMtxTop   = 0;
    gRSP.projectionMtxs[0] = mat;
    gRSP.modelviewMtxs[0]  = mat;

    gRSP.bMatrixIsUpdated      = true;
    gRSP.bWorldMatrixIsUpdated = true;
    UpdateCombinedMatrix();
}

void RiceRender_RenderReset(void)
{
    RiceGL_UpdateClipRectangle();
    rr_reset_matrices();
    RiceRender_SetZBias(0);
    gRSP.numVertices = 0;
    gRSP.maxVertexID = 0;
    gRSP.curTile     = 0;
    gRSP.fTexScaleX  = 1/32.0f;
    gRSP.fTexScaleY  = 1/32.0f;
}

void RiceRender_UpdateScissor(void)
{
    if (!RiceGL_RE2Scissor())
        RiceGL_UpdateScissorWithClipRatio();
}

/* a corner of the simple rectangle, in window pixels */
static void rr_corner(TLITVERTEX *v, float x, float y, float u, float tv,
      COLOR dif, COLOR spe, float z, float rhw)
{
    v->x          = x * windowSetting.fMultX;
    v->y          = y * windowSetting.fMultY;
    v->z          = z;
    v->rhw        = rhw;
    v->dcDiffuse  = dif;
    v->dcSpecular = spe;
    v->tcord[0].u = u;
    v->tcord[0].v = tv;
}

void RiceRender_DrawSimple2DTexture(float x0, float y0, float x1, float y1,
      float u0, float v0, float u1, float v1, COLOR dif, COLOR spe,
      float z, float rhw)
{
    if (status.bVIOriginIsUpdated == true
          && currentRomOptions.screenUpdateSetting == SCREEN_UPDATE_AT_1ST_PRIMITIVE)
    {
        status.bVIOriginIsUpdated = false;
        RiceGC_UpdateFrame();
    }

    /* clockwise from (x0, y0) */
    rr_corner(&g_texRectTVtx[0], x0, y0, u0, v0, dif, spe, z, rhw);
    rr_corner(&g_texRectTVtx[1], x1, y0, u1, v0, dif, spe, z, rhw);
    rr_corner(&g_texRectTVtx[2], x1, y1, u1, v1, dif, spe, z, rhw);
    rr_corner(&g_texRectTVtx[3], x0, y1, u0, v1, dif, spe, z, rhw);
    if (RICE_IMAGE_IS(0))
    {
        int i;
        for (i = 0; i < 4; i++)
            RiceImage_UV(&g_texRectTVtx[i].tcord[0], 0);
    }

    RiceGL_DrawSimple2DTexture();
}
