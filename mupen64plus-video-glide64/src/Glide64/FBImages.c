/* The images beside the picture (FBImages.h). C89. */
#include <string.h>

#include "Gfx_1.3.h"
#include "rdp.h"
#include "../Glitch64/glide.h"
#include "FBImages.h"

#include "../../../Graphics/GBI.h"
#include "../../../Graphics/RDP/gDP_state.h"
#include "../../../Graphics/RSP/gSP_state.h"

/* each unit's texture where it is an image: as one of the cache's entries */
static CACHE_LUT textures[2];

/* what is of the window, for the picture */
static struct
{
   uint32_t res_x, res_y, scr_res_x, scr_res_y;
   float offset_x, offset_y, vi_width, vi_height;
} window;

static unsigned image_pixels(float n, float scale)
{
   return (unsigned)(n * scale + 0.001f);
}

static unsigned image_make(unsigned index, const rdp_image *image)
{
   (void)index;
   return grImageNew(image->w, image->h);
}

/* what is drawn next has its combiner, textures, scissor and viewport set */
static void changed(void)
{
   g_gdp.flags |= UPDATE_COMBINE | UPDATE_TEXTURE | UPDATE_SCISSOR | UPDATE_VIEWPORT;
}

static void image_drop(unsigned index, rdp_image *image)
{
   unsigned i;

   (void)index;
   for (i = 0; i < 2; i++)
      if (rdp.cur_cache[i] == &textures[i])
         rdp.cur_cache[i] = NULL;
   grImageDelete(image->texture, image->target);
   changed();
}

static void image_enter(rdp_image *image, bool clear)
{
   window.res_x     = settings.res_x;
   window.res_y     = settings.res_y;
   window.scr_res_x = settings.scr_res_x;
   window.scr_res_y = settings.scr_res_y;
   window.offset_x  = rdp.offset_x;
   window.offset_y  = rdp.offset_y;
   window.vi_width  = rdp.vi_width;
   window.vi_height = rdp.vi_height;

   settings.res_x   = settings.scr_res_x = image->w;
   settings.res_y   = settings.scr_res_y = image->h;
   rdp.offset_x     = rdp.offset_y = 0.0f;
   rdp.vi_width     = (float)image->width;
   rdp.vi_height    = (float)image->height;

   grImageTarget(image->texture, image->w, image->h, image->target);
   if (clear)
   {
      grClipWindow(0, 0, image->w, image->h);
      grDepthMask(true);
      grColorMask(true, true);
      grBufferClear(0, 0, 0xFFFF);
      g_gdp.flags |= UPDATE_ZBUF_ENABLED;
   }
   changed();
}

static void image_leave(void)
{
   grImageTarget(0, 0, 0, NULL);
   settings.res_x     = window.res_x;
   settings.res_y     = window.res_y;
   settings.scr_res_x = window.scr_res_x;
   settings.scr_res_y = window.scr_res_y;
   rdp.offset_x       = window.offset_x;
   rdp.offset_y       = window.offset_y;
   rdp.vi_width       = window.vi_width;
   rdp.vi_height      = window.vi_height;
   changed();
}

static const rdp_images_ops image_ops = { image_pixels, image_make, image_drop, image_enter, image_leave };
static rdp_images images = { &image_ops };

const rdp_image *FBImages_Current(void)
{
   return images.current;
}

bool FBImages_Wanted(void)
{
   return images.wanted;
}

void FBImages_Set(uint32_t format, uint32_t size, uint32_t width, uint32_t address, bool known, bool beside)
{
   rdp_images_set(&images, format, size, width, address & BMASK, *gfx_info.VI_WIDTH_REG & 0xFFF,
         *gfx_info.VI_ORIGIN_REG & BMASK);
   if (known)
      images.wanted = beside;
}

bool FBImages_Colorless(void)
{
   return images.colorless;
}

void FBImages_Begin(void)
{
   rdp_images_begin(&images, (float)g_gdp.__clip.yl, rdp.scale_x, rdp.scale_y, BMASK + 1);
}

void FBImages_Leave(void)
{
   rdp_images_leave(&images);
}

void FBImages_Load(uint32_t tmem, uint32_t words, uint32_t address, uint32_t pitch, uint32_t size)
{
   rdp_images_load(&images, tmem, words, address & BMASK, pitch, size, gfx_info.RDRAM);
}

bool FBImages_Source(int tmu, int t)
{
   uint32_t left, top;
   const rdp_image *image = rdp.tlut_mode ? NULL : rdp_images_find(&images, g_gdp.tile[t].tmem, g_gdp.tile[t].line,
         g_gdp.tile[t].format, g_gdp.tile[t].size, &left, &top);
   CACHE_LUT *cache = &textures[tmu];

   if (!image)
      return false;
   cache->width   = image->width;
   cache->height  = image->height;
   cache->format  = g_gdp.tile[t].format;
   cache->size    = g_gdp.tile[t].size;
   cache->scale   = 1.0f;
   cache->scale_x = cache->scale_y = 1.0f;
   /* 256 across it and down it; its first row is the texture's last */
   cache->c_scl_x = 256.0f / (float)image->width;
   cache->c_scl_y = -256.0f / (float)image->height;
   cache->c_off   = cache->c_scl_x * 0.5f;
   cache->c_off_t = cache->c_scl_y * 0.5f;
   cache->start_s = (float)left;
   cache->start_t = (float)top - (float)image->height;
   rdp.cur_cache[tmu] = cache;
   grImageSource(tmu, image->texture, image->w, image->h);
   return true;
}

void FBImages_StartList(void)
{
   rdp_images_start_list(&images);
}

void FBImages_EndList(void)
{
   rdp_images_end_list(&images, gfx_info.RDRAM);
}

void FBImages_Destroy(void)
{
   rdp_images_destroy(&images);
}
