/*
Copyright (C) 2005 Rice1964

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
/* The N64 colour images Rice keeps track of (FrameBuffer.h): the frame
   buffers, and the others, which are drawn beside the picture
   (RiceImage.h) or not at all. C89. */
#include <stdint.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "m64p_plugin.h"
#include "Config.h"
#include "FrameBuffer.h"
#include "GraphicsContext.h"
#include "RenderBase.h"
#include "RiceImage.h"
#include "RSP_Parser.h"
#include "UcodeDefs.h"
#include "Video.h"

#include "../../Graphics/RDP/RDP_state.h"
#include "../../Graphics/RSP/RSP_state.h"

/* 0 keeps the most recent CI info
   1 keeps the frame buffer CI info which is being displayed now
   2 keeps the older frame buffer CI info. This can be used if we are
     using triple buffer */
RecentCIInfo g_RecentCIInfo[5];
RecentCIInfo *g_uRecentCIInfoPtrs[5] =
{
    &g_RecentCIInfo[0],
    &g_RecentCIInfo[1],
    &g_RecentCIInfo[2],
    &g_RecentCIInfo[3],
    &g_RecentCIInfo[4],
};

#define NUM_RECENT_CI_INFOS 5

RecentViOriginInfo g_RecentVIOriginInfo[5];

uint32_t g_droppedImageHeight;

/* a colour image that is no frame buffer, of a game that says it has some
   (RenderToTexture): kept out of the recent ones */
static bool fb_is_kept_apart(void)
{
    return status.bN64IsDrawingTextureBuffer && currentRomOptions.N64RenderToTextureEmuType != TXT_BUF_NONE;
}

void RiceFB_Initialize(void)
{
    g_droppedImageHeight = 0;

    status.bCIBufferIsRendered = false;
    status.bN64IsDrawingTextureBuffer = false;
    status.bN64FrameBufferIsUsed = false;
}

static void fb_update_recent_ci_addr(const SetImgInfo *ciinfo)
{
    RecentCIInfo *temp = NULL;
    int i;

    if (ciinfo->dwAddr == g_uRecentCIInfoPtrs[0]->dwAddr)
        return;

    for (i = 1; i < NUM_RECENT_CI_INFOS; i++)
    {
        if (ciinfo->dwAddr == g_uRecentCIInfoPtrs[i]->dwAddr)
        {
            int j;
            temp = g_uRecentCIInfoPtrs[i];

            for (j = i; j > 0; j--)
                g_uRecentCIInfoPtrs[j] = g_uRecentCIInfoPtrs[j-1];
            break;
        }
    }

    if (i >= NUM_RECENT_CI_INFOS)
    {
        temp = g_uRecentCIInfoPtrs[4];
        g_uRecentCIInfoPtrs[4] = g_uRecentCIInfoPtrs[3];
        g_uRecentCIInfoPtrs[3] = g_uRecentCIInfoPtrs[2];
        g_uRecentCIInfoPtrs[2] = g_uRecentCIInfoPtrs[1];
        g_uRecentCIInfoPtrs[1] = g_uRecentCIInfoPtrs[0];
    }

    g_uRecentCIInfoPtrs[0] = temp;

    temp->dwAddr = ciinfo->dwAddr;
    temp->dwWidth = ciinfo->dwWidth;
    temp->dwHeight = gRDP.scissor.bottom;
    temp->lastUsedFrame = status.gDlistCount;
}

/* Marks the CI entry used by the VI origin register: a real frame buffer,
   not a fake one, which the VI never shows */
void RiceFB_SetAddrBeDisplayed(uint32_t addr)
{
    uint32_t viwidth = *gfx_info.VI_WIDTH_REG;
    uint32_t minFrameCount = 0xffffffff;
    int index = 0;
    int i;

    addr &= (g_dwRamSize-1);

    for (i = 0; i < NUM_RECENT_CI_INFOS; i++)
    {
        if (g_uRecentCIInfoPtrs[i]->dwAddr+2*viwidth == addr)
            g_uRecentCIInfoPtrs[i]->bUsedByVIAtFrame = status.gDlistCount;
        else if (addr >= g_uRecentCIInfoPtrs[i]->dwAddr && addr < g_uRecentCIInfoPtrs[i]->dwAddr+0x1000)
            g_uRecentCIInfoPtrs[i]->bUsedByVIAtFrame = status.gDlistCount;
    }

    for (i = 0; i < NUM_RECENT_CI_INFOS; i++)
    {
        if (g_RecentVIOriginInfo[i].addr == addr)
        {
            g_RecentVIOriginInfo[i].FrameCount = status.gDlistCount;
            return;
        }
    }

    for (i = 0; i < NUM_RECENT_CI_INFOS; i++)
    {
        if (g_RecentVIOriginInfo[i].addr == 0)
        {
            /* Never used */
            g_RecentVIOriginInfo[i].addr = addr;
            g_RecentVIOriginInfo[i].FrameCount = status.gDlistCount;
            return;
        }
    }

    for (i = 0; i < NUM_RECENT_CI_INFOS; i++)
    {
        if (g_RecentVIOriginInfo[i].FrameCount < minFrameCount)
        {
            index = i;
            minFrameCount = g_RecentVIOriginInfo[i].FrameCount;
        }
    }

    g_RecentVIOriginInfo[index].addr = addr;
    g_RecentVIOriginInfo[index].FrameCount = status.gDlistCount;
}

static bool fb_has_addr_been_displayed(uint32_t addr, uint32_t width)
{
    int i;

    addr &= (g_dwRamSize-1);

    for (i = 0; i < NUM_RECENT_CI_INFOS; i++)
    {
        if (g_uRecentCIInfoPtrs[i]->dwAddr == 0)
            continue;

        if (g_uRecentCIInfoPtrs[i]->dwAddr == addr)
            return status.gDlistCount-g_uRecentCIInfoPtrs[i]->bUsedByVIAtFrame < 20;
    }

    for (i = 0; i < NUM_RECENT_CI_INFOS; i++)
    {
        if (g_RecentVIOriginInfo[i].addr != 0)
        {
            if (g_RecentVIOriginInfo[i].addr > addr &&
                (g_RecentVIOriginInfo[i].addr - addr)%width == 0 &&
                (g_RecentVIOriginInfo[i].addr - addr)/width <= 4)
                return status.gDlistCount-g_RecentVIOriginInfo[i].FrameCount < 20;
        }
    }

    return status.gDlistCount <= 20;
}

/* The command @next words behind the one being run: in the display list, or in
   the RDP's own, which has no place in one */
static bool fb_next_command(uint32_t *next, uint32_t *w0, uint32_t *w1)
{
    const uint32_t *list;

    if (__RSP.bLLE)
        return RDP_PeekCommand(next, w0, w1);

    list   = (const uint32_t *)((uint8_t*)gfx_info.RDRAM + __RSP.PC[__RSP.PCi]);
    *w0    = list[*next];
    *w1    = list[*next + 1];
    *next += 2;
    return true;
}

/* whether the depth image the CI was just set to is drawn into as a
   render texture, from the next ten commands */
static bool fb_is_di_a_render_texture(void)
{
    bool foundFillRect = false;
    bool foundSetFillColor = false;
    bool foundSetCImg = false;
    uint32_t newFillColor = 0;
    uint32_t next = 0;
    int i;

    for (i = 0; i < 10; i++)
    {
        uint32_t w0, w1;

        /* (a list handed over in pieces may end here: a plain clear of the
         * depth is what there mostly is) */
        if (!fb_next_command(&next, &w0, &w1))
            return false;

        if ((w0>>24) == G_SETSCISSOR)
            continue;

        if ((w0>>24) == G_SETFILLCOLOR)
        {
            foundSetFillColor = true;
            newFillColor = w1;
            continue;
        }

        if ((w0>>24) == G_FILLRECT)
        {
            uint32_t x0   = ((w1>>12)&0xFFF)/4;
            uint32_t y0   = ((w1>>0 )&0xFFF)/4;
            uint32_t x1   = ((w0>>12)&0xFFF)/4;

            if (x0 == 0 && y0 == 0)
            {
                if (x1 == g_CI.dwWidth || x1 == (unsigned int)(g_CI.dwWidth-1))
                {
                    foundFillRect = true;
                    continue;
                }
            }
        }

        if ((w0>>24) == G_TEXRECT)
            break;

        if ((w0>>24) == G_SETCIMG)
        {
            foundSetCImg = true;
            break;
        }
    }

    if (foundFillRect)
    {
        if (foundSetFillColor)
            return newFillColor != 0xFFFCFFFC;  /* else a normal ZImg */

        return gRDP.fillColor != 0x00FFFFF7;    /* else a normal ZImg */
    }

    return !(foundSetFillColor && newFillColor == 0xFFFCFFFC && foundSetCImg);
}

/* The CI's height from the next ten commands, the scissor or a guess */
static uint32_t fb_cimg_height(const SetImgInfo *info)
{
    uint32_t height;
    uint32_t next = 0;
    int i;

    for (i = 0; i < 10; i++)
    {
        uint32_t w0, w1;

        if (!fb_next_command(&next, &w0, &w1))
            break;

        if ((w0>>24) == G_SETSCISSOR)
            return ((w1>>0 )&0xFFF)/4;

        if ((w0>>24) == G_FILLRECT)
        {
            uint32_t x0   = ((w1>>12)&0xFFF)/4;
            uint32_t y0   = ((w1>>0 )&0xFFF)/4;
            uint32_t x1   = ((w0>>12)&0xFFF)/4;
            uint32_t y1   = ((w0>>0 )&0xFFF)/4;

            if (x0 == 0 && y0 == 0)
            {
                if (x1 == info->dwWidth)
                    return y1;

                if (x1 == (unsigned int)(info->dwWidth-1))
                    return y1+1;
            }
        }

        if ((w0>>24) == G_SETCIMG)
            goto step2;
    }

    if (gRDP.scissor.left == 0 && gRDP.scissor.top == 0 && (unsigned int)gRDP.scissor.right == info->dwWidth)
        return gRDP.scissor.bottom;

step2:
    height = info->dwWidth*3/4;
    if (status.dwTvSystem == TV_SYSTEM_PAL)
        height = info->dwWidth*9/11;

    if (gRDP.scissor.bottom < (int)height && gRDP.scissor.bottom != 0)
        height = gRDP.scissor.bottom;

    if (info->dwAddr + height*info->dwWidth*info->dwSize >= g_dwRamSize)
    {
        height = info->dwWidth*3/4;
        if (status.dwTvSystem == TV_SYSTEM_PAL)
            height = info->dwWidth*9/11;

        if (gRDP.scissor.bottom < (int)height && gRDP.scissor.bottom != 0)
            height = gRDP.scissor.bottom;

        if (info->dwAddr + height*info->dwWidth*info->dwSize >= g_dwRamSize)
            height = ( g_dwRamSize - info->dwAddr ) / info->dwWidth;
    }

    return height;
}

/* The colour image drawn to for the first time */
void RiceFB_Begin(void)
{
    RiceImage_Begin();
    status.bCIBufferIsRendered = true;
    if (!RiceImage_Wanted() && !fb_is_kept_apart())
        fb_update_recent_ci_addr(&g_CI);
}

/* Sets the CI address, for frame-buffer copies */
void RiceFB_SetCIAddr(const SetImgInfo *newCI)
{
    const bool image = RiceImage_Set(newCI);

    status.bN64IsDrawingTextureBuffer = !image && ( newCI->dwSize != G_IM_SIZ_16b || newCI->dwFormat != G_IM_FMT_RGBA || newCI->dwWidth < 200 || ( newCI->dwAddr != g_ZI.dwAddr && newCI->dwWidth != 512 && !fb_has_addr_been_displayed(newCI->dwAddr, newCI->dwWidth)) );

    g_CI = *newCI;
    status.bCIBufferIsRendered = false;

    /* one beside the picture, drawn to a texture of its own */
    if (image)
    {
        status.bN64FrameBufferIsUsed = false;
        return;
    }

    if (g_CI.dwAddr == g_ZI.dwAddr && !status.bN64IsDrawingTextureBuffer && fb_is_di_a_render_texture())
        status.bN64IsDrawingTextureBuffer = true;
    status.bN64FrameBufferIsUsed = status.bN64IsDrawingTextureBuffer;

    if (currentRomOptions.screenUpdateSetting==SCREEN_UPDATE_AT_CI_CHANGE && !status.bN64IsDrawingTextureBuffer)
    {
        if (status.curRenderBuffer == 0)
            status.curRenderBuffer = g_CI.dwAddr;
        else if (status.curRenderBuffer != g_CI.dwAddr)
        {
            status.curDisplayBuffer = status.curRenderBuffer;
            RiceGC_UpdateFrame();
            status.curRenderBuffer = g_CI.dwAddr;
        }
    }

    if (currentRomOptions.N64RenderToTextureEmuType == TXT_BUF_NONE)
    {
        if (!status.bN64IsDrawingTextureBuffer)
            fb_update_recent_ci_addr(&g_CI);
    }
    else if (status.bN64IsDrawingTextureBuffer && g_CI.dwSize == G_IM_SIZ_8b)
        g_droppedImageHeight = options.enableHackForGames != HACK_FOR_BANJO_TOOIE ? fb_cimg_height(&g_CI) : 0;
}

/* Whether texture rectangles of tile @t are copied into RDRAM: the colour
   image's own texels, of a palette */
bool RiceFB_TakesTexels(uint32_t t)
{
    return fb_is_kept_apart() && g_CI.dwFormat == G_IM_FMT_CI && g_CI.dwSize == G_IM_SIZ_8b &&
        gDP.tiles[t].format == G_IM_FMT_CI && gDP.tiles[t].size == G_IM_SIZ_8b;
}
