#ifndef SPVG_DXIL_H
#define SPVG_DXIL_H

/* SPIR-V as a compiler writes it (glslang, through spirv-opt), translated
 * to a D3D12 DXIL container: what parallel-RDP's compute shaders are. No
 * HLSL and no compiler: dxil_writer.c writes the container. C89.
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
 * (t), a storage image a UAV (u). The push constant block is cbuffer b0
 * of space SPVG_PUSH_SPACE. */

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

/* 0 on success, the container in @out (grown as needed, kept for reuse).
 * @specs: the specialization constants that do not keep their defaults. */
int spvg_dxil_from_spirv(void *scratch, const uint32_t *words, unsigned count,
      const spvg_spec *specs, unsigned n_specs, dx_blob *out);

/* For the tests: the line of spvg_dxil.c that refused the last module
 * given @scratch, and the SPIR-V opcode it was at (0: none). */
int spvg_refused_at(const void *scratch, unsigned *opcode);

#ifdef __cplusplus
}
#endif

#endif
