#ifndef MTL_RENDERER_H
#define MTL_RENDERER_H

/* The vkr_* renderer (vk_renderer.h) on the frontend's Metal device and
 * command queue. C89. */

#include "../VulkanContext/vk_renderer.h"

#ifdef __cplusplus
extern "C" {
#endif

struct retro_hw_render_interface_metal;

/* The frontend's device and queue (interface version 1), on macOS 10.11,
 * iOS 9 and tvOS 9 or later. NULL where there is no memory for the renderer
 * or the device does not take its shaders. The N64's depth compare,
 * interlock and the names of draws (vkr_writer) are not offered. The states
 * an earlier session drew with lent, @cache_size bytes at @cache, for the
 * call (NULL, 0: none); another API's are none. vkr_destroy_taking_cache
 * hands them back. */
vkr_renderer *vkr_create_metal(const struct retro_hw_render_interface_metal *metal,
      const vkr_shader_config *cfg, const void *cache, size_t cache_size);

#ifdef __cplusplus
}
#endif

#endif
