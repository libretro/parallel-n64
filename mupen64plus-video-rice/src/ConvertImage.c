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

#include <stddef.h>
#include "ConvertImage.h"
#include "RenderBase.h"
#include "Video.h"
#include "../../Graphics/RDP/rdp_yuv.h"

ConvertFunction     gConvertFunctions_FullTMEM[ 8 ][ 4 ] =
{
    /* 4bpp             8bpp            16bpp               32bpp */
    {  Convert4b,       Convert8b,      Convert16b,         ConvertRGBA32 },        /* RGBA */
    {  NULL,            NULL,           ConvertYUV,         NULL },                 /* YUV */
    {  Convert4b,       Convert8b,      Convert16b,         NULL },                 /* CI */
    {  Convert4b,       Convert8b,      Convert16b,         NULL },                 /* IA */
    {  Convert4b,       Convert8b,      Convert16b,         NULL },                 /* I */
    {  NULL,            NULL,           NULL,               NULL },                 /* ? */
    {  NULL,            NULL,           NULL,               NULL },                 /* ? */
    {  NULL,            NULL,           NULL,               NULL }                  /* ? */
};
ConvertFunction     gConvertFunctions[ 8 ][ 4 ] =
{
    /* 4bpp             8bpp            16bpp               32bpp */
    {  ConvertCI4,      ConvertCI8,     ConvertRGBA16,      ConvertRGBA32 },        /* RGBA */
    {  NULL,            NULL,           ConvertYUV,         NULL },                 /* YUV */
    {  ConvertCI4,      ConvertCI8,     ConvertTexels,      NULL },                 /* CI */
    {  ConvertIA4,      ConvertIA8,     ConvertIA16,        NULL },                 /* IA */
    {  ConvertI4,       ConvertI8,      ConvertTexels,      NULL },                 /* I */
    {  NULL,            NULL,           NULL,               NULL },                 /* ? */
    {  NULL,            NULL,           NULL,               NULL },                 /* ? */
    {  NULL,            NULL,           NULL,               NULL }                  /* ? */
};

ConvertFunction     gConvertTlutFunctions[ 8 ][ 4 ] =
{
    /* 4bpp             8bpp            16bpp               32bpp */
    {  ConvertCI4,      ConvertCI8,     ConvertTexels,      ConvertRGBA32 },        /* RGBA */
    {  NULL,            NULL,           ConvertYUV,         NULL },                 /* YUV */
    {  ConvertCI4,      ConvertCI8,     ConvertTexels,      NULL },                 /* CI */
    {  ConvertCI4,      ConvertCI8,     ConvertTexels,      NULL },                 /* IA */
    {  ConvertCI4,      ConvertCI8,     ConvertTexels,      NULL },                 /* I */
    {  NULL,            NULL,           NULL,               NULL },                 /* ? */
    {  NULL,            NULL,           NULL,               NULL },                 /* ? */
    {  NULL,            NULL,           NULL,               NULL }                  /* ? */
};

/* Whether the texels go through the palette: as the tile has it, the RDP's mode;
 * what Rice loads itself says it in TLutFmt, and only of 4 and 8 bits */
static bool Paletted(const TxtrInfo *tinfo)
{
    return tinfo->TLutFmt >= TLUT_FMT_RGBA16 && (tinfo->tileNo >= 0 || tinfo->Size < G_IM_SIZ_16b);
}

/* pixel (@x, @y) of a texture of CI, of 4 or 8 bits of RGBA, or of any 16 bits
 * through the palette, as the RDP makes it. Without one, eight bits are intensity
 * and alpha; four are both halves of eight, or with CI the lower one, the
 * palette's number the upper; of 16 the first eight are red and blue, the second
 * green and alpha */
uint32_t ReadTexel(const TxtrInfo *tinfo, uint32_t x, uint32_t y)
{
    const bool tmem = RiceConfig_UseFullTMEM() && tinfo->tileNo >= 0;
    const bool round = tinfo->tileNo >= 0 && tinfo->Round;
    uint32_t at, first, second = 0;

    if (round)
    {
        const struct gDPTile *tile = &gDP.tiles[tinfo->tileNo];
        if (tinfo->Size == G_IM_SIZ_32b)
        {
            at = ((tile->tmem + y * tile->line) * 16 + x * 4) ^ ((y & 1) << 3);
            return COLOR_RGBA(RiceTMEM_Byte(tinfo, at), RiceTMEM_Byte(tinfo, at + 1),
                    RiceTMEM_Byte(tinfo, at + 2), RiceTMEM_Byte(tinfo, at + 3));
        }
        at = ((tile->tmem + y * tile->line) * 8 + ((x << tinfo->Size) >> 1)) ^ ((y & 1) << 2);
        first = RiceTMEM_Byte(tinfo, at);
        if (tinfo->Size == G_IM_SIZ_16b)
            second = RiceTMEM_Byte(tinfo, at + 1);
    }
    else if (tmem)
    {
        const struct gDPTile *tile = &gDP.tiles[tinfo->tileNo];
        at = ((tile->tmem + y * tile->line) * 8 + ((x << tinfo->Size) >> 1)) ^ ((y & 1) << 2);
        first = g_Tmem.g_Tmem8bit[at & 0xFFF];
        if (tinfo->Size == G_IM_SIZ_16b)
            second = g_Tmem.g_Tmem8bit[(at + 1) & 0xFFF];
    }
    else
    {
        const uint8_t *src = (const uint8_t*)tinfo->pPhysicalAddress;
        at = ((y + tinfo->TopToLoad) * tinfo->Pitch + (((tinfo->LeftToLoad + x) << tinfo->Size) >> 1))
            ^ ((tinfo->bSwapped && (y & 1)) ? 4 : 0);
        if (at + 2 > g_dwRamSize - tinfo->Address)
            return 0;
        first = src[at ^ 3];
        if (tinfo->Size == G_IM_SIZ_16b)
            second = src[(at + 1) ^ 3];
    }
    if (tinfo->Size == G_IM_SIZ_4b)
        first = ((x + (tmem ? 0 : tinfo->LeftToLoad)) & 1) ? first & 0xF : first >> 4;

    if (Paletted(tinfo))
    {
        uint16_t entry;
        if (tmem)
            entry = g_Tmem.g_Tmem16bit[0x400 + (((tinfo->Size == G_IM_SIZ_4b ? tinfo->Palette << 4 : 0) + first) << 2)];
        else
            entry = ((const uint16_t*)tinfo->PalAddress)[first ^ 1];
        return tinfo->TLutFmt == TLUT_FMT_IA16 ? ConvertIA16ToRGBA(entry) : Convert555ToRGBA(entry);
    }
    /* those that have conversions of their own where they do not go round */
    if (round && tinfo->Format == G_IM_FMT_RGBA && tinfo->Size == G_IM_SIZ_16b)
        return Convert555ToRGBA((uint16_t)(first << 8 | second));
    if (round && tinfo->Format == G_IM_FMT_IA)
    {
        if (tinfo->Size == G_IM_SIZ_4b)
            return ConvertIA4ToRGBA((uint8_t)first);
        if (tinfo->Size == G_IM_SIZ_8b)
        {
            second = FourToEight[first & 0xF];
            first  = FourToEight[first >> 4];
        }
        return COLOR_RGBA(first, first, first, second);
    }
    if (tinfo->Size == G_IM_SIZ_16b)
        return COLOR_RGBA(first, second, first, second);
    if (tinfo->Size == G_IM_SIZ_4b)
        first |= (tinfo->Format == G_IM_FMT_CI ? tinfo->Palette & 0xF : first) << 4;
    return COLOR_RGBA(first, first, first, first);
}

void ConvertTexels(CTexture *pTexture, const TxtrInfo *tinfo)
{
    DrawInfo dInfo;
    uint32_t x, y;

    /* what Rice loads itself of 16 bits is no palette's */
    if (tinfo->Size == G_IM_SIZ_16b && tinfo->tileNo < 0 && tinfo->Format != G_IM_FMT_CI)
    {
        if (tinfo->Format == G_IM_FMT_RGBA)
            ConvertRGBA16(pTexture, tinfo);
        else
            ConvertIA16(pTexture, tinfo);
        return;
    }
    if (!CTexture_StartUpdate(pTexture, &dInfo))
        return;

    for (y = 0; y < tinfo->HeightToLoad; y++)
    {
        uint32_t *dst = (uint32_t *)((uint8_t *)dInfo.lpSurface + y * dInfo.lPitch);
        for (x = 0; x < tinfo->WidthToLoad; x++)
            dst[x] = ReadTexel(tinfo, x, y);
    }

    CTexture_EndUpdate(pTexture);
    CTexture_SetOthersVariables(pTexture);
}

void ConvertRGBA16(CTexture *pTexture, const TxtrInfo *tinfo)
{
    DrawInfo dInfo;

    /* Copy of the base pointer */
    uint16_t * pSrc = (uint16_t*)(tinfo->pPhysicalAddress);

    uint8_t * pByteSrc = (uint8_t *)pSrc;
    uint32_t nFiddle;
    if (!CTexture_StartUpdate(pTexture, &dInfo))
        return;


    if (tinfo->bSwapped)
    {
        uint32_t y;
        for (y = 0; y < tinfo->HeightToLoad; y++)
        {
            uint32_t *dwDst;
            uint32_t dwWordOffset;
            uint32_t x;
            if ((y&1) == 0)
                nFiddle = 0x2;
            else
                nFiddle = 0x2 | 0x4;

            /* dwDst points to start of destination row */
            dwDst = (uint32_t *)((uint8_t *)dInfo.lpSurface + y*dInfo.lPitch);

            /* DWordOffset points to the current dword we're looking at */
            /* (process 2 pixels at a time). May be a problem if we don't start on even pixel */
            dwWordOffset = ((y+tinfo->TopToLoad) * tinfo->Pitch) + (tinfo->LeftToLoad * 2);

            for (x = 0; x < tinfo->WidthToLoad; x++)
            {
                uint16_t w = *(uint16_t *)&pByteSrc[dwWordOffset ^ nFiddle];

                dwDst[x] = Convert555ToRGBA(w);

                /* Increment word offset to point to the next two pixels */
                dwWordOffset += 2;
            }
        }
    }
    else
    {
        uint32_t y;
        for (y = 0; y < tinfo->HeightToLoad; y++)
        {
            /* dwDst points to start of destination row */
            uint32_t * dwDst = (uint32_t *)((uint8_t *)dInfo.lpSurface + y*dInfo.lPitch);

            /* DWordOffset points to the current dword we're looking at */
            /* (process 2 pixels at a time). May be a problem if we don't start on even pixel */
            uint32_t dwWordOffset = ((y+tinfo->TopToLoad) * tinfo->Pitch) + (tinfo->LeftToLoad * 2);
            uint32_t x;

            for (x = 0; x < tinfo->WidthToLoad; x++)
            {
                uint16_t w = *(uint16_t *)&pByteSrc[dwWordOffset ^ 0x2];

                dwDst[x] = Convert555ToRGBA(w);

                /* Increment word offset to point to the next two pixels */
                dwWordOffset += 2;
            }
        }
    }

    CTexture_EndUpdate(pTexture);
    CTexture_SetOthersVariables(pTexture);
}

void ConvertRGBA32(CTexture *pTexture, const TxtrInfo *tinfo)
{
    DrawInfo dInfo;
    uint32_t *pSrc;
    if (!CTexture_StartUpdate(pTexture, &dInfo))
        return;

    pSrc = (uint32_t*)(tinfo->pPhysicalAddress);

    if( RiceConfig_UseFullTMEM() )
    {
        struct gDPTile *tile = tinfo->tileNo >= 0 ? &gDP.tiles[tinfo->tileNo] : NULL;

        uint32_t *pWordSrc;
        if( tinfo->tileNo >= 0 )
        {
            uint32_t y;
            pWordSrc = (uint32_t*)&g_Tmem.g_Tmem64bit[tile->tmem];

            for (y = 0; y < tinfo->HeightToLoad; y++)
            {
                uint32_t * dwDst = (uint32_t *)((uint8_t *)dInfo.lpSurface + y*dInfo.lPitch);

                uint32_t nFiddle = ( y&1 )? 0x2 : 0;
                int idx = tile->line * 4 * y;
                uint32_t x;

                for (x = 0; x < tinfo->WidthToLoad; x++, idx++)
                {
                    uint32_t w = pWordSrc[idx^nFiddle];
                    uint8_t* psw = (uint8_t*)&w;
                    uint8_t* pdw = (uint8_t*)&dwDst[x];
                    pdw[0] = psw[2];    /* Blue */
                    pdw[1] = psw[1];    /* Green */
                    pdw[2] = psw[0];    /* Red */
                    pdw[3] = psw[3];    /* Alpha */
                }
            }
        }
    }
    else
    {
        if (tinfo->bSwapped)
        {
            uint32_t y;
            for (y = 0; y < tinfo->HeightToLoad; y++)
            {
                if ((y%2) == 0)
                {
                    uint8_t *pDst = (uint8_t *)dInfo.lpSurface + y * dInfo.lPitch;
                    uint8_t *pS = (uint8_t *)pSrc + (y+tinfo->TopToLoad) * tinfo->Pitch + (tinfo->LeftToLoad*4);
                    uint32_t x;

                    for (x = 0; x < tinfo->WidthToLoad; x++)
                    {
                        pDst[0] = pS[1];    /* Blue */
                        pDst[1] = pS[2];    /* Green */
                        pDst[2] = pS[3];    /* Red */
                        pDst[3] = pS[0];    /* Alpha */
                        pS+=4;
                        pDst+=4;
                    }
                }
                else
                {
                    uint32_t *pDst = (uint32_t *)((uint8_t *)dInfo.lpSurface + y * dInfo.lPitch);
                    uint8_t *pS = (uint8_t *)pSrc;
                    int n;
                    uint32_t x;

                    n = (y+tinfo->TopToLoad) * tinfo->Pitch + (tinfo->LeftToLoad*4);
                    for (x = 0; x < tinfo->WidthToLoad; x++)
                    {
                        *pDst++ = COLOR_RGBA(pS[(n+3)^0x8],
                            pS[(n+2)^0x8],
                            pS[(n+1)^0x8],
                            pS[(n+0)^0x8]);

                        n += 4;
                    }
                }
            }
        }
        else
        {
            uint32_t y;
            for (y = 0; y < tinfo->HeightToLoad; y++)
            {
                uint8_t *pDst = (uint8_t *)dInfo.lpSurface + y * dInfo.lPitch;
                uint8_t *pS = (uint8_t *)pSrc + (y+tinfo->TopToLoad) * tinfo->Pitch + (tinfo->LeftToLoad*4);
                uint32_t x;

                for (x = 0; x < tinfo->WidthToLoad; x++)
                {
                    pDst[0] = pS[1];    /* Blue */
                    pDst[1] = pS[2];    /* Green */
                    pDst[2] = pS[3];    /* Red */
                    pDst[3] = pS[0];    /* Alpha */
                    pS+=4;
                    pDst+=4;
                }
            }
        }
    }

    CTexture_EndUpdate(pTexture);
    CTexture_SetOthersVariables(pTexture);
}

/* E.g. Dear Mario text */
/* Copy, Score etc */
void ConvertIA4(CTexture *pTexture, const TxtrInfo *tinfo)
{
    DrawInfo dInfo;
    uint32_t nFiddle;

    uint8_t * pSrc = (uint8_t*)(tinfo->pPhysicalAddress);

    if (!CTexture_StartUpdate(pTexture, &dInfo))
        return;

    if (tinfo->bSwapped)
    {
        uint32_t y;
        for (y = 0; y < tinfo->HeightToLoad; y++)
        {
            uint8_t *pDst = (uint8_t *)dInfo.lpSurface + y * dInfo.lPitch;
            uint32_t dwByteOffset;
            uint32_t x;

            /* For odd lines, swap words too */
            if ((y%2) == 0)
                nFiddle = 0x3;
            else
                nFiddle = 0x7;


            /* This may not work if X is not even? */
            dwByteOffset = (y+tinfo->TopToLoad) * tinfo->Pitch + (tinfo->LeftToLoad/2);

            if (tinfo->WidthToLoad == 1)
            {
                /* corner case */
                uint8_t b = pSrc[dwByteOffset ^ nFiddle];
                *pDst++ = ThreeToEight[(b & 0xE0) >> 5];
                *pDst++ = ThreeToEight[(b & 0xE0) >> 5];
                *pDst++ = ThreeToEight[(b & 0xE0) >> 5];
                *pDst++ = OneToEight[(b & 0x10) >> 4];
            }
            else
            for (x = 0; x < tinfo->WidthToLoad; x+=2)
            {
                /* Do two pixels at a time */
                uint8_t b = pSrc[dwByteOffset ^ nFiddle];

                /* Even */
                *pDst++ = ThreeToEight[(b & 0xE0) >> 5];
                *pDst++ = ThreeToEight[(b & 0xE0) >> 5];
                *pDst++ = ThreeToEight[(b & 0xE0) >> 5];
                *pDst++ = OneToEight[(b & 0x10) >> 4];
                /* Odd */
                *pDst++ = ThreeToEight[(b & 0x0E) >> 1];
                *pDst++ = ThreeToEight[(b & 0x0E) >> 1];
                *pDst++ = ThreeToEight[(b & 0x0E) >> 1];
                *pDst++ = OneToEight[(b & 0x01)     ];

                dwByteOffset++;
            }
        }
    }
    else
    {
        uint32_t y;
        for (y = 0; y < tinfo->HeightToLoad; y++)
        {
            uint8_t *pDst = (uint8_t *)dInfo.lpSurface + (y * dInfo.lPitch);

            /* This may not work if X is not even? */
            uint32_t dwByteOffset = (y+tinfo->TopToLoad) * tinfo->Pitch + (tinfo->LeftToLoad/2);
            uint32_t x;

            if (tinfo->WidthToLoad == 1)
            {
                /* corner case */
                uint8_t b = pSrc[dwByteOffset ^ 0x3];
                *pDst++ = ThreeToEight[(b & 0xE0) >> 5];
                *pDst++ = ThreeToEight[(b & 0xE0) >> 5];
                *pDst++ = ThreeToEight[(b & 0xE0) >> 5];
                *pDst++ = OneToEight[(b & 0x10) >> 4];
            }
            else
            for (x = 0; x < tinfo->WidthToLoad; x+=2)
            {
                /* Do two pixels at a time */
                uint8_t b = pSrc[dwByteOffset ^ 0x3];

                /* Even */
                *pDst++ = ThreeToEight[(b & 0xE0) >> 5];
                *pDst++ = ThreeToEight[(b & 0xE0) >> 5];
                *pDst++ = ThreeToEight[(b & 0xE0) >> 5];
                *pDst++ = OneToEight[(b & 0x10) >> 4];
                /* Odd */
                *pDst++ = ThreeToEight[(b & 0x0E) >> 1];
                *pDst++ = ThreeToEight[(b & 0x0E) >> 1];
                *pDst++ = ThreeToEight[(b & 0x0E) >> 1];
                *pDst++ = OneToEight[(b & 0x01)     ];

                dwByteOffset++;
            }
        }
    }

    CTexture_EndUpdate(pTexture);
    CTexture_SetOthersVariables(pTexture);

}

/* E.g Mario's head textures */
void ConvertIA8(CTexture *pTexture, const TxtrInfo *tinfo)
{
    DrawInfo dInfo;
    uint32_t nFiddle;

    uint8_t * pSrc = (uint8_t*)(tinfo->pPhysicalAddress);

    if (!CTexture_StartUpdate(pTexture, &dInfo))
        return;

    if (tinfo->bSwapped)
    {
        uint32_t y;
        for (y = 0; y < tinfo->HeightToLoad; y++)
        {
            uint8_t *pDst;
            uint32_t dwByteOffset;
            uint32_t x;
            /* For odd lines, swap words too */
            if ((y%2) == 0)
                nFiddle = 0x3;
            else
                nFiddle = 0x7;

            pDst = (uint8_t *)dInfo.lpSurface + y * dInfo.lPitch;
            /* Points to current byte */
            dwByteOffset = ((y+tinfo->TopToLoad) * tinfo->Pitch) + tinfo->LeftToLoad;

            for (x = 0; x < tinfo->WidthToLoad; x++)
            {
                uint8_t b = pSrc[dwByteOffset ^ nFiddle];
                uint8_t I = FourToEight[(b & 0xf0)>>4];

                *pDst++ = I;
                *pDst++ = I;
                *pDst++ = I;
                *pDst++ = FourToEight[(b & 0x0f)   ];

                dwByteOffset++;
            }
        }
    }
    else
    {
        const uint8_t* FourToEightArray = &FourToEight[0];
        uint32_t y;
        for (y = 0; y < tinfo->HeightToLoad; y++)
        {
            uint8_t *pDst = (uint8_t *)dInfo.lpSurface + y * dInfo.lPitch;

            /* Points to current byte */
            uint32_t dwByteOffset = ((y+tinfo->TopToLoad) * tinfo->Pitch) + tinfo->LeftToLoad;
            uint32_t x;

            for (x = 0; x < tinfo->WidthToLoad; x++)
            {
                uint8_t b = pSrc[(dwByteOffset++) ^ 0x3];
                uint8_t I = *(FourToEightArray+(b>>4));

                *pDst++ = I;
                *pDst++ = I;
                *pDst++ = I;
                *pDst++ = *(FourToEightArray+(b&0xF));
            }
        }
    }

    CTexture_EndUpdate(pTexture);
    CTexture_SetOthersVariables(pTexture);

}

/* E.g. camera's clouds, shadows */
void ConvertIA16(CTexture *pTexture, const TxtrInfo *tinfo)
{
    DrawInfo dInfo;
    uint32_t nFiddle;

    uint16_t * pSrc = (uint16_t*)(tinfo->pPhysicalAddress);
    uint8_t * pByteSrc = (uint8_t *)pSrc;

    if (!CTexture_StartUpdate(pTexture, &dInfo))
        return;

    if (tinfo->bSwapped)
    {
        uint32_t y;
        for (y = 0; y < tinfo->HeightToLoad; y++)
        {
            uint8_t *pDst = (uint8_t *)dInfo.lpSurface + y * dInfo.lPitch;
            uint32_t dwWordOffset;
            uint32_t x;

            if ((y%2) == 0)
                nFiddle = 0x2;
            else
                nFiddle = 0x4 | 0x2;

            /* Points to current word */
            dwWordOffset = ((y+tinfo->TopToLoad) * tinfo->Pitch) + (tinfo->LeftToLoad * 2);

            for (x = 0; x < tinfo->WidthToLoad; x++)
            {
                uint16_t w = *(uint16_t *)&pByteSrc[dwWordOffset^nFiddle];

                *pDst++ = (uint8_t)(w >> 8);
                *pDst++ = (uint8_t)(w >> 8);
                *pDst++ = (uint8_t)(w >> 8);
                *pDst++ = (uint8_t)(w & 0xFF);

                dwWordOffset += 2;
            }
        }
    }
    else
    {
        uint32_t y;
        for (y = 0; y < tinfo->HeightToLoad; y++)
        {
            uint8_t *pDst = (uint8_t *)dInfo.lpSurface + y * dInfo.lPitch;

            /* Points to current word */
            uint32_t dwWordOffset = ((y+tinfo->TopToLoad) * tinfo->Pitch) + (tinfo->LeftToLoad * 2);
            uint32_t x;

            for (x = 0; x < tinfo->WidthToLoad; x++)
            {
                uint16_t w = *(uint16_t *)&pByteSrc[dwWordOffset^0x2];

                *pDst++ = (uint8_t)(w >> 8);
                *pDst++ = (uint8_t)(w >> 8);
                *pDst++ = (uint8_t)(w >> 8);
                *pDst++ = (uint8_t)(w & 0xFF);

                dwWordOffset += 2;
            }
        }
    }


    CTexture_EndUpdate(pTexture);
    CTexture_SetOthersVariables(pTexture);
}



/* Used by MarioKart */
void ConvertI4(CTexture *pTexture, const TxtrInfo *tinfo)
{
    DrawInfo dInfo;
    uint32_t nFiddle;

    uint8_t * pSrc = (uint8_t*)(tinfo->pPhysicalAddress);

    if (!CTexture_StartUpdate(pTexture, &dInfo))
        return;

    if (tinfo->bSwapped)
    {
        uint32_t y;
        for (y = 0; y < tinfo->HeightToLoad; y++)
        {
            uint8_t *pDst = (uint8_t *)dInfo.lpSurface + y * dInfo.lPitch;

            /* Might not work with non-even starting X */
            uint32_t dwByteOffset = ((y+tinfo->TopToLoad) * tinfo->Pitch) + (tinfo->LeftToLoad / 2);
            uint32_t x;

            /* For odd lines, swap words too */
            if( !conkerSwapHack || (y&4) == 0 )
            {
                if ((y%2) == 0)
                    nFiddle = 0x3;
                else
                    nFiddle = 0x7;
            }
            else
            {
                if ((y%2) == 1)
                    nFiddle = 0x3;
                else
                    nFiddle = 0x7;
            }

            if (tinfo->WidthToLoad == 1)
            {
                /* corner case */
                uint8_t b = pSrc[dwByteOffset ^ nFiddle];
                *pDst++ = FourToEight[(b & 0xF0)>>4];
                *pDst++ = FourToEight[(b & 0xF0)>>4];
                *pDst++ = FourToEight[(b & 0xF0)>>4];
                *pDst++ = FourToEight[(b & 0xF0)>>4];
            }
            else
            for (x = 0; x < tinfo->WidthToLoad; x+=2)
            {
                /* two pixels at a time */
                uint8_t b = pSrc[dwByteOffset ^ nFiddle];

                /* Even */
                *pDst++ = FourToEight[(b & 0xF0)>>4];   /* Other implementations seem to or in (b&0xF0)>>4 */
                *pDst++ = FourToEight[(b & 0xF0)>>4]; /* why? */
                *pDst++ = FourToEight[(b & 0xF0)>>4];
                *pDst++ = FourToEight[(b & 0xF0)>>4];
                /* Odd */
                *pDst++ = FourToEight[(b & 0x0F)];
                *pDst++ = FourToEight[(b & 0x0F)];
                *pDst++ = FourToEight[(b & 0x0F)];
                *pDst++ = FourToEight[(b & 0x0F)];

                dwByteOffset++;
            }
        }

        conkerSwapHack = false;
    }
    else
    {
        uint32_t y;
        for (y = 0; y < tinfo->HeightToLoad; y++)
        {
            uint8_t *pDst = (uint8_t *)dInfo.lpSurface + y * dInfo.lPitch;

            /* Might not work with non-even starting X */
            uint32_t dwByteOffset = ((y+tinfo->TopToLoad) * tinfo->Pitch) + (tinfo->LeftToLoad / 2);
            uint32_t x;

            if (tinfo->WidthToLoad == 1)
            {
                /* corner case */
                uint8_t b = pSrc[dwByteOffset ^ 0x3];
                *pDst++ = FourToEight[(b & 0xF0)>>4];
                *pDst++ = FourToEight[(b & 0xF0)>>4];
                *pDst++ = FourToEight[(b & 0xF0)>>4];
                *pDst++ = FourToEight[(b & 0xF0)>>4];
            }
            else
            for (x = 0; x < tinfo->WidthToLoad; x+=2)
            {
                /* two pixels at a time */
                uint8_t b = pSrc[dwByteOffset ^ 0x3];

                /* Even */
                *pDst++ = FourToEight[(b & 0xF0)>>4];   /* Other implementations seem to or in (b&0xF0)>>4 */
                *pDst++ = FourToEight[(b & 0xF0)>>4]; /* why? */
                *pDst++ = FourToEight[(b & 0xF0)>>4];
                *pDst++ = FourToEight[(b & 0xF0)>>4];
                /* Odd */
                *pDst++ = FourToEight[(b & 0x0F)];
                *pDst++ = FourToEight[(b & 0x0F)];
                *pDst++ = FourToEight[(b & 0x0F)];
                *pDst++ = FourToEight[(b & 0x0F)];

                dwByteOffset++;
            }
        }
    }

    CTexture_EndUpdate(pTexture);
    CTexture_SetOthersVariables(pTexture);
}

/* Used by MarioKart */
void ConvertI8(CTexture *pTexture, const TxtrInfo *tinfo)
{
    DrawInfo dInfo;
    uint32_t nFiddle;

    int64_t pSrc = (int64_t) tinfo->pPhysicalAddress;
    if (!CTexture_StartUpdate(pTexture, &dInfo))
        return;

    if (tinfo->bSwapped)
    {
        uint32_t y;
        for (y = 0; y < tinfo->HeightToLoad; y++)
        {
            uint8_t *pDst;
            uint32_t dwByteOffset;
            uint32_t x;
            if ((y%2) == 0)
                nFiddle = 0x3;
            else
                nFiddle = 0x7;

            pDst = (uint8_t *)dInfo.lpSurface + y * dInfo.lPitch;

            dwByteOffset = ((y+tinfo->TopToLoad) * tinfo->Pitch) + tinfo->LeftToLoad;

            for (x = 0; x < tinfo->WidthToLoad; x++)
            {
                uint8_t b = *(uint8_t*)((pSrc+dwByteOffset)^nFiddle);

                *pDst++ = b;
                *pDst++ = b;
                *pDst++ = b;
                *pDst++ = b;        /* Alpha not 255? */

                dwByteOffset++;
            }
        }
    }
    else
    {
        uint32_t y;
        for (y = 0; y < tinfo->HeightToLoad; y++)
        {
            uint8_t *pDst = (uint8_t *)dInfo.lpSurface + y * dInfo.lPitch;

            uint32_t dwByteOffset = ((y+tinfo->TopToLoad) * tinfo->Pitch) + tinfo->LeftToLoad;
            uint32_t x;

            for (x = 0; x < tinfo->WidthToLoad; x++)
            {
                uint8_t b = *(uint8_t*)((pSrc+dwByteOffset)^0x3);

                *pDst++ = b;
                *pDst++ = b;
                *pDst++ = b;
                *pDst++ = b;        /* Alpha not 255? */

                dwByteOffset++;
            }
        }
    }

    CTexture_EndUpdate(pTexture);
    CTexture_SetOthersVariables(pTexture);

}

/* ***************************************************************************** */
/* Convert CI4 images. We need to switch on the palette type */
/* ***************************************************************************** */
void ConvertCI4( CTexture * p_texture, const TxtrInfo *tinfo )
{
    if ( tinfo->TLutFmt == TLUT_FMT_RGBA16 )
    {
        ConvertCI4_RGBA16( p_texture, tinfo );
    }
    else if ( tinfo->TLutFmt == TLUT_FMT_IA16 )
    {
        ConvertCI4_IA16( p_texture, tinfo );
    }
    else
        ConvertTexels( p_texture, tinfo );
}

/* ***************************************************************************** */
/* Convert CI8 images. We need to switch on the palette type */
/* ***************************************************************************** */
void ConvertCI8( CTexture * p_texture, const TxtrInfo *tinfo )
{
    if ( tinfo->TLutFmt == TLUT_FMT_RGBA16 )
    {
        ConvertCI8_RGBA16( p_texture, tinfo );
    }
    else if ( tinfo->TLutFmt == TLUT_FMT_IA16 )
    {
        ConvertCI8_IA16( p_texture, tinfo );
    }
    else
        ConvertTexels( p_texture, tinfo );
}

/* Used by Starfox intro */
void ConvertCI4_RGBA16(CTexture *pTexture, const TxtrInfo *tinfo)
{
    DrawInfo dInfo;
    uint32_t nFiddle;

    uint8_t * pSrc = (uint8_t*)(tinfo->pPhysicalAddress);
    uint16_t * pPal = (uint16_t *)tinfo->PalAddress;

    if (!CTexture_StartUpdate(pTexture, &dInfo))
        return;

    if (tinfo->bSwapped)
    {
        uint32_t y;
        for (y = 0; y <  tinfo->HeightToLoad; y++)
        {
            uint32_t *pDst;
            uint32_t dwByteOffset;
            uint32_t x;
            if ((y%2) == 0)
                nFiddle = 0x3;
            else
                nFiddle = 0x7;

            pDst = (uint32_t *)((uint8_t *)dInfo.lpSurface + y * dInfo.lPitch);

            dwByteOffset = ((y+tinfo->TopToLoad) * tinfo->Pitch);

            if (tinfo->WidthToLoad == 1)
            {
                /* corner case */
                uint8_t b = pSrc[dwByteOffset ^ nFiddle];
                uint8_t bhi = (b&0xf0)>>4;
                *pDst = Convert555ToRGBA(pPal[bhi^1]);    /* Remember palette is in different endian order! */
            }
            else
            for (x = 0; x < tinfo->WidthToLoad; x+=2)
            {
                /* two at a time */
                uint8_t b = pSrc[dwByteOffset ^ nFiddle];

                uint8_t bhi = (b&0xf0)>>4;
                uint8_t blo = (b&0x0f);

                pDst[0] = Convert555ToRGBA(pPal[bhi^1]);    /* Remember palette is in different endian order! */
                pDst[1] = Convert555ToRGBA(pPal[blo^1]);    /* Remember palette is in different endian order! */

                pDst+=2;

                dwByteOffset++;
            }
        }
    }
    else
    {
        uint32_t y;
        for (y = 0; y <  tinfo->HeightToLoad; y++)
        {
            uint32_t * pDst = (uint32_t *)((uint8_t *)dInfo.lpSurface + y * dInfo.lPitch);

            uint32_t dwByteOffset = ((y+tinfo->TopToLoad) * tinfo->Pitch) + (tinfo->LeftToLoad / 2);
            uint32_t x;

            if (tinfo->WidthToLoad == 1)
            {
                /* corner case */
                uint8_t b = pSrc[dwByteOffset ^ 0x3];
                uint8_t bhi = (b&0xf0)>>4;
                *pDst = Convert555ToRGBA(pPal[bhi^1]);    /* Remember palette is in different endian order! */
            }
            else
            for (x = 0; x < tinfo->WidthToLoad; x+=2)
            {
                /* two at a time */
                uint8_t b = pSrc[dwByteOffset ^ 0x3];

                uint8_t bhi = (b&0xf0)>>4;
                uint8_t blo = (b&0x0f);

                pDst[0] = Convert555ToRGBA(pPal[bhi^1]);    /* Remember palette is in different endian order! */
                pDst[1] = Convert555ToRGBA(pPal[blo^1]);    /* Remember palette is in different endian order! */

                pDst+=2;

                dwByteOffset++;
            }
        }
    }
    CTexture_EndUpdate(pTexture);
    CTexture_SetOthersVariables(pTexture);
}

/* Used by Starfox intro */
void ConvertCI4_IA16(CTexture *pTexture, const TxtrInfo *tinfo)
{
    DrawInfo dInfo;
    uint32_t nFiddle;

    uint8_t * pSrc = (uint8_t*)(tinfo->pPhysicalAddress);

    uint16_t * pPal = (uint16_t *)tinfo->PalAddress;

    if (!CTexture_StartUpdate(pTexture, &dInfo))
        return;

    if (tinfo->bSwapped)
    {
        uint32_t y;
        for (y = 0; y <  tinfo->HeightToLoad; y++)
        {
            uint32_t *pDst;
            uint32_t dwByteOffset;
            uint32_t x;
            if ((y%2) == 0)
                nFiddle = 0x3;
            else
                nFiddle = 0x7;

            pDst = (uint32_t *)((uint8_t *)dInfo.lpSurface + y * dInfo.lPitch);

            dwByteOffset = ((y+tinfo->TopToLoad) * tinfo->Pitch) + (tinfo->LeftToLoad / 2);

            if (tinfo->WidthToLoad == 1)
            {
                /* corner case */
                uint8_t b = pSrc[dwByteOffset ^ nFiddle];
                uint8_t bhi = (b&0xf0)>>4;
                *pDst = ConvertIA16ToRGBA(pPal[bhi^1]);   /* Remember palette is in different endian order! */
            }
            else
            for (x = 0; x < tinfo->WidthToLoad; x+=2)
            {
                /* two at a time */
                uint8_t b = pSrc[dwByteOffset ^ nFiddle];

                uint8_t bhi = (b&0xf0)>>4;
                uint8_t blo = (b&0x0f);

                pDst[0] = ConvertIA16ToRGBA(pPal[bhi^1]);   /* Remember palette is in different endian order! */
                pDst[1] = ConvertIA16ToRGBA(pPal[blo^1]);   /* Remember palette is in different endian order! */

                pDst+=2;

                dwByteOffset++;
            }
        }
    }
    else
    {
        uint32_t y;
        for (y = 0; y <  tinfo->HeightToLoad; y++)
        {
            uint32_t * pDst = (uint32_t *)((uint8_t *)dInfo.lpSurface + y * dInfo.lPitch);

            uint32_t dwByteOffset = ((y+tinfo->TopToLoad) * tinfo->Pitch) + (tinfo->LeftToLoad / 2);
            uint32_t x;

            if (tinfo->WidthToLoad == 1)
            {
                /* corner case */
                uint8_t b = pSrc[dwByteOffset ^ 0x3];
                uint8_t bhi = (b&0xf0)>>4;
                *pDst = ConvertIA16ToRGBA(pPal[bhi^1]);   /* Remember palette is in different endian order! */
            }
            else
            for (x = 0; x < tinfo->WidthToLoad; x+=2)
            {
                /* two pixels at a time */
                uint8_t b = pSrc[dwByteOffset ^ 0x3];

                uint8_t bhi = (b&0xf0)>>4;
                uint8_t blo = (b&0x0f);

                pDst[0] = ConvertIA16ToRGBA(pPal[bhi^1]);   /* Remember palette is in different endian order! */
                pDst[1] = ConvertIA16ToRGBA(pPal[blo^1]);   /* Remember palette is in different endian order! */

                pDst+=2;

                dwByteOffset++;
            }
        }
    }
    CTexture_EndUpdate(pTexture);
    CTexture_SetOthersVariables(pTexture);
}


/* Used by MarioKart for Cars etc */
void ConvertCI8_RGBA16(CTexture *pTexture, const TxtrInfo *tinfo)
{
    DrawInfo dInfo;
    uint32_t nFiddle;

    uint8_t * pSrc = (uint8_t*)(tinfo->pPhysicalAddress);

    uint16_t * pPal = (uint16_t *)tinfo->PalAddress;

    if (!CTexture_StartUpdate(pTexture, &dInfo))
        return;

    if (tinfo->bSwapped)
    {
        uint32_t y;
        for (y = 0; y < tinfo->HeightToLoad; y++)
        {
            uint32_t *pDst;
            uint32_t dwByteOffset;
            uint32_t x;
            if ((y%2) == 0)
                nFiddle = 0x3;
            else
                nFiddle = 0x7;

            pDst = (uint32_t *)((uint8_t *)dInfo.lpSurface + y * dInfo.lPitch);

            dwByteOffset = ((y+tinfo->TopToLoad) * tinfo->Pitch) + tinfo->LeftToLoad;

            for (x = 0; x < tinfo->WidthToLoad; x++)
            {
                uint8_t b = pSrc[dwByteOffset ^ nFiddle];

                *pDst++ = Convert555ToRGBA(pPal[b^1]);  /* Remember palette is in different endian order! */

                dwByteOffset++;
            }
        }
    }
    else
    {
        uint32_t y;
        for (y = 0; y < tinfo->HeightToLoad; y++)
        {
            uint32_t *pDst = (uint32_t *)((uint8_t *)dInfo.lpSurface + y * dInfo.lPitch);

            int dwByteOffset = ((y+tinfo->TopToLoad) * tinfo->Pitch) + tinfo->LeftToLoad;
            uint32_t x;

            for (x = 0; x < tinfo->WidthToLoad; x++)
            {
                uint8_t b = pSrc[dwByteOffset ^ 0x3];

                *pDst++ = Convert555ToRGBA(pPal[b^1]);  /* Remember palette is in different endian order! */

                dwByteOffset++;
            }
        }
    }

    CTexture_EndUpdate(pTexture);
    CTexture_SetOthersVariables(pTexture);

}


/* Used by MarioKart for Cars etc */
void ConvertCI8_IA16(CTexture *pTexture, const TxtrInfo *tinfo)
{
    DrawInfo dInfo;
    uint32_t nFiddle;

    uint8_t * pSrc = (uint8_t*)(tinfo->pPhysicalAddress);

    uint16_t * pPal = (uint16_t *)tinfo->PalAddress;

    if (!CTexture_StartUpdate(pTexture, &dInfo))
        return;

    if (tinfo->bSwapped)
    {
        uint32_t y;
        for (y = 0; y < tinfo->HeightToLoad; y++)
        {
            uint32_t *pDst;
            uint32_t dwByteOffset;
            uint32_t x;
            if ((y%2) == 0)
                nFiddle = 0x3;
            else
                nFiddle = 0x7;

            pDst = (uint32_t *)((uint8_t *)dInfo.lpSurface + y * dInfo.lPitch);

            dwByteOffset = ((y+tinfo->TopToLoad) * tinfo->Pitch) + tinfo->LeftToLoad;

            for (x = 0; x < tinfo->WidthToLoad; x++)
            {
                uint8_t b = pSrc[dwByteOffset ^ nFiddle];

                *pDst++ = ConvertIA16ToRGBA(pPal[b^1]); /* Remember palette is in different endian order! */

                dwByteOffset++;
            }
        }
    }
    else
    {
        uint32_t y;
        for (y = 0; y < tinfo->HeightToLoad; y++)
        {
            uint32_t *pDst = (uint32_t *)((uint8_t *)dInfo.lpSurface + y * dInfo.lPitch);

            uint32_t dwByteOffset = ((y+tinfo->TopToLoad) * tinfo->Pitch) + tinfo->LeftToLoad;
            uint32_t x;

            for (x = 0; x < tinfo->WidthToLoad; x++)
            {
                uint8_t b = pSrc[dwByteOffset ^ 0x3];

                *pDst++ = ConvertIA16ToRGBA(pPal[b^1]); /* Remember palette is in different endian order! */

                dwByteOffset++;
            }
        }
    }

    CTexture_EndUpdate(pTexture);
    CTexture_SetOthersVariables(pTexture);
}

/* texel (@x, @y) of a YUV texture, as Y << 16 | V << 8 | U */
uint32_t ReadYUV(const TxtrInfo *tinfo, uint32_t x, uint32_t y)
{
    if (RiceConfig_UseFullTMEM() && tinfo->tileNo >= 0)
    {
        const struct gDPTile *tile = &gDP.tiles[tinfo->tileNo];
        return rdp_yuv_texel((const uint8_t*)&g_Tmem, tile->tmem + y * tile->line, x, y);
    }
    else
    {
        /* a load that swaps nothing leaves the odd lines as RDRAM has them:
         * each four texels in the next four's place, those in theirs */
        const uint32_t s   = x ^ ((tinfo->bSwapped && (y & 1)) ? 4 : 0);
        const uint32_t at  = (y + tinfo->TopToLoad) * tinfo->Pitch + ((tinfo->LeftToLoad + s) & ~1u) * 2;
        const uint8_t *src = (const uint8_t*)tinfo->pPhysicalAddress;

        if (at + 4 > g_dwRamSize - tinfo->Address)
            return 0x008080; /* black */
        return (uint32_t)src[(at + 1 + (s & 1) * 2) ^ 3] << 16 | (uint32_t)src[(at + 2) ^ 3] << 8 | src[at ^ 3];
    }
}

/* what the combiner gets of a YUV texture (rdp_yuv.h) */
int YUVMode(const TxtrInfo *tinfo)
{
    return rdp_yuv_mode(gDP.otherMode.h, tinfo->tileNo > (int)gRSP.curTile);
}

/* and of one that is not: what Rice loads itself is as it is */
int RGBMode(const TxtrInfo *tinfo)
{
    return tinfo->tileNo < 0 ? RDP_YUV_RAW : rdp_rgb_mode(gDP.otherMode.h, tinfo->tileNo > (int)gRSP.curTile);
}

/* the texels of a texture that is not YUV by such a @mode, in place */
void ConvertRGB(CTexture *pTexture, const TxtrInfo *tinfo, int mode)
{
    DrawInfo dInfo;
    uint32_t x, y;
    if (mode == RDP_YUV_RAW || !CTexture_StartUpdate(pTexture, &dInfo))
        return;

    for (y = 0; y < tinfo->HeightToLoad; y++)
    {
        uint8_t *row = (uint8_t *)dInfo.lpSurface + y * dInfo.lPitch;
        if (CTexture_GetSurfaceFormat(pTexture) == TEXTURE_FMT_A8R8G8B8)
            rdp_rgb_convert((uint32_t *)row, tinfo->WidthToLoad, mode, 16,
                    gDP.convert.k0, gDP.convert.k1, gDP.convert.k2, gDP.convert.k3);
        else
        {
            uint16_t *texels = (uint16_t *)row;
            for (x = 0; x < tinfo->WidthToLoad; x++)
            {
                const uint32_t t = texels[x];
                uint32_t c = ((t & 0xF000) << 12 | (t & 0xF00) << 8 | (t & 0xF0) << 4 | (t & 0xF)) * 0x11u;
                rdp_rgb_convert(&c, 1, mode, 16, gDP.convert.k0, gDP.convert.k1, gDP.convert.k2, gDP.convert.k3);
                texels[x] = (uint16_t)((c >> 28) << 12 | (c >> 20 & 0xF) << 8 | (c >> 12 & 0xF) << 4 | (c >> 4 & 0xF));
            }
        }
    }

    CTexture_EndUpdate(pTexture);
}

void ConvertYUV(CTexture *pTexture, const TxtrInfo *tinfo)
{
    const int mode = YUVMode(tinfo);
    DrawInfo dInfo;
    uint32_t x, y;
    if (!CTexture_StartUpdate(pTexture, &dInfo))
        return;

    for (y = 0; y < tinfo->HeightToLoad; y++)
    {
        uint32_t *dst = (uint32_t *)((uint8_t *)dInfo.lpSurface + y * dInfo.lPitch);

        for (x = 0; x < tinfo->WidthToLoad; x++)
        {
            const uint32_t c = rdp_yuv_rgba(ReadYUV(tinfo, x, y), mode,
                    gDP.convert.k0, gDP.convert.k1, gDP.convert.k2, gDP.convert.k3);
            dst[x] = COLOR_RGBA(c & 0xFF, c >> 8 & 0xFF, c >> 16 & 0xFF, c >> 24);
        }
    }

    CTexture_EndUpdate(pTexture);
    CTexture_SetOthersVariables(pTexture);
}



/* Used by Starfox intro */
void Convert4b(CTexture *pTexture, const TxtrInfo *tinfo)
{
    DrawInfo dInfo;
    uint32_t textTlut;
    uint16_t *pPal;
    struct gDPTile *tile;
    uint8_t *pByteSrc;
    uint32_t y;

    /* neither a palette nor I or IA */
    if( tinfo->Format <= G_IM_FMT_CI && RiceRDP_TextTlut() < 2 )
    {
        ConvertTexels(pTexture, tinfo);
        return;
    }
    if (!CTexture_StartUpdate(pTexture, &dInfo))
        return;

    textTlut = RiceRDP_TextTlut();

    pPal = (uint16_t *)tinfo->PalAddress;

    tile = tinfo->tileNo >= 0 ? &gDP.tiles[tinfo->tileNo] : NULL;

    pByteSrc = tinfo->tileNo >= 0 ? (uint8_t*)&g_Tmem.g_Tmem64bit[tile->tmem] : (uint8_t*)(tinfo->pPhysicalAddress);

    for (y = 0; y < tinfo->HeightToLoad; y++)
    {
        uint32_t nFiddle;
        uint32_t *pDst;
        int idx;
        uint32_t x;
        if( tinfo->tileNo < 0 )
        {
            if (tinfo->bSwapped)
            {
                if ((y%2) == 0)
                    nFiddle = 0x3;
                else
                    nFiddle = 0x7;
            }
            else
                nFiddle = 3;
        }
        else
            nFiddle = ( y&1 )? 0x4 : 0;

        pDst = (uint32_t *)((uint8_t *)dInfo.lpSurface + y * dInfo.lPitch);
        idx = tinfo->tileNo>=0 ? tile->line * 8 * y : ((y+tinfo->TopToLoad) * tinfo->Pitch) + (tinfo->LeftToLoad / 2);

        if (tinfo->WidthToLoad == 1)
        {
            /* corner case */
            uint8_t b = pByteSrc[idx^nFiddle];
            uint8_t bhi = (b&0xf0)>>4;
            if( textTlut>=2 || ( tinfo->Format != G_IM_FMT_IA && tinfo->Format != G_IM_FMT_I) )
            {
                if( tinfo->TLutFmt == TLUT_FMT_IA16 )
                {
                    if( tinfo->tileNo>=0 )
                        *pDst = ConvertIA16ToRGBA(g_Tmem.g_Tmem16bit[0x400+tinfo->Palette*0x40+(bhi<<2)]);
                    else
                        *pDst = ConvertIA16ToRGBA(pPal[bhi^1]);
                }
                else
                {
                    if( tinfo->tileNo>=0 )
                        *pDst = Convert555ToRGBA(g_Tmem.g_Tmem16bit[0x400+tinfo->Palette*0x40+(bhi<<2)]);
                    else
                        *pDst = Convert555ToRGBA(pPal[bhi^1]);
                }
            }
            else if( tinfo->Format == G_IM_FMT_IA )
                *pDst = ConvertIA4ToRGBA(b>>4);
            else    /* if( tinfo->Format == G_IM_FMT_I ) */
                *pDst = ConvertI4ToRGBA(b>>4);
        }
        else
        for (x = 0; x < tinfo->WidthToLoad; x+=2, idx++)
        {
            /* two pixels at a time */
            uint8_t b = pByteSrc[idx^nFiddle];
            uint8_t bhi = (b&0xf0)>>4;
            uint8_t blo = (b&0x0f);

            if( textTlut>=2 || ( tinfo->Format != G_IM_FMT_IA && tinfo->Format != G_IM_FMT_I) )
            {
                if( tinfo->TLutFmt == TLUT_FMT_IA16 )
                {
                    if( tinfo->tileNo>=0 )
                    {
                        pDst[0] = ConvertIA16ToRGBA(g_Tmem.g_Tmem16bit[0x400+tinfo->Palette*0x40+(bhi<<2)]);
                        pDst[1] = ConvertIA16ToRGBA(g_Tmem.g_Tmem16bit[0x400+tinfo->Palette*0x40+(blo<<2)]);
                    }
                    else
                    {
                        pDst[0] = ConvertIA16ToRGBA(pPal[bhi^1]);
                        pDst[1] = ConvertIA16ToRGBA(pPal[blo^1]);
                    }
                }
                else
                {
                    if( tinfo->tileNo>=0 )
                    {
                        pDst[0] = Convert555ToRGBA(g_Tmem.g_Tmem16bit[0x400+tinfo->Palette*0x40+(bhi<<2)]);
                        pDst[1] = Convert555ToRGBA(g_Tmem.g_Tmem16bit[0x400+tinfo->Palette*0x40+(blo<<2)]);
                    }
                    else
                    {
                        pDst[0] = Convert555ToRGBA(pPal[bhi^1]);
                        pDst[1] = Convert555ToRGBA(pPal[blo^1]);
                    }
                }
            }
            else if( tinfo->Format == G_IM_FMT_IA )
            {
                pDst[0] = ConvertIA4ToRGBA(b>>4);
                pDst[1] = ConvertIA4ToRGBA(b&0xF);
            }
            else    /* if( tinfo->Format == G_IM_FMT_I ) */
            {
                pDst[0] = ConvertI4ToRGBA(b>>4);
                pDst[1] = ConvertI4ToRGBA(b&0xF);
            }
            pDst+=2;
        }
    }

    CTexture_EndUpdate(pTexture);
    CTexture_SetOthersVariables(pTexture);
}

void Convert8b(CTexture *pTexture, const TxtrInfo *tinfo)
{
    DrawInfo dInfo;
    uint32_t textTlut;
    uint16_t *pPal;
    struct gDPTile *tile;
    uint8_t *pByteSrc;
    uint32_t y;
    /* neither a palette nor I or IA */
    if( tinfo->Format <= G_IM_FMT_CI && RiceRDP_TextTlut() < 2 )
    {
        ConvertTexels(pTexture, tinfo);
        return;
    }
    if (!CTexture_StartUpdate(pTexture, &dInfo))
        return;

    textTlut = RiceRDP_TextTlut();

    pPal = (uint16_t *)tinfo->PalAddress;

    tile = tinfo->tileNo >= 0 ? &gDP.tiles[tinfo->tileNo] : NULL;

    if( tinfo->tileNo >= 0 )
    {
        pByteSrc = (uint8_t*)&g_Tmem.g_Tmem64bit[tile->tmem];
    }
    else
    {
        pByteSrc = (uint8_t*)(tinfo->pPhysicalAddress);
    }


    for (y = 0; y < tinfo->HeightToLoad; y++)
    {
        uint32_t * pDst = (uint32_t *)((uint8_t *)dInfo.lpSurface + y * dInfo.lPitch);

        uint32_t nFiddle;
        int idx;
        uint32_t x;
        if( tinfo->tileNo < 0 )
        {
            if (tinfo->bSwapped)
            {
                if ((y%2) == 0)
                    nFiddle = 0x3;
                else
                    nFiddle = 0x7;
            }
            else
                nFiddle = 3;
        }
        else
            nFiddle = ( y&1 )? 0x4 : 0;


        idx = tinfo->tileNo>=0? tile->line * 8 * y : ((y+tinfo->TopToLoad) * tinfo->Pitch) + tinfo->LeftToLoad;

        for (x = 0; x < tinfo->WidthToLoad; x++, idx++)
        {
            uint8_t b = pByteSrc[idx^nFiddle];

            if( textTlut>=2 || ( tinfo->Format != G_IM_FMT_IA && tinfo->Format != G_IM_FMT_I) )
            {
                if( tinfo->TLutFmt == TLUT_FMT_IA16 )
                {
                    if( tinfo->tileNo>=0 )
                        *pDst = ConvertIA16ToRGBA(g_Tmem.g_Tmem16bit[0x400+(b<<2)]);
                    else
                        *pDst = ConvertIA16ToRGBA(pPal[b^1]);
                }
                else
                {
                    if( tinfo->tileNo>=0 )
                        *pDst = Convert555ToRGBA(g_Tmem.g_Tmem16bit[0x400+(b<<2)]);
                    else
                        *pDst = Convert555ToRGBA(pPal[b^1]);
                }
            }
            else if( tinfo->Format == G_IM_FMT_IA )
            {
                uint8_t I = FourToEight[(b & 0xf0)>>4];
                uint8_t * pByteDst = (uint8_t*)pDst;
                pByteDst[0] = I;
                pByteDst[1] = I;
                pByteDst[2] = I;
                pByteDst[3] = FourToEight[(b & 0x0f)   ];
            }
            else    /* if( tinfo->Format == G_IM_FMT_I ) */
            {
                uint8_t * pByteDst = (uint8_t*)pDst;
                pByteDst[0] = b;
                pByteDst[1] = b;
                pByteDst[2] = b;
                pByteDst[3] = b;
            }
            pDst++;
        }
    }

    CTexture_EndUpdate(pTexture);
    CTexture_SetOthersVariables(pTexture);
}


void Convert16b(CTexture *pTexture, const TxtrInfo *tinfo)
{
    DrawInfo dInfo;
    struct gDPTile *tile;
    uint16_t *pWordSrc;
    uint32_t y;
    if( RiceRDP_TextTlut() >= 2 || tinfo->Format == G_IM_FMT_CI || tinfo->Format == G_IM_FMT_I )
    {
        ConvertTexels(pTexture, tinfo);
        return;
    }
    if (!CTexture_StartUpdate(pTexture, &dInfo))
        return;

    tile = tinfo->tileNo >= 0 ? &gDP.tiles[tinfo->tileNo] : NULL;

    if( tinfo->tileNo >= 0 )
        pWordSrc = (uint16_t*)&g_Tmem.g_Tmem64bit[tile->tmem];
    else
        pWordSrc = (uint16_t*)(tinfo->pPhysicalAddress);


    for (y = 0; y < tinfo->HeightToLoad; y++)
    {
        uint32_t * dwDst = (uint32_t *)((uint8_t *)dInfo.lpSurface + y*dInfo.lPitch);

        uint32_t nFiddle;
        int idx;
        uint32_t x;
        if( tinfo->tileNo < 0 )
        {
            if (tinfo->bSwapped)
            {
                if ((y&1) == 0)
                    nFiddle = 0x1;
                else
                    nFiddle = 0x3;
            }
            else
                nFiddle = 0x1;
        }
        else
            nFiddle = ( y&1 )? 0x2 : 0;


        idx = tinfo->tileNo>=0? tile->line * 4 * y : (((y+tinfo->TopToLoad) * tinfo->Pitch)>>1) + tinfo->LeftToLoad;

        for (x = 0; x < tinfo->WidthToLoad; x++, idx++)
        {
            uint16_t w = pWordSrc[idx^nFiddle];
            uint16_t w2 = tinfo->tileNo>=0? ((w>>8)|(w<<8)) : w;

            if( tinfo->Format == G_IM_FMT_RGBA )
            {
                dwDst[x] = Convert555ToRGBA(w2);
            }
            else if( tinfo->Format == G_IM_FMT_YUV )
            {
            }
            else if( tinfo->Format >= G_IM_FMT_IA )
            {
                uint8_t * pByteDst = (uint8_t*)&dwDst[x];
                *pByteDst++ = (uint8_t)(w2 >> 8);
                *pByteDst++ = (uint8_t)(w2 >> 8);
                *pByteDst++ = (uint8_t)(w2 >> 8);
                *pByteDst++ = (uint8_t)(w2 & 0xFF);
            }
        }
    }

    CTexture_EndUpdate(pTexture);
    CTexture_SetOthersVariables(pTexture);
}

