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
//
// Created by Gonetz, 2008
//
//****************************************************************
#include "../../Graphics/GBI.h"
#include "../../Graphics/HLE/Microcode/turbo3d.h"
#include "../../Graphics/HLE/Microcode/t3dux.h"

/******************Turbo3D microcode*************************/

/* @size bytes of RDRAM at @addr: NULL where the game's address has them past
 * its end */
static const void *t3d_at(uint32_t addr, uint32_t size)
{
   return addr + size <= BMASK + 1 ? &gfx_info.RDRAM[addr & ~3u] : NULL;
}

/* the last G_SETTILE of such a list, for T3DUX */
static uint32_t t3d_settile[2];

static void t3dProcessRDP(uint32_t cmds)
{
   const uint32_t *w;
   uint32_t addr = RSP_SegmentToPhysical(cmds);

   if (addr < 4)
      return;
   __RSP.bLLE = 1;
   while ((w = (const uint32_t*)t3d_at(addr, 8)) != NULL && w[0] + w[1])
   {
      const uint32_t cmd = w[0] >> 24;
      __RSP.w0 = w[0];
      __RSP.w1 = w[1];
      addr    += 8;
      if (cmd == G_TEXRECT || cmd == G_TEXRECTFLIP)
      {
         if ((w = (const uint32_t*)t3d_at(addr, 8)) == NULL)
            break;
         __RDP.w2 = w[0];
         __RDP.w3 = w[1];
         addr    += 8;
      }
      else if (cmd == G_SETTILE)
      {
         t3d_settile[0] = __RSP.w0;
         t3d_settile[1] = __RSP.w1;
      }
      gfx_instruction[0][cmd](__RSP.w0, __RSP.w1);
   }
   __RSP.bLLE = 0;
}

static void t3dLoadGlobState(uint32_t pgstate)
{
   unsigned s;
   const struct T3DGlobState *gstate = (const struct T3DGlobState*)t3d_at(RSP_SegmentToPhysical(pgstate), sizeof(*gstate));

   if (!gstate)
      return;
   rdp_setothermode(gstate->othermode0, gstate->othermode1);

   for (s = 0; s < 16; s++)
      glide64gSPSegment(s, gstate->segBases[s]);

   gSPViewport(pgstate + 80);

   t3dProcessRDP(gstate->rdpCmds);
}

/* @v, of which the attributes are there, put where the matrix has x, y and z */
static void t3d_transform(VERTEX *v, float x, float y, float z)
{
   v->uv_scaled = 0;
   v->x         = x*rdp.combined[0][0] + y*rdp.combined[1][0] + z*rdp.combined[2][0] + rdp.combined[3][0];
   v->y         = x*rdp.combined[0][1] + y*rdp.combined[1][1] + z*rdp.combined[2][1] + rdp.combined[3][1];
   v->z         = x*rdp.combined[0][2] + y*rdp.combined[1][2] + z*rdp.combined[2][2] + rdp.combined[3][2];
   v->w         = x*rdp.combined[0][3] + y*rdp.combined[1][3] + z*rdp.combined[2][3] + rdp.combined[3][3];

   if (fabs(v->w) < 0.001)
      v->w              = 0.001f;
   v->oow               = 1.0f / v->w;
   v->x_w               = v->x * v->oow;
   v->y_w               = v->y * v->oow;
   v->z_w               = v->z * v->oow;

   v->uv_calculated     = 0xFFFFFFFF;
   v->screen_translated = 0;

   v->scr_off = 0;
   if (v->x < -v->w)
      v->scr_off |= X_CLIP_MAX;
   if (v->x > v->w)
      v->scr_off |= X_CLIP_MIN;
   if (v->y < -v->w)
      v->scr_off |= Y_CLIP_MAX;
   if (v->y > v->w)
      v->scr_off |= Y_CLIP_MIN;
   if (v->w < 0.1f)
      v->scr_off |= Z_CLIP_MAX;
}

static void t3d_vertex(uint32_t addr, uint32_t v0, uint32_t n)
{
   uint32_t i;
   float x, y, z;

   n <<= 4;

   for (i = 0; i < n; i+=16)
   {
      VERTEX *v    = &rdp.vtx[v0 + (i>>4)];
      x            = (float)((int16_t*)gfx_info.RDRAM)[(((addr+i) >> 1) + 0)^1];
      y            = (float)((int16_t*)gfx_info.RDRAM)[(((addr+i) >> 1) + 1)^1];
      z            = (float)((int16_t*)gfx_info.RDRAM)[(((addr+i) >> 1) + 2)^1];
      v->flags     = ((uint16_t*)gfx_info.RDRAM)[(((addr+i) >> 1) + 3)^1];
      v->ou        = 2.0f * (float)((int16_t*)gfx_info.RDRAM)[(((addr+i) >> 1) + 4)^1];
      v->ov        = 2.0f * (float)((int16_t*)gfx_info.RDRAM)[(((addr+i) >> 1) + 5)^1];
      v->r         = ((uint8_t*)gfx_info.RDRAM)[(addr+i + 12)^3];
      v->g         = ((uint8_t*)gfx_info.RDRAM)[(addr+i + 13)^3];
      v->b         = ((uint8_t*)gfx_info.RDRAM)[(addr+i + 14)^3];
      v->a         = ((uint8_t*)gfx_info.RDRAM)[(addr+i + 15)^3];

      t3d_transform(v, x, y, z);
   }
}

/* Vertices which are where they go on the screen: x and y, and the depth, in
 * place of what one to transform has there */
static void t3d_place_vertices(uint32_t addr, uint32_t count)
{
   uint32_t i;
   for (i = 0; i < count; i++, addr += 16)
   {
      const uint32_t *w = (const uint32_t*)&gfx_info.RDRAM[addr & BMASK & ~7u];
      VERTEX *v         = &rdp.vtx[i];
      v->w              = 1.0f;
      v->oow            = 1.0f;
      v->scr_off        = 0;
      glide64gSPModifyVertex(i, G_MWO_POINT_XYSCREEN, w[0]);
      glide64gSPModifyVertex(i, G_MWO_POINT_ZSCREEN, w[1]);
   }
}

static void t3dLoadObject(uint32_t pstate, uint32_t pvtx, uint32_t ptri)
{
   int t;
   struct T3DState *ostate = (struct T3DState*)&gfx_info.RDRAM[RSP_SegmentToPhysical(pstate)];
   rdp.cur_tile = (ostate->textureState)&7;

   /* texels at their full size: it has no gSPTexture */
   gSP.texture.scales = 0.015625;
   gSP.texture.scalet = 0.015625;

   __RSP.w0 = ostate->othermode0;
   __RSP.w1 = ostate->othermode1;
   rdp_setothermode(__RSP.w0, __RSP.w1);

   /* the object's alone, and the depth goes by the other mode */
   uc0_cleargeometrymode(0, ~0u);
   uc0_setgeometrymode(0, G_SHADING_SMOOTH | G_SHADE | G_ZBUFFER |
         ((ostate->renderState & T3D_CULL_BACK) && !(ostate->flag & T3D_NO_XFM) ? G_CULL_BACK : 0));

   if (!(ostate->flag&1)) //load matrix
   {
      uint32_t addr = RSP_SegmentToPhysical(pstate+sizeof(struct T3DState)) & BMASK;
      load_matrix(rdp.combined, addr);
   }

   g_gdp.flags |= UPDATE_SCISSOR;

   if (pvtx) /* load vtx */
   {
      const uint32_t addr = RSP_SegmentToPhysical(pvtx);
      t3d_vertex(addr, ostate->flag & T3D_NO_XFM ? 0 : ostate->vtxV0, ostate->vtxCount);
      if (ostate->flag & T3D_NO_XFM)
         t3d_place_vertices(addr, ostate->vtxCount);
   }

   t3dProcessRDP(ostate->rdpCmds);

   if (ptri)
   {
      uint32_t addr = RSP_SegmentToPhysical(ptri);

      update();

      for (t = 0; t < ostate->triCount; t++)
      {
         struct T3DTriN *tri = (struct T3DTriN*)&gfx_info.RDRAM[addr];
         addr += 4;
			glide64gSP1Triangle(tri->v0, tri->v1, tri->v2, 0);
      }
   }
}

/* @n vertices of T3DUX at @addr, their colors at @colors */
static void t3dux_vertex(uint32_t addr, uint32_t colors, uint32_t n)
{
   uint32_t i;
   const uint32_t *place = (const uint32_t*)t3d_at(addr, n * 8);
   const uint32_t *color = (const uint32_t*)t3d_at(colors, n * 4);

   if (!place || !color)
      return;
   for (i = 0; i < n; i++, place += 2)
   {
      VERTEX *v = &rdp.vtx[i];
      v->flags  = 0;
      v->ou     = v->ov = 0.0f;
      v->r      = (uint8_t)(color[i] >> 24);
      v->g      = (uint8_t)(color[i] >> 16);
      v->b      = (uint8_t)(color[i] >> 8);
      v->a      = (uint8_t)color[i];
      t3d_transform(v, (float)(int16_t)(place[0] >> 16), (float)(int16_t)(place[0] & 0xFFFF), (float)(int16_t)(place[1] >> 16));
   }
}

static void t3duxLoadObject(uint32_t pstate, uint32_t pvtx, uint32_t ptri, uint32_t pcol)
{
   const uint32_t attribs    = RSP_SegmentToPhysical(pcol);
   const struct T3DUXState *o = (const struct T3DUXState*)t3d_at(RSP_SegmentToPhysical(pstate), sizeof(*o));
   const struct T3DUXTriN *tri;
   uint32_t t, i;

   if (!o)
      return;
   rdp.cur_tile = 0;

   __RSP.w0 = o->othermode0;
   __RSP.w1 = o->othermode1;
   rdp_setothermode(__RSP.w0, __RSP.w1);

   /* without perspective the texture is by half of what the RSP has, and this
    * microcode has twice of the others' */
   gSP.texture.scales = gSP.texture.scalet = gDP.otherMode.texturePersp ? 0.015625f : 0.03125f;

   uc0_cleargeometrymode(0, ~0u);
   uc0_setgeometrymode(0, G_SHADING_SMOOTH | G_SHADE | G_ZBUFFER | G_CULL_BACK);

   if (!(o->matrixFlag & 1))
   {
      const uint32_t addr = RSP_SegmentToPhysical(pstate + sizeof(*o)) & BMASK;
      if (t3d_at(addr, 64))
         load_matrix(rdp.combined, addr);
   }

   g_gdp.flags |= UPDATE_SCISSOR;

   if (pvtx)
      t3dux_vertex(RSP_SegmentToPhysical(pvtx), attribs, o->vtxCount);

   t3dProcessRDP(o->rdpCmds);

   if (!ptri || !(tri = (const struct T3DUXTriN*)t3d_at(RSP_SegmentToPhysical(ptri), o->triCount * sizeof(*tri))))
      return;

   update();
   for (t = 0; t < o->triCount; t++, tri++)
   {
      VERTEX *v[3];
      const uint8_t tex[3] = { tri->v0tex, tri->v1tex, tri->v2tex };

      if (tri->pal != 0 && t3d_settile[0] != 0 && T3DUX_TILE_PALETTE(t3d_settile[1], tri->pal) != t3d_settile[1])
      {
         t3d_settile[1] = T3DUX_TILE_PALETTE(t3d_settile[1], tri->pal);
         rdp_settile(t3d_settile[0], t3d_settile[1]);
      }
      if (tri->v0 >= o->vtxCount || tri->v1 >= o->vtxCount || tri->v2 >= o->vtxCount)
         continue;

      v[0] = &rdp.vtx[tri->v0];
      v[1] = &rdp.vtx[tri->v1];
      v[2] = &rdp.vtx[tri->v2];
      /* the attributes are the triangle's: its vertices have them until the
       * next (it goes to the GPU's as it is drawn) */
      for (i = 0; i < 3; i++)
      {
         const uint32_t *w;
         if (T3DUX_IS_TEXTURED(o) && (w = (const uint32_t*)t3d_at(attribs + tex[i] * 4, 4)))
         {
            v[i]->ou            = 2.0f * (int16_t)(*w >> 16);
            v[i]->ov            = 2.0f * (int16_t)(*w & 0xFFFF);
            v[i]->uv_scaled     = 0;
            v[i]->uv_calculated = 0xFFFFFFFF;
         }
         if (T3DUX_IS_FLAT(o) && (w = (const uint32_t*)t3d_at(attribs + tri->flag * 4, 4)))
         {
            v[i]->r = (uint8_t)(*w >> 24);
            v[i]->g = (uint8_t)(*w >> 16);
            v[i]->b = (uint8_t)(*w >> 8);
            v[i]->a = (uint8_t)*w;
         }
      }
      glide64gSP1Triangle(tri->v0, tri->v1, tri->v2, 0);
   }
}

/* @ux: T3DUX's list (t3dux.h) */
static void Turbo3D(int ux)
{
   settings.ucode = ucode_Fast3D;
   t3d_settile[0] = t3d_settile[1] = 0;

   do
   {
      uint32_t          a = __RSP.PC[__RSP.PCi] & BMASK;
      uint32_t    pgstate = ((uint32_t*)gfx_info.RDRAM)[a>>2];
      uint32_t       ptri = ((uint32_t*)gfx_info.RDRAM)[(a>>2)+3];
      uint32_t       pvtx = ((uint32_t*)gfx_info.RDRAM)[(a>>2)+2];

      uint32_t     pstate = ((uint32_t*)gfx_info.RDRAM)[(a>>2)+1];

      if (!pstate)
      {
         __RSP.halt = 1;
         break;
      }

      if (pgstate)
         t3dLoadGlobState(pgstate);
      if (ux)
         t3duxLoadObject(pstate, pvtx, ptri, ((uint32_t*)gfx_info.RDRAM)[(a>>2)+4]);
      else
         t3dLoadObject(pstate, pvtx, ptri);

      // Go to the next instruction
      __RSP.PC[__RSP.PCi] += ux ? 24 : 16;
   }while(1);

   // rdp_fullsync();
   
   settings.ucode = ux ? ucode_T3DUX : ucode_Turbo3d;
}
