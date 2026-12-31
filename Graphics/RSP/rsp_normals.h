#ifndef RSP_NORMALS_H
#define RSP_NORMALS_H

/* What the RSP makes of a vertex's normal: how far it goes along a light, and
 * texture coordinates (G_TEXTURE_GEN). C89. */

#include <math.h>

#include <retro_inline.h>

/* @from, a light's direction or one of the LookAt's, for the normals of what
 * the model view matrix @matrix places: turned into the model's space and made
 * of one length there, whatever the matrix makes longer. The normals are not
 * turned, nor made of one length: their three bytes, as they are, by @to come to
 * -1 to 1, not quite. */
static INLINE void rsp_direction(float *to, const float *from, const float matrix[4][4])
{
   const float x      = matrix[0][0] * from[0] + matrix[0][1] * from[1] + matrix[0][2] * from[2];
   const float y      = matrix[1][0] * from[0] + matrix[1][1] * from[1] + matrix[1][2] * from[2];
   const float z      = matrix[2][0] * from[0] + matrix[2][1] * from[1] + matrix[2][2] * from[2];
   const float length = sqrtf(x * x + y * y + z * z);
   const float scale  = length > 0.0f ? 127.0f / (128.0f * 128.0f) / length : 0.0f;

   to[0] = x * scale;
   to[1] = y * scale;
   to[2] = z * scale;
}

/* S or T as a part of what the texture's scale makes of 1, from @along, how far
 * the normal goes along the LookAt's first or second direction. Linear is the
 * microcode's polynomial, not quite an arc cosine. */
static INLINE float rsp_texgen(float along, int linear)
{
   if (linear)
      return 0.5f + along * (17619.0f / 65536.0f + along * along * (60594.0f / 262144.0f));
   return 0.5f + along * 0.5f;
}

/* The LookAt that is in the microcodes' data, for the games that load none: S
 * is by the view's y, T by its x */
#define RSP_LOOKAT_S { 0.0f, 1.0f, 0.0f }
#define RSP_LOOKAT_T { 1.0f, 0.0f, 0.0f }

#endif
