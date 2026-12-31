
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

#include <math.h>
#include "Gfx_1.3.h"
#include "Util.h"
#include "Combine.h"
#include "3dmath.h"
#include "TexCache.h"
#include "FBImages.h"
#include "Framebuffer_glide64.h"
#include "../../../Graphics/GBI.h"
#include "../../Graphics/RDP/gDP_state.h"
#include "../../Graphics/RSP/gSP_funcs_C.h"
#include "../../Graphics/RSP/gSP_state.h"
#include "../../Graphics/RSP/RSP_state.h"
#include "../../../Graphics/RSP/rsp_clip.h"

extern int dzdx;
int glide64_fixed16(double v);
static int deltaZ;

/* The colours of a triangle that is not smooth, into the copies of its vertices
 * at @to: the primitive's without shade, or that of the vertex its command
 * names (Fast3D's; the first, otherwise). The alpha stays each vertex's, as the
 * RSP has it: the fog is in it. */
static void triangle_colors(VERTEX *to, VERTEX **vtx)
{
   const VERTEX *from = vtx[__RSP.w0 >> 24 == 0xBF ? (__RSP.w1 >> 24 & 3) % 3 : 0];
   const bool shade   = (gSP.geometryMode & G_SHADE) != 0;
   int i;

   for (i = 0; i < 3; i++)
   {
      to[i].r = shade ? from->r : (uint8_t)g_gdp.prim_color.r;
      to[i].g = shade ? from->g : (uint8_t)g_gdp.prim_color.g;
      to[i].b = shade ? from->b : (uint8_t)g_gdp.prim_color.b;
      if (!shade)
         to[i].a = (uint8_t)g_gdp.prim_color.a;
   }
}

/* A polygon with its corners on the screen, wound as its triangle: into RDRAM's
 * depth buffer where the game may read that, and into the batch as a fan */
void draw_fan(const grVertex *corners, unsigned count)
{
   grVertex *to;
   unsigned i;

   if (count < 3)
      return;
   DrawDepthBuffer(corners, count);
   if ((rdp.rm & 0xC10) == 0xC10)
      grDepthBiasLevel(-deltaZ);
   to = grBatchTriangles(count - 2);
   if (!to)
      return;
   for (i = 0; i < (count - 2) * 3; i++, to++)
   {
      const grVertex *from = &corners[i % 3 ? i / 3 + i % 3 : 0];
      *to   = *from;
      to->z = ScaleZ(from->z);
   }
}

/* The line a triangle of the line microcodes is, @linew quarters of a pixel to
 * either side */
static void draw_line(const grVertex *corners, uint16_t linew)
{
   const grVertex *from = &corners[0], *to = &corners[1];
   float width = linew * 0.25f, wx, wy;
   grVertex v[4];

   if (fabs(from->x - to->x) < 0.01 && fabs(from->y - to->y) < 0.01)
      to = &corners[2];

   if (fabs(from->y - to->y) < 0.0001)
   {
      wx = 0.0f;
      wy = width * rdp.scale_y;
   }
   else if (fabs(from->x - to->x) < 0.0001)
   {
      wx = -width * rdp.scale_x;
      wy = 0.0f;
   }
   else
   {
      const float dx  = to->x - from->x;
      const float dy  = to->y - from->y;
      const float len = sqrtf(dx*dx + dy*dy);
      wx = dy * width * rdp.scale_x / len;
      wy = dx * width * rdp.scale_y / len;
   }

   v[0]    = v[1] = *from;
   v[2]    = v[3] = *to;
   v[0].z  = v[1].z = ScaleZ(from->z);
   v[2].z  = v[3].z = ScaleZ(to->z);
   v[0].x += wx;   v[0].y -= wy;
   v[1].x -= wx;   v[1].y += wy;
   v[2].x += wx;   v[2].y -= wy;
   v[3].x -= wx;   v[3].y += wy;
   grDrawVertices(GR_TRIANGLE_STRIP, 4, v);
}

void update_scissor(bool set_scissor)
{
   if (!(g_gdp.flags & UPDATE_SCISSOR))
      return;

   if (set_scissor)
   {
      rdp.scissor.ul_x = (uint32_t)rdp.clip_min_x;
      rdp.scissor.lr_x = (uint32_t)rdp.clip_max_x;
      rdp.scissor.ul_y = (uint32_t)rdp.clip_min_y;
      rdp.scissor.lr_y = (uint32_t)rdp.clip_max_y;
   }
   else
   {
      rdp.scissor.ul_x = (uint32_t)(g_gdp.__clip.xh * rdp.scale_x + rdp.offset_x);
      rdp.scissor.lr_x = (uint32_t)(g_gdp.__clip.xl * rdp.scale_x + rdp.offset_x);
      rdp.scissor.ul_y = (uint32_t)(g_gdp.__clip.yh * rdp.scale_y + rdp.offset_y);
      rdp.scissor.lr_y = (uint32_t)(g_gdp.__clip.yl * rdp.scale_y + rdp.offset_y);
   }

   grClipWindow (rdp.scissor.ul_x, rdp.scissor.ul_y, rdp.scissor.lr_x, rdp.scissor.lr_y);

   g_gdp.flags ^= UPDATE_SCISSOR;
}

static void glide64_z_compare(void)
{
   int depthbias_level = 0;
   int depthbuf_func   = GR_CMP_ALWAYS;
   int depthmask_val   = false;
   g_gdp.flags ^= UPDATE_ZBUF_ENABLED;

   if (((rdp.flags & ZBUF_ENABLED) || ((gDP.otherMode.depthSource == G_ZS_PRIM) && (((gDP.otherMode.h & RDP_CYCLE_TYPE) >> 20) < G_CYC_COPY))))
   {
      if (rdp.flags & ZBUF_COMPARE)
      {
         switch (gDP.otherMode.depthMode)
         {
            case ZMODE_OPA:
               depthbuf_func   = settings.zmode_compare_less ? GR_CMP_LESS : GR_CMP_LEQUAL;
               break;
            case ZMODE_INTER:
               depthbias_level = -4;
               depthbuf_func   = settings.zmode_compare_less ? GR_CMP_LESS : GR_CMP_LEQUAL;
               break;
            case ZMODE_XLU:
               if (settings.ucode == 7)
                  depthbias_level = -4;
               depthbuf_func = GR_CMP_LESS;
               break;
            case ZMODE_DEC:
               // will be set dynamically per polygon
               //grDepthBiasLevel(-deltaZ);
               depthbuf_func = GR_CMP_LEQUAL;
               break;
         }
      }

      if (rdp.flags & ZBUF_UPDATE)
         depthmask_val = true;
   }

   grDepthBiasLevel(depthbias_level);
   grDepthBufferFunction (depthbuf_func);
   grDepthMask(depthmask_val);
}

//
// update - update states if they need it
//
void update(void)
{
   bool set_scissor = false;

   FBImages_Begin();

   // Check for rendermode changes
   // Z buffer
   if (rdp.render_mode_changed & 0x00000C30)
   {
      FRDP (" |- render_mode_changed zbuf - decal: %s, update: %s, compare: %s\n",
            str_yn[(gDP.otherMode.l & G_CULL_BACK)?1:0],
            str_yn[(gDP.otherMode.l & UPDATE_BIASLEVEL)?1:0],
            str_yn[(gDP.otherMode.alphaCompare)?1:0]);

      rdp.render_mode_changed &= ~0x00000C30;
      g_gdp.flags |= UPDATE_ZBUF_ENABLED;

      // Update?
      if (gDP.otherMode.depthUpdate)
         rdp.flags |= ZBUF_UPDATE;
      else
         rdp.flags &= ~ZBUF_UPDATE;

      // Compare?
      if (gDP.otherMode.depthCompare)
         rdp.flags |= ZBUF_COMPARE;
      else
         rdp.flags &= ~ZBUF_COMPARE;
   }

   // Alpha compare
   if (rdp.render_mode_changed & 0x00F07088) /* what GDP_CVG_ALPHA_CUTS reads */
   {
      FRDP (" |- render_mode_changed alpha compare - on: %s\n",
            str_yn[(gDP.otherMode.l & CULL_FRONT)?1:0]);
      /* the others are cleared below */
      rdp.render_mode_changed &= ~0x00005088;
      g_gdp.flags |= UPDATE_ALPHA_COMPARE;

      if (GDP_CVG_ALPHA_CUTS(gDP.otherMode))
         rdp.flags |= ALPHA_COMPARE;
      else
         rdp.flags &= ~ALPHA_COMPARE;
   }

   if (rdp.render_mode_changed & CULL_BACK) // alpha cvg sel
   {
      FRDP (" |- render_mode_changed alpha cvg sel - on: %s\n",
            str_yn[(gDP.otherMode.l & CULL_BACK)?1:0]);
      rdp.render_mode_changed &= ~CULL_BACK;
      g_gdp.flags |= UPDATE_COMBINE;
      g_gdp.flags |= UPDATE_ALPHA_COMPARE;
   }

   // Force blend
   if (rdp.render_mode_changed & 0xFFFF0000)
   {
      FRDP (" |- render_mode_changed force_blend - %08lx\n", gDP.otherMode.l&0xFFFF0000);
      rdp.render_mode_changed &= 0x0000FFFF;
      g_gdp.flags |= UPDATE_COMBINE;
   }

   // Combine MUST go before texture
   if ((g_gdp.flags & UPDATE_COMBINE) && rdp.allow_combine)
   {

      LRDP (" |-+ update_combine\n");
      Combine ();
   }

   if (g_gdp.flags & UPDATE_TEXTURE)  // note: UPDATE_TEXTURE and UPDATE_COMBINE are the same
   {
      rdp.tex_ctr ++;
      if (rdp.tex_ctr == 0xFFFFFFFF)
         rdp.tex_ctr = 0;

      TexCache ();
      g_gdp.flags ^= UPDATE_TEXTURE;
   }

   if (g_gdp.flags & UPDATE_ZBUF_ENABLED)
      glide64_z_compare();

   // Alpha compare
   if (g_gdp.flags & UPDATE_ALPHA_COMPARE)
   {
      g_gdp.flags ^= UPDATE_ALPHA_COMPARE;

      if (gDP.otherMode.alphaCompare == 1 && !(gDP.otherMode.alphaCvgSel) && (!gDP.otherMode.forceBlender || (g_gdp.blend_color.a)))
      {
         uint8_t reference = (uint8_t)g_gdp.blend_color.a;
         grAlphaTestFunction (reference ? GR_CMP_GEQUAL : GR_CMP_GREATER, reference, 1);
         FRDP (" |- alpha compare: blend: %02lx\n", reference);
      }
      else
      {
         if (rdp.flags & ALPHA_COMPARE)
         {
            bool cond_set = (gDP.otherMode.l & 0x5000) == 0x5000;
            grAlphaTestFunction (!cond_set ? GR_CMP_GEQUAL : GR_CMP_GREATER, 0x20, !cond_set ? 1 : 0);
            if (cond_set)
               grAlphaTestReferenceValue ((gDP.otherMode.alphaCompare == 3) ? (uint8_t)g_gdp.blend_color.a : 0x00);
         }
         else if (gDP.otherMode.alphaCompare == 3 && (!gDP.otherMode.alphaCvgSel || gDP.otherMode.cvgXAlpha))
            /* with a chance, below: none is not given one */
            grAlphaTestFunction (GR_CMP_GREATER, 0x00, 1);
         else
         {
            grAlphaTestFunction (GR_CMP_ALWAYS, 0x00, 0);
            LRDP (" |- alpha compare: none\n");
         }
      }
      if (gDP.otherMode.alphaCompare == 3 && ((gDP.otherMode.h & RDP_CYCLE_TYPE) >> 20) < G_CYC_COPY)
      {
         if (settings.old_style_adither || g_gdp.other_modes.alpha_dither_sel != 3)
         {
            LRDP (" |- alpha compare: dither\n");
            grStippleMode(settings.stipple_mode);
         }
         else
            grStippleMode(GR_STIPPLE_DISABLE);
      }
      else
      {
         //LRDP (" |- alpha compare: dither disabled\n");
         grStippleMode(GR_STIPPLE_DISABLE);
      }
   }

   // Cull mode (leave this in for z-clipped triangles)
   if (g_gdp.flags & UPDATE_CULL_MODE)
   {
      uint32_t mode;
      g_gdp.flags ^= UPDATE_CULL_MODE;
      mode = (rdp.flags & G_CULL_BOTH) >> CULLSHIFT;
      FRDP (" |- cull_mode - mode: %s\n", str_cull[mode]);
      switch (mode)
      {
         case 0: // cull none
         case 3: // cull both
            grCullMode(GR_CULL_DISABLE);
            break;
         case 1: // cull front
            grCullMode(GR_CULL_NEGATIVE);
            break;
         case 2: // cull back
            grCullMode (GR_CULL_POSITIVE);
            break;
      }
   }

   if (g_gdp.flags & UPDATE_VIEWPORT)
   {
      g_gdp.flags ^= UPDATE_VIEWPORT;
      {
         float scale_x = (float)fabs(gSP.viewport.vscale[0]);
         float scale_y = (float)fabs(gSP.viewport.vscale[1]);

         rdp.clip_min_x = MAX(gSP.viewport.vtrans[0] - scale_x + rdp.offset_x, 0.0f);
         rdp.clip_min_y = MAX(gSP.viewport.vtrans[1] - scale_y + rdp.offset_y, 0.0f);
         rdp.clip_max_x = MIN(gSP.viewport.vtrans[0] + scale_x + rdp.offset_x, settings.res_x);
         rdp.clip_max_y = MIN(gSP.viewport.vtrans[1] + scale_y + rdp.offset_y, settings.res_y);

         FRDP (" |- viewport - (%d, %d, %d, %d)\n", (uint32_t)rdp.clip_min_x, (uint32_t)rdp.clip_min_y, (uint32_t)rdp.clip_max_x, (uint32_t)rdp.clip_max_y);
         if (!rdp.scissor_set)
         {
            g_gdp.flags |= UPDATE_SCISSOR;
            set_scissor = true;
         }
      }
   }

   update_scissor(set_scissor);
}

static void draw_tri_depth(VERTEX **vtx)
{
   float X0 = vtx[0]->sx / rdp.scale_x;
   float Y0 = vtx[0]->sy / rdp.scale_y;
   float X1 = vtx[1]->sx / rdp.scale_x;
   float Y1 = vtx[1]->sy / rdp.scale_y;
   float X2 = vtx[2]->sx / rdp.scale_x;
   float Y2 = vtx[2]->sy / rdp.scale_y;
   float diffy_02 = Y0 - Y2;
   float diffy_12 = Y1 - Y2;
   float diffx_02 = X0 - X2;
   float diffx_12 = X1 - X2;
   float denom = (diffx_02 * diffy_12 - diffx_12 * diffy_02);

   if(denom * denom > 0.0)
   {
      float diffz_02 = vtx[0]->sz - vtx[2]->sz;
      float diffz_12 = vtx[1]->sz - vtx[2]->sz;
      float fdzdx = (diffz_02 * diffy_12 - diffz_12 * diffy_02) / denom;

      if ((rdp.rm & ZMODE_DECAL) == ZMODE_DECAL)
      {
         /* Calculate deltaZ per polygon for Decal z-mode */
         float fdzdy = (float)((diffz_02*diffx_12 - diffz_12*diffx_02) / denom);
         float fdz   = (float)(fabs(fdzdx) + fabs(fdzdy));
         deltaZ      = MAX(8, (int)fdz);
      }
      dzdx = glide64_fixed16(fdzdx);
   }
}

static int cull_tri(VERTEX **v) // type changed to VERTEX** [Dave2001]
{
   int i, draw, iarea;
   unsigned int mode;
   float x1, y1, x2, y2, area;

   if (v[0]->scr_off & v[1]->scr_off & v[2]->scr_off)
      return true;

   // Triangle can't be culled, if it need clipping
   draw = false;

   for (i=0; i<3; i++)
   {
      if (!v[i]->screen_translated)
      {
         v[i]->sx = gSP.viewport.vtrans[0] + v[i]->x_w * gSP.viewport.vscale[0] + rdp.offset_x;
         v[i]->sy = gSP.viewport.vtrans[1] + v[i]->y_w * gSP.viewport.vscale[1] + rdp.offset_y;
         v[i]->sz = gSP.viewport.vtrans[2] + v[i]->z_w * gSP.viewport.vscale[2];
         v[i]->screen_translated = 1;
      }
      if (v[i]->w < 0.01f) //need clip_z. can't be culled now
         draw = 1;
   }

   rdp.u_cull_mode = (rdp.flags & G_CULL_BOTH);
   if (draw || rdp.u_cull_mode == 0 || rdp.u_cull_mode == G_CULL_BOTH) //no culling set
   {
      rdp.u_cull_mode >>= CULLSHIFT;
      return false;
   }

   x1 = v[0]->sx - v[1]->sx;
   y1 = v[0]->sy - v[1]->sy;
   x2 = v[2]->sx - v[1]->sx;
   y2 = v[2]->sy - v[1]->sy;
   area = y1 * x2 - x1 * y2;
   iarea = *(int*)&area;

   mode = (rdp.u_cull_mode << 19UL);
   rdp.u_cull_mode >>= CULLSHIFT;

   if ((iarea & 0x7FFFFFFF) == 0)
   {
      //LRDP (" zero area triangles\n");
      return true;
   }

   if ((rdp.flags & G_CULL_BOTH) && ((int)(iarea ^ mode)) >= 0)
   {
      //LRDP (" culled\n");
      return true;
   }

   return false;
}

static void draw_tri_uv_calculation(VERTEX *v)
{
   unsigned i;
   // Fix texture coordinates
   if (!v->uv_scaled)
   {
      v->ou        *= gSP.texture.scales;
      v->ov        *= gSP.texture.scalet;
      v->uv_scaled  = 1;

      if (!gDP.otherMode.texturePersp)
      {
         v->ou *= 0.5f;
         v->ov *= 0.5f;
      }
   }
   v->u[1] = v->u[0] = v->ou;
   v->v[1] = v->v[0] = v->ov;

   for (i = 0; i < 2; i++)
   {
      unsigned index = i+1;
      if (rdp.tex >= index && rdp.cur_cache[i])
         draw_tri_uv_calculation_update_shift((rdp.cur_tile + i) & 7, i, v);
   }

   v->uv_calculated = rdp.tex_ctr;
}

/* A triangle's vertices as they are on the screen, their depth @scaled to what
 * the depth buffer holds or not */
static void on_screen(grVertex *to, VERTEX **vtx, bool scaled)
{
   const bool prim_depth = gDP.otherMode.depthSource == G_ZS_PRIM;
   const float prim_z    = (float)(g_gdp.prim_color.z & 0x7fff);
   const int t0 = rdp.t0 << 1, t1 = rdp.t1 << 1;
   int i;

   for (i = 0; i < 3; i++, to++)
   {
      const VERTEX *v = vtx[i];
      to->x = v->sx;
      to->y = v->sy;
      to->z = scaled ? ScaleZ(prim_depth ? prim_z : v->sz) : prim_depth ? prim_z : v->sz;
      to->q = v->oow;
      to->b = v->b;
      to->g = v->g;
      to->r = v->r;
      to->a = v->a;
      to->coord[t0]     = v->u_w[0];
      to->coord[t0 + 1] = v->v_w[0];
      to->coord[t1]     = v->u_w[1];
      to->coord[t1 + 1] = v->v_w[1];
   }
}

/* x, y, z and w; the coordinates of both textures; the colour */
#define CUT_FLOATS 12

/* A triangle that reaches out of what the RSP lets through (rsp_clip.h) as the
 * polygon it makes of it, on the screen; its corners, 0 with nothing left */
static unsigned cut_triangle(grVertex *to, VERTEX **vtx)
{
   const bool prim_depth = gDP.otherMode.depthSource == G_ZS_PRIM;
   const float prim_z    = (float)(g_gdp.prim_color.z & 0x7fff);
   const int t0 = rdp.t0 << 1, t1 = rdp.t1 << 1;
   float v[3][CUT_FLOATS], corners[RSP_CLIP_CORNERS][CUT_FLOATS];
   const float *tri[3];
   unsigned i, n;

   for (i = 0; i < 3; i++)
   {
      const VERTEX *from = vtx[i];
      float *f = v[i];
      f[0] = from->x;
      f[1] = from->y;
      f[2] = from->z;
      f[3] = from->w;
      if (from->screen_translated & 2)
      {
         /* put on the screen by the game: where that is from */
         f[0] = (from->sx - rdp.offset_x - gSP.viewport.vtrans[0]) / gSP.viewport.vscale[0] * from->w;
         f[1] = (from->sy - rdp.offset_y - gSP.viewport.vtrans[1]) / gSP.viewport.vscale[1] * from->w;
      }
      f[4]  = from->u[0];
      f[5]  = from->v[0];
      f[6]  = from->u[1];
      f[7]  = from->v[1];
      f[8]  = from->r;
      f[9]  = from->g;
      f[10] = from->b;
      f[11] = from->a;
      tri[i] = f;
   }
   n = rsp_clip_triangle(tri, CUT_FLOATS, rdp.clip_ratio, rdp.no_near_clip, corners[0]);

   for (i = 0; i < n; i++, to++)
   {
      const float *f = corners[i];
      const float q  = 1.0f / MAX(f[3], 0.0001f);
      to->x = gSP.viewport.vtrans[0] + f[0] * q * gSP.viewport.vscale[0] + rdp.offset_x;
      to->y = gSP.viewport.vtrans[1] + f[1] * q * gSP.viewport.vscale[1] + rdp.offset_y;
      to->z = prim_depth ? prim_z : gSP.viewport.vtrans[2] + f[2] * q * gSP.viewport.vscale[2];
      to->q = q;
      to->coord[t0]     = f[4] * q;
      to->coord[t0 + 1] = f[5] * q;
      to->coord[t1]     = f[6] * q;
      to->coord[t1 + 1] = f[7] * q;
      to->r = (uint8_t)(f[8]  + 0.5f);
      to->g = (uint8_t)(f[9]  + 0.5f);
      to->b = (uint8_t)(f[10] + 0.5f);
      to->a = (uint8_t)(f[11] + 0.5f);
   }
   return n;
}

/* Does the RSP cut it, or keep its depth in the range? */
static bool is_cut(VERTEX **vtx)
{
   const int off    = vtx[0]->scr_off | vtx[1]->scr_off | vtx[2]->scr_off;
   const int placed = (vtx[0]->screen_translated | vtx[1]->screen_translated | vtx[2]->screen_translated) & 2;
   int i;

   /* (those the game has put on the screen itself are where it wants them) */
   if (placed)
      return (off & Z_CLIP_MAX) && !(vtx[0]->screen_translated & vtx[1]->screen_translated & vtx[2]->screen_translated & 2);

   for (i = 0; i < 3; i++)
   {
      const VERTEX *v = vtx[i];
      if (off)
      {
         float xyzw[4];
         xyzw[0] = v->x;
         xyzw[1] = v->y;
         xyzw[2] = v->z;
         xyzw[3] = v->w;
         if (rsp_clip_outside(xyzw, rdp.clip_ratio))
            return true;
      }
      /* (all on the screen: its depth is left) */
      else if (v->z > v->w || v->z < -v->w)
         return true;
   }
   return false;
}

static void draw_tri (VERTEX **vtx, uint16_t linew)
{
   VERTEX copies[3], *copy[3];
   grVertex corners[RSP_CLIP_CORNERS];
   unsigned n = 3;
   int i;

   for (i = 0; i < 3; i++)
   {
      VERTEX *v = (VERTEX*)vtx[i];

      if (v->uv_calculated != rdp.tex_ctr)
         draw_tri_uv_calculation(v);
   }

   /* another triangle may have these vertices too, smooth */
   if (!(gSP.geometryMode & G_SHADING_SMOOTH) &&
         (gSP.geometryMode & (G_SHADE | G_LIGHTING)) != G_LIGHTING)
   {
      for (i = 0; i < 3; i++)
      {
         copies[i] = *vtx[i];
         copy[i]   = &copies[i];
      }
      triangle_colors(copies, vtx);
      vtx = copy;
   }

   if (is_cut(vtx))
      n = cut_triangle(corners, vtx);
   else if (!linew && !DEPTH_TO_RDRAM())
   {
      /* straight into the batch */
      grVertex *to;
      if ((rdp.rm & 0xC10) == 0xC10)
         grDepthBiasLevel(-deltaZ);
      to = grBatchTriangles(1);
      if (to)
         on_screen(to, vtx, true);
      return;
   }
   else
      on_screen(corners, vtx, false);

   if (!linew)
      draw_fan(corners, n);
   else if (n >= 3)
      draw_line(corners, linew);
}

void cull_trianglefaces(VERTEX **v, unsigned iterations, bool do_update, bool do_cull, int32_t wd)
{
   uint32_t i;
   int32_t vcount = 0;

   if (FBImages_Colorless())
      return;
   if (do_update)
      update();

   for (i = 0; i < iterations; i++, vcount += 3)
   {
      if (do_cull)
         if (cull_tri(v + vcount))
            continue;

      deltaZ = dzdx = 0;
      if (wd == 0 && (fb_depth_render_enabled || (rdp.rm & ZMODE_DECAL) == ZMODE_DECAL))
         draw_tri_depth(v + vcount);
      draw_tri (v + vcount, wd);
   }
}
