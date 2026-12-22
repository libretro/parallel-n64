/* ParaLLEl on a frontend whose video driver is D3D12: parallel-RDP as it
 * is, its Vulkan calls answered by the frontend's D3D12 device
 * (parallel-rdp/d3d12/vk_on_d3d12.c), and its frame handed to the
 * frontend as a D3D12 texture. parallel.c is given a Vulkan render
 * interface whose functions are this file's. C89. */

#if defined(_WIN32) && defined(HAVE_RDP_D3D12)

#define COBJMACROS
#define CINTERFACE
#include <d3d12.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <libretro.h>
#include <libretro_d3d12.h>

#include "parallel.h"
#include "parallel_d3d12.h"
#include "rdp_pipeline_files.h"
#include "parallel-rdp/d3d12/vk_on_d3d12.h"

static const struct retro_hw_render_interface_d3d12 *pd12_frontend;
static vkd12_handles pd12_handles;
static struct retro_hw_render_interface_vulkan pd12_interface;
static bool pd12_open;
/* the frame parallel.c handed over, until its commands are all submitted */
static VkImage pd12_frame;
static bool pd12_frame_pending;

static bool pd12_fenced(void)
{
   return pd12_frontend->interface_version >= RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2;
}

static void pd12_set_image(void *handle, const struct retro_vulkan_image *image, uint32_t num_semaphores,
      const VkSemaphore *semaphores, uint32_t src_queue_family)
{
   (void)handle;
   (void)num_semaphores;
   (void)semaphores;
   (void)src_queue_family;
   pd12_frame = image->create_info.image;
   pd12_frame_pending = true;
}

static uint32_t pd12_get_sync_index(void *handle)
{
   (void)handle;
   return pd12_fenced() ? pd12_frontend->get_sync_index(pd12_frontend->handle) : 0;
}

static uint32_t pd12_get_sync_index_mask(void *handle)
{
   (void)handle;
   return pd12_fenced() ? pd12_frontend->get_sync_index_mask(pd12_frontend->handle) : 1;
}

static void pd12_wait_sync_index(void *handle)
{
   (void)handle;
   if (pd12_fenced())
      pd12_frontend->wait_sync_index(pd12_frontend->handle);
}

static void pd12_set_command_buffers(void *handle, uint32_t count, const VkCommandBuffer *buffers)
{
   (void)handle;
   (void)count;
   (void)buffers;
}

static void pd12_queue_nothing(void *handle)
{
   /* (the frontend submits on the queue from this thread, or orders its
    * own use of it: D3D12's queue takes lists from any thread) */
   (void)handle;
}

static void pd12_set_signal_semaphore(void *handle, VkSemaphore semaphore)
{
   (void)handle;
   (void)semaphore;
}

/* After the frame's last submit: the image goes to the state the frontend
 * reads it in, and to the frontend. Under version 2 with the fence that
 * says when it is complete, so nothing is copied or waited for. */
static void pd12_after_frame(void)
{
   struct ID3D12Fence *fence = NULL;
   uint64_t value = 0;
   if (!pd12_frame_pending)
      return;
   pd12_frame_pending = false;
   if (!vkd12_hand_over(pd12_handles.device, pd12_frame, (unsigned)pd12_frontend->required_state,
            pd12_fenced() ? &fence : NULL, &value))
      return;
   if (pd12_fenced())
      pd12_frontend->set_texture_fenced(pd12_frontend->handle, (ID3D12Resource*)vkd12_image_resource(pd12_frame),
            DXGI_FORMAT_R8G8B8A8_UNORM, (ID3D12Fence*)fence, value);
   else
      pd12_frontend->set_texture(pd12_frontend->handle, (ID3D12Resource*)vkd12_image_resource(pd12_frame),
            DXGI_FORMAT_R8G8B8A8_UNORM);
}

/* An image the frontend's temporal upscaler is handed, as D3D12 has it:
 * the resource, no view, the DXGI_FORMAT, the state it is in. */
static void pd12_upscaler_image(struct retro_hw_upscaler_image *image)
{
   struct ID3D12Resource *resource = NULL;
   VkImage handle;
   memcpy(&handle, &image->image, sizeof(handle));
   vkd12_image_describe(handle, &resource, &image->format, &image->state);
   image->image = (uint64_t)(uintptr_t)resource;
   image->view = 0;
}

bool parallel_d3d12_init(const struct retro_hw_render_interface_d3d12 *d3d12)
{
   static const VkPhysicalDeviceFeatures no_features;
   struct retro_vulkan_context context;

   if (!d3d12 || !d3d12->device || !d3d12->queue)
      return false;
   pd12_frontend = d3d12;
   pd12_frame_pending = false;
   if (!pd12_open && !vkd12_open((struct ID3D12Device*)d3d12->device, (struct ID3D12CommandQueue*)d3d12->queue,
            &pd12_handles))
      return false;
   pd12_open = true;
   memset(&context, 0, sizeof(context));
   if (!parallel_create_device(&context, pd12_handles.instance, pd12_handles.gpu, VK_NULL_HANDLE,
            vkd12_get_instance_proc_addr, NULL, 0, NULL, 0, &no_features))
      return false;

   memset(&pd12_interface, 0, sizeof(pd12_interface));
   pd12_interface.interface_type = RETRO_HW_RENDER_INTERFACE_VULKAN;
   pd12_interface.interface_version = RETRO_HW_RENDER_INTERFACE_VULKAN_VERSION;
   pd12_interface.handle = &pd12_interface;
   pd12_interface.instance = pd12_handles.instance;
   pd12_interface.gpu = pd12_handles.gpu;
   pd12_interface.device = pd12_handles.device;
   pd12_interface.get_instance_proc_addr = vkd12_get_instance_proc_addr;
   pd12_interface.get_device_proc_addr = (PFN_vkGetDeviceProcAddr)vkd12_get_instance_proc_addr(pd12_handles.instance,
         "vkGetDeviceProcAddr");
   pd12_interface.queue = pd12_handles.queue;
   pd12_interface.queue_index = pd12_handles.queue_family;
   pd12_interface.set_image = pd12_set_image;
   pd12_interface.get_sync_index = pd12_get_sync_index;
   pd12_interface.get_sync_index_mask = pd12_get_sync_index_mask;
   pd12_interface.set_command_buffers = pd12_set_command_buffers;
   pd12_interface.wait_sync_index = pd12_wait_sync_index;
   pd12_interface.lock_queue = pd12_queue_nothing;
   pd12_interface.unlock_queue = pd12_queue_nothing;
   pd12_interface.set_signal_semaphore = pd12_set_signal_semaphore;
   parallel_set_after_frame(pd12_after_frame);
   parallel_set_pipeline_file(RDP_PIPELINE_FILE_D3D12);
   parallel_set_upscaler_image_names(pd12_upscaler_image);
   return parallel_init(&pd12_interface);
}

void parallel_d3d12_deinit(void)
{
   parallel_set_after_frame(NULL);
   parallel_set_pipeline_file(NULL);
   parallel_set_upscaler_image_names(NULL);
   /* the frontend lets go of the frame before its image is destroyed */
   if (pd12_frontend && pd12_open)
   {
      if (pd12_fenced())
         pd12_frontend->set_texture_fenced(pd12_frontend->handle, NULL, DXGI_FORMAT_R8G8B8A8_UNORM, NULL, 0);
   }
   parallel_deinit();
   pd12_frame_pending = false;
   if (pd12_open)
   {
      PFN_vkDestroyDevice destroy = (PFN_vkDestroyDevice)vkd12_get_instance_proc_addr(pd12_handles.instance, "vkDestroyDevice");
      /* tools/ci: what the session's pipelines were made from */
      if (getenv("PARALLEL_RDP_TEST_PIPELINE_COUNTS"))
      {
         unsigned counts[3];
         vkd12_pipeline_counts(pd12_handles.device, counts);
         printf("pipelines on D3D12: %u shaders translated, %u pipelines compiled, %u out of the pipeline cache\n",
               counts[0], counts[1], counts[2]);
         fflush(stdout);
      }
      destroy(pd12_handles.device, NULL);
      pd12_open = false;
   }
}

#else
typedef int parallel_d3d12_not_here;
#endif
