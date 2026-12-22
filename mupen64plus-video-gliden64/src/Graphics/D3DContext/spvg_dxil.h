#ifndef SPVG_DXIL_H
#define SPVG_DXIL_H

/* SPIR-V as a compiler writes it (glslang, through spirv-opt), translated
 * to a D3D12 DXIL container: what parallel-RDP's shaders are, the compute
 * ones and the video interface's vertex and pixel shaders. No HLSL and no
 * compiler: dxil_writer.c writes the container. C89.
 *
 * spv_dxil.c translates the little that vk_spirv.c writes; this takes a
 * module of one function in SSA form with any structured control flow
 * (loops, switches, values that depend on the block control came from),
 * composites, storage and uniform buffers, push constants, local arrays,
 * atomics, barriers and specialization constants, which DXIL has none of
 * and are folded here: one container per set of values.
 *
 * What it does not know makes it refuse, never write a wrong shader:
 * spvg_refused_at says where.
 *
 * Bindings: a resource at descriptor set S, binding B is register B of
 * its class in register space S: a storage buffer a raw buffer UAV (u), a
 * uniform buffer a cbuffer (b), a sampled image or texel buffer an SRV
 * (t), a storage image a UAV (u). An image a sampler reads also has a
 * sampler (s) at its register. The push constant block is cbuffer b0 of
 * space SPVG_PUSH_SPACE.
 *
 * Signatures: the position (gl_Position out of a vertex shader,
 * gl_FragCoord into a pixel shader) is SV_Position in row 0, and location
 * L between the two is TEXCOORD L in row 1 + L, so any vertex shader links
 * with any pixel shader that reads no more than it writes. gl_VertexIndex
 * is SV_VertexID; a pixel shader's location L is SV_Target L. */

#include <stddef.h>
#include <stdint.h>

#include "dx_shader.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SPVG_PUSH_SPACE 15

/* a specialization constant's value, by its SpecId */
typedef struct spvg_spec
{
   uint32_t id;
   uint32_t value;
} spvg_spec;

/* Bytes of scratch a translation needs: allocated once by the caller. */
size_t spvg_scratch_size(void);

/* Names the translator: what it writes for a module changes only when
 * this does, so DXIL kept on disk under it can be used again. The CRC-32
 * of the sources (tools/ci/spvg_dxil_stamp.py checks it, and writes it). */
#define SPVG_DXIL_SOURCES 0x869d00a7u

/* A vertex shader's position keeps Vulkan's clip space (y down), where
 * D3D's has y up: for what goes back to Vulkan (the tests). */
#define SPVG_KEEP_CLIP_Y 1u

/* 0 on success, the container in @out (grown as needed, kept for reuse).
 * @specs: the specialization constants that do not keep their defaults.
 * @flags: SPVG_*. */
int spvg_dxil_from_spirv(void *scratch, const uint32_t *words, unsigned count,
      const spvg_spec *specs, unsigned n_specs, unsigned flags, dx_blob *out);

/* For the tests: the line of spvg_dxil.c that refused the last module
 * given @scratch, and the SPIR-V opcode it was at (0: none). */
int spvg_refused_at(const void *scratch, unsigned *opcode);

#ifdef __cplusplus
}
#endif

#endif
