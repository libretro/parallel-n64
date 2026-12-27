#ifndef RDP_TEXRECT_H
#define RDP_TEXRECT_H

#include <retro_inline.h>

/* Where a point sampled texture rectangle's coordinate starts on a GPU. C89.
 *
 * The RDP takes texel floor(_c + x * _step) for the rectangle's pixel x. A GPU
 * reads at the middle of its own pixels, @_scale of them to one of the RDP's:
 * from what this gives, by _step a pixel, the first of them is the same texel,
 * and all of them are where it steps by a whole texel or a half, a quarter
 * ... of one. */
static INLINE float rdp_texrect_start(float _c, float _step, float _scale)
{
   const float size  = _step < 0.0f ? -_step : _step;
   /* what every pixel's coordinate has over a multiple of @unit has no part
    * in which texel it is in, and could put the GPU between two of them */
   float unit        = 1.0f;
   float whole, half;

   while (unit > 1.0f / 1024.0f && size / unit != (float)(int)(size / unit))
      unit *= 0.5f;
   whole = (float)(int)(_c / unit) * unit;
   if (whole > _c)
      whole -= unit;

   /* every pixel's coordinate is one of the units' starts: its GPU's first is
    * read within that unit. In the middle of it, if not half a GPU's pixel
    * from where the unit starts, or, down, from where it ends */
   half = 0.5f * size / _scale;
   if (half >= unit)
      return whole + 0.5f * unit - 0.5f * _step / _scale;
   return _step < 0.0f ? whole + unit : whole;
}

/* The same for one that is filtered. At pixel x the RDP weighs texel
 * floor(_c + x * _step) and the next by the fraction: what a GPU, which weighs
 * from the texels' middles, reads half a texel on. This has the middle of each
 * of the RDP's pixels read there. */
static INLINE float rdp_texrect_start_filtered(float _c, float _step, float _scale)
{
   if (_step > _scale || _step < -_scale)
      _step /= _scale;
   else if (_step > 1.0f)
      _step = 1.0f;
   else if (_step < -1.0f)
      _step = -1.0f;
   return _c + 0.5f - 0.5f * _step;
}

#endif
