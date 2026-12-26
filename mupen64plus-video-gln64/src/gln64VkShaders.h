/* glN64's shaders on Vulkan, written as SPIR-V (vk_spirv.h). C89.
 *
 * One program does what each of ShaderCombiner.c's GL programs does: the
 * combiner's four stages read their inputs by the indices pushed with each
 * draw; fog and the alpha test are switched by the pushed flags. Its
 * uniforms are the GL programs', in one block, set as GL sets them. The
 * same writer gives each combiner a program of its own, built behind the
 * draws while the shared one draws in its place, the same. */
#ifndef GLN64_VK_SHADERS_H
#define GLN64_VK_SHADERS_H

#include <stdint.h>
#include "vk_spirv.h"
#include "gln64VkValues.h"

#ifdef __cplusplus
extern "C" {
#endif

/* the values that are switches, a bit a component of each vec4: a shader
 * may be written for what they are (vkr_client_desc.known) */
extern const uint8_t gln64_vk_known[GLN64_VK_FLOATS / 4];

/* NULL if it did not fit. Valid until the next call on @m. @zhack:
 * config.zHack's depth for the triangles */
const uint32_t *gln64_vk_vertex(spv_module *m, int zhack, unsigned *count);
/* the shared program, the combiner read from what each draw pushes.
 * @three_point: with the RDP's filter (GLN64_VK_3POINT) */
const uint32_t *gln64_vk_fragment(spv_module *m, int three_point, unsigned *count);
/* a combiner's own (GLN64_VK_KEY words): what the shared one draws with it */
const uint32_t *gln64_vk_fragment_own(spv_module *m, const int *key, unsigned *count);

#ifdef __cplusplus
}
#endif

#endif
