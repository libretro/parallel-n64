#ifndef SPVG_AIR_H
#define SPVG_AIR_H

/* SPIR-V as a compiler writes it (glslang, through spirv-opt), translated
 * to a Metal library: what parallel-RDP's shaders are, the compute ones and
 * the video interface's vertex and fragment shaders. No Metal source and no
 * compiler: air_writer.c writes the library. C89.
 *
 * spv_air.c translates the little that vk_spirv.c writes; this takes a
 * module of one function in SSA form with any structured control flow, as
 * D3DContext/spvg_dxil.c does for D3D12, and reads it with the same code
 * (D3DContext/spvg_module.h). Specialization constants are folded: one
 * library per set of values.
 *
 * What it does not know makes it refuse, never write a wrong shader:
 * spvg_air_refused_at says where.
 *
 * Metal has one row of places for buffers, one for textures and one for
 * samplers, and no descriptor sets. They are given out here in the order of
 * set and binding, each to what this shader has, the push constants' after
 * the last buffer's; spvg_air_info says which got which.
 *
 * A texel buffer is a buffer too, read a word at a time and taken apart
 * here: Metal has texture buffers only from 2.1 on. So its format has to be
 * known (spvg_air_texel), and where it is bound be a multiple of 4.
 *
 * A memory barrier that is no control barrier (parallel-RDP: between what a
 * pixel writes and the mask that says it did) has no equal in Metal before
 * 3.2 where a threadgroup has more than one thread, and is left out there.
 * So such memory is for others to read only once the command buffer has
 * completed or, on the GPU, behind a barrier or in a later encoder.
 *
 * Between a vertex and a fragment shader, location L is user(locnL), as
 * spv_air.c has it. A vertex shader's position has its y turned over: it is
 * up in Metal's clip space and down in Vulkan's. */

#include <stddef.h>
#include <stdint.h>

#include "../D3DContext/spvg_spec.h"
#include "air_writer.h"

#ifdef __cplusplus
extern "C" {
#endif

/* what the texels of the buffer at a set and binding are: @components of
 * @bits (8, 16 or 32) each */
typedef struct spvg_air_texel
{
   uint16_t set, binding;
   uint8_t  bits, components, is_signed;
} spvg_air_texel;

enum
{
   SPVG_AIR_BUFFER = 0,        /* a storage buffer */
   SPVG_AIR_CONSTANTS,         /* a uniform buffer */
   SPVG_AIR_PUSH,              /* the push constants: a buffer */
   SPVG_AIR_TEXELS,            /* a texel buffer: a buffer */
   SPVG_AIR_TEXTURE,
   SPVG_AIR_SAMPLER            /* of the texture of the same set and binding */
};

typedef struct spvg_air_place
{
   uint16_t set, binding;
   uint8_t  kind;              /* SPVG_AIR_* */
   uint8_t  index;             /* in Metal's row of buffers, textures or samplers */
   uint8_t  is_written;
} spvg_air_place;

#define SPVG_AIR_MAX_PLACES 32

typedef struct spvg_air_info
{
   unsigned stage;             /* 0 vertex, 4 fragment, 5 compute */
   uint32_t local_size[3];     /* threads in a threadgroup */
   unsigned n_places;
   spvg_air_place places[SPVG_AIR_MAX_PLACES];
} spvg_air_info;

/* The translator's own sources, by CRC-32 (tools/ci/spvg_dxil_stamp.py
 * keeps it): what a library kept on disk was written by. */
#define SPVG_AIR_SOURCES 0x1dc525b1u

/* Bytes of scratch a translation needs: allocated once by the caller. */
size_t spvg_air_scratch_size(void);

/* 0 on success, the library in @out (grown as needed, kept for reuse) and
 * what it takes in @info.
 * @system: AIR_MACOS or AIR_IOS, or the later AIR_MACOS_10_13 or AIR_IOS_11.
 * @specs: the specialization constants that do not keep their defaults. */
int spvg_air_from_spirv(void *scratch, const uint32_t *words, unsigned count, int system,
      const spvg_spec *specs, unsigned n_specs, const spvg_air_texel *texels, unsigned n_texels,
      spvg_air_info *info, air_blob *out);

/* The source line that refused the last module given @scratch, and the
 * SPIR-V opcode it was at (0: none). */
int spvg_air_refused_at(const void *scratch, unsigned *opcode);

#ifdef __cplusplus
}
#endif

#endif
