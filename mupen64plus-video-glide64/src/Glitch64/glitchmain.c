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
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include "glide.h"
#include "glitchmain.h"
#include "glitch64_vk.h"
#include "../Glide64/rdp.h"
#include "../../libretro/libretro_private.h"

#include <gfx/gl_capabilities.h>

#include "../../../Graphics/image_target.h"

extern uint32_t screen_width, screen_height;

int width, height;
/* what is drawn is drawn to an image, whose alpha is drawn with */
int glitch64_drawing_image;
int bgra8888_support;
static int npot_support;
// ZIGGY
static GLuint default_texture;
/* the N64 depth image, and the size it was made at */
static GLuint depth_image_texture;
static uint32_t depth_image_w, depth_image_h;
int glsl_support = 1;
//Gonetz

static uint8_t  *buf;

#ifndef HAVE_OPENGLES2
/* the window scaled down on the GPU before it is read back */
static GLuint lfb_fbo, lfb_rbo;
#endif
#define LFB_SCALED_MAX 1024

static int isExtensionSupported(const char *extension)
{
   const char *str = (const char*)glGetString(GL_EXTENSIONS);
   if (str && strstr(str, extension))
      return 1;
   return 0;
}

/* the window is open: grSstWinOpen closes it first */
static int win_open;

uint32_t grSstWinOpen(void)
{
   if (win_open)
      grSstWinClose();
   win_open = 1;

   /* (what the core announces: the option may be another by now) */
   width  = (int)screen_width;
   height = (int)screen_height;

   if (glitch64_vulkan)
      return vk_grSstWinOpen();

   // ZIGGY
   // allocate static texture names
   // the initial value should be big enough to support the maximal resolution
   glGenTextures(1, &default_texture);
   glGenTextures(1, &depth_image_texture);
   depth_image_w = depth_image_h = 0;
   buf = (uint8_t*)malloc(width * height * 4 * sizeof(uint8_t));
   glViewport(0, 0, width, height);

   packed_pixels_support = 0;
   npot_support          = 0;
   bgra8888_support      = 0;

   // we can assume that non-GLES has GL_EXT_packed_pixels
   // support -it's included since OpenGL 1.2
   if (isExtensionSupported("GL_EXT_packed_pixels") != 0)
      packed_pixels_support = 1;

   if (gl_check_capability(GL_CAPS_FULL_NPOT_SUPPORT))
   {
      printf("GL_ARB_texture_non_power_of_two supported.\n");
      npot_support = 1;
   }

   if (gl_check_capability(GL_CAPS_BGRA8888))
   {
      printf("GL_EXT_texture_format_BGRA8888 supported.\n");
      bgra8888_support = 1;
   }

   init_geometry();
   init_combiner();
   init_textures();

   return 1;
}

void grSstWinClose(void)
{
   if (!win_open)
      return;
   win_open = 0;
   if (glitch64_vulkan)
   {
      vk_grSstWinClose();
      return;
   }
   glitch64_flush();
   if (buf)
      free(buf);

   glDeleteTextures(1, &default_texture);
   glDeleteTextures(1, &depth_image_texture);
   depth_image_w = depth_image_h = 0;

   buf         = NULL;

#ifndef HAVE_OPENGLES2
   if (lfb_fbo)
      glDeleteFramebuffers(1, &lfb_fbo);
   if (lfb_rbo)
      glDeleteRenderbuffers(1, &lfb_rbo);
   lfb_fbo = lfb_rbo = 0;
#endif

   free_geometry();
   free_combiners();
   free_textures();
}

// frame buffer

int grLfbReadScaledInit(void)
{
   GLITCH64_VK_RETURN(vk_grLfbReadScaledInit());
#ifndef HAVE_OPENGLES2
   const char *version = (const char*)glGetString(GL_VERSION);
   int major = 0;
   if (lfb_fbo)
      return 1;
   if (!version)
      return 0;
   if (strstr(version, "OpenGL ES "))
      version += 10;
   major = atoi(version);
   /* blits came with GL 3.0, GLES 3.0 and ARB_framebuffer_object */
   if (major < 3 && !isExtensionSupported("GL_ARB_framebuffer_object"))
      return 0;
   glGenRenderbuffers(1, &lfb_rbo);
   glBindRenderbuffer(GL_RENDERBUFFER, lfb_rbo);
   glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, LFB_SCALED_MAX, LFB_SCALED_MAX);
   glGenFramebuffers(1, &lfb_fbo);
   glBindFramebuffer(GL_FRAMEBUFFER, lfb_fbo);
   glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, lfb_rbo);
   if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
   {
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      glDeleteFramebuffers(1, &lfb_fbo);
      glDeleteRenderbuffers(1, &lfb_rbo);
      lfb_fbo = lfb_rbo = 0;
      return 0;
   }
   glBindFramebuffer(GL_FRAMEBUFFER, 0);
   return 1;
#else
   return 0;
#endif
}

const uint8_t *grLfbReadScaled(int32_t x, int32_t y, int32_t w, int32_t h,
      uint32_t dw, uint32_t dh, uint32_t *stride)
{
   GLITCH64_VK_RETURN(vk_grLfbReadScaled(x, y, w, h, dw, dh, stride));
   glitch64_flush();
#ifndef HAVE_OPENGLES2
   GLboolean scissor;
   if (!lfb_fbo || !buf || w <= 0 || h <= 0 || dw == 0 || dh == 0
         || dw > LFB_SCALED_MAX || dh > LFB_SCALED_MAX
         || (size_t)dw * dh > (size_t)width * height)
      return NULL;
   /* the window's rect, rows bottom up, to dw x dh: each pixel the
    * window's at its centre */
   scissor = glIsEnabled(GL_SCISSOR_TEST);
   if (scissor)
      glDisable(GL_SCISSOR_TEST);
   glBindFramebuffer(GL_DRAW_FRAMEBUFFER, lfb_fbo);
   glBlitFramebuffer(x, height - (y + h), x + w, height - y,
         0, 0, (GLint)dw, (GLint)dh, GL_COLOR_BUFFER_BIT, GL_NEAREST);
   glBindFramebuffer(GL_READ_FRAMEBUFFER, lfb_fbo);
   glReadPixels(0, 0, (GLsizei)dw, (GLsizei)dh, GL_RGBA, GL_UNSIGNED_BYTE, buf);
   glBindFramebuffer(GL_FRAMEBUFFER, 0);
   if (scissor)
      glEnable(GL_SCISSOR_TEST);
   *stride = dw * 4;
   return buf;
#else
   return NULL;
#endif
}

const uint8_t *grLfbReadRect(int32_t *x, int32_t *y, int32_t *w, int32_t *h, uint32_t *stride)
{
   glitch64_flush();
   int32_t x0 = *x < 0 ? 0 : *x;
   int32_t y0 = *y < 0 ? 0 : *y;
   int32_t x1 = *x + *w > width  ? width  : *x + *w;
   int32_t y1 = *y + *h > height ? height : *y + *h;

   if (x1 <= x0 || y1 <= y0)
      return NULL;
   *x = x0;
   *y = y0;
   *w = x1 - x0;
   *h = y1 - y0;
   *stride = (uint32_t)*w * 4;
   GLITCH64_VK_RETURN(vk_grLfbReadRect(x0, y0, *w, *h));
   glReadPixels(x0, height - y1, *w, *h, GL_RGBA, GL_UNSIGNED_BYTE, buf);
   return buf;
}

void grLfbWriteRegion(uint32_t dst_x, uint32_t dst_y,
      uint32_t src_width, uint32_t src_height,
      int32_t src_stride, const void *src_data)
{
   unsigned int i,j;
   const uint16_t *frameBuffer = (const uint16_t*)src_data;

   /* (depth images go through grDepthImageWrite) */
   GLITCH64_VK(vk_grLfbWriteRegion(dst_x, dst_y, src_width, src_height, src_stride, src_data));
   {
      /* An LFB write bypasses the pixel pipeline: the frame's clip window,
       * cull mode, depth test and blending do not apply to it. */
      const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
      const GLboolean cull    = glIsEnabled(GL_CULL_FACE);
      const GLboolean depth   = glIsEnabled(GL_DEPTH_TEST);
      const GLboolean blend   = glIsEnabled(GL_BLEND);
      int location;
      float data[16];
      const unsigned int half_stride = src_stride / 2;
      const float x0 = (float)dst_x, x1 = (float)(dst_x + src_width);
      const float y0 = (float)dst_y, y1 = (float)(dst_y + src_height);
      const float u1 = (float)src_width, v1 = (float)src_height;

      /* the triangles' vertex arrays are pointed elsewhere below: draw
       * what they hold, and have the next triangles point them back */
      vbo_disable();
      glActiveTexture(GL_TEXTURE0);

      /* the image is RDRAM's 5551 */
      for (j=0; j<src_height; j++)
      {
         for (i=0; i<src_width; i++)
         {
            /* five bits to eight, the top bits repeated in the low ones:
             * shifted alone, white was 248 */
            const unsigned int col = frameBuffer[(j*half_stride+i)^1];
            const unsigned int r = (col>>11)&0x1F, g = (col>>6)&0x1F, b = (col>>1)&0x1F;
            buf[j*src_width*4+i*4+0]=(r<<3)|(r>>2);
            buf[j*src_width*4+i*4+1]=(g<<3)|(g>>2);
            buf[j*src_width*4+i*4+2]=(b<<3)|(b>>2);
            buf[j*src_width*4+i*4+3]=0xFF;
         }
      }

      /* default_texture is only a name until here: give it the image */
      glBindTexture(GL_TEXTURE_2D, default_texture);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, src_width, src_height, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

      set_copy_shader();
      /* the default program's other uniforms are never set: the shader
       * maps window pixels through vertexOffset, and texels through
       * textureSizes */
      location = glGetUniformLocation(program_object_default, "vertexOffset");
      glUniform3f(location, (float)width / 2.0f, (float)height / 2.0f, 1.0f);
      location = glGetUniformLocation(program_object_default, "textureSizes");
      glUniform4f(location, u1, v1, 1.0f, 1.0f);

      glDisable(GL_SCISSOR_TEST);
      glDisable(GL_CULL_FACE);
      glDisable(GL_DEPTH_TEST);
      glDisable(GL_BLEND);

      /* a strip: top left, bottom left, top right, bottom right */
      data[ 0] = x0; data[ 1] = y0; data[ 2] = 0.0f; data[ 3] = 0.0f;
      data[ 4] = x0; data[ 5] = y1; data[ 6] = 0.0f; data[ 7] = v1;
      data[ 8] = x1; data[ 9] = y0; data[10] = u1;   data[11] = 0.0f;
      data[12] = x1; data[13] = y1; data[14] = u1;   data[15] = v1;

      glDisableVertexAttribArray(COLOUR_ATTR);
      glDisableVertexAttribArray(TEXCOORD_1_ATTR);

      glVertexAttribPointer(POSITION_ATTR,2,GL_FLOAT,false,4 * sizeof(float), &data[0]); //Position
      glVertexAttribPointer(TEXCOORD_0_ATTR,2,GL_FLOAT,false,4 * sizeof(float), &data[2]); //Tex
      glEnableVertexAttribArray(POSITION_ATTR);
      glEnableVertexAttribArray(TEXCOORD_0_ATTR);

      glDrawArrays(GL_TRIANGLE_STRIP,0,4);

      glEnableVertexAttribArray(COLOUR_ATTR);
      glEnableVertexAttribArray(TEXCOORD_1_ATTR);

      compile_shader();

      if (scissor)
         glEnable(GL_SCISSOR_TEST);
      if (cull)
         glEnable(GL_CULL_FACE);
      if (depth)
         glEnable(GL_DEPTH_TEST);
      if (blend)
         glEnable(GL_BLEND);
   }
}

void grDepthImageWrite(const void *words, uint32_t w, uint32_t h,
      float x0, float y0, float x1, float y1)
{
   GLITCH64_VK(vk_grDepthImageWrite(words, w, h, x0, y0, x1, y1));
   const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
   const GLboolean cull    = glIsEnabled(GL_CULL_FACE);
   const GLboolean blend   = glIsEnabled(GL_BLEND);
   const GLboolean depth   = glIsEnabled(GL_DEPTH_TEST);
   GLint func = GL_LESS, mask = 1;
   float data[16];

   /* Glide64 sets the depth test again only when the game changes it: what
    * the triangles after this were drawn with is put back */
   glGetIntegerv(GL_DEPTH_FUNC, &func);
   glGetIntegerv(GL_DEPTH_WRITEMASK, &mask);
   glDepthMask(1);

   if (!program_object_depth)
   {
      /* no fragment depth: everything drawn over it is in front */
      glClear(GL_DEPTH_BUFFER_BIT);
      glDepthMask(mask != 0);
      return;
   }
   glEnable(GL_DEPTH_TEST);
   glDepthFunc(GL_ALWAYS);

   /* as for an LFB write: the vertex arrays are pointed elsewhere */
   vbo_disable();

   /* the words as they lie in RDRAM, two bytes a texel: no conversion */
   glActiveTexture(GL_TEXTURE0);
   glBindTexture(GL_TEXTURE_2D, depth_image_texture);
   glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
   if (w != depth_image_w || h != depth_image_h)
   {
      glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE_ALPHA, w, h, 0,
            GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, words);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      depth_image_w = w;
      depth_image_h = h;
   }
   else
      glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h,
            GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, words);
   glPixelStorei(GL_UNPACK_ALIGNMENT, 4);

   set_depth_shader();
   glUniform3f(depth_vertexOffset_location, (float)width / 2.0f, (float)height / 2.0f, 1.0f);
#ifdef MSB_FIRST
   /* halfwords in order, the high byte first */
   glUniform4f(depth_exactSizes_location, (float)w, (float)h, 0.0f, 1.0f);
#else
   glUniform4f(depth_exactSizes_location, (float)w, (float)h, 1.0f, 0.0f);
#endif

   glDisable(GL_SCISSOR_TEST);
   glDisable(GL_CULL_FACE);
   glDisable(GL_BLEND);
   glColorMask(0, 0, 0, 0);

   /* a strip: top left, bottom left, top right, bottom right; texture
    * coordinates in texels of the image */
   data[ 0] = x0; data[ 1] = y0; data[ 2] = 0.0f;     data[ 3] = 0.0f;
   data[ 4] = x0; data[ 5] = y1; data[ 6] = 0.0f;     data[ 7] = (float)h;
   data[ 8] = x1; data[ 9] = y0; data[10] = (float)w; data[11] = 0.0f;
   data[12] = x1; data[13] = y1; data[14] = (float)w; data[15] = (float)h;

   glDisableVertexAttribArray(COLOUR_ATTR);
   glDisableVertexAttribArray(TEXCOORD_1_ATTR);
   glVertexAttribPointer(POSITION_ATTR, 2, GL_FLOAT, false, 4 * sizeof(float), &data[0]);
   glVertexAttribPointer(TEXCOORD_0_ATTR, 2, GL_FLOAT, false, 4 * sizeof(float), &data[2]);
   glEnableVertexAttribArray(POSITION_ATTR);
   glEnableVertexAttribArray(TEXCOORD_0_ATTR);

   glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

   glEnableVertexAttribArray(COLOUR_ATTR);
   glEnableVertexAttribArray(TEXCOORD_1_ATTR);

   /* Glide64 only ever masks colour around a fill: it is on here */
   glColorMask(1, 1, 1, 1);
   compile_shader();
   if (scissor)
      glEnable(GL_SCISSOR_TEST);
   if (cull)
      glEnable(GL_CULL_FACE);
   if (blend)
      glEnable(GL_BLEND);
   if (!depth)
      glDisable(GL_DEPTH_TEST);
   glDepthFunc((GLenum)func);
   glDepthMask(mask != 0);
}

void grBufferSwap(void)
{
   if (glitch64_vulkan)
   {
      vk_grBufferSwap();
      retro_return(true);
      return;
   }
   glitch64_flush();
   retro_return(true);
}

static uint32_t clip_last[4] = { ~0u, ~0u, ~0u, ~0u };

void grClipWindow(uint32_t minx, uint32_t miny, uint32_t maxx, uint32_t maxy)
{
   GLITCH64_VK(vk_grClipWindow(minx, miny, maxx, maxy));
   if (minx == clip_last[0] && miny == clip_last[1] && maxx == clip_last[2] && maxy == clip_last[3]
         && glIsEnabled(GL_SCISSOR_TEST))
      return;
   clip_last[0] = minx; clip_last[1] = miny; clip_last[2] = maxx; clip_last[3] = maxy;
   glitch64_flush();
   glScissor(minx, height - maxy, maxx - minx, maxy - miny);
   glEnable(GL_SCISSOR_TEST);
}

void grBufferClear(uint32_t color, uint32_t alpha, uint32_t depth)
{
   GLITCH64_VK(vk_grBufferClear(color, alpha, depth));
   glitch64_flush();
   glClearColor(((color >> 24) & 0xFF) / 255.0f,
         ((color >> 16) & 0xFF) / 255.0f,
         (color         & 0xFF) / 255.0f,
         alpha / 255.0f);
   glClearDepth(depth / 65535.0f);
   glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
}

void grColorMask(bool rgb, bool a)
{
   GLITCH64_VK(vk_grColorMask(rgb, a));
   glitch64_flush();
   glColorMask(rgb, rgb, rgb, a);
}

unsigned grImageNew(uint32_t w, uint32_t h)
{
   GLuint image = 0;

   GLITCH64_VK_RETURN(vk_grImageNew(w, h));
   glitch64_flush();
   glGenTextures(1, &image);
   glActiveTexture(GL_TEXTURE0);
   glBindTexture(GL_TEXTURE_2D, image);
   glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)w, (GLsizei)h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
   glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   glBindTexture(GL_TEXTURE_2D, 0);
   return image;
}

void grImageDelete(unsigned image, unsigned made[2])
{
   GLuint name = image;

   GLITCH64_VK(vk_grImageDelete(image, made));
   glitch64_flush();
   image_target_gl_delete(made);
   glDeleteTextures(1, &name);
}

void glitch64_draws_to(unsigned image, uint32_t w, uint32_t h)
{
   /* (drawn while the window is still as it was for it) */
   glitch64_flush();
   width  = (int)(image ? w : screen_width);
   height = (int)(image ? h : screen_height);
   glitch64_drawing_image = image != 0;
}

void grImageTarget(unsigned image, uint32_t w, uint32_t h, unsigned made[2])
{
   GLITCH64_VK(vk_grImageTarget(image, w, h, made));
   glitch64_draws_to(image, w, h);
   if (image)
   {
      /* what is drawn to is not drawn with */
      glActiveTexture(GL_TEXTURE1);
      glBindTexture(GL_TEXTURE_2D, 0);
      glActiveTexture(GL_TEXTURE0);
      glBindTexture(GL_TEXTURE_2D, 0);
   }
   image_target_gl(image, (GLsizei)w, (GLsizei)h, made);
   glViewport(0, 0, width, height);
   clip_last[0] = ~0u;
   grAlphaBlendAgain();
   /* the window's size is a uniform */
   need_to_compile = 1;
}
