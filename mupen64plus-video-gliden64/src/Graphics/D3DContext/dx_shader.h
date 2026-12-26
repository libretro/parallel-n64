#ifndef DX_SHADER_H
#define DX_SHADER_H

/* The renderer's SPIR-V (vk_spirv.c) as D3D11 DXBC (shader model 5.0,
 * spv_dxbc.c), and the container digest DXBC and D3D12's DXIL share: no
 * HLSL, no compiler. C89.
 *
 * Bindings: SPIR-V set 0 binding n becomes the registers the renderer
 * names here. The vertex position's y is negated (D3D's clip space has y
 * up, Vulkan's down), then multiplied by the x of register 0 of the flip
 * buffer when there is one, so a renderer can draw either way up. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DX_NONE 0xffu
#define DX_MAX_BINDINGS 16

typedef struct dx_bindings
{
   uint8_t srv[DX_MAX_BINDINGS];      /* combined image sampler: its t register */
   uint8_t sampler[DX_MAX_BINDINGS];  /* and its s register */
   uint8_t uav[DX_MAX_BINDINGS];      /* storage image: its u register */
   uint8_t cbv[DX_MAX_BINDINGS];      /* uniform block: its b register */
   uint8_t push_cbv;                  /* the push block's b register */
   uint8_t flip_cbv;                  /* DX_NONE: y is only negated */
} dx_bindings;

typedef struct dx_blob
{
   uint8_t *data;
   size_t   size;
   size_t   cap;
} dx_blob;

/* The container's digest (bytes 4 to 19), from the bytes after it: the
 * modified MD5 the D3D runtimes check, for DXBC and DXIL alike. */
void dx_container_digest(uint8_t *container, size_t size);

/* 0 on success, the container in out (grown as needed, kept for reuse).
 * scratch: dxbc_scratch_size() bytes, kept between calls. */
size_t dxbc_scratch_size(void);
int dxbc_from_spirv(void *scratch, const uint32_t *spv, unsigned words,
      const dx_bindings *b, dx_blob *out);

/* For the tests: the line of spv_dxbc.c that refused the last shader
 * given @scratch, or minus the line of spv_parse.c; 0 for neither. */
int dxbc_refused_at(const void *scratch);

/* Room for bytes in all, what it holds kept. 0 on success. */
int  dx_blob_reserve(dx_blob *b, size_t bytes);
void dx_blob_free(dx_blob *b);

/* The same SPIR-V as a D3D12 DXIL container (shader model 6.0, spv_dxil.c
 * through dxil_writer.c). scratch: dxil_scratch_size() bytes. */
size_t dxil_scratch_size(void);
int dxil_from_spirv(void *scratch, const uint32_t *spv, unsigned words,
      const dx_bindings *b, dx_blob *out);
/* as dxbc_refused_at, of spv_dxil.c */
int dxil_refused_at(const void *scratch);

/* The same SPIR-V as Direct3D 9 shader model 3 tokens (spv_sm3.c), which
 * has no integers, no block of uniforms, no fetch by texel, no way to
 * interpolate without the perspective and a pixel's centre half a pixel
 * away. What the renderer must do for the shaders is in these. */

/* what becomes of the position's z: the device clips by it, always */
enum
{
   SM3_DEPTH_AS_IS = 0,
   SM3_DEPTH_CLAMP,     /* brought into the range at each vertex */
   SM3_DEPTH_NEAR,      /* and at its near end alone: the far one still clips */
   SM3_DEPTH_MIDDLE,    /* inside the range: the pixel shader writes the depth */
   SM3_DEPTH_COUNT
};

/* Shader model 2, of which a device may have the plain one (2.0) or more
 * of it (2.x, of so many instructions and what its capabilities say). A
 * pixel shader has 32 constants then and 8 sets of coordinates, nobody
 * tells it where its pixel is, and all of its instructions are few. */
typedef struct sm3_two
{
   uint8_t  x;            /* 2.x: the version the shader is written as */
   uint8_t  temps;
   uint8_t  order;        /* the most texture reads that hang on each other; 0xff: any */
   uint8_t  swizzles;     /* any there is */
   uint8_t  gradients;    /* dsx, dsy, texldd */
   uint16_t slots;        /* arithmetic, and as many texture ones, 2.0's 32 aside */
   uint16_t textures;
   /* by float constant register, a bit a component: the uniforms between 0
    * and 1, and the integers (as floats, in @value) this shader is for */
   const uint8_t *unit;
   const uint8_t *known;
   const float  (*value)[4];
   uint16_t unit_in;      /* and the pixel shader's inputs between 0 and 1, a bit a location */
   uint16_t screen;       /* vertex shaders': (a, b, c, d), x a + w c and y b + w d the pixel's place, times w */
   uint16_t bgra;         /* vertex inputs that come as D3DCOLOR for UBYTE4N: x and z are each other's */
} sm3_two;

/* what is worked out of the uniforms alone, before the draw */
#define SM3_HOST        256     /* a result's number among the constants is this and its own */
#define SM3_HOST_OPS    96
#define SM3_HOST_IMM    0xffffu
#define SM3_HOST_GATHER 0xffu
typedef struct sm3_host_op
{
   uint8_t  op, lanes;
   uint8_t  mod[4];
   uint8_t  swz[3][4];
   uint16_t reg[4];
   float    imm[3][4];
} sm3_host_op;
typedef struct sm3_host
{
   unsigned    count;
   sm3_host_op op[SM3_HOST_OPS];
} sm3_host;

typedef struct sm3_options
{
   /* the locations interpolated without the perspective, a bit each: the
    * vertex shader multiplies them by w, the pixel shader divides. Both
    * shaders of a draw are given the same: those the vertex shader says so
    * of itself are added to it, and are in its sm3_info. */
   uint16_t linear;
   uint8_t  clip;       /* the clip distance is handed over and killed by */
   uint8_t  depth;      /* SM3_DEPTH_*, of a vertex shader */
   uint8_t  thrifty;    /* fewer registers for more instructions; tried by itself where they do not suffice */
   /* float constant registers: the uniform block's and the push block's
    * first; one a sampler, (w, h, 1/w, 1/h) of its texture; the position's:
    * its x is multiplied by w and its y by z (below zero for a picture
    * that is upright as Vulkan has it), then x and y are added, all in
    * clip space; the first free. */
   uint16_t c_values, c_push, c_texture, c_position, c_free;
   uint8_t  sampler[DX_MAX_BINDINGS];
   const sm3_two *two;  /* shader model 2; NULL: 3 */
} sm3_options;

typedef struct sm3_info
{
   /* the components of each constant register the shader reads, and those
    * of them that are integers in the block: given as floats */
   uint8_t  reads[256];
   uint8_t  ints[256];
   uint16_t samplers;      /* s registers sampled */
   uint16_t sizes;         /* and those whose size is read */
   uint16_t linear;        /* sm3_options', with the vertex shader's own */
   uint8_t  writes_depth;
   unsigned slots;         /* instruction slots, as the device counts them */
   unsigned temps;
   /* shader model 2 (there @slots is of the arithmetic alone): */
   unsigned textures;      /* texture instructions */
   unsigned order;
   uint8_t  asked[256];    /* the integers known that the shader is what it is by */
   unsigned constants;     /* a pixel shader's registers: which of the uniforms (or SM3_HOST and on) each has */
   uint16_t constant[32];
} sm3_info;

/* Shader model 2: what sm3_from_spirv found to be worked out ahead (valid
 * until its next call), and the doing of @count of it, a result each */
const sm3_host *sm3_host_of(const void *scratch);
void sm3_host_run(const sm3_host_op *op, unsigned count, const float (*uniforms)[4], float (*out)[4]);

size_t sm3_scratch_size(void);
int sm3_from_spirv(void *scratch, const uint32_t *spv, unsigned words,
      const sm3_options *o, dx_blob *out, sm3_info *info);
/* as dxbc_refused_at, of spv_sm3.c */
int sm3_refused_at(const void *scratch);

#ifdef __cplusplus
}
#endif

#endif
