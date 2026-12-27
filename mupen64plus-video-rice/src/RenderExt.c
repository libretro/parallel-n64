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

#include <stdint.h>

#include "osal_opengl.h"

#include "Config.h"
#include "Debugger.h"
#include "FrameBuffer.h"
#include "OGLBlender.h"
#include "RenderBase.h"
#include "RiceCombiner.h"
#include "RiceGLDraw.h"
#include "RiceGLState.h"
#include "RiceVk.h"
#include "RiceGLTex.h"
#include "RiceRender.h"
#include "RSP_Parser.h"
#include "RSP_S2DEX.h"
#include "TextureManager.h"
#include "Video.h"

#include "../../Graphics/RDP/rdp_texrect.h"
#include "../../Graphics/RSP/gSP_state.h"
#include "../../Graphics/RSP/rsp_s2dex.h"

/* the sprites and backgrounds: each its texture loaded, then drawn */

/* a draw into the N64's render texture */
static void RiceRender_RenderTextureDrawn(void)
{
    if( status.bHandleN64RenderTexture )
    {
        g_pRenderTextureInfo->maxUsedHeight = g_pRenderTextureInfo->N64Height;
        if( !status.bDirectWriteIntoRDRAM )
        {
            status.bFrameBufferIsDrawn = true;
            status.bFrameBufferDrawnByTriangles = true;
        }
    }
}

/* a sprite drawn into the colour image */
static void RiceRender_SpriteDrawn(void)
{
    if( !status.bCIBufferIsRendered )
        RiceFB_ActiveTextureBuffer();
    RiceRender_RenderTextureDrawn();
}

/* the texture, with RDRAM from its address on */
static TxtrCacheEntry *RiceRender_LoadRDRAM(TxtrInfo *gti)
{
    gti->HeightToLoad = gti->HeightToCreate;
    gti->WidthToLoad = gti->WidthToCreate;
    gti->pPhysicalAddress = (uint8_t*)gfx_info.RDRAM + gti->Address;
    gti->tileNo = -1;
    return TextureManager_GetTexture(gti, false, true, false);
}

void RiceRender_DrawFrameBufferVI(void)
{
    uint32_t VIwidth = *gfx_info.VI_WIDTH_REG;
    TxtrCacheEntry *pEntry;
    CTexture *pTexture;
    TxtrInfo gti;

    gti.clampS = gti.clampT = 0;
    gti.maskS = gti.maskT = gti.mirrorS = gti.mirrorT = 0;
    gti.TLutFmt = TLUT_FMT_RGBA16;
    gti.bSwapped    = false;
    gti.Palette = 0;
    gti.PalAddress = (uint8_t *) &g_wRDPTlut[0];
    gti.LeftToLoad  = 0;
    gti.TopToLoad   = 0;

    if( *gfx_info.VI_ORIGIN_REG > VIwidth*2 )
    {
        gti.Format  = 0;
        gti.Size    = 2;

        gti.Address = (*gfx_info.VI_ORIGIN_REG & (g_dwRamSize-1) ) - VIwidth*2;

        gti.WidthToCreate   = windowSetting.uViWidth;
        gti.HeightToCreate  = windowSetting.uViHeight;

        if( gti.WidthToCreate == 0 || gti.HeightToCreate == 0 )
            goto draw;

        gti.Pitch   = VIwidth << gti.Size >> 1;
    }
    else
    {
        gti.Format  = g_CI.dwFormat;
        gti.Size    = g_CI.dwSize;

        gti.Address = RSPSegmentAddr(g_CI.dwAddr);

        gti.WidthToCreate       = g_CI.dwWidth;
        gti.HeightToCreate      = g_CI.dwWidth*3/4;

        if( gti.Size == G_IM_SIZ_4b )
            gti.Pitch = g_CI.dwWidth >> 1;
        else
            gti.Pitch = g_CI.dwWidth << (gti.Size-1);
    }

    if( gti.Address + gti.Pitch*gti.HeightToCreate <= g_dwRamSize )
    {
        pEntry = RiceRender_LoadRDRAM(&gti);
        if( pEntry )
            RiceRender_SetCurrentTexture( 0, pEntry->pTexture, pEntry->ti.WidthToCreate, pEntry->ti.HeightToCreate, pEntry);
    }

draw:
    RiceCombiner_InitSimpleTextureDraw(0);

    RiceGL_ZBufferEnable(false);
    RiceGL_SetZUpdate(false);
    rice_combiner.alphaTest = false;

    rice_render.blender->ops->Disable(rice_render.blender);

    /* the whole frame buffer */
    pTexture = g_textures[0].m_pCTexture;
    if( pTexture )
        RiceRender_DrawSimple2DTexture(0, 0, windowSetting.uViWidth, windowSetting.uViHeight,
            0, 0, 1/pTexture->m_fXScale, 1/pTexture->m_fYScale, 0xFFFFFFFF, 0xFFFFFFFF, 0, 1);

    TXTRBUF_OR_CI_DUMP(TRACE0("Draw Frame Buffer Img"));
}

void RiceRender_DrawSprite2D(Sprite2DInfo *info)
{
    TxtrInfo gti;
    uint8_t *rdram_u8 = (uint8_t*)gfx_info.RDRAM;
    int x0, y0, x1, y1;
    float t0, s0, t1, s1;
    float depth;

    RiceRender_SpriteDrawn();

    gti.Format  = info->spritePtr->SourceImageType;
    gti.Size    = info->spritePtr->SourceImageBitSize;

    gti.Address = RSPSegmentAddr(info->spritePtr->SourceImagePointer);
    gti.Palette = 0;
    gti.PalAddress = (uint8_t *) (rdram_u8 + RSPSegmentAddr(info->spritePtr->TlutPointer));

    if( options.enableHackForGames == HACK_FOR_NITRO )
    {
        gti.WidthToCreate   = (uint32_t)(info->spritePtr->SubImageWidth/info->scaleX);
        gti.HeightToCreate  = (uint32_t)(info->spritePtr->SubImageHeight/info->scaleY);
        gti.LeftToLoad      = (uint32_t)(info->spritePtr->SourceImageOffsetS/info->scaleX);
        gti.TopToLoad       = (uint32_t)(info->spritePtr->SourceImageOffsetT/info->scaleY);
        gti.Pitch   = info->spritePtr->Stride << gti.Size >> 1;
        gti.Pitch   = (uint32_t)(gti.Pitch*info->scaleY);
    }
    else
    {
        gti.WidthToCreate   = info->spritePtr->SubImageWidth;
        gti.HeightToCreate  = info->spritePtr->SubImageHeight;
        gti.LeftToLoad      = info->spritePtr->SourceImageOffsetS;
        gti.TopToLoad       = info->spritePtr->SourceImageOffsetT;
        gti.Pitch   = info->spritePtr->Stride << gti.Size >> 1;
    }

    /* SubImageWidth/Height are signed shorts and, in the HACK_FOR_NITRO
     * path, are divided by a scale factor before being cast to unsigned.
     * A degenerate sprite (e.g. Wipeout 64's exploding-car effect, which
     * emits a SubImageWidth that works out to -2) would wrap to a huge
     * width/height here and then be walked as a buffer extent by
     * CalculateRDRAMCRC/CalculateMaxCI/the decompressor, reading far off
     * the end of RDRAM and crashing. Reject non-positive dimensions. */
    if( (int)gti.WidthToCreate <= 0 || (int)gti.HeightToCreate <= 0 )
    {
        TRACE0("Skip Sprite image, degenerate dimensions");
    }
    else if( gti.Address + gti.Pitch*gti.HeightToCreate > g_dwRamSize )
    {
        TRACE0("Skip Sprite image decompress, memory out of bound");
    }
    else
    {
        gti.TLutFmt     = TLUT_FMT_RGBA16;
        gti.bSwapped    = false;
        RiceRender_SetCurrentTextureEntry(0, RiceRender_LoadRDRAM(&gti));
    }

    info->scaleX = 1/info->scaleX;
    info->scaleY = 1/info->scaleY;

    if( info->flipX )
    {
        x0 = info->px + (int)(info->spritePtr->SubImageWidth*info->scaleX);
        x1 = info->px;
    }
    else
    {
        x0 = info->px;
        x1 = info->px + (int)(info->spritePtr->SubImageWidth*info->scaleX);
    }

    if( info->flipY )
    {
        y0 = info->py + (int)(info->spritePtr->SubImageHeight*info->scaleY);
        y1 = info->py;
    }
    else
    {
        y0 = info->py;
        y1 = info->py + (int)(info->spritePtr->SubImageHeight*info->scaleY);
    }

    t0 = s0 = 0;
    if( options.enableHackForGames == HACK_FOR_NITRO )
    {
        t1 = info->spritePtr->SubImageWidth*info->scaleX/g_textures[0].m_fTexWidth;
        s1 = info->spritePtr->SubImageHeight*info->scaleY/g_textures[0].m_fTexHeight;
    }
    else
    {
        t1 = info->spritePtr->SubImageWidth/g_textures[0].m_fTexWidth;
        s1 = info->spritePtr->SubImageHeight/g_textures[0].m_fTexHeight;
    }

    RiceRender_SetCombinerAndBlender();
    RiceGLTex_SetUFlag(TEXTURE_UV_FLAG_CLAMP, 0);
    RiceGLTex_SetVFlag(TEXTURE_UV_FLAG_CLAMP, 0);

    depth = ( gRDP.otherMode.depth_source == 1 ) ? gRDP.fPrimitiveDepth : 0;
    RiceRender_DrawSimple2DTexture((float)x0, (float)y0, (float)x1, (float)y1, t0, s0, t1, s1, 0, 0xffffffff, depth, 1.0f);
}

/* with rotation */
/* An object along one of its axes (rsp_s2dex.h), and @tile's coordinates there */
static void RiceRender_ObjectAxis(struct rsp_s2dex_axis *axis, enum rsp_s2dex_object kind, const uObjSprite *sprite,
      uint32_t tile, bool t, float *ul, float *lr)
{
    const float size  = t ? g_textures[tile].m_fTexHeight : g_textures[tile].m_fTexWidth;
    const float scale = t ? windowSetting.fMultY : windowSetting.fMultX;
    float start;

    if (t)
        rsp_s2dex_axis(axis, kind, gSP.objRendermode, sprite->objY/4.0f, sprite->scaleH/1024.0f, sprite->imageH/32.0f,
              sprite->imageFlags & 0x10, gObjMtxReal.Y, gObjMtxReal.BaseScaleY);
    else
        rsp_s2dex_axis(axis, kind, gSP.objRendermode, sprite->objX/4.0f, sprite->scaleW/1024.0f, sprite->imageW/32.0f,
              sprite->imageFlags & 0x01, gObjMtxReal.X, gObjMtxReal.BaseScaleX);
    start = rice_render.filter == FILTER_POINT || gRDP.otherMode.cycle_type == G_CYC_COPY
          ? rdp_texrect_start(axis->first, axis->step, scale) : rdp_texrect_start_filtered(axis->first, axis->step, scale);
    *ul = start / size;
    *lr = (start + (axis->to - axis->from) * axis->step) / size;
}

void RiceRender_DrawSpriteR(const uObjSprite *sprite, uint32_t tile)
{
    struct rsp_s2dex_axis ax, ay;
    float depth, u[2], v[2];
    const float X = rsp_s2dex_place(gSP.objRendermode, gObjMtxReal.X);
    const float Y = rsp_s2dex_place(gSP.objRendermode, gObjMtxReal.Y);
    int i;

    RiceRender_SpriteDrawn();
    RiceRender_SetCombinerAndBlender();

    depth = 0.0;
    if (gRDP.otherMode.depth_source==1)
        depth = gRDP.fPrimitiveDepth;

    RiceRender_ObjectAxis(&ax, RSP_S2DEX_SPRITE, sprite, tile, false, &u[0], &u[1]);
    RiceRender_ObjectAxis(&ay, RSP_S2DEX_SPRITE, sprite, tile, true,  &v[0], &v[1]);

    /* round it */
    for (i = 0; i < 4; i++)
    {
        const int right = i == 1 || i == 2, low = i >= 2;
        const float x = right ? ax.to : ax.from;
        const float y = low   ? ay.to : ay.from;

        g_texRectTVtx[i].x = (gObjMtxReal.A*x + gObjMtxReal.B*y + X)*windowSetting.fMultX;
        g_texRectTVtx[i].y = (gObjMtxReal.C*x + gObjMtxReal.D*y + Y)*windowSetting.fMultY;
        g_texRectTVtx[i].tcord[0].u = u[right];
        g_texRectTVtx[i].tcord[0].v = v[low];
    }

    for (i = 0; i < 4; i++)
    {
        g_texRectTVtx[i].z = depth;
        g_texRectTVtx[i].rhw = 1;
        g_texRectTVtx[i].dcDiffuse = 0xffffffff;
        g_texRectTVtx[i].dcSpecular = 0xffffffff;
    }

    RiceGL_DrawSpriteR(gRDP.fvPrimitiveColor);
}

void RiceRender_ObjBGCopy(uObjBg *info)
{
    TxtrInfo gti;
    uint32_t frameH, frameW, imageH, imageW;
    float x0, y0, x1, y1, s0, t0, texwidth, texheight;
    float u0, v0, maxu, maxv, x2, y2, u1, v1, depth;
    float texW, texH;
    COLOR speColor = 0;
    COLOR difColor = 0xffffffff;

    /* the texture */
    gti.Format      = info->imageFmt;
    gti.Size        = info->imageSiz;
    gti.Address     = RSPSegmentAddr(info->imagePtr);
    gti.LeftToLoad  = 0;
    gti.TopToLoad   = 0;
    gti.Palette     = info->imagePal;

    gti.PalAddress  = (uint8_t *) &g_wRDPTlut[0];
    gti.bSwapped    = false;
    gti.TLutFmt     = TLUT_FMT_RGBA16;

    gti.WidthToCreate   = info->imageW/4;
    gti.HeightToCreate  = info->imageH/4;

    if( options.bEnableHacks )
    {
        if( g_CI.dwWidth == 0x200 && gti.Format == g_CI.dwFormat && gti.Size == g_CI.dwSize &&
            gti.WidthToCreate == 0x200 )
        {
            /* Hack for RE2 */
            uint32_t w = *gfx_info.VI_WIDTH_REG & 0xFFF;
            gti.HeightToCreate = (gti.WidthToCreate*gti.HeightToCreate)/w;
            gti.WidthToCreate = w;
        }
    }

    gti.Pitch   = gti.WidthToCreate << gti.Size >> 1;
    gti.Pitch   = (gti.Pitch>>3)<<3;    /* Align to 8 bytes */

    if( gti.Address + gti.Pitch*gti.HeightToCreate > g_dwRamSize )
    {
        TRACE0("Skip BG copy loading, memory out of bound");
    }
    else
        RiceRender_SetCurrentTextureEntry(0, RiceRender_LoadRDRAM(&gti));

    /* the draw */
    RiceRender_SpriteDrawn();
    RiceRender_SetCombinerAndBlender();

    frameH = info->frameH;
    frameW = info->frameW;
    imageH = info->imageH;
    imageW = info->imageW;

    if( options.bEnableHacks )
    {
        if( g_CI.dwWidth == 0x200 && info->imageFmt == g_CI.dwFormat && info->imageSiz == g_CI.dwSize &&
            frameW == 0x800 )
        {
            /* Hack for RE2 */
            uint32_t width = *gfx_info.VI_WIDTH_REG & 0xFFF;
            imageH = frameH = (frameW/4*frameH/4)/width*4;
            imageW = frameW = width*4;
        }
    }

    texW = g_textures[0].m_fTexWidth;
    texH = g_textures[0].m_fTexHeight;

    x0 = info->frameX / 4.0f;
    y0 = info->frameY / 4.0f;
    x1 = frameW / 4.0f + x0;
    y1 = frameH / 4.0f + y0;

    s0 = info->imageX / 32.0f;
    t0 = info->imageY / 32.0f;

    texwidth = imageW/4.0f;
    texheight = imageH/4.0f;

    u0 = s0/texW;
    v0 = t0/texH;
    maxu = texwidth/texW;
    maxv = texheight/texH;

    x2 = x0 + (texwidth-s0);
    y2 = y0 + (texheight-t0);
    u1 = (x1-x2)/texW;
    v1 = (y1-y2)/texH;

    depth = (gRDP.otherMode.depth_source == 1 ? gRDP.fPrimitiveDepth : 0.0f);

    if( options.enableHackForGames == HACK_FOR_COMMANDCONQUER )
    {
        float s1 = (x1-x0) + s0;
        float t1 = (y1-y0) + t0;
        RiceRender_DrawSimple2DTexture(x0, y0, x1, y1, u0, v0,
            s1/texW, t1/texH, difColor, speColor, depth, 1);
    }
    else if( x2 >= x1 )
    {
        float s1 = (x1-x0) + s0;
        if( y2 >= y1 )
        {
            float t1 = (y1-y0) + t0;
            RiceRender_DrawSimple2DTexture(x0, y0, x1, y1, u0, v0,
                s1/texW, t1/texH, difColor, speColor, depth, 1);
        }
        else
        {
            RiceRender_DrawSimple2DTexture(x0, y0, x1, y2, u0, v0,
                s1/texW, maxv, difColor, speColor, depth, 1);
            RiceRender_DrawSimple2DTexture(x0, y2, x1, y1, u0, 0,
                s1/texW, v1, difColor, speColor, depth, 1);
        }
    }
    else
    {
        if( y2 >= y1 )
        {
            float t1 = (y1-y0) + t0;
            RiceRender_DrawSimple2DTexture(x0, y0, x2, y1, u0, v0,
                maxu, t1/texH, difColor, speColor, depth, 1);
            RiceRender_DrawSimple2DTexture(x2, y0, x1, y1, 0, v0,
                u1, t1/texH, difColor, speColor, depth, 1);
        }
        else
        {
            RiceRender_DrawSimple2DTexture(x0, y0, x2, y2, u0, v0, maxu, maxv, difColor, speColor, depth, 1);
            RiceRender_DrawSimple2DTexture(x2, y0, x1, y2, 0, v0, u1, maxv, difColor, speColor, depth, 1);
            RiceRender_DrawSimple2DTexture(x0, y2, x2, y1, u0, 0, maxu, v1, difColor, speColor, depth, 1);
            RiceRender_DrawSimple2DTexture(x2, y2, x1, y1, 0, 0, u1, v1, difColor, speColor, depth, 1);
        }
    }
}

/* without rotation */
void RiceRender_ObjBG1CYC(uObjScaleBg *bg)
{
    TxtrInfo gti;
    uint32_t imageWidth = bg->imageW/4;
    uint32_t imageHeight = bg->imageH/4;
    float depth, x0, y0, x1, y1, s0, t0, scaleX, scaleY, texwidth, texheight;
    float u0, v0, maxu, maxv, x2, y2, u1, v1, texW, texH;
    COLOR speColor = 0;
    COLOR difColor = 0xffffffff;

    /* the texture */
    gti.Format = bg->imageFmt;
    gti.Size   = bg->imageSiz;

    gti.Address = RSPSegmentAddr(bg->imagePtr);

    gti.LeftToLoad     = 0;
    gti.TopToLoad      = 0;

    gti.WidthToCreate  = imageWidth;
    gti.HeightToCreate = imageHeight;

    gti.clampS = gti.clampT = 1;
    gti.maskS = gti.maskT = 0;

    gti.Palette     = bg->imagePal;
    gti.PalAddress  = (uint8_t *) &g_wRDPTlut[0];

    gti.Pitch   = imageWidth << gti.Size >> 1;
    gti.Pitch   = (gti.Pitch>>3)<<3;    /* Align to 8 bytes */

    if( gti.Address + gti.Pitch*gti.HeightToCreate > g_dwRamSize )
    {
        TRACE0("Skip BG 1CYC loading, memory out of bound");
    }
    else
    {
        gti.TLutFmt = TLUT_FMT_RGBA16;
        gti.bSwapped = false;
        RiceRender_SetCurrentTextureEntry(0, RiceRender_LoadRDRAM(&gti));
    }

    /* the draw */
    if( !status.bCIBufferIsRendered )
        RiceFB_ActiveTextureBuffer();

    if( g_curRomInfo.bDisableObjBG )
        return;

    RiceRender_RenderTextureDrawn();
    RiceRender_SetCombinerAndBlender();

    depth = (gRDP.otherMode.depth_source == 1 ? gRDP.fPrimitiveDepth : 0.0f);

    texW = g_textures[0].m_fTexWidth;
    texH = g_textures[0].m_fTexHeight;

    x0 = bg->frameX / 4.0f;
    y0 = bg->frameY / 4.0f;
    x1 = bg->frameW / 4.0f + x0;
    y1 = bg->frameH / 4.0f + y0;

    s0 = bg->imageX / 32.0f;
    t0 = bg->imageY / 32.0f;

    scaleX = bg->scaleW/1024.0f;
    scaleY = bg->scaleH/1024.0f;

    texwidth = bg->imageW/4.0f;
    texheight = bg->imageH/4.0f;

    u0 = s0/texW;
    v0 = t0/texH;
    maxu = texwidth/texW;
    maxv = texheight/texH;

    x2 = x0 + (texwidth-s0)/scaleX;
    y2 = y0 + (texheight-t0)/scaleY;
    u1 = (x1-x2)*scaleX/texW;
    v1 = (y1-y2)*scaleY/texH;

    rice_combiner.alphaTest = false;

    /* the image goes on from its other edge */
    if( x2 >= x1 )
    {
        float s1 = (x1-x0)*scaleX + s0;
        if( y2 >= y1 )
        {
            float t1 = (y1-y0)*scaleY + t0;
            RiceRender_DrawSimple2DTexture(x0, y0, x1, y1, u0, v0,
                s1/texW, t1/texH, difColor, speColor, depth, 1);
        }
        else
        {
            RiceRender_DrawSimple2DTexture(x0, y0, x1, y2, u0, v0,
                s1/texW, maxv, difColor, speColor, depth, 1);
            RiceRender_DrawSimple2DTexture(x0, y2, x1, y1, u0, 0,
                s1/texW, v1, difColor, speColor, depth, 1);
        }
    }
    else
    {
        if( y2 >= y1 )
        {
            float t1 = (y1-y0)*scaleY + t0;
            RiceRender_DrawSimple2DTexture(x0, y0, x2, y1, u0, v0,
                maxu, t1/texH, difColor, speColor, depth, 1);
            RiceRender_DrawSimple2DTexture(x2, y0, x1, y1, 0, v0,
                u1, t1/texH, difColor, speColor, depth, 1);
        }
        else
        {
            RiceRender_DrawSimple2DTexture(x0, y0, x2, y2, u0, v0, maxu, maxv, difColor, speColor, depth, 1);
            RiceRender_DrawSimple2DTexture(x2, y0, x1, y2, 0, v0, u1, maxv, difColor, speColor, depth, 1);
            RiceRender_DrawSimple2DTexture(x0, y2, x2, y1, u0, 0, maxu, v1, difColor, speColor, depth, 1);
            RiceRender_DrawSimple2DTexture(x2, y2, x1, y1, 0, 0, u1, v1, difColor, speColor, depth, 1);
        }
    }
}

/* without rotation */
void RiceRender_DrawSprite(const uObjSprite *sprite, bool rectR)
{
    const enum rsp_s2dex_object kind = rectR ? RSP_S2DEX_RECTANGLE_R : RSP_S2DEX_RECTANGLE;
    struct rsp_s2dex_axis ax, ay;
    float u0, u1, v0, v1, depth;
    GLint iClampS, iClampT;

    RiceRender_SpriteDrawn();
    RiceRender_SetCombinerAndBlender();

    RiceRender_ObjectAxis(&ax, kind, sprite, 0, false, &u0, &u1);
    RiceRender_ObjectAxis(&ay, kind, sprite, 0, true,  &v0, &v1);
    if( g_curRomInfo.bIncTexRectEdge ) /* a texel more */
    {
        ax.to += 1.0f / (ax.step < 0.0f ? -ax.step : ax.step);
        ay.to += 1.0f / (ay.step < 0.0f ? -ay.step : ay.step);
    }

    /* save the current clamp type */
    RGL_GetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, &iClampS);
    RGL_GetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, &iClampT);
    /* force clamp type to CLAMP_EDGE (experiments show sometimes this is set to hex 0x2901 - invalid value) */
    RGL_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    RGL_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    /* draw the 2D sprite as 2 triangles */
    depth = (gRDP.otherMode.depth_source == 1 ? gRDP.fPrimitiveDepth : 0.0f);
    RiceRender_DrawSimple2DTexture(ax.from, ay.from, ax.to, ay.to, u0, v0, u1, v1, 0xffffffff, 0, depth, 1);
    /* return clamp type to original setting */
    RGL_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, iClampS);
    RGL_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, iClampT);
}
