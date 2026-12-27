#ifndef RSP_S2DEX_H
#define RSP_S2DEX_H

#include <stdint.h>
#include <string.h>
#include <retro_inline.h>

#include "../RDP/rdp_texrect.h"

/* What S2DEX does, for the plugins that draw its lists. C89.
 *
 * It keeps four words by which it knows what is done already.
 * An object's texture (uObjTxtr) and G_SELECT_DL each name one of the words,
 * as its place in bytes (0, 4, 8 or 12), a flag and a mask. Where the word's
 * bits under the mask are the flag, the texture is in TMEM and not loaded,
 * and the list is not run. Else they become the flag. They are 0 as a task
 * starts and as the microcode is loaded, and gSPSetStatus sets one whole. */

/* G_MOVEWORD's index of them (G_MW_GENSTAT), with the place as its offset */
#define RSP_S2DEX_GENSTAT 0x08

/* Is it done? If not, it is taken to be from now on. @place comes from the
 * list: it stays within @status's four. */
static INLINE int rsp_s2dex_done(uint32_t *status, uint32_t place, uint32_t flag, uint32_t mask)
{
   uint32_t *word = &status[(place >> 2) & 3];

   if ((*word & mask) == flag)
      return 1;
   *word = (*word & ~mask) | (flag & mask);
   return 0;
}

static INLINE void rsp_s2dex_set_status(uint32_t *status, uint32_t place, uint32_t value)
{
   status[(place >> 2) & 3] = value;
}

static INLINE void rsp_s2dex_reset_status(uint32_t *status)
{
   memset(status, 0, 4 * sizeof(*status));
}

/* A list run where it is not done takes two commands: G_RDPHALF_0, of a
 * texture rectangle's number, then G_SELECT_DL. @next is the word after the
 * first: a texture rectangle's own is a G_RDPHALF. */
static INLINE int rsp_s2dex_selects(uint32_t next, int gbi2)
{
   return (next >> 24) == (gbi2 ? 0x04u : 0xb0u);
}

/* The first command's words (@w0, @w1) and the second's (@next0, @next1): the
 * list's address to run, or 0 for none. How it is run, G_DL_PUSH or not, is
 * in @next0 where G_DL has it. */
static INLINE uint32_t rsp_s2dex_select(uint32_t *status, uint32_t w0, uint32_t w1, uint32_t next0, uint32_t next1)
{
   if (rsp_s2dex_done(status, (w0 >> 16) & 0xff, w1, next1))
      return 0;
   return next0 << 16 | (w0 & 0xffff);
}

/* G_OBJ_RENDERMODE's bits that the microcode goes by (gSPObjRenderMode) */
#define RSP_S2DEX_BILERP      0x08
#define RSP_S2DEX_SHRINK_1    0x10
#define RSP_S2DEX_SHRINK_2    0x20
#define RSP_S2DEX_WIDEN       0x40

enum rsp_s2dex_object
{
   RSP_S2DEX_RECTANGLE,    /* gSPObjRectangle */
   RSP_S2DEX_RECTANGLE_R,  /* gSPObjRectangleR: by the matrix's place and base scale */
   RSP_S2DEX_SPRITE        /* gSPObjSprite: before its matrix */
};

/* An object along one of its axes. The RDP's texel at the pixel @from is
 * @first, as a texture rectangle's S or T, and a pixel on it is @step more:
 * what of the GPU's to read there is rdp_texrect_start's to say. */
struct rsp_s2dex_axis
{
   float from, to;   /* pixels of the N64's */
   float first, step;
};

/* A place that is not filtered goes to the nearest pixel, half of one down */
static INLINE float rsp_s2dex_place(uint32_t mode, float place)
{
   float whole;

   if (mode & RSP_S2DEX_BILERP)
      return place;
   place += 0.25f;
   whole  = (float)(int)place;
   return whole > place ? whole - 1.0f : whole;
}

/* @place, @scale and @image: the object's own (objX, scaleW, imageW), @trans
 * and @base the matrix's (X, BaseScaleX), in pixels and texels.
 *
 * The modes leave out half a texel of every side of the image, or a whole one
 * (or both), and it is that much smaller, from the same place on; or it is
 * 3/8 of a texel larger. */
static INLINE void rsp_s2dex_axis(struct rsp_s2dex_axis *axis, enum rsp_s2dex_object kind, uint32_t mode,
      float place, float scale, float image, int flip, float trans, float base)
{
   const int bilerp  = (mode & RSP_S2DEX_BILERP) != 0;
   const float start = ((mode & RSP_S2DEX_SHRINK_1) ? 0.5f : 0.0f) + ((mode & RSP_S2DEX_SHRINK_2) ? 1.0f : 0.0f);
   float size        = image - 2.0f * start + ((mode & RSP_S2DEX_WIDEN) ? 0.375f : 0.0f);

   if (size < 0.0f)
      size = 0.0f;
   if (base <= 0.0f)
      base = 1.0f / 1024.0f;
   if (kind == RSP_S2DEX_RECTANGLE_R)
   {
      place  = place / base + rsp_s2dex_place(mode, trans);
      scale *= base;
   }
   else if (kind == RSP_S2DEX_RECTANGLE)
      place = rsp_s2dex_place(mode, place);
   if (scale < 1.0f / 1024.0f)
      scale = 1.0f / 1024.0f;

   axis->from  = place;
   axis->to    = place + size / scale;
   axis->step  = flip ? -scale : scale;
   /* the last one: short of the texel after it */
   axis->first = flip ? start + size - 1.0f / 32.0f : start;
   /* a filtered rectangle goes half a pixel and half a texel back, which is
    * the same texel at the same pixel; a sprite, or a rectangle without half
    * a texel, half a texel alone: such a rectangle has its half pixel left */
   if (!bilerp)
      return;
   axis->first -= 0.5f;
   if (kind == RSP_S2DEX_SPRITE)
      return;
   axis->first += 0.5f * axis->step;
   if (mode & RSP_S2DEX_SHRINK_1)
   {
      axis->from += 0.5f;
      axis->to   += 0.5f;
   }
}

/* The image's row, in 1/32, a background scaled by @scale starts with. The
 * microcode counts from @orig (imageYorig), of which it takes the whole row,
 * and in whole pixels: @y is of use as how many of them it is from there. */
static INLINE uint32_t rsp_s2dex_bg_row(uint32_t y, int32_t orig, uint32_t scale, uint32_t high)
{
   const uint32_t phase = y - (uint32_t)orig;
   int32_t row;

   if (phase >= 1u << 21) /* not from before it, nor from nowhere near */
      return (y & ~31u) % high;
   row = (orig & ~31) + (int32_t)((phase * 32 / scale * scale) >> 5);
   row %= (int32_t)high;
   return (uint32_t)row + (row < 0 ? high : 0);
}

/* A background, as the pieces of it that are each of one part of the image.
 *
 * The microcode reads an image on from row to row, and one drawn from its
 * middle goes on past its right edge with what is next: the start of the row
 * below, not of the same one. (Images that scroll are made for that.) Below
 * the last row is the first. In one cycle nothing is drawn beyond the image,
 * which one flipped has at its frame's right.
 *
 * It has a fraction of a texel to start from across, if scaled; a copy has
 * whole ones. Down: rsp_s2dex_bg_row.
 *
 * @bg and @piece are the words of a uObjBg, or of a uObjScaleBg if @scaled, as
 * they are in RDRAM: @piece is @bg but for its place, its size and where in
 * the image it starts. 0 once there is no @k-th. */
static INLINE int rsp_s2dex_bg_piece(uint32_t *piece, const uint32_t *bg, uint32_t k, int scaled)
{
   const uint32_t scale_w = scaled ? bg[7] >> 16 : 1024, scale_h = scaled ? bg[7] & 0xffff : 1024;
   const uint32_t wide    = (bg[0] & 0xffff) << 3, high = (bg[2] & 0xffff) << 3; /* 1/32 of a texel */
   uint32_t x             = bg[0] >> 16, y = bg[2] >> 16;
   uint32_t frame_x       = bg[1] >> 16, frame_w = bg[1] & 0xffff, frame_h = bg[3] & 0xffff;
   uint32_t past, from, to;

   memcpy(piece, bg, 10 * sizeof(*piece));
   if (!wide || !high || !scale_w || !scale_h)
      return k == 0;
   if (scaled)
   {
      const uint32_t all_w = wide * 128 / scale_w, all_h = high * 128 / scale_h;
      if (frame_w > all_w)
      {
         if (bg[6] & 1)
            frame_x += frame_w - all_w;
         frame_w = all_w;
      }
      if (frame_h > all_h)
         frame_h = all_h;
      y = rsp_s2dex_bg_row(y, (int32_t)bg[8], scale_h, high);
   }
   else
   {
      x &= ~31u;
      y &= ~31u;
   }
   for (; x >= wide; x -= wide)
      y += 32;
   y = (y + 32 * k) % high;

   /* from @past into the frame's texels on: its first pixel of them */
   past = k ? k * wide - x : 0;
   from = (past * 32 + scale_w - 1) / scale_w * 4;
   to   = (((k + 1) * wide - x) * 32 + scale_w - 1) / scale_w * 4;
   if (k && from >= frame_w)
      return 0;
   if (to > frame_w)
      to = frame_w;
   if (k)
      x = from * scale_w / 128 - past;
   frame_x += (bg[6] & 1) ? frame_w - to : from;

   piece[0] = x << 16 | (bg[0] & 0xffff);
   piece[1] = (frame_x & 0xffff) << 16 | (to - from);
   piece[2] = y << 16 | (bg[2] & 0xffff);
   piece[3] = (bg[3] & 0xffff0000u) | frame_h;
   return 1;
}

/* What of the image a GPU of @scale pixels to the RDP's reads from where a
 * piece of @size pixels starts to where it ends: @first on, by @step a pixel,
 * or, @flip, back from the end of that. (In the mirror the RDP takes the texel
 * a coordinate is short of.) */
static INLINE void rsp_s2dex_bg_axis(float first, float size, float step, int flip, int point, float scale,
      float *from, float *to)
{
   if (flip)
   {
      first += size * step - (point ? 1.0f / 32.0f : 1.0f);
      step   = -step;
   }
   *from = point ? rdp_texrect_start(first, step, scale) : rdp_texrect_start_filtered(first, step, scale);
   *to   = *from + size * step;
}

/* Is the microcode one of S2DEX's, by the name in its data at @data of the
 * @size bytes of @rdram? S2DEX2's lists look like F3DEX2's but for that. */
static INLINE int rsp_s2dex_named(const void *rdram, uint32_t size, uint32_t data)
{
   static const char before[] = "RSP Gfx ucode ", name[] = "S2DEX";
   const uint8_t *bytes = (const uint8_t*)rdram;
   uint32_t at, k;

   data &= 0x1fffffff;
   if (size < 0x800 || data > size - 0x800)
      return 0;
   for (at = data; at < data + 0x800 - sizeof(before) - sizeof(name); at++)
   {
      for (k = 0; k < sizeof(before) - 1 && bytes[(at + k) ^ 3] == (uint8_t)before[k]; k++) ;
      if (k < sizeof(before) - 1)
         continue;
      at += k;
      for (k = 0; k < sizeof(name) - 1 && bytes[(at + k) ^ 3] == (uint8_t)name[k]; k++) ;
      return k == sizeof(name) - 1;
   }
   return 0;
}

#endif
