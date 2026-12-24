#ifndef DK_RENDERER_H
#define DK_RENDERER_H

/* The vkr_* renderer (vk_renderer.h) on the frontend's deko3d device. A
 * build has it instead of the Vulkan one (HAVE_DEKO3D): the Switch has
 * no other device to give, so there is nothing to dispatch between. C89. */

#include "../VulkanContext/vk_renderer.h"

#ifdef __cplusplus
extern "C" {
#endif

struct retro_hw_render_interface_deko3d;

/* Bytes of scratch memory a warp is given at least: what the generic
 * combiners of Rice, Glide64 and glN64 index their inputs in, which are made
 * after the queue that has it (tools/test_maxwell_shaders.c holds them to
 * it). A shader that needs more is refused. */
#define DKR_CLIENT_SCRATCH 20480u

/* The frontend's device (interface version 1). NULL where there is no
 * memory for the renderer. Its device is taken to have deko3d's lower left
 * origin and clip space's y up, as RetroArch makes it: the rows of every
 * image are then GL's, the bottom one first, the window's too, which is why
 * the core asks for bottom_left_origin. Multisampling, interlock and the
 * names of draws (vkr_writer) are not offered. */
vkr_renderer *vkr_create_deko3d(const struct retro_hw_render_interface_deko3d *dk,
      const vkr_shader_config *cfg);

#ifdef __cplusplus
}
#endif

#endif
