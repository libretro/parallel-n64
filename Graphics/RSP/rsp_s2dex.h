#ifndef RSP_S2DEX_H
#define RSP_S2DEX_H

#include <stdint.h>
#include <string.h>
#include <retro_inline.h>

/* What S2DEX keeps between its commands, for the plugins that draw its lists:
 * four words by which it knows what is done already. C89.
 *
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

#endif
