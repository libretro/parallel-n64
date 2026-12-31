/* The images beside the picture (rdp_images.h). C89. */
#include <string.h>

#include <retro_miscellaneous.h>

#include "../GBI.h"
#include "rdp_images.h"

void rdp_images_leave(rdp_images *s)
{
   if (!s->current)
      return;
   s->current = NULL;
   s->ops->leave();
}

static void loads_drop(rdp_images *s, const rdp_image *image)
{
   unsigned i = 0;

   while (i < s->loads)
   {
      if (s->load[i].image == image)
         s->load[i] = s->load[--s->loads];
      else
         i++;
   }
}

/* those with something in @start to @end are no more, but for @but */
static void drop_over(rdp_images *s, uint32_t start, uint32_t end, const rdp_image *but)
{
   unsigned i;

   for (i = 0; i < RDP_IMAGES; i++)
   {
      rdp_image *image = &s->image[i];
      if (!image->valid || image == but || image->start >= end || image->end <= start)
         continue;
      image->valid = false;
      image->drawn = 0;
      loads_drop(s, image);
   }
}

static void drop(rdp_images *s, rdp_image *image)
{
   loads_drop(s, image);
   if (image->texture)
      s->ops->drop((unsigned)(image - s->image), image);
   memset(image, 0, sizeof(*image));
}

void rdp_images_destroy(rdp_images *s)
{
   const rdp_images_ops *ops = s->ops;
   unsigned i;

   rdp_images_leave(s);
   for (i = 0; i < RDP_IMAGES; i++)
      drop(s, &s->image[i]);
   memset(s, 0, sizeof(*s));
   s->ops = ops;
}

/* A picture is at @address, or a few lines on, as an interlaced one's is */
static bool is_shown(const rdp_images *s, uint32_t address, uint32_t width)
{
   unsigned i;

   for (i = 0; i < sizeof(s->shown) / sizeof(s->shown[0]); i++)
      if (s->shown[i] && s->shown[i] - address <= 4 * width)
         return true;
   return false;
}

bool rdp_images_set(rdp_images *s, uint32_t format, uint32_t size, uint32_t width, uint32_t address, uint32_t picture,
      uint32_t origin)
{
   uint32_t widest = 0;
   unsigned i;

   /* the last one shown to the front */
   if (s->shown[0] != origin)
   {
      for (i = 1; i < sizeof(s->shown) / sizeof(s->shown[0]) - 1 && s->shown[i] != origin; i++)
         ;
      memmove(s->shown + 1, s->shown, i * sizeof(s->shown[0]));
      s->shown[0] = origin;
   }

   rdp_images_leave(s);
   s->widths[0] = MAX(s->widths[0], width);
   for (i = 0; i < 4; i++)
      widest = MAX(widest, s->widths[i]);
   /* The picture is as wide as the VI has it, or, where the game has yet to
    * set that, as the widest there is. What is not RGBA is no texture on the
    * GPU: it is drawn as it was, where it can be. */
   s->wanted  = width != picture && width < widest && format == G_IM_FMT_RGBA && size >= G_IM_SIZ_16b;
   s->colorless = size < G_IM_SIZ_16b && !is_shown(s, address, width);
   s->address = address;
   s->width   = width;
   s->size    = size;
   s->rows    = 0;
   return s->wanted;
}

static rdp_image *image_for(rdp_images *s, uint32_t height, float scale_x, float scale_y)
{
   rdp_image *image = NULL;
   unsigned i;

   for (i = 0; i < RDP_IMAGES; i++)
   {
      rdp_image *it = &s->image[i];
      if (it->texture && it->start == s->address && it->width == s->width && it->size == s->size
            && it->height == height && it->scale_x == scale_x && it->scale_y == scale_y)
         return it;
      /* else one that is none yet, or the one longest not drawn to */
      if (!image || (image->texture && (!it->texture || it->drawn < image->drawn)))
         image = it;
   }

   drop(s, image);
   image->start   = s->address;
   image->end     = s->address + (s->width * height << s->size >> 1);
   image->width   = s->width;
   image->height  = height;
   image->size    = s->size;
   image->scale_x = scale_x;
   image->scale_y = scale_y;
   image->w       = MAX(s->ops->pixels((float)s->width, scale_x), 1);
   image->h       = MAX(s->ops->pixels((float)height, scale_y), 1);
   image->texture = s->ops->make((unsigned)(image - s->image), image);
   return image->texture ? image : NULL;
}

rdp_image *rdp_images_begin(rdp_images *s, float bottom, float scale_x, float scale_y, uint32_t rdram_size)
{
   uint32_t height = bottom > 1.0f ? (uint32_t)bottom : 1, end;
   rdp_image *image;

   if ((float)height < bottom)
      height++;
   if (s->current ? height <= s->current->height : !s->wanted && height <= s->rows)
      return s->current;

   end = s->address + (s->width * height << s->size >> 1);
   if (!s->wanted)
   {
      drop_over(s, s->address, end, NULL);
      s->rows = height;
      return NULL;
   }
   if (end > rdram_size)
      return s->current;
   rdp_images_leave(s);
   image = image_for(s, height, scale_x, scale_y);
   if (!image)
      return NULL;
   drop_over(s, image->start, image->end, image);
   loads_drop(s, image);
   s->current   = image;
   s->ops->enter(image, !image->valid);
   image->valid = true;
   image->list  = image->checked = s->lists;
   image->drawn = ++s->draws;
   return image;
}

static uint32_t hash_of(const rdp_image *image, const uint8_t *rdram)
{
   const uint8_t *p   = rdram + (image->start & ~(uint32_t)3);
   const uint8_t *end = rdram + image->end;
   uint32_t hash      = 2166136261u;

   for (; p + 4 <= end; p += 4)
   {
      hash = (hash ^ *(const uint32_t*)p) * 16777619u;
      hash = hash << 13 | hash >> 19;
   }
   return hash;
}

void rdp_images_load(rdp_images *s, uint32_t tmem, uint32_t words, uint32_t address, uint32_t pitch, uint32_t size,
      const uint8_t *rdram)
{
   unsigned i = 0;

   while (i < s->loads)
   {
      if (s->load[i].tmem >= tmem && s->load[i].tmem < tmem + words)
         s->load[i] = s->load[--s->loads];
      else
         i++;
   }
   if (!pitch || size < G_IM_SIZ_16b)
      return;

   for (i = 0; i < RDP_IMAGES; i++)
   {
      rdp_image *image     = &s->image[i];
      const uint32_t bytes = image->width << image->size >> 1;
      if (!image->valid || image == s->current || address < image->start || address >= image->end
            || size != image->size || (pitch != bytes && pitch != RDP_IMAGE_BLOCK))
         continue;
      /* a list before drew it: the CPU can have written there since */
      if (image->checked != s->lists)
      {
         if (hash_of(image, rdram) != image->hash)
         {
            image->valid = false;
            continue;
         }
         image->checked = s->lists;
      }
      if (s->loads == RDP_IMAGE_LOADS)
         s->load[0] = s->load[--s->loads];
      s->load[s->loads].image = image;
      s->load[s->loads].tmem  = tmem;
      s->load[s->loads].left  = (address - image->start) % bytes >> (size - 1);
      s->load[s->loads].top   = (address - image->start) / bytes;
      s->load[s->loads].block = pitch == RDP_IMAGE_BLOCK;
      s->loads++;
      return;
   }
}

rdp_image *rdp_images_find(const rdp_images *s, uint32_t tmem, uint32_t line, uint32_t format, uint32_t size,
      uint32_t *left, uint32_t *top)
{
   unsigned i;

   for (i = 0; i < s->loads; i++)
   {
      if (s->load[i].tmem != tmem || format != G_IM_FMT_RGBA || size != s->load[i].image->size)
         continue;
      /* (32 bits a texel: half of a line in each half of TMEM) */
      if (s->load[i].block && line != (2 * s->load[i].image->width + 7) >> 3)
         continue;
      *left = s->load[i].left;
      *top  = s->load[i].top;
      return s->load[i].image;
   }
   return NULL;
}

void rdp_images_start_list(rdp_images *s)
{
   s->lists++;
   memmove(&s->widths[1], &s->widths[0], 3 * sizeof(s->widths[0]));
   s->widths[0] = 0;
}

void rdp_images_end_list(rdp_images *s, const uint8_t *rdram)
{
   unsigned i;

   /* (what is still set is drawn to again where the next list draws) */
   rdp_images_leave(s);
   for (i = 0; i < RDP_IMAGES; i++)
      if (s->image[i].valid && s->image[i].list == s->lists)
         s->image[i].hash = hash_of(&s->image[i], rdram);
}
