/* The RDP's blender as a GPU can have it. C89.
 *
 * The RDP writes P * A + M * B, each of the two a color and a factor that the
 * other modes choose. Of two cycles the first always blends, into the color
 * the second has for the pixel; the last blends where FORCE_BL says, and is P
 * where it does not. (An edge blends too: that is not known here.) */
#ifndef RDP_BLENDER_H
#define RDP_BLENDER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum rdp_blender_factor
{
   RDP_BLENDER_ZERO,
   RDP_BLENDER_ONE,
   RDP_BLENDER_ALPHA,      /* the combiner's (of rdp_blender_mux) */
   RDP_BLENDER_INV_ALPHA,
   RDP_BLENDER_CONSTANT,   /* rdp_blender's constant: the GPU's blend constant */
   RDP_BLENDER_INV_CONSTANT
};

typedef struct rdp_blender
{
   /* the pixel's, and that of the color that is there */
   enum rdp_blender_factor src, dst;
   /* the fog's alpha, where it is a factor */
   float constant;
   /* first the pixel's color goes to toward[0..2] by toward[3]: the fog and
    * the blend color as far as they go by an amount that is the draw's */
   int   goes;
   float toward[4];
} rdp_blender;

/* @l: the other modes' low word. @two: two cycles. Colors are 0 to 1.
 *
 * 0 where that is not all of it: a factor that is the coverage kept, or the
 * shade's alpha where rdp_blender_by_shade says 0. A first cycle by the shade's or the pixel's alpha is left to
 * the caller, which has the color it gives (it is not in @goes) unless this
 * says 0. */
int rdp_blender_solve(uint32_t l, int two, const float *blend, const float *fog, rdp_blender *b);

/* Is the pixel blended with what is there by the shade's alpha, and its own
 * looked at by nothing else? Then the shade's can be given in its place. */
int rdp_blender_by_shade(uint32_t l, int two);

/* The combiner's @mux, muxs0 above muxs1, with that done: the alpha it ends
 * with is the shade's. */
uint64_t rdp_blender_mux(uint64_t mux, uint32_t l, int two);

#ifdef __cplusplus
}
#endif

#endif
