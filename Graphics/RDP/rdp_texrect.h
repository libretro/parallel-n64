#ifndef RDP_TEXRECT_H
#define RDP_TEXRECT_H

#include <retro_inline.h>

/* Where a point sampled texture rectangle's coordinate starts on a GPU. C89.
 *
 * The RDP takes texel floor(_c + x * _step) for the rectangle's pixel x. A GPU
 * reads at the middle of its own pixels, @_scale of them to one of the RDP's:
 * from what this gives, by _step a pixel, that is the same texel, all over
 * the RDP's pixel where it steps by a texel or less. */
static INLINE float rdp_texrect_start(float _c, float _step, float _scale)
{
   const float size  = _step < 0.0f ? -_step : _step;
   /* what every pixel's coordinate has over a multiple of @unit has no part
    * in which texel it is in, and could put the GPU between two of them */
   float unit        = 1.0f;
   float whole;

   while (unit > 1.0f / 1024.0f && size / unit != (float)(int)(size / unit))
      unit *= 0.5f;
   whole = (float)(int)(_c / unit) * unit;
   if (whole > _c)
      whole -= unit;

   /* pixels further than a texel apart: the first texel's middle */
   if (size > _scale)
      return whole + 0.5f - 0.5f * _step / _scale;
   /* down from the end of the first texel, not from its start */
   if (_step < 0.0f)
      return whole + (size < 1.0f ? size : 1.0f);
   return whole;
}

#endif
