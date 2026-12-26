/* The Vulkan calls parallel-RDP makes, on a D3D12 device (vk_on_d3d12.h).
 * C89. */

#if defined(_WIN32) && defined(HAVE_RDP_D3D12)

#define COBJMACROS
#define CINTERFACE
#include <d3d12.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>

#include "vk_on_d3d12.h"
#include "vk_on_d3d12_shaders.h"
#include "spvg_dxil.h"

/* ---- capacity: fixed when the device is opened ---- */
#define VKD12_HEAP_DESCRIPTORS   (1u << 18) /* the shader-visible heap: every set's descriptors */
#define VKD12_MAX_FREE_RUNS      256
#define VKD12_MAX_BINDINGS       32         /* a set's (GRANITE_NUM_BINDINGS) */
#define VKD12_MAX_SETS           4
#define VKD12_MAX_DYNAMIC        8          /* a set's dynamic uniform buffers */
#define VKD12_MAX_PUSH_BYTES     128
#define VKD12_TRACKED_BUFFERS    1024       /* a command list's, a power of two */
#define VKD12_FILL_PATTERNS      4
#define VKD12_FILL_BYTES         (1u << 20)
#define VKD12_PLACEMENT          65536u     /* where D3D12 places a buffer in a heap */
#define VKD12_TARGET_VIEWS       1024       /* render target views, and as many depth views */
#define VKD12_SAMPLER_DESCRIPTORS 2048      /* a sampler heap's most */
#define VKD12_SAMPLER_RUNS       128        /* different sets of samplers a set binds */
#define VKD12_MAX_SET_SAMPLERS   8
#define VKD12_MAX_ATTACHMENTS    9          /* a render pass's: eight colours and a depth */
#define VKD12_MAX_VERTEX_BUFFERS 4
#define VKD12_CACHE_NEW          8192       /* pipelines a session adds to the pipeline cache */
#define VKD12_CACHE_MAX_BYTES    (128u << 20) /* past this the cache starts over */
#define VKD12_BLIT_PIPELINES      8          /* target formats and filters blits are drawn with */
#define VKD12_BLIT_VIEWS         64         /* blits whose lists have not run yet */
#define VKD12_CACHE_LIBRARIES    2          /* threads that load one pipeline of the cache's at once */

/* (an image is a committed resource: its memory type has no heap, and a
 * block of it costs nothing) */
enum { VKD12_MEMORY_DEVICE = 0, VKD12_MEMORY_HOST = 1, VKD12_MEMORY_IMAGES = 2, VKD12_MEMORY_TYPES = 3 };

/* Methods that return a structure, which C callers of some headers get
 * wrong, called by their place in the interface. */
typedef void (*vkd12_method)(void);
#define VKD12_METHOD(obj, slot) ((vkd12_method)(*(FARPROC**)(obj))[slot])
typedef D3D12_CPU_DESCRIPTOR_HANDLE *(STDMETHODCALLTYPE *vkd12_cpu_start_fn)(ID3D12DescriptorHeap*, D3D12_CPU_DESCRIPTOR_HANDLE*);
typedef D3D12_GPU_DESCRIPTOR_HANDLE *(STDMETHODCALLTYPE *vkd12_gpu_start_fn)(ID3D12DescriptorHeap*, D3D12_GPU_DESCRIPTOR_HANDLE*);
typedef D3D12_HEAP_DESC *(STDMETHODCALLTYPE *vkd12_heap_desc_fn)(ID3D12Heap*, D3D12_HEAP_DESC*);
#define VKD12_SLOT_HEAP_DESC          8  /* ID3D12Heap::GetDesc */
/* ID3D12Device3, which not every header has */
typedef HRESULT (STDMETHODCALLTYPE *vkd12_open_heap_fn)(IUnknown*, const void*, REFIID, void**);
#define VKD12_SLOT_DEVICE3_OPEN_HEAP  48 /* ID3D12Device3::OpenExistingHeapFromAddress */

static const GUID vkd12_iid_resource = { 0x696442be, 0xa72e, 0x4059, { 0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad } };
static const GUID vkd12_iid_heap = { 0x6b3b2502, 0x6e51, 0x45b3, { 0x90, 0xee, 0x98, 0x84, 0x26, 0x5e, 0x8d, 0xf3 } };
static const GUID vkd12_iid_descriptor_heap = { 0x8efb471d, 0x616c, 0x4f49, { 0x90, 0xf7, 0x12, 0x7b, 0xb7, 0x63, 0xfa, 0x51 } };
static const GUID vkd12_iid_list = { 0x5b160d0f, 0xac1b, 0x4185, { 0x8b, 0xa8, 0xb3, 0xae, 0x42, 0xa5, 0xa4, 0x55 } };
static const GUID vkd12_iid_root_signature = { 0xc54a6b66, 0x72df, 0x4ee8, { 0x8b, 0xe5, 0xa9, 0x46, 0xa1, 0x42, 0x92, 0x14 } };
static const GUID vkd12_iid_pipeline_state = { 0x765a30f3, 0xf624, 0x4c6f, { 0xa8, 0x28, 0xac, 0xe9, 0x48, 0x62, 0x24, 0x45 } };
static const GUID vkd12_iid_fence = { 0x0a753dcf, 0xc4d8, 0x4b91, { 0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76 } };
static const GUID vkd12_iid_allocator = { 0x6102dee4, 0xaf59, 0x4b09, { 0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24 } };
static const GUID vkd12_iid_device1 = { 0x77acce80, 0x638e, 0x4e65, { 0x88, 0x95, 0xc1, 0xf2, 0x33, 0x86, 0x86, 0x3e } };
static const GUID vkd12_iid_device3 = { 0x81dadc15, 0x2bad, 0x4392, { 0x93, 0xc5, 0x10, 0x13, 0x45, 0xc4, 0xaa, 0x98 } };
static const GUID vkd12_iid_pipeline_library = { 0xc64226a8, 0x9201, 0x46af, { 0xb4, 0xcc, 0x53, 0xfb, 0x9f, 0xf7, 0x41, 0x4f } };
static const GUID vkd12_iid_signature = { 0xc36a797c, 0xec80, 0x4f0a, { 0x89, 0x85, 0xa7, 0xb2, 0x47, 0x50, 0x82, 0xd1 } };

/* ---- the objects ---- */

typedef struct vkd12_device vkd12_device;

typedef struct vkd12_memory
{
   ID3D12Heap *heap;
   ID3D12Resource *whole;  /* host memory: a buffer over all of it, to map it through */
   uint8_t *mapped;
   UINT64 size;
   unsigned type;
   int imported;           /* the host's own, opened as a heap: mapped is where it is */
} vkd12_memory;

typedef struct vkd12_buffer
{
   ID3D12Resource *res;
   UINT64 va;
   UINT64 size;            /* as Vulkan was told */
   UINT64 width;           /* the D3D12 buffer's: whole 256 bytes */
   VkBufferUsageFlags usage;
} vkd12_buffer;

typedef struct vkd12_buffer_view
{
   vkd12_buffer *buffer;
   DXGI_FORMAT format;
   unsigned texel_bytes;
   UINT64 offset, range;
} vkd12_buffer_view;

typedef struct vkd12_image
{
   ID3D12Resource *res;
   VkFormat format;
   DXGI_FORMAT made_as;    /* the resource's format: typeless where its views differ */
   uint32_t width, height, layers, levels;
   VkImageUsageFlags usage;
   int is_depth;
   /* The state it is in after everything recorded so far has run: images
    * are recorded on one thread, in the order their lists are submitted. */
   D3D12_RESOURCE_STATES state;
} vkd12_image;

typedef struct vkd12_image_view
{
   vkd12_image *image;
   DXGI_FORMAT format;     /* as a shader reads it */
   DXGI_FORMAT target_format; /* as it is drawn to */
   int is_array;
   uint32_t base_level, levels, base_layer, layers;
   int target;             /* its render target or depth view, or -1 */
} vkd12_image_view;

typedef struct vkd12_sampler
{
   D3D12_SAMPLER_DESC desc;
} vkd12_sampler;

typedef struct vkd12_render_pass
{
   struct { VkFormat format; uint8_t clear; VkImageLayout final_layout; } attachments[VKD12_MAX_ATTACHMENTS];
   unsigned count, color_count;
   uint8_t color[VKD12_MAX_ATTACHMENTS];
   int depth;              /* its attachment, or -1 */
} vkd12_render_pass;

typedef struct vkd12_framebuffer
{
   vkd12_image_view *views[VKD12_MAX_ATTACHMENTS];
   unsigned count;
} vkd12_framebuffer;

/* where a binding's descriptors are */
enum { VKD12_AT_NONE = 0, VKD12_AT_TABLE, VKD12_AT_DYNAMIC, VKD12_AT_SAMPLERS };

typedef struct vkd12_set_binding
{
   uint8_t  type;          /* VkDescriptorType */
   uint8_t  count;
   uint8_t  at;
   uint8_t  in_sampler_table; /* a combined image sampler's sampler as well */
   uint16_t slot;          /* its first descriptor in the table, or which dynamic buffer */
   uint16_t sampler_slot;
   const vkd12_sampler *immutable; /* the layout's own sampler */
} vkd12_set_binding;

typedef struct vkd12_set_layout
{
   vkd12_set_binding bindings[VKD12_MAX_BINDINGS];
   uint16_t table_count, dynamic_count, sampler_count;
} vkd12_set_layout;

typedef struct vkd12_pipeline_layout
{
   ID3D12RootSignature *root;
   vkd12_set_layout sets[VKD12_MAX_SETS];
   unsigned set_count;
   unsigned push_words;
   int8_t param_push;
   int8_t param_table[VKD12_MAX_SETS];
   int8_t param_samplers[VKD12_MAX_SETS];
   int8_t param_dynamic[VKD12_MAX_SETS][VKD12_MAX_DYNAMIC];
   uint64_t key;           /* of the root signature, for the pipeline cache */
} vkd12_pipeline_layout;

typedef struct vkd12_shader_module
{
   uint32_t *words;
   unsigned count;
   uint64_t key;           /* of the words */
} vkd12_shader_module;

typedef struct vkd12_pipeline
{
   ID3D12PipelineState *state;
   vkd12_pipeline_layout *layout;
   VkPipelineBindPoint bind_point;
   D3D12_PRIMITIVE_TOPOLOGY topology;
   uint32_t strides[VKD12_MAX_VERTEX_BUFFERS];
} vkd12_pipeline;

/* a buffer a set needs in a state before what reads the set runs */
typedef struct vkd12_set_need
{
   vkd12_buffer *buffer;
   D3D12_RESOURCE_STATES state;
} vkd12_set_need;

typedef struct vkd12_set
{
   const vkd12_set_layout *layout;
   uint32_t base;          /* its first descriptor in the heap */
   struct { vkd12_buffer *buffer; UINT64 offset; } dynamic[VKD12_MAX_DYNAMIC];
   vkd12_set_need needs[VKD12_MAX_BINDINGS];
   const vkd12_sampler *samplers[VKD12_MAX_SET_SAMPLERS];
   int sampler_run;        /* its samplers' place in the sampler heap, or -1 */
   vkd12_set_layout own;   /* (the layout outlives no promise: a copy) */
} vkd12_set;

typedef struct vkd12_pool
{
   vkd12_device *dev;
   uint32_t base, capacity, used;
   vkd12_set *sets;
   unsigned max_sets, n_sets;
} vkd12_pool;

typedef struct vkd12_template
{
   VkDescriptorUpdateTemplateEntry entries[VKD12_MAX_BINDINGS];
   unsigned count;
} vkd12_template;

typedef struct vkd12_command_pool
{
   vkd12_device *dev;
   struct vkd12_command_buffer *buffers; /* all it made */
} vkd12_command_pool;

typedef struct vkd12_command_buffer
{
   vkd12_device *dev;
   vkd12_command_pool *pool;
   struct vkd12_command_buffer *next;
   ID3D12CommandAllocator *allocator;
   ID3D12GraphicsCommandList *list;
   UINT64 executed_value;  /* of the device's fence, once the list as last submitted has executed */
   int free;               /* freed: the pool's to hand out again */
   int open;
   /* what is bound, for graphics [0] and for compute [1] */
   struct
   {
      vkd12_pipeline *pipeline;
      const vkd12_pipeline_layout *root_set; /* the root signature the list has */
      vkd12_set *sets[VKD12_MAX_SETS];
      uint32_t offsets[VKD12_MAX_SETS][VKD12_MAX_DYNAMIC];
      uint32_t dirty_sets;
      int push_dirty, pipeline_dirty;
   } bound[2];
   uint32_t push[VKD12_MAX_PUSH_BYTES / 4];
   struct { vkd12_buffer *buffer; UINT64 offset; } vertex_buffers[VKD12_MAX_VERTEX_BUFFERS];
   int vertex_dirty;
   const vkd12_render_pass *pass;
   const vkd12_framebuffer *framebuffer;
   /* the state each buffer the list has used is in: common before */
   uint32_t generation;
   struct { vkd12_buffer *buffer; uint32_t generation; D3D12_RESOURCE_STATES state; } tracked[VKD12_TRACKED_BUFFERS];
} vkd12_command_buffer;

typedef struct vkd12_fence
{
   UINT64 value;           /* of the device's fence; 0: not submitted */
   int signaled;           /* created signaled, or seen to have passed */
   HANDLE event;
} vkd12_fence;

struct vkd12_device
{
   ID3D12Device *dev;
   IUnknown *dev3;         /* ID3D12Device3; NULL: no memory of the host's is imported */
   ID3D12CommandQueue *queue;
   ID3D12Fence *fence;
   UINT64 submitted;
   HANDLE idle_event;
   ID3D12DescriptorHeap *heap;
   SIZE_T heap_cpu;
   UINT64 heap_gpu;
   UINT heap_step;
   uint32_t heap_used;
   struct { uint32_t base, count; } free_runs[VKD12_MAX_FREE_RUNS];
   unsigned n_free_runs;
   ID3D12CommandSignature *dispatch_signature;
   struct { ID3D12Resource *res; uint32_t value; } fills[VKD12_FILL_PATTERNS];
   unsigned n_fills;
   /* render target views [0] and depth views [1]: one a view, for as long
    * as the view lives */
   struct
   {
      ID3D12DescriptorHeap *heap;
      SIZE_T cpu;
      UINT step;
      uint32_t used, n_free;
      uint16_t free_slots[VKD12_TARGET_VIEWS];
   } targets[2];
   /* the sampler heap: a run of it for each different set of samplers */
   ID3D12DescriptorHeap *sampler_heap;
   SIZE_T sampler_cpu;
   UINT64 sampler_gpu;
   UINT sampler_step;
   uint32_t samplers_used;
   struct { const vkd12_sampler *samplers[VKD12_MAX_SET_SAMPLERS]; uint16_t base, count; } sampler_runs[VKD12_SAMPLER_RUNS];
   unsigned n_sampler_runs;
   /* a list of the device's own, for what is done outside a command buffer */
   ID3D12CommandAllocator *own_allocator;
   UINT64 own_executed_value; /* as a command buffer's */
   ID3D12GraphicsCommandList *own_list;
   int uma;
   char name[64];
   HMODULE d3d12;
   unsigned refusals;
   /* for the tests: shaders translated, pipelines compiled, pipelines
    * out of the pipeline cache */
   retro_atomic_int_t counts[3];
   /* what vkCmdBlitImage is drawn with */
   struct
   {
      vkd12_shader_module vertex, pixel;
      ID3D12RootSignature *root[2];   /* nearest, linear */
      struct { DXGI_FORMAT format; int linear; ID3D12PipelineState *state; } pipelines[VKD12_BLIT_PIPELINES];
      unsigned n_pipelines;
      uint32_t views, next_view;      /* a ring of the heap's descriptors */
      struct vkd12_pipeline_cache *cache; /* the pipeline cache there is, or NULL */
   } blit;
};

#define VKD12_PTR(type, handle) ((type*)(uintptr_t)(handle))
#define VKD12_HANDLE(type, pointer) ((type)(uintptr_t)(pointer))

/* A list begins again. Its allocator may be reset only once the GPU has
 * executed what was recorded from it, which is not when the list was
 * submitted: a reset before that fails under the debug layer and, without
 * it, hands the GPU memory that is being written again. Until the fence
 * says so the list goes on in the allocator's memory after what is there,
 * which D3D12 allows, and nothing is waited for. */
static HRESULT vkd12_list_begin(vkd12_device *d, ID3D12CommandAllocator *allocator, ID3D12GraphicsCommandList *list,
      UINT64 executed_value)
{
   if (ID3D12Fence_GetCompletedValue(d->fence) >= executed_value)
   {
      const HRESULT hr = ID3D12CommandAllocator_Reset(allocator);
      if (FAILED(hr))
         return hr;
   }
   return ID3D12GraphicsCommandList_Reset(list, allocator, NULL);
}

static void vkd12_refuse(vkd12_device *d, const char *what)
{
   if (d)
      d->refusals++;
   fprintf(stderr, "[parallel-RDP on D3D12] %s\n", what);
}

unsigned vkd12_refusals(VkDevice device)
{
   return VKD12_PTR(vkd12_device, device)->refusals;
}

void vkd12_pipeline_counts(VkDevice device, unsigned counts[3])
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   unsigned i;
   for (i = 0; i < 3; i++)
      counts[i] = (unsigned)retro_atomic_load_acquire_int(&d->counts[i]);
}

static void vkd12_release(void *object)
{
   if (object)
      IUnknown_Release((IUnknown*)object);
}

static D3D12_CPU_DESCRIPTOR_HANDLE vkd12_cpu_at(const vkd12_device *d, uint32_t index)
{
   D3D12_CPU_DESCRIPTOR_HANDLE h;
   h.ptr = d->heap_cpu + (SIZE_T)index * d->heap_step;
   return h;
}

/* ---- memory ---- */

static VKAPI_ATTR void VKAPI_CALL vkd12_GetPhysicalDeviceMemoryProperties(VkPhysicalDevice gpu,
      VkPhysicalDeviceMemoryProperties *props)
{
   (void)gpu;
   memset(props, 0, sizeof(*props));
   props->memoryTypeCount = VKD12_MEMORY_TYPES;
   props->memoryTypes[VKD12_MEMORY_DEVICE].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
   props->memoryTypes[VKD12_MEMORY_HOST].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
      | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
   props->memoryTypes[VKD12_MEMORY_HOST].heapIndex = 1;
   props->memoryTypes[VKD12_MEMORY_IMAGES].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
   props->memoryHeapCount = 2;
   props->memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
   props->memoryHeaps[0].size = (VkDeviceSize)1 << 31;
   props->memoryHeaps[1].size = (VkDeviceSize)1 << 31;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_FreeMemory(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks *alloc)
{
   vkd12_memory *m = VKD12_PTR(vkd12_memory, memory);
   (void)device;
   (void)alloc;
   if (!m)
      return;
   if (m->whole)
   {
      if (m->mapped)
         ID3D12Resource_Unmap(m->whole, 0, NULL);
      ID3D12Resource_Release(m->whole);
   }
   vkd12_release(m->heap);
   free(m);
}

static void vkd12_buffer_desc(D3D12_RESOURCE_DESC *desc, UINT64 width, int unordered)
{
   memset(desc, 0, sizeof(*desc));
   desc->Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
   desc->Width = width;
   desc->Height = 1;
   desc->DepthOrArraySize = 1;
   desc->MipLevels = 1;
   desc->SampleDesc.Count = 1;
   desc->Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   desc->Flags = unordered ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
}

/* The host's own memory at @at as a heap, with what is in it. (Opened, it is
 * cleared by vkd3d-proton as a heap it makes is; and what is opened here is
 * the console's memory, the game in it where the renderer is made again.) */
static HRESULT vkd12_open_heap(vkd12_device *d, void *at, ID3D12Heap **heap)
{
   MEMORY_BASIC_INFORMATION info;
   void *kept;
   HRESULT hr;
   if (!VirtualQuery(at, &info, sizeof(info)) || info.BaseAddress != at || info.State != MEM_COMMIT)
      return E_INVALIDARG;
   kept = malloc(info.RegionSize);
   if (!kept)
      return E_OUTOFMEMORY;
   memcpy(kept, at, info.RegionSize);
   hr = ((vkd12_open_heap_fn)VKD12_METHOD(d->dev3, VKD12_SLOT_DEVICE3_OPEN_HEAP))(d->dev3, at, &vkd12_iid_heap,
         (void**)heap);
   if (memcmp(kept, at, info.RegionSize))
      memcpy(at, kept, info.RegionSize);
   free(kept);
   return hr;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_AllocateMemory(VkDevice device, const VkMemoryAllocateInfo *info,
      const VkAllocationCallbacks *alloc, VkDeviceMemory *memory)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   const VkBaseInStructure *next;
   const VkImportMemoryHostPointerInfoEXT *import = NULL;
   vkd12_memory *m;
   D3D12_HEAP_DESC heap;
   (void)alloc;
   if (info->memoryTypeIndex >= VKD12_MEMORY_TYPES)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   for (next = (const VkBaseInStructure*)info->pNext; next; next = next->pNext)
      if (next->sType == VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT)
         import = (const VkImportMemoryHostPointerInfoEXT*)next;
   m = (vkd12_memory*)calloc(1, sizeof(*m));
   if (!m)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   m->type = info->memoryTypeIndex;
   if (import)
   {
      /* The host's own memory as a heap, nothing copied: the GPU reads
       * and writes where the CPU does. D3D12 takes a whole VirtualAlloc
       * allocation, by where it begins, and nothing else; the heap is as
       * large as the allocation. */
      if (m->type != VKD12_MEMORY_HOST || !d->dev3
            || FAILED(vkd12_open_heap(d, import->pHostPointer, &m->heap)))
      {
         free(m);
         return VK_ERROR_INVALID_EXTERNAL_HANDLE;
      }
      ((vkd12_heap_desc_fn)VKD12_METHOD(m->heap, VKD12_SLOT_HEAP_DESC))(m->heap, &heap);
      if (heap.SizeInBytes < info->allocationSize)
      {
         vkd12_FreeMemory(device, VKD12_HANDLE(VkDeviceMemory, m), NULL);
         return VK_ERROR_INVALID_EXTERNAL_HANDLE;
      }
      m->size = heap.SizeInBytes;
      m->mapped = (uint8_t*)import->pHostPointer;
      m->imported = 1;
      *memory = VKD12_HANDLE(VkDeviceMemory, m);
      return VK_SUCCESS;
   }
   m->size = (info->allocationSize + VKD12_PLACEMENT - 1) & ~(UINT64)(VKD12_PLACEMENT - 1);
   if (m->type == VKD12_MEMORY_IMAGES)
   {
      *memory = VKD12_HANDLE(VkDeviceMemory, m);
      return VK_SUCCESS;
   }
   memset(&heap, 0, sizeof(heap));
   heap.SizeInBytes = m->size;
   heap.Alignment = VKD12_PLACEMENT;
   heap.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
   if (m->type == VKD12_MEMORY_HOST)
   {
      /* memory the CPU reads and writes, and the GPU does too */
      heap.Properties.Type = D3D12_HEAP_TYPE_CUSTOM;
      heap.Properties.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_WRITE_BACK;
      heap.Properties.MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
   }
   else
      heap.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
   if (FAILED(ID3D12Device_CreateHeap(d->dev, &heap, &vkd12_iid_heap, (void**)&m->heap)))
   {
      free(m);
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }
   if (m->type == VKD12_MEMORY_HOST)
   {
      D3D12_RESOURCE_DESC desc;
      void *at = NULL;
      vkd12_buffer_desc(&desc, m->size, 0);
      if (FAILED(ID3D12Device_CreatePlacedResource(d->dev, m->heap, 0, &desc, D3D12_RESOURCE_STATE_COMMON, NULL,
                  &vkd12_iid_resource, (void**)&m->whole))
            || FAILED(ID3D12Resource_Map(m->whole, 0, NULL, &at)))
      {
         vkd12_FreeMemory(device, VKD12_HANDLE(VkDeviceMemory, m), NULL);
         return VK_ERROR_OUT_OF_DEVICE_MEMORY;
      }
      m->mapped = (uint8_t*)at;
   }
   *memory = VKD12_HANDLE(VkDeviceMemory, m);
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_MapMemory(VkDevice device, VkDeviceMemory memory, VkDeviceSize offset,
      VkDeviceSize size, VkMemoryMapFlags flags, void **data)
{
   vkd12_memory *m = VKD12_PTR(vkd12_memory, memory);
   (void)device;
   (void)size;
   (void)flags;
   if (!m->mapped)
      return VK_ERROR_MEMORY_MAP_FAILED;
   *data = m->mapped + offset;
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_UnmapMemory(VkDevice device, VkDeviceMemory memory)
{
   /* (mapped for as long as it lives) */
   (void)device;
   (void)memory;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_FlushMappedMemoryRanges(VkDevice device, uint32_t count,
      const VkMappedMemoryRange *ranges)
{
   (void)device;
   (void)count;
   (void)ranges;
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_GetMemoryHostPointerPropertiesEXT(VkDevice device,
      VkExternalMemoryHandleTypeFlagBits type, const void *pointer, VkMemoryHostPointerPropertiesEXT *props)
{
   (void)device;
   (void)pointer;
   if (type != VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT)
      return VK_ERROR_INVALID_EXTERNAL_HANDLE;
   props->memoryTypeBits = 1u << VKD12_MEMORY_HOST;
   return VK_SUCCESS;
}

/* ---- buffers ---- */

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_CreateBuffer(VkDevice device, const VkBufferCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkBuffer *buffer)
{
   vkd12_buffer *b = (vkd12_buffer*)calloc(1, sizeof(*b));
   (void)device;
   (void)alloc;
   if (!b)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   b->size = info->size;
   /* (a constant buffer view is of whole 256 bytes) */
   b->width = (info->size + 255) & ~(UINT64)255;
   b->usage = info->usage;
   *buffer = VKD12_HANDLE(VkBuffer, b);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_DestroyBuffer(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks *alloc)
{
   vkd12_buffer *b = VKD12_PTR(vkd12_buffer, buffer);
   (void)device;
   (void)alloc;
   if (!b)
      return;
   vkd12_release(b->res);
   free(b);
}

static VKAPI_ATTR void VKAPI_CALL vkd12_GetBufferMemoryRequirements2(VkDevice device,
      const VkBufferMemoryRequirementsInfo2 *info, VkMemoryRequirements2 *req)
{
   const vkd12_buffer *b = VKD12_PTR(vkd12_buffer, info->buffer);
   VkBaseOutStructure *next;
   (void)device;
   req->memoryRequirements.size = b->width;
   req->memoryRequirements.alignment = VKD12_PLACEMENT;
   req->memoryRequirements.memoryTypeBits = (1u << VKD12_MEMORY_DEVICE) | (1u << VKD12_MEMORY_HOST);
   for (next = (VkBaseOutStructure*)req->pNext; next; next = next->pNext)
      if (next->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS)
      {
         ((VkMemoryDedicatedRequirements*)next)->prefersDedicatedAllocation = VK_FALSE;
         ((VkMemoryDedicatedRequirements*)next)->requiresDedicatedAllocation = VK_FALSE;
      }
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_BindBufferMemory(VkDevice device, VkBuffer buffer, VkDeviceMemory memory,
      VkDeviceSize offset)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   vkd12_buffer *b = VKD12_PTR(vkd12_buffer, buffer);
   vkd12_memory *m = VKD12_PTR(vkd12_memory, memory);
   D3D12_RESOURCE_DESC desc;
   vkd12_buffer_desc(&desc, b->width, (b->usage & (VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
               | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT)) != 0);
   /* (a heap opened over the host's memory is a cross-adapter one, and
    * so is what is placed in it) */
   if (m->imported)
      desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER;
   if ((offset & (VKD12_PLACEMENT - 1)) || offset + b->width > m->size
         || FAILED(ID3D12Device_CreatePlacedResource(d->dev, m->heap, offset, &desc, D3D12_RESOURCE_STATE_COMMON, NULL,
               &vkd12_iid_resource, (void**)&b->res)))
   {
      vkd12_refuse(d, "a buffer could not be placed in its memory");
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }
   b->va = ID3D12Resource_GetGPUVirtualAddress(b->res);
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_CreateBufferView(VkDevice device, const VkBufferViewCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkBufferView *view)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   vkd12_buffer_view *v;
   DXGI_FORMAT format;
   unsigned bytes;
   (void)alloc;
   switch (info->format)
   {
      case VK_FORMAT_R8_UINT:        format = DXGI_FORMAT_R8_UINT; bytes = 1; break;
      case VK_FORMAT_R8_SINT:        format = DXGI_FORMAT_R8_SINT; bytes = 1; break;
      case VK_FORMAT_R16_UINT:       format = DXGI_FORMAT_R16_UINT; bytes = 2; break;
      case VK_FORMAT_R16_SINT:       format = DXGI_FORMAT_R16_SINT; bytes = 2; break;
      case VK_FORMAT_R32_UINT:       format = DXGI_FORMAT_R32_UINT; bytes = 4; break;
      case VK_FORMAT_R32_SINT:       format = DXGI_FORMAT_R32_SINT; bytes = 4; break;
      case VK_FORMAT_R8G8B8A8_UINT:  format = DXGI_FORMAT_R8G8B8A8_UINT; bytes = 4; break;
      case VK_FORMAT_R16G16B16A16_UINT: format = DXGI_FORMAT_R16G16B16A16_UINT; bytes = 8; break;
      case VK_FORMAT_R16G16B16A16_SINT: format = DXGI_FORMAT_R16G16B16A16_SINT; bytes = 8; break;
      case VK_FORMAT_R32G32B32A32_SINT: format = DXGI_FORMAT_R32G32B32A32_SINT; bytes = 16; break;
      case VK_FORMAT_R32G32B32A32_UINT: format = DXGI_FORMAT_R32G32B32A32_UINT; bytes = 16; break;
      default:
         vkd12_refuse(d, "a buffer view of a format not known here");
         return VK_ERROR_FORMAT_NOT_SUPPORTED;
   }
   v = (vkd12_buffer_view*)calloc(1, sizeof(*v));
   if (!v)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   v->buffer = VKD12_PTR(vkd12_buffer, info->buffer);
   v->format = format;
   v->texel_bytes = bytes;
   v->offset = info->offset;
   v->range = info->range == VK_WHOLE_SIZE ? v->buffer->size - info->offset : info->range;
   *view = VKD12_HANDLE(VkBufferView, v);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_DestroyBufferView(VkDevice device, VkBufferView view, const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)alloc;
   free(VKD12_PTR(vkd12_buffer_view, view));
}

/* ---- images ---- */

/* A Vulkan format as D3D12 has it: as a shader reads it, as it is drawn
 * to, and what a resource whose views differ is made as. 0: not known. */
static DXGI_FORMAT vkd12_format(VkFormat format, DXGI_FORMAT *target, DXGI_FORMAT *typeless, unsigned *bytes)
{
   DXGI_FORMAT read, draw, made;
   unsigned n = 4;
   switch (format)
   {
      case VK_FORMAT_R8G8B8A8_UNORM: read = draw = DXGI_FORMAT_R8G8B8A8_UNORM; made = DXGI_FORMAT_R8G8B8A8_TYPELESS; break;
      case VK_FORMAT_R8G8B8A8_SRGB:  read = draw = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB; made = DXGI_FORMAT_R8G8B8A8_TYPELESS; break;
      case VK_FORMAT_B8G8R8A8_UNORM: read = draw = DXGI_FORMAT_B8G8R8A8_UNORM; made = DXGI_FORMAT_B8G8R8A8_TYPELESS; break;
      case VK_FORMAT_B8G8R8A8_SRGB:  read = draw = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB; made = DXGI_FORMAT_B8G8R8A8_TYPELESS; break;
      case VK_FORMAT_R8G8B8A8_UINT:  read = draw = made = DXGI_FORMAT_R8G8B8A8_UINT; break;
      case VK_FORMAT_R8_UNORM:       read = draw = made = DXGI_FORMAT_R8_UNORM; n = 1; break;
      case VK_FORMAT_R8_UINT:        read = draw = made = DXGI_FORMAT_R8_UINT; n = 1; break;
      case VK_FORMAT_R16G16_SFLOAT:  read = draw = made = DXGI_FORMAT_R16G16_FLOAT; break;
      case VK_FORMAT_R32_SFLOAT:     read = draw = made = DXGI_FORMAT_R32_FLOAT; break;
      case VK_FORMAT_R32G32_SFLOAT:  read = draw = made = DXGI_FORMAT_R32G32_FLOAT; n = 8; break;
      case VK_FORMAT_R32G32B32_SFLOAT: read = draw = made = DXGI_FORMAT_R32G32B32_FLOAT; n = 12; break;
      case VK_FORMAT_R32G32B32A32_SFLOAT: read = draw = made = DXGI_FORMAT_R32G32B32A32_FLOAT; n = 16; break;
      case VK_FORMAT_D32_SFLOAT:     read = DXGI_FORMAT_R32_FLOAT; draw = DXGI_FORMAT_D32_FLOAT; made = DXGI_FORMAT_R32_TYPELESS; break;
      case VK_FORMAT_D16_UNORM:      read = DXGI_FORMAT_R16_UNORM; draw = DXGI_FORMAT_D16_UNORM; made = DXGI_FORMAT_R16_TYPELESS; n = 2; break;
      default: read = draw = made = DXGI_FORMAT_UNKNOWN; n = 0; break;
   }
   if (target)
      *target = draw;
   if (typeless)
      *typeless = made;
   if (bytes)
      *bytes = n;
   return read;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_CreateImage(VkDevice device, const VkImageCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkImage *image)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   vkd12_image *i;
   DXGI_FORMAT typeless;
   (void)alloc;
   if (!vkd12_format(info->format, NULL, &typeless, NULL) || info->imageType != VK_IMAGE_TYPE_2D
         || info->samples != VK_SAMPLE_COUNT_1_BIT)
   {
      vkd12_refuse(d, "an image of a kind not known here");
      return VK_ERROR_FORMAT_NOT_SUPPORTED;
   }
   i = (vkd12_image*)calloc(1, sizeof(*i));
   if (!i)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   i->format = info->format;
   i->made_as = typeless;
   i->width = info->extent.width;
   i->height = info->extent.height;
   i->layers = info->arrayLayers;
   i->levels = info->mipLevels;
   i->usage = info->usage;
   i->is_depth = info->format == VK_FORMAT_D32_SFLOAT || info->format == VK_FORMAT_D16_UNORM;
   i->state = D3D12_RESOURCE_STATE_COMMON;
   *image = VKD12_HANDLE(VkImage, i);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_DestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks *alloc)
{
   vkd12_image *i = VKD12_PTR(vkd12_image, image);
   (void)device;
   (void)alloc;
   if (!i)
      return;
   vkd12_release(i->res);
   free(i);
}

static VKAPI_ATTR void VKAPI_CALL vkd12_GetImageMemoryRequirements(VkDevice device, VkImage image, VkMemoryRequirements *req)
{
   (void)device;
   (void)image;
   /* (the image is a resource of its own: this is a place in a block
    * that holds nothing) */
   req->size = 4096;
   req->alignment = 4096;
   req->memoryTypeBits = 1u << VKD12_MEMORY_IMAGES;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_GetImageMemoryRequirements2(VkDevice device, const VkImageMemoryRequirementsInfo2 *info,
      VkMemoryRequirements2 *req)
{
   VkBaseOutStructure *next;
   vkd12_GetImageMemoryRequirements(device, info->image, &req->memoryRequirements);
   for (next = (VkBaseOutStructure*)req->pNext; next; next = next->pNext)
      if (next->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS)
      {
         ((VkMemoryDedicatedRequirements*)next)->prefersDedicatedAllocation = VK_FALSE;
         ((VkMemoryDedicatedRequirements*)next)->requiresDedicatedAllocation = VK_FALSE;
      }
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_BindImageMemory(VkDevice device, VkImage image, VkDeviceMemory memory, VkDeviceSize offset)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   vkd12_image *i = VKD12_PTR(vkd12_image, image);
   D3D12_HEAP_PROPERTIES heap;
   D3D12_RESOURCE_DESC desc;
   (void)memory;
   (void)offset;
   memset(&heap, 0, sizeof(heap));
   heap.Type = D3D12_HEAP_TYPE_DEFAULT;
   memset(&desc, 0, sizeof(desc));
   desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
   desc.Width = i->width;
   desc.Height = i->height;
   desc.DepthOrArraySize = (UINT16)i->layers;
   desc.MipLevels = (UINT16)i->levels;
   desc.Format = i->made_as;
   desc.SampleDesc.Count = 1;
   /* (what a blit copies to is drawn to) */
   if ((i->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) || ((i->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) && !i->is_depth))
      desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
   if (i->usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)
      desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
   if (i->usage & VK_IMAGE_USAGE_STORAGE_BIT)
      desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
   if (FAILED(ID3D12Device_CreateCommittedResource(d->dev, &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON,
               NULL, &vkd12_iid_resource, (void**)&i->res)))
   {
      vkd12_refuse(d, "the device refused an image");
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }
   return VK_SUCCESS;
}

static D3D12_CPU_DESCRIPTOR_HANDLE vkd12_target_at(const vkd12_device *d, int depth, int slot)
{
   D3D12_CPU_DESCRIPTOR_HANDLE h;
   h.ptr = d->targets[depth].cpu + (SIZE_T)slot * d->targets[depth].step;
   return h;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_CreateImageView(VkDevice device, const VkImageViewCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkImageView *view)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   vkd12_image_view *v = (vkd12_image_view*)calloc(1, sizeof(*v));
   const int depth = (info->subresourceRange.aspectMask & VK_IMAGE_ASPECT_DEPTH_BIT) != 0;
   (void)alloc;
   if (!v)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   v->image = VKD12_PTR(vkd12_image, info->image);
   v->format = vkd12_format(info->format, &v->target_format, NULL, NULL);
   v->is_array = info->viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY;
   v->base_level = info->subresourceRange.baseMipLevel;
   v->levels = info->subresourceRange.levelCount == VK_REMAINING_MIP_LEVELS
      ? v->image->levels - v->base_level : info->subresourceRange.levelCount;
   v->base_layer = info->subresourceRange.baseArrayLayer;
   v->layers = info->subresourceRange.layerCount == VK_REMAINING_ARRAY_LAYERS
      ? v->image->layers - v->base_layer : info->subresourceRange.layerCount;
   v->target = -1;
   if (!v->format || (info->viewType != VK_IMAGE_VIEW_TYPE_2D && !v->is_array))
   {
      vkd12_refuse(d, "an image view of a kind not known here");
      free(v);
      return VK_ERROR_FORMAT_NOT_SUPPORTED;
   }
   /* what it is drawn to through, where it can be */
   if (v->image->usage & (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
   {
      if (d->targets[depth].n_free)
         v->target = d->targets[depth].free_slots[--d->targets[depth].n_free];
      else if (d->targets[depth].used < VKD12_TARGET_VIEWS)
         v->target = (int)d->targets[depth].used++;
      else
      {
         vkd12_refuse(d, "more views to draw to than there are here");
         free(v);
         return VK_ERROR_OUT_OF_DEVICE_MEMORY;
      }
      if (depth)
      {
         D3D12_DEPTH_STENCIL_VIEW_DESC desc;
         memset(&desc, 0, sizeof(desc));
         desc.Format = v->target_format;
         desc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
         desc.Texture2D.MipSlice = v->base_level;
         ID3D12Device_CreateDepthStencilView(d->dev, v->image->res, &desc, vkd12_target_at(d, 1, v->target));
      }
      else
      {
         D3D12_RENDER_TARGET_VIEW_DESC desc;
         memset(&desc, 0, sizeof(desc));
         desc.Format = v->target_format;
         if (v->image->layers > 1)
         {
            desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
            desc.Texture2DArray.MipSlice = v->base_level;
            desc.Texture2DArray.FirstArraySlice = v->base_layer;
            desc.Texture2DArray.ArraySize = v->layers;
         }
         else
         {
            desc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
            desc.Texture2D.MipSlice = v->base_level;
         }
         ID3D12Device_CreateRenderTargetView(d->dev, v->image->res, &desc, vkd12_target_at(d, 0, v->target));
      }
   }
   *view = VKD12_HANDLE(VkImageView, v);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_DestroyImageView(VkDevice device, VkImageView view, const VkAllocationCallbacks *alloc)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   vkd12_image_view *v = VKD12_PTR(vkd12_image_view, view);
   (void)alloc;
   if (!v)
      return;
   if (v->target >= 0)
   {
      const int depth = v->image->is_depth;
      d->targets[depth].free_slots[d->targets[depth].n_free++] = (uint16_t)v->target;
   }
   free(v);
}

static D3D12_TEXTURE_ADDRESS_MODE vkd12_address(VkSamplerAddressMode mode)
{
   switch (mode)
   {
      case VK_SAMPLER_ADDRESS_MODE_REPEAT: return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
      case VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT: return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
      case VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER: return D3D12_TEXTURE_ADDRESS_MODE_BORDER;
      default: return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
   }
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_CreateSampler(VkDevice device, const VkSamplerCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkSampler *sampler)
{
   vkd12_sampler *s = (vkd12_sampler*)calloc(1, sizeof(*s));
   (void)device;
   (void)alloc;
   if (!s)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   /* (the filter's bits: mip, mag, min, each linear or not) */
   s->desc.Filter = (D3D12_FILTER)((info->mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR ? 1 : 0)
         | (info->magFilter == VK_FILTER_LINEAR ? 4 : 0) | (info->minFilter == VK_FILTER_LINEAR ? 16 : 0));
   if (info->anisotropyEnable)
      s->desc.Filter = D3D12_FILTER_ANISOTROPIC;
   s->desc.AddressU = vkd12_address(info->addressModeU);
   s->desc.AddressV = vkd12_address(info->addressModeV);
   s->desc.AddressW = vkd12_address(info->addressModeW);
   s->desc.MipLODBias = info->mipLodBias;
   s->desc.MaxAnisotropy = info->anisotropyEnable ? (UINT)info->maxAnisotropy : 1;
   s->desc.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
   s->desc.MinLOD = info->minLod;
   s->desc.MaxLOD = info->maxLod;
   *sampler = VKD12_HANDLE(VkSampler, s);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_DestroySampler(VkDevice device, VkSampler sampler, const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)alloc;
   free(VKD12_PTR(vkd12_sampler, sampler));
}

/* The state an image is in for a Vulkan layout. */
static D3D12_RESOURCE_STATES vkd12_layout_state(const vkd12_image *image, VkImageLayout layout)
{
   switch (layout)
   {
      case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
         return D3D12_RESOURCE_STATE_RENDER_TARGET;
      case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
         return D3D12_RESOURCE_STATE_DEPTH_WRITE;
      case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
         return D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
            | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
         return D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
      case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
         return D3D12_RESOURCE_STATE_COPY_SOURCE;
      case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
         return D3D12_RESOURCE_STATE_COPY_DEST;
      case VK_IMAGE_LAYOUT_GENERAL:
         /* what a compute shader writes */
         if (image->usage & VK_IMAGE_USAGE_STORAGE_BIT)
            return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
         return D3D12_RESOURCE_STATE_COMMON;
      case VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:
         return D3D12_RESOURCE_STATE_COMMON;
      default:
         /* undefined: whatever it is in */
         return image->state;
   }
}

static void vkd12_image_to(ID3D12GraphicsCommandList *list, vkd12_image *image, D3D12_RESOURCE_STATES state)
{
   D3D12_RESOURCE_BARRIER barrier;
   memset(&barrier, 0, sizeof(barrier));
   if (image->state == state)
   {
      if (state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
         return;
      barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
      barrier.UAV.pResource = image->res;
   }
   else
   {
      barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      barrier.Transition.pResource = image->res;
      barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
      barrier.Transition.StateBefore = image->state;
      barrier.Transition.StateAfter = state;
      image->state = state;
   }
   ID3D12GraphicsCommandList_ResourceBarrier(list, 1, &barrier);
}

/* ---- keys: what names a shader and a pipeline in the pipeline cache ---- */

static uint64_t vkd12_key_seed(void)
{
   return ((uint64_t)0xcbf29ce4u << 32) | 0x84222325u;
}

static uint64_t vkd12_key_word(uint64_t key, uint32_t word)
{
   key = (key ^ word) * (((uint64_t)0x9e3779b9u << 32) | 0x7f4a7c15u);
   return key ^ (key >> 29);
}

static uint64_t vkd12_key_words(uint64_t key, const uint32_t *words, size_t count)
{
   size_t i;
   for (i = 0; i < count; i++)
      key = vkd12_key_word(key, words[i]);
   return key;
}

static uint64_t vkd12_key_bytes(uint64_t key, const void *data, size_t size)
{
   const unsigned char *bytes = (const unsigned char*)data;
   size_t i;
   for (i = 0; i + 4 <= size; i += 4)
   {
      uint32_t word;
      memcpy(&word, bytes + i, 4);
      key = vkd12_key_word(key, word);
   }
   for (; i < size; i++)
      key = vkd12_key_word(key, bytes[i]);
   return vkd12_key_word(key, (uint32_t)size);
}

static uint64_t vkd12_key_join(uint64_t key, uint64_t other)
{
   return vkd12_key_word(vkd12_key_word(key, (uint32_t)other), (uint32_t)(other >> 32));
}

/* ---- shader modules ---- */

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_CreateShaderModule(VkDevice device, const VkShaderModuleCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkShaderModule *module)
{
   vkd12_shader_module *s = (vkd12_shader_module*)malloc(sizeof(*s) + info->codeSize);
   (void)device;
   (void)alloc;
   if (!s)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   s->words = (uint32_t*)(s + 1);
   s->count = (unsigned)(info->codeSize / 4);
   memcpy(s->words, info->pCode, info->codeSize);
   s->key = vkd12_key_words(vkd12_key_seed(), s->words, s->count);
   *module = VKD12_HANDLE(VkShaderModule, s);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_DestroyShaderModule(VkDevice device, VkShaderModule module, const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)alloc;
   free(VKD12_PTR(vkd12_shader_module, module));
}

/* ---- layouts ---- */

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_CreateDescriptorSetLayout(VkDevice device,
      const VkDescriptorSetLayoutCreateInfo *info, const VkAllocationCallbacks *alloc, VkDescriptorSetLayout *layout)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   vkd12_set_layout *l = (vkd12_set_layout*)calloc(1, sizeof(*l));
   uint32_t i;
   (void)alloc;
   if (!l)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   for (i = 0; i < info->bindingCount; i++)
   {
      const VkDescriptorSetLayoutBinding *from = &info->pBindings[i];
      vkd12_set_binding *b;
      if (from->binding >= VKD12_MAX_BINDINGS || from->descriptorCount > 255)
      {
         vkd12_refuse(d, "a descriptor set layout with a binding past what a set has here");
         free(l);
         return VK_ERROR_OUT_OF_HOST_MEMORY;
      }
      b = &l->bindings[from->binding];
      b->type = (uint8_t)from->descriptorType;
      b->count = (uint8_t)from->descriptorCount;
      if (from->pImmutableSamplers)
         b->immutable = VKD12_PTR(vkd12_sampler, from->pImmutableSamplers[0]);
      switch (from->descriptorType)
      {
         case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
            if (l->dynamic_count + b->count > VKD12_MAX_DYNAMIC)
            {
               vkd12_refuse(d, "a descriptor set layout with more dynamic uniform buffers than a set has here");
               free(l);
               return VK_ERROR_OUT_OF_HOST_MEMORY;
            }
            b->at = VKD12_AT_DYNAMIC;
            b->slot = l->dynamic_count;
            l->dynamic_count = (uint16_t)(l->dynamic_count + b->count);
            break;
         case VK_DESCRIPTOR_TYPE_SAMPLER:
            b->at = VKD12_AT_SAMPLERS;
            b->sampler_slot = l->sampler_count;
            l->sampler_count = (uint16_t)(l->sampler_count + b->count);
            break;
         case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
            b->in_sampler_table = 1;
            b->sampler_slot = l->sampler_count;
            l->sampler_count = (uint16_t)(l->sampler_count + b->count);
            /* fall through */
         default:
            b->at = VKD12_AT_TABLE;
            b->slot = l->table_count;
            l->table_count = (uint16_t)(l->table_count + b->count);
            break;
      }
   }
   if (l->sampler_count > VKD12_MAX_SET_SAMPLERS)
   {
      vkd12_refuse(d, "a descriptor set layout with more samplers than a set has here");
      free(l);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   *layout = VKD12_HANDLE(VkDescriptorSetLayout, l);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_DestroyDescriptorSetLayout(VkDevice device, VkDescriptorSetLayout layout,
      const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)alloc;
   free(VKD12_PTR(vkd12_set_layout, layout));
}

static D3D12_DESCRIPTOR_RANGE_TYPE vkd12_range_type(unsigned type)
{
   switch (type)
   {
      case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
         return D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
      case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
      case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
      case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
         return D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
      default:
         return D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
   }
}

static VKAPI_ATTR void VKAPI_CALL vkd12_DestroyPipelineLayout(VkDevice device, VkPipelineLayout layout,
      const VkAllocationCallbacks *alloc)
{
   vkd12_pipeline_layout *l = VKD12_PTR(vkd12_pipeline_layout, layout);
   (void)device;
   (void)alloc;
   if (!l)
      return;
   vkd12_release(l->root);
   free(l);
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_CreatePipelineLayout(VkDevice device, const VkPipelineLayoutCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkPipelineLayout *layout)
{
   typedef HRESULT (WINAPI *serialize_fn)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3D10Blob**, ID3D10Blob**);
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   vkd12_pipeline_layout *l;
   D3D12_ROOT_PARAMETER params[1 + VKD12_MAX_SETS * (2 + VKD12_MAX_DYNAMIC)];
   D3D12_DESCRIPTOR_RANGE *ranges;
   D3D12_ROOT_SIGNATURE_DESC desc;
   ID3D10Blob *blob = NULL, *errors = NULL;
   serialize_fn serialize;
   unsigned n_params = 0, n_ranges = 0, cost = 0, set, i;
   uint32_t push_bytes = 0;
   HRESULT hr;
   (void)alloc;

   if (info->setLayoutCount > VKD12_MAX_SETS)
   {
      vkd12_refuse(d, "a pipeline layout of more sets than there are here");
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   l = (vkd12_pipeline_layout*)calloc(1, sizeof(*l));
   ranges = (D3D12_DESCRIPTOR_RANGE*)calloc(VKD12_MAX_SETS * VKD12_MAX_BINDINGS * 2, sizeof(*ranges));
   if (!l || !ranges)
   {
      free(l);
      free(ranges);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   memset(params, 0, sizeof(params));
   memset(l->param_table, -1, sizeof(l->param_table));
   memset(l->param_samplers, -1, sizeof(l->param_samplers));
   memset(l->param_dynamic, -1, sizeof(l->param_dynamic));
   l->param_push = -1;
   l->set_count = info->setLayoutCount;

   for (i = 0; i < info->pushConstantRangeCount; i++)
      if (info->pPushConstantRanges[i].offset + info->pPushConstantRanges[i].size > push_bytes)
         push_bytes = info->pPushConstantRanges[i].offset + info->pPushConstantRanges[i].size;
   if (push_bytes > VKD12_MAX_PUSH_BYTES)
   {
      vkd12_refuse(d, "a pipeline layout with more push constants than there are here");
      free(l);
      free(ranges);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   if (push_bytes)
   {
      l->push_words = (push_bytes + 3) / 4;
      l->param_push = (int8_t)n_params;
      params[n_params].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
      params[n_params].Constants.ShaderRegister = 0;
      params[n_params].Constants.RegisterSpace = SPVG_PUSH_SPACE;
      params[n_params].Constants.Num32BitValues = l->push_words;
      n_params++;
      cost += l->push_words;
   }
   for (set = 0; set < info->setLayoutCount; set++)
   {
      const vkd12_set_layout *from = VKD12_PTR(vkd12_set_layout, info->pSetLayouts[set]);
      unsigned first = n_ranges, binding;
      if (!from)
         continue;
      l->sets[set] = *from;
      for (binding = 0; binding < VKD12_MAX_BINDINGS; binding++)
      {
         const vkd12_set_binding *b = &from->bindings[binding];
         if (b->at != VKD12_AT_TABLE)
            continue;
         ranges[n_ranges].RangeType = vkd12_range_type(b->type);
         ranges[n_ranges].NumDescriptors = b->count;
         ranges[n_ranges].BaseShaderRegister = binding;
         ranges[n_ranges].RegisterSpace = set;
         ranges[n_ranges].OffsetInDescriptorsFromTableStart = b->slot;
         n_ranges++;
      }
      if (n_ranges > first)
      {
         l->param_table[set] = (int8_t)n_params;
         params[n_params].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
         params[n_params].DescriptorTable.NumDescriptorRanges = n_ranges - first;
         params[n_params].DescriptorTable.pDescriptorRanges = &ranges[first];
         n_params++;
         cost++;
      }
      first = n_ranges;
      for (binding = 0; binding < VKD12_MAX_BINDINGS; binding++)
      {
         const vkd12_set_binding *b = &from->bindings[binding];
         if (b->at != VKD12_AT_SAMPLERS && !b->in_sampler_table)
            continue;
         ranges[n_ranges].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
         ranges[n_ranges].NumDescriptors = b->count;
         ranges[n_ranges].BaseShaderRegister = binding;
         ranges[n_ranges].RegisterSpace = set;
         ranges[n_ranges].OffsetInDescriptorsFromTableStart = b->sampler_slot;
         n_ranges++;
      }
      if (n_ranges > first)
      {
         l->param_samplers[set] = (int8_t)n_params;
         params[n_params].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
         params[n_params].DescriptorTable.NumDescriptorRanges = n_ranges - first;
         params[n_params].DescriptorTable.pDescriptorRanges = &ranges[first];
         n_params++;
         cost++;
      }
      for (binding = 0; binding < VKD12_MAX_BINDINGS; binding++)
      {
         const vkd12_set_binding *b = &from->bindings[binding];
         unsigned k;
         if (b->at != VKD12_AT_DYNAMIC)
            continue;
         for (k = 0; k < b->count; k++)
         {
            l->param_dynamic[set][b->slot + k] = (int8_t)n_params;
            params[n_params].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[n_params].Descriptor.ShaderRegister = binding + k;
            params[n_params].Descriptor.RegisterSpace = set;
            n_params++;
            cost += 2;
         }
      }
   }
   /* (a root signature is of 64 words at most) */
   if (cost > 64)
   {
      vkd12_refuse(d, "a pipeline layout that does not fit a root signature");
      free(l);
      free(ranges);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = n_params;
   desc.pParameters = params;
   desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
   serialize = (serialize_fn)(vkd12_method)GetProcAddress(d->d3d12, "D3D12SerializeRootSignature");
   hr = serialize ? serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors) : E_FAIL;
   if (SUCCEEDED(hr))
   {
      l->key = vkd12_key_bytes(vkd12_key_seed(), ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob));
      hr = ID3D12Device_CreateRootSignature(d->dev, 0, ID3D10Blob_GetBufferPointer(blob), ID3D10Blob_GetBufferSize(blob),
            &vkd12_iid_root_signature, (void**)&l->root);
   }
   vkd12_release(blob);
   vkd12_release(errors);
   free(ranges);
   if (FAILED(hr))
   {
      vkd12_refuse(d, "a pipeline layout's root signature was not made");
      free(l);
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }
   *layout = VKD12_HANDLE(VkPipelineLayout, l);
   return VK_SUCCESS;
}

/* ---- pipelines ---- */

static ID3D12PipelineState *vkd12_blit_pipeline(vkd12_device *d, DXGI_FORMAT format, int linear);

/* The pipeline cache: what a session's pipelines are made from without
 * a shader translated or compiled again. Its data, which the caller keeps
 * in a file, is
 *
 *    the header (32 bytes: magic, version, the translator's stamp, the
 *       number of names, the number of shaders, 0, the library's size)
 *    the pipelines' names, sorted
 *    the shaders' index, sorted by key (key, where, size)
 *    an ID3D12PipelineLibrary, serialized
 *    the shaders as DXIL
 *
 * A shader's key is its SPIR-V and specialization constants, a
 * pipeline's name its state, shaders and root signature. D3D12 wants the
 * bytecode even of a pipeline it has in a library, hence the DXIL kept
 * beside the library; the stamp names the translator that wrote it.
 *
 * The data is lent: the caller keeps it until vkDestroyPipelineCache, as
 * a pipeline library keeps what it was made from (Vulkan would let it go
 * after vkCreatePipelineCache).
 *
 * Threads: pipelines are made on several at once and nothing here waits.
 * What a session adds goes in arrays filled by index (an atomic counter
 * hands the index out, a flag publishes a shader). A library takes
 * calls from any thread but for two loads of one name at a time, and the
 * frame's thread does ask for a pipeline the worker is at: the data is
 * opened as VKD12_CACHE_LIBRARIES libraries, a flag for each name in
 * each, and a thread loads from one whose flag it got. With every flag
 * of a name taken the pipeline is made anew instead.
 * vkGetPipelineCacheData is for when no thread makes pipelines any more. */
#define VKD12_CACHE_MAGIC   0x32314456u /* "VD12" */
#define VKD12_CACHE_VERSION 1u
#define VKD12_CACHE_HEADER  32u
#define VKD12_SLOT_LIBRARY_STORE         8  /* ID3D12PipelineLibrary */
#define VKD12_SLOT_LIBRARY_LOAD_GRAPHICS 9
#define VKD12_SLOT_LIBRARY_LOAD_COMPUTE  10
#define VKD12_SLOT_LIBRARY_SIZE          11
#define VKD12_SLOT_LIBRARY_SERIALIZE     12
typedef HRESULT (STDMETHODCALLTYPE *vkd12_library_store_fn)(IUnknown*, LPCWSTR, ID3D12PipelineState*);
typedef HRESULT (STDMETHODCALLTYPE *vkd12_library_load_fn)(IUnknown*, LPCWSTR, const void*, REFIID, void**);
typedef SIZE_T (STDMETHODCALLTYPE *vkd12_library_size_fn)(IUnknown*);
typedef HRESULT (STDMETHODCALLTYPE *vkd12_library_serialize_fn)(IUnknown*, void*, SIZE_T);

/* a shader this session translated */
typedef struct vkd12_cache_fresh
{
   uint64_t key;
   void *data;
   size_t size;
   retro_atomic_int_t ready;
} vkd12_cache_fresh;

typedef struct vkd12_pipeline_cache
{
   /* [0] is the one pipelines are stored in and the data is written
    * from; the others are the same data opened again, NULL without it */
   IUnknown *library[VKD12_CACHE_LIBRARIES];
   /* lent: the names, and the shaders' index and DXIL */
   const unsigned char *data;
   const unsigned char *names;
   const unsigned char *index;
   uint32_t n_names, n_index;
   retro_atomic_int_t *name_taken;   /* one a name and library: a thread is loading it there */
   /* this session's */
   vkd12_cache_fresh *fresh;
   uint64_t *stored;
   retro_atomic_int_t n_fresh, n_stored;
} vkd12_pipeline_cache;

static uint32_t vkd12_cache_u32(const unsigned char *at)
{
   uint32_t v;
   memcpy(&v, at, 4);
   return v;
}

static uint64_t vkd12_cache_u64(const unsigned char *at)
{
   uint64_t v;
   memcpy(&v, at, 8);
   return v;
}

/* Where @key is among @count sorted keys, each the first 8 of @stride
 * bytes; -1: nowhere. */
static int vkd12_cache_find(const unsigned char *keys, uint32_t count, unsigned stride, uint64_t key)
{
   uint32_t low = 0, high = count;
   while (low < high)
   {
      const uint32_t mid = low + (high - low) / 2;
      const uint64_t at = vkd12_cache_u64(keys + (size_t)mid * stride);
      if (at == key)
         return (int)mid;
      if (at < key)
         low = mid + 1;
      else
         high = mid;
   }
   return -1;
}

static void vkd12_cache_name(uint64_t name, WCHAR text[17])
{
   unsigned i;
   for (i = 0; i < 16; i++)
      text[i] = (WCHAR)"0123456789abcdef"[(unsigned)(name >> (60 - 4 * i)) & 15u];
   text[16] = 0;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_DestroyPipelineCache(VkDevice device, VkPipelineCache cache, const VkAllocationCallbacks *alloc)
{
   vkd12_pipeline_cache *c = VKD12_PTR(vkd12_pipeline_cache, cache);
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   int i;
   (void)alloc;
   if (!c)
      return;
   if (d->blit.cache == c)
      d->blit.cache = NULL;
   if (c->fresh)
   {
      int n = retro_atomic_load_acquire_int(&c->n_fresh);
      if (n > VKD12_CACHE_NEW)
         n = VKD12_CACHE_NEW;
      for (i = 0; i < n; i++)
         if (retro_atomic_load_acquire_int(&c->fresh[i].ready))
            free(c->fresh[i].data);
   }
   for (i = 0; i < VKD12_CACHE_LIBRARIES; i++)
      vkd12_release(c->library[i]);
   free(c->name_taken);
   free(c->fresh);
   free(c->stored);
   free(c);
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_CreatePipelineCache(VkDevice device, const VkPipelineCacheCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkPipelineCache *cache)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   vkd12_pipeline_cache *c = (vkd12_pipeline_cache*)calloc(1, sizeof(*c));
   const unsigned char *data = (const unsigned char*)info->pInitialData;
   const unsigned char *library = NULL;
   size_t library_bytes = 0;
   ID3D12Device1 *dev1 = NULL;
   int i;
   (void)alloc;
   *cache = VK_NULL_HANDLE;
   if (!c)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   c->fresh = (vkd12_cache_fresh*)calloc(VKD12_CACHE_NEW, sizeof(*c->fresh));
   c->stored = (uint64_t*)calloc(VKD12_CACHE_NEW, sizeof(*c->stored));
   if (!c->fresh || !c->stored)
   {
      vkd12_DestroyPipelineCache(device, VKD12_HANDLE(VkPipelineCache, c), NULL);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   retro_atomic_int_init(&c->n_fresh, 0);
   retro_atomic_int_init(&c->n_stored, 0);
   for (i = 0; i < VKD12_CACHE_NEW; i++)
      retro_atomic_int_init(&c->fresh[i].ready, 0);

   /* another version's, or another translator's: none of it */
   if (data && info->initialDataSize >= VKD12_CACHE_HEADER
         && vkd12_cache_u32(data) == VKD12_CACHE_MAGIC && vkd12_cache_u32(data + 4) == VKD12_CACHE_VERSION
         && vkd12_cache_u32(data + 8) == (uint32_t)SPVG_DXIL_SOURCES)
   {
      const uint64_t n_names = vkd12_cache_u32(data + 12);
      const uint64_t n_index = vkd12_cache_u32(data + 16);
      const uint64_t lib = vkd12_cache_u64(data + 24);
      const uint64_t tables = VKD12_CACHE_HEADER + n_names * 8 + n_index * 16;
      if (tables <= info->initialDataSize && lib <= info->initialDataSize - tables)
      {
         c->data = data;
         c->names = data + VKD12_CACHE_HEADER;
         c->index = c->names + (size_t)n_names * 8;
         c->n_names = (uint32_t)n_names;
         c->n_index = (uint32_t)n_index;
         library = data + (size_t)tables;
         library_bytes = (size_t)lib;
         /* (a shader that would end past the data is no shader) */
         for (i = 0; i < (int)c->n_index; i++)
         {
            const unsigned char *e = c->index + (size_t)i * 16;
            if ((uint64_t)vkd12_cache_u32(e + 8) + vkd12_cache_u32(e + 12) > info->initialDataSize)
               c->n_index = 0;
         }
      }
   }

   if (SUCCEEDED(ID3D12Device_QueryInterface(d->dev, &vkd12_iid_device1, (void**)&dev1)))
   {
      /* (one another driver or another adapter wrote is refused: the
       * shaders are still good, the pipelines are made again) */
      if (!library_bytes || FAILED(ID3D12Device1_CreatePipelineLibrary(dev1, library, library_bytes,
                  &vkd12_iid_pipeline_library, (void**)&c->library[0])))
      {
         c->library[0] = NULL;
         c->n_names = 0;
         if (FAILED(ID3D12Device1_CreatePipelineLibrary(dev1, NULL, 0, &vkd12_iid_pipeline_library, (void**)&c->library[0])))
            c->library[0] = NULL;
      }
      for (i = 1; i < VKD12_CACHE_LIBRARIES && c->n_names; i++)
         if (FAILED(ID3D12Device1_CreatePipelineLibrary(dev1, library, library_bytes, &vkd12_iid_pipeline_library,
                     (void**)&c->library[i])))
            c->library[i] = NULL;
      ID3D12Device1_Release(dev1);
   }
   else
      c->n_names = 0;
   if (c->n_names)
   {
      c->name_taken = (retro_atomic_int_t*)calloc((size_t)c->n_names * VKD12_CACHE_LIBRARIES, sizeof(*c->name_taken));
      if (!c->name_taken)
         c->n_names = 0;
      for (i = 0; i < (int)c->n_names * VKD12_CACHE_LIBRARIES; i++)
         retro_atomic_int_init(&c->name_taken[i], 0);
   }
   *cache = VKD12_HANDLE(VkPipelineCache, c);
   /* the blit the renderer makes (the video interface's downscale), now
    * and not when a frame first needs it */
   d->blit.cache = c;
   vkd12_blit_pipeline(d, DXGI_FORMAT_R8G8B8A8_UNORM, 1);
   return VK_SUCCESS;
}

/* The pipeline @name out of what an earlier session wrote; NULL: not
 * there, or as many threads as there are libraries are at it. */
static ID3D12PipelineState *vkd12_cache_load(vkd12_pipeline_cache *c, uint64_t name, const void *desc, int compute)
{
   ID3D12PipelineState *state = NULL;
   WCHAR text[17];
   int at, i;
   if (!c || !c->n_names)
      return NULL;
   at = vkd12_cache_find(c->names, c->n_names, 8, name);
   if (at < 0)
      return NULL;
   for (i = 0; i < VKD12_CACHE_LIBRARIES; i++)
   {
      retro_atomic_int_t *taken = &c->name_taken[(size_t)at * VKD12_CACHE_LIBRARIES + i];
      IUnknown *library = c->library[i];
      if (!library || (retro_atomic_fetch_or_int(taken, 1) & 1))
         continue;
      vkd12_cache_name(name, text);
      if (FAILED(((vkd12_library_load_fn)VKD12_METHOD(library, compute ? VKD12_SLOT_LIBRARY_LOAD_COMPUTE
                     : VKD12_SLOT_LIBRARY_LOAD_GRAPHICS))(library, text, desc, &vkd12_iid_pipeline_state, (void**)&state)))
         state = NULL;
      retro_atomic_fetch_and_int(taken, ~1);
      break;
   }
   return state;
}

/* A pipeline made anew, for the sessions after this one. */
static void vkd12_cache_store(vkd12_pipeline_cache *c, uint64_t name, ID3D12PipelineState *state)
{
   WCHAR text[17];
   if (!c || !c->library[0])
      return;
   vkd12_cache_name(name, text);
   /* (refused for a name it has: one other threads were loading) */
   if (SUCCEEDED(((vkd12_library_store_fn)VKD12_METHOD(c->library[0], VKD12_SLOT_LIBRARY_STORE))(c->library[0], text, state)))
   {
      const int at = retro_atomic_fetch_add_int(&c->n_stored, 1);
      if (at < VKD12_CACHE_NEW)
         c->stored[at] = name;
   }
}

/* A stage's shader as DXIL: the cache's, or its own to free. */
typedef struct vkd12_code
{
   const void *data;
   size_t size;
   uint64_t key;
   dx_blob own;
} vkd12_code;

static void vkd12_code_done(vkd12_code *code)
{
   dx_blob_free(&code->own);
}

/* 0: @code has it. 1: with @cached_only, the cache has not. -1: it was
 * not translated. */
static int vkd12_code_get(vkd12_device *d, vkd12_pipeline_cache *c, const VkPipelineShaderStageCreateInfo *stage,
      int cached_only, vkd12_code *code)
{
   const vkd12_shader_module *s = VKD12_PTR(vkd12_shader_module, stage->module);
   const VkSpecializationInfo *spec = stage->pSpecializationInfo;
   spvg_spec specs[32];
   unsigned n_specs = 0, i;
   uint64_t key = vkd12_key_word(s->key, (uint32_t)stage->stage);
   void *scratch;
   int failed;
   if (spec)
      for (i = 0; i < spec->mapEntryCount && n_specs < 32; i++)
      {
         uint32_t v = 0;
         if (spec->pMapEntries[i].size > 4)
         {
            vkd12_refuse(d, "a specialization constant wider than a word");
            return -1;
         }
         memcpy(&v, (const char*)spec->pData + spec->pMapEntries[i].offset, spec->pMapEntries[i].size);
         specs[n_specs].id = spec->pMapEntries[i].constantID;
         specs[n_specs++].value = v;
         key = vkd12_key_word(vkd12_key_word(key, spec->pMapEntries[i].constantID), v);
      }
   code->key = key;
   if (c)
   {
      int n;
      const int at = c->n_index ? vkd12_cache_find(c->index, c->n_index, 16, key) : -1;
      if (at >= 0)
      {
         const unsigned char *e = c->index + (size_t)at * 16;
         code->data = c->data + vkd12_cache_u32(e + 8);
         code->size = vkd12_cache_u32(e + 12);
         return 0;
      }
      n = retro_atomic_load_acquire_int(&c->n_fresh);
      if (n > VKD12_CACHE_NEW)
         n = VKD12_CACHE_NEW;
      for (i = 0; i < (unsigned)n; i++)
         if (retro_atomic_load_acquire_int(&c->fresh[i].ready) && c->fresh[i].key == key)
         {
            code->data = c->fresh[i].data;
            code->size = c->fresh[i].size;
            return 0;
         }
   }
   if (cached_only)
      return 1;
   /* (pipelines are made at load and on the pipeline workers, off the
    * frame's threads: each translation has its own scratch) */
   scratch = malloc(spvg_scratch_size());
   if (!scratch)
      return -1;
   failed = spvg_dxil_from_spirv(scratch, s->words, s->count, specs, n_specs, 0, &code->own);
   if (failed)
   {
      unsigned opcode = 0;
      char text[96];
      const int line = spvg_refused_at(scratch, &opcode);
      sprintf(text, "a shader was not translated (spvg_dxil.c line %d, opcode %u)", line, opcode);
      vkd12_refuse(d, text);
   }
   free(scratch);
   if (failed)
      return -1;
   retro_atomic_fetch_add_int(&d->counts[0], 1);
   code->data = code->own.data;
   code->size = code->own.size;
   if (c)
   {
      /* the cache's from here on */
      const int at = retro_atomic_fetch_add_int(&c->n_fresh, 1);
      if (at < VKD12_CACHE_NEW)
      {
         c->fresh[at].key = key;
         c->fresh[at].data = code->own.data;
         c->fresh[at].size = code->own.size;
         memset(&code->own, 0, sizeof(code->own));
         retro_atomic_store_release_int(&c->fresh[at].ready, 1);
      }
   }
   return 0;
}

static int vkd12_cache_compare_fresh(const void *a, const void *b)
{
   const uint64_t x = ((const vkd12_cache_fresh*)a)->key, y = ((const vkd12_cache_fresh*)b)->key;
   return x < y ? -1 : x > y;
}

static int vkd12_cache_compare_name(const void *a, const void *b)
{
   const uint64_t x = *(const uint64_t*)a, y = *(const uint64_t*)b;
   return x < y ? -1 : x > y;
}

static void vkd12_cache_put32(unsigned char *at, uint32_t v)
{
   memcpy(at, &v, 4);
}

static void vkd12_cache_put64(unsigned char *at, uint64_t v)
{
   memcpy(at, &v, 8);
}

/* The cache's data, as vkCreatePipelineCache takes it back. A size of 0:
 * the session added nothing, and what it was given is still all there is.
 * Called once no thread makes pipelines any more. */
static VKAPI_ATTR VkResult VKAPI_CALL vkd12_GetPipelineCacheData(VkDevice device, VkPipelineCache cache, size_t *size, void *data)
{
   vkd12_pipeline_cache *c = VKD12_PTR(vkd12_pipeline_cache, cache);
   unsigned char *out = (unsigned char*)data;
   int n_fresh, n_stored, i, kept = 0;
   uint32_t n_names, n_index, old, at;
   uint64_t total, where;
   size_t library_bytes;
   (void)device;
   if (!c)
   {
      *size = 0;
      return VK_SUCCESS;
   }
   n_fresh = retro_atomic_load_acquire_int(&c->n_fresh);
   n_stored = retro_atomic_load_acquire_int(&c->n_stored);
   if (n_fresh > VKD12_CACHE_NEW)
      n_fresh = VKD12_CACHE_NEW;
   if (n_stored > VKD12_CACHE_NEW)
      n_stored = VKD12_CACHE_NEW;
   if (!n_fresh && !n_stored)
   {
      *size = 0;
      return VK_SUCCESS;
   }
   /* sorted, and a shader two threads translated at once kept once: the
    * others, their keys the same, are put after the last */
   qsort(c->fresh, (size_t)n_fresh, sizeof(*c->fresh), vkd12_cache_compare_fresh);
   qsort(c->stored, (size_t)n_stored, sizeof(*c->stored), vkd12_cache_compare_name);
   for (i = 0; i < n_fresh; i++)
      if (!i || c->fresh[i].key != c->fresh[i - 1].key)
         kept++;
   library_bytes = c->library[0] ? ((vkd12_library_size_fn)VKD12_METHOD(c->library[0], VKD12_SLOT_LIBRARY_SIZE))(c->library[0]) : 0;
   n_names = library_bytes ? c->n_names + (uint32_t)n_stored : 0;
   n_index = c->n_index + (uint32_t)kept;
   where = VKD12_CACHE_HEADER + (uint64_t)n_names * 8 + (uint64_t)n_index * 16 + ((library_bytes + 7) & ~(size_t)7);
   total = where;
   for (at = 0; at < c->n_index; at++)
      total += (vkd12_cache_u32(c->index + (size_t)at * 16 + 12) + 3u) & ~3u;
   for (i = 0; i < n_fresh; i++)
      if (!i || c->fresh[i].key != c->fresh[i - 1].key)
         total += (c->fresh[i].size + 3) & ~(size_t)3;
   /* grown past what is worth keeping: the next session starts it over */
   if (total > VKD12_CACHE_MAX_BYTES)
   {
      n_names = n_index = 0;
      library_bytes = 0;
      total = where = VKD12_CACHE_HEADER;
   }
   if (!out)
   {
      *size = (size_t)total;
      return VK_SUCCESS;
   }
   if (*size < total)
      return VK_INCOMPLETE;
   *size = (size_t)total;
   memset(out, 0, VKD12_CACHE_HEADER);
   vkd12_cache_put32(out, VKD12_CACHE_MAGIC);
   vkd12_cache_put32(out + 4, VKD12_CACHE_VERSION);
   vkd12_cache_put32(out + 8, (uint32_t)SPVG_DXIL_SOURCES);
   vkd12_cache_put32(out + 12, n_names);
   vkd12_cache_put32(out + 16, n_index);
   vkd12_cache_put64(out + 24, library_bytes);
   if (!n_names && !n_index)
      return VK_SUCCESS;

   /* the names: the ones it was given and this session's, merged */
   out += VKD12_CACHE_HEADER;
   if (n_names)
   {
      old = 0;
      i = 0;
      while (old < c->n_names || i < n_stored)
      {
         const uint64_t a = old < c->n_names ? vkd12_cache_u64(c->names + (size_t)old * 8) : 0;
         if (i >= n_stored || (old < c->n_names && a < c->stored[i]))
         {
            vkd12_cache_put64(out, a);
            old++;
         }
         else
            vkd12_cache_put64(out, c->stored[i++]);
         out += 8;
      }
   }

   /* the shaders, merged the same way, each where the index says */
   {
      unsigned char *index = out;
      unsigned char *base = (unsigned char*)data;
      old = 0;
      i = 0;
      out += (size_t)n_index * 16;
      if (library_bytes)
      {
         memset(out, 0, (library_bytes + 7) & ~(size_t)7);
         if (FAILED(((vkd12_library_serialize_fn)VKD12_METHOD(c->library[0], VKD12_SLOT_LIBRARY_SERIALIZE))(c->library[0],
                     out, library_bytes)))
         {
            /* (none after all: the header alone says so) */
            memset(base + 12, 0, 8);
            memset(base + 24, 0, 8);
            *size = VKD12_CACHE_HEADER;
            return VK_SUCCESS;
         }
      }
      while (old < c->n_index || i < n_fresh)
      {
         const unsigned char *e = c->index + (size_t)old * 16;
         const uint64_t a = old < c->n_index ? vkd12_cache_u64(e) : 0;
         const void *from;
         uint32_t bytes;
         uint64_t key;
         if (i < n_fresh && i && c->fresh[i].key == c->fresh[i - 1].key)
         {
            i++;
            continue;
         }
         if (i >= n_fresh || (old < c->n_index && a < c->fresh[i].key))
         {
            key = a;
            from = c->data + vkd12_cache_u32(e + 8);
            bytes = vkd12_cache_u32(e + 12);
            old++;
         }
         else
         {
            key = c->fresh[i].key;
            from = c->fresh[i].data;
            bytes = (uint32_t)c->fresh[i].size;
            i++;
         }
         vkd12_cache_put64(index, key);
         vkd12_cache_put32(index + 8, (uint32_t)where);
         vkd12_cache_put32(index + 12, bytes);
         index += 16;
         memcpy(base + where, from, bytes);
         memset(base + where + bytes, 0, ((bytes + 3u) & ~3u) - bytes);
         where += (bytes + 3u) & ~3u;
      }
   }
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_DestroyPipeline(VkDevice device, VkPipeline pipeline, const VkAllocationCallbacks *alloc)
{
   vkd12_pipeline *p = VKD12_PTR(vkd12_pipeline, pipeline);
   (void)device;
   (void)alloc;
   if (!p)
      return;
   vkd12_release(p->state);
   free(p);
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_CreateComputePipelines(VkDevice device, VkPipelineCache cache, uint32_t count,
      const VkComputePipelineCreateInfo *infos, const VkAllocationCallbacks *alloc, VkPipeline *pipelines)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   vkd12_pipeline_cache *c = VKD12_PTR(vkd12_pipeline_cache, cache);
   VkResult worst = VK_SUCCESS;
   uint32_t k;
   (void)alloc;
   for (k = 0; k < count; k++)
   {
      /* with VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT
       * nothing is translated and nothing compiled: the pipeline is the
       * cache's or there is none */
      const int cached_only = (infos[k].flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) != 0;
      D3D12_COMPUTE_PIPELINE_STATE_DESC desc;
      vkd12_pipeline *p;
      vkd12_code code;
      uint64_t name;
      int got;
      pipelines[k] = VK_NULL_HANDLE;
      memset(&code, 0, sizeof(code));
      got = vkd12_code_get(d, c, &infos[k].stage, cached_only, &code);
      if (got > 0)
      {
         worst = VK_PIPELINE_COMPILE_REQUIRED;
         continue;
      }
      p = got ? NULL : (vkd12_pipeline*)calloc(1, sizeof(*p));
      if (!p)
      {
         vkd12_code_done(&code);
         worst = VK_ERROR_OUT_OF_HOST_MEMORY;
         continue;
      }
      p->layout = VKD12_PTR(vkd12_pipeline_layout, infos[k].layout);
      p->bind_point = VK_PIPELINE_BIND_POINT_COMPUTE;
      memset(&desc, 0, sizeof(desc));
      desc.pRootSignature = p->layout->root;
      desc.CS.pShaderBytecode = code.data;
      desc.CS.BytecodeLength = code.size;
      name = vkd12_key_join(code.key, p->layout->key);
      p->state = vkd12_cache_load(c, name, &desc, 1);
      if (p->state)
      {
         retro_atomic_fetch_add_int(&d->counts[2], 1);
         pipelines[k] = VKD12_HANDLE(VkPipeline, p);
      }
      else if (cached_only)
      {
         free(p);
         worst = VK_PIPELINE_COMPILE_REQUIRED;
      }
      else if (FAILED(ID3D12Device_CreateComputePipelineState(d->dev, &desc, &vkd12_iid_pipeline_state, (void**)&p->state)))
      {
         vkd12_refuse(d, "the device refused a compute pipeline");
         free(p);
         worst = VK_ERROR_OUT_OF_DEVICE_MEMORY;
      }
      else
      {
         retro_atomic_fetch_add_int(&d->counts[1], 1);
         vkd12_cache_store(c, name, p->state);
         pipelines[k] = VKD12_HANDLE(VkPipeline, p);
      }
      vkd12_code_done(&code);
   }
   return worst;
}

/* ---- descriptor pools, sets, update templates ---- */

static int vkd12_heap_take(vkd12_device *d, uint32_t count, uint32_t *base)
{
   unsigned i;
   for (i = 0; i < d->n_free_runs; i++)
      if (d->free_runs[i].count >= count)
      {
         *base = d->free_runs[i].base;
         d->free_runs[i].base += count;
         d->free_runs[i].count -= count;
         if (!d->free_runs[i].count)
            d->free_runs[i] = d->free_runs[--d->n_free_runs];
         return 1;
      }
   if (d->heap_used + count > VKD12_HEAP_DESCRIPTORS)
      return 0;
   *base = d->heap_used;
   d->heap_used += count;
   return 1;
}

static void vkd12_heap_give(vkd12_device *d, uint32_t base, uint32_t count)
{
   if (!count)
      return;
   if (base + count == d->heap_used)
      d->heap_used = base;
   else if (d->n_free_runs < VKD12_MAX_FREE_RUNS)
   {
      d->free_runs[d->n_free_runs].base = base;
      d->free_runs[d->n_free_runs++].count = count;
   }
   /* (else lost until the device closes: pools go when it does) */
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_CreateDescriptorPool(VkDevice device, const VkDescriptorPoolCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkDescriptorPool *pool)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   vkd12_pool *p = (vkd12_pool*)calloc(1, sizeof(*p));
   uint32_t i;
   (void)alloc;
   if (!p)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   p->dev = d;
   p->max_sets = info->maxSets;
   for (i = 0; i < info->poolSizeCount; i++)
      if (info->pPoolSizes[i].type != VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC
            && info->pPoolSizes[i].type != VK_DESCRIPTOR_TYPE_SAMPLER)
         p->capacity += info->pPoolSizes[i].descriptorCount;
   p->sets = (vkd12_set*)calloc(p->max_sets ? p->max_sets : 1, sizeof(*p->sets));
   if (!p->sets || !vkd12_heap_take(d, p->capacity, &p->base))
   {
      vkd12_refuse(d, "no room for a descriptor pool");
      free(p->sets);
      free(p);
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }
   *pool = VKD12_HANDLE(VkDescriptorPool, p);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_DestroyDescriptorPool(VkDevice device, VkDescriptorPool pool, const VkAllocationCallbacks *alloc)
{
   vkd12_pool *p = VKD12_PTR(vkd12_pool, pool);
   (void)device;
   (void)alloc;
   if (!p)
      return;
   vkd12_heap_give(p->dev, p->base, p->capacity);
   free(p->sets);
   free(p);
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_ResetDescriptorPool(VkDevice device, VkDescriptorPool pool, VkDescriptorPoolResetFlags flags)
{
   vkd12_pool *p = VKD12_PTR(vkd12_pool, pool);
   (void)device;
   (void)flags;
   p->used = 0;
   p->n_sets = 0;
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_AllocateDescriptorSets(VkDevice device, const VkDescriptorSetAllocateInfo *info,
      VkDescriptorSet *sets)
{
   vkd12_pool *p = VKD12_PTR(vkd12_pool, info->descriptorPool);
   uint32_t i;
   (void)device;
   for (i = 0; i < info->descriptorSetCount; i++)
   {
      const vkd12_set_layout *layout = VKD12_PTR(vkd12_set_layout, info->pSetLayouts[i]);
      vkd12_set *s;
      if (p->n_sets >= p->max_sets || p->used + layout->table_count > p->capacity)
         return VK_ERROR_OUT_OF_POOL_MEMORY;
      s = &p->sets[p->n_sets++];
      memset(s, 0, sizeof(*s));
      s->own = *layout;
      s->layout = &s->own;
      s->sampler_run = -1;
      s->base = p->base + p->used;
      p->used += layout->table_count;
      sets[i] = VKD12_HANDLE(VkDescriptorSet, s);
   }
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_CreateDescriptorUpdateTemplate(VkDevice device,
      const VkDescriptorUpdateTemplateCreateInfo *info, const VkAllocationCallbacks *alloc,
      VkDescriptorUpdateTemplate *update_template)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   vkd12_template *t;
   (void)alloc;
   if (info->descriptorUpdateEntryCount > VKD12_MAX_BINDINGS
         || info->templateType != VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET)
   {
      vkd12_refuse(d, "a descriptor update template of a kind not known here");
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   t = (vkd12_template*)calloc(1, sizeof(*t));
   if (!t)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   t->count = info->descriptorUpdateEntryCount;
   memcpy(t->entries, info->pDescriptorUpdateEntries, t->count * sizeof(t->entries[0]));
   *update_template = VKD12_HANDLE(VkDescriptorUpdateTemplate, t);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_DestroyDescriptorUpdateTemplate(VkDevice device, VkDescriptorUpdateTemplate update_template,
      const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)alloc;
   free(VKD12_PTR(vkd12_template, update_template));
}

/* One buffer descriptor of @set, written into the heap. */
static void vkd12_write_buffer(vkd12_device *d, vkd12_set *set, unsigned binding, unsigned element,
      const VkDescriptorBufferInfo *info)
{
   const vkd12_set_binding *b = &set->layout->bindings[binding];
   vkd12_buffer *buffer = VKD12_PTR(vkd12_buffer, info->buffer);
   const UINT64 range = !buffer ? 0 : info->range == VK_WHOLE_SIZE ? buffer->size - info->offset : info->range;

   if (b->at == VKD12_AT_DYNAMIC)
   {
      set->dynamic[b->slot + element].buffer = buffer;
      set->dynamic[b->slot + element].offset = info->offset;
      return;
   }
   if (b->at != VKD12_AT_TABLE)
      return;
   if (b->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
   {
      /* All of the buffer from there, to a constant buffer's most: the
       * shader's block may be declared longer than what was written. */
      D3D12_CONSTANT_BUFFER_VIEW_DESC view;
      UINT64 size = buffer ? buffer->width - info->offset : 0;
      if (size > 65536)
         size = 65536;
      view.BufferLocation = buffer ? buffer->va + info->offset : 0;
      view.SizeInBytes = (UINT)(size & ~(UINT64)255);
      ID3D12Device_CreateConstantBufferView(d->dev, buffer ? &view : NULL, vkd12_cpu_at(d, set->base + b->slot + element));
      set->needs[binding].state = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
   }
   else
   {
      /* a storage buffer: its bytes, by offset */
      D3D12_UNORDERED_ACCESS_VIEW_DESC view;
      memset(&view, 0, sizeof(view));
      view.Format = DXGI_FORMAT_R32_TYPELESS;
      view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
      view.Buffer.FirstElement = info->offset / 4;
      view.Buffer.NumElements = (UINT)(range / 4);
      view.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
      ID3D12Device_CreateUnorderedAccessView(d->dev, buffer ? buffer->res : NULL, NULL, &view,
            vkd12_cpu_at(d, set->base + b->slot + element));
      set->needs[binding].state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
   }
   set->needs[binding].buffer = buffer;
}

static void vkd12_write_view(vkd12_device *d, vkd12_set *set, unsigned binding, unsigned element, VkBufferView handle)
{
   const vkd12_set_binding *b = &set->layout->bindings[binding];
   const vkd12_buffer_view *v = VKD12_PTR(vkd12_buffer_view, handle);
   const D3D12_CPU_DESCRIPTOR_HANDLE at = vkd12_cpu_at(d, set->base + b->slot + element);
   if (b->at != VKD12_AT_TABLE || !v)
      return;
   if (b->type == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER)
   {
      D3D12_UNORDERED_ACCESS_VIEW_DESC view;
      memset(&view, 0, sizeof(view));
      view.Format = v->format;
      view.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
      view.Buffer.FirstElement = v->offset / v->texel_bytes;
      view.Buffer.NumElements = (UINT)(v->range / v->texel_bytes);
      ID3D12Device_CreateUnorderedAccessView(d->dev, v->buffer->res, NULL, &view, at);
      set->needs[binding].state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
   }
   else
   {
      D3D12_SHADER_RESOURCE_VIEW_DESC view;
      memset(&view, 0, sizeof(view));
      view.Format = v->format;
      view.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
      view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      view.Buffer.FirstElement = v->offset / v->texel_bytes;
      view.Buffer.NumElements = (UINT)(v->range / v->texel_bytes);
      ID3D12Device_CreateShaderResourceView(d->dev, v->buffer->res, &view, at);
      set->needs[binding].state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
   }
   set->needs[binding].buffer = v->buffer;
}

/* An image descriptor of @set: what a shader reads, or a compute shader
 * writes, through @info's view; and its sampler, kept for the set's run
 * of the sampler heap. */
static void vkd12_write_image(vkd12_device *d, vkd12_set *set, unsigned binding, unsigned element,
      const VkDescriptorImageInfo *info)
{
   const vkd12_set_binding *b = &set->layout->bindings[binding];
   const vkd12_image_view *v = VKD12_PTR(vkd12_image_view, info->imageView);
   if (b->at == VKD12_AT_SAMPLERS || b->in_sampler_table)
      set->samplers[b->sampler_slot + element] = b->immutable ? b->immutable : VKD12_PTR(vkd12_sampler, info->sampler);
   if (b->at != VKD12_AT_TABLE || !v)
      return;
   if (b->type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)
   {
      D3D12_UNORDERED_ACCESS_VIEW_DESC view;
      memset(&view, 0, sizeof(view));
      view.Format = v->format;
      view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
      view.Texture2D.MipSlice = v->base_level;
      ID3D12Device_CreateUnorderedAccessView(d->dev, v->image->res, NULL, &view,
            vkd12_cpu_at(d, set->base + b->slot + element));
   }
   else
   {
      D3D12_SHADER_RESOURCE_VIEW_DESC view;
      memset(&view, 0, sizeof(view));
      view.Format = v->format;
      view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      if (v->is_array)
      {
         view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
         view.Texture2DArray.MostDetailedMip = v->base_level;
         view.Texture2DArray.MipLevels = v->levels;
         view.Texture2DArray.FirstArraySlice = v->base_layer;
         view.Texture2DArray.ArraySize = v->layers;
      }
      else
      {
         view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
         view.Texture2D.MostDetailedMip = v->base_level;
         view.Texture2D.MipLevels = v->levels;
      }
      ID3D12Device_CreateShaderResourceView(d->dev, v->image->res, &view, vkd12_cpu_at(d, set->base + b->slot + element));
   }
}

/* The run of the sampler heap that holds @set's samplers, in its order:
 * one a different set of them, made the first time it is met. */
static void vkd12_set_samplers(vkd12_device *d, vkd12_set *set)
{
   const unsigned count = set->layout->sampler_count;
   unsigned i, k;
   for (i = 0; i < d->n_sampler_runs; i++)
      if (d->sampler_runs[i].count == count
            && !memcmp(d->sampler_runs[i].samplers, set->samplers, count * sizeof(set->samplers[0])))
      {
         set->sampler_run = (int)d->sampler_runs[i].base;
         return;
      }
   if (d->n_sampler_runs == VKD12_SAMPLER_RUNS || d->samplers_used + count > VKD12_SAMPLER_DESCRIPTORS)
   {
      vkd12_refuse(d, "more different sets of samplers than there is room for");
      return;
   }
   memset(&d->sampler_runs[d->n_sampler_runs], 0, sizeof(d->sampler_runs[0]));
   memcpy(d->sampler_runs[d->n_sampler_runs].samplers, set->samplers, count * sizeof(set->samplers[0]));
   d->sampler_runs[d->n_sampler_runs].base = (uint16_t)d->samplers_used;
   d->sampler_runs[d->n_sampler_runs].count = (uint16_t)count;
   d->n_sampler_runs++;
   for (k = 0; k < count; k++)
   {
      static const D3D12_SAMPLER_DESC none = { D3D12_FILTER_MIN_MAG_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
         D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, 0.0f, 1, D3D12_COMPARISON_FUNC_NEVER,
         { 0.0f, 0.0f, 0.0f, 0.0f }, 0.0f, 1000.0f };
      D3D12_CPU_DESCRIPTOR_HANDLE at;
      at.ptr = d->sampler_cpu + (SIZE_T)(d->samplers_used + k) * d->sampler_step;
      ID3D12Device_CreateSampler(d->dev, set->samplers[k] ? &set->samplers[k]->desc : &none, at);
   }
   set->sampler_run = (int)d->samplers_used;
   d->samplers_used += count;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_UpdateDescriptorSetWithTemplate(VkDevice device, VkDescriptorSet descriptor_set,
      VkDescriptorUpdateTemplate update_template, const void *data)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   vkd12_set *set = VKD12_PTR(vkd12_set, descriptor_set);
   const vkd12_template *t = VKD12_PTR(vkd12_template, update_template);
   unsigned i, k;
   for (i = 0; i < t->count; i++)
   {
      const VkDescriptorUpdateTemplateEntry *e = &t->entries[i];
      for (k = 0; k < e->descriptorCount; k++)
      {
         const void *at = (const char*)data + e->offset + k * e->stride;
         const unsigned binding = e->dstBinding, element = e->dstArrayElement + k;
         if (binding >= VKD12_MAX_BINDINGS)
            continue;
         switch (e->descriptorType)
         {
            case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
            case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
            case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
               vkd12_write_buffer(d, set, binding, element, (const VkDescriptorBufferInfo*)at);
               break;
            case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
            case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
               vkd12_write_view(d, set, binding, element, *(const VkBufferView*)at);
               break;
            case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
            case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
            case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
            case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
            case VK_DESCRIPTOR_TYPE_SAMPLER:
               vkd12_write_image(d, set, binding, element, (const VkDescriptorImageInfo*)at);
               break;
            default:
               vkd12_refuse(d, "a descriptor of a kind not known here");
               break;
         }
      }
   }
   if (set->layout->sampler_count)
   {
      /* (a sampler the layout has and no update writes) */
      for (i = 0; i < VKD12_MAX_BINDINGS; i++)
         if (set->layout->bindings[i].immutable)
            set->samplers[set->layout->bindings[i].sampler_slot] = set->layout->bindings[i].immutable;
      vkd12_set_samplers(d, set);
   }
}

/* ---- command buffers ---- */

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_CreateCommandPool(VkDevice device, const VkCommandPoolCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkCommandPool *pool)
{
   vkd12_command_pool *p = (vkd12_command_pool*)calloc(1, sizeof(*p));
   (void)info;
   (void)alloc;
   if (!p)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   p->dev = VKD12_PTR(vkd12_device, device);
   *pool = VKD12_HANDLE(VkCommandPool, p);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_DestroyCommandPool(VkDevice device, VkCommandPool pool, const VkAllocationCallbacks *alloc)
{
   vkd12_command_pool *p = VKD12_PTR(vkd12_command_pool, pool);
   vkd12_command_buffer *cb, *next;
   (void)device;
   (void)alloc;
   if (!p)
      return;
   for (cb = p->buffers; cb; cb = next)
   {
      next = cb->next;
      vkd12_release(cb->list);
      vkd12_release(cb->allocator);
      free(cb);
   }
   free(p);
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_ResetCommandPool(VkDevice device, VkCommandPool pool, VkCommandPoolResetFlags flags)
{
   /* (each list's allocator is reset where the list begins again) */
   (void)device;
   (void)pool;
   (void)flags;
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_TrimCommandPool(VkDevice device, VkCommandPool pool, VkCommandPoolTrimFlags flags)
{
   (void)device;
   (void)pool;
   (void)flags;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_AllocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo *info,
      VkCommandBuffer *buffers)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   vkd12_command_pool *p = VKD12_PTR(vkd12_command_pool, info->commandPool);
   uint32_t i;
   for (i = 0; i < info->commandBufferCount; i++)
   {
      vkd12_command_buffer *cb;
      for (cb = p->buffers; cb; cb = cb->next)
         if (cb->free)
            break;
      if (!cb)
      {
         cb = (vkd12_command_buffer*)calloc(1, sizeof(*cb));
         if (!cb)
            return VK_ERROR_OUT_OF_HOST_MEMORY;
         if (FAILED(ID3D12Device_CreateCommandAllocator(d->dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &vkd12_iid_allocator,
                     (void**)&cb->allocator))
               || FAILED(ID3D12Device_CreateCommandList(d->dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, cb->allocator, NULL,
                     &vkd12_iid_list, (void**)&cb->list)))
         {
            vkd12_release(cb->allocator);
            free(cb);
            return VK_ERROR_OUT_OF_DEVICE_MEMORY;
         }
         ID3D12GraphicsCommandList_Close(cb->list);
         cb->dev = d;
         cb->pool = p;
         cb->next = p->buffers;
         p->buffers = cb;
      }
      cb->free = 0;
      buffers[i] = VKD12_HANDLE(VkCommandBuffer, cb);
   }
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_FreeCommandBuffers(VkDevice device, VkCommandPool pool, uint32_t count,
      const VkCommandBuffer *buffers)
{
   uint32_t i;
   (void)device;
   (void)pool;
   for (i = 0; i < count; i++)
      if (buffers[i])
         VKD12_PTR(vkd12_command_buffer, buffers[i])->free = 1;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_BeginCommandBuffer(VkCommandBuffer buffer, const VkCommandBufferBeginInfo *info)
{
   vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, buffer);
   ID3D12DescriptorHeap *heaps[2];
   (void)info;
   if (FAILED(vkd12_list_begin(cb->dev, cb->allocator, cb->list, cb->executed_value)))
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   heaps[0] = cb->dev->heap;
   heaps[1] = cb->dev->sampler_heap;
   ID3D12GraphicsCommandList_SetDescriptorHeaps(cb->list, 2, heaps);
   cb->open = 1;
   memset(cb->bound, 0, sizeof(cb->bound));
   memset(cb->vertex_buffers, 0, sizeof(cb->vertex_buffers));
   cb->vertex_dirty = 0;
   cb->pass = NULL;
   cb->framebuffer = NULL;
   /* every buffer is in the common state again */
   if (!++cb->generation)
   {
      memset(cb->tracked, 0, sizeof(cb->tracked));
      cb->generation = 1;
   }
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_EndCommandBuffer(VkCommandBuffer buffer)
{
   vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, buffer);
   cb->open = 0;
   return SUCCEEDED(ID3D12GraphicsCommandList_Close(cb->list)) ? VK_SUCCESS : VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

/* @buffer in @state for what the list does next. A buffer is in the
 * common state where a list begins, and its first use there needs no
 * transition: D3D12 promotes it. */
static void vkd12_need(vkd12_command_buffer *cb, vkd12_buffer *buffer, D3D12_RESOURCE_STATES state)
{
   unsigned at = (unsigned)(((uintptr_t)buffer >> 4) * 2654435761u) & (VKD12_TRACKED_BUFFERS - 1), probes;
   for (probes = 0; probes < VKD12_TRACKED_BUFFERS; probes++, at = (at + 1) & (VKD12_TRACKED_BUFFERS - 1))
   {
      if (cb->tracked[at].generation != cb->generation)
      {
         cb->tracked[at].buffer = buffer;
         cb->tracked[at].generation = cb->generation;
         cb->tracked[at].state = state;
         return;
      }
      if (cb->tracked[at].buffer == buffer)
      {
         D3D12_RESOURCE_BARRIER barrier;
         if (cb->tracked[at].state == state)
            return;
         memset(&barrier, 0, sizeof(barrier));
         barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
         barrier.Transition.pResource = buffer->res;
         barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
         barrier.Transition.StateBefore = cb->tracked[at].state;
         barrier.Transition.StateAfter = state;
         ID3D12GraphicsCommandList_ResourceBarrier(cb->list, 1, &barrier);
         cb->tracked[at].state = state;
         return;
      }
   }
   vkd12_refuse(cb->dev, "a command buffer uses more buffers than a list tracks");
}

static VKAPI_ATTR void VKAPI_CALL vkd12_CmdBindPipeline(VkCommandBuffer buffer, VkPipelineBindPoint bind_point, VkPipeline pipeline)
{
   vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, buffer);
   const unsigned point = bind_point == VK_PIPELINE_BIND_POINT_COMPUTE;
   cb->bound[point].pipeline = VKD12_PTR(vkd12_pipeline, pipeline);
   cb->bound[point].pipeline_dirty = 1;
   if (!point)
      cb->vertex_dirty = 1;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_CmdBindDescriptorSets(VkCommandBuffer buffer, VkPipelineBindPoint bind_point,
      VkPipelineLayout layout, uint32_t first, uint32_t count, const VkDescriptorSet *sets, uint32_t offset_count,
      const uint32_t *offsets)
{
   vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, buffer);
   const unsigned point = bind_point == VK_PIPELINE_BIND_POINT_COMPUTE;
   uint32_t i, used = 0;
   (void)layout;
   for (i = 0; i < count && first + i < VKD12_MAX_SETS; i++)
   {
      vkd12_set *s = VKD12_PTR(vkd12_set, sets[i]);
      unsigned k;
      cb->bound[point].sets[first + i] = s;
      cb->bound[point].dirty_sets |= 1u << (first + i);
      /* the dynamic offsets come in the order of the bindings */
      for (k = 0; s && k < s->layout->dynamic_count; k++)
         cb->bound[point].offsets[first + i][k] = used < offset_count ? offsets[used++] : 0;
   }
}

static VKAPI_ATTR void VKAPI_CALL vkd12_CmdPushConstants(VkCommandBuffer buffer, VkPipelineLayout layout, VkShaderStageFlags stages,
      uint32_t offset, uint32_t size, const void *values)
{
   vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, buffer);
   (void)layout;
   (void)stages;
   if (offset + size > VKD12_MAX_PUSH_BYTES)
      return;
   memcpy((char*)cb->push + offset, values, size);
   cb->bound[0].push_dirty = cb->bound[1].push_dirty = 1;
}

/* What a draw (@point 0) or a dispatch (1) reads, set on the list: only
 * what changed since the last one. */
static int vkd12_flush(vkd12_command_buffer *cb, unsigned point)
{
   const vkd12_pipeline *p = cb->bound[point].pipeline;
   const vkd12_pipeline_layout *l;
   unsigned set, k;
   if (!p)
      return 0;
   l = p->layout;
   if (cb->bound[point].root_set != l)
   {
      if (point)
         ID3D12GraphicsCommandList_SetComputeRootSignature(cb->list, l->root);
      else
         ID3D12GraphicsCommandList_SetGraphicsRootSignature(cb->list, l->root);
      cb->bound[point].root_set = l;
      cb->bound[point].dirty_sets = (1u << VKD12_MAX_SETS) - 1u;
      cb->bound[point].push_dirty = 1;
   }
   if (cb->bound[point].pipeline_dirty)
   {
      ID3D12GraphicsCommandList_SetPipelineState(cb->list, p->state);
      if (!point)
         ID3D12GraphicsCommandList_IASetPrimitiveTopology(cb->list, p->topology);
      cb->bound[point].pipeline_dirty = 0;
   }
   for (set = 0; set < l->set_count; set++)
   {
      const vkd12_set *s = cb->bound[point].sets[set];
      unsigned binding;
      if (!s)
         continue;
      /* (a buffer may have been put to another use since) */
      for (binding = 0; binding < VKD12_MAX_BINDINGS; binding++)
         if (s->needs[binding].buffer)
            vkd12_need(cb, s->needs[binding].buffer, s->needs[binding].state);
      for (k = 0; k < s->layout->dynamic_count; k++)
         if (s->dynamic[k].buffer)
            vkd12_need(cb, s->dynamic[k].buffer, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
      if (!(cb->bound[point].dirty_sets & (1u << set)))
         continue;
      if (l->param_table[set] >= 0)
      {
         D3D12_GPU_DESCRIPTOR_HANDLE h;
         h.ptr = cb->dev->heap_gpu + (UINT64)s->base * cb->dev->heap_step;
         if (point)
            ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(cb->list, (UINT)l->param_table[set], h);
         else
            ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(cb->list, (UINT)l->param_table[set], h);
      }
      if (l->param_samplers[set] >= 0 && s->sampler_run >= 0)
      {
         D3D12_GPU_DESCRIPTOR_HANDLE h;
         h.ptr = cb->dev->sampler_gpu + (UINT64)s->sampler_run * cb->dev->sampler_step;
         if (point)
            ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(cb->list, (UINT)l->param_samplers[set], h);
         else
            ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(cb->list, (UINT)l->param_samplers[set], h);
      }
      for (k = 0; k < s->layout->dynamic_count; k++)
         if (l->param_dynamic[set][k] >= 0 && s->dynamic[k].buffer)
         {
            const UINT64 at = s->dynamic[k].buffer->va + s->dynamic[k].offset + cb->bound[point].offsets[set][k];
            if (point)
               ID3D12GraphicsCommandList_SetComputeRootConstantBufferView(cb->list, (UINT)l->param_dynamic[set][k], at);
            else
               ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(cb->list, (UINT)l->param_dynamic[set][k], at);
         }
   }
   cb->bound[point].dirty_sets = 0;
   if (cb->bound[point].push_dirty && l->param_push >= 0)
   {
      if (point)
         ID3D12GraphicsCommandList_SetComputeRoot32BitConstants(cb->list, (UINT)l->param_push, l->push_words, cb->push, 0);
      else
         ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(cb->list, (UINT)l->param_push, l->push_words, cb->push, 0);
   }
   cb->bound[point].push_dirty = 0;
   return 1;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_CmdDispatch(VkCommandBuffer buffer, uint32_t x, uint32_t y, uint32_t z)
{
   vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, buffer);
   if (vkd12_flush(cb, 1))
      ID3D12GraphicsCommandList_Dispatch(cb->list, x, y, z);
}

static VKAPI_ATTR void VKAPI_CALL vkd12_CmdDispatchIndirect(VkCommandBuffer buffer, VkBuffer arguments, VkDeviceSize offset)
{
   vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, buffer);
   vkd12_buffer *b = VKD12_PTR(vkd12_buffer, arguments);
   if (!vkd12_flush(cb, 1))
      return;
   vkd12_need(cb, b, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
   ID3D12GraphicsCommandList_ExecuteIndirect(cb->list, cb->dev->dispatch_signature, 1, b->res, offset, NULL, 0);
}

static VKAPI_ATTR void VKAPI_CALL vkd12_CmdCopyBuffer(VkCommandBuffer buffer, VkBuffer source, VkBuffer destination,
      uint32_t count, const VkBufferCopy *regions)
{
   vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, buffer);
   vkd12_buffer *src = VKD12_PTR(vkd12_buffer, source), *dst = VKD12_PTR(vkd12_buffer, destination);
   uint32_t i;
   vkd12_need(cb, src, D3D12_RESOURCE_STATE_COPY_SOURCE);
   vkd12_need(cb, dst, D3D12_RESOURCE_STATE_COPY_DEST);
   for (i = 0; i < count; i++)
      ID3D12GraphicsCommandList_CopyBufferRegion(cb->list, dst->res, regions[i].dstOffset, src->res, regions[i].srcOffset,
            regions[i].size);
}

/* A megabyte of @value, to copy from: D3D12 fills no buffer. One is made
 * the first time a value is asked for (the renderer's are few, at load). */
static ID3D12Resource *vkd12_fill_source(vkd12_device *d, uint32_t value)
{
   D3D12_HEAP_PROPERTIES heap;
   D3D12_RESOURCE_DESC desc;
   ID3D12Resource *res = NULL;
   uint32_t *at = NULL;
   unsigned i;
   for (i = 0; i < d->n_fills; i++)
      if (d->fills[i].value == value)
         return d->fills[i].res;
   if (d->n_fills == VKD12_FILL_PATTERNS)
      return NULL;
   memset(&heap, 0, sizeof(heap));
   heap.Type = D3D12_HEAP_TYPE_UPLOAD;
   vkd12_buffer_desc(&desc, VKD12_FILL_BYTES, 0);
   if (FAILED(ID3D12Device_CreateCommittedResource(d->dev, &heap, D3D12_HEAP_FLAG_NONE, &desc,
               D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &vkd12_iid_resource, (void**)&res))
         || FAILED(ID3D12Resource_Map(res, 0, NULL, (void**)&at)))
   {
      vkd12_release(res);
      return NULL;
   }
   for (i = 0; i < VKD12_FILL_BYTES / 4; i++)
      at[i] = value;
   ID3D12Resource_Unmap(res, 0, NULL);
   d->fills[d->n_fills].res = res;
   d->fills[d->n_fills++].value = value;
   return res;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_CmdFillBuffer(VkCommandBuffer buffer, VkBuffer destination, VkDeviceSize offset,
      VkDeviceSize size, uint32_t value)
{
   vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, buffer);
   vkd12_buffer *dst = VKD12_PTR(vkd12_buffer, destination);
   ID3D12Resource *from = vkd12_fill_source(cb->dev, value);
   if (size == VK_WHOLE_SIZE)
      size = (dst->size - offset) & ~(VkDeviceSize)3;
   if (!from)
   {
      vkd12_refuse(cb->dev, "a buffer filled with one value too many");
      return;
   }
   vkd12_need(cb, dst, D3D12_RESOURCE_STATE_COPY_DEST);
   while (size)
   {
      const VkDeviceSize n = size < VKD12_FILL_BYTES ? size : VKD12_FILL_BYTES;
      ID3D12GraphicsCommandList_CopyBufferRegion(cb->list, dst->res, offset, from, 0, n);
      offset += n;
      size -= n;
   }
}

static VKAPI_ATTR void VKAPI_CALL vkd12_CmdPipelineBarrier(VkCommandBuffer buffer, VkPipelineStageFlags src_stages,
      VkPipelineStageFlags dst_stages, VkDependencyFlags flags, uint32_t memory_count, const VkMemoryBarrier *memory,
      uint32_t buffer_count, const VkBufferMemoryBarrier *buffers, uint32_t image_count, const VkImageMemoryBarrier *images)
{
   vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, buffer);
   uint32_t i;
   (void)src_stages;
   (void)dst_stages;
   (void)flags;
   (void)memory;
   (void)buffers;
   /* what a later dispatch reads of an earlier one's writes: D3D12 orders
    * the two where it is told to */
   if (memory_count || buffer_count)
   {
      D3D12_RESOURCE_BARRIER barrier;
      memset(&barrier, 0, sizeof(barrier));
      barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
      ID3D12GraphicsCommandList_ResourceBarrier(cb->list, 1, &barrier);
   }
   /* an image's layout is a state: from the one it is in, whatever the
    * old layout says */
   for (i = 0; i < image_count; i++)
   {
      vkd12_image *image = VKD12_PTR(vkd12_image, images[i].image);
      vkd12_image_to(cb->list, image, vkd12_layout_state(image, images[i].newLayout));
   }
}

/* ---- render passes and drawing ---- */

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_CreateRenderPass(VkDevice device, const VkRenderPassCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkRenderPass *pass)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   vkd12_render_pass *p;
   const VkSubpassDescription *sub = info->pSubpasses;
   uint32_t i;
   (void)alloc;
   if (info->subpassCount != 1 || info->attachmentCount > VKD12_MAX_ATTACHMENTS || sub->colorAttachmentCount > 8)
   {
      vkd12_refuse(d, "a render pass of more than one subpass");
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   p = (vkd12_render_pass*)calloc(1, sizeof(*p));
   if (!p)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   p->count = info->attachmentCount;
   for (i = 0; i < p->count; i++)
   {
      p->attachments[i].format = info->pAttachments[i].format;
      p->attachments[i].clear = info->pAttachments[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR;
      p->attachments[i].final_layout = info->pAttachments[i].finalLayout;
   }
   for (i = 0; i < sub->colorAttachmentCount; i++)
      if (sub->pColorAttachments[i].attachment != VK_ATTACHMENT_UNUSED)
         p->color[p->color_count++] = (uint8_t)sub->pColorAttachments[i].attachment;
   p->depth = sub->pDepthStencilAttachment && sub->pDepthStencilAttachment->attachment != VK_ATTACHMENT_UNUSED
      ? (int)sub->pDepthStencilAttachment->attachment : -1;
   *pass = VKD12_HANDLE(VkRenderPass, p);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_DestroyRenderPass(VkDevice device, VkRenderPass pass, const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)alloc;
   free(VKD12_PTR(vkd12_render_pass, pass));
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_CreateFramebuffer(VkDevice device, const VkFramebufferCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkFramebuffer *framebuffer)
{
   vkd12_framebuffer *f = (vkd12_framebuffer*)calloc(1, sizeof(*f));
   uint32_t i;
   (void)device;
   (void)alloc;
   if (!f || info->attachmentCount > VKD12_MAX_ATTACHMENTS)
   {
      free(f);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   f->count = info->attachmentCount;
   for (i = 0; i < f->count; i++)
      f->views[i] = VKD12_PTR(vkd12_image_view, info->pAttachments[i]);
   *framebuffer = VKD12_HANDLE(VkFramebuffer, f);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_DestroyFramebuffer(VkDevice device, VkFramebuffer framebuffer, const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)alloc;
   free(VKD12_PTR(vkd12_framebuffer, framebuffer));
}

static VKAPI_ATTR void VKAPI_CALL vkd12_CmdBeginRenderPass(VkCommandBuffer buffer, const VkRenderPassBeginInfo *info,
      VkSubpassContents contents)
{
   vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, buffer);
   const vkd12_render_pass *p = VKD12_PTR(vkd12_render_pass, info->renderPass);
   const vkd12_framebuffer *f = VKD12_PTR(vkd12_framebuffer, info->framebuffer);
   D3D12_CPU_DESCRIPTOR_HANDLE colors[8], depth;
   unsigned i;
   (void)contents;
   cb->pass = p;
   cb->framebuffer = f;
   depth.ptr = 0;
   /* what Vulkan moves into the layouts it is drawn to in, by itself */
   for (i = 0; i < p->color_count; i++)
   {
      const vkd12_image_view *v = f->views[p->color[i]];
      vkd12_image_to(cb->list, v->image, D3D12_RESOURCE_STATE_RENDER_TARGET);
      colors[i] = vkd12_target_at(cb->dev, 0, v->target);
   }
   if (p->depth >= 0)
   {
      const vkd12_image_view *v = f->views[p->depth];
      vkd12_image_to(cb->list, v->image, D3D12_RESOURCE_STATE_DEPTH_WRITE);
      depth = vkd12_target_at(cb->dev, 1, v->target);
   }
   ID3D12GraphicsCommandList_OMSetRenderTargets(cb->list, p->color_count, colors, FALSE, p->depth >= 0 ? &depth : NULL);
   for (i = 0; i < p->color_count; i++)
   {
      const unsigned a = p->color[i];
      if (p->attachments[a].clear && a < info->clearValueCount)
      {
         const VkClearColorValue *c = &info->pClearValues[a].color;
         FLOAT rgba[4];
         unsigned k;
         /* (an integer target takes its value as numbers all the same) */
         const int is_integer = p->attachments[a].format == VK_FORMAT_R8G8B8A8_UINT
            || p->attachments[a].format == VK_FORMAT_R8_UINT;
         for (k = 0; k < 4; k++)
            rgba[k] = is_integer ? (FLOAT)c->uint32[k] : c->float32[k];
         ID3D12GraphicsCommandList_ClearRenderTargetView(cb->list, colors[i], rgba, 0, NULL);
      }
   }
   if (p->depth >= 0 && p->attachments[p->depth].clear && (unsigned)p->depth < info->clearValueCount)
      ID3D12GraphicsCommandList_ClearDepthStencilView(cb->list, depth, D3D12_CLEAR_FLAG_DEPTH,
            info->pClearValues[p->depth].depthStencil.depth, 0, 0, NULL);
}

static VKAPI_ATTR void VKAPI_CALL vkd12_CmdEndRenderPass(VkCommandBuffer buffer)
{
   vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, buffer);
   unsigned i;
   if (!cb->pass)
      return;
   /* and into the layouts the pass leaves its attachments in */
   for (i = 0; i < cb->pass->count; i++)
   {
      vkd12_image *image = cb->framebuffer->views[i]->image;
      vkd12_image_to(cb->list, image, vkd12_layout_state(image, cb->pass->attachments[i].final_layout));
   }
   cb->pass = NULL;
   cb->framebuffer = NULL;
}

static D3D12_BLEND vkd12_blend(VkBlendFactor factor)
{
   static const uint8_t map[15] = {
      D3D12_BLEND_ZERO, D3D12_BLEND_ONE, D3D12_BLEND_SRC_COLOR, D3D12_BLEND_INV_SRC_COLOR, D3D12_BLEND_DEST_COLOR,
      D3D12_BLEND_INV_DEST_COLOR, D3D12_BLEND_SRC_ALPHA, D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_DEST_ALPHA,
      D3D12_BLEND_INV_DEST_ALPHA, D3D12_BLEND_BLEND_FACTOR, D3D12_BLEND_INV_BLEND_FACTOR, D3D12_BLEND_BLEND_FACTOR,
      D3D12_BLEND_INV_BLEND_FACTOR, D3D12_BLEND_SRC_ALPHA_SAT };
   return (unsigned)factor < 15 ? (D3D12_BLEND)map[factor] : D3D12_BLEND_ONE;
}

static D3D12_STENCIL_OP vkd12_stencil(VkStencilOp op)
{
   static const uint8_t map[8] = {
      D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_ZERO, D3D12_STENCIL_OP_REPLACE, D3D12_STENCIL_OP_INCR_SAT,
      D3D12_STENCIL_OP_DECR_SAT, D3D12_STENCIL_OP_INVERT, D3D12_STENCIL_OP_INCR, D3D12_STENCIL_OP_DECR };
   return (unsigned)op < 8 ? (D3D12_STENCIL_OP)map[op] : D3D12_STENCIL_OP_KEEP;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_CreateGraphicsPipelines(VkDevice device, VkPipelineCache cache, uint32_t count,
      const VkGraphicsPipelineCreateInfo *infos, const VkAllocationCallbacks *alloc, VkPipeline *pipelines)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   vkd12_pipeline_cache *c = VKD12_PTR(vkd12_pipeline_cache, cache);
   VkResult worst = VK_SUCCESS;
   uint32_t k;
   (void)alloc;
   for (k = 0; k < count; k++)
   {
      const VkGraphicsPipelineCreateInfo *info = &infos[k];
      const int cached_only = (info->flags & VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT) != 0;
      const vkd12_render_pass *pass = VKD12_PTR(vkd12_render_pass, info->renderPass);
      D3D12_GRAPHICS_PIPELINE_STATE_DESC desc;
      D3D12_INPUT_ELEMENT_DESC elements[16];
      vkd12_pipeline *p;
      vkd12_code vertex, pixel;
      uint64_t name;
      uint32_t i, j;
      int failed = 0, missing = 0;

      pipelines[k] = VK_NULL_HANDLE;
      memset(&vertex, 0, sizeof(vertex));
      memset(&pixel, 0, sizeof(pixel));
      memset(&desc, 0, sizeof(desc));
      p = (vkd12_pipeline*)calloc(1, sizeof(*p));
      if (!p)
         return VK_ERROR_OUT_OF_HOST_MEMORY;
      p->layout = VKD12_PTR(vkd12_pipeline_layout, info->layout);
      p->bind_point = VK_PIPELINE_BIND_POINT_GRAPHICS;
      for (i = 0; i < info->stageCount && !failed && !missing; i++)
      {
         vkd12_code *code = info->pStages[i].stage == VK_SHADER_STAGE_VERTEX_BIT ? &vertex
            : info->pStages[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT ? &pixel : NULL;
         const int got = code ? vkd12_code_get(d, c, &info->pStages[i], cached_only, code) : -1;
         if (got > 0)
            missing = 1;
         else if (got < 0)
            failed = 1;
      }
      if (missing)
      {
         /* (the cache has no such shader: nothing is compiled here) */
         vkd12_code_done(&vertex);
         vkd12_code_done(&pixel);
         free(p);
         worst = VK_PIPELINE_COMPILE_REQUIRED;
         continue;
      }
      desc.SampleMask = 0xffffffffu;
      desc.SampleDesc.Count = 1;

      /* a vertex attribute at location L is TEXCOORD L (spvg_dxil.c) */
      if (info->pVertexInputState)
      {
         const VkPipelineVertexInputStateCreateInfo *vi = info->pVertexInputState;
         for (i = 0; i < vi->vertexAttributeDescriptionCount && i < 16; i++)
         {
            const VkVertexInputAttributeDescription *a = &vi->pVertexAttributeDescriptions[i];
            memset(&elements[i], 0, sizeof(elements[i]));
            elements[i].SemanticName = "TEXCOORD";
            elements[i].SemanticIndex = a->location;
            elements[i].Format = vkd12_format(a->format, NULL, NULL, NULL);
            elements[i].InputSlot = a->binding;
            elements[i].AlignedByteOffset = a->offset;
            elements[i].InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
            for (j = 0; j < vi->vertexBindingDescriptionCount; j++)
               if (     vi->pVertexBindingDescriptions[j].binding == a->binding
                     && vi->pVertexBindingDescriptions[j].inputRate == VK_VERTEX_INPUT_RATE_INSTANCE)
               {
                  elements[i].InputSlotClass       = D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA;
                  elements[i].InstanceDataStepRate = 1;
               }
            if (!elements[i].Format)
               failed = 1;
         }
         desc.InputLayout.NumElements = i;
         for (i = 0; i < vi->vertexBindingDescriptionCount; i++)
            if (vi->pVertexBindingDescriptions[i].binding < VKD12_MAX_VERTEX_BUFFERS)
               p->strides[vi->pVertexBindingDescriptions[i].binding] = vi->pVertexBindingDescriptions[i].stride;
      }
      switch (info->pInputAssemblyState ? info->pInputAssemblyState->topology : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
      {
         case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP:
            p->topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
            desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            break;
         case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST:
            p->topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
            desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
            break;
         default:
            failed = 1;
            break;
      }
      desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
      desc.RasterizerState.DepthClipEnable = TRUE;
      if (info->pRasterizationState)
      {
         const VkPipelineRasterizationStateCreateInfo *r = info->pRasterizationState;
         desc.RasterizerState.CullMode = r->cullMode == VK_CULL_MODE_BACK_BIT ? D3D12_CULL_MODE_BACK
            : r->cullMode == VK_CULL_MODE_FRONT_BIT ? D3D12_CULL_MODE_FRONT : D3D12_CULL_MODE_NONE;
         /* (the position's y is negated and the picture is the same one:
          * a triangle turns on the screen as it does on Vulkan) */
         desc.RasterizerState.FrontCounterClockwise = r->frontFace == VK_FRONT_FACE_COUNTER_CLOCKWISE;
      }
      else
         desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
      desc.NumRenderTargets = pass->color_count;
      for (i = 0; i < pass->color_count; i++)
      {
         D3D12_RENDER_TARGET_BLEND_DESC *to = &desc.BlendState.RenderTarget[i];
         vkd12_format(pass->attachments[pass->color[i]].format, &desc.RTVFormats[i], NULL, NULL);
         to->RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
         to->SrcBlend = to->SrcBlendAlpha = D3D12_BLEND_ONE;
         to->DestBlend = to->DestBlendAlpha = D3D12_BLEND_ZERO;
         to->BlendOp = to->BlendOpAlpha = D3D12_BLEND_OP_ADD;
         if (info->pColorBlendState && i < info->pColorBlendState->attachmentCount)
         {
            const VkPipelineColorBlendAttachmentState *from = &info->pColorBlendState->pAttachments[i];
            to->RenderTargetWriteMask = (UINT8)(from->colorWriteMask & 15u);
            to->BlendEnable = from->blendEnable != 0;
            if (to->BlendEnable)
            {
               to->SrcBlend = vkd12_blend(from->srcColorBlendFactor);
               to->DestBlend = vkd12_blend(from->dstColorBlendFactor);
               to->SrcBlendAlpha = vkd12_blend(from->srcAlphaBlendFactor);
               to->DestBlendAlpha = vkd12_blend(from->dstAlphaBlendFactor);
               /* (add, subtract, reverse subtract, min, max: one more in D3D12) */
               to->BlendOp = (D3D12_BLEND_OP)(from->colorBlendOp + 1);
               to->BlendOpAlpha = (D3D12_BLEND_OP)(from->alphaBlendOp + 1);
               if (from->colorBlendOp > VK_BLEND_OP_MAX || from->alphaBlendOp > VK_BLEND_OP_MAX)
                  failed = 1;
            }
         }
      }
      desc.BlendState.IndependentBlendEnable = pass->color_count > 1;
      if (pass->depth >= 0)
      {
         vkd12_format(pass->attachments[pass->depth].format, &desc.DSVFormat, NULL, NULL);
         if (info->pDepthStencilState)
         {
            const VkPipelineDepthStencilStateCreateInfo *ds = info->pDepthStencilState;
            desc.DepthStencilState.DepthEnable = ds->depthTestEnable != 0 || ds->depthWriteEnable != 0;
            desc.DepthStencilState.DepthWriteMask = ds->depthWriteEnable ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
            /* (never, less, equal, ...: one more in D3D12) */
            desc.DepthStencilState.DepthFunc = ds->depthTestEnable ? (D3D12_COMPARISON_FUNC)(ds->depthCompareOp + 1)
               : D3D12_COMPARISON_FUNC_ALWAYS;
            if (ds->stencilTestEnable)
            {
               desc.DepthStencilState.StencilEnable = TRUE;
               desc.DepthStencilState.StencilReadMask = 0xff;
               desc.DepthStencilState.StencilWriteMask = 0xff;
               desc.DepthStencilState.FrontFace.StencilFunc = (D3D12_COMPARISON_FUNC)(ds->front.compareOp + 1);
               desc.DepthStencilState.FrontFace.StencilPassOp = vkd12_stencil(ds->front.passOp);
               desc.DepthStencilState.FrontFace.StencilFailOp = vkd12_stencil(ds->front.failOp);
               desc.DepthStencilState.FrontFace.StencilDepthFailOp = vkd12_stencil(ds->front.depthFailOp);
               desc.DepthStencilState.BackFace.StencilFunc = (D3D12_COMPARISON_FUNC)(ds->back.compareOp + 1);
               desc.DepthStencilState.BackFace.StencilPassOp = vkd12_stencil(ds->back.passOp);
               desc.DepthStencilState.BackFace.StencilFailOp = vkd12_stencil(ds->back.failOp);
               desc.DepthStencilState.BackFace.StencilDepthFailOp = vkd12_stencil(ds->back.depthFailOp);
            }
         }
      }
      /* its name: the state before anything in it points anywhere, the
       * vertex layout, the shaders and the root signature */
      name = vkd12_key_bytes(vkd12_key_seed(), &desc, sizeof(desc));
      for (i = 0; i < desc.InputLayout.NumElements; i++)
      {
         name = vkd12_key_word(name, elements[i].SemanticIndex);
         name = vkd12_key_word(name, (uint32_t)elements[i].Format);
         name = vkd12_key_word(name, elements[i].InputSlot);
         name = vkd12_key_word(name, elements[i].AlignedByteOffset);
      }
      name = vkd12_key_join(vkd12_key_join(vkd12_key_join(name, vertex.key), pixel.key), p->layout->key);
      if (desc.InputLayout.NumElements)
         desc.InputLayout.pInputElementDescs = elements;
      desc.pRootSignature = p->layout->root;
      desc.VS.pShaderBytecode = vertex.data;
      desc.VS.BytecodeLength = vertex.size;
      desc.PS.pShaderBytecode = pixel.data;
      desc.PS.BytecodeLength = pixel.size;
      if (failed)
         vkd12_refuse(d, "a graphics pipeline of a kind not known here");
      else
      {
         p->state = vkd12_cache_load(c, name, &desc, 0);
         if (p->state)
            retro_atomic_fetch_add_int(&d->counts[2], 1);
         else if (cached_only)
            missing = 1;
         else
         {
            if (FAILED(ID3D12Device_CreateGraphicsPipelineState(d->dev, &desc, &vkd12_iid_pipeline_state, (void**)&p->state)))
            {
               vkd12_refuse(d, "the device refused a graphics pipeline");
               failed = 1;
            }
            else
            {
               retro_atomic_fetch_add_int(&d->counts[1], 1);
               vkd12_cache_store(c, name, p->state);
            }
         }
      }
      vkd12_code_done(&vertex);
      vkd12_code_done(&pixel);
      if (missing)
      {
         free(p);
         worst = VK_PIPELINE_COMPILE_REQUIRED;
      }
      else if (failed)
      {
         free(p);
         worst = VK_ERROR_OUT_OF_DEVICE_MEMORY;
      }
      else
         pipelines[k] = VKD12_HANDLE(VkPipeline, p);
   }
   return worst;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_CmdSetViewport(VkCommandBuffer buffer, uint32_t first, uint32_t count, const VkViewport *viewports)
{
   vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, buffer);
   D3D12_VIEWPORT v;
   if (first || !count)
      return;
   v.TopLeftX = viewports[0].x;
   v.TopLeftY = viewports[0].y;
   v.Width = viewports[0].width;
   v.Height = viewports[0].height;
   v.MinDepth = viewports[0].minDepth;
   v.MaxDepth = viewports[0].maxDepth;
   ID3D12GraphicsCommandList_RSSetViewports(cb->list, 1, &v);
}

static VKAPI_ATTR void VKAPI_CALL vkd12_CmdSetScissor(VkCommandBuffer buffer, uint32_t first, uint32_t count, const VkRect2D *scissors)
{
   vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, buffer);
   D3D12_RECT r;
   if (first || !count)
      return;
   r.left = scissors[0].offset.x;
   r.top = scissors[0].offset.y;
   r.right = scissors[0].offset.x + (LONG)scissors[0].extent.width;
   r.bottom = scissors[0].offset.y + (LONG)scissors[0].extent.height;
   ID3D12GraphicsCommandList_RSSetScissorRects(cb->list, 1, &r);
}

static VKAPI_ATTR void VKAPI_CALL vkd12_CmdBindVertexBuffers(VkCommandBuffer buffer, uint32_t first, uint32_t count,
      const VkBuffer *buffers, const VkDeviceSize *offsets)
{
   vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, buffer);
   uint32_t i;
   for (i = 0; i < count && first + i < VKD12_MAX_VERTEX_BUFFERS; i++)
   {
      cb->vertex_buffers[first + i].buffer = VKD12_PTR(vkd12_buffer, buffers[i]);
      cb->vertex_buffers[first + i].offset = offsets[i];
   }
   cb->vertex_dirty = 1;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_CmdDraw(VkCommandBuffer buffer, uint32_t vertices, uint32_t instances, uint32_t first_vertex,
      uint32_t first_instance)
{
   vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, buffer);
   unsigned i;
   if (!vkd12_flush(cb, 0))
      return;
   for (i = 0; i < VKD12_MAX_VERTEX_BUFFERS; i++)
      if (cb->vertex_buffers[i].buffer)
         vkd12_need(cb, cb->vertex_buffers[i].buffer, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
   if (cb->vertex_dirty)
   {
      const vkd12_pipeline *p = cb->bound[0].pipeline;
      for (i = 0; i < VKD12_MAX_VERTEX_BUFFERS; i++)
         if (cb->vertex_buffers[i].buffer && p->strides[i])
         {
            D3D12_VERTEX_BUFFER_VIEW view;
            view.BufferLocation = cb->vertex_buffers[i].buffer->va + cb->vertex_buffers[i].offset;
            view.SizeInBytes = (UINT)(cb->vertex_buffers[i].buffer->width - cb->vertex_buffers[i].offset);
            view.StrideInBytes = p->strides[i];
            ID3D12GraphicsCommandList_IASetVertexBuffers(cb->list, i, 1, &view);
         }
      cb->vertex_dirty = 0;
   }
   ID3D12GraphicsCommandList_DrawInstanced(cb->list, vertices, instances, first_vertex, first_instance);
}

/* ---- copies into images, and clears ---- */

static VKAPI_ATTR void VKAPI_CALL vkd12_CmdCopyBufferToImage(VkCommandBuffer buffer, VkBuffer source, VkImage destination,
      VkImageLayout layout, uint32_t count, const VkBufferImageCopy *regions)
{
   vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, buffer);
   vkd12_buffer *src = VKD12_PTR(vkd12_buffer, source);
   vkd12_image *dst = VKD12_PTR(vkd12_image, destination);
   unsigned bytes = 0;
   uint32_t i;
   (void)layout;
   vkd12_format(dst->format, NULL, NULL, &bytes);
   vkd12_need(cb, src, D3D12_RESOURCE_STATE_COPY_SOURCE);
   for (i = 0; i < count; i++)
   {
      const VkBufferImageCopy *r = &regions[i];
      const uint32_t row_texels = r->bufferRowLength ? r->bufferRowLength : r->imageExtent.width;
      D3D12_TEXTURE_COPY_LOCATION from, to;
      uint32_t y;
      memset(&to, 0, sizeof(to));
      to.pResource = dst->res;
      to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      to.SubresourceIndex = r->imageSubresource.mipLevel + r->imageSubresource.baseArrayLayer * dst->levels;
      memset(&from, 0, sizeof(from));
      from.pResource = src->res;
      from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
      from.PlacedFootprint.Footprint.Format = dst->made_as == DXGI_FORMAT_R8G8B8A8_TYPELESS ? DXGI_FORMAT_R8G8B8A8_UNORM
         : dst->made_as == DXGI_FORMAT_B8G8R8A8_TYPELESS ? DXGI_FORMAT_B8G8R8A8_UNORM : dst->made_as;
      from.PlacedFootprint.Footprint.Depth = 1;
      /* A row a copy: D3D12 wants a row's pitch whole 256 bytes, which
       * Vulkan's rows are not, and one row has no pitch to speak of. Its
       * place must be whole 512 bytes all the same. */
      for (y = 0; y < r->imageExtent.height; y++)
      {
         const UINT64 at = r->bufferOffset + (UINT64)y * row_texels * bytes;
         if (at & 511u)
         {
            vkd12_refuse(cb->dev, "an image's texels at a place in a buffer D3D12 does not copy from");
            return;
         }
         from.PlacedFootprint.Offset = at;
         from.PlacedFootprint.Footprint.Width = r->imageExtent.width;
         from.PlacedFootprint.Footprint.Height = 1;
         from.PlacedFootprint.Footprint.RowPitch = (r->imageExtent.width * bytes + 255u) & ~255u;
         ID3D12GraphicsCommandList_CopyTextureRegion(cb->list, &to, (UINT)r->imageOffset.x, (UINT)r->imageOffset.y + y, 0,
               &from, NULL);
      }
   }
}

/* An image that is no render target cleared: copied over from the
 * megabyte of one value a fill copies from. Four bytes a texel. */
static VKAPI_ATTR void VKAPI_CALL vkd12_CmdClearColorImage(VkCommandBuffer buffer, VkImage image, VkImageLayout layout,
      const VkClearColorValue *color, uint32_t count, const VkImageSubresourceRange *ranges)
{
   vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, buffer);
   vkd12_image *dst = VKD12_PTR(vkd12_image, image);
   D3D12_TEXTURE_COPY_LOCATION from, to;
   ID3D12Resource *source;
   unsigned bytes = 0, k;
   uint32_t value = 0, rows, y;
   (void)layout;
   (void)count;
   (void)ranges;
   vkd12_format(dst->format, NULL, NULL, &bytes);
   if (bytes != 4 || dst->levels != 1 || dst->layers != 1 || dst->width > 16384)
   {
      vkd12_refuse(cb->dev, "an image cleared that is not of four bytes a texel");
      return;
   }
   for (k = 0; k < 4; k++)
   {
      const float c = color->float32[k] < 0.0f ? 0.0f : color->float32[k] > 1.0f ? 1.0f : color->float32[k];
      value |= (dst->format == VK_FORMAT_R8G8B8A8_UINT ? (color->uint32[k] & 255u) : (uint32_t)(c * 255.0f + 0.5f)) << (8 * k);
   }
   source = vkd12_fill_source(cb->dev, value);
   if (!source)
   {
      vkd12_refuse(cb->dev, "an image cleared to one value too many");
      return;
   }
   memset(&to, 0, sizeof(to));
   to.pResource = dst->res;
   to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   memset(&from, 0, sizeof(from));
   from.pResource = source;
   from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
   from.PlacedFootprint.Footprint.Format = dst->made_as == DXGI_FORMAT_R8G8B8A8_TYPELESS ? DXGI_FORMAT_R8G8B8A8_UNORM
      : dst->made_as == DXGI_FORMAT_B8G8R8A8_TYPELESS ? DXGI_FORMAT_B8G8R8A8_UNORM : dst->made_as;
   from.PlacedFootprint.Footprint.Width = dst->width;
   from.PlacedFootprint.Footprint.Depth = 1;
   from.PlacedFootprint.Footprint.RowPitch = (dst->width * 4 + 255u) & ~255u;
   /* as many rows a copy as the megabyte holds */
   rows = VKD12_FILL_BYTES / from.PlacedFootprint.Footprint.RowPitch;
   for (y = 0; y < dst->height; y += rows)
   {
      from.PlacedFootprint.Footprint.Height = dst->height - y < rows ? dst->height - y : rows;
      ID3D12GraphicsCommandList_CopyTextureRegion(cb->list, &to, 0, y, 0, &from, NULL);
   }
}

static VKAPI_ATTR void VKAPI_CALL vkd12_CmdClearDepthStencilImage(VkCommandBuffer buffer, VkImage image, VkImageLayout layout,
      const VkClearDepthStencilValue *value, uint32_t count, const VkImageSubresourceRange *ranges)
{
   (void)image;
   (void)layout;
   (void)value;
   (void)count;
   (void)ranges;
   vkd12_refuse(VKD12_PTR(vkd12_command_buffer, buffer)->dev, "a depth image cleared outside a render pass, which the renderer has no use for");
}

/* ---- vkCmdBlitImage: D3D12 has no scaled copy, so one is drawn ---- */

/* The root signature a blit draws with: the source's rectangle (blit.vert's
 * push constants, as spvg_dxil.c declares them), the source, and the
 * sampler of its filter. */
static ID3D12RootSignature *vkd12_blit_root(vkd12_device *d, int linear)
{
   typedef HRESULT (WINAPI *serialize_fn)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3D10Blob**, ID3D10Blob**);
   D3D12_ROOT_PARAMETER params[2];
   D3D12_DESCRIPTOR_RANGE range;
   D3D12_STATIC_SAMPLER_DESC sampler;
   D3D12_ROOT_SIGNATURE_DESC desc;
   ID3D10Blob *blob = NULL, *errors = NULL;
   serialize_fn serialize;
   if (d->blit.root[linear])
      return d->blit.root[linear];
   memset(params, 0, sizeof(params));
   params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[0].Constants.ShaderRegister = 0;
   params[0].Constants.RegisterSpace = SPVG_PUSH_SPACE;
   params[0].Constants.Num32BitValues = 4;
   params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
   memset(&range, 0, sizeof(range));
   range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
   range.NumDescriptors = 1;
   params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
   params[1].DescriptorTable.NumDescriptorRanges = 1;
   params[1].DescriptorTable.pDescriptorRanges = &range;
   params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
   memset(&sampler, 0, sizeof(sampler));
   sampler.Filter = linear ? D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT : D3D12_FILTER_MIN_MAG_MIP_POINT;
   sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
   sampler.MaxAnisotropy = 1;
   sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
   sampler.MaxLOD = D3D12_FLOAT32_MAX;
   sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
   memset(&desc, 0, sizeof(desc));
   desc.NumParameters = 2;
   desc.pParameters = params;
   desc.NumStaticSamplers = 1;
   desc.pStaticSamplers = &sampler;
   serialize = (serialize_fn)(vkd12_method)GetProcAddress(d->d3d12, "D3D12SerializeRootSignature");
   if (!serialize || FAILED(serialize(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors))
         || FAILED(ID3D12Device_CreateRootSignature(d->dev, 0, ID3D10Blob_GetBufferPointer(blob),
               ID3D10Blob_GetBufferSize(blob), &vkd12_iid_root_signature, (void**)&d->blit.root[linear])))
      d->blit.root[linear] = NULL;
   vkd12_release(blob);
   vkd12_release(errors);
   return d->blit.root[linear];
}

/* The pipeline that draws a blit to a target of @format: out of the
 * pipeline cache where an earlier session left it. The one the renderer
 * uses is made when the pipeline cache is, not at the first blit. */
static ID3D12PipelineState *vkd12_blit_pipeline(vkd12_device *d, DXGI_FORMAT format, int linear)
{
   vkd12_pipeline_cache *c = d->blit.cache;
   D3D12_GRAPHICS_PIPELINE_STATE_DESC desc;
   VkPipelineShaderStageCreateInfo stage;
   vkd12_code vertex, pixel;
   ID3D12PipelineState *state = NULL;
   uint64_t name;
   unsigned i;
   for (i = 0; i < d->blit.n_pipelines; i++)
      if (d->blit.pipelines[i].format == format && d->blit.pipelines[i].linear == linear)
         return d->blit.pipelines[i].state;
   if (d->blit.n_pipelines == VKD12_BLIT_PIPELINES || !vkd12_blit_root(d, linear))
      return NULL;
   memset(&vertex, 0, sizeof(vertex));
   memset(&pixel, 0, sizeof(pixel));
   memset(&stage, 0, sizeof(stage));
   stage.stage = VK_SHADER_STAGE_VERTEX_BIT;
   stage.module = VKD12_HANDLE(VkShaderModule, &d->blit.vertex);
   if (vkd12_code_get(d, c, &stage, 0, &vertex))
      return NULL;
   stage.stage = VK_SHADER_STAGE_FRAGMENT_BIT;
   stage.module = VKD12_HANDLE(VkShaderModule, &d->blit.pixel);
   if (vkd12_code_get(d, c, &stage, 0, &pixel))
   {
      vkd12_code_done(&vertex);
      return NULL;
   }
   memset(&desc, 0, sizeof(desc));
   desc.SampleMask = 0xffffffffu;
   desc.SampleDesc.Count = 1;
   desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
   desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
   desc.RasterizerState.DepthClipEnable = TRUE;
   desc.NumRenderTargets = 1;
   desc.RTVFormats[0] = format;
   desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
   name = vkd12_key_bytes(vkd12_key_seed(), &desc, sizeof(desc));
   name = vkd12_key_word(vkd12_key_join(vkd12_key_join(name, vertex.key), pixel.key), 0x626c6974u + (uint32_t)linear);
   desc.pRootSignature = d->blit.root[linear];
   desc.VS.pShaderBytecode = vertex.data;
   desc.VS.BytecodeLength = vertex.size;
   desc.PS.pShaderBytecode = pixel.data;
   desc.PS.BytecodeLength = pixel.size;
   state = vkd12_cache_load(c, name, &desc, 0);
   if (!state)
   {
      if (FAILED(ID3D12Device_CreateGraphicsPipelineState(d->dev, &desc, &vkd12_iid_pipeline_state, (void**)&state)))
         state = NULL;
      else
         vkd12_cache_store(c, name, state);
   }
   vkd12_code_done(&vertex);
   vkd12_code_done(&pixel);
   if (state)
   {
      d->blit.pipelines[d->blit.n_pipelines].format = format;
      d->blit.pipelines[d->blit.n_pipelines].linear = linear;
      d->blit.pipelines[d->blit.n_pipelines++].state = state;
   }
   return state;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_CmdBlitImage(VkCommandBuffer buffer, VkImage source, VkImageLayout source_layout,
      VkImage destination, VkImageLayout destination_layout, uint32_t count, const VkImageBlit *regions, VkFilter filter)
{
   vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, buffer);
   vkd12_device *d = cb->dev;
   vkd12_image *src = VKD12_PTR(vkd12_image, source);
   vkd12_image *dst = VKD12_PTR(vkd12_image, destination);
   const int linear = filter == VK_FILTER_LINEAR;
   const D3D12_RESOURCE_STATES src_state = src->state, dst_state = dst->state;
   DXGI_FORMAT read_as, drawn_as = DXGI_FORMAT_UNKNOWN;
   ID3D12PipelineState *state;
   int target;
   uint32_t k;
   (void)source_layout;
   (void)destination_layout;
   read_as = vkd12_format(src->format, NULL, NULL, NULL);
   vkd12_format(dst->format, &drawn_as, NULL, NULL);
   state = src != dst && !src->is_depth && !dst->is_depth && src->layers == 1 && read_as && drawn_as
      && (dst->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) ? vkd12_blit_pipeline(d, drawn_as, linear) : NULL;
   if (d->targets[0].n_free)
      target = d->targets[0].free_slots[--d->targets[0].n_free];
   else if (d->targets[0].used < VKD12_TARGET_VIEWS)
      target = (int)d->targets[0].used++;
   else
      target = -1;
   if (!state || target < 0)
   {
      if (target >= 0)
         d->targets[0].free_slots[d->targets[0].n_free++] = (uint16_t)target;
      vkd12_refuse(d, "a scaled copy between images of a kind not known here");
      return;
   }
   vkd12_image_to(cb->list, src, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
   vkd12_image_to(cb->list, dst, D3D12_RESOURCE_STATE_RENDER_TARGET);
   ID3D12GraphicsCommandList_SetGraphicsRootSignature(cb->list, d->blit.root[linear]);
   ID3D12GraphicsCommandList_SetPipelineState(cb->list, state);
   ID3D12GraphicsCommandList_IASetPrimitiveTopology(cb->list, D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   for (k = 0; k < count; k++)
   {
      const VkImageBlit *r = &regions[k];
      const uint32_t level = r->srcSubresource.mipLevel;
      const float width = (float)((src->width >> level) ? (src->width >> level) : 1u);
      const float height = (float)((src->height >> level) ? (src->height >> level) : 1u);
      /* the source's view: one of a ring, the list reading it when it runs */
      const uint32_t view = d->blit.views + (d->blit.next_view++ % VKD12_BLIT_VIEWS);
      D3D12_SHADER_RESOURCE_VIEW_DESC srv;
      D3D12_RENDER_TARGET_VIEW_DESC rtv;
      D3D12_CPU_DESCRIPTOR_HANDLE to = vkd12_target_at(d, 0, target);
      D3D12_GPU_DESCRIPTOR_HANDLE from;
      D3D12_VIEWPORT viewport;
      D3D12_RECT scissor;
      float rect[4];
      if (r->dstOffsets[1].x <= r->dstOffsets[0].x || r->dstOffsets[1].y <= r->dstOffsets[0].y)
         continue;
      memset(&srv, 0, sizeof(srv));
      srv.Format = read_as;
      srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
      srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
      srv.Texture2D.MostDetailedMip = level;
      srv.Texture2D.MipLevels = 1;
      ID3D12Device_CreateShaderResourceView(d->dev, src->res, &srv, vkd12_cpu_at(d, view));
      memset(&rtv, 0, sizeof(rtv));
      rtv.Format = drawn_as;
      if (dst->layers > 1)
      {
         rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
         rtv.Texture2DArray.MipSlice = r->dstSubresource.mipLevel;
         rtv.Texture2DArray.FirstArraySlice = r->dstSubresource.baseArrayLayer;
         rtv.Texture2DArray.ArraySize = 1;
      }
      else
      {
         rtv.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
         rtv.Texture2D.MipSlice = r->dstSubresource.mipLevel;
      }
      /* (a target's view is read where it is set, not when the list runs) */
      ID3D12Device_CreateRenderTargetView(d->dev, dst->res, &rtv, to);
      ID3D12GraphicsCommandList_OMSetRenderTargets(cb->list, 1, &to, FALSE, NULL);
      viewport.TopLeftX = (float)r->dstOffsets[0].x;
      viewport.TopLeftY = (float)r->dstOffsets[0].y;
      viewport.Width = (float)(r->dstOffsets[1].x - r->dstOffsets[0].x);
      viewport.Height = (float)(r->dstOffsets[1].y - r->dstOffsets[0].y);
      viewport.MinDepth = 0.0f;
      viewport.MaxDepth = 1.0f;
      scissor.left = r->dstOffsets[0].x;
      scissor.top = r->dstOffsets[0].y;
      scissor.right = r->dstOffsets[1].x;
      scissor.bottom = r->dstOffsets[1].y;
      ID3D12GraphicsCommandList_RSSetViewports(cb->list, 1, &viewport);
      ID3D12GraphicsCommandList_RSSetScissorRects(cb->list, 1, &scissor);
      rect[0] = (float)(r->srcOffsets[1].x - r->srcOffsets[0].x) / width;
      rect[1] = (float)(r->srcOffsets[1].y - r->srcOffsets[0].y) / height;
      rect[2] = (float)r->srcOffsets[0].x / width;
      rect[3] = (float)r->srcOffsets[0].y / height;
      ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(cb->list, 0, 4, rect, 0);
      from.ptr = d->heap_gpu + (UINT64)view * d->heap_step;
      ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(cb->list, 1, from);
      ID3D12GraphicsCommandList_DrawInstanced(cb->list, 3, 1, 0, 0);
   }
   d->targets[0].free_slots[d->targets[0].n_free++] = (uint16_t)target;
   vkd12_image_to(cb->list, src, src_state);
   vkd12_image_to(cb->list, dst, dst_state);
   /* what the list had bound for drawing is no longer what it has */
   cb->bound[0].root_set = NULL;
   cb->bound[0].pipeline_dirty = 1;
}

/* ---- semaphores: one queue runs its lists in the order it is given them ---- */

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_CreateSemaphore(VkDevice device, const VkSemaphoreCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkSemaphore *semaphore)
{
   (void)device;
   (void)info;
   (void)alloc;
   *semaphore = VKD12_HANDLE(VkSemaphore, 1);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_DestroySemaphore(VkDevice device, VkSemaphore semaphore, const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)semaphore;
   (void)alloc;
}

/* ---- fences and the queue ---- */

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_CreateFence(VkDevice device, const VkFenceCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkFence *fence)
{
   vkd12_fence *f = (vkd12_fence*)calloc(1, sizeof(*f));
   (void)device;
   (void)alloc;
   if (!f)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   f->signaled = (info->flags & VK_FENCE_CREATE_SIGNALED_BIT) != 0;
   f->event = CreateEventA(NULL, FALSE, FALSE, NULL);
   if (!f->event)
   {
      free(f);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   *fence = VKD12_HANDLE(VkFence, f);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_DestroyFence(VkDevice device, VkFence fence, const VkAllocationCallbacks *alloc)
{
   vkd12_fence *f = VKD12_PTR(vkd12_fence, fence);
   (void)device;
   (void)alloc;
   if (!f)
      return;
   CloseHandle(f->event);
   free(f);
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_ResetFences(VkDevice device, uint32_t count, const VkFence *fences)
{
   uint32_t i;
   (void)device;
   for (i = 0; i < count; i++)
   {
      VKD12_PTR(vkd12_fence, fences[i])->value = 0;
      VKD12_PTR(vkd12_fence, fences[i])->signaled = 0;
   }
   return VK_SUCCESS;
}

/* Every fence (@all) or any one of them. A timeout of zero asks; any
 * other waits on the queue's own event for the value, however long. */
static VKAPI_ATTR VkResult VKAPI_CALL vkd12_WaitForFences(VkDevice device, uint32_t count, const VkFence *fences, VkBool32 all,
      uint64_t timeout)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   uint32_t i, passed = 0;
   for (i = 0; i < count; i++)
   {
      vkd12_fence *f = VKD12_PTR(vkd12_fence, fences[i]);
      if (!f->signaled && f->value)
      {
         if (ID3D12Fence_GetCompletedValue(d->fence) >= f->value)
            f->signaled = 1;
         else if (timeout && (all || (!passed && i + 1 == count)))
         {
            if (FAILED(ID3D12Fence_SetEventOnCompletion(d->fence, f->value, f->event)))
               return VK_ERROR_DEVICE_LOST;
            WaitForSingleObject(f->event, INFINITE);
            f->signaled = 1;
         }
      }
      if (f->signaled)
         passed++;
   }
   return (all ? passed == count : passed > 0) ? VK_SUCCESS : VK_TIMEOUT;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_QueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo *submits, VkFence fence)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, queue);
   uint32_t i, k;
   for (i = 0; i < count; i++)
      for (k = 0; k < submits[i].commandBufferCount; k++)
      {
         /* one call a list: a buffer is back in the common state where
          * the next begins */
         vkd12_command_buffer *cb = VKD12_PTR(vkd12_command_buffer, submits[i].pCommandBuffers[k]);
         ID3D12CommandList *list = (ID3D12CommandList*)cb->list;
         /* (the fence's next value, whichever call signals it) */
         cb->executed_value = d->submitted + 1;
         ID3D12CommandQueue_ExecuteCommandLists(d->queue, 1, &list);
      }
   if (fence)
   {
      vkd12_fence *f = VKD12_PTR(vkd12_fence, fence);
      f->value = ++d->submitted;
      f->signaled = 0;
      if (FAILED(ID3D12CommandQueue_Signal(d->queue, d->fence, f->value)))
         return VK_ERROR_DEVICE_LOST;
   }
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_DeviceWaitIdle(VkDevice device)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   const UINT64 value = ++d->submitted;
   if (FAILED(ID3D12CommandQueue_Signal(d->queue, d->fence, value)))
      return VK_ERROR_DEVICE_LOST;
   if (ID3D12Fence_GetCompletedValue(d->fence) < value)
   {
      if (FAILED(ID3D12Fence_SetEventOnCompletion(d->fence, value, d->idle_event)))
         return VK_ERROR_DEVICE_LOST;
      WaitForSingleObject(d->idle_event, INFINITE);
   }
   return VK_SUCCESS;
}

/* ---- the device ---- */

static VKAPI_ATTR void VKAPI_CALL vkd12_DestroyDevice(VkDevice device, const VkAllocationCallbacks *alloc)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   unsigned i;
   (void)alloc;
   if (!d)
      return;
   for (i = 0; i < d->n_fills; i++)
      vkd12_release(d->fills[i].res);
   vkd12_release(d->dispatch_signature);
   vkd12_release(d->own_list);
   vkd12_release(d->own_allocator);
   vkd12_release(d->sampler_heap);
   vkd12_release(d->targets[0].heap);
   vkd12_release(d->targets[1].heap);
   vkd12_release(d->heap);
   vkd12_release(d->fence);
   if (d->idle_event)
      CloseHandle(d->idle_event);
   for (i = 0; i < d->blit.n_pipelines; i++)
      vkd12_release(d->blit.pipelines[i].state);
   vkd12_release(d->blit.root[0]);
   vkd12_release(d->blit.root[1]);
   vkd12_release(d->queue);
   vkd12_release(d->dev3);
   vkd12_release(d->dev);
   free(d);
}

static VKAPI_ATTR void VKAPI_CALL vkd12_GetDeviceQueue(VkDevice device, uint32_t family, uint32_t index, VkQueue *queue)
{
   (void)family;
   (void)index;
   /* (the one queue is the device: both are the frontend's) */
   *queue = (VkQueue)device;
}

int vkd12_open(struct ID3D12Device *device, struct ID3D12CommandQueue *queue, vkd12_handles *out)
{
   vkd12_device *d = (vkd12_device*)calloc(1, sizeof(*d));
   D3D12_DESCRIPTOR_HEAP_DESC heap;
   D3D12_INDIRECT_ARGUMENT_DESC argument;
   D3D12_COMMAND_SIGNATURE_DESC signature;
   D3D12_CPU_DESCRIPTOR_HANDLE cpu;
   D3D12_GPU_DESCRIPTOR_HANDLE gpu;
   D3D12_FEATURE_DATA_ARCHITECTURE architecture;
   unsigned i;
   if (!d)
      return 0;
   for (i = 0; i < 3; i++)
      retro_atomic_int_init(&d->counts[i], 0);
   d->blit.vertex.words = (uint32_t*)vkd12_blit_vert;
   d->blit.vertex.count = sizeof(vkd12_blit_vert) / 4;
   d->blit.vertex.key = vkd12_key_words(vkd12_key_seed(), vkd12_blit_vert, sizeof(vkd12_blit_vert) / 4);
   d->blit.pixel.words = (uint32_t*)vkd12_blit_frag;
   d->blit.pixel.count = sizeof(vkd12_blit_frag) / 4;
   d->blit.pixel.key = vkd12_key_words(vkd12_key_seed(), vkd12_blit_frag, sizeof(vkd12_blit_frag) / 4);
   /* (the heap's first descriptors: nothing has taken any yet) */
   d->blit.views = 0;
   d->heap_used = VKD12_BLIT_VIEWS;
   d->dev = (ID3D12Device*)device;
   d->queue = (ID3D12CommandQueue*)queue;
   ID3D12Device_AddRef(d->dev);
   ID3D12CommandQueue_AddRef(d->queue);
   if (FAILED(ID3D12Device_QueryInterface(d->dev, &vkd12_iid_device3, (void**)&d->dev3)))
      d->dev3 = NULL;
   d->d3d12 = GetModuleHandleA("d3d12.dll");
   d->idle_event = CreateEventA(NULL, FALSE, FALSE, NULL);
   memset(&heap, 0, sizeof(heap));
   heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
   heap.NumDescriptors = VKD12_HEAP_DESCRIPTORS;
   heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
   memset(&argument, 0, sizeof(argument));
   argument.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
   memset(&signature, 0, sizeof(signature));
   signature.ByteStride = sizeof(D3D12_DISPATCH_ARGUMENTS);
   signature.NumArgumentDescs = 1;
   signature.pArgumentDescs = &argument;
   if (!d->d3d12 || !d->idle_event
         || FAILED(ID3D12Device_CreateFence(d->dev, 0, D3D12_FENCE_FLAG_NONE, &vkd12_iid_fence, (void**)&d->fence))
         || FAILED(ID3D12Device_CreateDescriptorHeap(d->dev, &heap, &vkd12_iid_descriptor_heap, (void**)&d->heap))
         || FAILED(ID3D12Device_CreateCommandSignature(d->dev, &signature, NULL, &vkd12_iid_signature,
               (void**)&d->dispatch_signature)))
   {
      vkd12_DestroyDevice(VKD12_HANDLE(VkDevice, d), NULL);
      return 0;
   }
   ((vkd12_cpu_start_fn)VKD12_METHOD(d->heap, 9))(d->heap, &cpu);
   ((vkd12_gpu_start_fn)VKD12_METHOD(d->heap, 10))(d->heap, &gpu);
   d->heap_cpu = cpu.ptr;
   d->heap_gpu = gpu.ptr;
   d->heap_step = ID3D12Device_GetDescriptorHandleIncrementSize(d->dev, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
   for (i = 0; i < 2; i++)
   {
      heap.Type = i ? D3D12_DESCRIPTOR_HEAP_TYPE_DSV : D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
      heap.NumDescriptors = VKD12_TARGET_VIEWS;
      heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
      if (FAILED(ID3D12Device_CreateDescriptorHeap(d->dev, &heap, &vkd12_iid_descriptor_heap, (void**)&d->targets[i].heap)))
      {
         vkd12_DestroyDevice(VKD12_HANDLE(VkDevice, d), NULL);
         return 0;
      }
      ((vkd12_cpu_start_fn)VKD12_METHOD(d->targets[i].heap, 9))(d->targets[i].heap, &cpu);
      d->targets[i].cpu = cpu.ptr;
      d->targets[i].step = ID3D12Device_GetDescriptorHandleIncrementSize(d->dev, heap.Type);
   }
   heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
   heap.NumDescriptors = VKD12_SAMPLER_DESCRIPTORS;
   heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
   if (FAILED(ID3D12Device_CreateDescriptorHeap(d->dev, &heap, &vkd12_iid_descriptor_heap, (void**)&d->sampler_heap))
         || FAILED(ID3D12Device_CreateCommandAllocator(d->dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &vkd12_iid_allocator,
               (void**)&d->own_allocator))
         || FAILED(ID3D12Device_CreateCommandList(d->dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, d->own_allocator, NULL,
               &vkd12_iid_list, (void**)&d->own_list)))
   {
      vkd12_DestroyDevice(VKD12_HANDLE(VkDevice, d), NULL);
      return 0;
   }
   ID3D12GraphicsCommandList_Close(d->own_list);
   ((vkd12_cpu_start_fn)VKD12_METHOD(d->sampler_heap, 9))(d->sampler_heap, &cpu);
   ((vkd12_gpu_start_fn)VKD12_METHOD(d->sampler_heap, 10))(d->sampler_heap, &gpu);
   d->sampler_cpu = cpu.ptr;
   d->sampler_gpu = gpu.ptr;
   d->sampler_step = ID3D12Device_GetDescriptorHandleIncrementSize(d->dev, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
   memset(&architecture, 0, sizeof(architecture));
   if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(d->dev, D3D12_FEATURE_ARCHITECTURE, &architecture, sizeof(architecture))))
      d->uma = architecture.UMA != 0;
   /* (for the tests: the path of the other kind of device) */
   if (getenv("PARALLEL_RDP_D3D12_UMA"))
      d->uma = atoi(getenv("PARALLEL_RDP_D3D12_UMA")) != 0;
   strcpy(d->name, d->uma ? "Direct3D 12 (shared memory)" : "Direct3D 12");
   out->instance = (VkInstance)d;
   out->gpu = (VkPhysicalDevice)d;
   out->device = (VkDevice)d;
   out->queue = (VkQueue)d;
   out->queue_family = 0;
   return 1;
}

/* ---- what the instance and the physical device answer ---- */

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_EnumerateInstanceVersion(uint32_t *version)
{
   *version = VK_API_VERSION_1_1;
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_EnumeratePhysicalDevices(VkInstance instance, uint32_t *count, VkPhysicalDevice *gpus)
{
   if (gpus && *count)
      gpus[0] = (VkPhysicalDevice)instance;
   else if (gpus)
      return VK_INCOMPLETE;
   *count = 1;
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_GetPhysicalDeviceProperties(VkPhysicalDevice gpu, VkPhysicalDeviceProperties *props)
{
   const vkd12_device *d = VKD12_PTR(vkd12_device, gpu);
   memset(props, 0, sizeof(*props));
   props->apiVersion = VK_API_VERSION_1_1;
   props->driverVersion = 1;
   /* (a device that shares the CPU's memory keeps RDRAM where both see it) */
   props->deviceType = d->uma ? VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU : VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
   strcpy(props->deviceName, d->name);
   memcpy(props->pipelineCacheUUID, "parallel-RDP D3D", 16);
   props->limits.maxImageDimension2D = 16384;
   props->limits.maxImageArrayLayers = 2048;
   props->limits.maxUniformBufferRange = 65536;
   props->limits.maxStorageBufferRange = 0x40000000u;
   props->limits.maxPushConstantsSize = VKD12_MAX_PUSH_BYTES;
   props->limits.maxBoundDescriptorSets = VKD12_MAX_SETS;
   props->limits.maxColorAttachments = 8;
   props->limits.maxVertexInputAttributes = 16;
   props->limits.maxVertexInputBindings = VKD12_MAX_VERTEX_BUFFERS;
   props->limits.maxComputeWorkGroupCount[0] = props->limits.maxComputeWorkGroupCount[1]
      = props->limits.maxComputeWorkGroupCount[2] = 65535;
   props->limits.maxComputeWorkGroupInvocations = 1024;
   props->limits.maxComputeWorkGroupSize[0] = props->limits.maxComputeWorkGroupSize[1] = 1024;
   props->limits.maxComputeWorkGroupSize[2] = 64;
   props->limits.maxDrawIndirectCount = 1;
   props->limits.maxViewports = 1;
   props->limits.maxViewportDimensions[0] = props->limits.maxViewportDimensions[1] = 16384;
   props->limits.maxFramebufferWidth = props->limits.maxFramebufferHeight = 16384;
   props->limits.maxFramebufferLayers = 2048;
   props->limits.minMemoryMapAlignment = 64;
   props->limits.minTexelBufferOffsetAlignment = 16;
   props->limits.minUniformBufferOffsetAlignment = 256;
   props->limits.minStorageBufferOffsetAlignment = 16;
   props->limits.optimalBufferCopyOffsetAlignment = 512;
   props->limits.optimalBufferCopyRowPitchAlignment = 256;
   props->limits.nonCoherentAtomSize = 64;
   props->limits.bufferImageGranularity = 1;
   props->limits.framebufferColorSampleCounts = props->limits.framebufferDepthSampleCounts = VK_SAMPLE_COUNT_1_BIT;
   props->limits.maxSamplerAnisotropy = 16.0f;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_GetPhysicalDeviceProperties2(VkPhysicalDevice gpu, VkPhysicalDeviceProperties2 *props)
{
   VkBaseOutStructure *next;
   vkd12_GetPhysicalDeviceProperties(gpu, &props->properties);
   for (next = (VkBaseOutStructure*)props->pNext; next; next = next->pNext)
      if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES)
      {
         /* (DXIL of shader model 6.0 has no subgroup operations) */
         VkPhysicalDeviceSubgroupProperties *s = (VkPhysicalDeviceSubgroupProperties*)next;
         s->subgroupSize = 1;
         s->supportedStages = 0;
         s->supportedOperations = 0;
         s->quadOperationsInAllStages = VK_FALSE;
      }
      else if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT)
         /* (where VirtualAlloc's allocations begin) */
         ((VkPhysicalDeviceExternalMemoryHostPropertiesEXT*)next)->minImportedHostPointerAlignment = VKD12_PLACEMENT;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_GetPhysicalDeviceFeatures2(VkPhysicalDevice gpu, VkPhysicalDeviceFeatures2 *features)
{
   /* (what else follows in the chain stays as the caller cleared it:
    * none of 8- and 16-bit storage, small integer types, timeline
    * semaphores or subgroup size control) */
   VkBaseOutStructure *next;
   (void)gpu;
   for (next = (VkBaseOutStructure*)features->pNext; next; next = next->pNext)
      if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES)
         ((VkPhysicalDevicePipelineCreationCacheControlFeatures*)next)->pipelineCreationCacheControl = VK_TRUE;
   memset(&features->features, 0, sizeof(features->features));
   features->features.independentBlend = VK_TRUE;
   features->features.fragmentStoresAndAtomics = VK_TRUE;
   features->features.shaderStorageImageExtendedFormats = VK_TRUE;
   features->features.samplerAnisotropy = VK_TRUE;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_GetPhysicalDeviceMemoryProperties2(VkPhysicalDevice gpu,
      VkPhysicalDeviceMemoryProperties2 *props)
{
   vkd12_GetPhysicalDeviceMemoryProperties(gpu, &props->memoryProperties);
}

static VKAPI_ATTR void VKAPI_CALL vkd12_GetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice gpu, uint32_t *count,
      VkQueueFamilyProperties *props)
{
   (void)gpu;
   if (props && *count)
   {
      memset(&props[0], 0, sizeof(props[0]));
      props[0].queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
      props[0].queueCount = 1;
      props[0].minImageTransferGranularity.width = props[0].minImageTransferGranularity.height
         = props[0].minImageTransferGranularity.depth = 1;
   }
   *count = 1;
}

static VKAPI_ATTR void VKAPI_CALL vkd12_GetPhysicalDeviceFormatProperties2(VkPhysicalDevice gpu, VkFormat format,
      VkFormatProperties2 *props)
{
   DXGI_FORMAT target;
   VkFormatFeatureFlags features = 0;
   VkBaseOutStructure *next;
   (void)gpu;
   if (vkd12_format(format, &target, NULL, NULL))
   {
      features = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
      if (target == DXGI_FORMAT_D32_FLOAT || target == DXGI_FORMAT_D16_UNORM)
         features |= VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
      else
      {
         features |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
         if (format != VK_FORMAT_R8G8B8A8_SRGB && format != VK_FORMAT_B8G8R8A8_SRGB && format != VK_FORMAT_R32G32B32_SFLOAT)
            features |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
         if (format != VK_FORMAT_R8G8B8A8_UINT && format != VK_FORMAT_R8_UINT)
            features |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
      }
   }
   memset(&props->formatProperties, 0, sizeof(props->formatProperties));
   props->formatProperties.optimalTilingFeatures = features;
   props->formatProperties.bufferFeatures = features ? VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT
      | VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT : 0;
   for (next = (VkBaseOutStructure*)props->pNext; next; next = next->pNext)
      if (next->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3_KHR)
      {
         VkFormatProperties3KHR *p = (VkFormatProperties3KHR*)next;
         p->linearTilingFeatures = 0;
         p->optimalTilingFeatures = features;
         p->bufferFeatures = props->formatProperties.bufferFeatures;
      }
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_EnumerateDeviceExtensionProperties(VkPhysicalDevice gpu, const char *layer,
      uint32_t *count, VkExtensionProperties *props)
{
   /* A pipeline asked for only if the pipeline cache has it and, with
    * ID3D12Device3, the host's memory as a buffer. What the renderer does
    * without each of the others is what D3D12 gets. */
   const vkd12_device *d = (const vkd12_device*)gpu;
   const uint32_t have = d->dev3 ? 2 : 1;
   (void)layer;
   if (props)
   {
      const uint32_t room = *count;
      memset(props, 0, (room < have ? room : have) * sizeof(props[0]));
      if (room > 0)
      {
         strcpy(props[0].extensionName, VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME);
         props[0].specVersion = VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_SPEC_VERSION;
      }
      if (room > 1 && have > 1)
      {
         strcpy(props[1].extensionName, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
         props[1].specVersion = VK_EXT_EXTERNAL_MEMORY_HOST_SPEC_VERSION;
      }
      if (room < have)
         return VK_INCOMPLETE;
   }
   *count = have;
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_GetPhysicalDeviceToolPropertiesEXT(VkPhysicalDevice gpu, uint32_t *count,
      VkPhysicalDeviceToolPropertiesEXT *props)
{
   (void)gpu;
   (void)props;
   *count = 0;
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_GetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice gpu, uint32_t family,
      VkSurfaceKHR surface, VkBool32 *supported)
{
   (void)gpu;
   (void)family;
   (void)surface;
   *supported = VK_FALSE;
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkd12_CreateDevice(VkPhysicalDevice gpu, const VkDeviceCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkDevice *device)
{
   /* (the one there is: the frontend's) */
   (void)info;
   (void)alloc;
   *device = (VkDevice)gpu;
   return VK_SUCCESS;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkd12_GetDeviceProcAddr(VkDevice device, const char *name)
{
   return vkd12_get_instance_proc_addr((VkInstance)device, name);
}

struct ID3D12Resource *vkd12_image_resource(VkImage image)
{
   return (struct ID3D12Resource*)VKD12_PTR(vkd12_image, image)->res;
}

void vkd12_image_describe(VkImage image, struct ID3D12Resource **resource, unsigned *format, unsigned *state)
{
   const vkd12_image *i = VKD12_PTR(vkd12_image, image);
   DXGI_FORMAT drawn = DXGI_FORMAT_UNKNOWN;
   vkd12_format(i->format, &drawn, NULL, NULL);
   *resource = (struct ID3D12Resource*)i->res;
   *format = (unsigned)drawn;
   *state = (unsigned)i->state;
}

int vkd12_hand_over(VkDevice device, VkImage image, unsigned state, struct ID3D12Fence **fence, uint64_t *value)
{
   vkd12_device *d = VKD12_PTR(vkd12_device, device);
   vkd12_image *i = VKD12_PTR(vkd12_image, image);
   int moved = 0;
   if (i->state != (D3D12_RESOURCE_STATES)state)
   {
      ID3D12CommandList *list = (ID3D12CommandList*)d->own_list;
      if (FAILED(vkd12_list_begin(d, d->own_allocator, d->own_list, d->own_executed_value)))
         return 0;
      vkd12_image_to(d->own_list, i, (D3D12_RESOURCE_STATES)state);
      ID3D12GraphicsCommandList_Close(d->own_list);
      d->own_executed_value = d->submitted + 1;
      ID3D12CommandQueue_ExecuteCommandLists(d->queue, 1, &list);
      moved = 1;
   }
   /* (signalled for the list's own sake too: its allocator is reset once
    * the fence has passed this) */
   if (fence || moved)
   {
      const UINT64 at = ++d->submitted;
      if (FAILED(ID3D12CommandQueue_Signal(d->queue, d->fence, at)))
         return 0;
      if (fence)
      {
         *value = at;
         *fence = (struct ID3D12Fence*)d->fence;
      }
   }
   return 1;
}

/* ---- by name ---- */

PFN_vkVoidFunction VKAPI_CALL vkd12_get_instance_proc_addr(VkInstance instance, const char *name)
{
   static const struct { const char *name; PFN_vkVoidFunction fn; } known[] = {
#define VKD12_FN(n) { "vk" #n, (PFN_vkVoidFunction)vkd12_##n }
      VKD12_FN(GetPhysicalDeviceMemoryProperties),
      VKD12_FN(AllocateMemory), VKD12_FN(FreeMemory), VKD12_FN(MapMemory), VKD12_FN(UnmapMemory),
      VKD12_FN(GetMemoryHostPointerPropertiesEXT),
      VKD12_FN(FlushMappedMemoryRanges),
      { "vkInvalidateMappedMemoryRanges", (PFN_vkVoidFunction)vkd12_FlushMappedMemoryRanges },
      VKD12_FN(CreateBuffer), VKD12_FN(DestroyBuffer), VKD12_FN(GetBufferMemoryRequirements2), VKD12_FN(BindBufferMemory),
      VKD12_FN(CreateBufferView), VKD12_FN(DestroyBufferView),
      VKD12_FN(CreateShaderModule), VKD12_FN(DestroyShaderModule),
      VKD12_FN(CreateDescriptorSetLayout), VKD12_FN(DestroyDescriptorSetLayout),
      VKD12_FN(CreatePipelineLayout), VKD12_FN(DestroyPipelineLayout),
      VKD12_FN(CreatePipelineCache), VKD12_FN(DestroyPipelineCache), VKD12_FN(GetPipelineCacheData),
      VKD12_FN(CreateComputePipelines), VKD12_FN(DestroyPipeline),
      VKD12_FN(CreateDescriptorPool), VKD12_FN(DestroyDescriptorPool), VKD12_FN(ResetDescriptorPool),
      VKD12_FN(AllocateDescriptorSets),
      VKD12_FN(CreateDescriptorUpdateTemplate), VKD12_FN(DestroyDescriptorUpdateTemplate),
      VKD12_FN(UpdateDescriptorSetWithTemplate),
      { "vkUpdateDescriptorSetWithTemplateKHR", (PFN_vkVoidFunction)vkd12_UpdateDescriptorSetWithTemplate },
      VKD12_FN(CreateCommandPool), VKD12_FN(DestroyCommandPool), VKD12_FN(ResetCommandPool), VKD12_FN(TrimCommandPool),
      VKD12_FN(AllocateCommandBuffers), VKD12_FN(FreeCommandBuffers),
      VKD12_FN(BeginCommandBuffer), VKD12_FN(EndCommandBuffer),
      VKD12_FN(CmdBindPipeline), VKD12_FN(CmdBindDescriptorSets), VKD12_FN(CmdPushConstants),
      VKD12_FN(CmdDispatch), VKD12_FN(CmdDispatchIndirect), VKD12_FN(CmdCopyBuffer), VKD12_FN(CmdFillBuffer),
      VKD12_FN(CmdPipelineBarrier),
      VKD12_FN(CreateFence), VKD12_FN(DestroyFence), VKD12_FN(ResetFences), VKD12_FN(WaitForFences),
      VKD12_FN(QueueSubmit), VKD12_FN(DeviceWaitIdle), VKD12_FN(DestroyDevice), VKD12_FN(GetDeviceQueue),
      VKD12_FN(CreateImage), VKD12_FN(DestroyImage), VKD12_FN(GetImageMemoryRequirements),
      VKD12_FN(GetImageMemoryRequirements2), VKD12_FN(BindImageMemory), VKD12_FN(CreateImageView), VKD12_FN(DestroyImageView),
      VKD12_FN(CreateSampler), VKD12_FN(DestroySampler),
      VKD12_FN(CreateRenderPass), VKD12_FN(DestroyRenderPass), VKD12_FN(CreateFramebuffer), VKD12_FN(DestroyFramebuffer),
      VKD12_FN(CmdBeginRenderPass), VKD12_FN(CmdEndRenderPass), VKD12_FN(CreateGraphicsPipelines),
      VKD12_FN(CmdSetViewport), VKD12_FN(CmdSetScissor), VKD12_FN(CmdBindVertexBuffers), VKD12_FN(CmdDraw),
      VKD12_FN(CmdCopyBufferToImage), VKD12_FN(CmdClearColorImage), VKD12_FN(CmdClearDepthStencilImage), VKD12_FN(CmdBlitImage),
      VKD12_FN(CreateSemaphore), VKD12_FN(DestroySemaphore),
      VKD12_FN(EnumerateInstanceVersion), VKD12_FN(EnumeratePhysicalDevices), VKD12_FN(GetPhysicalDeviceProperties), VKD12_FN(GetPhysicalDeviceProperties2),
      VKD12_FN(GetPhysicalDeviceFeatures2), VKD12_FN(GetPhysicalDeviceMemoryProperties2),
      VKD12_FN(GetPhysicalDeviceQueueFamilyProperties), VKD12_FN(GetPhysicalDeviceFormatProperties2),
      VKD12_FN(EnumerateDeviceExtensionProperties), VKD12_FN(GetPhysicalDeviceToolPropertiesEXT),
      VKD12_FN(GetPhysicalDeviceSurfaceSupportKHR), VKD12_FN(CreateDevice), VKD12_FN(GetDeviceProcAddr)
#undef VKD12_FN
   };
   unsigned i;
   (void)instance;
   for (i = 0; i < sizeof(known) / sizeof(known[0]); i++)
      if (!strcmp(known[i].name, name))
         return known[i].fn;
   return NULL;
}



#else
/* (not an empty file where there is no D3D12) */
typedef int vkd12_not_here;
#endif
