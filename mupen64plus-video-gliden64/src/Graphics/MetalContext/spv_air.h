#ifndef SPV_AIR_H
#define SPV_AIR_H

/* The renderer's SPIR-V (vk_spirv.c) as a Metal library with one function
 * (air_writer.h): no Metal source, no compiler. C89.
 *
 * Where each binding goes: the uniform block, the push block and, in a
 * vertex function, the flip, a row whose x the position's y is multiplied
 * by (Metal's clip space has y up, Vulkan's down: it is negated first), are
 * buffers with the indices below, the vertices buffer AIR_BUFFER_VERTICES,
 * which only a vertex descriptor names. A combined image sampler of binding
 * n is texture n - 1 and, where it is sampled, sampler n - 1.
 *
 * A pixel discarded goes on to the end, as Metal lets it, so that its
 * neighbours' derivatives are still what they were.
 *
 * The storage images of VKR_BIND_DEPTH_Z and VKR_BIND_DEPTH_DZ, which the N64
 * depth compare reads and writes, are colour attachments 1 and 2: read, each
 * is what its pixel has, and written, it is a result, which where the shader
 * does not write it is what was there. The pixel is the one drawn and no
 * other: the coordinates given are not looked at. Interlock is refused, as
 * Metal keeps the order by itself, and any other storage image. */

#include "air_writer.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { AIR_BUFFER_VERTICES = 0, AIR_BUFFER_VALUES, AIR_BUFFER_PUSH, AIR_BUFFER_FLIP };

/* 0 on success, the library in @out (grown as needed, kept for reuse).
 * scratch: air_scratch_size() bytes, kept between calls. @system: AIR_MACOS
 * or AIR_IOS, or a later one of theirs. */
size_t air_scratch_size(void);
int air_from_spirv(void *scratch, const uint32_t *spv, unsigned words, int system, air_blob *out);

/* For the tests: the line of spv_air.c that refused the last shader given
 * @scratch, or minus the line of spv_parse.c; 0 for neither. */
int air_refused_at(const void *scratch);

#ifdef __cplusplus
}
#endif

#endif
