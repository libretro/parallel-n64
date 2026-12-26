/* ParaLLEl on a frontend whose video driver is Metal: parallel-RDP as it
 * is, its Vulkan calls answered by the frontend's Metal device
 * (parallel-rdp/metal/vk_on_metal.c), and its frame handed to the frontend
 * as a Metal texture. parallel.c is given a Vulkan render interface whose
 * functions are this file's, as parallel_d3d12.c does it. C89. */

#if defined(HAVE_RDP_METAL)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <libretro.h>
#include <libretro_metal.h>

#include "parallel.h"
#include "parallel_metal.h"
#include "rdp_pipeline_files.h"
#include "parallel-rdp/metal/vk_on_metal.h"

static const struct retro_hw_render_interface_metal *pmtl_frontend;
static vkmtl_handles pmtl_handles;
static struct retro_hw_render_interface_vulkan pmtl_interface;
static bool pmtl_open;
/* the frame parallel.c handed over, until its commands are all committed */
static VkImage pmtl_frame;
static bool pmtl_frame_pending;

static void pmtl_set_image(void *handle, const struct retro_vulkan_image *image, uint32_t num_semaphores,
      const VkSemaphore *semaphores, uint32_t src_queue_family)
{
   (void)handle;
   (void)num_semaphores;
   (void)semaphores;
   (void)src_queue_family;
   pmtl_frame = image->create_info.image;
   pmtl_frame_pending = true;
}

static uint32_t pmtl_get_sync_index(void *handle)
{
   (void)handle;
   return pmtl_frontend->get_sync_index(pmtl_frontend->handle);
}

static uint32_t pmtl_get_sync_index_mask(void *handle)
{
   (void)handle;
   return pmtl_frontend->get_sync_index_mask(pmtl_frontend->handle);
}

static void pmtl_wait_sync_index(void *handle)
{
   (void)handle;
   pmtl_frontend->wait_sync_index(pmtl_frontend->handle);
}

static void pmtl_set_command_buffers(void *handle, uint32_t count, const VkCommandBuffer *buffers)
{
   (void)handle;
   (void)count;
   (void)buffers;
}

static void pmtl_queue_nothing(void *handle)
{
   /* (a Metal queue takes command buffers from any thread) */
   (void)handle;
}

static void pmtl_set_signal_semaphore(void *handle, VkSemaphore semaphore)
{
   (void)handle;
   (void)semaphore;
}

/* After the frame's last submit: the frontend's own command buffers come
 * behind it on the same queue, and Metal has them wait for the texture. */
static void pmtl_after_frame(void)
{
   if (!pmtl_frame_pending)
      return;
   pmtl_frame_pending = false;
   pmtl_frontend->set_texture(pmtl_frontend->handle, vkmtl_image_texture(pmtl_frame));
}

static void pmtl_close(void)
{
   PFN_vkDestroyDevice destroy;
   if (!pmtl_open)
      return;
   /* tools/ci: what the session's pipelines were made from */
   if (getenv("PARALLEL_RDP_TEST_PIPELINE_COUNTS"))
   {
      unsigned counts[3];
      vkmtl_pipeline_counts(pmtl_handles.device, counts);
      printf("pipelines on Metal: %u shaders translated, %u pipelines made, %u shaders out of the pipeline cache\n",
            counts[0], counts[1], counts[2]);
      fflush(stdout);
   }
   destroy = (PFN_vkDestroyDevice)vkmtl_get_instance_proc_addr(pmtl_handles.instance, "vkDestroyDevice");
   destroy(pmtl_handles.device, NULL);
   pmtl_open = false;
}

bool parallel_metal_init(const struct retro_hw_render_interface_metal *metal)
{
   static const VkPhysicalDeviceFeatures no_features;
   struct retro_vulkan_context context;

   if (!metal || !metal->device || !metal->command_queue)
      return false;
   pmtl_frontend = metal;
   pmtl_frame_pending = false;
   if (!pmtl_open && !vkmtl_open(metal->device, metal->command_queue, &pmtl_handles))
      return false;
   pmtl_open = true;
   memset(&context, 0, sizeof(context));
   if (!parallel_create_device(&context, pmtl_handles.instance, pmtl_handles.gpu, VK_NULL_HANDLE,
            vkmtl_get_instance_proc_addr, NULL, 0, NULL, 0, &no_features))
      return false;

   memset(&pmtl_interface, 0, sizeof(pmtl_interface));
   pmtl_interface.interface_type = RETRO_HW_RENDER_INTERFACE_VULKAN;
   pmtl_interface.interface_version = RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION;
   pmtl_interface.handle = &pmtl_interface;
   pmtl_interface.instance = pmtl_handles.instance;
   pmtl_interface.gpu = pmtl_handles.gpu;
   pmtl_interface.device = pmtl_handles.device;
   pmtl_interface.get_instance_proc_addr = vkmtl_get_instance_proc_addr;
   pmtl_interface.get_device_proc_addr = (PFN_vkGetDeviceProcAddr)vkmtl_get_instance_proc_addr(pmtl_handles.instance,
         "vkGetDeviceProcAddr");
   pmtl_interface.queue = pmtl_handles.queue;
   pmtl_interface.queue_index = pmtl_handles.queue_family;
   pmtl_interface.set_image = pmtl_set_image;
   pmtl_interface.get_sync_index = pmtl_get_sync_index;
   pmtl_interface.get_sync_index_mask = pmtl_get_sync_index_mask;
   pmtl_interface.set_command_buffers = pmtl_set_command_buffers;
   pmtl_interface.wait_sync_index = pmtl_wait_sync_index;
   pmtl_interface.lock_queue = pmtl_queue_nothing;
   pmtl_interface.unlock_queue = pmtl_queue_nothing;
   pmtl_interface.set_signal_semaphore = pmtl_set_signal_semaphore;
   parallel_set_after_frame(pmtl_after_frame);
   parallel_set_pipeline_file(RDP_PIPELINE_FILE_METAL);
   return parallel_init(&pmtl_interface);
}

void parallel_metal_deinit(void)
{
   parallel_set_after_frame(NULL);
   /* the frontend lets go of the frame before its texture is */
   if (pmtl_frontend && pmtl_open)
      pmtl_frontend->set_texture(pmtl_frontend->handle, NULL);
   parallel_deinit();
   parallel_set_pipeline_file(NULL);
   pmtl_frame_pending = false;
   pmtl_close();
}

#else
typedef int parallel_metal_not_here;
#endif
