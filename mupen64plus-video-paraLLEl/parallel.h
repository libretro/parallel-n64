#ifndef PARALLEL_H__
#define PARALLEL_H__

#include <granite_vk.h>
#include <libretro.h>
#include <libretro_vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

bool parallel_init(const struct retro_hw_render_interface_vulkan *vulkan);
void parallel_deinit(void);
/* Called on the frame's thread once a frame's image has been handed to
 * the interface and everything that draws it submitted; NULL for none. */
void parallel_set_after_frame(void (*callback)(void));
/* Called for each image a frontend's temporal upscaler is handed, which
 * holds the image's Vulkan names: to put another API's in their place.
 * NULL for none. */
struct retro_hw_upscaler_image;
void parallel_set_upscaler_image_names(void (*callback)(struct retro_hw_upscaler_image *image));
/* The file the pipelines and the pipeline cache are kept in, for the
 * next parallel_init; NULL: the one a Vulkan frontend's device has. */
void parallel_set_pipeline_file(const char *name);
/* Whether the frame is a new one: false where it is, pixel for pixel, the one
 * a temporal upscaler had last, which the frontend is to show again */
bool parallel_frame_is_valid(void);
/* The frame goes to the frontend, which has not hidden it */
void parallel_frame_presented(void);
unsigned parallel_frame_width(void);
unsigned parallel_frame_height(void);
void parallel_begin_frame(void);
void parallel_set_synchronous_rdp(bool enable);
void parallel_set_async_frame_fence(bool enable);

void parallel_set_divot_filter(bool enable);
void parallel_set_gamma_dither(bool enable);
void parallel_set_vi_aa(bool enable);
void parallel_set_vi_scale(bool enable);
void parallel_set_dither_filter(bool enable);
void parallel_set_interlacing(bool enable);

void parallel_set_upscaling(unsigned factor);
void parallel_set_downscaling_steps(unsigned steps);
void parallel_set_native_texture_lod(bool enable);
void parallel_set_native_tex_rect(bool enable);
void parallel_set_super_sampled_read_back(bool enable);
void parallel_set_super_sampled_dither(bool enable);

unsigned parallel_get_upscaling();

void parallel_set_overscan_crop(unsigned pixels);

void parallel_offer_upscaler_interface(const struct retro_hw_render_upscaler_interface *iface);
void parallel_set_upscaler_interface(const struct retro_hw_render_upscaler_interface *iface);
bool parallel_upscaler_active(void);
void parallel_upscaler_reset(void);
/* The frontend shows nothing of the frame run next, as in run-ahead */
void parallel_upscaler_hide(bool hidden);
/* A state was saved, at @state; and one loaded to go on from where the game
 * was: not a reset */
void parallel_upscaler_state_saved(const void *state);
void parallel_upscaler_state_loaded(const void *state);

const VkApplicationInfo *parallel_get_application_info(void);
bool parallel_create_device(struct retro_vulkan_context *context,
      VkInstance instance,
      VkPhysicalDevice gpu,
      VkSurfaceKHR surface,
      PFN_vkGetInstanceProcAddr get_instance_proc_addr,
      const char **required_device_extensions,
      unsigned num_required_device_extensions,
      const char **required_device_layers,
      unsigned num_required_device_layers,
      const VkPhysicalDeviceFeatures *required_features);
bool parallel_create_device2(struct retro_vulkan_context *context,
                             VkInstance instance, VkPhysicalDevice gpu,
                             VkSurfaceKHR surface, PFN_vkGetInstanceProcAddr get_instance_proc_addr,
                             retro_vulkan_create_device_wrapper_t create_device_wrapper, void *opaque);

#ifdef __cplusplus
}
#endif

#endif
