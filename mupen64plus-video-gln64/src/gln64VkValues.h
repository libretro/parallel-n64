/* What glN64's shaders on Vulkan read (gln64VkShaders.h), where the rest
 * of glN64 sets it. C89. */
#ifndef GLN64_VK_VALUES_H
#define GLN64_VK_VALUES_H

/* The uniform block, as it lies in memory (std140: vec4s only), each
 * float at its place: a uniform's "location" on Vulkan is that place */
enum
{
   GLN64_VK_PRIM        = 0,   /* uPrimColor */
   GLN64_VK_ENV         = 4,   /* uEnvColor */
   GLN64_VK_FOG_COLOR   = 8,   /* uFogColor */
   GLN64_VK_ALPHA_REF   = 12,  /* uAlphaRef */
   GLN64_VK_PRIM_LOD    = 13,  /* uPrimLODFrac */
   GLN64_VK_K4          = 14,
   GLN64_VK_K5          = 15,
   GLN64_VK_ALPHA_EDGE  = 16,  /* uAlphaEdge, two */
   GLN64_VK_RENDER      = 19,  /* uRenderState */
   GLN64_VK_TEX_SCALE   = 20,  /* uTexScale */
   GLN64_VK_THREE_POINT = 22,  /* uThreePoint, a tile each */
   GLN64_VK_TEX_OFFSET  = 24,  /* uTexOffset[0], [1] */
   GLN64_VK_SHIFT_SCALE = 28,  /* uCacheShiftScale[0], [1] */
   GLN64_VK_CACHE_SCALE = 32,  /* uCacheScale[0], [1] */
   GLN64_VK_CACHE_OFF   = 36,  /* uCacheOffset[0], [1] */
   GLN64_VK_KEY_CENTER  = 40,  /* uKeyCenter */
   GLN64_VK_KEY_SCALE   = 44,  /* uKeyScale */
   GLN64_VK_FLOATS      = 48
};

/* ops[4 * stage + i]: A, B, C, D of the stages (cycle 0's colour, its
 * alpha, cycle 1's colour, its alpha), each one of Combiner.h's inputs */
#define GLN64_VK_INPUTS 21
enum
{
   GLN64_VK_USED0   = 1 << 0,   /* stage n is (A - B) * C + D: GLN64_VK_USED0 << n */
   GLN64_VK_FOG     = 1 << 4,
   GLN64_VK_ALPHA   = 1 << 5,   /* the alpha test */
   GLN64_VK_GREATER = 1 << 6,   /* it passes alpha >= the reference, else > */
   GLN64_VK_HACK    = 1 << 7,   /* a failed test makes alpha 0, not a discard */
   GLN64_VK_BLENDCOLOR = 1 << 8, /* the color is uFogColor's, which holds the blender's P */
   GLN64_VK_BLENDFROM = 1 << 10, /* the color goes to uFogColor's by its alpha */
   GLN64_VK_BLENDTO = 1 << 11,  /* and from uFogColor's to its own */
   GLN64_VK_BLENDGOES = 1 << 12, /* the color goes to uFogColor's by the alpha of that */
   GLN64_VK_3POINT  = 1 << 9    /* it can filter as the RDP does, where uThreePoint says so */
};

/* a combiner's own program: its ops (those of a stage not used ZERO),
 * then its flags */
#define GLN64_VK_KEY 17

/* the vertex: clip position, colour, the tiles' coordinates */
#define GLN64_VK_VERTEX_STRIDE 48
#define GLN64_VK_OFF_POS    0
#define GLN64_VK_OFF_COLOR  16
#define GLN64_VK_OFF_TC0    32
#define GLN64_VK_OFF_TC1    40

#endif
