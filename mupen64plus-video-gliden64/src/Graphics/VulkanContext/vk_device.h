#ifndef VK_DEVICE_H
#define VK_DEVICE_H

/* The device GLideN64's Vulkan backend needs, asked of the frontend through
 * context negotiation. C89. */

#define VK_NO_PROTOTYPES
#include <boolean.h>
#include <vulkan/vulkan.h>
#include <libretro_vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

const VkApplicationInfo *gliden64_vulkan_get_application_info(void);

bool gliden64_vulkan_create_device(struct retro_vulkan_context *context,
      VkInstance instance, VkPhysicalDevice gpu, VkSurfaceKHR surface,
      PFN_vkGetInstanceProcAddr get_instance_proc_addr,
      const char **required_device_extensions, unsigned num_required_device_extensions,
      const char **required_device_layers, unsigned num_required_device_layers,
      const VkPhysicalDeviceFeatures *required_features);

bool gliden64_vulkan_create_device2(struct retro_vulkan_context *context,
      VkInstance instance, VkPhysicalDevice gpu, VkSurfaceKHR surface,
      PFN_vkGetInstanceProcAddr get_instance_proc_addr,
      retro_vulkan_create_device_wrapper_t create_device_wrapper, void *opaque);

/* Set by the frontend glue at each context_reset. */
void gliden64_vulkan_set_interface(const struct retro_hw_render_interface_vulkan *vk);
const struct retro_hw_render_interface_vulkan *gliden64_vulkan_interface(void);

/* The frontend's D3D11 device, set instead of the Vulkan one at each
 * context_reset when the content runs on D3D11; NULL otherwise. */
struct retro_hw_render_interface_d3d11;
void gliden64_d3d11_set_interface(const struct retro_hw_render_interface_d3d11 *d3d);
/* Or its D3D12 device and queue */
struct retro_hw_render_interface_d3d12;
void gliden64_d3d12_set_interface(const struct retro_hw_render_interface_d3d12 *d3d);
/* Or its Direct3D 9 device */
struct retro_hw_render_interface_d3d9;
void gliden64_d3d9_set_interface(const struct retro_hw_render_interface_d3d9 *d3d);

/* Or its deko3d device, in a build that draws with that (HAVE_DEKO3D), and
 * with Vulkan too only where it says so (HAVE_DEKO3D_VULKAN) */
struct retro_hw_render_interface_deko3d;
void gliden64_deko3d_set_interface(const struct retro_hw_render_interface_deko3d *dk);
/* and whether the frontend has the deko3d library to draw with */
int gliden64_deko3d_have_library(void);
/* Or its Metal device and queue, in a build that draws with that too
 * (HAVE_VKR_METAL) */
struct retro_hw_render_interface_metal;
void gliden64_metal_set_interface(const struct retro_hw_render_interface_metal *metal);

/* The vkr_* renderer on the frontend's device, whichever API it is: its
 * pipeline cache of an earlier session lent, as vkr_create_lent takes it
 * (D3D12's is a pipeline library; D3D11 and D3D9 drivers keep their own). One made
 * by another API is a miss. */
struct vkr_renderer;
struct vkr_shader_config;
struct vkr_renderer *gliden64_renderer_create(const struct vkr_shader_config *cfg,
      const void *cache, size_t cache_size);

/* The frontend has given a device, of any of these APIs */
int gliden64_renderer_has_device(void);

/* Before video_refresh and before retro_run returns: a D3D renderer gives
 * the frontend's context back. Nothing on Vulkan. */
void gliden64_renderer_end_turn(void);

/* Nonzero when this is the backend the content runs on. */
void gliden64_vulkan_enable(int on);
int  gliden64_vulkan_enabled(void);

/* The negotiated device has pixel interlock. */
int  gliden64_vulkan_has_interlock(void);

/* The negotiated device has blending and depth clamp as dynamic state. */
int  gliden64_vulkan_has_dynamic_blend(void);
int  gliden64_vulkan_has_store_none(void);
/* two colour targets blended each its own way */
int  gliden64_vulkan_has_independent_blend(void);
int  gliden64_vulkan_has_depth_resolve(void);

/* ---- the frontend's temporal upscaler
 * (RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE): vk_upscaler.c ---- */
struct retro_hw_render_upscaler_interface;

/* The frontend's upscaler, NULL for none: after each context_reset. */
void gliden64_upscaler_set_interface(const struct retro_hw_render_upscaler_interface *iface);
/* Once a frame, before it runs: asks the upscaler what it wants. True
 * while frames are drawn for it. */
bool gliden64_upscaler_poll(void);
bool gliden64_upscaler_active(void);
/* The frontend has one for this context, whether or not it is on */
bool gliden64_upscaler_offered(void);
/* Nothing of the frames before applies to the next: a reset, a state load */
void gliden64_upscaler_reset(void);
/* The frontend shows nothing of the frame run next, as in run-ahead */
void gliden64_upscaler_hide(bool hidden);
/* A state was saved, at @state; and one loaded to go on from where the game
 * was: not a reset */
void gliden64_upscaler_state_saved(const void *state);
void gliden64_upscaler_state_loaded(const void *state);
/* Content closed */
void gliden64_upscaler_close(void);

#ifdef __cplusplus
}
#endif

#endif
