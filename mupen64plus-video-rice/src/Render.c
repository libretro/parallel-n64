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

/* The renderer: the matrix stacks, the viewport and the clip ratio, the
 * combiner mux, and the triangles, rectangles and lines drawn. C89. */

#include <stdint.h>

#include "../../Graphics/RDP/rdp_texrect.h"
#include "../../Graphics/RDP/rdp_yuv.h"
#include "../../Graphics/RSP/RSP_state.h"
#include "osal_opengl.h"
#include "Config.h"
#include "Debugger.h"
#include "DecodedMux.h"
#include "FrameBuffer.h"
#include "GraphicsContext.h"
#include "RenderBase.h"
#include "RiceCombiner.h"
#include "RiceGLDraw.h"
#include "RiceGLState.h"
#include "RiceGLTex.h"
#include "RiceRender.h"
#include "RSP_Parser.h"
#include "Video.h"

void RiceRender_Start(void)
{
    if (!rice_render.started)
    {
        int i;

        RiceRender_Reset();
        RiceGLTex_Reset();

        InitRenderBase();

        for (i = 0; i < MAX_TEXTURES; i++)
        {
            g_textures[i].m_lpsTexturePtr = NULL;
            g_textures[i].m_pCTexture = NULL;

            /* the values do not matter until a texture is set */
            g_textures[i].m_dwTileWidth = 64;
            g_textures[i].m_dwTileHeight = 64;
            g_textures[i].m_fTexWidth = 64.0f;
            g_textures[i].m_fTexHeight = 64.0f;
            g_textures[i].pTextureEntry = NULL;
        }

        RiceCombiner_Create();
        RiceCombiner_BuildKnownKeys();
        rice_render.started = true;
    }
    RiceRender_Initialize();
}

void RiceRender_Stop(void)
{
    if (rice_render.started)
    {
        RiceCombiner_Destroy();
        rice_render.started = false;
    }
}

/* the model view matrix the vertices are transformed with, the hacks'
   mirror applied */
static void RiceRender_UpdateModelViewTop(void)
{
    XMATRIX m;

    gRSPmodelViewTop = gRSP.modelviewMtxs[gRSP.modelViewMtxTop];
    if (options.enableHackForGames == HACK_REVERSE_XY_COOR)
    {
        MatrixMultiply(&m, &gRSPmodelViewTop, &reverseXY);
        gRSPmodelViewTop = m;
    }
    if (options.enableHackForGames == HACK_REVERSE_Y_COOR)
    {
        MatrixMultiply(&m, &gRSPmodelViewTop, &reverseY);
        gRSPmodelViewTop = m;
    }
}

void RiceRender_SetProjection(const XMATRIX *mat, bool bPush, bool bReplace)
{
    XMATRIX m;

    if (bPush)
    {
        if (gRSP.projectionMtxTop < (RICE_MATRIX_STACK-1))
            gRSP.projectionMtxTop++;

        if (bReplace)
            gRSP.projectionMtxs[gRSP.projectionMtxTop] = *mat;
        else
        {
            MatrixMultiply(&m, mat, &gRSP.projectionMtxs[gRSP.projectionMtxTop-1]);
            gRSP.projectionMtxs[gRSP.projectionMtxTop] = m;
        }
    }
    else
    {
        if (bReplace)
            gRSP.projectionMtxs[gRSP.projectionMtxTop] = *mat;
        else
        {
            MatrixMultiply(&m, mat, &gRSP.projectionMtxs[gRSP.projectionMtxTop]);
            gRSP.projectionMtxs[gRSP.projectionMtxTop] = m;
        }
    }

    gRSP.bMatrixIsUpdated = true;
}

void RiceRender_SetWorldView(const XMATRIX *mat, bool bPush, bool bReplace)
{
    XMATRIX m;
    XMATRIX *top;

    if (bPush)
    {
        if (gRSP.modelViewMtxTop < (RICE_MATRIX_STACK-1))
            gRSP.modelViewMtxTop++;

        top = &gRSP.modelviewMtxs[gRSP.modelViewMtxTop];
        if (bReplace)
        {
            *top = *mat;

            /* GSI: the heart in OOT and MM is drawn at Z 0, which is
               clipped away, so it moves a little along Z */
            if (options.enableHackForGames == HACK_FOR_ZELDA || options.enableHackForGames == HACK_FOR_ZELDA_MM)
            {
               if (top->_43 == 0.0f && top->_42 != 0.0f
                     && top->_42 <= 94.5f && top->_42 >= -94.5f)
                  top->_43 -= 10.1f;
            }
        }
        else
        {
            MatrixMultiply(&m, mat, &gRSP.modelviewMtxs[gRSP.modelViewMtxTop-1]);
            *top = m;
        }
    }
    else
    {
        top = &gRSP.modelviewMtxs[gRSP.modelViewMtxTop];
        if (bReplace)
            *top = *mat;
        else
        {
            MatrixMultiply(&m, mat, top);
            *top = m;
        }
    }

    RiceRender_UpdateModelViewTop();
    gRSP.bMatrixIsUpdated = true;
    gRSP.bWorldMatrixIsUpdated = true;
}

void RiceRender_PopProjection(void)
{
    if (gRSP.projectionMtxTop > 0)
        gRSP.projectionMtxTop--;
    else
        TRACE0("Popping past projection stack limits");
}

void RiceRender_PopWorldView(void)
{
    if (gRSP.modelViewMtxTop > 0)
    {
        gRSP.modelViewMtxTop--;
        RiceRender_UpdateModelViewTop();
        gRSP.bMatrixIsUpdated = true;
        gRSP.bWorldMatrixIsUpdated = true;
    }
}

void RiceRender_SetWorldProjectMatrix(const XMATRIX *mtx)
{
    gRSPworldProject = *mtx;

    gRSP.bMatrixIsUpdated = false;
    gRSP.bCombinedMatrixIsUpdated = true;
}

void RiceRender_SetMux(uint32_t dwMux0, uint32_t dwMux1)
{
    uint64_t tempmux = (((uint64_t)dwMux0) << 32) | (uint64_t)dwMux1;
    if (rice_render.mux != tempmux)
    {
        rice_render.mux = tempmux;
        RiceRender_UpdateMux();
    }
}

/* the combiner of the mux and the number of cycles there are now */
void RiceRender_UpdateMux(void)
{
    const uint32_t two = gRDP.otherMode.cycle_type == G_CYC_2CYCLE ? MUX_TWO_CYCLES : 0;
    const uint32_t converted = rdp_yuv_texel1_is_0(gRDP.otherMode._u32[1]) ? MUX_TEXEL1_IS_0 : 0;
    RiceCombiner_Update((uint32_t)(rice_render.mux >> 32) | two | converted, (uint32_t)rice_render.mux);
}

/* a rectangle's depth in an RDP list, -1 to 1 as a triangle's: none of its own is the nearest */
static float RiceRender_ListRectDepth(void)
{
    return gRDP.otherMode.depth_source ? gRDP.fPrimitiveDepth * 2.0f - 1.0f : -1.0f;
}

/* What a rectangle's coordinate, @first where it starts, moves by, in texels.
 * Filtered, a pixel is of the texels from where its first corner is on, while
 * the GPU's are of the texels about its middle. Point sampled, and in a copy,
 * one that goes down does from the end of the first texel (rdp_texrect.h).
 * @step: a pixel's, on the screen's @scale pixels to one of the N64's. */
static float RiceRender_RectOffset(float first, float step, float scale)
{
    if (rice_render.filter != FILTER_POINT && gRDP.otherMode.cycle_type != G_CYC_COPY)
        return rice_render.filter == FILTER_LINEAR ? rdp_texrect_start_filtered(0.0f, step, scale) : 0.0f;
    return step < 0.0f ? rdp_texrect_start(first, step, scale) - first : 0.0f;
}

/* Whether each pixel of a rectangle is at the start of a texel, from @first by
 * @step: filtered or not, it is that texel's */
static bool RiceRender_RectOnTexels(float first, float step)
{
    return step >= 1.0f && step == (float)(int)step && first == (float)(int)first;
}

/* A rectangle from @first to @last of a texture of @size texels: from edge to
 * edge or less, what is filtered at one must not have the other's in it */
static bool RiceRender_RectInTexture(float first, float last, float size)
{
    return first >= 0.0f && last >= 0.0f && first <= size && last <= size;
}

bool RiceRender_FillRect(int nX0, int nY0, int nX1, int nY1, uint32_t dwColor)
{
    float depth;

    if (g_CI.dwSize < G_IM_SIZ_16b && frameBufferOptions.bIgnore)
        return true;

    if (status.bHandleN64RenderTexture && !status.bDirectWriteIntoRDRAM)
        status.bFrameBufferIsDrawn = true;

    if (status.bVIOriginIsUpdated == true && currentRomOptions.screenUpdateSetting == SCREEN_UPDATE_AT_1ST_PRIMITIVE)
    {
        status.bVIOriginIsUpdated = false;
        RiceGC_UpdateFrame();
    }

    if (status.bCIBufferIsRendered && status.bVIOriginIsUpdated == true && currentRomOptions.screenUpdateSetting == SCREEN_UPDATE_BEFORE_SCREEN_CLEAR)
    {
        if ((nX0 == 0 && nY0 == 0 && (nX1 == (int) g_CI.dwWidth || nX1 == (int) g_CI.dwWidth-1)) ||
            (nX0 == gRDP.scissor.left && nY0 == gRDP.scissor.top && (nX1 == gRDP.scissor.right || nX1 == gRDP.scissor.right-1)) ||
            ((nX0+nX1 == (int)g_CI.dwWidth || nX0+nX1 == (int)g_CI.dwWidth-1 || nX0+nX1 == gRDP.scissor.left+gRDP.scissor.right || nX0+nX1 == gRDP.scissor.left+gRDP.scissor.right-1) && (nY0 == gRDP.scissor.top || nY0 == 0 || nY0+nY1 == gRDP.scissor.top+gRDP.scissor.bottom || nY0+nY1 == gRDP.scissor.top+gRDP.scissor.bottom-1)))
        {
            status.bVIOriginIsUpdated = false;
            RiceGC_UpdateFrame();
        }
    }

    RiceGL_ZBufferEnable(false);

    RiceRender_SetCombinerAndBlender();

    if (gRDP.otherMode.cycle_type >= G_CYC_COPY)
        RiceGL_ZBufferEnable(false);
    else
        dwColor = gRDP.primitiveColor;

    depth = (gRDP.otherMode.depth_source == 1 ? gRDP.fPrimitiveDepth : 0);
    if (__RSP.bLLE)
        depth = RiceRender_ListRectDepth();

    RiceGL_ApplyRDPScissor(false);
    rice_combiner.fog = false;
    RiceGL_DrawFillRect(nX0*windowSetting.fMultX, nY0*windowSetting.fMultY,
          nX1*windowSetting.fMultX, nY1*windowSetting.fMultY, dwColor, depth);
    rice_combiner.fog = gRSP.bFogEnabled;

    if (gRDP.otherMode.cycle_type >= G_CYC_COPY)
        RiceGL_ZBufferEnable(gRSP.bZBufferEnabled);

    return true;
}

/* a span of texels mapped into one repeat of the tile, when it fits
   in one */
static bool RiceRender_RemapTextureCoordinate(float t0, float t1,
      uint32_t tileWidth, uint32_t mask, float textureWidth,
      float *u0, float *u1)
{
    int s0 = (int)t0;
    int s1 = (int)t1;
    int width = mask > 0 ? (1 << mask) : (int)tileWidth;
    int divs0, divs1;

    if (width == 0)
        return false;

    divs0 = s0/width; if (divs0*width > s0) divs0--;
    divs1 = s1/width; if (divs1*width > s1) divs1--;

    if (divs0 == divs1)
    {
        s0 -= divs0*width;
        s1 -= divs1*width;
        *u0 = s0/textureWidth;
        *u1 = s1/textureWidth;
        return true;
    }
    else if (divs0+1 == divs1 && s0%width == 0 && s1%width == 0)
    {
        *u0 = 0;
        *u1 = tileWidth/textureWidth;
        return true;
    }
    else if (divs0 == divs1+1 && s0%width == 0 && s1%width == 0)
    {
        *u1 = 0;
        *u0 = tileWidth/textureWidth;
        return true;
    }
    return false;
}

/* the four corners of the textured rectangle, in window pixels */
static void RiceRender_TexRectCorners(int nX0, int nY0, int nX1, int nY1,
      COLOR difColor, float depth)
{
    int i;
    float x0 = nX0*windowSetting.fMultX, x1 = nX1*windowSetting.fMultX;
    float y0 = nY0*windowSetting.fMultY, y1 = nY1*windowSetting.fMultY;

    g_texRectTVtx[0].x = x0; g_texRectTVtx[0].y = y0;
    g_texRectTVtx[1].x = x1; g_texRectTVtx[1].y = y0;
    g_texRectTVtx[2].x = x1; g_texRectTVtx[2].y = y1;
    g_texRectTVtx[3].x = x0; g_texRectTVtx[3].y = y1;
    for (i = 0; i < 4; i++)
    {
        g_texRectTVtx[i].dcDiffuse = difColor;
        g_texRectTVtx[i].dcSpecular = 0;
        g_texRectTVtx[i].z = depth;
        g_texRectTVtx[i].rhw = 1.0f;
    }
}

bool RiceRender_TexRect(int nX0, int nY0, int nX1, int nY1, float fS0, float fT0, float fScaleS, float fScaleT, bool colorFlag, uint32_t diffuseColor)
{
    bool accurate, clamped, onTexels;
    RenderTexture *tex0;
    TileAdditionalInfo *tile0;
    struct gDPTile *tile0info;
    float widthDiv, heightDiv;
    float t0u0, t0u1, t0v0, t0v1;
    TexCord uv1[2];

    if (options.enableHackForGames == HACK_FOR_DUKE_NUKEM)
    {
        colorFlag = true;
        diffuseColor = 0;
    }

    if (status.bVIOriginIsUpdated == true && currentRomOptions.screenUpdateSetting == SCREEN_UPDATE_AT_1ST_PRIMITIVE)
    {
        status.bVIOriginIsUpdated = false;
        RiceGC_UpdateFrame();
    }

    if (options.enableHackForGames == HACK_FOR_BANJO_TOOIE)
    {
        /* the Banjo shadow in Banjo Tooie: the rectangle is skipped */
        if (g_TI.dwWidth == g_CI.dwWidth && g_TI.dwFormat == G_IM_FMT_CI && g_TI.dwSize == G_IM_SIZ_8b)
        {
           if (nX0 == fS0 && nY0 == fT0)
              return true;
        }
    }

    if (status.bN64IsDrawingTextureBuffer)
    {
        if (frameBufferOptions.bIgnore || (frameBufferOptions.bIgnoreRenderTextureIfHeightUnknown && newRenderTextureInfo.knownHeight == 0))
            return true;
    }

    PrepareTextures();

    if (status.bHandleN64RenderTexture && g_pRenderTextureInfo->CI_Info.dwSize == G_IM_SIZ_8b)
        return true;

    if (!(rice_combiner.tex0Enabled || rice_combiner.tex1Enabled) && gRDP.otherMode.cycle_type != G_CYC_COPY)
    {
        RiceRender_FillRect(nX0, nY0, nX1, nY1, gRDP.primitiveColor);
        return true;
    }

    if (IsUsedAsDI(g_CI.dwAddr) && !status.bHandleN64RenderTexture)
        status.bFrameBufferIsDrawn = true;

    if (status.bHandleN64RenderTexture && !status.bDirectWriteIntoRDRAM)
        status.bFrameBufferIsDrawn = true;

    if (options.bEnableHacks && !__RSP.bLLE)
    {
        /* GoldenEye */
        if (nY1 - nY0 < 2)
            nY1 = nY1+2;
        /* the text edge */
        else if (gRDP.otherMode.cycle_type == G_CYC_1CYCLE && fScaleS == 1 && fScaleT == 1 &&
            (int)g_textures[gRSP.curTile].m_dwTileWidth == nX1-nX0+1 && (int)g_textures[gRSP.curTile].m_dwTileHeight == nY1-nY0+1 &&
            g_textures[gRSP.curTile].m_dwTileWidth%2 == 0 && g_textures[gRSP.curTile].m_dwTileHeight%2 == 0)
        {
            nY1++;
            nX1++;
        }
        else if (g_curRomInfo.bIncTexRectEdge)
        {
            nX1++;
            nY1++;
        }
    }

    RiceRender_SetCombinerAndBlender();

    if (gRDP.otherMode.cycle_type >= G_CYC_COPY || !gRDP.otherMode.z_cmp)
        RiceGL_ZBufferEnable(false);

    accurate = currentRomOptions.bAccurateTextureMapping;

    tex0 = &g_textures[gRSP.curTile];
    tile0 = &gRDP.tilesinfo[gRSP.curTile];
    tile0info = &gDP.tiles[gRSP.curTile];

    widthDiv = tex0->m_fTexWidth;
    heightDiv = tex0->m_fTexHeight;
    if (options.enableHackForGames == HACK_FOR_ALL_STAR_BASEBALL || options.enableHackForGames == HACK_FOR_MLB)
        t0u0 = (fS0 -tile0->fhilite_sl);
    else
        t0u0 = (fS0 * tile0->fShiftScaleS -tile0->fhilite_sl);

    if (accurate && gRDP.otherMode.cycle_type >= G_CYC_COPY && fScaleS >= 0)
        t0u1 = t0u0 + (fScaleS * (nX1 - nX0 - 1))*tile0->fShiftScaleS;
    else
        t0u1 = t0u0 + (fScaleS * (nX1 - nX0))*tile0->fShiftScaleS;

    if (status.UseLargerTile[0])
    {
        uv1[0].u = (t0u0+status.LargerTileRealLeft[0])/widthDiv;
        uv1[1].u = (t0u1+status.LargerTileRealLeft[0])/widthDiv;
    }
    else
    {
        uv1[0].u = t0u0/widthDiv;
        uv1[1].u = t0u1/widthDiv;
        if (accurate && !tile0info->mirrors && RiceRender_RemapTextureCoordinate(t0u0, t0u1, tex0->m_dwTileWidth, tile0info->masks, widthDiv, &uv1[0].u, &uv1[1].u))
            RiceGLTex_SetUFlag(TEXTURE_UV_FLAG_CLAMP, gRSP.curTile);
    }

    if (options.enableHackForGames == HACK_FOR_ALL_STAR_BASEBALL || options.enableHackForGames == HACK_FOR_MLB)
        t0v0 = (fT0 -tile0->fhilite_tl);
    else
        t0v0 = (fT0 * tile0->fShiftScaleT -tile0->fhilite_tl);

    if (accurate && gRDP.otherMode.cycle_type >= G_CYC_COPY && fScaleT >= 0)
        t0v1 = t0v0 + (fScaleT * (nY1 - nY0-1))*tile0->fShiftScaleT;
    else
        t0v1 = t0v0 + (fScaleT * (nY1 - nY0))*tile0->fShiftScaleT;

    uv1[0].v = t0v0/heightDiv;
    uv1[1].v = t0v1/heightDiv;
    if (accurate && !tile0info->mirrort && RiceRender_RemapTextureCoordinate(t0v0, t0v1, tex0->m_dwTileHeight, tile0info->maskt, heightDiv, &uv1[0].v, &uv1[1].v))
        RiceGLTex_SetVFlag(TEXTURE_UV_FLAG_CLAMP, gRSP.curTile);

    {
        const float s = RiceRender_RectOffset(t0u0, fScaleS * tile0->fShiftScaleS, windowSetting.fMultX) / widthDiv;
        const float t = RiceRender_RectOffset(t0v0, fScaleT * tile0->fShiftScaleT, windowSetting.fMultY) / heightDiv;
        uv1[0].u += s;
        uv1[1].u += s;
        uv1[0].v += t;
        uv1[1].v += t;
    }

    /* (by the tile's own modes and the game's option) */
    clamped = rice_gl_tex.tileUFlags[gRSP.curTile] == TEXTURE_UV_FLAG_CLAMP
          && rice_gl_tex.tileVFlags[gRSP.curTile] == TEXTURE_UV_FLAG_CLAMP;
    if (!status.UseLargerTile[0] && RiceRender_RectInTexture(t0u0, t0u1, widthDiv))
        RiceGLTex_SetUFlag(TEXTURE_UV_FLAG_CLAMP, gRSP.curTile);
    if (RiceRender_RectInTexture(t0v0, t0v1, heightDiv))
        RiceGLTex_SetVFlag(TEXTURE_UV_FLAG_CLAMP, gRSP.curTile);

    onTexels = RiceRender_RectOnTexels(t0u0, fScaleS * tile0->fShiftScaleS)
          && RiceRender_RectOnTexels(t0v0, fScaleT * tile0->fShiftScaleT);

    /* (its depth is turned about where it is drawn) */
    RiceRender_TexRectCorners(nX0, nY0, nX1, nY1,
          colorFlag ? diffuseColor : gRDP.primitiveColor,
          __RSP.bLLE ? (1.0f - RiceRender_ListRectDepth()) * 0.5f :
          gRDP.otherMode.depth_source == 1 ? gRDP.fPrimitiveDepth : 0);

    if (rice_combiner.tex1Enabled)
    {
        uint32_t t1 = (gRSP.curTile+1)&7;
        RenderTexture *tex1 = &g_textures[t1];
        TileAdditionalInfo *tile1 = &gRDP.tilesinfo[t1];
        struct gDPTile *tile1info = &gDP.tiles[t1];
        TexCord uv2[2];
        float u0, v0, u1, v1;
        const bool last = accurate && gRDP.otherMode.cycle_type >= G_CYC_COPY;

        widthDiv = tex1->m_fTexWidth;
        heightDiv = tex1->m_fTexHeight;

        u0 = fS0 * tile1->fShiftScaleS -tile1->fhilite_sl;
        v0 = fT0 * tile1->fShiftScaleT -tile1->fhilite_tl;
        u1 = u0 + (fScaleS * (nX1 - nX0 - (last && fScaleS >= 0)))*tile1->fShiftScaleS;
        v1 = v0 + (fScaleT * (nY1 - nY0 - (last && fScaleT >= 0)))*tile1->fShiftScaleT;

        onTexels = onTexels && RiceRender_RectOnTexels(u0, fScaleS * tile1->fShiftScaleS)
              && RiceRender_RectOnTexels(v0, fScaleT * tile1->fShiftScaleT);

        if (status.UseLargerTile[1])
        {
            uv2[0].u = (u0+status.LargerTileRealLeft[1])/widthDiv;
            uv2[1].u = (u1+status.LargerTileRealLeft[1])/widthDiv;
        }
        else
        {
            uv2[0].u = u0/widthDiv;
            uv2[1].u = u1/widthDiv;
            if (accurate && !tile1info->mirrors && RiceRender_RemapTextureCoordinate(u0, u1, tex1->m_dwTileWidth, tile1info->masks, widthDiv, &uv2[0].u, &uv2[1].u))
                RiceGLTex_SetUFlag(TEXTURE_UV_FLAG_CLAMP, t1);
        }

        uv2[0].v = v0/heightDiv;
        uv2[1].v = v1/heightDiv;

        if (accurate && !tile1info->mirrort && RiceRender_RemapTextureCoordinate(v0, v1, tex1->m_dwTileHeight, tile1info->maskt, heightDiv, &uv2[0].v, &uv2[1].v))
            RiceGLTex_SetVFlag(TEXTURE_UV_FLAG_CLAMP, t1);

        if (!status.UseLargerTile[1] && RiceRender_RectInTexture(u0, u1, widthDiv))
            RiceGLTex_SetUFlag(TEXTURE_UV_FLAG_CLAMP, t1);
        if (RiceRender_RectInTexture(v0, v1, heightDiv))
            RiceGLTex_SetVFlag(TEXTURE_UV_FLAG_CLAMP, t1);

        {
            const float s = RiceRender_RectOffset(u0, fScaleS * tile1->fShiftScaleS, windowSetting.fMultX) / widthDiv;
            const float t = RiceRender_RectOffset(v0, fScaleT * tile1->fShiftScaleT, windowSetting.fMultY) / heightDiv;
            uv2[0].u += s;
            uv2[1].u += s;
            uv2[0].v += t;
            uv2[1].v += t;
        }

        RiceRender_SetVertexUV2f(&g_texRectTVtx[0], uv1[0].u, uv1[0].v, uv2[0].u, uv2[0].v);
        RiceRender_SetVertexUV2f(&g_texRectTVtx[1], uv1[1].u, uv1[0].v, uv2[1].u, uv2[0].v);
        RiceRender_SetVertexUV2f(&g_texRectTVtx[2], uv1[1].u, uv1[1].v, uv2[1].u, uv2[1].v);
        RiceRender_SetVertexUV2f(&g_texRectTVtx[3], uv1[0].u, uv1[1].v, uv2[0].u, uv2[1].v);
    }
    else
    {
        RiceRender_SetVertexUVf(&g_texRectTVtx[0], uv1[0].u, uv1[0].v);
        RiceRender_SetVertexUVf(&g_texRectTVtx[1], uv1[1].u, uv1[0].v);
        RiceRender_SetVertexUVf(&g_texRectTVtx[2], uv1[1].u, uv1[1].v);
        RiceRender_SetVertexUVf(&g_texRectTVtx[3], uv1[0].u, uv1[1].v);
    }

    rice_combiner.fog = false;
    if (options.forceTextureFilter == FORCE_DEFAULT_FILTER && !__RSP.bLLE && (clamped || onTexels))
    {
        /* a clamped texture filtered, one whose pixels are its texels not */
        TextureFilter filter = rice_render.filter;
        rice_render.filter = clamped ? FILTER_LINEAR : FILTER_POINT;
        RiceGLTex_ApplyFilter(rice_render.filter);
        RiceGL_ApplyRDPScissor(false);
        RiceGL_DrawTexRect();
        rice_render.filter = filter;
        RiceGLTex_ApplyFilter(filter);
    }
    else
    {
        RiceGL_ApplyRDPScissor(false);
        RiceGL_DrawTexRect();
    }
    rice_combiner.fog = gRSP.bFogEnabled;

    if (gRDP.otherMode.cycle_type >= G_CYC_COPY || !gRDP.otherMode.z_cmp)
        RiceGL_ZBufferEnable(gRSP.bZBufferEnabled);

    return true;
}

/* Where in texture @tile a rectangle of @lines by @width pixels with S down the
 * screen starts and ends, of the texture's size */
static void RiceRender_TexRectFlipCoordinates(uint32_t tile, int width, int lines, float fS0, float fT0, float fScaleS, float fScaleT,
      TexCord uv[2])
{
    const TileAdditionalInfo *info = &gRDP.tilesinfo[tile];
    const float widthDiv = g_textures[tile].m_fTexWidth, heightDiv = g_textures[tile].m_fTexHeight;
    const float ds = fScaleS * info->fShiftScaleS, dt = fScaleT * info->fShiftScaleT;
    float s = fS0 * info->fShiftScaleS - info->fhilite_sl;
    float t = fT0 * info->fShiftScaleT - info->fhilite_tl;
    const float s1 = s + ds * lines, t1 = t + dt * width;

    if (RiceRender_RectInTexture(s, s1, widthDiv))
        RiceGLTex_SetUFlag(TEXTURE_UV_FLAG_CLAMP, tile);
    if (RiceRender_RectInTexture(t, t1, heightDiv))
        RiceGLTex_SetVFlag(TEXTURE_UV_FLAG_CLAMP, tile);

    s += RiceRender_RectOffset(s, ds, windowSetting.fMultY);
    t += RiceRender_RectOffset(t, dt, windowSetting.fMultX);
    uv[0].u = s / widthDiv;
    uv[0].v = t / heightDiv;
    uv[1].u = (s + ds * lines) / widthDiv;
    uv[1].v = (t + dt * width) / heightDiv;
}

bool RiceRender_TexRectFlip(int nX0, int nY0, int nX1, int nY1, float fS0, float fT0, float fScaleS, float fScaleT)
{
    bool savedZBuffer;
    TexCord uv1[2], uv2[2];

    if (status.bHandleN64RenderTexture && !status.bDirectWriteIntoRDRAM)
    {
        status.bFrameBufferIsDrawn = true;
        status.bFrameBufferDrawnByTriangles = true;
    }

    PrepareTextures();

    savedZBuffer = gRSP.bZBufferEnabled;
    if (gRDP.otherMode.depth_source == 0)
        RiceGL_ZBufferEnable(false);

    RiceRender_SetCombinerAndBlender();

    RiceRender_TexRectFlipCoordinates(gRSP.curTile, nX1 - nX0, nY1 - nY0, fS0, fT0, fScaleS, fScaleT, uv1);

    RiceRender_TexRectCorners(nX0, nY0, nX1, nY1, gRDP.primitiveColor,
          __RSP.bLLE ? (1.0f - RiceRender_ListRectDepth()) * 0.5f :
          gRDP.otherMode.depth_source == 1 ? gRDP.fPrimitiveDepth : 0);

    /* as TexRect's, with the texture coordinates of corners 1 and 3
       swapped */
    if (rice_combiner.tex1Enabled)
    {
        RiceRender_TexRectFlipCoordinates((gRSP.curTile + 1) & 7, nX1 - nX0, nY1 - nY0, fS0, fT0, fScaleS, fScaleT, uv2);
        RiceRender_SetVertexUV2f(&g_texRectTVtx[0], uv1[0].u, uv1[0].v, uv2[0].u, uv2[0].v);
        RiceRender_SetVertexUV2f(&g_texRectTVtx[1], uv1[0].u, uv1[1].v, uv2[0].u, uv2[1].v);
        RiceRender_SetVertexUV2f(&g_texRectTVtx[2], uv1[1].u, uv1[1].v, uv2[1].u, uv2[1].v);
        RiceRender_SetVertexUV2f(&g_texRectTVtx[3], uv1[1].u, uv1[0].v, uv2[1].u, uv2[0].v);
    }
    else
    {
        RiceRender_SetVertexUVf(&g_texRectTVtx[0], uv1[0].u, uv1[0].v);
        RiceRender_SetVertexUVf(&g_texRectTVtx[1], uv1[0].u, uv1[1].v);
        RiceRender_SetVertexUVf(&g_texRectTVtx[2], uv1[1].u, uv1[1].v);
        RiceRender_SetVertexUVf(&g_texRectTVtx[3], uv1[1].u, uv1[0].v);
    }

    rice_combiner.fog = false;
    RiceGL_ApplyRDPScissor(false);
    RiceGL_DrawTexRect();
    rice_combiner.fog = gRSP.bFogEnabled;

    RiceGL_ZBufferEnable(savedZBuffer);

    return true;
}

void RiceRender_SetTextureEnableAndScale(int dwTile, bool bEnable, float fScaleX, float fScaleY)
{
    gRSP.bTextureEnabled = bEnable;

    if (bEnable)
    {
        if (gRSP.curTile != (unsigned int)dwTile)
            gRDP.textureIsChanged = true;

        gRSP.curTile    = dwTile;
        gRSP.fTexScaleX = fScaleX;
        gRSP.fTexScaleY = fScaleY;

        if (fScaleX == 0 || fScaleY == 0)
        {
            gRSP.fTexScaleX = 1/32.0f;
            gRSP.fTexScaleY = 1/32.0f;
        }
    }
}

void RiceRender_SetViewport(int nLeft, int nTop, int nRight, int nBottom, int maxZ)
{
    static float MultX = 0, MultY = 0;

    if (status.bHandleN64RenderTexture)
        return;

    if (gRSP.nVPLeftN == nLeft && gRSP.nVPTopN == nTop &&
        gRSP.nVPRightN == nRight && gRSP.nVPBottomN == nBottom &&
        MultX == windowSetting.fMultX && MultY == windowSetting.fMultY)
        return;

    MultX = windowSetting.fMultX;
    MultY = windowSetting.fMultY;

    gRSP.maxZ = maxZ;
    gRSP.nVPLeftN = nLeft;
    gRSP.nVPTopN = nTop;
    gRSP.nVPRightN = nRight;
    gRSP.nVPBottomN = nBottom;
    gRSP.nVPWidthN = nRight - nLeft + 1;
    gRSP.nVPHeightN = nBottom - nTop + 1;

    RiceGL_UpdateClipRectangle();
    RiceGL_ViewportN64();
}

/* texture t's coordinates of the vertices halved about its offset */
static void RiceRender_HalveTexCoords(int t, float offX, float offY)
{
    uint32_t i;
    for (i = 0; i < gRSP.numVertices; i++)
    {
        g_vtxBuffer[i].tcord[t].u += offX;
        g_vtxBuffer[i].tcord[t].u /= 2;
        g_vtxBuffer[i].tcord[t].u -= offX;
        g_vtxBuffer[i].tcord[t].v += offY;
        g_vtxBuffer[i].tcord[t].v /= 2;
        g_vtxBuffer[i].tcord[t].v -= offY;
    }
}

bool RiceRender_DrawTriangles(void)
{
    static bool skipNext = false;
    bool fogOff;

    if (!status.bCIBufferIsRendered)
        RiceFB_ActiveTextureBuffer();

    if (status.bVIOriginIsUpdated == true && currentRomOptions.screenUpdateSetting == SCREEN_UPDATE_AT_1ST_PRIMITIVE)
    {
        status.bVIOriginIsUpdated = false;
        RiceGC_UpdateFrame();
    }

    /* Pilotwings 64 */
    if (options.enableHackForGames == HACK_FOR_PILOT_WINGS)
    {
        if (IsUsedAsDI(g_CI.dwAddr) && gRDP.otherMode.z_cmp+gRDP.otherMode.z_upd > 0)
        {
            TRACE0("Warning: using Flushtris to write Z-Buffer");
            gRSP.numVertices = 0;
            gRSP.maxVertexID = 0;
            skipNext = true;
            return true;
        }
        else if (skipNext)
        {
            skipNext = false;
            gRSP.numVertices = 0;
            gRSP.maxVertexID = 0;
            return true;
        }
    }

    if (status.bN64IsDrawingTextureBuffer && frameBufferOptions.bIgnore)
    {
        gRSP.numVertices = 0;
        gRSP.maxVertexID = 0;
        return true;
    }

    if (options.enableHackForGames == HACK_FOR_CONKER && bConkerHideShadow)
    {
        gRSP.numVertices = 0;
        gRSP.maxVertexID = 0;
        return true;
    }

    if (IsUsedAsDI(g_CI.dwAddr) && !status.bHandleN64RenderTexture)
        status.bFrameBufferIsDrawn = true;

    if (gRSP.numVertices == 0)
        return true;

    if (status.bHandleN64RenderTexture)
    {
        g_pRenderTextureInfo->maxUsedHeight = g_pRenderTextureInfo->N64Height;
        if (!status.bDirectWriteIntoRDRAM)
        {
            status.bFrameBufferIsDrawn = true;
            status.bFrameBufferDrawnByTriangles = true;
        }
    }

    /* fog off for the draw when the blender does not take it */
    fogOff = !gRDP.bFogEnableInBlender && gRSP.bFogEnabled;
    if (fogOff)
        rice_combiner.fog = false;

    /* the hacks' textures at half scale; texture 0 only when it is
       drawn with, to keep the thin black lines away */
    if ((gDP.tiles[gRSP.curTile].size == G_IM_SIZ_32b &&
             options.enableHackForGames == HACK_FOR_RUMBLE) ||
          (bHalfTxtScale && g_curRomInfo.bTextureScaleHack) ||
          (options.enableHackForGames == HACK_FOR_POLARISSNOCROSS &&
           gDP.tiles[7].format == G_IM_FMT_CI &&
           gDP.tiles[7].size == G_IM_SIZ_8b &&
           gDP.tiles[0].format == G_IM_FMT_CI &&
           gDP.tiles[0].size == G_IM_SIZ_8b &&
           gRSP.curTile == 0))
    {
        if (rice_combiner.tex0Enabled)
            RiceRender_HalveTexCoords(0, gRSP.tex0OffsetX, gRSP.tex0OffsetY);
        if (rice_combiner.tex1Enabled)
            RiceRender_HalveTexCoords(1, gRSP.tex1OffsetX, gRSP.tex1OffsetY);
    }

    if (status.bHandleN64RenderTexture && g_pRenderTextureInfo->CI_Info.dwSize == G_IM_SIZ_8b)
        RiceGL_ZBufferEnable(false);

    RiceGL_ApplyScissorWithClipRatio(false);

    if (g_curRomInfo.bZHack)
        HackZAll();

    RiceGL_ApplyZBias(rice_render.zBias);
    RiceGL_DrawTris();
    g_clippedVtxCount = 0;

    gRSP.numVertices = 0;
    gRSP.maxVertexID = 0;

    if (fogOff)
        rice_combiner.fog = true;

    return true;
}

void RiceRender_SetClipRatio(uint32_t type, uint32_t w1)
{
   bool modified = false;
   switch (type)
   {
      case G_MWO_CLIP_RNX:
         if (gRSP.clip_ratio_negx != (short)w1)
         {
            gRSP.clip_ratio_negx = (short)w1;
            modified = true;
         }
         break;
      case G_MWO_CLIP_RNY:
         if (gRSP.clip_ratio_negy != (short)w1)
         {
            gRSP.clip_ratio_negy = (short)w1;
            modified = true;
         }
         break;
      case G_MWO_CLIP_RPX:
         if (gRSP.clip_ratio_posx != -(short)w1)
         {
            gRSP.clip_ratio_posx = -(short)w1;
            modified = true;
         }
         break;
      case G_MWO_CLIP_RPY:
         if (gRSP.clip_ratio_posy != -(short)w1)
         {
            gRSP.clip_ratio_posy = -(short)w1;
            modified = true;
         }
         break;
   }

   if (modified)
      RiceGL_UpdateClipRectangle();
}
