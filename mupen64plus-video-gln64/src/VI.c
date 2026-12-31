#include <math.h>

#include "Common.h"
#include "gles2N64.h"
#include "VI.h"
#include "OpenGL.h"
#include "N64.h"
#include "gSP.h"
#include "gDP.h"
#include "RSP.h"
#include "Debug.h"
#include "Config.h"

#include "../../Graphics/RDP/gDP_state.h"

VIInfo gln64VI;

void VI_UpdateSize(void)
{
   float xScale  = _FIXED2FLOAT( _SHIFTR( *gfx_info.VI_X_SCALE_REG, 0, 12 ), 10 );
	uint32_t vScale  = _SHIFTR(*gfx_info.VI_Y_SCALE_REG, 0, 12);

   uint32_t hEnd = _SHIFTR( *gfx_info.VI_H_START_REG, 0, 10 );
   uint32_t hStart = _SHIFTR( *gfx_info.VI_H_START_REG, 16, 10 );

   // These are in half-lines, so shift an extra bit
   uint32_t vEnd = _SHIFTR( *gfx_info.VI_V_START_REG, 0, 10 );
   uint32_t vStart = _SHIFTR( *gfx_info.VI_V_START_REG, 16, 10 );

	gln64VI.real_height = vEnd > vStart ? (((vEnd - vStart) >> 1) * vScale) >> 10 : 0;
   gln64VI.width = *gfx_info.VI_WIDTH_REG;
	gln64VI.interlaced = (*gfx_info.VI_STATUS_REG & 0x40) != 0;
	if (gln64VI.interlaced)
   {
		float fullWidth = 640.0f * xScale;
		if (*gfx_info.VI_WIDTH_REG > fullWidth)
      {
			const uint32_t scale = (uint32_t)floorf(*gfx_info.VI_WIDTH_REG / fullWidth + 0.5f);
			gln64VI.width /= scale;
			gln64VI.real_height *= scale;
		}
		if (gln64VI.real_height % 2 == 1)
			--gln64VI.real_height;
	}

	gln64VI.PAL = (*gfx_info.VI_V_SYNC_REG & 0x3ff) > 550;
	if (gln64VI.PAL && (vEnd - vStart) > 478)
   {
		gln64VI.height = (uint32_t)(gln64VI.real_height*1.0041841f);
		if (gln64VI.height > 576)
			gln64VI.height = gln64VI.real_height = 576;
	}
	else
   {
		gln64VI.height = (uint32_t)(gln64VI.real_height*1.0126582f);
		if (gln64VI.height > 480)
			gln64VI.height = gln64VI.real_height = 480;
	}
	if (gln64VI.height % 2 == 1)
		--gln64VI.height;

	gln64VI.rwidth = gln64VI.width != 0 ? 1.0f / gln64VI.width : 0.0f;
	gln64VI.rheight = gln64VI.height != 0 ? 1.0f / gln64VI.height : 0.0f;
}

void VI_UpdateScreen(void)
{
   if (*gfx_info.VI_ORIGIN_REG != gln64VI.lastOrigin)
   {
      VI_UpdateSize();
      OGL_UpdateScale();
   }

   if (gSP.changed & CHANGED_COLORBUFFER)
   {
      OGL_SwapBuffers();
      gSP.changed &= ~CHANGED_COLORBUFFER;
      gln64VI.lastOrigin = *gfx_info.VI_ORIGIN_REG;
   }
}
