
#if !defined(_WIN32) && !defined(HAVE_LIBNX)
#include <dlfcn.h>
#endif

#include <string.h>

#include "m64p_types.h"
#include "m64p_plugin.h"

#include "gles2N64.h"
#include "Debug.h"
#include "OpenGL.h"
#include "N64.h"
#include "GBI.h"
#include "RSP.h"
#include "RDP.h"
#include "VI.h"
#include "Config.h"
#include "Textures.h"
#include "ShaderCombiner.h"
#include "3DMath.h"
#include "../../libretro/libretro_private.h"

uint32_t    last_good_ucode     = (uint32_t) -1;
void        (*renderCallback)() = NULL;
static bool ogl_started;

EXPORT void CALL StartGL(void)
{
    if (!ogl_started)
        ogl_started = OGL_Start();
}

EXPORT void CALL StopGL(void)
{
    if (ogl_started)
    {
        OGL_Stop();
        ogl_started = false;
    }
}

int gln64InitiateGFX (GFX_INFO Gfx_Info)
{
    Config_gln64_LoadConfig();
    Config_gln64_LoadRomConfig(Gfx_Info.HEADER);

    return 1;
}

void gln64ProcessDList(void)
{
    OGL.frame_dl++;

    RSP_ProcessDList();
    OGL.mustRenderDlist = true;
}

void gln64RomClosed (void)
{
    StopGL();
    gln64_vk_close();
    GBI_Destroy();
}

int gln64RomOpen (void)
{
    /* The core has byte-swapped the ROM, so the journal sees its real CRCs. */
    StartGL();
    if (!ogl_started)
        return 0;
    RSP_Init();
    OGL.frame_dl = 0;
    OGL.frame_prevdl = -1;
    OGL.mustRenderDlist = false;

    return 1;
}

EXPORT void CALL RomResumed(void)
{
}

void gln64ShowCFB (void)
{
}

void gln64UpdateScreen (void)
{
   /* a frame that came as RDP lists, from the RSP or the CPU */
   if (RDP_FrameDue())
   {
      /* the RDP's modes last until a list sets others */
      const uint32_t other_mode_l = gDP.otherMode.l;
      const uint32_t texture_lut  = gDP.otherMode.textureLUT;

      OGL.screenUpdate = true;
      VI_UpdateScreen();
      gDP.otherMode.l = other_mode_l;
      gln64gDPSetTextureLUT(texture_lut);
      OGL.frame_prevdl      = OGL.frame_dl;
      OGL.mustRenderDlist   = false;
      return;
   }

   //has there been any display lists since last update ?
   if (OGL.frame_prevdl == OGL.frame_dl)
      return;

   OGL.frame_prevdl = OGL.frame_dl;

   if (OGL.mustRenderDlist)
   {
      OGL.screenUpdate=true;
      VI_UpdateScreen();
      OGL.mustRenderDlist = false;
   }
}

void gln64ViStatusChanged (void)
{
}

void gln64ViWidthChanged (void)
{
}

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
            size        1 = uint8, 2 = uint16, 4 = uint32
  output:   none
*******************************************************************/ 

void gln64FBRead(uint32_t addr)
{
}

/******************************************************************
  Function: FrameBufferWrite
  Purpose:  This function is called to notify the dll that the
            frame buffer has been modified by CPU at the given address.

            Since depth buffer is also being watched, the reported addr
            may belong to depth buffer

  input:    addr        rdram address
            val         val
            size        1 = uint8, 2 = uint16, 4 = uint32
  output:   none
*******************************************************************/ 

void gln64FBWrite(uint32_t addr, uint32_t size)
{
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

void gln64FBGetFrameBufferInfo(void *p)
{
}

void gln64SetRenderingCallback(void (*callback)())
{
   renderCallback = callback;
}

void gles2n64_reset(void)
{
   StopGL();
   StartGL();
   GBI_Destroy();
   RSP_Init();
}
