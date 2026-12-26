#ifndef VK_ON_METAL_H
#define VK_ON_METAL_H

/* The Vulkan calls parallel-RDP makes, answered by a Metal device: what
 * lets the renderer, and the Vulkan layer under it (parallel-rdp/vulkan),
 * run unchanged on a frontend whose video driver is Metal. Not a Vulkan
 * driver: the functions vulkan-loader/granite_vk.h lists, with the
 * arguments this renderer gives them, and anything else refused.
 * d3d12/vk_on_d3d12.h is the same for D3D12. C89: Metal's objects are sent
 * their messages through the Objective-C runtime.
 *
 * Shaders stay the SPIR-V the renderer has: a pipeline's are translated to
 * Metal libraries of AIR when it is created (spvg_air.c), its
 * specialization constants folded. No Metal source, no shader compiler.
 *
 * It needs Metal 1.1: macOS 10.11, iOS 9, tvOS 9. What later systems have
 * is used only where the device answers to it. A GPU that dispatches
 * nothing indirectly (Apple's A7 and A8) says so in
 * limits.maxDrawIndirectCount, and the renderer draws there with the one
 * shader that needs none of that.
 *
 * Not here: depth images cleared outside a render pass, timeline
 * semaphores, push descriptors, stencil and arrays of descriptors. The
 * device reports one extension, VK_EXT_external_memory_host.
 *
 * How Vulkan's objects are Metal's:
 *  - VkDeviceMemory is one MTLBuffer. Memory type 0 is the device's alone
 *    (private), type 1 the host's as well (shared, and mapped for as long
 *    as it lives); imported host memory is a buffer over those very pages.
 *    Type 2 is images', and holds nothing.
 *  - A VkBuffer is a place in its memory's MTLBuffer.
 *  - A VkImage is an MTLTexture of its own, its view another where it
 *    shows something else than the whole. Layouts are nothing here.
 *  - A descriptor set is a table in memory of what is bound; a draw or a
 *    dispatch sets what its shader reads and what changed. A shader has
 *    its own numbering of places (spvg_air_info).
 *  - A command buffer is an MTLCommandBuffer, made where recording begins.
 *    Passes, dispatches and copies are encoders of it, ended where the
 *    next is of another kind. Metal orders what one encoder writes and
 *    another reads. Within one of dispatches the system's oldest kind runs
 *    them one after another; where there is the other (macOS 10.14, iOS
 *    12) they run side by side up to a pipeline barrier, as on Vulkan.
 *  - A fence is the command buffers it was submitted behind.
 *
 * The pipeline cache is the shaders as AIR, with what each takes: a session
 * given it translates only what is new. (The system itself keeps what it
 * compiles from them.) The data is lent until vkDestroyPipelineCache. */

#if defined(HAVE_RDP_METAL)

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vk_platform.h>
#include <vulkan/vulkan_core.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct vkmtl_handles
{
   VkInstance instance;
   VkPhysicalDevice gpu;
   VkDevice device;
   VkQueue queue;
   uint32_t queue_family;
} vkmtl_handles;

/* The frontend's id<MTLDevice> and id<MTLCommandQueue> as Vulkan handles; 0
 * where that is not to be had. Closed by vkDestroyDevice. */
int vkmtl_open(void *device, void *queue, vkmtl_handles *out);

/* What granite_vk_init_loader takes: every function by its Vulkan name,
 * NULL for one that is not here. */
PFN_vkVoidFunction VKAPI_CALL vkmtl_get_instance_proc_addr(VkInstance instance, const char *name);

/* An image's id<MTLTexture>, for the frontend to read the frame from. */
void *vkmtl_image_texture(VkImage image);

/* For the tests: how many times a shader was refused or a call was given
 * what it does not do, since the device was opened. */
unsigned vkmtl_refusals(VkDevice device);

/* For the tests: the shaders translated, the pipelines made and the shaders
 * that came out of the pipeline cache, since then. */
void vkmtl_pipeline_counts(VkDevice device, unsigned counts[3]);

#ifdef __cplusplus
}
#endif

#endif
#endif
