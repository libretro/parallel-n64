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

#include <stdint.h>
#include <string.h>
#include <stddef.h>
#include "glide.h"
#include "glitchmain.h"
#include "glitch64_vk.h"
#include "../Glide64/rdp.h"

/* TODO: try glDrawElements */
/* TODO: investigate triangle degeneration to allow caching GL_TRIANGLE_STRIP */

/* triangles, batched while the state stays: a state change, a read of
 * the frame or a full buffer draws them (glitch64_flush) */
#define VERTEX_BUFFER_SIZE (3 * 4096)

static grVertex vbuf_data[VERTEX_BUFFER_SIZE];
static GLenum     vbuf_primitive = GL_TRIANGLES;
static unsigned   vbuf_length    = 0;
static bool       vbuf_enabled   = false;
static bool       vbuf_drawing   = false;

static void batch_reset(void)
{
   vbuf_length  = 0;
   vbuf_enabled = false;
   vbuf_drawing = false;
}

static void vbo_draw(void)
{
   if (!vbuf_length || vbuf_drawing)
      return;

   /* avoid infinite loop in sgl*BindBuffer */
   vbuf_drawing = true;

   glDrawArrays(vbuf_primitive, 0, vbuf_length);

   vbuf_length = 0;
   vbuf_drawing = false;
}

void glitch64_flush(void)
{
   GLITCH64_VK(vk_flush());
   vbo_draw();
}

static void vbo_enable(void)
{
   bool was_drawing = vbuf_drawing;

   if (vbuf_enabled)
      return;

   vbuf_drawing = true;

   glEnableVertexAttribArray(POSITION_ATTR);
   glEnableVertexAttribArray(COLOUR_ATTR);
   glEnableVertexAttribArray(TEXCOORD_0_ATTR);
   glEnableVertexAttribArray(TEXCOORD_1_ATTR);
   glVertexAttribPointer(POSITION_ATTR,   4, GL_FLOAT,         false,  sizeof(grVertex), &vbuf_data->x);
   glVertexAttribPointer(COLOUR_ATTR,     4, GL_UNSIGNED_BYTE, true,   sizeof(grVertex), &vbuf_data->b);
   glVertexAttribPointer(TEXCOORD_0_ATTR, 2, GL_FLOAT,         false, sizeof(grVertex), &vbuf_data->coord[2]);
   glVertexAttribPointer(TEXCOORD_1_ATTR, 2, GL_FLOAT,         false, sizeof(grVertex), &vbuf_data->coord[0]);

   vbuf_enabled = true;

   vbuf_drawing = was_drawing;
}

void vbo_disable(void)
{
   vbo_draw();
   vbuf_enabled = false;
}

/* What GL holds, so a call that changes nothing keeps the batch going.
 * Glitch64's own draws (the LFB and depth image writes) set GL behind
 * these and put it back as it was; a new context starts them over
 * (init_geometry). */
static int32_t cull_set = -1;
static GLenum depth_func_set = GL_LESS;
static int depth_mask_set = -1;
static int32_t depth_bias_set = -1;

void grCullMode( int32_t mode )
{
   GLITCH64_VK(vk_grCullMode(mode));
   if (mode == cull_set)
      return;
   cull_set = mode;
   glitch64_flush();
   switch(mode)
   {
      case GR_CULL_DISABLE:
         glDisable(GL_CULL_FACE);
         break;
      case GR_CULL_NEGATIVE:
         glCullFace(GL_FRONT);
         glEnable(GL_CULL_FACE);
         break;
      case GR_CULL_POSITIVE:
         glCullFace(GL_BACK);
         glEnable(GL_CULL_FACE);
         break;
   }
}

// Depth buffer

void grDepthBufferFunction(uint32_t func)
{
   GLITCH64_VK(vk_grDepthBufferFunction(func));
   if (func == depth_func_set)
      return;
   glitch64_flush();
   depth_func_set = func;
   glDepthFunc(func);
}

void grDepthBufferMode(int32_t mode)
{
   GLITCH64_VK(vk_grDepthBufferMode(mode));
   glitch64_flush();
   if (mode == GR_DEPTHBUFFER_DISABLE)
      glDisable(GL_DEPTH_TEST);
   else
      glEnable(GL_DEPTH_TEST);
}

void grDepthMask(bool mask)
{
   GLITCH64_VK(vk_grDepthMask(mask));
   if ((int)mask == depth_mask_set)
      return;
   glitch64_flush();
   depth_mask_set = mask;
   glDepthMask(mask);
}

extern float polygonOffsetFactor;
extern float polygonOffsetUnits;

void grDepthBiasLevel( int32_t level )
{
   GLITCH64_VK(vk_grDepthBiasLevel(level));
   if (level == depth_bias_set)
      return;
   depth_bias_set = level;
   glitch64_flush();
   if (level)
   {
      glPolygonOffset(polygonOffsetFactor, (float)level * settings.depth_bias * 0.01f);
      glEnable(GL_POLYGON_OFFSET_FILL);
   }
   else
   {
      glPolygonOffset(0,0);
      glDisable(GL_POLYGON_OFFSET_FILL);
   }
}

grVertex *grBatchTriangles(uint32_t tris)
{
   grVertex *room;

   GLITCH64_VK_RETURN(vk_grBatchTriangles(tris));
   if (need_to_compile)
   {
      glitch64_flush();
      compile_shader();
   }

   vbo_enable();
   if (tris > VERTEX_BUFFER_SIZE / 3)
      return NULL;
   if (vbuf_length + tris * 3 > VERTEX_BUFFER_SIZE)
      vbo_draw();
   vbuf_primitive = GL_TRIANGLES;
   room           = &vbuf_data[vbuf_length];
   vbuf_length   += tris * 3;
   return room;
}

/* @count vertices of @mode as triangles: a fan from its first vertex, a
 * strip with every other triangle turned back so all face as drawn. They are
 * @stride bytes apart, each a grVertex first. */
static void batch(uint32_t mode, uint32_t count, const char *vertices, size_t stride)
{
   const uint32_t tris = count < 3 ? 0 : (mode == GR_TRIANGLES ? count / 3 : count - 2);
   grVertex *to = grBatchTriangles(tris);
   uint32_t i;

   if (!to)
      return;
   for (i = 0; i < tris; i++, to += 3)
   {
      uint32_t a, b, c;
      if (mode == GR_TRIANGLES)
      {
         a = 3 * i; b = a + 1; c = a + 2;
      }
      else if (mode == GR_TRIANGLE_FAN)
      {
         a = 0; b = i + 1; c = i + 2;
      }
      else if (i & 1)
      {
         a = i + 1; b = i; c = i + 2;
      }
      else
      {
         a = i; b = i + 1; c = i + 2;
      }
      memcpy(&to[0], vertices + a * stride, sizeof(*to));
      memcpy(&to[1], vertices + b * stride, sizeof(*to));
      memcpy(&to[2], vertices + c * stride, sizeof(*to));
   }
}

void grDrawVertexArrayContiguous(uint32_t mode, uint32_t count, void *pointers)
{
   batch(mode, count, (const char*)pointers, sizeof(VERTEX));
}

void grDrawVertices(uint32_t mode, uint32_t count, const grVertex *vertices)
{
   batch(mode, count, (const char*)vertices, sizeof(*vertices));
}

void init_geometry()
{
   /* GL's own defaults */
   cull_set = -1;
   depth_func_set = GL_LESS;
   depth_mask_set = -1;
   depth_bias_set = -1;
   batch_reset();
}

void free_geometry()
{
   batch_reset();
}
