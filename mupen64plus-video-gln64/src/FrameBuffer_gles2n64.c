/* The images beside the picture (FrameBuffer.h). C89. */
#include <string.h>

#include "FrameBuffer.h"
#include "Common.h"
#include "gles2N64.h"
#include "gDP.h"
#include "gSP.h"
#include "gln64Scale.h"
#include "gln64Vk.h"
#include "N64.h"
#include "OpenGL.h"
#include "RSP.h"
#include "Textures.h"
#include "VI.h"
#include "../../Graphics/RDP/gDP_state.h"
#include "../../Graphics/RSP/gSP_state.h"

/* each image's texture, not one of the cache's */
static CachedTexture textures[RDP_IMAGES];

static unsigned image_pixels(float n, float scale)
{
   return (unsigned)gln64_pixels(n, scale);
}

static unsigned image_make(unsigned index, const rdp_image *image)
{
   CachedTexture *texture = &textures[index];

   memset(texture, 0, sizeof(*texture));
   texture->address            = image->start;
   texture->format             = G_IM_FMT_RGBA;
   texture->size               = image->size;
   texture->width              = texture->clampWidth  = image->width;
   texture->height             = texture->clampHeight = image->height;
   texture->realWidth          = image->w;
   texture->realHeight         = image->h;
   texture->clampS             = texture->clampT = 1;
   texture->frameBufferTexture = true;
   memset(texture->glParams, 0xff, sizeof(texture->glParams));
   GLN_ActiveTexture(GL_TEXTURE0);
   GLN_GenTextures(1, &texture->glName);
   if (!texture->glName)
      return 0;
   GLN_BindTexture(GL_TEXTURE_2D, texture->glName);
   TextureCache_SetParam(texture, TEX_PARAM_MIN, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
   GLN_TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, (GLsizei)image->w, (GLsizei)image->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
   gDP.changed |= CHANGED_TMEM;
   return texture->glName;
}

static void image_drop(unsigned index, rdp_image *image)
{
   unsigned t;

   for (t = 0; t < 2; t++)
      if (cache.current[t] == &textures[index])
         cache.current[t] = NULL;
   GLN_TargetDelete(image->target);
   GLN_DeleteTextures(1, &textures[index].glName);
}

static void changed(void)
{
   gDP.changed |= CHANGED_SCISSOR;
   gSP.changed |= CHANGED_VIEWPORT;
}

static void image_enter(rdp_image *image, bool clear)
{
   GLN_Target(image->texture, (GLsizei)image->w, (GLsizei)image->h, image->target);
   if (clear)
   {
      GLN_Disable(SCISSOR_TEST);
      GLN_DepthMask(GL_TRUE);
      GLN_ClearColor(0.0f, 0.0f, 0.0f, 0.0f);
      GLN_Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
      GLN_DepthMask(gDP.otherMode.depthUpdate ? GL_TRUE : GL_FALSE);
      GLN_Enable(SCISSOR_TEST);
   }
   changed();
}

static void image_leave(void)
{
   GLN_Target(0, 0, 0, NULL);
   changed();
}

static const rdp_images_ops image_ops = { image_pixels, image_make, image_drop, image_enter, image_leave };
static rdp_images images = { &image_ops };

const rdp_image *FrameBuffer_GetCurrent(void)
{
   return images.current;
}

bool FrameBuffer_Colorless(void)
{
   return images.colorless;
}

void FrameBuffer_SetColorImage(uint32_t format, uint32_t size, uint32_t width, uint32_t address)
{
   OGL_DrawTriangles();
   rdp_images_set(&images, format, size, width, address, gln64VI.width,
         *gfx_info.VI_ORIGIN_REG & (RDRAMSize - 1));
}

void FrameBuffer_Begin(void)
{
   rdp_images_begin(&images, gDP.scissor.lry, OGL.scaleX, OGL.scaleY, RDRAMSize);
}

void FrameBuffer_Load(uint32_t tmem, uint32_t words, uint32_t address, uint32_t pitch, uint32_t size)
{
   rdp_images_load(&images, tmem, words, address, pitch, size, gfx_info.RDRAM);
}

static float shifted(uint32_t shift)
{
   return shift > 10 ? (float)(1 << (16 - shift)) : 1.0f / (float)(1 << shift);
}

bool FrameBuffer_ActivateTexture(uint32_t t)
{
   const struct gDPTile *tile = gSP.textureTile[t];
   uint32_t left, top;
   const rdp_image *image = rdp_images_find(&images, tile->tmem, tile->line, tile->format, tile->size, &left, &top);
   CachedTexture *texture;

   if (!image)
      return false;
   texture = &textures[image - images.image];
   /* its first row is the texture's last */
   texture->scaleS      = 1.0f / (float)image->width;
   texture->scaleT      = -1.0f / (float)image->height;
   texture->shiftScaleS = shifted(tile->shifts);
   texture->shiftScaleT = shifted(tile->shiftt);
   /* (and the half texel every texture has) */
   texture->offsetS     = (float)left + 0.5f;
   texture->offsetT     = (float)top - (float)image->height + 0.5f;
   TextureCache_ActivateTexture(t, texture);
   return true;
}

void FrameBuffer_StartList(void)
{
   rdp_images_start_list(&images);
}

void FrameBuffer_EndList(void)
{
   OGL_DrawTriangles();
   rdp_images_end_list(&images, gfx_info.RDRAM);
}

void FrameBuffer_Destroy(void)
{
   rdp_images_destroy(&images);
}
