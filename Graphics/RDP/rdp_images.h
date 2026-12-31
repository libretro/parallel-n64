#ifndef RDP_IMAGES_H
#define RDP_IMAGES_H

/* The images a list draws to beside the picture (a color image narrower than
 * it), for the renderers that draw on the GPU: each a texture there, at the
 * picture's scale, that a tile loaded from it is drawn with. Which they are,
 * what of them is in TMEM and how long they are good is kept here; the
 * textures are the renderer's. Nothing of them comes back to RDRAM. C89. */

#include <stdint.h>
#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

#define RDP_IMAGES      16
#define RDP_IMAGE_LOADS 8

typedef struct rdp_image
{
   unsigned texture;                /* the renderer's name for it, 0: none */
   unsigned target[2];              /* what it is drawn to by, the renderer's */
   uint32_t start, end;             /* its place in RDRAM */
   uint32_t size, width, height;    /* of a texel (G_IM_SIZ_), and in them */
   unsigned w, h;                   /* the texture's */
   float scale_x, scale_y;
   bool valid;                      /* it has what a list drew */
   uint32_t list, checked;          /* drawn by, and RDRAM found as it was then in */
   uint32_t drawn;                  /* how late, of all of them */
   uint32_t hash;                   /* of its place in RDRAM */
} rdp_image;

typedef struct rdp_images_ops
{
   /* @n of the N64's pixels in the window's */
   unsigned (*pixels)(float n, float scale);
   /* @image's texture, of its w by h: its name, 0 where there is none */
   unsigned (*make)(unsigned index, const rdp_image *image);
   /* the texture and what it was drawn to by, gone */
   void (*drop)(unsigned index, rdp_image *image);
   /* what is drawn from here on is drawn to @image, first cleared to 0 with
    * its depth where @clear; or to the picture again */
   void (*enter)(rdp_image *image, bool clear);
   void (*leave)(void);
} rdp_images_ops;

typedef struct rdp_images
{
   const rdp_images_ops *ops;
   rdp_image image[RDP_IMAGES];
   rdp_image *current;              /* drawn to, NULL: the picture */
   /* the color image set, and if it is one beside the picture */
   bool wanted;
   /* or if it has no colors, of 8 bits or less, and is not where a picture
    * is: what is drawn to it is not drawn */
   bool colorless;
   uint32_t address, width, size;
   uint32_t rows;                   /* of the picture, drawn over since */
   /* what of TMEM is from one of them: from this place on, its first texel */
   struct { rdp_image *image; uint32_t tmem, left, top; bool block; } load[RDP_IMAGE_LOADS];
   unsigned loads;
   uint32_t lists, draws;
   uint32_t widths[4];              /* the widest color image of this list and those before */
   uint32_t shown[8];               /* where the VI had pictures last */
} rdp_images;

/* The color image of the commands that follow (@picture and @origin: the VI's
 * width and its origin in RDRAM). If it is one beside the picture, it is made
 * where something is drawn to it. */
bool rdp_images_set(rdp_images *s, uint32_t format, uint32_t size, uint32_t width, uint32_t address, uint32_t picture,
      uint32_t origin);
/* the picture drawn to again, until rdp_images_begin */
void rdp_images_leave(rdp_images *s);
/* before anything is drawn: the one drawn to, NULL for the picture. @bottom:
 * the scissor's, @scale_x and @scale_y the picture's. */
rdp_image *rdp_images_begin(rdp_images *s, float bottom, float scale_x, float scale_y, uint32_t rdram_size);
/* TMEM's @words from @tmem on are loaded over, from @address: lines of @pitch
 * bytes, texels of @size. @pitch 0 where it is no texture's, RDP_IMAGE_BLOCK
 * where it is one block: its lines are the tile's it is drawn with. */
#define RDP_IMAGE_BLOCK 0xFFFFFFFFu
void rdp_images_load(rdp_images *s, uint32_t tmem, uint32_t words, uint32_t address, uint32_t pitch, uint32_t size,
      const uint8_t *rdram);
/* the image a tile of @format and @size at @tmem, its lines of @line words, is
 * of, NULL if of none, and its texel that is the load's first */
rdp_image *rdp_images_find(const rdp_images *s, uint32_t tmem, uint32_t line, uint32_t format, uint32_t size,
      uint32_t *left, uint32_t *top);
/* a list's start and its end */
void rdp_images_start_list(rdp_images *s);
void rdp_images_end_list(rdp_images *s, const uint8_t *rdram);
/* all of them gone */
void rdp_images_destroy(rdp_images *s);

#ifdef __cplusplus
}
#endif

#endif
