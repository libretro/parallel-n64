#ifndef DX9_SHADERS_H
#define DX9_SHADERS_H

/* What the Direct3D 9 renderer (dx9_renderer.c) gives a device of shader
 * model 2: the translator's (spv_sm3.c) options for one, and for a pixel
 * shader that is more than the device takes the same with less in it. Of
 * no device, so that tools/test_sm3_shaders.c has the very shaders. C89. */

#include "dx_shader.h"
#include "vk_shaders.h"

#ifdef __cplusplus
extern "C" {
#endif

/* what a device's capabilities say of its pixel shaders */
typedef struct dx9_two
{
   sm3_two plain;      /* 2.0, which each has */
   sm3_two more;       /* 2.x, its own much of it; more.slots 0: nothing */
} dx9_two;

/* the words PS20Caps has them in, so none of d3d9.h is needed */
enum
{
   DX9_ANY_SWIZZLE   = 1,
   DX9_GRADIENTS     = 2,
   DX9_ANY_DEPENDENT = 8,
   DX9_ANY_TEXTURES  = 16
};
void dx9_two_for(dx9_two *t, unsigned caps, unsigned temps, unsigned slots);

/* CombinerValues' registers, the first at @first: those between 0 and 1,
 * and the integers a combiner is told for each value of (what is only
 * reckoned with, the YUV conversion's, stays a uniform) */
void dx9_combiner_registers(uint8_t *unit, uint8_t *known, unsigned first);

typedef const uint32_t *(*dx9_writer)(void *ctx, spv_module *m, unsigned *count);

/* The pixel shader @write writes for a device of shader model 2, in @out:
 * the most of it that fits, 2.0 where that has room for it. @known, @value
 * as sm3_two has them (NULL: none). 0 on success; @less is then what was
 * left out (SPV_LESS_*), and @m->linear has the tiles whose filter is among
 * it, for their samplers to filter. */
int dx9_fit(void *scratch, spv_module *m, const sm3_options *o, const dx9_two *two,
      dx9_writer write, void *ctx, dx_blob *out, sm3_info *info, unsigned *less, int *x);

#ifdef __cplusplus
}
#endif

#endif
