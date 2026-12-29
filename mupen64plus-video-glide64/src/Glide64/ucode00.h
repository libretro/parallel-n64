/*
* Glide64 - Glide video plugin for Nintendo 64 emulators.
* Copyright (c) 2002  Dave2001
* Copyright (c) 2003-2009  Sergey 'Gonetz' Lipski
*
* This program is free software; you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation; either version 2 of the License, or
* any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program; if not, write to the Free Software
* Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
*/

//****************************************************************
//
// Glide64 - Glide Plugin for Nintendo 64 emulators
// Project started on December 29th, 2001
//
// Authors:
// Dave2001, original author, founded the project in 2001, left it in 2002
// Gugaman, joined the project in 2002, left it in 2002
// Sergey 'Gonetz' Lipski, joined the project in 2002, main author since fall of 2002
// Hiroshi 'KoolSmoky' Morii, joined the project in 2007
//
//****************************************************************
//
// To modify Glide64:
// * Write your name and (optional)email, commented by your work, so I know who did it, and so that you can find which parts you modified when it comes time to send it to me.
// * Do NOT send me the whole project or file that you modified.  Take out your modified code sections, and tell me where to put them.  If people sent the whole thing, I would have many different versions, but no idea how to combine them all.
//
//****************************************************************
#include "../../../Graphics/GBI.h"
#include "../../../Graphics/HLE/Microcode/Fast3D.h"
#include "../../../Graphics/RDP/rdp_yuv.h"
#include "../../../Graphics/RSP/rsp_othermode.h"

/* uc0:vertex - loads vertices */
static void uc0_vertex(uint32_t w0, uint32_t w1)
{
   glide64gSPVertex(
         RSP_SegmentToPhysical(__RSP.w1),    /* Address */
         _SHIFTR(w0, 20, 4) + 1,             /* Number of vertices to copy */
         _SHIFTR(w0, 16, 4)                  /* Current vertex */
         );
}

// ** Definitions **

/* uc0:matrix - performs matrix operations */
static void uc0_matrix(uint32_t w0, uint32_t w1)
{
   glide64gSPMatrix(w1, _SHIFTR(w0, 16, 8));
}

/* uc0:displaylist - makes a call to another section of code */

static void uc0_displaylist(uint32_t w0, uint32_t w1)
{
   uint32_t addr = RSP_SegmentToPhysical(w1);

   /* This fixes partially Gauntlet: Legends */
   if (addr == __RSP.PC[__RSP.PCi] - 8)
      return;

   switch (_SHIFTR(w0, 16, 8))
   {
      case G_DL_PUSH:
         glide64gSPDisplayList(w1);
         break;
      case G_DL_NOPUSH:
         glide64gSPBranchList(w1);
         break;
   }
}

/* tri1 - renders a triangle */
static void uc0_tri1(uint32_t w0, uint32_t w1)
{
	glide64gSP1Triangle( _SHIFTR( w1, 16, 8 ) / 10,
				  _SHIFTR( w1, 8, 8 ) / 10,
				  _SHIFTR( w1, 0, 8 ) / 10, 0);
}

static void uc0_tri1_mischief(uint32_t w0, uint32_t w1)
{
   int i;
   VERTEX *v[3];

   v[0]           = &rdp.vtx[_SHIFTR(w1, 16, 8) / 10];
   v[1]           = &rdp.vtx[_SHIFTR(w1,  8, 8) / 10];
   v[2]           = &rdp.vtx[_SHIFTR(w1,  0, 8) / 10];

   rdp.force_wrap = false;

   for (i = 0; i < 3; i++)
   {
      if (v[i]->ou < 0.0f || v[i]->ov < 0.0f)
      {
         rdp.force_wrap = true;
         break;
      }
   }

   glide64gSP1Triangle(
         _SHIFTR(w1, 16, 8) / 10,
         _SHIFTR(w1,  8, 8) / 10,
         _SHIFTR(w1,  0, 8) / 10,
         0 
         );
}

static void uc0_culldl(uint32_t w0, uint32_t w1)
{
	glide64gSPCullDisplayList( _SHIFTR( w0, 0, 24 ) / 40, (w1 / 40) - 1 );
}

static void uc0_popmatrix(uint32_t w0, uint32_t w1)
{
   glide64gSPPopMatrix( w1 );
}

/* uc0:moveword - moves a word to someplace, like the segment pointers */
static void uc0_moveword(uint32_t w0, uint32_t w1)
{
   // Find which command this is (lowest byte of cmd0)
   switch (_SHIFTR( w0, 0, 8))
   {
      case G_MW_MATRIX:
         break;
      case G_MW_NUMLIGHT:
         glide64gSPNumLights( ((w1 - 0x80000000) >> 5) - 1 );
         break;
      case G_MW_CLIP:
         if (((w0 >> 8)&0xFFFF) == 0x04)
            glide64gSPClipRatio(w1);
         break;

      case G_MW_SEGMENT:
         if ((w1 & BMASK)<BMASK)
            glide64gSPSegment((w0 >> 10) & 0x0F, w1);
         break;
      case G_MW_FOG:
         glide64gSPFogFactor((int16_t)_SHIFTR(w1, 16, 16), (int16_t)_SHIFTR(w1, 0, 16));
         break;
      case G_MW_LIGHTCOL:
         switch (_SHIFTR( w0, 8, 16 ))
         {
            case F3D_MWO_aLIGHT_1:
               gSPLightColor( LIGHT_1, w1 );
               break;
            case F3D_MWO_aLIGHT_2:
               gSPLightColor( LIGHT_2, w1 );
               break;
            case F3D_MWO_aLIGHT_3:
               gSPLightColor( LIGHT_3, w1 );
               break;
            case F3D_MWO_aLIGHT_4:
               gSPLightColor( LIGHT_4, w1 );
               break;
            case F3D_MWO_aLIGHT_5:
               gSPLightColor( LIGHT_5, w1 );
               break;
            case F3D_MWO_aLIGHT_6:
               gSPLightColor( LIGHT_6, w1 );
               break;
            case F3D_MWO_aLIGHT_7:
               gSPLightColor( LIGHT_7, w1 );
               break;
            case F3D_MWO_aLIGHT_8:
               gSPLightColor( LIGHT_8, w1 );
               break;
         }
         break;

      case G_MW_POINTS:
         {
            const uint32_t val = _SHIFTR(w0, 8, 16);
            glide64gSPModifyVertex(val / 40, val % 40, w1);
         }
         break;
      case G_MW_PERSPNORM:
         break;
   }
}

static void uc0_texture(uint32_t w0, uint32_t w1)
{
   glide64gSPTexture(
         _SHIFTR(w1, 16, 16), /* sc */
         _SHIFTR(w1,  0, 16), /* tc */
         _SHIFTR(w0, 11, 3),  /* level */
         _SHIFTR(w0, 8, 3),   /* tile */
         _SHIFTR(w0, 0, 8)    /* on */
         );
}

/* The RDP's modes, a word at a time. @touched: the bits set, changed or not */
static void othermode_h_set(uint32_t touched, uint32_t mode)
{
   const uint32_t changed = gDP.otherMode.h ^ mode;
   const bool copied      = ((gDP.otherMode.h >> 20) & 3) == G_CYC_COPY || ((mode >> 20) & 3) == G_CYC_COPY;

   gDP.otherMode.h = mode;

   /* what texels are read as */
   if ((changed & 0x0000C000) || (copied && (changed & 0x00300000)))
      g_gdp.flags |= UPDATE_TEXTURE;

   if (touched & (0x00003000 | RDP_YUV_MODE_BITS)) /* filter mode, and how YUV is converted */
      g_gdp.flags |= UPDATE_TEXTURE;

   if (touched & 0x0000C000) /* tlut mode	*/
   {		
      rdp.tlut_mode = (uint8_t)((gDP.otherMode.h & 0x0000C000) >> 14);		
      if (rdp.tlut_mode == 1) /* a kind of palette, and none turned on */
         rdp.tlut_mode = 0;
      FRDP ("tlut mode: %s\n", str_tlut[rdp.tlut_mode]);		
   }

   if (touched & 0x00300000) // cycle type
      g_gdp.flags |= UPDATE_ZBUF_ENABLED;
}

static void othermode_l_set(uint32_t touched, uint32_t mode)
{
   gDP.otherMode.l = mode;

   if (touched & RDP_ALPHA_COMPARE) // alpha compare
      g_gdp.flags |= UPDATE_ALPHA_COMPARE;

   if (touched & 0xFFFFFFF8) // rendermode / blender bits
   {
      rdp.render_mode_changed |= rdp.rm ^ gDP.otherMode.l;
      rdp.rm = gDP.otherMode.l;
      if (settings.flame_corona && (rdp.rm == 0x00504341)) //hack for flame's corona
         gDP.otherMode.l |= 0x00000010;
   }

   // there is not one setothermode_l that's not handled :)
}

/* The microcodes' own copies of them (rsp_othermode.h): Fast3D's and F3DEX
 * 1.x's, and F3DEX2's */
static struct rsp_othermode uc0_own;
static struct rsp_othermode uc2_own;

/* a microcode loaded by a list, its data at @data */
static void uc0_loadothermode(uint32_t data)
{
   rsp_othermode_start(&uc0_own, gfx_info.RDRAM, BMASK + 1, data);
}

/* a task */
static void uc0_startothermode(uint32_t data)
{
   uc0_loadothermode(data);
   rsp_othermode_start_f3dex2(&uc2_own, gfx_info.RDRAM, BMASK + 1, data, gDP.otherMode.h, gDP.otherMode.l);
}

/* both words of a copy as they send them, with a command that set @h and @l */
static void uc0_sendothermode(const struct rsp_othermode *own, uint32_t h, uint32_t l)
{
   const uint32_t mode = own->h & 0x00FFFFFF;

   othermode_h_set(h | (gDP.otherMode.h ^ mode) | 0x0000C000, mode);
   othermode_l_set(l | (gDP.otherMode.l ^ own->l), own->l);
}

static void uc0_setothermode_h(uint32_t w0, uint32_t w1)
{
   uint32_t mask;
   switch (settings.ucode)
   {
      case ucode_F3DEX2:
      case ucode_CBFD:
         rsp_othermode_h_f3dex2(&uc2_own, w0, w1);
         uc0_sendothermode(&uc2_own, rsp_othermode_mask_f3dex2(w0) | w1, 0);
         break;
      case ucode_S2DEX:
      case ucode_zSort:
         /* (these go on from what the RDP has) */
         mask = rsp_othermode_mask_s2dex(w0);
         othermode_h_set(mask | w1, (gDP.otherMode.h & ~mask) | w1);
         break;
      default:
         rsp_othermode_h_f3d(&uc0_own, w0, w1);
         uc0_sendothermode(&uc0_own, rsp_othermode_mask_f3d(w0) | w1, 0);
         break;
   }
}

static void uc0_setothermode_l(uint32_t w0, uint32_t w1)
{
   uint32_t mask;
   switch (settings.ucode)
   {
      case ucode_F3DEX2:
      case ucode_CBFD:
         rsp_othermode_l_f3dex2(&uc2_own, w0, w1);
         uc0_sendothermode(&uc2_own, 0, rsp_othermode_mask_f3dex2(w0) | w1);
         break;
      case ucode_S2DEX:
      case ucode_zSort:
         mask = rsp_othermode_mask_s2dex(w0);
         othermode_l_set(mask | w1, (gDP.otherMode.l & ~mask) | w1);
         break;
      default:
         rsp_othermode_l_f3d(&uc0_own, w0, w1);
         uc0_sendothermode(&uc0_own, 0, rsp_othermode_mask_f3d(w0) | w1);
         break;
   }
}

static void uc0_setgeometrymode(uint32_t w0, uint32_t w1)
{
   glide64gSPSetGeometryMode(w1);

   if (w1 & G_ZBUFFER)
   {
      if (!(rdp.flags & ZBUF_ENABLED))
      {
         rdp.flags |= ZBUF_ENABLED;
         g_gdp.flags |= UPDATE_ZBUF_ENABLED;
      }
   }
   if (w1 & G_CULL_FRONT)
   {
      if (!(rdp.flags & CULL_FRONT))
      {
         rdp.flags |= CULL_FRONT;
         g_gdp.flags |= UPDATE_CULL_MODE;
      }
   }
   if (w1 & G_CULL_BACK)
   {
      if (!(rdp.flags & CULL_BACK))
      {
         rdp.flags |= CULL_BACK;
         g_gdp.flags |= UPDATE_CULL_MODE;
      }
   }

   if (w1 & G_FOG)
   {
      if (!(rdp.flags & FOG_ENABLED))
      {
         rdp.flags |= FOG_ENABLED;
      }
   }
}


static void uc0_cleargeometrymode(uint32_t w0, uint32_t w1)
{
   //FRDP("uc0:cleargeometrymode %08lx\n", w1);

   glide64gSPClearGeometryMode(w1);

   if (w1 & G_ZBUFFER)
   {
      if (rdp.flags & ZBUF_ENABLED)
      {
         rdp.flags ^= ZBUF_ENABLED;
         g_gdp.flags |= UPDATE_ZBUF_ENABLED;
      }
   }
   if (w1 & G_CULL_FRONT)
   {
      if (rdp.flags & CULL_FRONT)
      {
         rdp.flags ^= CULL_FRONT;
         g_gdp.flags |= UPDATE_CULL_MODE;
      }
   }
   if (w1 & G_CULL_BACK)
   {
      if (rdp.flags & CULL_BACK)
      {
         rdp.flags ^= CULL_BACK;
         g_gdp.flags |= UPDATE_CULL_MODE;
      }
   }

   if (w1 & G_FOG)
   {
      if (rdp.flags & FOG_ENABLED)
      {
         rdp.flags ^= FOG_ENABLED;
      }
   }
}

static void uc0_line3d(uint32_t w0, uint32_t w1)
{
   uint32_t mode      = (rdp.flags & G_CULL_BOTH) >> CULLSHIFT;

   rdp.flags         |= G_CULL_BOTH;
   g_gdp.flags       |= UPDATE_CULL_MODE;

   glide64gSP1Triangle(
         _SHIFTR(w1,  8,  8) / 10,
         _SHIFTR(w1,  16, 8) / 10,
         _SHIFTR(w1,  16, 8) / 10,
         (uint16_t)(w1 & 0xFF) + 3
         );

   rdp.flags         ^= G_CULL_BOTH;
   rdp.flags         |= mode << CULLSHIFT;
   g_gdp.flags       |= UPDATE_CULL_MODE;
}

static void uc0_tri4(uint32_t w0, uint32_t w1)
{
	/* from the lowest bits up, as the microcode */
	glide64gSP4Triangles( _SHIFTR( w1,  4, 4 ), _SHIFTR( w0,  0, 4 ), _SHIFTR( w1,  0, 4 ),
				   _SHIFTR( w1, 12, 4 ), _SHIFTR( w0,  4, 4 ), _SHIFTR( w1,  8, 4 ),
				   _SHIFTR( w1, 20, 4 ), _SHIFTR( w0,  8, 4 ), _SHIFTR( w1, 16, 4 ),
				   _SHIFTR( w1, 28, 4 ), _SHIFTR( w0, 12, 4 ), _SHIFTR( w1, 24, 4 ) );
}
