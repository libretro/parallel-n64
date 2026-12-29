#ifndef RSP_VIEWPORT_H
#define RSP_VIEWPORT_H

/* The last pixels of a flat picture, for the renderers that draw several to
 * one of the N64's. */

#include <math.h>
#include <stdint.h>

#include <retro_inline.h>

/* Is what the matrix places drawn flat, as a sky or a menu is */
static INLINE int rsp_matrix_is_flat(float m[4][4])
{
   return m[0][3] == 0.0f && m[1][3] == 0.0f && m[2][3] == 0.0f && m[3][3] > 0.0f;
}

/* The depth a game places a vertex at itself (gSPModifyVertex): the word is
 * what the RSP keeps for the vertex, the depth on the screen, s15.16 of 0 to
 * 1023. Over w in clip space, by the viewport's @scale and @trans for z as the
 * game gives them (0x1ff mostly): just short of the far plane at the most, as
 * the RDP's farthest is still nearer than an empty depth buffer. */
static INLINE float rsp_placed_depth(uint32_t word, float scale, float trans)
{
   const float most = 0.9999f;
   float z;
   if (scale == 0.0f)
      return 0.0f;
   z = (float)(((double)(int32_t)word / 65536.0 - trans) / scale);
   return z < -1.0f ? -1.0f : z > most ? most : z;
}

/* A picture over the whole screen is to end where the screen does. A game's
 * matrix has 16 bits of fraction: 2/320 is 409.6 of them and is 409, and a sky
 * 320 wide ends half a pixel short. The RDP draws that pixel all the same, for
 * the part of it that is covered; of several in its place the last would not
 * be, and show what was in the buffer before. A vertex less than half of one
 * of the N64's pixels inside of the viewport's edge is put on it. @half_width,
 * @half_height: the viewport's, in those. */
static INLINE void rsp_meet_viewport(float *x, float *y, float w, float half_width, float half_height)
{
   const float ax      = (float)fabs(*x);
   const float ay      = (float)fabs(*y);
   const float short_x = (w - ax) * (float)fabs(half_width);
   const float short_y = (w - ay) * (float)fabs(half_height);
   if (short_x > 0.0f && short_x < 0.5f * w)
      *x = *x < 0.0f ? -w : w;
   if (short_y > 0.0f && short_y < 0.5f * w)
      *y = *y < 0.0f ? -w : w;
}

#endif
