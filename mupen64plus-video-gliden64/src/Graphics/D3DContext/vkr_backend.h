#ifndef VKR_BACKEND_H
#define VKR_BACKEND_H

/* The backends behind the vkr_* renderer. Each one's renderer and readback
 * structures start with a byte saying which made them (Vulkan's is zero,
 * as its calloc leaves it), for vkr_dispatch.c. C89. */

#include "vk_renderer.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { VKR_BACKEND_VULKAN = 0, VKR_BACKEND_D3D11 = 1, VKR_BACKEND_D3D12 = 2, VKR_BACKEND_D3D9 = 3, VKR_BACKEND_DEKO3D = 4, VKR_BACKEND_METAL = 5 };

struct retro_hw_render_interface_d3d11;
struct retro_hw_render_interface_d3d12;
struct retro_hw_render_interface_d3d9;

/* The frontend's D3D11 device (interface version 1 or 2); NULL where it
 * cannot draw the renderer's shaders. Interlock is not used. */
vkr_renderer *vkr_create_d3d11(const struct retro_hw_render_interface_d3d11 *d3d,
      const vkr_shader_config *cfg);

/* The D3D11 renderer's turn with the frontend's context ends: before the
 * core calls video_refresh and before it returns from retro_run, which
 * libretro_d3d11.h version 2 asks. Nothing where there is none. */
void vkr_d3d11_end_turn(void);

/* The frontend's D3D12 device and queue (interface version 1 or 2); NULL
 * where the device has no shader model 6.0. The cache of an earlier
 * session lent, @cache_size bytes at @cache, for the call (NULL, 0:
 * none): the states it drew with and its pipeline library. One of another
 * GPU, driver or API, or a damaged one, is a miss.
 * vkr_destroy_taking_cache hands it back. */
vkr_renderer *vkr_create_d3d12(const struct retro_hw_render_interface_d3d12 *d3d,
      const vkr_shader_config *cfg, const void *cache, size_t cache_size);

/* The frontend's Direct3D 9 device; NULL where it has no shader model 3
 * or no depth texture that can be read (INTZ). Multisampling is not
 * offered where no depth buffer of it can be resolved, nor beside the
 * N64's depth compare; interlock is not used. */
vkr_renderer *vkr_create_d3d9(const struct retro_hw_render_interface_d3d9 *d3d,
      const vkr_shader_config *cfg);

/* As vkr_d3d11_end_turn, which libretro_d3d9.h asks too. */
void vkr_d3d9_end_turn(void);

#ifdef __cplusplus
}
#endif

#endif
