#ifndef GLN64_SCALE_H
#define GLN64_SCALE_H

/* glN64's sizes, from the N64's pixels to the window's. C89.
 *
 * The core is built with -Ofast, which takes a quotient of floats as a
 * product with the reciprocal, two of them side by side as an estimate of
 * it: 320 over 320 came out short of 1, and a viewport of 320 at it, cut to
 * whole pixels, was 319 wide. And at any setting a size that is no whole
 * number of times the N64's can lose its last pixel to the cut, where the
 * float nearest the scale is below it. */
#include <stdint.h>

#include <retro_inline.h>

/* the scale: the float nearest the quotient */
static INLINE float gln64_scale(uint32_t window, uint32_t native)
{
   return (float)((double)window / (double)native);
}

/* @v of the N64's pixels, cut to whole ones of the window's. What is as near
 * below a whole one as only rounding puts it is that one: what the N64 gives
 * is in quarters of a pixel, so no other is within 1/2560 of one. */
static INLINE int32_t gln64_pixels(float v, float scale)
{
   const float at = v * scale;
   return (int32_t)(at < 0.0f ? at - 1.0f / 4096.0f : at + 1.0f / 4096.0f);
}

#endif
