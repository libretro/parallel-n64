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
 * Not here: a depth image cleared outside a render pass (the renderer
 * clears none), timeline semaphores and push descriptors. The device reports two extensions,
 * VK_EXT_pipeline_creation_cache_control and, with ID3D12Device3,
 * VK_EXT_external_memory_host, so the renderer takes the paths that need
 * none of the others.
 *
 * Imported host memory is a heap opened where the memory is
 * (OpenExistingHeapFromAddress), and the buffer bound to it a
 * cross-adapter buffer placed at its start: the GPU reads and writes the
 * host's memory itself. D3D12 opens a whole VirtualAlloc allocation, by
 * its first byte, and nothing else: memory that is not one is refused
 * (VK_ERROR_INVALID_EXTERNAL_HANDLE), which the renderer answers with a
 * buffer of its own and copies.
 *
 * The pipeline cache is kept between sessions: its data holds the
 * shaders as DXIL and an ID3D12PipelineLibrary of the pipelines, and a
 * session given it translates and compiles only what is new. The data
 * given to vkCreatePipelineCache is lent until vkDestroyPipelineCache,
 * which Vulkan does not ask; vkGetPipelineCacheData gives 0 bytes when
 * there is nothing to add to it.
 *
 * vkCmdBlitImage, which D3D12 has no call for, is drawn: a triangle over
 * the destination's rectangle that samples the source's, with shaders
 * of its own (blit.vert, blit.frag, as SPIR-V in vk_on_d3d12_shaders.h
 * and translated like any other). An image that can be copied to can
 * therefore be drawn to. Colour images of one layer as the source.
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
 *  - A fence is a value of the device's one ID3D12Fence.
 *  - A VkImage is a committed resource (its "memory" is a place in a
 *    block that holds nothing), made typeless where its views differ. Its
 *    layout is a resource state, moved from the state it is in by image
 *    barriers and by a render pass where it begins and ends; the state is
 *    kept with the image, images being recorded on one thread in the
 *    order their lists run.
 *  - A graphics pipeline is a pipeline state for its render pass's
 *    formats; a vertex attribute at location L is TEXCOORD L. */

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

/* An image's resource, for the frontend to read the frame from. */
struct ID3D12Resource;
struct ID3D12Fence;
struct ID3D12Resource *vkd12_image_resource(VkImage image);

/* An image as D3D12 names it, for what else the frontend is handed (a
 * temporal upscaler's inputs): its resource, the DXGI_FORMAT it is drawn
 * to as (a depth image's is its depth format) and the
 * D3D12_RESOURCE_STATES everything recorded so far leaves it in. */
void vkd12_image_describe(VkImage image, struct ID3D12Resource **resource, unsigned *format, unsigned *state);

/* Leaves @image in @state (a D3D12_RESOURCE_STATES) once everything
 * submitted so far has run, and, with @fence, signals the device's fence
 * after that: the value it will have reached then in @value. For the
 * frame as it is handed to the frontend, after the last submit. */
int vkd12_hand_over(VkDevice device, VkImage image, unsigned state, struct ID3D12Fence **fence, uint64_t *value);

/* For the tests: how many times a shader was refused or a call was given
 * what it does not do, since the device was opened. */
unsigned vkd12_refusals(VkDevice device);

/* For the tests: the shaders translated, the pipelines compiled and the
 * pipelines that came out of the pipeline cache, since then. */
void vkd12_pipeline_counts(VkDevice device, unsigned counts[3]);

#ifdef __cplusplus
}
#endif

#endif
#endif
