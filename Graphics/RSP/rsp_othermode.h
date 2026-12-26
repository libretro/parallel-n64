#ifndef RSP_OTHERMODE_H
#define RSP_OTHERMODE_H

#include <stdint.h>
#include <retro_inline.h>

/* The bits of the RDP's other modes that a display list's G_SETOTHERMODE_H or
 * _L clears, from the command's first word, as the microcodes work them out.
 * C89.
 *
 * What the command sets is its whole second word, put over what is left:
 *
 *    mode = (mode & ~mask) | w1;
 *
 * Neither family of microcodes keeps @w1 to the field. Top Gear Rally's dust
 * has two bits below its own that are to be set too.
 *
 * @mode is the RSP's own copy, which goes to the RDP whole, both words of it,
 * with every such command. In F3DEX2 and S2DEX the command that sets the whole
 * modes (G_RDPSETOTHERMODE) sets the copy as well. In Fast3D and F3DEX 1.x
 * that command goes by it, straight to the RDP, and the next one of these
 * brings back what it had set. In all of them the copy starts anew with each
 * task, which the RDP does not (struct rsp_othermode). */

/* Fast3D and F3DEX 1.x: the length and the place of the lowest bit. Their
 * shifts take five bits, so that a length of 32 is one of 0 and clears
 * nothing. */
static INLINE uint32_t rsp_othermode_mask_f3d(uint32_t w0)
{
   return (((uint32_t)1 << (w0 & 31)) - 1) << ((w0 >> 8) & 31);
}

/* F3DEX2: the length less one, and how far below bit 31 the field starts. All
 * 32 bits can be cleared, and what goes past bit 0 is lost. */
static INLINE uint32_t rsp_othermode_mask_f3dex2(uint32_t w0)
{
   return ((uint32_t)0xffffffff << (31 - (w0 & 31))) >> ((w0 >> 8) & 31);
}

/* S2DEX 1.x: Fast3D's command, but for a length of 32, which is all of them */
static INLINE uint32_t rsp_othermode_mask_s2dex(uint32_t w0)
{
   return (w0 & 0xff) >= 32 ? 0xffffffff : rsp_othermode_mask_f3d(w0);
}

/* A microcode's own copy */
struct rsp_othermode
{
   uint32_t h, l;
};

/* The upper word of the RDP's modes until a game sets them, less the command's
 * number: that of the microcodes' data. One of 0 would have the RDP convert
 * the texels it filters, as if of YUV. */
#define RSP_OTHERMODE_FIRST_H 0x00080cffu

/* What it is as a task starts, or as a list loads another microcode: in the
 * microcode's data, at physical address @data of the @size bytes of @rdram, as
 * the command that sets it. One build has it elsewhere. */
static INLINE void rsp_othermode_start(struct rsp_othermode *own, const void *rdram, uint32_t size, uint32_t data)
{
   const uint32_t *words = (const uint32_t*)rdram;
   unsigned k;

   own->h = 0xef000000 | RSP_OTHERMODE_FIRST_H;
   own->l = 0;
   data  &= 0x1ffffffc;
   for (k = 0; k < 2 && data; k++)
   {
      const uint32_t at = data + (k ? 0xb8 : 0x118);
      if (at + 8 <= size && (words[at >> 2] >> 24) == 0xef)
      {
         own->h = words[at >> 2];
         own->l = words[(at >> 2) + 1];
         return;
      }
   }
}

/* F3DEX2's and S2DEX2's as a task starts, which another microcode loaded by
 * the list leaves as it is. One without it in its data goes on from what the
 * RDP has, @h and @l. */
static INLINE void rsp_othermode_start_f3dex2(struct rsp_othermode *own, const void *rdram, uint32_t size,
      uint32_t data, uint32_t h, uint32_t l)
{
   const uint32_t *words = (const uint32_t*)rdram;

   own->h = h;
   own->l = l;
   data  &= 0x1ffffffc;
   if (data && data + 0xd0 <= size && (words[(data + 0xc8) >> 2] >> 24) == 0xef)
   {
      own->h = words[(data + 0xc8) >> 2];
      own->l = words[(data + 0xcc) >> 2];
   }
}

/* Fast3D's and F3DEX 1.x's Sprite2D, at physical address @sprite: one whose
 * texels go through a palette turns that on (G_TT_RGBA16) and leaves it so */
static INLINE void rsp_othermode_sprite2d(struct rsp_othermode *own, const void *rdram, uint32_t size, uint32_t sprite)
{
   const uint32_t *words = (const uint32_t*)rdram + (sprite >> 2);

   if (sprite + 16 <= size && words[1] && ((words[3] >> 8) & 0xff))
      own->h = (own->h & ~0x0000c000) | 0x00008000;
}

static INLINE void rsp_othermode_h_f3d(struct rsp_othermode *own, uint32_t w0, uint32_t w1)
{
   own->h = (own->h & ~rsp_othermode_mask_f3d(w0)) | w1;
}

static INLINE void rsp_othermode_l_f3d(struct rsp_othermode *own, uint32_t w0, uint32_t w1)
{
   own->l = (own->l & ~rsp_othermode_mask_f3d(w0)) | w1;
}

static INLINE void rsp_othermode_h_f3dex2(struct rsp_othermode *own, uint32_t w0, uint32_t w1)
{
   own->h = (own->h & ~rsp_othermode_mask_f3dex2(w0)) | w1;
}

static INLINE void rsp_othermode_l_f3dex2(struct rsp_othermode *own, uint32_t w0, uint32_t w1)
{
   own->l = (own->l & ~rsp_othermode_mask_f3dex2(w0)) | w1;
}

#endif
