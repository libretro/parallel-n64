#ifndef RSP_BRANCH_H
#define RSP_BRANCH_H

/* The display list's branch by a vertex's depth (gSPBranchLessZ), by which the
 * games choose how much detail to draw. C89. */

#include <stdint.h>

#include <retro_inline.h>

/* Whether a vertex at @z, @w in clip space is less than the command's @value.
 * The microcodes have it by the depth they place on the screen, s15.16, with
 * the viewport's @scale and @trans for z as the game gives them (0x1ff mostly):
 * never less than 0, and one behind the eye as near or as far as can be. F3DZEX
 * (Zelda's) has it by w (@by_w), a whole number. */
static INLINE int rsp_branch_less(float z, float w, float scale, float trans, uint32_t value, int by_w)
{
   const float least = 1.0f / 65536.0f;
   double at;
   if (by_w)
      return (double)w < (double)(int32_t)value;
   at = ((double)z / (w > least ? w : least) * scale + trans) * 65536.0;
   if (at < 0.0)
      at = 0.0;
   else if (at > 2147483647.0)
      at = 2147483647.0;
   return at < (double)(int32_t)value;
}

/* Whether the microcode whose data is at @data in RDRAM, of @size bytes in the
 * host's words, is one that branches by w: by its name (rsp_clip.c) */
int rsp_branch_by_w(const void *rdram, uint32_t size, uint32_t data);

#endif
