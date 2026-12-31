/*
Copyright (C) 2002 Rice1964
Copyright (C) 2009-2011 Richard Goedeken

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

#include <stdlib.h>
#include <string.h>

#include <boolean.h>

#define M64P_PLUGIN_PROTOTYPES 1
#include "m64p_types.h"
#include "m64p_plugin.h"

#include "../../Graphics/RDP/RDP_state.h"

#include "Config.h"
#include "Debugger.h"
#include "FrameBuffer.h"
#include "RiceImage.h"
#include "GraphicsContext.h"
#include "RenderBase.h"
#include "RiceGLState.h"
#include "RiceRender.h"
#include "RSP_Parser.h"
#include "TextureManager.h"
#include "Video.h"
#include "version.h"

/*=======================================================*/
/* local variables */

/* StartVideo ran: the frame buffers and the context are set up */
static bool video_started = false;

/*=======================================================*/
/* global variables */

PluginStatus  status;

unsigned int   g_dwRamSize = 0x400000;


void (*renderCallback)(int) = NULL;

static bool StartVideo(void)
{
    unsigned char *puc = (unsigned char *) &g_curRomInfo.romheader;
    unsigned int i;
    unsigned char temp;
    char *p;

    windowSetting.dps = windowSetting.fps = -1;
    windowSetting.lastSecDlistCount = windowSetting.lastSecFrameCount = 0xFFFFFFFF;

    memcpy(&g_curRomInfo.romheader, gfx_info.HEADER, sizeof(ROMHeader));
    for (i = 0; i < sizeof(ROMHeader); i += 4) /* byte-swap the ROM header */
    {
        temp     = puc[i];
        puc[i]   = puc[i+3];
        puc[i+3] = temp;
        temp     = puc[i+1];
        puc[i+1] = puc[i+2];
        puc[i+2] = temp;
    }

    ROM_GetRomNameFromHeader(g_curRomInfo.szGameName, &g_curRomInfo.romheader);
    p = (char *) g_curRomInfo.szGameName + (strlen((char *) g_curRomInfo.szGameName) -1);     /* -1 to skip null */
    while (p >= (char *) g_curRomInfo.szGameName)
    {
        if( *p == ':' || *p == '\\' || *p == '/' )
            *p = '-';
        p--;
    }

    GenerateCurrentRomOptions();
    status.dwTvSystem = CountryCodeToTVSystem(g_curRomInfo.romheader.nCountryID);
    if( status.dwTvSystem == TV_SYSTEM_NTSC )
        status.fRatio = 0.75f;
    else
        status.fRatio = 9/11.0f;
    
    video_started = true;
    RiceGC_Initialize();
    RiceRender_Start();
    DLParser_Init();
    status.bGameIsRunning = true;
   
    return true;
}

/*---------------------------------------------------------------------------------------*/
/* Global functions, for use by other source files in this plugin */

void SetVIScales(void)
{
    if( g_curRomInfo.VIHeight>0 && g_curRomInfo.VIWidth>0 )
    {
        windowSetting.fViWidth = windowSetting.uViWidth = g_curRomInfo.VIWidth;
        windowSetting.fViHeight = windowSetting.uViHeight = g_curRomInfo.VIHeight;
    }
    else if( g_curRomInfo.UseCIWidthAndRatio && g_CI.dwWidth )
    {
        windowSetting.fViWidth = windowSetting.uViWidth = g_CI.dwWidth;
        windowSetting.fViHeight = windowSetting.uViHeight = 
            g_curRomInfo.UseCIWidthAndRatio == USE_CI_WIDTH_AND_RATIO_FOR_NTSC ? g_CI.dwWidth/4*3 : g_CI.dwWidth/11*9;
    }
    else
    {
        float xscale, yscale;
        uint32_t val = *gfx_info.VI_X_SCALE_REG & 0xFFF;
        uint32_t start = *gfx_info.VI_H_START_REG >> 16;
        uint32_t end = *gfx_info.VI_H_START_REG&0xFFFF;
        uint32_t width = *gfx_info.VI_WIDTH_REG;
        uint16_t optimizeHeight, optimizeHeight2;
        xscale = (float)val / (1<<10);
        /* (an end before its start, half way through setting them, is no size) */
        windowSetting.fViWidth = (end > start ? end-start : 0)*xscale;
        if( abs((int)(windowSetting.fViWidth - width) ) < 8 ) 
        {
            windowSetting.fViWidth = (float)width;
        }
        else
        {
            DebuggerAppendMsg("fViWidth = %f, Width Reg=%d", windowSetting.fViWidth, width);
        }

        val = (*gfx_info.VI_Y_SCALE_REG & 0xFFF);
        if( val == 0x3FF )  val = 0x400;
        yscale = (float)val / (1<<10);
        start = *gfx_info.VI_V_START_REG >> 16;
        end = *gfx_info.VI_V_START_REG&0xFFFF;
        windowSetting.fViHeight = (end > start ? end-start : 0)/2*yscale;

        if( yscale == 0 )
        {
            windowSetting.fViHeight = windowSetting.fViWidth*status.fRatio;
        }
        else
        {
            if( *gfx_info.VI_WIDTH_REG > 0x300 ) 
                windowSetting.fViHeight *= 2;

            if( windowSetting.fViWidth*status.fRatio > windowSetting.fViHeight && (*gfx_info.VI_X_SCALE_REG & 0xFF) != 0 )
            {
                if( abs((int)(windowSetting.fViWidth*status.fRatio - windowSetting.fViHeight)) < 8 )
                {
                    windowSetting.fViHeight = windowSetting.fViWidth*status.fRatio;
                }
            }
            
            if( windowSetting.fViHeight<100 || windowSetting.fViWidth<100 )
            {
                /*At sometime, value in VI_H_START_REG or VI_V_START_REG are 0 */
                windowSetting.fViWidth = (float)*gfx_info.VI_WIDTH_REG;
                windowSetting.fViHeight = windowSetting.fViWidth*status.fRatio;
            }
        }

        windowSetting.uViWidth = (unsigned short)(windowSetting.fViWidth/4);
        windowSetting.fViWidth = windowSetting.uViWidth *= 4;

        windowSetting.uViHeight = (unsigned short)(windowSetting.fViHeight/4);
        windowSetting.fViHeight = windowSetting.uViHeight *= 4;
        optimizeHeight = (uint16_t)(windowSetting.uViWidth*status.fRatio);
        optimizeHeight &= ~3;

        optimizeHeight2 = (uint16_t)(windowSetting.uViWidth*3/4);
        optimizeHeight2 &= ~3;

        if( windowSetting.uViHeight != optimizeHeight && windowSetting.uViHeight != optimizeHeight2 )
        {
            if( abs(windowSetting.uViHeight-optimizeHeight) <= 8 )
                windowSetting.fViHeight = windowSetting.uViHeight = optimizeHeight;
            else if( abs(windowSetting.uViHeight-optimizeHeight2) <= 8 )
                windowSetting.fViHeight = windowSetting.uViHeight = optimizeHeight2;
        }


        if( gRDP.scissor.left == 0 && gRDP.scissor.top == 0 && gRDP.scissor.right != 0 )
        {
            if( (*gfx_info.VI_X_SCALE_REG & 0xFF) != 0x0 && gRDP.scissor.right == windowSetting.uViWidth )
            {
                /* Mario Tennis */
                if( abs((int)( windowSetting.fViHeight - gRDP.scissor.bottom )) < 8 )
                {
                    windowSetting.fViHeight = windowSetting.uViHeight = gRDP.scissor.bottom;
                }
                else if( windowSetting.fViHeight < gRDP.scissor.bottom )
                {
                    windowSetting.fViHeight = windowSetting.uViHeight = gRDP.scissor.bottom;
                }
                windowSetting.fViHeight = windowSetting.uViHeight = gRDP.scissor.bottom;
            }
            else if( gRDP.scissor.right == windowSetting.uViWidth - 1 && gRDP.scissor.bottom != 0 )
            {
                if( windowSetting.uViHeight != optimizeHeight && windowSetting.uViHeight != optimizeHeight2 )
                {
                    if( status.fRatio != 0.75 && windowSetting.fViHeight > optimizeHeight/2 )
                    {
                        windowSetting.fViHeight = windowSetting.uViHeight = gRDP.scissor.bottom + gRDP.scissor.top + 1;
                    }
                }
            }
            else if( gRDP.scissor.right == windowSetting.uViWidth && gRDP.scissor.bottom != 0  && status.fRatio != 0.75 )
            {
                if( windowSetting.uViHeight != optimizeHeight && windowSetting.uViHeight != optimizeHeight2 )
                {
                    if( status.fRatio != 0.75 && windowSetting.fViHeight > optimizeHeight/2 )
                    {
                        windowSetting.fViHeight = windowSetting.uViHeight = gRDP.scissor.bottom + gRDP.scissor.top + 1;
                    }
                }
            }
        }
    }
    SetScreenMult(windowSetting.uDisplayWidth/windowSetting.fViWidth, windowSetting.uDisplayHeight/windowSetting.fViHeight);
}

void TriggerDPInterrupt(void)
{
    *(gfx_info.MI_INTR_REG) |= MI_INTR_DP;
    gfx_info.CheckInterrupts();
}

void TriggerSPInterrupt(void)
{
    *(gfx_info.MI_INTR_REG) |= MI_INTR_SP;
    gfx_info.CheckInterrupts();
}

void _VIDEO_DisplayTemporaryMessage(const char *Message)
{
    (void)Message;
}

/*---------------------------------------------------------------------------------------*/
/* Global functions, exported for use by the core library */

/* Mupen64Plus plugin functions */
void riceRomClosed(void)
{
    if (!video_started)
        return;

    TRACE0("To stop video");

    status.bGameIsRunning = false;

    /* Kill all textures? */
    TextureManager_RecycleAllTextures();
    TextureManager_CleanUp();
    RDP_Cleanup();

    RiceRender_Stop();
    RiceFB_CloseUp();
    RiceGC_Release();
    video_started = false;

    windowSetting.dps = windowSetting.fps = -1;
    windowSetting.lastSecDlistCount = windowSetting.lastSecFrameCount = 0xFFFFFFFF;
    status.gDlistCount = status.gFrameCount = 0;

    TRACE0("Video is stopped");
}

int riceRomOpen(void)
{
    /* Read RiceVideoLinux.ini file, set up internal variables by reading values from core configuration API */
    LoadConfiguration();

    status.bDisableFPS=false;

   g_dwRamSize = 0x800000;
    

    if (!StartVideo())
        return 0;

    return 1;
}

void riceUpdateScreen(void)
{
    status.bVIOriginIsUpdated = false;

    if (status.ToResize && status.gDlistCount > 0)
    {
       /* Delete all OpenGL textures */
       TextureManager_CleanUp();
       RDP_Cleanup();
       /* delete our opengl renderer */
       RiceRender_Stop();

       /* call video extension function with updated width, height (this creates a new OpenGL context) */
       windowSetting.uDisplayWidth = status.gNewResizeWidth;
       windowSetting.uDisplayHeight = status.gNewResizeHeight;

       /* re-initialize our OpenGL graphics context state */
       RiceGC_Initialize();

       /* re-create the OpenGL renderer */
       RiceRender_Start();
       DLParser_Init();

       status.ToResize = false;
       return;
    }

    if( status.bHandleN64RenderTexture )
        RiceFB_CloseRenderTexture(true);
    /* a frame of the RDP's own lists has no display list's end */
    RiceImage_EndList();
    RiceImage_StartList();

    RiceFB_SetAddrBeDisplayed(*gfx_info.VI_ORIGIN_REG);

    if( status.gDlistCount == 0 )
    {
        /* CPU frame buffer update */
        uint32_t width = *gfx_info.VI_WIDTH_REG;
        if( (*gfx_info.VI_ORIGIN_REG & (g_dwRamSize-1) ) > width*2 && *gfx_info.VI_H_START_REG != 0 && width != 0 )
        {
            SetVIScales();
            RiceRender_DrawFrameBufferVI();
            RiceGC_UpdateFrame();
        }
        return;
    }

    TXTRBUF_DETAIL_DUMP(TRACE1("VI ORIG is updated to %08X", *gfx_info.VI_ORIGIN_REG));

    /* a frame that came as RDP lists, from the RSP or the CPU */
    if( RDP_FrameDue() )
    {
        RiceGC_UpdateFrame();
        return;
    }
    /* one that is not all there yet: a picture can take several of these */
    if( !RDP_FrameBegins() )
        return;

    if( currentRomOptions.screenUpdateSetting == SCREEN_UPDATE_AT_VI_UPDATE )
    {
        RiceGC_UpdateFrame();
        return;
    }

    TXTRBUF_DETAIL_DUMP(TRACE1("VI ORIG is updated to %08X", *gfx_info.VI_ORIGIN_REG));

    if( currentRomOptions.screenUpdateSetting == SCREEN_UPDATE_AT_VI_UPDATE_AND_DRAWN )
    {
        if( status.bScreenIsDrawn )
            RiceGC_UpdateFrame();

        return;
    }

    if( currentRomOptions.screenUpdateSetting==SCREEN_UPDATE_AT_VI_CHANGE )
    {

        if( *gfx_info.VI_ORIGIN_REG != status.curVIOriginReg )
        {
            if( *gfx_info.VI_ORIGIN_REG < status.curDisplayBuffer || *gfx_info.VI_ORIGIN_REG > status.curDisplayBuffer+0x2000  )
            {
                status.curDisplayBuffer = *gfx_info.VI_ORIGIN_REG;
                status.curVIOriginReg = status.curDisplayBuffer;

                RiceGC_UpdateFrame();
            }
            else
            {
                status.curDisplayBuffer = *gfx_info.VI_ORIGIN_REG;
                status.curVIOriginReg = status.curDisplayBuffer;
            }
        }

        return;
    }

    if( currentRomOptions.screenUpdateSetting >= SCREEN_UPDATE_AT_1ST_CI_CHANGE )
    {
        status.bVIOriginIsUpdated=true;
        return;
    }
}

void riceViStatusChanged(void)
{
    SetVIScales();
    RiceGL_UpdateClipRectangle();
}

void riceViWidthChanged(void)
{
    SetVIScales();
    RiceGL_UpdateClipRectangle();
}

int riceInitiateGFX(GFX_INFO Gfx_Info)
{
    (void)Gfx_Info;
    memset(&status, 0, sizeof(status));

    windowSetting.fViWidth = 320;
    windowSetting.fViHeight = 240;
    status.ToResize = false;
    status.bDisableFPS=false;

    if (!InitConfiguration())
    {
        DebugMessage(M64MSG_ERROR, "Failed to read configuration data");
        return false;
    }

    return true;
}

void riceProcessRDPList(void)
{
   RDP_DLParser_Process();
}   

void riceProcessDList(void)
{
    if( status.toShowCFB )
    {
        RiceRender_DrawFrameBufferVI();
        status.toShowCFB = false;
    }

    DLParser_Process((OSTask *)(gfx_info.DMEM + 0x0FC0));
}   

/*---------------------------------------------------------------------------------------*/

/******************************************************************
  Function: FrameBufferRead
  Purpose:  This function is called to notify the dll that the
            frame buffer memory is beening read at the given address.
            DLL should copy content from its render buffer to the frame buffer
            in N64 RDRAM
            DLL is responsible to maintain its own frame buffer memory addr list
            DLL should copy 4KB block content back to RDRAM frame buffer.
            Emulator should not call this function again if other memory
            is read within the same 4KB range

            Since depth buffer is also being watched, the reported addr
            may belong to depth buffer
  input:    addr        rdram address
            val         val
            size        1 = uint8_t, 2 = uint16_t, 4 = uint32_t
  output:   none
*******************************************************************/ 

void riceFBRead(uint32_t addr)
{
    RiceFB_FrameBufferReadByCPU(addr);
}


/******************************************************************
  Function: FrameBufferWrite
  Purpose:  This function is called to notify the dll that the
            frame buffer has been modified by CPU at the given address.

            Since depth buffer is also being watched, the reported addr
            may belong to depth buffer

  input:    addr        rdram address
            val         val
            size        1 = uint8_t, 2 = uint16_t, 4 = uint32_t
  output:   none
*******************************************************************/ 

void riceFBWrite(uint32_t addr, uint32_t size)
{
    /* nothing reads CPU frame-buffer writes back */
    (void)addr;
    (void)size;
}

/************************************************************************
Function: FBGetFrameBufferInfo
Purpose:  This function is called by the emulator core to retrieve frame
          buffer information from the video plugin in order to be able
          to notify the video plugin about CPU frame buffer read/write
          operations

          size:
            = 1     byte
            = 2     word (16 bit) <-- this is N64 default depth buffer format
            = 4     dword (32 bit)

          when frame buffer information is not available yet, set all values
          in the FrameBufferInfo structure to 0

input:    FrameBufferInfo pinfo[6]
          pinfo is pointed to a FrameBufferInfo structure which to be
          filled in by this function
output:   Values are return in the FrameBufferInfo structure
          Plugin can return up to 6 frame buffer info
 ************************************************************************/

void riceFBGetFrameBufferInfo(void *p)
{
    FrameBufferInfo * pinfo = (FrameBufferInfo *)p;
    int i;
    memset(pinfo,0,sizeof(FrameBufferInfo)*6);

    {
        for (i=0; i<5; i++ )
        {
            /* a buffer drawn to in the last 30 display lists */
            if( status.gDlistCount-g_RecentCIInfo[i].lastUsedFrame <= 30 && g_RecentCIInfo[i].lastUsedFrame != 0 )
            {
                pinfo[i].addr = g_RecentCIInfo[i].dwAddr;
                pinfo[i].size = 2;
                pinfo[i].width = g_RecentCIInfo[i].dwWidth;
                pinfo[i].height = g_RecentCIInfo[i].dwHeight;
                TXTRBUF_DETAIL_DUMP(TRACE3("Protect 0x%08X (%d,%d)", g_RecentCIInfo[i].dwAddr, g_RecentCIInfo[i].dwWidth, g_RecentCIInfo[i].dwHeight));
                pinfo[5].width = g_RecentCIInfo[i].dwWidth;
                pinfo[5].height = g_RecentCIInfo[i].dwHeight;
            }
        }

        pinfo[5].addr = g_ZI.dwAddr;
        pinfo[5].size = 2;
        TXTRBUF_DETAIL_DUMP(TRACE3("Protect 0x%08X (%d,%d)", pinfo[5].addr, pinfo[5].width, pinfo[5].height));
    }
}

/* Plugin spec 1.3 functions */
void riceShowCFB(void)
{
    status.toShowCFB = true;
}

    

void riceSetRenderingCallback(void (*callback)(int))
{
    renderCallback = callback;
}
