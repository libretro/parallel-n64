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
/* The S2DEX microcode (Yoshi's Story uses it). C89. */
#include <stdint.h>

#include "Config.h"
#include "Debugger.h"
#include "RenderBase.h"
#include "RSP_Parser.h"
#include "RSP_S2DEX.h"
#include "Timing.h"
#include "Video.h"

#include "../../Graphics/GBI.h"
#include "../../Graphics/RSP/gSP_state.h"
#include "../../Graphics/RSP/RSP_state.h"
#include "../../Graphics/RSP/rsp_s2dex.h"

uObjMtxReal gObjMtxReal = {1, 0, 0, 1, 0, 0, 0, 0};

uint32_t g_TxtLoadBy = CMD_LOADBLOCK;

/* Yoshi's Story uses this - 0x02 */
void RSP_S2DEX_BG_COPY(Gfx *gfx)
{
    uint8_t *rdram_u8 = (uint8_t*)gfx_info.RDRAM;
    uint32_t dwAddr;

    SP_Timing(DP_Minimal16);
    DP_Timing(DP_Minimal16);

    dwAddr = RSPSegmentAddr((gfx->words.w1));
    if (dwAddr + sizeof(uObjBg) > g_dwRamSize)
        return;
    RiceRender_ObjBGCopy((uObjBg*)(rdram_u8 + dwAddr));
}

void RSP_S2DEX_OBJ_RENDERMODE(Gfx *gfx)
{
    (void)gfx;
}

/* Yoshi's Story uses this - 0xb1 */
void RSP_S2DEX_OBJ_RENDERMODE_2(Gfx *gfx)
{
    if( ((gfx->words.w0)&0xFFFFFF) != 0 || ((gfx->words.w1)&0xFFFFFF00) != 0 )
    {
        /* This is a TRI2 cmd */
        RSP_GBI1_Tri2(gfx);
        return;
    }

    RSP_S2DEX_OBJ_RENDERMODE(gfx);
}

/* Yoshi's Story uses this - 0x01 */
void RSP_S2DEX_BG_1CYC(Gfx *gfx)
{
    uint8_t *rdram_u8 = (uint8_t*)gfx_info.RDRAM;
    uint32_t dwAddr;

    SP_Timing(DP_Minimal16);
    DP_Timing(DP_Minimal16);

    dwAddr = RSPSegmentAddr((gfx->words.w1));
    if (dwAddr + sizeof(uObjScaleBg) > g_dwRamSize)
        return;
    RiceRender_ObjBG1CYC((uObjScaleBg *)(rdram_u8 + dwAddr));
}

void RSP_S2DEX_BG_1CYC_2(Gfx *gfx)
{
    if( ((gfx->words.w0)&0x00FFFFFF) != 0 )
    {
        RSP_GBI0_Mtx(gfx);
        return;
    }

    RSP_S2DEX_BG_1CYC(gfx);
}

/* One of the commands the microcode sends the RDP */
static void s2dex_rdp(void (*command)(Gfx *), uint32_t w0, uint32_t w1)
{
    Gfx gfx;
    gfx.words.w0 = w0;
    gfx.words.w1 = w1;
    command(&gfx);
}

/* RDRAM from @segment's address on, @bytes of it (NULL: it has not as many) */
static const void *s2dex_data(uint32_t segment, uint32_t bytes)
{
    const uint32_t addr = RSPSegmentAddr(segment) & (g_dwRamSize - 1) & ~7u;
    return addr + bytes <= g_dwRamSize ? (const uint8_t*)gfx_info.RDRAM + addr : NULL;
}

/* An object's texture into TMEM by tile 7, or its palette, if it is not there
 * already (rsp_s2dex.h): as the RDP is told to */
static void s2dex_load(const uObjTxtr *txtr)
{
    const uint32_t tile = RDP_TXT_LOADTILE << 24;
    /* (of 16 bits, less one) */
    const uint32_t size = txtr->block.tsize & 0xfff;
    const uint32_t tmem = txtr->block.tmem & 0x1ff;

    if (rsp_s2dex_done(gSP.status, txtr->block.sid, txtr->block.flag, txtr->block.mask))
        return;

    switch (txtr->block.type)
    {
        case S2DEX_OBJLT_TLUT:
            s2dex_rdp(DLParser_SetTImg, 0xfd100000 | size, txtr->tlut.image);
            s2dex_rdp(DLParser_SetTile, 0xf5000000 | tmem, tile);
            s2dex_rdp(DLParser_LoadTLut, 0xf0000000, tile | (size & 0x3ff) << 14);
            break;
        case S2DEX_OBJLT_TXTRBLOCK: /* (a size in TMEM's words) */
            s2dex_rdp(DLParser_SetTImg, 0xfd100000 | size, txtr->block.image);
            s2dex_rdp(DLParser_SetTile, 0xf5100000 | tmem, tile);
            s2dex_rdp(DLParser_LoadBlock, 0xf3000000, tile | ((size << 2 | 3) & 0xfff) << 12 | (txtr->block.tline & 0xfff));
            break;
        case S2DEX_OBJLT_TXTRTILE:
            s2dex_rdp(DLParser_SetTImg, 0xfd100000 | size, txtr->tile.image);
            s2dex_rdp(DLParser_SetTile, 0xf5100000 | (((size + 1) >> 2) & 0x1ff) << 9 | tmem, tile);
            s2dex_rdp(DLParser_LoadTile, 0xf4000000, tile | (size << 2 & 0xfff) << 12 | (txtr->tile.theight & 0xfff));
            break;
        default:
            break;
    }
}

/* A sprite drawn from tile 0, which is set to it */
static void s2dex_draw(const uObjSprite *sprite, void (*draw)(const uObjSprite *))
{
    const uint32_t tile  = gRSP.curTile;
    const uint32_t clamp = 2 << 18 | 2 << 8;
    const uint32_t w     = sprite->imageW >> 5;
    const uint32_t h     = sprite->imageH >> 5;

    s2dex_rdp(DLParser_SetTile, 0xf5000000 | (uint32_t)(sprite->imageFmt & 7) << 21 | (uint32_t)(sprite->imageSiz & 3) << 19
          | (uint32_t)(sprite->imageStride & 0x1ff) << 9 | (sprite->imageAdrs & 0x1ff),
          (uint32_t)(sprite->imagePal & 15) << 20 | clamp);
    s2dex_rdp(DLParser_SetTileSize, 0xf2000000, ((w ? w - 1 : 0) << 2 & 0xfff) << 12 | ((h ? h - 1 : 0) << 2 & 0xfff));

    ForceMainTextureIndex(0);
    PrepareTextures();
    draw(sprite);
    ForceMainTextureIndex(tile);
}

static void s2dex_sprite(const uObjSprite *sprite)
{
    RiceRender_DrawSpriteR(sprite, 0, sprite->imageW / 32, sprite->imageH / 32);
}

static void s2dex_rectangle(const uObjSprite *sprite)
{
    RiceRender_DrawSprite(sprite, false);
}

static void s2dex_rectangle_r(const uObjSprite *sprite)
{
    RiceRender_DrawSprite(sprite, true);
}

/* A sprite, or one behind its texture */
static void s2dex_object(Gfx *gfx, bool loads, void (*draw)(const uObjSprite *))
{
    const uint8_t *data = (const uint8_t*)s2dex_data(gfx->words.w1,
          (loads ? sizeof(uObjTxtr) : 0) + sizeof(uObjSprite));

    if (!data)
        return;
    if (loads)
    {
        s2dex_load((const uObjTxtr*)data);
        data += sizeof(uObjTxtr);
    }
    s2dex_draw((const uObjSprite*)data, draw);
}

/* Yoshi's Story uses this - 0x03 */
void RSP_S2DEX_OBJ_RECTANGLE(Gfx *gfx)
{
    s2dex_object(gfx, false, s2dex_rectangle);
}

/* Yoshi's Story uses this - 0x04 */
void RSP_S2DEX_OBJ_SPRITE(Gfx *gfx)
{
    s2dex_object(gfx, false, s2dex_sprite);
}

/* Yoshi's Story uses this - 0xb2 */
void RSP_S2DEX_OBJ_RECTANGLE_R(Gfx *gfx)
{
    s2dex_object(gfx, false, s2dex_rectangle_r);
}

void RSP_S2DEX_SPObjLoadTxtr(Gfx *gfx)
{
    const uObjTxtr *txtr = (const uObjTxtr*)s2dex_data(gfx->words.w1, sizeof(uObjTxtr));
    if (txtr)
        s2dex_load(txtr);
}

/* Yoshi's Story uses this - 0xc2 */
void RSP_S2DEX_SPObjLoadTxSprite(Gfx *gfx)
{
    s2dex_object(gfx, true, s2dex_sprite);
}

/* Yoshi's Story uses this - 0xc3 */
void RSP_S2DEX_SPObjLoadTxRect(Gfx *gfx)
{
    s2dex_object(gfx, true, s2dex_rectangle);
}

/* Yoshi's Story uses this - 0xc4 */
void RSP_S2DEX_SPObjLoadTxRectR(Gfx *gfx)
{
    s2dex_object(gfx, true, s2dex_rectangle_r);
}

/* 0xe4: a texture rectangle, or the first half of a list run where it is not
 * done already (rsp_s2dex.h), whose second is taken here too */
static void s2dex_half_0(Gfx *gfx, bool gbi2)
{
    const uint32_t pc    = __RSP.PC[__RSP.PCi];       /* the next instruction */
    const uint32_t *next = (const uint32_t*)((const uint8_t*)gfx_info.RDRAM + pc);

    if (pc + 8 > g_dwRamSize)
        return;
    if (rsp_s2dex_selects(next[0], gbi2))
    {
        const uint32_t how  = next[0];
        const uint32_t list = rsp_s2dex_select(gSP.status, gfx->words.w0, gfx->words.w1, how, next[1]);

        __RSP.PC[__RSP.PCi] += 8;
        if (list)
            s2dex_rdp(RSP_GBI0_DL, how, list);
    }
    else if (gbi2 || (next[0] >> 24) == 0xB4)         /* Pokemon Puzzle League */
        DLParser_TexRect(gfx);
}

/* Yoshi's Story uses this */
void RSP_S2DEX_RDPHALF_0(Gfx *gfx)
{
    s2dex_half_0(gfx, false);
}

void RSP_S2DEX2_RDPHALF_0(Gfx *gfx)
{
    s2dex_half_0(gfx, true);
}

/* (without its first) */
void RSP_S2DEX_SELECT_DL(Gfx *gfx)
{
    (void)gfx;
}

void RSP_S2DEX_MoveWord(Gfx *gfx)
{
    if (gfx->gbi0moveword.type == RSP_S2DEX_GENSTAT)
        rsp_s2dex_set_status(gSP.status, gfx->gbi0moveword.offset, gfx->gbi0moveword.value);
    else
        RSP_GBI1_MoveWord(gfx);
}

void RSP_S2DEX2_MoveWord(Gfx *gfx)
{
    if (gfx->gbi2moveword.type == RSP_S2DEX_GENSTAT)
        rsp_s2dex_set_status(gSP.status, gfx->gbi2moveword.offset, gfx->gbi2moveword.value);
    else
        RSP_GBI2_MoveWord(gfx);
}

/* Yoshi's Story uses this - 0x05 */
void RSP_S2DEX_OBJ_MOVEMEM(Gfx *gfx)
{
    const uint32_t dwCommand = ((gfx->words.w0)>>16)&0xFF;
    const uint32_t dwLength  = ((gfx->words.w0))    &0xFFFF;

    if( dwLength == 0 && dwCommand == 23 )
    {
        const uObjMtx *mtx = (const uObjMtx*)s2dex_data(gfx->words.w1, sizeof(uObjMtx));
        if (!mtx)
            return;
        gObjMtxReal.A = mtx->A/65536.0f;
        gObjMtxReal.B = mtx->B/65536.0f;
        gObjMtxReal.C = mtx->C/65536.0f;
        gObjMtxReal.D = mtx->D/65536.0f;
        gObjMtxReal.X = mtx->X/4.0f;
        gObjMtxReal.Y = mtx->Y/4.0f;
        gObjMtxReal.BaseScaleX = mtx->BaseScaleX/1024.0f;
        gObjMtxReal.BaseScaleY = mtx->BaseScaleY/1024.0f;
    }
    else if( dwLength == 2 && dwCommand == 7 )
    {
        const uObjSubMtx *mtx = (const uObjSubMtx*)s2dex_data(gfx->words.w1, sizeof(uObjSubMtx));
        if (!mtx)
            return;
        gObjMtxReal.X = mtx->X/4.0f;
        gObjMtxReal.Y = mtx->Y/4.0f;
        gObjMtxReal.BaseScaleX = mtx->BaseScaleX/1024.0f;
        gObjMtxReal.BaseScaleY = mtx->BaseScaleY/1024.0f;
    }
}

/* S2DEX2's shares its number with the matrices and lights of others */
void RSP_S2DEX2_OBJ_MOVEMEM(Gfx *gfx)
{
    if( ((gfx->words.w0) & 0xFFFFFF) == 0x170000 || ((gfx->words.w0) & 0xFFFFFF) == 0x070002 )
        RSP_S2DEX_OBJ_MOVEMEM(gfx);
    else
        RSP_GBI2_MoveMem(gfx);
}
