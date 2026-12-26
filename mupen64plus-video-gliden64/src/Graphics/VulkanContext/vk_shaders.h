#ifndef VK_SHADERS_H
#define VK_SHADERS_H

/* GLideN64's shaders, written directly as SPIR-V. C89. */

#include <stdint.h>
#include "vk_spirv.h"

#ifdef __cplusplus
extern "C" {
#endif

/* set 0 */
enum
{
   VKR_BIND_VALUES = 0,
   VKR_BIND_TEX0,
   VKR_BIND_TEX1,
   VKR_BIND_NOISE,
   VKR_BIND_DEPTH,
   VKR_BIND_MS0,
   VKR_BIND_MS1,
   VKR_BIND_ZLUT,
   VKR_BIND_TLUT,
   VKR_BIND_DEPTH_Z,
   VKR_BIND_DEPTH_DZ,
   VKR_BIND_COUNT,
   /* what a shader without derivatives (SPV_LESS_SLOPES) finds the level
    * of detail by, for the renderer that has such: vkr_level */
   VKR_BIND_LEVEL = VKR_BIND_COUNT,
   VKR_BIND_LEVEL_WHOLE
};

/* A square texture whose texels are the number of their level times
 * VKR_LEVEL_STEP (over 255), read once with its levels blended and once
 * with the nearest alone. */
#define VKR_LEVEL_SIZE   256
#define VKR_LEVEL_COUNT  9
#define VKR_LEVEL_STEP   31

enum
{
   VKR_CF_ALPHA_C    = 1 << 0,
   VKR_CF_ALPHA_ABD  = 1 << 1,
   VKR_CF_COLOR_C    = 1 << 2,
   VKR_CF_COLOR_ABD  = 1 << 3,
   VKR_CF_TWO_STAGES = 1 << 4,
   VKR_CF_TEXTURED   = 1 << 5,
   VKR_CF_TILE0      = 1 << 6,
   VKR_CF_TILE1      = 1 << 7,
   VKR_CF_LOD        = 1 << 8,
   VKR_CF_HWLIGHT    = 1 << 9,
   VKR_CF_BILERP0    = 1 << 10,
   VKR_CF_BILERP1    = 1 << 11,
   VKR_CF_CYCLE_SHIFT = 12
};

/* the whole push block; the generic shader and the special ones read it */
typedef struct vkr_push
{
   int   ops[16];
   int   flags;
   int   clip_enable;       /* or VKR_PUSH_* */
   /* triangles: moved by this much of the viewport, in clip space */
   float jitter[2];
   float special[4];
} vkr_push;

/* clip_enable of a shader with vkr_shader_config's folded: the state its
 * pipeline has not. The first alone is what any other shader reads. */
enum
{
   VKR_PUSH_CLIP_FAR   = 1,    /* clipped at the far plane, the near one's depth clamped */
   VKR_PUSH_CLIP_BOTH  = 2,    /* clipped at both */
   VKR_PUSH_RECT       = 4,    /* a rect's vertices, to the shader that takes either's */
   VKR_PUSH_CULL_FRONT = 8,
   VKR_PUSH_CULL_BACK  = 16
};

/* after vkr_push, with vkr_shader_config's writers. The name's low and high
 * byte over 255, then what @a and @b the colour's alpha is held to a half
 * by, as @a + @b alpha: at a half and above the pixel takes the name. Then
 * how much of what is seen there is the draw's, for a translucent one: by
 * its alpha, its brightest channel and the two multiplied; and what that
 * is taken from where the pixel takes the name, leaving what is not. */
#define VKR_PUSH_WRITER_FLOATS 8u
#define VKR_PUSH_WRITER_BYTES (VKR_PUSH_WRITER_FLOATS * 4u)
/* (vkr_writer: beside a name) */
#define VKR_WRITER_TRANSLUCENT 0x10000u

enum { VKR_BLEND_ZERO = 0, VKR_BLEND_ONE, VKR_BLEND_SRC_ALPHA, VKR_BLEND_DST_ALPHA,
   VKR_BLEND_INV_SRC_ALPHA, VKR_BLEND_CONST_ALPHA, VKR_BLEND_INV_CONST_ALPHA,
   VKR_BLEND_SRC1_COLOR, VKR_BLEND_INV_SRC1_COLOR, VKR_BLEND_SRC1_ALPHA, VKR_BLEND_INV_SRC1_ALPHA };

/* what is pushed of a draw named @name with that blend, into
 * VKR_PUSH_WRITER_FLOATS floats */
void vkr_writer_push(float *out, unsigned name, int blend, int src, int dst, int no_rgb);

/* What the emulator's settings fix for as long as the shaders live. */
typedef struct vkr_shader_config
{
   int legacy_blending;
   int noise;
   int fragment_depth_write;
   int n64_depth_compare;
   /* n64_depth_compare where no shader writes an image (Direct3D 9): the
    * images are read as textures and written as colours 1 and 2, the depth
    * as the depth buffer's too. The renderer says which draws write them,
    * and compares by the depth buffer where it is told not to here. */
   int depth_targets;
   int enable_lod;
   int filter_mode;     /* bilinear mode + halos removal * 2 */
   int three_point;     /* the bilinear mode alone is 3-point */
   int msaa;
   /* msaa where no shader reads a multisampled texture (Direct3D 9): the
    * renderer binds one it resolved in its place */
   int ms_resolved;
   /* for a frontend's temporal upscaler: colour 1 is given the name of the
    * draw, for the pixels it is to be told by, and how much of the pixel is
    * not that draw's but a translucent one's (vkr_writer). Blended as
    * source + destination * (1 - source alpha). */
   int writers;
   int interlock;
   /* The generic and the special programs where the device has no such
    * dynamic state: clipping in depth, by clip distances with the depth
    * always clamped, and culling, by the fragment shader's own facing, are
    * pushed (VKR_PUSH_*), so that one pipeline does for each of their
    * states. 2: the shape too: the triangles' vertex shader takes a rect's
    * vertices, which have their two texture coordinates where a triangle's
    * have its colour, and are followed by what is not looked at. */
   int folded;
   int noise_width;
   int noise_height;
   /* a triangle's vertices are lit, as on the N64: for a combiner that
    * lights its pixels (VKR_CF_HWLIGHT) where those are written the short
    * way (spv_module.terse) and do not */
   int vertex_lights;
} vkr_shader_config;

/* A combiner: its stages as op * 256 + input, four words a stage, stage 0
 * and 1 are the first cycle's alpha and colour; INTER keeps its other two
 * inputs in the next two words; -1 ends a stage. */
typedef struct vkr_combiner_desc
{
   int ops[16];
   int flags;   /* VKR_CF_* and the cycle type */
} vkr_combiner_desc;

enum
{
   VKR_VS_TRIANGLE = 0,
   VKR_VS_RECT,
   VKR_VS_SPECIAL,   /* a rect with vTexCoord0 */
   VKR_VS_FXAA,
   VKR_VS_COUNT
};

enum
{
   VKR_FS_SHADOW_MAP = 0,
   VKR_FS_TEXRECT_DRAW,
   VKR_FS_TEXRECT_CLEAR,
   VKR_FS_TEXRECT_COPY,
   VKR_FS_GAMMA,
   VKR_FS_FXAA,
   VKR_FS_COUNT
};

/* The N64's filter of three texels, or with @four a bilinear one, of a
 * texture sampled as nearest: @size its size in texels. The short way
 * (spv_module.terse), for every plugin. */
/* How many texels of @tc, in texels, there are to a pixel, as the power of
 * two that is: what the sampler finds of it, from -2 to 6, in x; and in y
 * the whole number it takes it for when it picks a level, half a level
 * back. By the module's own samplers, @names their variables. */
spv_v vkr_level(spv_module *m, const uint32_t names[2], spv_v tc);
void vkr_level_samplers(spv_module *m, uint32_t names[2]);
spv_v vkr_terse_filter(spv_module *m, uint32_t s, spv_v tc, spv_v size, int four);

/* NULL only if the module would not fit. Valid until the next call on @m. */
const uint32_t *vkr_write_combiner(spv_module *m, const vkr_shader_config *cfg,
      const vkr_combiner_desc *desc, int generic, unsigned *count);
const uint32_t *vkr_write_vertex(spv_module *m, const vkr_shader_config *cfg, int kind, unsigned *count);
const uint32_t *vkr_write_special(spv_module *m, const vkr_shader_config *cfg, int kind, unsigned *count);

#ifdef __cplusplus
}
#endif

#endif
