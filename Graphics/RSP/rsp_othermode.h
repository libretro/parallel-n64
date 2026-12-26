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
 * modes (G_RDPSETOTHERMODE) sets the copy as well, so that it is what the RDP
 * has. In Fast3D and F3DEX 1.x that command goes by it, straight to the RDP,
 * and the next one of these brings back what it had set: there the copy has
 * to be kept apart (struct rsp_othermode). */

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

/* Fast3D's and F3DEX 1.x's own copy */
struct rsp_othermode
{
   uint32_t h, l;
};

/* What it is as a task starts, or as a list loads another microcode: in the
 * microcode's data, at physical address @data of the @size bytes of @rdram, as
 * the command that sets it. One build has it elsewhere. */
static INLINE void rsp_othermode_start(struct rsp_othermode *own, const void *rdram, uint32_t size, uint32_t data)
{
   const uint32_t *words = (const uint32_t*)rdram;
   unsigned k;

   own->h = 0xef080cff;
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

static INLINE void rsp_othermode_h_f3d(struct rsp_othermode *own, uint32_t w0, uint32_t w1)
{
   own->h = (own->h & ~rsp_othermode_mask_f3d(w0)) | w1;
}

static INLINE void rsp_othermode_l_f3d(struct rsp_othermode *own, uint32_t w0, uint32_t w1)
{
   own->l = (own->l & ~rsp_othermode_mask_f3d(w0)) | w1;
}

#endif
