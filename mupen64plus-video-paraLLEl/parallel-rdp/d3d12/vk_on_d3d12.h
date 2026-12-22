#ifndef VK_ON_D3D12_H
#define VK_ON_D3D12_H

/* The Vulkan calls parallel-RDP makes, answered by a D3D12 device: what
 * lets the renderer, and the Vulkan layer under it (parallel-rdp/vulkan),
 * run unchanged on a frontend whose video driver is D3D12. Not a Vulkan
 * driver: the functions vulkan-loader/granite_vk.h lists, with the
 * arguments this renderer gives them, and anything else refused. C89.
 *
 * Shaders stay the SPIR-V the renderer has: a pipeline's are translated
 * to DXIL when it is created (spvg_dxil.c), its specialization constants
 * folded. No HLSL, no shader compiler.
 *
 * So far: memory, buffers and their views, shader modules, descriptor
 * set and pipeline layouts, descriptor pools, sets and update templates,
 * compute pipelines, command buffers (dispatches, copies, fills,
 * barriers), fences and the queue. Images, render passes, graphics
 * pipelines and what the instance and the physical device answer are to
 * come; their functions are not found by name yet.
 *
 * How Vulkan's objects are D3D12's:
 *  - VkDeviceMemory is a heap. Memory type 0 is the device's (a default
 *    heap), type 1 the host's as well (a custom heap the CPU reads and
 *    writes, mapped once through a buffer over all of it); both hold
 *    buffers only, as a heap of resource heap tier 1 must.
 *  - A VkBuffer is a buffer placed in its memory when it is bound.
 *  - A descriptor set is a run of descriptors in one shader-visible heap,
 *    written when the set is updated; binding it sets a root table and
 *    copies nothing. A dynamic uniform buffer is a root descriptor, a
 *    sampler lives in the sampler heap.
 *  - A pipeline layout is a root signature: the push constants (cbuffer
 *    b0 of space 15, as spvg_dxil.c declares them), then each set's
 *    table, sampler table and dynamic uniform buffers. Binding B of set S
 *    is register B of space S.
 *  - A command buffer is a command list with its own allocator, run by
 *    an ExecuteCommandLists call of its own: a buffer is then in the
 *    common state where each list begins, and its states within a list
 *    are tracked in the list.
 *  - A fence is a value of the device's one ID3D12Fence. */

#if defined(_WIN32) && defined(HAVE_RDP_D3D12)

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vk_platform.h>
#include <vulkan/vulkan_core.h>

#ifdef __cplusplus
extern "C" {
#endif

struct ID3D12Device;
struct ID3D12CommandQueue;

typedef struct vkd12_handles
{
   VkInstance instance;
   VkPhysicalDevice gpu;
   VkDevice device;
   VkQueue queue;
   uint32_t queue_family;
} vkd12_handles;

/* The frontend's device and queue as Vulkan handles; false where the
 * device cannot do what is needed. Closed by vkDestroyDevice. */
int vkd12_open(struct ID3D12Device *device, struct ID3D12CommandQueue *queue, vkd12_handles *out);

/* What granite_vk_init_loader takes: every function by its Vulkan name,
 * NULL for one that is not here. */
PFN_vkVoidFunction VKAPI_CALL vkd12_get_instance_proc_addr(VkInstance instance, const char *name);

/* For the tests: how many times a shader was refused or a call was given
 * what it does not do, since the device was opened. */
unsigned vkd12_refusals(VkDevice device);

#ifdef __cplusplus
}
#endif

#endif
#endif
