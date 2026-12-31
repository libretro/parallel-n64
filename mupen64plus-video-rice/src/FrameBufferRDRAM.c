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

/* Texels copied into the N64's colour image in RDRAM, where a game draws
   one into it (Ogre Battle 64's backgrounds). C89. */
#include <retro_miscellaneous.h>

#include "ConvertImage.h"
#include "FrameBuffer.h"
#include "RenderBase.h"
#include "Video.h"

uint16_t ConvertRGBATo555(uint32_t color32)
{
    return (uint16_t)((((color32>>19)&0x1F)<<RGBA5551_RedShift) | (((color32>>11)&0x1F)<<RGBA5551_GreenShift) | (((color32>>3)&0x1F)<<RGBA5551_BlueShift) | ((color32>>31)));
}

void TexRectToN64FrameBuffer_16b(uint32_t x0, uint32_t y0, uint32_t width, uint32_t height, uint32_t dwTile)
{
    /* Copy the framebuffer texture into the N64 RDRAM framebuffer memory structure */

    DrawInfo srcInfo;
    uint32_t n64CIaddr;
    uint32_t n64CIwidth;
    uint32_t y;
    /* the texture's pixels read, not changed: no update ended, nothing
       put on the GPU again */
    if (CTexture_StartUpdate(g_textures[dwTile].m_pCTexture, &srcInfo) == false)
        return;

    n64CIaddr = g_CI.dwAddr;
    n64CIwidth = g_CI.dwWidth;

    for (y = 0; y < height; y++)
    {
       uint8_t *rdram_u8 = (uint8_t*)gfx_info.RDRAM;
        uint32_t* pSrc = (uint32_t*)((uint8_t*)srcInfo.lpSurface + y * srcInfo.lPitch);
        uint16_t* pN64Buffer = (uint16_t*)(rdram_u8 + (n64CIaddr&(g_dwRamSize-1)))+(y+y0)*n64CIwidth;
        uint32_t x;

        for (x = 0; x < width; x++)
        {
            pN64Buffer[x+x0] = ConvertRGBATo555(pSrc[x]);
        }
    }
}
