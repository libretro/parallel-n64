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

/* Texture related ucode */
#ifndef RDP_TEXTURE_H
#define RDP_TEXTURE_H

#include <stdlib.h>

#include <retro_miscellaneous.h>

#include "Render.h"

extern uint32_t g_TxtLoadBy;

uint32_t g_TmemFlag[16];
void SetTmemFlag(uint32_t tmemAddr, uint32_t size);
bool IsTmemFlagValid(uint32_t tmemAddr);
uint32_t GetValidTmemInfoIndex(uint32_t tmemAddr);

TmemType g_Tmem;

/************************************************************************/
/*                                                                      */
/************************************************************************/
uint32_t sizeShift[4] = {2,1,0,0};
uint32_t sizeIncr[4] = {3,1,0,0};
uint32_t sizeBytes[4] = {0,1,2,4};

static INLINE uint32_t Txl2Words(uint32_t width, uint32_t size)
{
    if( size == G_IM_SIZ_4b )
        return MAX(1, width/16);
    return MAX(1, width*sizeBytes[size]/8);
}

static INLINE uint32_t CalculateImgSize(uint32_t width, uint32_t height, uint32_t size)
{
    /* (((width)*(height) + siz##_INCR) >> siz##_SHIFT) -1 */
    return (((width)*(height) + sizeIncr[size]) >> sizeShift[size]) -1;
}


static INLINE uint32_t CalculateDXT(uint32_t txl2words)
{
    /* #define CALC_DXT(width, b_txl)    ((2048 + TXL2WORDS(width, b_txl) - 1) / TXL2WORDS(width, b_txl)) */
    if( txl2words == 0 )
        return 1;
    return (2048+txl2words-1)/txl2words;
}

static INLINE uint32_t ReverseDXT(uint32_t val, uint32_t lrs, uint32_t width, uint32_t size)
{
    /* #define TXL2WORDS(txls, b_txl)    MAX(1, ((txls)*(b_txl)/8)) */
    if( val == 0x800 )
        return 1;

    unsigned int low = 2047/val;
    unsigned int high = 2047/(val-1);

    if( CalculateDXT(low) > val )
        low++;

    if( low == high )
        return low;

    for( unsigned int i=low; i<=high; i++ )
    {
        if( Txl2Words(width, size) == i )
            return i;
    }

    return  (low+high)/2;   /* dxt = 2047 / (dxt-1); */
}

void ComputeTileDimension(int mask, int clamp, int mirror, int width, uint32_t *widthToCreate, uint32_t *widthToLoad)
{
    int maskwidth = mask > 0 ? (1<<mask) : 0;
    *widthToCreate = *widthToLoad = width;

    if( mask > 0 )
    {
        if( width > maskwidth )
        {
            if( clamp == 0 )
            {
                /* clamp is not used, so just use the dwTileMaskWidth as the real width */
                *widthToCreate = *widthToLoad = maskwidth;
            }
            else
            {
                *widthToLoad = maskwidth;
                /* gti.WidthToCreate = dwTileWidth; */
                /* keep the current WidthToCreate, we will do mirror/wrap */
                /* during texture loading, not during rendering */
            }
        }
        else if( width < maskwidth )
        {
            /* dwTileWidth < dwTileMaskWidth */

            if( clamp == 0 )
            {
                if( maskwidth%width == 0 )
                {
                    if( (maskwidth/width)%2 == 0 || mirror == 0 )
                    {
                        /* Do nothing */
                        /* gti.WidthToLoad = gti.WidthToCreate = gRDP.tiles[tileno].dwWidth = dwTileWidth */
                    }
                    else
                    {
                        *widthToCreate = maskwidth;
                    }
                }
                else
                {
                    *widthToCreate = maskwidth;
                    /* widthToLoad = maskwidth; */
                }
            }
            else
            {
                *widthToCreate = maskwidth;
                /* widthToLoad = maskwidth; */
            }
        }
        else /* dwTileWidth == dwTileMaskWidth */
        {
        }

        /* Some hacks, to limit the image size */
        if( mask >= 8 )
        {
            if( maskwidth / width >= 2 )
            {
                *widthToCreate = width;
            }
        }
    }
}

bool conkerSwapHack=false;

/* Whether a texture is to be read as TMEM has it, by where each of its 64 bits
 * were loaded from, and not from one place in RDRAM: its lines go on past TMEM's
 * end, from its start (past that of half of it for 32 bits, which are in both, and
 * for texels of the palette, which is in the other); or some of it is of another
 * load made for the same draw; or its own load has not put it in TMEM in the order
 * that it would be read from RDRAM in. (From TMEM's start one too large, of one
 * load, is as good loaded no higher and repeated.) */
static bool ReadsTMEM(const struct gDPTile *tile, TxtrInfo *gti)
{
    const uint32_t from      = gti->Address + gti->TopToLoad * gti->Pitch + (gti->LeftToLoad << gti->Size >> 1);
    const bool wide      = gti->Size == G_IM_SIZ_32b;
    const bool paletted  = !wide && gti->TLutFmt >= TLUT_FMT_RGBA16;
    const uint32_t words = wide || paletted ? 0x100 : 0x200;
    const uint32_t line  = wide ? tile->line << 2 : tile->line << 4 >> gti->Size; /* in texels */
    /* all there are of it, and not only what one tile's load had */
    const uint32_t lines  = gti->maskT ? MIN(gti->HeightToCreate, 1u << gti->maskT) : gti->HeightToLoad;
    const uint32_t texels = MIN(gti->maskS ? MIN(gti->WidthToCreate, 1u << gti->maskS) : gti->WidthToLoad, line);
    const uint32_t width  = wide ? (texels + 3) >> 2 : ((texels << gti->Size >> 1) + 7) >> 3;
    const TMEMSource *first;
    /* those before TMEM's end */
    const uint32_t before = tile->line == 0 || width > words - tile->tmem ? 1 : MIN(lines, (words - tile->tmem - width) / tile->line + 1);
    bool other = false;

    if( gti->Format == G_IM_FMT_YUV || tile->tmem >= words || texels == 0 || lines == 0 )
        return false;
    first = &g_tmemSource[tile->tmem];
    if( !first->load || first->wide != wide )
        return false;
    if( tile->tmem != 0 && tile->tmem + (lines - 1) * tile->line + width > words )
    {
        if( !g_tmemSource[0].load || g_tmemSource[0].wide != wide )
            return false;
    }
    else
    {
        uint32_t x, y;
        if( width > words - tile->tmem )
            return false;
        for( y = 0; y < before && !other; y++ )
        {
            /* (the halves are those of 64 bits of RDRAM where it is read) */
            if( gti->bSwapped && (y & 1) && ((from + y * gti->Pitch) & (wide ? 15 : 7)) && first[y * tile->line].load == first->load )
                other = true;
            for( x = 0; x < width && !other; x++ )
            {
                /* for 32 bits either half: the first texels are in the lower one, or of
                 * an odd line in the upper */
                uint32_t half;
                for( half = 0; half <= (wide ? 1u : 0u); half++ )
                {
                    const TMEMSource *s   = &first[y * tile->line + x + (half << 8)];
                    const uint32_t turned = gti->bSwapped ? y & 1 : 0;
                    const uint32_t at     = from + y * gti->Pitch + (wide ? x * 16 + ((half ^ (y & 1) ^ turned) << 3) : x * 8);
                    if( !s->load || s->wide != wide )
                        continue;
                    if( s->load == first->load ? s->color || s->address != at || (!wide && ((s->swapped ^ (y & 1)) != turned)) : s->batch == first->batch )
                        other = true;
                }
            }
        }
        if( !other )
            return false;
    }
    gti->Round = words << (wide ? 4 : 3);
    gti->Pitch = tile->line << 3;
    gti->WidthToLoad  = texels;
    gti->HeightToLoad = lines;
    gti->LeftToLoad = gti->TopToLoad = 0;
    return true;
}

bool CalculateTileSizes_method_2(int tileno, TMEMLoadMapInfo *info, TxtrInfo *gti)
{
    uint32_t total64BitWordsToLoad;
    int dwTileMaskHeight;
    int dwTileMaskWidth;
    struct gDPTile *tile = &gDP.tiles[tileno];
    TileAdditionalInfo *tileinfo = &gRDP.tilesinfo[tileno];
    struct gDPTile *loadtile = &gDP.tiles[RDP_TXT_LOADTILE];

    uint32_t dwPitch;

    /* Now Initialize the texture dimension */
    int dwTileWidth;
    int dwTileHeight;
    if( info->bSetBy == CMD_LOADTILE )
    {
        if( tile->lrs >= tile->uls )
        {
            dwTileWidth = info->dwWidth;    /* From SetTImage */
            dwTileWidth = dwTileWidth << info->dwSize >> tile->size;
        }
        else
            dwTileWidth= tile->uls - tile->lrs + 1;

        if( tile->lrt >= tile->ult )
            dwTileHeight= info->th - info->tl + 1;
        else
            dwTileHeight= tile->ult - tile->lrt + 1;
    }
    else
    {
        if( tile->masks == 0 || tile->clamps )
        {
            dwTileWidth = tileinfo->hilite_sh - tileinfo->hilite_sl +1;
            if( dwTileWidth < tile->uls - tile->lrs +1 )
                dwTileWidth = tile->uls - tile->lrs +1;
        }
        else
        {
            if( tile->masks < 8 )
                dwTileWidth = (1 << tile->masks );
            else if( tile->line )
                dwTileWidth = (tile->line << 5) >> tile->size;
            else
            {
                if( tile->uls <= tile->ult )
                    dwTileWidth = tile->uls - tile->lrs +1;
                else if( loadtile->lrs <= loadtile->uls )
                    dwTileWidth = loadtile->uls - loadtile->lrs +1;
                else
                    dwTileWidth = tile->uls - tile->lrs +1;
            }
        }

        if( tile->maskt == 0 || tile->clampt )
        {
            dwTileHeight= tileinfo->hilite_th - tileinfo->hilite_tl +1;
            if( dwTileHeight < tile->ult - tile->lrt +1 )
                dwTileHeight = tile->ult - tile->lrt +1;
        }
        else
        {
            if( tile->maskt < 8 )
                dwTileHeight = (1 << tile->maskt );
            else if( tile->lrt <= tile->ult )
                dwTileHeight = tile->ult - tile->lrt +1;
            else if( loadtile->lrt <= loadtile->ult )
                dwTileHeight = loadtile->ult - loadtile->lrt +1;
            else
                dwTileHeight = tile->ult - tile->lrt +1;
        }
    }

    dwTileMaskWidth = gti->maskS > 0 ? (1 << gti->maskS) : 0;
    dwTileMaskHeight = gti->maskT > 0 ? (1 << gti->maskT) : 0;

    if( dwTileWidth < 0 || dwTileHeight < 0)
    {
        if( dwTileMaskWidth > 0 )
            dwTileWidth = dwTileMaskWidth;
        else if( dwTileWidth < 0 )
            dwTileWidth = -dwTileWidth;

        if( dwTileMaskHeight > 0 )
            dwTileHeight = dwTileMaskHeight;
        else if( dwTileHeight < 0 )
            dwTileHeight = -dwTileHeight;
    }



    if( dwTileWidth-dwTileMaskWidth == 1 && dwTileMaskWidth && dwTileHeight-dwTileMaskHeight == 1 && dwTileMaskHeight )
    {
        /* Hack for Mario Kart */
        dwTileWidth--;
        dwTileHeight--;
    }

    ComputeTileDimension(gti->maskS, tile->clamps,
        tile->mirrors, dwTileWidth, &gti->WidthToCreate, &gti->WidthToLoad);
    tile->width = gti->WidthToCreate;

    ComputeTileDimension(gti->maskT, tile->clampt,
        tile->mirrort, dwTileHeight, &gti->HeightToCreate, &gti->HeightToLoad);
    tile->height = gti->HeightToCreate;

    gti->bSwapped = info->bSwapped;

    if( info->bSetBy == CMD_LOADTILE )
    {
        /* It was a tile - the pitch is set by LoadTile */
        dwPitch = info->dwWidth<<(info->dwSize-1);

        if( dwPitch == 0 )
        {
            dwPitch = 1024;     /* Hack for Bust-A-Move */
        }
    }
    else    /* Set by LoadBlock */
    {
        /* It was a block load - the pitch is determined by the tile size */
        if (info->dxt == 0 || info->dwTmem != tile->tmem )
        {
            dwPitch = tile->line << (tile->format == G_IM_FMT_YUV ? 4 : 3); /* half of it in TMEM's other half */
            gti->bSwapped = true;
            if( info->dwTmem != tile->tmem && info->dxt != 0 && info->dwSize == G_IM_SIZ_16b && tile->size == G_IM_SIZ_4b )
                conkerSwapHack = true;
        }
        else
        {
            uint32_t DXT = info->dxt;
            if( info->dxt > 1 )
                DXT = ReverseDXT(info->dxt, info->sh, dwTileWidth, tile->size);
            dwPitch = DXT << 3;
        }

        if (tile->size == G_IM_SIZ_32b)
            dwPitch = tile->line << 4;
    }

    gti->Pitch = tileinfo->dwPitch = dwPitch;

    if( (gti->WidthToLoad < gti->WidthToCreate || tileinfo->bSizeIsValid == false) && tile->masks > 0 && gti->WidthToLoad != (unsigned int)dwTileMaskWidth &&
        info->bSetBy == CMD_LOADBLOCK )
        /* if( (gti.WidthToLoad < gti.WidthToCreate ) && tile->masks > 0 && gti.WidthToLoad != dwTileMaskWidth && */
        /*  info->bSetBy == CMD_LOADBLOCK ) */
    {
        /* We have got the pitch now, recheck the width_to_load */
        uint32_t pitchwidth = dwPitch<<1>>tile->size;
        if( pitchwidth == (unsigned int)dwTileMaskWidth )
        {
            gti->WidthToLoad = pitchwidth;
        }
    }
    if( (gti->HeightToLoad < gti->HeightToCreate  || tileinfo->bSizeIsValid == false) && tile->maskt > 0 && gti->HeightToLoad != (unsigned int)dwTileMaskHeight &&
        info->bSetBy == CMD_LOADBLOCK )
        /* if( (gti.HeightToLoad < gti.HeightToCreate  ) && tile->maskt > 0 && gti.HeightToLoad != dwTileMaskHeight && */
        /*  info->bSetBy == CMD_LOADBLOCK ) */
    {
        /* uint32_t pitchwidth = dwPitch << 1 >> tile->size; */
        uint32_t pitchHeight = (info->dwTotalWords<<1)/dwPitch;
        if( pitchHeight == (unsigned int)dwTileMaskHeight || gti->HeightToLoad == 1 )
        {
            gti->HeightToLoad = pitchHeight;
        }
    }
    if( gti->WidthToCreate < gti->WidthToLoad   ) gti->WidthToCreate = gti->WidthToLoad;
    if( gti->HeightToCreate < gti->HeightToLoad ) gti->HeightToCreate = gti->HeightToLoad;

    if( info->bSetBy == CMD_LOADTILE )
    {
        gti->LeftToLoad = (info->sl<<info->dwSize) >> tile->size;
        gti->TopToLoad = info->tl;
    }
    else
    {
        gti->LeftToLoad = (info->sl<<info->dwSize)>> tile->size;
        gti->TopToLoad = (info->tl<<info->dwSize)>> tile->size;
    }

    if( ReadsTMEM(tile, gti) )
        return true;
    total64BitWordsToLoad = (gti->HeightToLoad*gti->WidthToLoad)>>(4-tile->size);
    if( total64BitWordsToLoad + tile->tmem > 0x200 )
    {
        /* TRACE0("Warning: texture loading TMEM is over range"); */
        if( gti->WidthToLoad > gti->HeightToLoad )
        {
            uint32_t newheight = (dwPitch << 1 )>> tile->size;
            tile->width = gti->WidthToLoad = gti->WidthToCreate = MIN(newheight, (gti->WidthToLoad&0xFFFFFFFE));
            tile->height = gti->HeightToCreate = gti->HeightToLoad = ((0x200 - tile->tmem) << (4-tile->size)) / gti->WidthToLoad;
        }
        else
            tile->height = gti->HeightToCreate = gti->HeightToLoad = info->dwTotalWords / ((gti->WidthToLoad << tile->size) >> 1);
    }

    /* Check the info */
    if( (info->dwTotalWords>>2) < total64BitWordsToLoad+tile->tmem-info->dwTmem - 4 )
    {
       /* Hack here */
       if( (options.enableHackForGames == HACK_FOR_ZELDA||options.enableHackForGames == HACK_FOR_ZELDA_MM) && (unsigned int)tileno != gRSP.curTile )
          return false;
    }

    /* Check memory boundary */
    if( gti->Address + gti->HeightToLoad*gti->Pitch >= g_dwRamSize )
        gti->HeightToCreate = gti->HeightToLoad = tile->height = (g_dwRamSize-gti->Address)/gti->Pitch;

    return true;
}

bool CalculateTileSizes_method_1(int tileno, TMEMLoadMapInfo *info, TxtrInfo *gti)
{
    uint32_t total64BitWordsToLoad;
    struct gDPTile *tile = &gDP.tiles[tileno];
    TileAdditionalInfo *tileinfo = &gRDP.tilesinfo[tileno];

    /* Now Initialize the texture dimension */
    int loadwidth, loadheight;

    int maskwidth = gti->maskS ? (1 << gti->maskS) : 0;
    int maskheight = gti->maskT ? (1 << gti->maskT) : 0;
    int clampwidth = abs(tileinfo->hilite_sh - tileinfo->hilite_sl) +1;
    int clampheight = abs(tileinfo->hilite_th - tileinfo->hilite_tl) +1;
    int linewidth = tile->line << (5 - tile->size);

    gti->bSwapped = info->bSwapped;

    if( info->bSetBy == CMD_LOADTILE )
    {
        loadwidth = (abs(info->sh - info->sl) + 1) << info->dwSize >> tile->size;
        loadheight = (abs(info->th - info->tl) + 1) << info->dwSize >> tile->size;

        tileinfo->dwPitch = info->dwWidth << info->dwSize >> 1;
        if( tileinfo->dwPitch == 0 ) tileinfo->dwPitch = 1024;        /* Hack for Bust-A-Move */

        gti->LeftToLoad = (info->sl<<info->dwSize)>>tile->size;
        gti->TopToLoad = info->tl;
    }
    else
    {
		loadwidth = abs((int)(tile->uls - tile->lrs) + 1);
        if( tile->masks )  
        {
            loadwidth = maskwidth;
        }

		loadheight = abs((int)(tile->ult - tile->lrt)) + 1;
        if( tile->maskt )  
        {
            loadheight = maskheight;
        }


        /* It was a block load - the pitch is determined by the tile size */
        if (tile->size == G_IM_SIZ_32b)
            tileinfo->dwPitch = tile->line << 4;
        else if (info->dxt == 0 )
        {
            tileinfo->dwPitch = tile->line << (tile->format == G_IM_FMT_YUV ? 4 : 3);
            gti->bSwapped = true;
            if( info->dwTmem != tile->tmem && info->dxt != 0 && info->dwSize == G_IM_SIZ_16b && tile->size == G_IM_SIZ_4b )
                conkerSwapHack = true;
        }
        else
        {
            uint32_t DXT = info->dxt;
            if( info->dxt > 1 )
            {
                DXT = ReverseDXT(info->dxt, info->sh, loadwidth, tile->size);
            }
            tileinfo->dwPitch = DXT << 3;
        }

        gti->LeftToLoad = (info->sl<<info->dwSize)>>tile->size;
        gti->TopToLoad = (info->tl<<info->dwSize)>>tile->size;
    }

    if( options.enableHackForGames == HACK_FOR_MARIO_KART )
    {
        if( loadwidth-maskwidth == 1 && tile->masks )
        {
            loadwidth--;
            if( loadheight%2 )  loadheight--;
        }

        if( loadheight-maskheight == 1 && tile->maskt )
        {
            loadheight--;
            if(loadwidth%2) loadwidth--;
        }

        if( loadwidth - ((g_TI.dwWidth<<g_TI.dwSize)>>tile->size) == 1 )
        {
            loadwidth--;
            if( loadheight%2 )  loadheight--;
        }
    }


    /* Limit the texture size */
    if( g_curRomInfo.bUseSmallerTexture )
    {
        if( tile->masks && tile->clamps )
        {
            if( !tile->mirrors )
            {
                if( clampwidth/maskwidth >= 2 )
                {
                    clampwidth = maskwidth;
                    tileinfo->bForceWrapS = true;
                }
                else if( clampwidth && maskwidth/clampwidth >= 2 )
                {
                    maskwidth = clampwidth;
                    tileinfo->bForceClampS = true;
                }
            }
            else
            {
                if( clampwidth/maskwidth == 2 )
                {
                    clampwidth = maskwidth*2;
                    tileinfo->bForceWrapS = false;
                }
                else if( clampwidth/maskwidth > 2 )
                {
                    clampwidth = maskwidth*2;
                    tileinfo->bForceWrapS = true;
                }
            }
        }

        if( tile->maskt && tile->clampt )
        {
            if( !tile->mirrort )
            {
                if( clampheight/maskheight >= 2 )
                {
                    clampheight = maskheight;
                    tileinfo->bForceWrapT = true;
                }
                else if( clampheight && maskheight/clampheight >= 2 )
                {
                    maskwidth = clampwidth;
                    tileinfo->bForceClampT = true;
                }
            }
            else
            {
                if( clampheight/maskheight == 2 )
                {
                    clampheight = maskheight*2;
                    tileinfo->bForceWrapT = false;
                }
                else if( clampheight/maskheight >= 2 )
                {
                    clampheight = maskheight*2;
                    tileinfo->bForceWrapT = true;
                }
            }
        }
    }
    else
    {
        /* if( clampwidth > linewidth )  clampwidth = linewidth; */
        if( clampwidth > 512 && clampheight > 512 )
        {
            if( clampwidth > maskwidth && maskwidth && clampheight > 256 )  clampwidth = maskwidth;
            if( clampheight > maskheight && maskheight && clampheight > 256 )   clampheight = maskheight;
        }

        if( tile->masks > 8 && tile->maskt > 8 )  
        {
            maskwidth = loadwidth;
            maskheight = loadheight;
        }
        else 
        {
            if( tile->masks > 10 )
                maskwidth = loadwidth;
            if( tile->maskt > 10 )
                maskheight = loadheight;
        }
    }

    gti->Pitch = tileinfo->dwPitch;

    if( tile->masks == 0 || tile->clamps )
    {
        gti->WidthToLoad = linewidth ? MIN( linewidth, maskwidth ? MIN(clampwidth,maskwidth) : clampwidth ) : clampwidth;
        if( tile->masks && clampwidth < maskwidth )
            tile->width = gti->WidthToCreate = clampwidth;
        else
            tile->width = gti->WidthToCreate = MAX(clampwidth,maskwidth);
    }
    else
    {
        gti->WidthToLoad = loadwidth > 2 ? MIN(loadwidth,maskwidth) : maskwidth;
        if( linewidth ) gti->WidthToLoad = MIN( linewidth, (int)gti->WidthToLoad );
        tile->width = gti->WidthToCreate = maskwidth;
    }

    if( tile->maskt == 0 || tile->clampt )
    {
        gti->HeightToLoad = maskheight ? MIN(clampheight,maskheight) : clampheight;
        if( tile->maskt && clampheight < maskheight )
            tile->height = gti->HeightToCreate = clampheight;
        else
            tile->height = gti->HeightToCreate = MAX(clampheight,maskheight);
    }
    else
    {
        gti->HeightToLoad = loadheight > 2 ? MIN(loadheight,maskheight) : maskheight;
        tile->height     = gti->HeightToCreate = maskheight;
    }

    if( options.enableHackForGames == HACK_FOR_MARIO_KART )
    {
        if( gti->WidthToLoad - ((g_TI.dwWidth<<g_TI.dwSize)>>tile->size) == 1 )
        {
            gti->WidthToLoad--;
            if( gti->HeightToLoad%2 )    gti->HeightToLoad--;
        }
    }

    /* Double check */
    if( ReadsTMEM(tile, gti) )
        return true;
    total64BitWordsToLoad = (gti->HeightToLoad*gti->WidthToLoad)>>(4-tile->size);
    if( total64BitWordsToLoad + tile->tmem > 0x200 )
    {
        /* TRACE0("Warning: texture loading tmem is over range"); */
        if( gti->WidthToLoad > gti->HeightToLoad )
        {
            uint32_t newheight = (tileinfo->dwPitch << 1 )>> tile->size;
            tile->width  = gti->WidthToLoad = gti->WidthToCreate = MIN(newheight, (gti->WidthToLoad&0xFFFFFFFE));
            tile->height = gti->HeightToCreate = gti->HeightToLoad = ((0x200 - tile->tmem) << (4-tile->size)) / gti->WidthToLoad;
        }
        else
        {
            tile->height = gti->HeightToCreate = gti->HeightToLoad = info->dwTotalWords / ((gti->WidthToLoad << tile->size) >> 1);
        }
    }

    /* Check the info */
    if( (info->dwTotalWords>>2) < total64BitWordsToLoad+tile->tmem-info->dwTmem - 4 )
    {
        /* Hack here */
        if( (options.enableHackForGames == HACK_FOR_ZELDA||options.enableHackForGames == HACK_FOR_ZELDA_MM) && (unsigned int)tileno != gRSP.curTile )
            return false;
    }

    /* Check memory boundary */
    if( gti->Address + gti->HeightToLoad*gti->Pitch >= g_dwRamSize )
    {
        WARNING(TRACE0("Warning: texture loading tmem is over range 3"));
        gti->HeightToCreate = gti->HeightToLoad = tile->height = (g_dwRamSize-gti->Address)/gti->Pitch;
    }

    return true;
}

/* the palette's kind: a copy has its 16 bits as they are, of IA too */
static uint32_t TextureLut(void)
{
    return gRDP.otherMode.text_tlut == 3 && gRDP.otherMode.cycle_type == G_CYC_COPY ? 2 : gRDP.otherMode.text_tlut;
}

TxtrCacheEntry* LoadTexture(uint32_t tileno)
{
    /* TxtrCacheEntry *pEntry = NULL; */
    TxtrInfo gti;
    uint32_t *rdram_uint32_t = (uint32_t*)gfx_info.RDRAM;

    struct gDPTile *tile = &gDP.tiles[tileno];

    /* Retrieve the tile loading info */
    uint32_t infoTmemAddr = tile->tmem;
    TMEMLoadMapInfo *info = &g_tmemLoadAddrMap[infoTmemAddr];
    if( !IsTmemFlagValid(infoTmemAddr) )
    {
        infoTmemAddr =  GetValidTmemInfoIndex(infoTmemAddr);
        /* nothing loaded yet: black, and not the start of RDRAM */
        if( !IsTmemFlagValid(infoTmemAddr) )
            return NULL;
        info = &g_tmemLoadAddrMap[infoTmemAddr];
    }

    if( info->dwFormat != tile->format )
    {
        /* Check the tile format, hack for Zelda's road */
        if( tileno != gRSP.curTile && tile->tmem == gDP.tiles[gRSP.curTile].tmem &&
            tile->format != gDP.tiles[gRSP.curTile].format )
        {
            /* TRACE1("Tile %d format is not matching the loaded texture format", tileno); */
            return NULL;
        }
    }

    TxtrInfo_SetTile(&gti, tile); /* Copy tile info to textureInfo entry */

    gti.TLutFmt = TextureLut() << G_MDSFT_TEXTLUT;
    /* and any 16 bits but YUV's are the frame buffer's */
    if( gRDP.otherMode.cycle_type == G_CYC_COPY && tile->size == G_IM_SIZ_16b && tile->format != G_IM_FMT_YUV && TextureLut() < 2 )
        gti.Format = G_IM_FMT_RGBA;
    gti.PalAddress = (uint8_t *) (&g_wRDPTlut[0]);
    if( !options.bUseFullTMEM && tile->size == G_IM_SIZ_4b )
        gti.PalAddress += 16  * 2 * tile->palette; 

    gti.Address = (info->dwLoadAddress+(tile->tmem-infoTmemAddr)*(tile->size == G_IM_SIZ_32b ? 16 : 8)) & (g_dwRamSize-1) ;
    gti.pPhysicalAddress = ((uint8_t*)rdram_uint32_t) + gti.Address;
    gti.tileNo = tileno;
    gti.Round  = 0;

    if( g_curRomInfo.bTxtSizeMethod2 )
    {
        if( !CalculateTileSizes_method_2(tileno, info, &gti) )
            return NULL;
    }
    else
    {
        if( !CalculateTileSizes_method_1(tileno, info, &gti) )
            return NULL;
    }

    /* Option for faster loading tiles */
    if( g_curRomInfo.bFastLoadTile && info->bSetBy == CMD_LOADTILE && ((gti.Pitch<<1)>>gti.Size) <= 0x400 && !gti.Round
        /* && ((gti.Pitch<<1)>>gti.Size) > 128 && status.primitiveType == PRIM_TEXTRECT */
        )
    {
        uint32_t idx = tileno-gRSP.curTile;
        status.LargerTileRealLeft[idx] = gti.LeftToLoad;
        gti.LeftToLoad=0;
        gti.WidthToLoad = gti.WidthToCreate = ((gti.Pitch<<1)>>gti.Size);
        status.UseLargerTile[idx]=true;
    }

    /* Loading the textures by using texture cache manager */
    return TextureManager_GetTexture(&gti, true, true, true);  /* Load the texture by using texture cache */
}

void PrepareTextures()
{
    /* the texels loaded since a texture was last changed: another combiner
     * may read the one that was not */
    static bool loaded[2];
    const bool wanted[2] = { rice_combiner.tex0Enabled || gRDP.otherMode.cycle_type  == G_CYC_COPY,
        gRSP.curTile<7 && rice_combiner.tex1Enabled };

    static uint32_t modes;
    const uint32_t now = TextureLut() | (gRDP.otherMode.cycle_type == G_CYC_COPY ? 4 : 0);

    if( gRDP.textureIsChanged )
        g_tmemBatch++;
    if( gRDP.textureIsChanged || !currentRomOptions.bFastTexCRC || modes != now )
        loaded[0] = loaded[1] = false;
    modes = now;

    if( (wanted[0] && !loaded[0]) || (wanted[1] && !loaded[1]) )
    {
        int i;
        int tilenos[2];
        status.UseLargerTile[0]=false;
        status.UseLargerTile[1]=false;

        if( wanted[0] )
            tilenos[0] = gRSP.curTile;
        else
            tilenos[0] = -1;

        if( wanted[1] )
            tilenos[1] = gRSP.curTile+1;
        else
            tilenos[1] = -1;


        for( i=0; i<2; i++ )
        {
            TxtrCacheEntry *pEntry;
            if( tilenos[i] < 0 )    continue;

            pEntry = LoadTexture(tilenos[i]);
            if (pEntry && pEntry->pTexture )
            {
                RiceRender_SetCurrentTexture( tilenos[i],
                    pEntry->pTexture,
                    pEntry->ti.WidthToLoad, pEntry->ti.HeightToLoad, pEntry);
            }
            else
            {
                pEntry = TextureManager_GetBlackTexture();
                RiceRender_SetCurrentTexture( tilenos[i], pEntry->pTexture, 4, 4, pEntry);
                _VIDEO_DisplayTemporaryMessage("Fail to load texture, use black to replace");
            }
            loaded[i] = true;
        }
    }
    gRDP.textureIsChanged = false;
}

void DLParser_LoadTLut(Gfx *gfx)
{
    gRDP.textureIsChanged = true;

    ricegDPLoadTLUT(
          ((uint16_t)((gfx->words.w1) >> 14) & 0x03FF) + 1, /* count */
          gfx->loadtile.tile,                               /* tile */
          gfx->loadtile.sl/4,                               /* uls  */
          gfx->loadtile.tl/4,                               /* ult  */
          gfx->loadtile.sh/4,                               /* lrs  */
          gfx->loadtile.th/4                                /* lrt  */
          );
}


void DLParser_LoadBlock(Gfx *gfx)
{
    gRDP.textureIsChanged = true;
    ricegDPLoadBlock(
          gfx->loadtile.tile,
          gfx->loadtile.sl,
          gfx->loadtile.tl,
          gfx->loadtile.sh,
          gfx->loadtile.th);
}

void DLParser_LoadTile(Gfx *gfx)
{
    gRDP.textureIsChanged = true;

    ricegDPLoadTile(
          gfx->loadtile.tile,
          gfx->loadtile.sl/4,
          gfx->loadtile.tl/4,
          gfx->loadtile.sh/4,
          gfx->loadtile.th/4);
}


const char *pszOnOff[2] = {"Off", "On"};
uint32_t lastSetTile;
void DLParser_SetTile(Gfx *gfx)
{
    TileAdditionalInfo *tileinfo;
    struct gDPTile *tile;
    uint32_t tileno;
    gRDP.textureIsChanged = true;

    tileno = gfx->settile.tile;
    tile = &gDP.tiles[tileno];
    tileinfo = &gRDP.tilesinfo[tileno];
    tileinfo->bForceWrapS = tileinfo->bForceWrapT = tileinfo->bForceClampS = tileinfo->bForceClampT = false;

    lastSetTile = tileno;

    tile->format   = gfx->settile.fmt;
    tile->size     = gfx->settile.siz;
    tile->line     = gfx->settile.line;
    tile->tmem     = gfx->settile.tmem;

    tile->palette  = gfx->settile.palette;
    tile->clampt   = gfx->settile.ct;
    tile->mirrort  = gfx->settile.mt;
    tile->maskt    = gfx->settile.maskt;
    tile->shiftt   = gfx->settile.shiftt;
    tile->clamps   = gfx->settile.cs;
    tile->mirrors  = gfx->settile.ms;
    tile->masks    = gfx->settile.masks;
    tile->shifts   = gfx->settile.shifts;


    tileinfo->fShiftScaleS = 1.0f;
    if( tile->shifts )
    {
        if( tile->shifts > 10 )
            tileinfo->fShiftScaleS = (float)(1 << (16 - tile->shifts));
        else
            tileinfo->fShiftScaleS = (float)1.0f/(1 << tile->shifts);
    }

    tileinfo->fShiftScaleT = 1.0f;
    if( tile->shiftt )
    {
        if( tile->shiftt > 10 )
            tileinfo->fShiftScaleT = (float)(1 << (16 - tile->shiftt));
        else
            tileinfo->fShiftScaleT = (float)1.0f/(1 << tile->shiftt);
    }

    /* Hack for DK64 */
    /*
    if( tile->masks > 0 && tile->maskt > 0 && tile->masks < 8 && tile->maskt < 8 )
    {
        tile.sh = tile.sl + (1<<tile->masks);
        tile.th = tile.tl + (1<<tile->maskt);
        tileinfo->hilite_sl = tile.sl;
        tileinfo->hilite_tl = tile.tl;
    }
    */

    tileinfo->lastTileCmd = CMD_SETTILE;
}

void DLParser_SetTileSize(Gfx *gfx)
{
    TileAdditionalInfo *tileinfo;
    struct gDPTile *tile;
    int th;
    int sh;
    int tl;
    int sl;
    uint32_t tileno;
    gRDP.textureIsChanged = true;

    tileno = gfx->loadtile.tile;
    sl = gfx->loadtile.sl;
    tl = gfx->loadtile.tl;
    sh = gfx->loadtile.sh;
    th = gfx->loadtile.th;

    tile = &gDP.tiles[tileno];
    tileinfo = &gRDP.tilesinfo[tileno];

    tileinfo->bForceWrapS = tileinfo->bForceWrapT = tileinfo->bForceClampS = tileinfo->bForceClampT = false;

    if( options.bUseFullTMEM )
    {
        tileinfo->bSizeIsValid = true;
        tileinfo->hilite_sl = tile->lrs = sl / 4;
        tileinfo->hilite_tl = tile->lrt = tl / 4;
        tileinfo->hilite_sh = tile->uls = sh / 4;
        tileinfo->hilite_th = tile->ult = th / 4;

        tileinfo->fhilite_sl = tile->flrs = sl / 4.0f;
        tileinfo->fhilite_tl = tile->flrt = tl / 4.0f;
        tileinfo->fhilite_sh = tile->fuls = sh / 4.0f;
        tileinfo->fhilite_th = tile->fult = th / 4.0f;

        tileinfo->lastTileCmd = CMD_SETTILE_SIZE;
    }
    else
    {
        if( tileinfo->lastTileCmd != CMD_SETTILE_SIZE )
        {
            tileinfo->bSizeIsValid = true;
            if( sl/4 > sh/4 || tl/4 > th/4 || (sh == 0 && tile->shifts==0 && th == 0 && tile->shiftt ==0 ) )
            {
                tileinfo->bSizeIsValid = false;
            }
            tileinfo->hilite_sl = tile->lrs = sl / 4;
            tileinfo->hilite_tl = tile->lrt = tl / 4;
            tileinfo->hilite_sh = tile->uls = sh / 4;
            tileinfo->hilite_th = tile->ult = th / 4;

            tileinfo->fhilite_sl = tile->flrs = sl / 4.0f;
            tileinfo->fhilite_tl = tile->flrt = tl / 4.0f;
            tileinfo->fhilite_sh = tile->fuls = sh / 4.0f;
            tileinfo->fhilite_th = tile->fult = th / 4.0f;

            tileinfo->lastTileCmd = CMD_SETTILE_SIZE;
        }
        else
        {
            tileinfo->fhilite_sh = tile->fuls;
            tileinfo->fhilite_th = tile->fult;
            tileinfo->fhilite_sl = tile->flrs = (sl>0x7ff ? (sl-0xfff) : sl)/4.0f;
            tileinfo->fhilite_tl = tile->flrt = (tl>0x7ff ? (tl-0xfff) : tl)/4.0f;

            tileinfo->hilite_sl = sl>0x7ff ? (sl-0xfff) : sl;
            tileinfo->hilite_tl = tl>0x7ff ? (tl-0xfff) : tl;
            tileinfo->hilite_sl /= 4;
            tileinfo->hilite_tl /= 4;
            tileinfo->hilite_sh = sh/4;
            tileinfo->hilite_th = th/4;

            tileinfo->lastTileCmd = CMD_SETTILE_SIZE;
        }
    }
}

extern const char *pszImgFormat[8];/* = {"RGBA", "YUV", "CI", "IA", "I", "?1", "?2", "?3"}; */
extern const char *pszImgSize[4];/* = {"4", "8", "16", "32"}; */

void DLParser_SetTImg(Gfx *gfx)
{
   gRDP.textureIsChanged = true;

   g_TI.dwFormat   = gfx->setimg.fmt;
   g_TI.dwSize     = gfx->setimg.siz;
   g_TI.dwWidth    = gfx->setimg.width + 1;
   g_TI.dwAddr     = RSPSegmentAddr((gfx->setimg.addr));
   g_TI.bpl        = g_TI.dwWidth << g_TI.dwSize >> 1;
}

void DLParser_TexRect(Gfx *gfx)
{
   float t0v1;
   float t0u1;
   float t0v0;
   float t0u0;
   uint32_t cycletype;
   float fDTDY;
   float fDSDX;
   float fT0;
   float fS0;
   uint32_t curTile;
   short s16DTDY;
   short s16DSDX;
   short s16T;
   short s16S;
   uint16_t uDTDY;
   uint16_t uDSDX;
   uint16_t uT;
   uint16_t uS;
   uint32_t ul_y;
   uint32_t ul_x;
   uint32_t tileno;
   uint32_t lr_y;
   uint32_t lr_x;
   uint32_t dwHalf2;
   uint32_t dwHalf1;
   uint32_t dwCmd3;
   uint32_t dwCmd2;
   uint32_t dwPC;
   uint8_t *rdram_u8 = (uint8_t*)gfx_info.RDRAM;

   if( !status.bCIBufferIsRendered )
      RiceFB_ActiveTextureBuffer();

   status.primitiveType = PRIM_TEXTRECT;

   /* This command used 128bits, and not 64 bits. This means that we have to look one */
   /* Command ahead in the buffer, and update the PC. */
   /* (one of an RDP list has all of it) */
   dwPC = __RSP.PC[__RSP.PCi]; /* This points to the next instruction */
   if (__RSP.bLLE)
   {
      dwCmd2 = __RDP.w2;
      dwCmd3 = __RDP.w3;
      dwHalf1 = dwHalf2 = 0;
   }
   else
   {
      dwCmd2 = *(uint32_t *)(rdram_u8 + dwPC+4);
      dwCmd3 = *(uint32_t *)(rdram_u8 + dwPC+4+8);
      dwHalf1 = *(uint32_t *)(rdram_u8 + dwPC);
      dwHalf2 = *(uint32_t *)(rdram_u8 + dwPC+8);
   }

   /* a switch: two compares and branches, where || compiled to a sete */
   if (!__RSP.bLLE) switch (options.enableHackForGames)
   {
   case HACK_FOR_ALL_STAR_BASEBALL:
   case HACK_FOR_MLB:
      if( ((dwHalf1>>24) == 0xb4 || (dwHalf1>>24) == 0xb3 || (dwHalf1>>24) == 0xb2 || (dwHalf1>>24) == 0xe1) && 
            ((dwHalf2>>24) == 0xb4 || (dwHalf2>>24) == 0xb3 || (dwHalf2>>24) == 0xb2 || (dwHalf2>>24) == 0xf1) )
      {
         /* Increment PC so that it points to the right place */
         __RSP.PC[__RSP.PCi] += 16;
      }
      else
      {
         /* Hack for some games, All_Star_Baseball_2000 */
         __RSP.PC[__RSP.PCi] += 8;
         dwCmd3 = dwCmd2;
         /* dwCmd2 = dwHalf1; */
         /* dwCmd2 = 0; */

         /* fix me here */
         dwCmd2 = (((dwHalf1>>12)&0x03FF)<<17) | (((dwHalf1)&0x03FF)<<1);
      }
      break;
   default:
      __RSP.PC[__RSP.PCi] += 16;
      break;
   }

   if (g_CI.dwSize == G_IM_SIZ_8b)
      coverage_texrect(gfx->words.w0, gfx->words.w1, dwCmd2, dwCmd3);

   /* Hack for Mario Tennis */
   if( !status.bHandleN64RenderTexture && g_CI.dwAddr == g_ZI.dwAddr )
      return;

   lr_x = (((gfx->words.w0)>>12)&0x0FFF)/4;
   lr_y = (((gfx->words.w0)    )&0x0FFF)/4;
   tileno = ((gfx->words.w1)>>24)&0x07;
   ul_x = (((gfx->words.w1)>>12)&0x0FFF)/4;
   ul_y = (((gfx->words.w1)    )&0x0FFF)/4;
   uS = (uint16_t)(  dwCmd2>>16)&0xFFFF;
   uT = (uint16_t)(  dwCmd2    )&0xFFFF;
   uDSDX = (uint16_t)((  dwCmd3>>16)&0xFFFF);
   uDTDY = (uint16_t)((  dwCmd3    )&0xFFFF);


   if( (int)ul_x >= gRDP.scissor.right || (int)ul_y >= gRDP.scissor.bottom || (int)lr_x < gRDP.scissor.left || (int)lr_y < gRDP.scissor.top )
   {
      /* Clipping */
      return;
   }

   s16S = *(short*)(&uS);
   s16T = *(short*)(&uT);

   s16DSDX = *(short*)(&uDSDX);
   s16DTDY = *(short*)(&uDTDY);

   curTile = gRSP.curTile;
   ForceMainTextureIndex(tileno);

   fS0 = s16S / 32.0f;
   fT0 = s16T / 32.0f;

   fDSDX = s16DSDX / 1024.0f;
   fDTDY = s16DTDY / 1024.0f;

   cycletype = gRDP.otherMode.cycle_type;

   if (cycletype == G_CYC_COPY)
   {
      fDSDX /= 4.0f;  /* In copy mode 4 pixels are copied at once. */
      lr_x++;
      lr_y++;
   }
   else if (cycletype == G_CYC_FILL)
   {
      lr_x++;
      lr_y++;
   }

   if( fDSDX == 0 )    fDSDX = 1;
   if( fDTDY == 0 )    fDTDY = 1;


   t0u0 = (fS0-gRDP.tilesinfo[tileno].hilite_sl) * gRDP.tilesinfo[tileno].fShiftScaleS;
   t0v0 = (fT0-gRDP.tilesinfo[tileno].hilite_tl) * gRDP.tilesinfo[tileno].fShiftScaleT;
   t0u1 = t0u0 + (fDSDX * (lr_x - ul_x)) * gRDP.tilesinfo[tileno].fShiftScaleS;
   t0v1 = t0v0 + (fDTDY * (lr_y - ul_y)) * gRDP.tilesinfo[tileno].fShiftScaleT;

   if( 
         ul_x ==0  && 
         ul_y == 0 &&
         lr_x == windowSetting.fViWidth-1 && 
         lr_y == windowSetting.fViHeight-1 &&
         t0u0 == 0 && 
         t0v0 == 0 && 
         t0u1 == 0 && 
         t0v1==0 )
   {
      /* Using TextRect to clear the screen */
   }
   else
   {
      if( status.bHandleN64RenderTexture && /* status.bDirectWriteIntoRDRAM && */
            g_pRenderTextureInfo->CI_Info.dwFormat == gDP.tiles[tileno].format && 
            g_pRenderTextureInfo->CI_Info.dwSize == gDP.tiles[tileno].size && 
            gDP.tiles[tileno].format == G_IM_FMT_CI && gDP.tiles[tileno].size == G_IM_SIZ_8b )
      {
         if( options.enableHackForGames == HACK_FOR_YOSHI )
         {
            /* Hack for Yoshi background image */
            PrepareTextures();
            TexRectToFrameBuffer_8b(ul_x, ul_y, lr_x, lr_y, t0u0, t0v0, t0u1, t0v1, tileno);
         }
         else
         {
            if( frameBufferOptions.bUpdateCIInfo )
            {
               PrepareTextures();
               TexRectToFrameBuffer_8b(ul_x, ul_y, lr_x, lr_y, t0u0, t0v0, t0u1, t0v1, tileno);
            }

            if( !status.bDirectWriteIntoRDRAM )
            {
               RiceRender_TexRect(ul_x, ul_y, lr_x, lr_y, fS0, fT0, fDSDX, fDTDY, false, 0xFFFFFFFF);

               status.dwNumTrisRendered += 2;
            }
         }
      }
      else
      {
         RiceRender_TexRect(ul_x, ul_y, lr_x, lr_y, fS0, fT0, fDSDX, fDTDY, false, 0xFFFFFFFF);
         status.bFrameBufferDrawnByTriangles = true;

         status.dwNumTrisRendered += 2;
      }
   }

   if( status.bHandleN64RenderTexture )
      g_pRenderTextureInfo->maxUsedHeight = MAX(g_pRenderTextureInfo->maxUsedHeight,(int)lr_y);

   ForceMainTextureIndex(curTile);
}


void DLParser_TexRectFlip(Gfx *gfx)
{ 
   uint32_t cycletype;
   float fDTDY;
   float fDSDX;
   float fT0;
   float fS0;
   uint32_t curTile;
   int nDTDY;
   int nDSDX;
   uint32_t dwT;
   uint32_t dwS;
   uint32_t ul_y;
   uint32_t ul_x;
   uint32_t tileno;
   uint32_t lr_y;
   uint32_t lr_x;
   uint32_t dwCmd3;
   uint32_t dwCmd2;
   uint32_t dwPC;
   uint8_t *rdram_u8 = (uint8_t*)gfx_info.RDRAM;
    status.bCIBufferIsRendered = true;
    status.primitiveType = PRIM_TEXTRECTFLIP;

    /* This command used 128bits, and not 64 bits. This means that we have to look one */
    /* Command ahead in the buffer, and update the PC. */
    if (__RSP.bLLE)
    {
        dwCmd2 = __RDP.w2;
        dwCmd3 = __RDP.w3;
    }
    else
    {
        dwPC = __RSP.PC[__RSP.PCi]; /* This points to the next instruction */
        dwCmd2 = *(uint32_t *)(rdram_u8 + dwPC+4);
        dwCmd3 = *(uint32_t *)(rdram_u8 + dwPC+4+8);

        /* Increment PC so that it points to the right place */
        __RSP.PC[__RSP.PCi] += 16;
    }

    lr_x = (((gfx->words.w0)>>12)&0x0FFF)/4;
    lr_y = (((gfx->words.w0)    )&0x0FFF)/4;
    tileno = ((gfx->words.w1)>>24)&0x07;
    ul_x = (((gfx->words.w1)>>12)&0x0FFF)/4;
    ul_y = (((gfx->words.w1)    )&0x0FFF)/4;
    dwS = (  dwCmd2>>16)&0xFFFF;
    dwT = (  dwCmd2    )&0xFFFF;
    nDSDX = (int)(short)((  dwCmd3>>16)&0xFFFF);
    nDTDY = (int)(short)((  dwCmd3    )&0xFFFF);

    curTile = gRSP.curTile;
    ForceMainTextureIndex(tileno);
    
    fS0 = (float)(short)dwS / 32.0f;
    fT0 = (float)(short)dwT / 32.0f;

    fDSDX = (float)nDSDX / 1024.0f;
    fDTDY = (float)nDTDY / 1024.0f;

    cycletype = gRDP.otherMode.cycle_type;

    if (cycletype == G_CYC_COPY)
    {
        fDSDX /= 4.0f;  /* In copy mode 4 pixels are copied at once. */
        lr_x++;
        lr_y++;
    }
    else if (cycletype == G_CYC_FILL)
    {
        lr_x++;
        lr_y++;
    }

    RiceRender_TexRectFlip(ul_x, ul_y, lr_x, lr_y, fS0, fT0, fDSDX, fDTDY);
    status.dwNumTrisRendered += 2;

    if( status.bHandleN64RenderTexture )
       g_pRenderTextureInfo->maxUsedHeight = MAX(g_pRenderTextureInfo->maxUsedHeight,(int)(ul_y + (lr_x - ul_x)));

    ForceMainTextureIndex(curTile);
}

/*
 *  New implementation of texture loading
 */

bool IsTmemFlagValid(uint32_t tmemAddr)
{
    uint32_t index = tmemAddr>>5;
    uint32_t bitIndex = (tmemAddr&0x1F);
    return ((g_TmemFlag[index] & (1u<<bitIndex))!=0);
}

uint32_t GetValidTmemInfoIndex(uint32_t tmemAddr)
{
   uint32_t x;
   uint32_t index = tmemAddr>>5;
   uint32_t bitIndex = (tmemAddr&0x1F);

   if ((g_TmemFlag[index] & (1u<<bitIndex))!=0 )    /* This address is valid */
      return tmemAddr;

   for( x=index+1; x != 0; x-- )
   {
      uint32_t i = x - 1;
      if( g_TmemFlag[i] != 0 )
      {
         uint32_t y;
         /* (none that starts after it) */
         for( y = i == index ? bitIndex + 1 : 0x20; y != 0; y-- )
         {
            uint32_t j = y - 1;
            if( (g_TmemFlag[i] & (1u<<j)) != 0 )
            {
               return ((i<<5)+j);
            }
         }
      }
   }
   TRACE0("Error, check me");
   return 0;
}

/* the 64 bits that byte @at is of: for 32 bits it is of the two halves together */
static INLINE const TMEMSource *SourceOf(const TxtrInfo *tinfo, uint32_t at)
{
   at &= tinfo->Round - 1;
   return &g_tmemSource[tinfo->Size == G_IM_SIZ_32b ? at >> 4 | (at & 8) << 5 : at >> 3];
}

uint8_t RiceTMEM_Byte(const TxtrInfo *tinfo, uint32_t at)
{
   const TMEMSource *s = SourceOf(tinfo, at);
   uint32_t from;

   if( !s->load || s->wide != (tinfo->Size == G_IM_SIZ_32b) )
      return 0;
   if( s->color )
      at &= 1;
   from = s->address + ((at & 7) ^ (s->swapped ? 4 : 0));
   return from < g_dwRamSize ? ((const uint8_t*)gfx_info.RDRAM)[from ^ 3] : 0;
}

uint32_t RiceTMEM_CRC(const TxtrInfo *tinfo)
{
   const struct gDPTile *tile = &gDP.tiles[tinfo->tileNo];
   const uint32_t unit = tinfo->Size == G_IM_SIZ_32b ? 16 : 8;
   const uint32_t bpl  = tile->line * unit;
   const uint32_t row  = ((tinfo->WidthToLoad << tinfo->Size >> 1) + unit - 1) & ~(unit - 1);
   /* no more lines than go round once */
   const uint32_t rows = bpl ? MIN(tinfo->HeightToLoad, (tinfo->Round + bpl - 1) / bpl) : 1;
   uint32_t crc = tile->tmem | tile->line << 9, x, y;

   for( y = 0; y < rows; y++ )
      for( x = 0; x < row; x += 8 )
      {
         const uint32_t at   = tile->tmem * unit + y * bpl + x;
         const TMEMSource *s = SourceOf(tinfo, at);
         uint32_t w[2] = { 0, 0 };
         if( s->load && s->color )
            w[0] = w[1] = *(const uint16_t*)((const uint8_t*)gfx_info.RDRAM + ((s->address & ~1u) ^ 2));
         else if( s->load && s->address + 8 <= g_dwRamSize )
            memcpy(w, (const uint8_t*)gfx_info.RDRAM + (s->address & ~3u), sizeof(w));
         crc = crc * 16777619u ^ w[s->swapped] ^ (s->address & 3);
         crc = crc * 16777619u ^ w[!s->swapped];
         crc ^= crc >> 15;
      }
   return crc;
}

#endif
