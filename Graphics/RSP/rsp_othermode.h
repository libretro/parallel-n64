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
 * has two bits below its own that are to be set too. */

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

#endif
