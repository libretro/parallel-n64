/* The Vulkan calls parallel-RDP makes, on a Metal device (vk_on_metal.h).
 * C89. */

#if defined(HAVE_RDP_METAL)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <TargetConditionals.h>
#include <objc/message.h>
#include <objc/runtime.h>

#include <retro_atomic.h>

#include "vk_on_metal.h"
#include "../d3d12/vk_on_d3d12_shaders.h"
#include "../../../mupen64plus-video-gliden64/src/Graphics/MetalContext/spvg_air.h"

/* Of libdispatch. Its header has this only where the compiler has blocks.
 * Without a destructor the data is copied. */
extern id dispatch_data_create(const void *buffer, size_t size, void *queue, void *destructor);

/* ---- capacity: fixed when the device is opened ---- */
#define VKM_MAX_BINDINGS       32          /* a set's (GRANITE_NUM_BINDINGS) */
#define VKM_MAX_SETS           4
#define VKM_MAX_DYNAMIC        8           /* a set's dynamic uniform buffers */
#define VKM_MAX_PUSH_BYTES     128
#define VKM_MAX_ATTACHMENTS    9           /* a render pass's: eight colours and a depth */
#define VKM_MAX_VERTEX_BUFFERS 4
#define VKM_ROW_BUFFERS        31          /* Metal's places for a stage's buffers */
#define VKM_ROW_TEXTURES       31
#define VKM_ROW_SAMPLERS       16
#define VKM_MAX_BEHIND         64          /* command buffers submitted since the last fence */
#define VKM_FILL_PATTERNS      4
#define VKM_FILL_BYTES         (64u << 10)
#define VKM_CACHE_NEW          8192        /* shaders a session adds to the pipeline cache */
#define VKM_CACHE_MAX_BYTES    (128u << 20) /* past this the cache starts over */
#define VKM_BLIT_PIPELINES     8           /* formats blits are drawn to */
/* vertex buffer B is at the row's end, away from what the shader has */
#define VKM_VERTEX_BUFFER(b)   (VKM_ROW_BUFFERS - 1u - (b))

enum { VKM_MEMORY_DEVICE = 0, VKM_MEMORY_HOST = 1, VKM_MEMORY_IMAGES = 2, VKM_MEMORY_TYPES = 3 };

/* From Metal's headers */
typedef unsigned long vkm_uint;            /* NSUInteger */
typedef struct { vkm_uint width, height, depth; } vkm_size;
typedef struct { vkm_uint x, y, z; } vkm_origin;
typedef struct { vkm_uint x, y, width, height; } vkm_rect;
typedef struct { vkm_uint location, length; } vkm_range;
typedef struct { double red, green, blue, alpha; } vkm_color;
typedef struct { double x, y, width, height, znear, zfar; } vkm_viewport;

#define VKM_STORAGE_SHARED     0u
#define VKM_STORAGE_PRIVATE    2u
#define VKM_OPTIONS(storage)   ((vkm_uint)(storage) << 4)
#define VKM_USAGE_READ         1u
#define VKM_USAGE_WRITE        2u
#define VKM_USAGE_TARGET       4u
#define VKM_USAGE_VIEWS        16u
#define VKM_TEXTURE_2D         2u
#define VKM_TEXTURE_2D_ARRAY   3u
#define VKM_LOAD_NOT           0u
#define VKM_LOAD               1u
#define VKM_LOAD_CLEAR         2u
#define VKM_STORE_NOT          0u
#define VKM_STORE              1u
#define VKM_TRIANGLES          3u
#define VKM_STRIP              4u
#define VKM_STEP_VERTEX        1u
#define VKM_STEP_INSTANCE      2u
#define VKM_STATUS_COMPLETED   4u
#define VKM_STATUS_ERROR       5u
#define VKM_CONCURRENT         1u
#define VKM_SCOPE_ALL          3u          /* buffers and textures */
#define VKM_FORMAT_D32         252u

/* ---- messages, by what they take and return ---- */

/* objc_msgSend() goes on to the method with the arguments as they are: it
 * has to be called as what the method is, never as what it is declared. */
static void (*vkm_message)(void) = (void (*)(void))objc_msgSend;
#define VKM_SEND(ret, params) ((ret (*) params)vkm_message)
#define VKM_SEL(name) sel_registerName(name)

static id vkm_send(id object, const char *name) { return VKM_SEND(id, (id, SEL))(object, VKM_SEL(name)); }
static id vkm_send_id(id object, const char *name, id v) { return VKM_SEND(id, (id, SEL, id))(object, VKM_SEL(name), v); }
static id vkm_send_uint(id object, const char *name, vkm_uint v)
{
   return VKM_SEND(id, (id, SEL, vkm_uint))(object, VKM_SEL(name), v);
}
static void vkm_set_uint(id object, const char *name, vkm_uint v)
{
   VKM_SEND(void, (id, SEL, vkm_uint))(object, VKM_SEL(name), v);
}
static void vkm_set_bool(id object, const char *name, int v)
{
   VKM_SEND(void, (id, SEL, BOOL))(object, VKM_SEL(name), v ? 1 : 0);
}
static void vkm_set_id(id object, const char *name, id v)
{
   VKM_SEND(void, (id, SEL, id))(object, VKM_SEL(name), v);
}
static int vkm_responds(id object, const char *name)
{
   return object && VKM_SEND(BOOL, (id, SEL, SEL))(object, VKM_SEL("respondsToSelector:"), VKM_SEL(name)) != 0;
}
/* the caller's to release */
static id vkm_make(const char *name) { return vkm_send((id)objc_getClass(name), "new"); }
static id vkm_retain(id object) { return object ? vkm_send(object, "retain") : NULL; }
static void vkm_release(id object)
{
   if (object)
      vkm_send(object, "release");
}
/* What Metal hands out without a reference goes with this. */
static id vkm_pool_new(void) { return vkm_make("NSAutoreleasePool"); }
static void vkm_pool_drain(id pool) { vkm_send(pool, "drain"); }

/* ---- the objects ---- */

typedef struct vkm_device vkm_device;

typedef struct vkm_memory
{
   id buffer;              /* NULL: images' */
   uint8_t *mapped;
   VkDeviceSize size;
} vkm_memory;

typedef struct vkm_buffer
{
   id buffer;              /* its memory's */
   VkDeviceSize offset, size;
} vkm_buffer;

typedef struct vkm_buffer_view
{
   const vkm_buffer *buffer;
   VkFormat format;
   VkDeviceSize offset;
} vkm_buffer_view;

typedef struct vkm_image
{
   id texture;
   VkFormat format;
   uint32_t width, height, layers, levels;
   VkImageUsageFlags usage;
   int is_depth;
} vkm_image;

typedef struct vkm_image_view
{
   vkm_image *image;
   id texture;             /* as a shader has it: the image's own, or a view of it */
   uint32_t base_level, base_layer;
} vkm_image_view;

typedef struct vkm_render_pass
{
   struct { VkFormat format; uint8_t load, store; } attachments[VKM_MAX_ATTACHMENTS];
   unsigned count, color_count;
   uint8_t color[VKM_MAX_ATTACHMENTS];
   int depth;              /* its attachment, or -1 */
} vkm_render_pass;

typedef struct vkm_framebuffer
{
   vkm_image_view *views[VKM_MAX_ATTACHMENTS];
   unsigned count;
   uint32_t width, height;
} vkm_framebuffer;

typedef struct vkm_set_layout
{
   struct { uint8_t type, there; int8_t dynamic; id immutable; } bindings[VKM_MAX_BINDINGS];
   unsigned dynamic_count;
} vkm_set_layout;

typedef struct vkm_shader_module
{
   uint32_t *words;
   unsigned count;
   uint64_t key;           /* of the words */
} vkm_shader_module;

/* What a stage of a pipeline takes: spvg_air_info, and of a texel buffer
 * the format its shader was made for. */
typedef struct vkm_stage
{
   spvg_air_info info;
   VkFormat texel_formats[SPVG_AIR_MAX_PLACES];
} vkm_stage;

typedef struct vkm_pipeline
{
   id state, depth;
   int compute;
   vkm_stage stages[2];    /* a vertex and a fragment shader; or a kernel, the first */
   unsigned n_stages;
   vkm_uint primitive, cull, winding;
   uint8_t vertex_buffers; /* a bit for each it reads */
} vkm_pipeline;

typedef struct vkm_slot
{
   id buffer, texture, sampler;
   VkDeviceSize offset;
   VkFormat format;        /* a texel buffer's */
} vkm_slot;

typedef struct vkm_set
{
   const vkm_set_layout *layout;
   vkm_slot slots[VKM_MAX_BINDINGS];
   vkm_set_layout own;     /* (the layout outlives no promise: a copy) */
} vkm_set;

typedef struct vkm_pool
{
   vkm_set *sets;
   unsigned max_sets, n_sets;
} vkm_pool;

typedef struct vkm_template
{
   VkDescriptorUpdateTemplateEntry entries[VKM_MAX_BINDINGS];
   unsigned count;
} vkm_template;

/* what an encoder has at a stage's places */
typedef struct vkm_row
{
   id buffers[VKM_ROW_BUFFERS], textures[VKM_ROW_TEXTURES], samplers[VKM_ROW_SAMPLERS];
   VkDeviceSize offsets[VKM_ROW_BUFFERS];
} vkm_row;

enum { VKM_NO_ENCODER = 0, VKM_BLIT, VKM_COMPUTE, VKM_RENDER };

typedef struct vkm_command_pool
{
   struct vkm_command_buffer *buffers; /* all it made */
} vkm_command_pool;

typedef struct vkm_command_buffer
{
   vkm_device *dev;
   struct vkm_command_buffer *next;
   id commands;            /* the MTLCommandBuffer, from where it begins until it is submitted */
   id encoder;
   int encoding;           /* VKM_*: what the encoder is for */
   int free;               /* freed: the pool's to hand out again */
   /* what is bound, for graphics [0] and for compute [1] */
   struct
   {
      const vkm_pipeline *pipeline;
      const vkm_set *sets[VKM_MAX_SETS];
      uint32_t offsets[VKM_MAX_SETS][VKM_MAX_DYNAMIC];
      int sets_dirty, push_dirty;
   } bound[2];
   /* and what the encoder has of it */
   const vkm_pipeline *has_pipeline;
   vkm_row rows[2];        /* the vertex and the fragment shader's; or the kernel's, the first */
   int has_view;           /* the viewport and the scissor as they are */
   uint8_t push[VKM_MAX_PUSH_BYTES];
   vkm_slot vertex_buffers[VKM_MAX_VERTEX_BUFFERS];
   vkm_viewport viewport;
   VkRect2D scissor;
   uint32_t target_width, target_height;
} vkm_command_buffer;

typedef struct vkm_fence
{
   id behind[VKM_MAX_BEHIND + 1];
   unsigned n;
   int signaled;
} vkm_fence;

struct vkm_device
{
   id dev, queue;
   int unified, indirect, concurrent;
   vkm_uint most_bytes;    /* a buffer's */
   size_t page;            /* the system's, for imported memory */
   char name[64];
   /* what was submitted since the last fence, and the last of all */
   id behind[VKM_MAX_BEHIND];
   unsigned n_behind;
   id last;
   struct { id buffer; uint32_t value; } fills[VKM_FILL_PATTERNS];
   unsigned n_fills;
   unsigned refusals;
   /* for the tests: shaders translated, pipelines made, shaders out of the
    * pipeline cache */
   retro_atomic_int_t counts[3];
   /* what vkCmdBlitImage is drawn with */
   struct
   {
      vkm_shader_module vertex, pixel;
      struct { vkm_uint format; vkm_pipeline *pipeline; } pipelines[VKM_BLIT_PIPELINES];
      unsigned n_pipelines;
      id samplers[2];                    /* nearest, linear */
      struct vkm_pipeline_cache *cache;  /* the pipeline cache there is, or NULL */
   } blit;
   /* the messages of every draw and dispatch: the vertex shader's, the
    * fragment shader's, the kernel's */
   struct
   {
      SEL buffer[3], offset[3], texture[3], sampler[3], bytes[3];
      SEL compute_state, dispatch, dispatch_indirect, barrier;
      SEL render_state, depth_state, viewport, scissor, cull, winding, draw, draw_instances, draw_from_instance;
      SEL status;
   } sel;
};

#define VKM_PTR(type, handle) ((type*)(uintptr_t)(handle))
#define VKM_HANDLE(type, pointer) ((type)(uintptr_t)(pointer))

static void vkm_refuse(vkm_device *d, const char *what)
{
   if (d)
      d->refusals++;
   fprintf(stderr, "[parallel-RDP on Metal] %s\n", what);
}

/* what Metal says of an NSError */
static void vkm_refuse_why(vkm_device *d, const char *what, id error)
{
   const id text = error ? vkm_send(error, "localizedDescription") : NULL;
   const char *why = text ? VKM_SEND(const char*, (id, SEL))(text, VKM_SEL("UTF8String")) : NULL;
   vkm_refuse(d, what);
   fprintf(stderr, "[parallel-RDP on Metal]    %s\n", why ? why : "no reason given");
}

unsigned vkmtl_refusals(VkDevice device)
{
   return VKM_PTR(vkm_device, device)->refusals;
}

void vkmtl_pipeline_counts(VkDevice device, unsigned counts[3])
{
   vkm_device *d = VKM_PTR(vkm_device, device);
   unsigned i;
   for (i = 0; i < 3; i++)
      counts[i] = (unsigned)retro_atomic_load_acquire_int(&d->counts[i]);
}

/* ---- memory ---- */

static VKAPI_ATTR void VKAPI_CALL vkm_GetPhysicalDeviceMemoryProperties(VkPhysicalDevice gpu,
      VkPhysicalDeviceMemoryProperties *props)
{
   (void)gpu;
   memset(props, 0, sizeof(*props));
   props->memoryTypeCount = VKM_MEMORY_TYPES;
   props->memoryTypes[VKM_MEMORY_DEVICE].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
   props->memoryTypes[VKM_MEMORY_HOST].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
      | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
   props->memoryTypes[VKM_MEMORY_HOST].heapIndex = 1;
   props->memoryTypes[VKM_MEMORY_IMAGES].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
   props->memoryHeapCount = 2;
   props->memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
   props->memoryHeaps[0].size = (VkDeviceSize)1 << 31;
   props->memoryHeaps[1].size = (VkDeviceSize)1 << 31;
}

static VKAPI_ATTR void VKAPI_CALL vkm_FreeMemory(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks *alloc)
{
   vkm_memory *m = VKM_PTR(vkm_memory, memory);
   (void)device;
   (void)alloc;
   if (!m)
      return;
   vkm_release(m->buffer);
   free(m);
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_AllocateMemory(VkDevice device, const VkMemoryAllocateInfo *info,
      const VkAllocationCallbacks *alloc, VkDeviceMemory *memory)
{
   vkm_device *d = VKM_PTR(vkm_device, device);
   const VkBaseInStructure *next;
   const VkImportMemoryHostPointerInfoEXT *import = NULL;
   vkm_memory *m;
   (void)alloc;
   if (info->memoryTypeIndex >= VKM_MEMORY_TYPES)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   for (next = (const VkBaseInStructure*)info->pNext; next; next = next->pNext)
      if (next->sType == VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT)
         import = (const VkImportMemoryHostPointerInfoEXT*)next;
   m = (vkm_memory*)calloc(1, sizeof(*m));
   if (!m)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   m->size = info->allocationSize;
   if (import)
   {
      /* the host's own pages, nothing copied */
      if (info->memoryTypeIndex != VKM_MEMORY_HOST || ((uintptr_t)import->pHostPointer & (d->page - 1))
            || (m->size & (d->page - 1)))
      {
         free(m);
         return VK_ERROR_INVALID_EXTERNAL_HANDLE;
      }
      m->buffer = VKM_SEND(id, (id, SEL, void*, vkm_uint, vkm_uint, void*))(d->dev,
            VKM_SEL("newBufferWithBytesNoCopy:length:options:deallocator:"), import->pHostPointer, (vkm_uint)m->size,
            VKM_OPTIONS(VKM_STORAGE_SHARED), NULL);
      if (!m->buffer)
      {
         free(m);
         return VK_ERROR_INVALID_EXTERNAL_HANDLE;
      }
      m->mapped = (uint8_t*)import->pHostPointer;
   }
   else if (info->memoryTypeIndex != VKM_MEMORY_IMAGES)
   {
      const int host = info->memoryTypeIndex == VKM_MEMORY_HOST;
      m->buffer = VKM_SEND(id, (id, SEL, vkm_uint, vkm_uint))(d->dev, VKM_SEL("newBufferWithLength:options:"),
            (vkm_uint)m->size, VKM_OPTIONS(host ? VKM_STORAGE_SHARED : VKM_STORAGE_PRIVATE));
      if (!m->buffer)
      {
         free(m);
         return VK_ERROR_OUT_OF_DEVICE_MEMORY;
      }
      if (host)
         m->mapped = VKM_SEND(uint8_t*, (id, SEL))(m->buffer, VKM_SEL("contents"));
   }
   *memory = VKM_HANDLE(VkDeviceMemory, m);
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_MapMemory(VkDevice device, VkDeviceMemory memory, VkDeviceSize offset,
      VkDeviceSize size, VkMemoryMapFlags flags, void **data)
{
   vkm_memory *m = VKM_PTR(vkm_memory, memory);
   (void)device;
   (void)size;
   (void)flags;
   if (!m->mapped)
      return VK_ERROR_MEMORY_MAP_FAILED;
   *data = m->mapped + offset;
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkm_UnmapMemory(VkDevice device, VkDeviceMemory memory)
{
   /* (mapped for as long as it lives) */
   (void)device;
   (void)memory;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_FlushMappedMemoryRanges(VkDevice device, uint32_t count,
      const VkMappedMemoryRange *ranges)
{
   (void)device;
   (void)count;
   (void)ranges;
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_GetMemoryHostPointerPropertiesEXT(VkDevice device,
      VkExternalMemoryHandleTypeFlagBits type, const void *pointer, VkMemoryHostPointerPropertiesEXT *props)
{
   (void)device;
   (void)pointer;
   if (type != VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT)
      return VK_ERROR_INVALID_EXTERNAL_HANDLE;
   props->memoryTypeBits = 1u << VKM_MEMORY_HOST;
   return VK_SUCCESS;
}

/* ---- buffers ---- */

static VKAPI_ATTR VkResult VKAPI_CALL vkm_CreateBuffer(VkDevice device, const VkBufferCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkBuffer *buffer)
{
   vkm_buffer *b = (vkm_buffer*)calloc(1, sizeof(*b));
   (void)device;
   (void)alloc;
   if (!b)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   b->size = info->size;
   *buffer = VKM_HANDLE(VkBuffer, b);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkm_DestroyBuffer(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)alloc;
   free(VKM_PTR(vkm_buffer, buffer));
}

static void vkm_no_dedicated(void *chain)
{
   VkBaseOutStructure *next;
   for (next = (VkBaseOutStructure*)chain; next; next = next->pNext)
      if (next->sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS)
      {
         ((VkMemoryDedicatedRequirements*)next)->prefersDedicatedAllocation = VK_FALSE;
         ((VkMemoryDedicatedRequirements*)next)->requiresDedicatedAllocation = VK_FALSE;
      }
}

static VKAPI_ATTR void VKAPI_CALL vkm_GetBufferMemoryRequirements2(VkDevice device,
      const VkBufferMemoryRequirementsInfo2 *info, VkMemoryRequirements2 *req)
{
   const vkm_buffer *b = VKM_PTR(vkm_buffer, info->buffer);
   (void)device;
   /* (a uniform buffer is bound at a multiple of 256) */
   req->memoryRequirements.size = (b->size + 255) & ~(VkDeviceSize)255;
   req->memoryRequirements.alignment = 256;
   req->memoryRequirements.memoryTypeBits = (1u << VKM_MEMORY_DEVICE) | (1u << VKM_MEMORY_HOST);
   vkm_no_dedicated(req->pNext);
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_BindBufferMemory(VkDevice device, VkBuffer buffer, VkDeviceMemory memory,
      VkDeviceSize offset)
{
   vkm_buffer *b = VKM_PTR(vkm_buffer, buffer);
   const vkm_memory *m = VKM_PTR(vkm_memory, memory);
   if (!m->buffer || (offset & 255) || offset + b->size > m->size)
   {
      vkm_refuse(VKM_PTR(vkm_device, device), "a buffer could not be placed in its memory");
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }
   b->buffer = m->buffer;
   b->offset = offset;
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_CreateBufferView(VkDevice device, const VkBufferViewCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkBufferView *view)
{
   vkm_buffer_view *v;
   (void)alloc;
   (void)device;
   v = (vkm_buffer_view*)calloc(1, sizeof(*v));
   if (!v)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   v->buffer = VKM_PTR(vkm_buffer, info->buffer);
   v->format = info->format;
   v->offset = info->offset;
   *view = VKM_HANDLE(VkBufferView, v);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkm_DestroyBufferView(VkDevice device, VkBufferView view, const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)alloc;
   free(VKM_PTR(vkm_buffer_view, view));
}

/* ---- images ---- */

/* A Vulkan format as Metal has it (0: not known), and a texel's bytes. The
 * 16-bit depth is not here: older systems have none, and the renderer takes
 * 32 bits where there are. */
static vkm_uint vkm_format(VkFormat format, unsigned *bytes)
{
   vkm_uint f;
   unsigned n = 4;
   switch (format)
   {
      case VK_FORMAT_R8G8B8A8_UNORM:      f = 70; break;
      case VK_FORMAT_R8G8B8A8_SRGB:       f = 71; break;
      case VK_FORMAT_R8G8B8A8_UINT:       f = 73; break;
      case VK_FORMAT_B8G8R8A8_UNORM:      f = 80; break;
      case VK_FORMAT_B8G8R8A8_SRGB:       f = 81; break;
      case VK_FORMAT_R8_UNORM:            f = 10; n = 1; break;
      case VK_FORMAT_R8_UINT:             f = 13; n = 1; break;
      case VK_FORMAT_R16G16_SFLOAT:       f = 65; break;
      case VK_FORMAT_R32_SFLOAT:          f = 55; break;
      case VK_FORMAT_R32G32_SFLOAT:       f = 105; n = 8; break;
      case VK_FORMAT_R32G32B32A32_SFLOAT: f = 125; n = 16; break;
      case VK_FORMAT_D32_SFLOAT:          f = VKM_FORMAT_D32; break;
      default:                            f = 0; n = 0; break;
   }
   if (bytes)
      *bytes = n;
   return f;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_CreateImage(VkDevice device, const VkImageCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkImage *image)
{
   vkm_device *d = VKM_PTR(vkm_device, device);
   const vkm_uint format = vkm_format(info->format, NULL);
   vkm_uint usage = 0;
   vkm_image *i;
   id desc;
   (void)alloc;
   if (!format || info->imageType != VK_IMAGE_TYPE_2D || info->samples != VK_SAMPLE_COUNT_1_BIT)
   {
      vkm_refuse(d, "an image of a kind not known here");
      return VK_ERROR_FORMAT_NOT_SUPPORTED;
   }
   i = (vkm_image*)calloc(1, sizeof(*i));
   if (!i)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   i->format = info->format;
   i->width = info->extent.width;
   i->height = info->extent.height;
   i->layers = info->arrayLayers;
   i->levels = info->mipLevels;
   i->usage = info->usage;
   i->is_depth = info->format == VK_FORMAT_D32_SFLOAT;
   if (info->usage & (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT
            | VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
      usage |= VKM_USAGE_READ;
   if (info->usage & VK_IMAGE_USAGE_STORAGE_BIT)
      usage |= VKM_USAGE_WRITE;
   /* (what a blit copies to, and what is cleared, is drawn to) */
   if ((info->usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))
         || ((info->usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) && !i->is_depth))
      usage |= VKM_USAGE_TARGET;
   if (info->flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)
      usage |= VKM_USAGE_VIEWS;
   desc = vkm_make("MTLTextureDescriptor");
   vkm_set_uint(desc, "setTextureType:", i->layers > 1 ? VKM_TEXTURE_2D_ARRAY : VKM_TEXTURE_2D);
   vkm_set_uint(desc, "setPixelFormat:", format);
   vkm_set_uint(desc, "setWidth:", i->width);
   vkm_set_uint(desc, "setHeight:", i->height);
   vkm_set_uint(desc, "setMipmapLevelCount:", i->levels);
   if (i->layers > 1)
      vkm_set_uint(desc, "setArrayLength:", i->layers);
   vkm_set_uint(desc, "setStorageMode:", VKM_STORAGE_PRIVATE);
   vkm_set_uint(desc, "setUsage:", usage);
   i->texture = vkm_send_id(d->dev, "newTextureWithDescriptor:", desc);
   vkm_release(desc);
   if (!i->texture)
   {
      vkm_refuse(d, "the device refused an image");
      free(i);
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }
   *image = VKM_HANDLE(VkImage, i);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkm_DestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks *alloc)
{
   vkm_image *i = VKM_PTR(vkm_image, image);
   (void)device;
   (void)alloc;
   if (!i)
      return;
   vkm_release(i->texture);
   free(i);
}

static VKAPI_ATTR void VKAPI_CALL vkm_GetImageMemoryRequirements(VkDevice device, VkImage image, VkMemoryRequirements *req)
{
   (void)device;
   (void)image;
   /* (the texture is an allocation of its own: this is a place in a block
    * that holds nothing) */
   req->size = 4096;
   req->alignment = 4096;
   req->memoryTypeBits = 1u << VKM_MEMORY_IMAGES;
}

static VKAPI_ATTR void VKAPI_CALL vkm_GetImageMemoryRequirements2(VkDevice device, const VkImageMemoryRequirementsInfo2 *info,
      VkMemoryRequirements2 *req)
{
   vkm_GetImageMemoryRequirements(device, info->image, &req->memoryRequirements);
   vkm_no_dedicated(req->pNext);
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_BindImageMemory(VkDevice device, VkImage image, VkDeviceMemory memory, VkDeviceSize offset)
{
   (void)device;
   (void)image;
   (void)memory;
   (void)offset;
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_CreateImageView(VkDevice device, const VkImageViewCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkImageView *view)
{
   vkm_device *d = VKM_PTR(vkm_device, device);
   vkm_image *image = VKM_PTR(vkm_image, info->image);
   vkm_image_view *v = (vkm_image_view*)calloc(1, sizeof(*v));
   const int is_array = info->viewType == VK_IMAGE_VIEW_TYPE_2D_ARRAY;
   const vkm_uint format = vkm_format(info->format, NULL);
   vkm_range levels, layers;
   (void)alloc;
   if (!v)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   if (!format || (info->viewType != VK_IMAGE_VIEW_TYPE_2D && !is_array))
   {
      vkm_refuse(d, "an image view of a kind not known here");
      free(v);
      return VK_ERROR_FORMAT_NOT_SUPPORTED;
   }
   levels.location = info->subresourceRange.baseMipLevel;
   levels.length = info->subresourceRange.levelCount == VK_REMAINING_MIP_LEVELS
      ? image->levels - levels.location : info->subresourceRange.levelCount;
   layers.location = info->subresourceRange.baseArrayLayer;
   layers.length = info->subresourceRange.layerCount == VK_REMAINING_ARRAY_LAYERS
      ? image->layers - layers.location : info->subresourceRange.layerCount;
   v->image = image;
   v->base_level = (uint32_t)levels.location;
   v->base_layer = (uint32_t)layers.location;
   if (     info->format == image->format && is_array == (image->layers > 1) && levels.length == image->levels
         && layers.length == image->layers)
      v->texture = vkm_retain(image->texture);
   else
      v->texture = VKM_SEND(id, (id, SEL, vkm_uint, vkm_uint, vkm_range, vkm_range))(image->texture,
            VKM_SEL("newTextureViewWithPixelFormat:textureType:levels:slices:"), format,
            is_array ? VKM_TEXTURE_2D_ARRAY : VKM_TEXTURE_2D, levels, layers);
   if (!v->texture)
   {
      vkm_refuse(d, "the device refused an image view");
      free(v);
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }
   *view = VKM_HANDLE(VkImageView, v);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkm_DestroyImageView(VkDevice device, VkImageView view, const VkAllocationCallbacks *alloc)
{
   vkm_image_view *v = VKM_PTR(vkm_image_view, view);
   (void)device;
   (void)alloc;
   if (!v)
      return;
   vkm_release(v->texture);
   free(v);
}

static vkm_uint vkm_address(VkSamplerAddressMode mode)
{
   switch (mode)
   {
      case VK_SAMPLER_ADDRESS_MODE_REPEAT:          return 2;
      case VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT: return 3;
      case VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER: return 4; /* (to nothing: every border here is) */
      default: break;
   }
   return 0;
}

/* (a VkSampler is the MTLSamplerState) */
static id vkm_sampler(vkm_device *d, const VkSamplerCreateInfo *info)
{
   const id desc = vkm_make("MTLSamplerDescriptor");
   id s;
   vkm_set_uint(desc, "setMinFilter:", info->minFilter == VK_FILTER_LINEAR);
   vkm_set_uint(desc, "setMagFilter:", info->magFilter == VK_FILTER_LINEAR);
   vkm_set_uint(desc, "setMipFilter:", info->mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR ? 2 : 1);
   vkm_set_uint(desc, "setSAddressMode:", vkm_address(info->addressModeU));
   vkm_set_uint(desc, "setTAddressMode:", vkm_address(info->addressModeV));
   if (info->anisotropyEnable)
      vkm_set_uint(desc, "setMaxAnisotropy:", (vkm_uint)info->maxAnisotropy);
   s = vkm_send_id(d->dev, "newSamplerStateWithDescriptor:", desc);
   vkm_release(desc);
   return s;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_CreateSampler(VkDevice device, const VkSamplerCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkSampler *sampler)
{
   const id s = vkm_sampler(VKM_PTR(vkm_device, device), info);
   (void)alloc;
   if (!s)
      return VK_ERROR_OUT_OF_DEVICE_MEMORY;
   *sampler = VKM_HANDLE(VkSampler, s);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkm_DestroySampler(VkDevice device, VkSampler sampler, const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)alloc;
   vkm_release((id)(uintptr_t)sampler);
}

/* ---- keys: what names a shader in the pipeline cache ---- */

static uint64_t vkm_key_word(uint64_t key, uint32_t word)
{
   key = (key ^ word) * (((uint64_t)0x9e3779b9u << 32) | 0x7f4a7c15u);
   return key ^ (key >> 29);
}

static uint64_t vkm_key_words(const uint32_t *words, size_t count)
{
   uint64_t key = ((uint64_t)0xcbf29ce4u << 32) | 0x84222325u;
   size_t i;
   for (i = 0; i < count; i++)
      key = vkm_key_word(key, words[i]);
   return key;
}

/* ---- shader modules, layouts ---- */

static VKAPI_ATTR VkResult VKAPI_CALL vkm_CreateShaderModule(VkDevice device, const VkShaderModuleCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkShaderModule *module)
{
   vkm_shader_module *s = (vkm_shader_module*)malloc(sizeof(*s) + info->codeSize);
   (void)device;
   (void)alloc;
   if (!s)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   s->words = (uint32_t*)(s + 1);
   s->count = (unsigned)(info->codeSize / 4);
   memcpy(s->words, info->pCode, info->codeSize);
   s->key = vkm_key_words(s->words, s->count);
   *module = VKM_HANDLE(VkShaderModule, s);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkm_DestroyShaderModule(VkDevice device, VkShaderModule module, const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)alloc;
   free(VKM_PTR(vkm_shader_module, module));
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_CreateDescriptorSetLayout(VkDevice device,
      const VkDescriptorSetLayoutCreateInfo *info, const VkAllocationCallbacks *alloc, VkDescriptorSetLayout *layout)
{
   vkm_device *d = VKM_PTR(vkm_device, device);
   vkm_set_layout *l = (vkm_set_layout*)calloc(1, sizeof(*l));
   unsigned i;
   (void)alloc;
   if (!l)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   for (i = 0; i < info->bindingCount; i++)
   {
      const VkDescriptorSetLayoutBinding *from = &info->pBindings[i];
      if (!from->descriptorCount)
         continue;
      if (from->binding >= VKM_MAX_BINDINGS || from->descriptorCount != 1)
      {
         vkm_refuse(d, "a descriptor set layout with an array, or a binding past what a set has here");
         free(l);
         return VK_ERROR_OUT_OF_HOST_MEMORY;
      }
      l->bindings[from->binding].type = (uint8_t)from->descriptorType;
      l->bindings[from->binding].there = 1;
      if (from->pImmutableSamplers)
         l->bindings[from->binding].immutable = (id)(uintptr_t)from->pImmutableSamplers[0];
   }
   /* the dynamic offsets come in the order of the bindings */
   for (i = 0; i < VKM_MAX_BINDINGS; i++)
   {
      l->bindings[i].dynamic = -1;
      if (l->bindings[i].there && l->bindings[i].type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC)
      {
         if (l->dynamic_count == VKM_MAX_DYNAMIC)
         {
            vkm_refuse(d, "a descriptor set layout with more dynamic uniform buffers than a set has here");
            free(l);
            return VK_ERROR_OUT_OF_HOST_MEMORY;
         }
         l->bindings[i].dynamic = (int8_t)l->dynamic_count++;
      }
   }
   *layout = VKM_HANDLE(VkDescriptorSetLayout, l);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkm_DestroyDescriptorSetLayout(VkDevice device, VkDescriptorSetLayout layout,
      const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)alloc;
   free(VKM_PTR(vkm_set_layout, layout));
}

/* (a pipeline's shaders say what they take: its layout adds nothing) */
static VKAPI_ATTR VkResult VKAPI_CALL vkm_CreatePipelineLayout(VkDevice device, const VkPipelineLayoutCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkPipelineLayout *layout)
{
   uint32_t i;
   int fits = info->setLayoutCount <= VKM_MAX_SETS;
   (void)alloc;
   for (i = 0; i < info->pushConstantRangeCount; i++)
      if (info->pPushConstantRanges[i].offset + info->pPushConstantRanges[i].size > VKM_MAX_PUSH_BYTES)
         fits = 0;
   if (!fits)
   {
      vkm_refuse(VKM_PTR(vkm_device, device), "a pipeline layout of more sets or push constants than there are here");
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   *layout = VKM_HANDLE(VkPipelineLayout, 1);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkm_DestroyPipelineLayout(VkDevice device, VkPipelineLayout layout,
      const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)layout;
   (void)alloc;
}

/* ---- the pipeline cache ----
 *
 * Its data, which the caller keeps in a file, is
 *
 *    the header (24 bytes: magic, version, the translator's stamp, the
 *       system it is for, the number of shaders, spvg_air_info's size)
 *    the index, sorted by key (key, where, size: 16 bytes each)
 *    the shaders, each its spvg_air_info and its library
 *
 * A shader's key is its SPIR-V, stage and specialization constants.
 *
 * Threads: pipelines are made on several at once and nothing here waits.
 * What a session adds goes in an array filled by index (an atomic counter
 * hands the index out, a flag publishes the shader). vkGetPipelineCacheData
 * is for when no thread makes pipelines any more. */
#define VKM_CACHE_MAGIC   0x4d4b5650u /* "PVKM" */
#define VKM_CACHE_VERSION 1u
#define VKM_CACHE_HEADER  24u

typedef struct vkm_cache_fresh
{
   uint64_t key;
   void *data;
   size_t size;
   retro_atomic_int_t ready;
} vkm_cache_fresh;

typedef struct vkm_pipeline_cache
{
   const unsigned char *data;   /* lent */
   const unsigned char *index;
   uint32_t n_index;
   vkm_cache_fresh *fresh;
   retro_atomic_int_t n_fresh;
} vkm_pipeline_cache;

/* The system the shaders are written for: Metal 2.0's, macOS 10.13 or iOS
 * 11, where the device answers to what came with it. */
static int vkm_system(const vkm_device *d)
{
   return (TARGET_OS_IPHONE ? AIR_IOS : AIR_MACOS) + (vkm_responds(d->dev, "argumentBuffersSupport") ? AIR_MACOS_10_13 : 0);
}

static uint32_t vkm_u32(const unsigned char *at)
{
   uint32_t v;
   memcpy(&v, at, 4);
   return v;
}

static uint64_t vkm_u64(const unsigned char *at)
{
   uint64_t v;
   memcpy(&v, at, 8);
   return v;
}

static int vkm_cache_fresh_count(vkm_pipeline_cache *c)
{
   const int n = retro_atomic_load_acquire_int(&c->n_fresh);
   return n > VKM_CACHE_NEW ? VKM_CACHE_NEW : n;
}

static vkm_pipeline *vkm_blit_pipeline(vkm_device *d, vkm_uint format);

static VKAPI_ATTR void VKAPI_CALL vkm_DestroyPipelineCache(VkDevice device, VkPipelineCache cache, const VkAllocationCallbacks *alloc)
{
   vkm_pipeline_cache *c = VKM_PTR(vkm_pipeline_cache, cache);
   vkm_device *d = VKM_PTR(vkm_device, device);
   int i, n;
   (void)alloc;
   if (!c)
      return;
   if (d->blit.cache == c)
      d->blit.cache = NULL;
   n = vkm_cache_fresh_count(c);
   for (i = 0; i < n; i++)
      if (retro_atomic_load_acquire_int(&c->fresh[i].ready))
         free(c->fresh[i].data);
   free(c->fresh);
   free(c);
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_CreatePipelineCache(VkDevice device, const VkPipelineCacheCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkPipelineCache *cache)
{
   vkm_device *d = VKM_PTR(vkm_device, device);
   vkm_pipeline_cache *c = (vkm_pipeline_cache*)calloc(1, sizeof(*c));
   const unsigned char *data = (const unsigned char*)info->pInitialData;
   uint32_t i;
   (void)alloc;
   *cache = VK_NULL_HANDLE;
   if (c)
      c->fresh = (vkm_cache_fresh*)calloc(VKM_CACHE_NEW, sizeof(*c->fresh));
   if (!c || !c->fresh)
   {
      free(c);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   retro_atomic_int_init(&c->n_fresh, 0);
   for (i = 0; i < VKM_CACHE_NEW; i++)
      retro_atomic_int_init(&c->fresh[i].ready, 0);
   /* another version's, or another translator's: none of it */
   if (data && info->initialDataSize >= VKM_CACHE_HEADER && vkm_u32(data) == VKM_CACHE_MAGIC
         && vkm_u32(data + 4) == VKM_CACHE_VERSION && vkm_u32(data + 8) == (uint32_t)SPVG_AIR_SOURCES
         && vkm_u32(data + 12) == (uint32_t)vkm_system(d) && vkm_u32(data + 20) == (uint32_t)sizeof(spvg_air_info)
         && VKM_CACHE_HEADER + (uint64_t)vkm_u32(data + 16) * 16 <= info->initialDataSize)
   {
      c->data = data;
      c->index = data + VKM_CACHE_HEADER;
      c->n_index = vkm_u32(data + 16);
      /* (a shader that would end past the data is no shader) */
      for (i = 0; i < c->n_index; i++)
      {
         const unsigned char *e = c->index + (size_t)i * 16;
         if ((uint64_t)vkm_u32(e + 8) + vkm_u32(e + 12) > info->initialDataSize
               || vkm_u32(e + 12) < sizeof(spvg_air_info))
            c->n_index = 0;
      }
   }
   *cache = VKM_HANDLE(VkPipelineCache, c);
   /* the blit the renderer makes (the video interface's downscale), now
    * and not when a frame first needs it */
   d->blit.cache = c;
   vkm_blit_pipeline(d, 70);
   return VK_SUCCESS;
}

/* A stage's shader: what it takes, and its library, the cache's or its own
 * to free. */
typedef struct vkm_code
{
   spvg_air_info info;
   const void *data;
   size_t size;
   void *own;
} vkm_code;

/* What the renderer's texel buffers hold, which Metal's shaders are made
 * for: by the stage and the place. vkm_bind holds what is bound to it. */
typedef struct vkm_texels
{
   spvg_air_texel texel;
   VkFormat format;
} vkm_texels;
static const vkm_texels vkm_texels_drawn[] = {
   { { 1, 0, 8, 1, 0 },  VK_FORMAT_R8_UINT },              /* the video interface's gamma table */
   { { 0, 1, 32, 4, 1 }, VK_FORMAT_R32G32B32A32_SINT },    /* and its lines */
   { { 0, 2, 8, 1, 0 },  VK_FORMAT_R8_UINT }
};
static const vkm_texels vkm_texels_computed[] = {
   { { 1, 0, 16, 4, 0 }, VK_FORMAT_R16G16B16A16_UINT },    /* span jobs */
   { { 1, 10, 8, 1, 0 }, VK_FORMAT_R8_UINT }               /* the blender's divider */
};
#define VKM_TEXELS(compute, count) \
   (*(count) = (compute) ? sizeof(vkm_texels_computed) / sizeof(vkm_texels_computed[0]) \
      : sizeof(vkm_texels_drawn) / sizeof(vkm_texels_drawn[0]), (compute) ? vkm_texels_computed : vkm_texels_drawn)

static int vkm_code_get(vkm_device *d, vkm_pipeline_cache *c, const VkPipelineShaderStageCreateInfo *stage, vkm_code *code)
{
   const vkm_shader_module *s = VKM_PTR(vkm_shader_module, stage->module);
   const VkSpecializationInfo *spec = stage->pSpecializationInfo;
   uint64_t key = vkm_key_word(s->key, (uint32_t)stage->stage);
   const unsigned char *kept = NULL;
   size_t kept_size = 0, n_texels, at;
   const vkm_texels *known = VKM_TEXELS(stage->stage == VK_SHADER_STAGE_COMPUTE_BIT, &n_texels);
   spvg_air_texel texels[4];
   spvg_spec specs[32];
   unsigned n_specs = 0, i;
   air_blob blob;
   void *scratch;
   int failed;
   memset(code, 0, sizeof(*code));
   if (spec)
      for (i = 0; i < spec->mapEntryCount && n_specs < 32; i++)
      {
         uint32_t v = 0;
         if (spec->pMapEntries[i].size > 4)
         {
            vkm_refuse(d, "a specialization constant wider than a word");
            return 0;
         }
         memcpy(&v, (const char*)spec->pData + spec->pMapEntries[i].offset, spec->pMapEntries[i].size);
         specs[n_specs].id = spec->pMapEntries[i].constantID;
         specs[n_specs++].value = v;
         key = vkm_key_word(vkm_key_word(key, spec->pMapEntries[i].constantID), v);
      }
   if (c)
   {
      uint32_t low = 0, high = c->n_index;
      const int n = vkm_cache_fresh_count(c);
      while (low < high && !kept)
      {
         const uint32_t mid = low + (high - low) / 2;
         const unsigned char *e = c->index + (size_t)mid * 16;
         if (vkm_u64(e) == key)
         {
            kept = c->data + vkm_u32(e + 8);
            kept_size = vkm_u32(e + 12);
         }
         else if (vkm_u64(e) < key)
            low = mid + 1;
         else
            high = mid;
      }
      for (i = 0; i < (unsigned)n && !kept; i++)
         if (retro_atomic_load_acquire_int(&c->fresh[i].ready) && c->fresh[i].key == key)
         {
            kept = (const unsigned char*)c->fresh[i].data;
            kept_size = c->fresh[i].size;
         }
      if (kept)
      {
         memcpy(&code->info, kept, sizeof(code->info));
         code->data = kept + sizeof(code->info);
         code->size = kept_size - sizeof(code->info);
         retro_atomic_fetch_add_int(&d->counts[2], 1);
         return 1;
      }
   }
   /* (pipelines are made at load and on the pipeline workers, off the
    * frame's threads: each translation has its own scratch) */
   scratch = malloc(spvg_air_scratch_size());
   if (!scratch)
      return 0;
   for (at = 0; at < n_texels; at++)
      texels[at] = known[at].texel;
   memset(&blob, 0, sizeof(blob));
   failed = spvg_air_from_spirv(scratch, s->words, s->count, vkm_system(d), specs, n_specs, texels, (unsigned)n_texels,
         &code->info, &blob);
   if (failed)
   {
      unsigned opcode = 0;
      char text[96];
      const int line = spvg_air_refused_at(scratch, &opcode);
      sprintf(text, "a shader was not translated (spvg_air.c line %d, opcode %u)", line, opcode);
      vkm_refuse(d, text);
   }
   free(scratch);
   if (!failed)
   {
      /* as the cache has it: what it takes, then the library */
      unsigned char *whole = (unsigned char*)malloc(sizeof(code->info) + blob.air_size);
      if (whole)
      {
         memcpy(whole, &code->info, sizeof(code->info));
         memcpy(whole + sizeof(code->info), blob.air_data, blob.air_size);
         code->data = whole + sizeof(code->info);
         code->size = blob.air_size;
         code->own = whole;
         retro_atomic_fetch_add_int(&d->counts[0], 1);
         if (c)
         {
            const int to = retro_atomic_fetch_add_int(&c->n_fresh, 1);
            if (to < VKM_CACHE_NEW)
            {
               c->fresh[to].key = key;
               c->fresh[to].data = whole;
               c->fresh[to].size = sizeof(code->info) + blob.air_size;
               code->own = NULL;
               retro_atomic_store_release_int(&c->fresh[to].ready, 1);
            }
         }
      }
      else
         failed = 1;
   }
   air_blob_free(&blob);
   return !failed;
}

static int vkm_cache_compare(const void *a, const void *b)
{
   const uint64_t x = ((const vkm_cache_fresh*)a)->key, y = ((const vkm_cache_fresh*)b)->key;
   return x < y ? -1 : x > y;
}

/* The cache's data, as vkCreatePipelineCache takes it back. A size of 0:
 * the session added nothing, and what it was given is still all there is. */
static VKAPI_ATTR VkResult VKAPI_CALL vkm_GetPipelineCacheData(VkDevice device, VkPipelineCache cache, size_t *size, void *data)
{
   vkm_pipeline_cache *c = VKM_PTR(vkm_pipeline_cache, cache);
   unsigned char *base = (unsigned char*)data, *index;
   const int n_fresh = c ? vkm_cache_fresh_count(c) : 0;
   uint32_t head[6], n_index, old;
   uint64_t total, where;
   int i, kept = 0;
   if (!n_fresh)
   {
      *size = 0;
      return VK_SUCCESS;
   }
   /* sorted, and a shader two threads translated at once kept once */
   qsort(c->fresh, (size_t)n_fresh, sizeof(*c->fresh), vkm_cache_compare);
   total = 0;
   for (i = 0; i < n_fresh; i++)
      if (!i || c->fresh[i].key != c->fresh[i - 1].key)
      {
         kept++;
         total += (c->fresh[i].size + 3) & ~(size_t)3;
      }
   for (old = 0; old < c->n_index; old++)
      total += (vkm_u32(c->index + (size_t)old * 16 + 12) + 3u) & ~3u;
   n_index = c->n_index + (uint32_t)kept;
   where = VKM_CACHE_HEADER + (uint64_t)n_index * 16;
   total += where;
   /* grown past what is worth keeping: the next session starts it over */
   if (total > VKM_CACHE_MAX_BYTES)
   {
      n_index = 0;
      total = VKM_CACHE_HEADER;
   }
   if (!base)
   {
      *size = (size_t)total;
      return VK_SUCCESS;
   }
   if (*size < total)
      return VK_INCOMPLETE;
   *size = (size_t)total;
   head[0] = VKM_CACHE_MAGIC;
   head[1] = VKM_CACHE_VERSION;
   head[2] = (uint32_t)SPVG_AIR_SOURCES;
   head[3] = (uint32_t)vkm_system(VKM_PTR(vkm_device, device));
   head[4] = n_index;
   head[5] = (uint32_t)sizeof(spvg_air_info);
   memcpy(base, head, sizeof(head));
   if (!n_index)
      return VK_SUCCESS;
   index = base + VKM_CACHE_HEADER;
   old = 0;
   i = 0;
   while (old < c->n_index || i < n_fresh)
   {
      const unsigned char *e = c->index + (size_t)old * 16;
      const void *from;
      uint32_t place[2];
      uint64_t key;
      if (i && i < n_fresh && c->fresh[i].key == c->fresh[i - 1].key)
      {
         i++;
         continue;
      }
      if (i >= n_fresh || (old < c->n_index && vkm_u64(e) < c->fresh[i].key))
      {
         key = vkm_u64(e);
         from = c->data + vkm_u32(e + 8);
         place[1] = vkm_u32(e + 12);
         old++;
      }
      else
      {
         key = c->fresh[i].key;
         from = c->fresh[i].data;
         place[1] = (uint32_t)c->fresh[i].size;
         i++;
      }
      place[0] = (uint32_t)where;
      memcpy(index, &key, 8);
      memcpy(index + 8, place, 8);
      index += 16;
      memcpy(base + where, from, place[1]);
      memset(base + where + place[1], 0, ((place[1] + 3u) & ~3u) - place[1]);
      where += (place[1] + 3u) & ~3u;
   }
   return VK_SUCCESS;
}

/* ---- pipelines ---- */

/* The function of a stage, retained, and what it takes in @out. */
static id vkm_function(vkm_device *d, vkm_pipeline_cache *c, const VkPipelineShaderStageCreateInfo *stage, vkm_stage *out)
{
   size_t n_texels, t;
   const vkm_texels *known = VKM_TEXELS(stage->stage == VK_SHADER_STAGE_COMPUTE_BIT, &n_texels);
   id data, library, function = NULL, error = NULL;
   vkm_code code;
   unsigned i;
   if (!vkm_code_get(d, c, stage, &code))
      return NULL;
   out->info = code.info;
   for (i = 0; i < out->info.n_places; i++)
      for (t = 0; t < n_texels; t++)
         if (out->info.places[i].kind == SPVG_AIR_TEXELS && known[t].texel.set == out->info.places[i].set
               && known[t].texel.binding == out->info.places[i].binding)
            out->texel_formats[i] = known[t].format;
   data = dispatch_data_create(code.data, code.size, NULL, NULL);
   library = VKM_SEND(id, (id, SEL, id, id*))(d->dev, VKM_SEL("newLibraryWithData:error:"), data, &error);
   vkm_release(data);
   free(code.own);
   if (library)
      function = vkm_send_id(library, "newFunctionWithName:",
            VKM_SEND(id, (id, SEL, const char*))((id)objc_getClass("NSString"), VKM_SEL("stringWithUTF8String:"), "main0"));
   if (!function)
      vkm_refuse_why(d, "Metal refused a shader", error);
   vkm_release(library);
   return function;
}

static void vkm_pipeline_free(vkm_pipeline *p)
{
   if (!p)
      return;
   vkm_release(p->state);
   vkm_release(p->depth);
   free(p);
}

static VKAPI_ATTR void VKAPI_CALL vkm_DestroyPipeline(VkDevice device, VkPipeline pipeline, const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)alloc;
   vkm_pipeline_free(VKM_PTR(vkm_pipeline, pipeline));
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_CreateComputePipelines(VkDevice device, VkPipelineCache cache, uint32_t count,
      const VkComputePipelineCreateInfo *infos, const VkAllocationCallbacks *alloc, VkPipeline *pipelines)
{
   vkm_device *d = VKM_PTR(vkm_device, device);
   VkResult worst = VK_SUCCESS;
   uint32_t k;
   (void)alloc;
   for (k = 0; k < count; k++)
   {
      const id pool = vkm_pool_new();
      vkm_pipeline *p = (vkm_pipeline*)calloc(1, sizeof(*p));
      id function = NULL, error = NULL;
      if (p)
         function = vkm_function(d, VKM_PTR(vkm_pipeline_cache, cache), &infos[k].stage, &p->stages[0]);
      if (function)
      {
         const uint32_t *size = p->stages[0].info.local_size;
         p->compute = 1;
         p->n_stages = 1;
         p->state = VKM_SEND(id, (id, SEL, id, id*))(d->dev, VKM_SEL("newComputePipelineStateWithFunction:error:"), function,
               &error);
         if (!p->state)
            vkm_refuse_why(d, "the device refused a compute pipeline", error);
         else if (VKM_SEND(vkm_uint, (id, SEL))(p->state, VKM_SEL("maxTotalThreadsPerThreadgroup"))
               < (vkm_uint)size[0] * size[1] * size[2])
         {
            vkm_refuse(d, "a compute shader's groups are larger than this device's");
            vkm_release(p->state);
            p->state = NULL;
         }
         vkm_release(function);
      }
      vkm_pool_drain(pool);
      if (p && p->state)
      {
         retro_atomic_fetch_add_int(&d->counts[1], 1);
         pipelines[k] = VKM_HANDLE(VkPipeline, p);
      }
      else
      {
         vkm_pipeline_free(p);
         pipelines[k] = VK_NULL_HANDLE;
         worst = VK_ERROR_OUT_OF_DEVICE_MEMORY;
      }
   }
   return worst;
}

static vkm_uint vkm_blend(VkBlendFactor factor)
{
   /* (zero, one, the source's colour and one less it, ...) */
   static const uint8_t map[15] = { 0, 1, 2, 3, 6, 7, 4, 5, 8, 9, 11, 12, 13, 14, 10 };
   return (unsigned)factor < 15 ? map[factor] : 1;
}

/* an attribute's format; 0: not one here */
static vkm_uint vkm_vertex_format(VkFormat format)
{
   switch (format)
   {
      case VK_FORMAT_R32_SFLOAT:          return 28;
      case VK_FORMAT_R32G32_SFLOAT:       return 29;
      case VK_FORMAT_R32G32B32_SFLOAT:    return 30;
      case VK_FORMAT_R32G32B32A32_SFLOAT: return 31;
      default: break;
   }
   return 0;
}

static vkm_pipeline *vkm_graphics_pipeline(vkm_device *d, vkm_pipeline_cache *c, const VkGraphicsPipelineCreateInfo *info,
      const vkm_render_pass *pass)
{
   vkm_pipeline *p = (vkm_pipeline*)calloc(1, sizeof(*p));
   id functions[2] = { NULL, NULL }, desc, colors, error = NULL;
   int failed = !p;
   uint32_t i;
   for (i = 0; i < info->stageCount && !failed; i++)
   {
      const int which = info->pStages[i].stage == VK_SHADER_STAGE_VERTEX_BIT ? 0
         : info->pStages[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT ? 1 : -1;
      if (which < 0 || functions[which])
         failed = 1;
      else if (!(functions[which] = vkm_function(d, c, &info->pStages[i], &p->stages[which])))
         failed = 1;
   }
   if (failed || !functions[0])
   {
      vkm_release(functions[0]);
      vkm_release(functions[1]);
      free(p);
      return NULL;
   }
   p->n_stages = functions[1] ? 2 : 1;
   desc = vkm_make("MTLRenderPipelineDescriptor");
   vkm_set_id(desc, "setVertexFunction:", functions[0]);
   if (functions[1])
      vkm_set_id(desc, "setFragmentFunction:", functions[1]);

   if (info->pVertexInputState && info->pVertexInputState->vertexAttributeDescriptionCount)
   {
      const VkPipelineVertexInputStateCreateInfo *vi = info->pVertexInputState;
      const id vertices = vkm_send((id)objc_getClass("MTLVertexDescriptor"), "vertexDescriptor");
      const id attributes = vkm_send(vertices, "attributes"), layouts = vkm_send(vertices, "layouts");
      for (i = 0; i < vi->vertexAttributeDescriptionCount; i++)
      {
         const VkVertexInputAttributeDescription *from = &vi->pVertexAttributeDescriptions[i];
         const id to = vkm_send_uint(attributes, "objectAtIndexedSubscript:", from->location);
         if (from->binding >= VKM_MAX_VERTEX_BUFFERS || !vkm_vertex_format(from->format))
         {
            failed = 1;
            break;
         }
         vkm_set_uint(to, "setFormat:", vkm_vertex_format(from->format));
         vkm_set_uint(to, "setOffset:", from->offset);
         vkm_set_uint(to, "setBufferIndex:", VKM_VERTEX_BUFFER(from->binding));
         p->vertex_buffers |= (uint8_t)(1u << from->binding);
      }
      for (i = 0; i < vi->vertexBindingDescriptionCount && !failed; i++)
      {
         const VkVertexInputBindingDescription *from = &vi->pVertexBindingDescriptions[i];
         id to;
         if (from->binding >= VKM_MAX_VERTEX_BUFFERS || !(p->vertex_buffers & (1u << from->binding)))
            continue;
         to = vkm_send_uint(layouts, "objectAtIndexedSubscript:", VKM_VERTEX_BUFFER(from->binding));
         vkm_set_uint(to, "setStride:", from->stride);
         vkm_set_uint(to, "setStepFunction:", from->inputRate == VK_VERTEX_INPUT_RATE_INSTANCE ? VKM_STEP_INSTANCE : VKM_STEP_VERTEX);
      }
      vkm_set_id(desc, "setVertexDescriptor:", vertices);
   }
   switch (info->pInputAssemblyState ? info->pInputAssemblyState->topology : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST)
   {
      case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP: p->primitive = VKM_STRIP; break;
      case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST:  p->primitive = VKM_TRIANGLES; break;
      default: failed = 1; break;
   }
   if (info->pRasterizationState)
   {
      const VkPipelineRasterizationStateCreateInfo *r = info->pRasterizationState;
      p->cull = r->cullMode == VK_CULL_MODE_FRONT_BIT ? 1 : r->cullMode == VK_CULL_MODE_BACK_BIT ? 2 : 0;
      /* (the position's y is turned over and the picture is the same one: a
       * triangle turns on the screen as it does on Vulkan) */
      p->winding = r->frontFace == VK_FRONT_FACE_COUNTER_CLOCKWISE;
   }
   colors = vkm_send(desc, "colorAttachments");
   for (i = 0; i < pass->color_count; i++)
   {
      const id to = vkm_send_uint(colors, "objectAtIndexedSubscript:", i);
      vkm_set_uint(to, "setPixelFormat:", vkm_format(pass->attachments[pass->color[i]].format, NULL));
      if (info->pColorBlendState && i < info->pColorBlendState->attachmentCount)
      {
         const VkPipelineColorBlendAttachmentState *from = &info->pColorBlendState->pAttachments[i];
         const unsigned mask = from->colorWriteMask;
         /* (red is the lowest bit there and the highest here) */
         vkm_set_uint(to, "setWriteMask:", (mask & 1u) << 3 | (mask & 2u) << 1 | (mask & 4u) >> 1 | (mask & 8u) >> 3);
         if (from->blendEnable)
         {
            if (from->colorBlendOp > VK_BLEND_OP_MAX || from->alphaBlendOp > VK_BLEND_OP_MAX)
               failed = 1;
            vkm_set_bool(to, "setBlendingEnabled:", 1);
            vkm_set_uint(to, "setSourceRGBBlendFactor:", vkm_blend(from->srcColorBlendFactor));
            vkm_set_uint(to, "setDestinationRGBBlendFactor:", vkm_blend(from->dstColorBlendFactor));
            vkm_set_uint(to, "setSourceAlphaBlendFactor:", vkm_blend(from->srcAlphaBlendFactor));
            vkm_set_uint(to, "setDestinationAlphaBlendFactor:", vkm_blend(from->dstAlphaBlendFactor));
            /* (add, subtract, reverse subtract, min, max: the same) */
            vkm_set_uint(to, "setRgbBlendOperation:", (vkm_uint)from->colorBlendOp);
            vkm_set_uint(to, "setAlphaBlendOperation:", (vkm_uint)from->alphaBlendOp);
         }
      }
   }
   if (pass->depth >= 0)
   {
      const VkPipelineDepthStencilStateCreateInfo *ds = info->pDepthStencilState;
      const id depth = vkm_make("MTLDepthStencilDescriptor");
      vkm_set_uint(desc, "setDepthAttachmentPixelFormat:", vkm_format(pass->attachments[pass->depth].format, NULL));
      if (ds)
      {
         if (ds->stencilTestEnable)
            failed = 1;
         /* (never, less, equal, ...: the same) */
         vkm_set_uint(depth, "setDepthCompareFunction:", ds->depthTestEnable ? (vkm_uint)ds->depthCompareOp : 7);
         vkm_set_bool(depth, "setDepthWriteEnabled:", ds->depthWriteEnable != 0);
      }
      p->depth = vkm_send_id(d->dev, "newDepthStencilStateWithDescriptor:", depth);
      vkm_release(depth);
   }
   if (failed)
      vkm_refuse(d, "a graphics pipeline of a kind not known here");
   else
   {
      p->state = VKM_SEND(id, (id, SEL, id, id*))(d->dev, VKM_SEL("newRenderPipelineStateWithDescriptor:error:"), desc, &error);
      if (!p->state)
         vkm_refuse_why(d, "the device refused a graphics pipeline", error);
   }
   vkm_release(desc);
   vkm_release(functions[0]);
   vkm_release(functions[1]);
   if (!p->state)
   {
      vkm_pipeline_free(p);
      return NULL;
   }
   retro_atomic_fetch_add_int(&d->counts[1], 1);
   return p;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_CreateGraphicsPipelines(VkDevice device, VkPipelineCache cache, uint32_t count,
      const VkGraphicsPipelineCreateInfo *infos, const VkAllocationCallbacks *alloc, VkPipeline *pipelines)
{
   VkResult worst = VK_SUCCESS;
   uint32_t k;
   (void)alloc;
   for (k = 0; k < count; k++)
   {
      const id pool = vkm_pool_new();
      vkm_pipeline *p = vkm_graphics_pipeline(VKM_PTR(vkm_device, device), VKM_PTR(vkm_pipeline_cache, cache), &infos[k],
            VKM_PTR(vkm_render_pass, infos[k].renderPass));
      vkm_pool_drain(pool);
      pipelines[k] = VKM_HANDLE(VkPipeline, p);
      if (!p)
         worst = VK_ERROR_OUT_OF_DEVICE_MEMORY;
   }
   return worst;
}

/* ---- descriptor pools, sets, update templates ---- */

static VKAPI_ATTR VkResult VKAPI_CALL vkm_CreateDescriptorPool(VkDevice device, const VkDescriptorPoolCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkDescriptorPool *pool)
{
   vkm_pool *p = (vkm_pool*)calloc(1, sizeof(*p));
   (void)device;
   (void)alloc;
   if (p)
      p->sets = (vkm_set*)malloc((info->maxSets ? info->maxSets : 1) * sizeof(*p->sets));
   if (!p || !p->sets)
   {
      free(p);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   p->max_sets = info->maxSets;
   *pool = VKM_HANDLE(VkDescriptorPool, p);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkm_DestroyDescriptorPool(VkDevice device, VkDescriptorPool pool, const VkAllocationCallbacks *alloc)
{
   vkm_pool *p = VKM_PTR(vkm_pool, pool);
   (void)device;
   (void)alloc;
   if (!p)
      return;
   free(p->sets);
   free(p);
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_ResetDescriptorPool(VkDevice device, VkDescriptorPool pool, VkDescriptorPoolResetFlags flags)
{
   (void)device;
   (void)flags;
   VKM_PTR(vkm_pool, pool)->n_sets = 0;
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_AllocateDescriptorSets(VkDevice device, const VkDescriptorSetAllocateInfo *info,
      VkDescriptorSet *sets)
{
   vkm_pool *p = VKM_PTR(vkm_pool, info->descriptorPool);
   uint32_t i;
   (void)device;
   for (i = 0; i < info->descriptorSetCount; i++)
   {
      vkm_set *s;
      unsigned b;
      if (p->n_sets >= p->max_sets)
         return VK_ERROR_OUT_OF_POOL_MEMORY;
      s = &p->sets[p->n_sets++];
      s->own = *VKM_PTR(vkm_set_layout, info->pSetLayouts[i]);
      s->layout = &s->own;
      memset(s->slots, 0, sizeof(s->slots));
      for (b = 0; b < VKM_MAX_BINDINGS; b++)
         s->slots[b].sampler = s->own.bindings[b].immutable;
      sets[i] = VKM_HANDLE(VkDescriptorSet, s);
   }
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_CreateDescriptorUpdateTemplate(VkDevice device,
      const VkDescriptorUpdateTemplateCreateInfo *info, const VkAllocationCallbacks *alloc,
      VkDescriptorUpdateTemplate *update_template)
{
   vkm_template *t;
   (void)alloc;
   if (info->descriptorUpdateEntryCount > VKM_MAX_BINDINGS
         || info->templateType != VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET)
   {
      vkm_refuse(VKM_PTR(vkm_device, device), "a descriptor update template of a kind not known here");
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   t = (vkm_template*)calloc(1, sizeof(*t));
   if (!t)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   t->count = info->descriptorUpdateEntryCount;
   memcpy(t->entries, info->pDescriptorUpdateEntries, t->count * sizeof(t->entries[0]));
   *update_template = VKM_HANDLE(VkDescriptorUpdateTemplate, t);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkm_DestroyDescriptorUpdateTemplate(VkDevice device, VkDescriptorUpdateTemplate update_template,
      const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)alloc;
   free(VKM_PTR(vkm_template, update_template));
}

static VKAPI_ATTR void VKAPI_CALL vkm_UpdateDescriptorSetWithTemplate(VkDevice device, VkDescriptorSet descriptor_set,
      VkDescriptorUpdateTemplate update_template, const void *data)
{
   vkm_set *set = VKM_PTR(vkm_set, descriptor_set);
   const vkm_template *t = VKM_PTR(vkm_template, update_template);
   unsigned i;
   for (i = 0; i < t->count; i++)
   {
      const VkDescriptorUpdateTemplateEntry *e = &t->entries[i];
      const void *at = (const char*)data + e->offset;
      vkm_slot *slot;
      if (e->dstBinding >= VKM_MAX_BINDINGS || !e->descriptorCount)
         continue;
      slot = &set->slots[e->dstBinding];
      switch (e->descriptorType)
      {
         case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:
         case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
         case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:
         {
            const VkDescriptorBufferInfo *from = (const VkDescriptorBufferInfo*)at;
            const vkm_buffer *b = VKM_PTR(vkm_buffer, from->buffer);
            slot->buffer = b ? b->buffer : NULL;
            slot->offset = b ? b->offset + from->offset : 0;
            break;
         }
         case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:
         case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:
         {
            const vkm_buffer_view *v = VKM_PTR(vkm_buffer_view, *(const VkBufferView*)at);
            slot->buffer = v ? v->buffer->buffer : NULL;
            slot->offset = v ? v->buffer->offset + v->offset : 0;
            slot->format = v ? v->format : VK_FORMAT_UNDEFINED;
            break;
         }
         case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
         case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
         case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
         case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:
         case VK_DESCRIPTOR_TYPE_SAMPLER:
         {
            const VkDescriptorImageInfo *from = (const VkDescriptorImageInfo*)at;
            const vkm_image_view *v = VKM_PTR(vkm_image_view, from->imageView);
            const int has_sampler = e->descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
               || e->descriptorType == VK_DESCRIPTOR_TYPE_SAMPLER;
            if (e->descriptorType != VK_DESCRIPTOR_TYPE_SAMPLER)
               slot->texture = v ? v->texture : NULL;
            if (has_sampler && !set->layout->bindings[e->dstBinding].immutable)
               slot->sampler = (id)(uintptr_t)from->sampler;
            break;
         }
         default:
            vkm_refuse(VKM_PTR(vkm_device, device), "a descriptor of a kind not known here");
            break;
      }
   }
}

/* ---- command buffers ---- */

static VKAPI_ATTR VkResult VKAPI_CALL vkm_CreateCommandPool(VkDevice device, const VkCommandPoolCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkCommandPool *pool)
{
   vkm_command_pool *p = (vkm_command_pool*)calloc(1, sizeof(*p));
   (void)device;
   (void)info;
   (void)alloc;
   if (!p)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   *pool = VKM_HANDLE(VkCommandPool, p);
   return VK_SUCCESS;
}

static void vkm_end_encoder(vkm_command_buffer *cb)
{
   if (!cb->encoder)
      return;
   vkm_send(cb->encoder, "endEncoding");
   vkm_release(cb->encoder);
   cb->encoder = NULL;
   cb->encoding = VKM_NO_ENCODER;
}

/* what was recorded and not submitted let go */
static void vkm_abandon(vkm_command_buffer *cb)
{
   vkm_end_encoder(cb);
   vkm_release(cb->commands);
   cb->commands = NULL;
}

static VKAPI_ATTR void VKAPI_CALL vkm_DestroyCommandPool(VkDevice device, VkCommandPool pool, const VkAllocationCallbacks *alloc)
{
   vkm_command_pool *p = VKM_PTR(vkm_command_pool, pool);
   vkm_command_buffer *cb, *next;
   (void)device;
   (void)alloc;
   if (!p)
      return;
   for (cb = p->buffers; cb; cb = next)
   {
      next = cb->next;
      vkm_abandon(cb);
      free(cb);
   }
   free(p);
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_ResetCommandPool(VkDevice device, VkCommandPool pool, VkCommandPoolResetFlags flags)
{
   (void)device;
   (void)pool;
   (void)flags;
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkm_TrimCommandPool(VkDevice device, VkCommandPool pool, VkCommandPoolTrimFlags flags)
{
   (void)device;
   (void)pool;
   (void)flags;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_AllocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo *info,
      VkCommandBuffer *buffers)
{
   vkm_command_pool *p = VKM_PTR(vkm_command_pool, info->commandPool);
   uint32_t i;
   for (i = 0; i < info->commandBufferCount; i++)
   {
      vkm_command_buffer *cb;
      for (cb = p->buffers; cb; cb = cb->next)
         if (cb->free)
            break;
      if (!cb)
      {
         cb = (vkm_command_buffer*)calloc(1, sizeof(*cb));
         if (!cb)
            return VK_ERROR_OUT_OF_HOST_MEMORY;
         cb->dev = VKM_PTR(vkm_device, device);
         cb->next = p->buffers;
         p->buffers = cb;
      }
      cb->free = 0;
      buffers[i] = VKM_HANDLE(VkCommandBuffer, cb);
   }
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkm_FreeCommandBuffers(VkDevice device, VkCommandPool pool, uint32_t count,
      const VkCommandBuffer *buffers)
{
   uint32_t i;
   (void)device;
   (void)pool;
   for (i = 0; i < count; i++)
      if (buffers[i])
      {
         vkm_abandon(VKM_PTR(vkm_command_buffer, buffers[i]));
         VKM_PTR(vkm_command_buffer, buffers[i])->free = 1;
      }
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_BeginCommandBuffer(VkCommandBuffer buffer, const VkCommandBufferBeginInfo *info)
{
   vkm_command_buffer *cb = VKM_PTR(vkm_command_buffer, buffer);
   id pool;
   (void)info;
   vkm_abandon(cb);
   pool = vkm_pool_new();
   cb->commands = vkm_retain(vkm_send(cb->dev->queue, "commandBuffer"));
   vkm_pool_drain(pool);
   memset(cb->bound, 0, sizeof(cb->bound));
   memset(cb->vertex_buffers, 0, sizeof(cb->vertex_buffers));
   return cb->commands ? VK_SUCCESS : VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_EndCommandBuffer(VkCommandBuffer buffer)
{
   vkm_end_encoder(VKM_PTR(vkm_command_buffer, buffer));
   return VK_SUCCESS;
}

/* A new encoder has nothing set. */
static void vkm_encoder_begun(vkm_command_buffer *cb, int what)
{
   cb->encoding = what;
   cb->has_pipeline = NULL;
   cb->has_view = 0;
   memset(cb->rows, 0, sizeof(cb->rows));
   cb->bound[what == VKM_COMPUTE].sets_dirty = cb->bound[what == VKM_COMPUTE].push_dirty = 1;
}

/* The encoder for copies or for dispatches: the one there is, or one begun
 * (none is asked for inside a render pass). */
static id vkm_encoder(vkm_command_buffer *cb, int what)
{
   id pool;
   if (cb->encoding == what)
      return cb->encoder;
   vkm_end_encoder(cb);
   pool = vkm_pool_new();
   if (what == VKM_BLIT)
      cb->encoder = vkm_send(cb->commands, "blitCommandEncoder");
   else if (cb->dev->concurrent)
      cb->encoder = vkm_send_uint(cb->commands, "computeCommandEncoderWithDispatchType:", VKM_CONCURRENT);
   else
      cb->encoder = vkm_send(cb->commands, "computeCommandEncoder");
   vkm_retain(cb->encoder);
   vkm_pool_drain(pool);
   vkm_encoder_begun(cb, what);
   return cb->encoder;
}

static VKAPI_ATTR void VKAPI_CALL vkm_CmdBindPipeline(VkCommandBuffer buffer, VkPipelineBindPoint bind_point, VkPipeline pipeline)
{
   VKM_PTR(vkm_command_buffer, buffer)->bound[bind_point == VK_PIPELINE_BIND_POINT_COMPUTE].pipeline
      = VKM_PTR(vkm_pipeline, pipeline);
}

static VKAPI_ATTR void VKAPI_CALL vkm_CmdBindDescriptorSets(VkCommandBuffer buffer, VkPipelineBindPoint bind_point,
      VkPipelineLayout layout, uint32_t first, uint32_t count, const VkDescriptorSet *sets, uint32_t offset_count,
      const uint32_t *offsets)
{
   vkm_command_buffer *cb = VKM_PTR(vkm_command_buffer, buffer);
   const unsigned point = bind_point == VK_PIPELINE_BIND_POINT_COMPUTE;
   uint32_t i, used = 0;
   (void)layout;
   for (i = 0; i < count && first + i < VKM_MAX_SETS; i++)
   {
      const vkm_set *s = VKM_PTR(vkm_set, sets[i]);
      unsigned k;
      cb->bound[point].sets[first + i] = s;
      for (k = 0; s && k < s->layout->dynamic_count; k++)
         cb->bound[point].offsets[first + i][k] = used < offset_count ? offsets[used++] : 0;
   }
   cb->bound[point].sets_dirty = 1;
}

static VKAPI_ATTR void VKAPI_CALL vkm_CmdPushConstants(VkCommandBuffer buffer, VkPipelineLayout layout, VkShaderStageFlags stages,
      uint32_t offset, uint32_t size, const void *values)
{
   vkm_command_buffer *cb = VKM_PTR(vkm_command_buffer, buffer);
   (void)layout;
   (void)stages;
   if (offset + size > VKM_MAX_PUSH_BYTES)
      return;
   memcpy(cb->push + offset, values, size);
   cb->bound[0].push_dirty = cb->bound[1].push_dirty = 1;
}

static void vkm_put_buffer(vkm_command_buffer *cb, unsigned row, unsigned stage, unsigned at, id buffer, VkDeviceSize offset)
{
   vkm_row *has = &cb->rows[row];
   if (has->buffers[at] == buffer)
   {
      if (has->offsets[at] == offset)
         return;
      VKM_SEND(void, (id, SEL, vkm_uint, vkm_uint))(cb->encoder, cb->dev->sel.offset[stage], (vkm_uint)offset, at);
   }
   else
      VKM_SEND(void, (id, SEL, id, vkm_uint, vkm_uint))(cb->encoder, cb->dev->sel.buffer[stage], buffer, (vkm_uint)offset, at);
   has->buffers[at] = buffer;
   has->offsets[at] = offset;
}

/* What stage @row of the bound pipeline reads and writes, set on the
 * encoder where it is not there yet. */
static int vkm_bind(vkm_command_buffer *cb, unsigned point, unsigned row, int push_only)
{
   vkm_device *d = cb->dev;
   const vkm_stage *s = &cb->bound[point].pipeline->stages[row];
   const unsigned stage = point ? 2 : row;
   vkm_row *has = &cb->rows[row];
   unsigned i;
   for (i = 0; i < s->info.n_places; i++)
   {
      const spvg_air_place *p = &s->info.places[i];
      const vkm_set *set;
      const vkm_slot *slot;
      if (p->kind == SPVG_AIR_PUSH)
      {
         VKM_SEND(void, (id, SEL, const void*, vkm_uint, vkm_uint))(cb->encoder, d->sel.bytes[stage], cb->push,
               VKM_MAX_PUSH_BYTES, p->index);
         has->buffers[p->index] = NULL;
         continue;
      }
      if (push_only)
         continue;
      set = p->set < VKM_MAX_SETS && p->binding < VKM_MAX_BINDINGS ? cb->bound[point].sets[p->set] : NULL;
      slot = set ? &set->slots[p->binding] : NULL;
      switch (p->kind)
      {
         case SPVG_AIR_TEXTURE:
            if (!slot || !slot->texture)
               goto missing;
            if (has->textures[p->index] != slot->texture)
               VKM_SEND(void, (id, SEL, id, vkm_uint))(cb->encoder, d->sel.texture[stage], slot->texture, p->index);
            has->textures[p->index] = slot->texture;
            break;
         case SPVG_AIR_SAMPLER:
            if (!slot || !slot->sampler)
               goto missing;
            if (has->samplers[p->index] != slot->sampler)
               VKM_SEND(void, (id, SEL, id, vkm_uint))(cb->encoder, d->sel.sampler[stage], slot->sampler, p->index);
            has->samplers[p->index] = slot->sampler;
            break;
         default:
         {
            VkDeviceSize offset;
            int dynamic;
            if (!slot || !slot->buffer)
               goto missing;
            if (p->kind == SPVG_AIR_TEXELS && slot->format != s->texel_formats[i])
            {
               vkm_refuse(d, "a texel buffer of another format than its shader was made for");
               return 0;
            }
            dynamic = set->layout->bindings[p->binding].dynamic;
            offset = slot->offset + (dynamic >= 0 ? cb->bound[point].offsets[p->set][dynamic] : 0);
            vkm_put_buffer(cb, row, stage, p->index, slot->buffer, offset);
            break;
         }
      }
   }
   return 1;
missing:
   vkm_refuse(d, "a shader reads what no descriptor set has");
   return 0;
}

/* What a draw (@point 0) or a dispatch (1) uses, set on the encoder: only
 * what changed since the last one. */
static int vkm_flush(vkm_command_buffer *cb, unsigned point)
{
   const vkm_pipeline *p = cb->bound[point].pipeline;
   const int all = cb->has_pipeline != p || cb->bound[point].sets_dirty;
   vkm_device *d = cb->dev;
   unsigned i;
   if (!p)
      return 0;
   if (cb->has_pipeline != p)
   {
      if (point)
         VKM_SEND(void, (id, SEL, id))(cb->encoder, d->sel.compute_state, p->state);
      else
      {
         VKM_SEND(void, (id, SEL, id))(cb->encoder, d->sel.render_state, p->state);
         if (p->depth)
            VKM_SEND(void, (id, SEL, id))(cb->encoder, d->sel.depth_state, p->depth);
         VKM_SEND(void, (id, SEL, vkm_uint))(cb->encoder, d->sel.cull, p->cull);
         VKM_SEND(void, (id, SEL, vkm_uint))(cb->encoder, d->sel.winding, p->winding);
      }
   }
   if (all || cb->bound[point].push_dirty)
      for (i = 0; i < p->n_stages; i++)
         if (!vkm_bind(cb, point, i, !all))
            return 0;
   cb->has_pipeline = p;
   cb->bound[point].sets_dirty = cb->bound[point].push_dirty = 0;
   return 1;
}

static VKAPI_ATTR void VKAPI_CALL vkm_CmdDispatch(VkCommandBuffer buffer, uint32_t x, uint32_t y, uint32_t z)
{
   vkm_command_buffer *cb = VKM_PTR(vkm_command_buffer, buffer);
   vkm_size groups, threads;
   if (!x || !y || !z)
      return;
   vkm_encoder(cb, VKM_COMPUTE);
   if (!vkm_flush(cb, 1))
      return;
   groups.width = x;
   groups.height = y;
   groups.depth = z;
   threads.width = cb->has_pipeline->stages[0].info.local_size[0];
   threads.height = cb->has_pipeline->stages[0].info.local_size[1];
   threads.depth = cb->has_pipeline->stages[0].info.local_size[2];
   VKM_SEND(void, (id, SEL, vkm_size, vkm_size))(cb->encoder, cb->dev->sel.dispatch, groups, threads);
}

static VKAPI_ATTR void VKAPI_CALL vkm_CmdDispatchIndirect(VkCommandBuffer buffer, VkBuffer arguments, VkDeviceSize offset)
{
   vkm_command_buffer *cb = VKM_PTR(vkm_command_buffer, buffer);
   const vkm_buffer *b = VKM_PTR(vkm_buffer, arguments);
   vkm_size threads;
   if (!cb->dev->indirect)
   {
      vkm_refuse(cb->dev, "an indirect dispatch, which this GPU has not");
      return;
   }
   vkm_encoder(cb, VKM_COMPUTE);
   if (!vkm_flush(cb, 1))
      return;
   threads.width = cb->has_pipeline->stages[0].info.local_size[0];
   threads.height = cb->has_pipeline->stages[0].info.local_size[1];
   threads.depth = cb->has_pipeline->stages[0].info.local_size[2];
   VKM_SEND(void, (id, SEL, id, vkm_uint, vkm_size))(cb->encoder, cb->dev->sel.dispatch_indirect, b->buffer,
         (vkm_uint)(b->offset + offset), threads);
}

static void vkm_copy(id encoder, id from, VkDeviceSize from_offset, id to, VkDeviceSize to_offset, VkDeviceSize size)
{
   VKM_SEND(void, (id, SEL, id, vkm_uint, id, vkm_uint, vkm_uint))(encoder,
         VKM_SEL("copyFromBuffer:sourceOffset:toBuffer:destinationOffset:size:"), from, (vkm_uint)from_offset, to,
         (vkm_uint)to_offset, (vkm_uint)size);
}

static VKAPI_ATTR void VKAPI_CALL vkm_CmdCopyBuffer(VkCommandBuffer buffer, VkBuffer source, VkBuffer destination,
      uint32_t count, const VkBufferCopy *regions)
{
   vkm_command_buffer *cb = VKM_PTR(vkm_command_buffer, buffer);
   const vkm_buffer *src = VKM_PTR(vkm_buffer, source), *dst = VKM_PTR(vkm_buffer, destination);
   uint32_t i;
   for (i = 0; i < count; i++)
   {
      const VkBufferCopy *r = &regions[i];
      /* (macOS copies whole words) */
      if ((r->srcOffset | r->dstOffset | r->size) & 3)
         vkm_refuse(cb->dev, "a copy of less than whole words");
      else if (r->size)
         vkm_copy(vkm_encoder(cb, VKM_BLIT), src->buffer, src->offset + r->srcOffset, dst->buffer, dst->offset + r->dstOffset,
               r->size);
   }
}

/* Memory of @value, to copy from: Metal fills with one byte. Made the first
 * time a value that is not one byte over is asked for (the renderer's are
 * few, at load). */
static id vkm_fill_source(vkm_device *d, uint32_t value)
{
   uint32_t *at;
   id made;
   unsigned i;
   for (i = 0; i < d->n_fills; i++)
      if (d->fills[i].value == value)
         return d->fills[i].buffer;
   if (d->n_fills == VKM_FILL_PATTERNS)
      return NULL;
   made = VKM_SEND(id, (id, SEL, vkm_uint, vkm_uint))(d->dev, VKM_SEL("newBufferWithLength:options:"), VKM_FILL_BYTES,
         VKM_OPTIONS(VKM_STORAGE_SHARED));
   if (!made)
      return NULL;
   at = VKM_SEND(uint32_t*, (id, SEL))(made, VKM_SEL("contents"));
   for (i = 0; i < VKM_FILL_BYTES / 4; i++)
      at[i] = value;
   d->fills[d->n_fills].buffer = made;
   d->fills[d->n_fills++].value = value;
   return made;
}

static VKAPI_ATTR void VKAPI_CALL vkm_CmdFillBuffer(VkCommandBuffer buffer, VkBuffer destination, VkDeviceSize offset,
      VkDeviceSize size, uint32_t value)
{
   vkm_command_buffer *cb = VKM_PTR(vkm_command_buffer, buffer);
   const vkm_buffer *dst = VKM_PTR(vkm_buffer, destination);
   id from;
   if (size == VK_WHOLE_SIZE)
      size = (dst->size - offset) & ~(VkDeviceSize)3;
   if (!size)
      return;
   if (value == (value & 255u) * 0x01010101u)
   {
      vkm_range range;
      range.location = (vkm_uint)(dst->offset + offset);
      range.length = (vkm_uint)size;
      VKM_SEND(void, (id, SEL, id, vkm_range, uint8_t))(vkm_encoder(cb, VKM_BLIT), VKM_SEL("fillBuffer:range:value:"),
            dst->buffer, range, (uint8_t)value);
      return;
   }
   from = vkm_fill_source(cb->dev, value);
   if (!from)
   {
      vkm_refuse(cb->dev, "a buffer filled with one value too many");
      return;
   }
   while (size)
   {
      const VkDeviceSize n = size < VKM_FILL_BYTES ? size : VKM_FILL_BYTES;
      vkm_copy(vkm_encoder(cb, VKM_BLIT), from, 0, dst->buffer, dst->offset + offset, n);
      offset += n;
      size -= n;
   }
}

static VKAPI_ATTR void VKAPI_CALL vkm_CmdPipelineBarrier(VkCommandBuffer buffer, VkPipelineStageFlags src_stages,
      VkPipelineStageFlags dst_stages, VkDependencyFlags flags, uint32_t memory_count, const VkMemoryBarrier *memory,
      uint32_t buffer_count, const VkBufferMemoryBarrier *buffers, uint32_t image_count, const VkImageMemoryBarrier *images)
{
   /* Between encoders Metal keeps the order of writes and reads itself.
    * Within one of dispatches that run side by side it is told. */
   vkm_command_buffer *cb = VKM_PTR(vkm_command_buffer, buffer);
   (void)src_stages;
   (void)flags;
   (void)memory_count;
   (void)memory;
   (void)buffer_count;
   (void)buffers;
   (void)image_count;
   (void)images;
   if (cb->encoding != VKM_COMPUTE || !cb->dev->concurrent)
      return;
   /* (what says how many groups are dispatched is read before any of them
    * runs: another encoder is after all of this one) */
   if (dst_stages & (VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_ALL_COMMANDS_BIT))
      vkm_end_encoder(cb);
   else if (dst_stages & VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT)
      VKM_SEND(void, (id, SEL, vkm_uint))(cb->encoder, cb->dev->sel.barrier, VKM_SCOPE_ALL);
}

/* ---- render passes and drawing ---- */

static VKAPI_ATTR VkResult VKAPI_CALL vkm_CreateRenderPass(VkDevice device, const VkRenderPassCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkRenderPass *pass)
{
   vkm_render_pass *p;
   const VkSubpassDescription *sub = info->pSubpasses;
   uint32_t i;
   (void)alloc;
   if (info->subpassCount != 1 || info->attachmentCount > VKM_MAX_ATTACHMENTS || sub->colorAttachmentCount > 8)
   {
      vkm_refuse(VKM_PTR(vkm_device, device), "a render pass of more than one subpass");
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   p = (vkm_render_pass*)calloc(1, sizeof(*p));
   if (!p)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   p->count = info->attachmentCount;
   for (i = 0; i < p->count; i++)
   {
      p->attachments[i].format = info->pAttachments[i].format;
      p->attachments[i].load = info->pAttachments[i].loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR ? VKM_LOAD_CLEAR
         : info->pAttachments[i].loadOp == VK_ATTACHMENT_LOAD_OP_LOAD ? VKM_LOAD : VKM_LOAD_NOT;
      p->attachments[i].store = info->pAttachments[i].storeOp == VK_ATTACHMENT_STORE_OP_STORE ? VKM_STORE : VKM_STORE_NOT;
   }
   for (i = 0; i < sub->colorAttachmentCount; i++)
      if (sub->pColorAttachments[i].attachment != VK_ATTACHMENT_UNUSED)
         p->color[p->color_count++] = (uint8_t)sub->pColorAttachments[i].attachment;
   p->depth = sub->pDepthStencilAttachment && sub->pDepthStencilAttachment->attachment != VK_ATTACHMENT_UNUSED
      ? (int)sub->pDepthStencilAttachment->attachment : -1;
   *pass = VKM_HANDLE(VkRenderPass, p);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkm_DestroyRenderPass(VkDevice device, VkRenderPass pass, const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)alloc;
   free(VKM_PTR(vkm_render_pass, pass));
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_CreateFramebuffer(VkDevice device, const VkFramebufferCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkFramebuffer *framebuffer)
{
   vkm_framebuffer *f = (vkm_framebuffer*)calloc(1, sizeof(*f));
   uint32_t i;
   (void)device;
   (void)alloc;
   if (!f || info->attachmentCount > VKM_MAX_ATTACHMENTS)
   {
      free(f);
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   }
   f->count = info->attachmentCount;
   f->width = info->width;
   f->height = info->height;
   for (i = 0; i < f->count; i++)
      f->views[i] = VKM_PTR(vkm_image_view, info->pAttachments[i]);
   *framebuffer = VKM_HANDLE(VkFramebuffer, f);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkm_DestroyFramebuffer(VkDevice device, VkFramebuffer framebuffer, const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)alloc;
   free(VKM_PTR(vkm_framebuffer, framebuffer));
}

static vkm_color vkm_clear_color(VkFormat format, const VkClearColorValue *from)
{
   /* (an integer target takes its value as numbers all the same) */
   const int is_integer = format == VK_FORMAT_R8G8B8A8_UINT || format == VK_FORMAT_R8_UINT;
   vkm_color c;
   c.red   = is_integer ? (double)from->uint32[0] : (double)from->float32[0];
   c.green = is_integer ? (double)from->uint32[1] : (double)from->float32[1];
   c.blue  = is_integer ? (double)from->uint32[2] : (double)from->float32[2];
   c.alpha = is_integer ? (double)from->uint32[3] : (double)from->float32[3];
   return c;
}

/* @to, an attachment of a pass's descriptor: a level and layer of @image */
static void vkm_attach(id to, const vkm_image *image, uint32_t level, uint32_t layer, unsigned load, unsigned store,
      const vkm_color *clear)
{
   vkm_set_id(to, "setTexture:", image->texture);
   if (level)
      vkm_set_uint(to, "setLevel:", level);
   if (layer)
      vkm_set_uint(to, "setSlice:", layer);
   vkm_set_uint(to, "setLoadAction:", load);
   vkm_set_uint(to, "setStoreAction:", store);
   if (load == VKM_LOAD_CLEAR && clear)
      VKM_SEND(void, (id, SEL, vkm_color))(to, VKM_SEL("setClearColor:"), *clear);
}

static id vkm_pass_descriptor(void)
{
   return vkm_send((id)objc_getClass("MTLRenderPassDescriptor"), "renderPassDescriptor");
}

static id vkm_pass_color(id desc, unsigned i)
{
   return vkm_send_uint(vkm_send(desc, "colorAttachments"), "objectAtIndexedSubscript:", i);
}

static void vkm_begin_pass(vkm_command_buffer *cb, id desc, uint32_t width, uint32_t height)
{
   vkm_end_encoder(cb);
   cb->encoder = vkm_retain(vkm_send_id(cb->commands, "renderCommandEncoderWithDescriptor:", desc));
   cb->target_width = width;
   cb->target_height = height;
   vkm_encoder_begun(cb, VKM_RENDER);
}

static VKAPI_ATTR void VKAPI_CALL vkm_CmdBeginRenderPass(VkCommandBuffer buffer, const VkRenderPassBeginInfo *info,
      VkSubpassContents contents)
{
   vkm_command_buffer *cb = VKM_PTR(vkm_command_buffer, buffer);
   const vkm_render_pass *p = VKM_PTR(vkm_render_pass, info->renderPass);
   const vkm_framebuffer *f = VKM_PTR(vkm_framebuffer, info->framebuffer);
   const id pool = vkm_pool_new(), desc = vkm_pass_descriptor();
   unsigned i;
   (void)contents;
   for (i = 0; i < p->color_count; i++)
   {
      const unsigned a = p->color[i];
      const vkm_image_view *v = f->views[a];
      vkm_color clear;
      memset(&clear, 0, sizeof(clear));
      if (p->attachments[a].load == VKM_LOAD_CLEAR && a < info->clearValueCount)
         clear = vkm_clear_color(p->attachments[a].format, &info->pClearValues[a].color);
      vkm_attach(vkm_pass_color(desc, i), v->image, v->base_level, v->base_layer, p->attachments[a].load,
            p->attachments[a].store, &clear);
   }
   if (p->depth >= 0)
   {
      const vkm_image_view *v = f->views[p->depth];
      const id to = vkm_send(desc, "depthAttachment");
      vkm_attach(to, v->image, v->base_level, v->base_layer, p->attachments[p->depth].load, p->attachments[p->depth].store, NULL);
      if (p->attachments[p->depth].load == VKM_LOAD_CLEAR && (unsigned)p->depth < info->clearValueCount)
         VKM_SEND(void, (id, SEL, double))(to, VKM_SEL("setClearDepth:"), info->pClearValues[p->depth].depthStencil.depth);
   }
   vkm_begin_pass(cb, desc, f->width, f->height);
   vkm_pool_drain(pool);
}

static VKAPI_ATTR void VKAPI_CALL vkm_CmdEndRenderPass(VkCommandBuffer buffer)
{
   vkm_end_encoder(VKM_PTR(vkm_command_buffer, buffer));
}

static VKAPI_ATTR void VKAPI_CALL vkm_CmdSetViewport(VkCommandBuffer buffer, uint32_t first, uint32_t count, const VkViewport *viewports)
{
   vkm_command_buffer *cb = VKM_PTR(vkm_command_buffer, buffer);
   if (first || !count)
      return;
   cb->viewport.x = viewports[0].x;
   cb->viewport.y = viewports[0].y;
   cb->viewport.width = viewports[0].width;
   cb->viewport.height = viewports[0].height;
   cb->viewport.znear = viewports[0].minDepth;
   cb->viewport.zfar = viewports[0].maxDepth;
   cb->has_view = 0;
}

static VKAPI_ATTR void VKAPI_CALL vkm_CmdSetScissor(VkCommandBuffer buffer, uint32_t first, uint32_t count, const VkRect2D *scissors)
{
   vkm_command_buffer *cb = VKM_PTR(vkm_command_buffer, buffer);
   if (first || !count)
      return;
   cb->scissor = scissors[0];
   cb->has_view = 0;
}

static VKAPI_ATTR void VKAPI_CALL vkm_CmdBindVertexBuffers(VkCommandBuffer buffer, uint32_t first, uint32_t count,
      const VkBuffer *buffers, const VkDeviceSize *offsets)
{
   vkm_command_buffer *cb = VKM_PTR(vkm_command_buffer, buffer);
   uint32_t i;
   for (i = 0; i < count && first + i < VKM_MAX_VERTEX_BUFFERS; i++)
   {
      const vkm_buffer *b = VKM_PTR(vkm_buffer, buffers[i]);
      cb->vertex_buffers[first + i].buffer = b ? b->buffer : NULL;
      cb->vertex_buffers[first + i].offset = b ? b->offset + offsets[i] : 0;
   }
}

/* The viewport and the scissor on the encoder; 0: nothing would be drawn.
 * (Metal takes no scissor outside what is drawn into, or an empty one.) */
static int vkm_view(vkm_command_buffer *cb)
{
   const int64_t x0 = cb->scissor.offset.x > 0 ? cb->scissor.offset.x : 0;
   const int64_t y0 = cb->scissor.offset.y > 0 ? cb->scissor.offset.y : 0;
   int64_t x1 = (int64_t)cb->scissor.offset.x + cb->scissor.extent.width;
   int64_t y1 = (int64_t)cb->scissor.offset.y + cb->scissor.extent.height;
   vkm_rect r;
   if (x1 > cb->target_width)
      x1 = cb->target_width;
   if (y1 > cb->target_height)
      y1 = cb->target_height;
   if (x1 <= x0 || y1 <= y0)
      return 0;
   if (cb->has_view)
      return 1;
   r.x = (vkm_uint)x0;
   r.y = (vkm_uint)y0;
   r.width = (vkm_uint)(x1 - x0);
   r.height = (vkm_uint)(y1 - y0);
   VKM_SEND(void, (id, SEL, vkm_viewport))(cb->encoder, cb->dev->sel.viewport, cb->viewport);
   VKM_SEND(void, (id, SEL, vkm_rect))(cb->encoder, cb->dev->sel.scissor, r);
   cb->has_view = 1;
   return 1;
}

static VKAPI_ATTR void VKAPI_CALL vkm_CmdDraw(VkCommandBuffer buffer, uint32_t vertices, uint32_t instances, uint32_t first_vertex,
      uint32_t first_instance)
{
   vkm_command_buffer *cb = VKM_PTR(vkm_command_buffer, buffer);
   vkm_device *d = cb->dev;
   unsigned i;
   if (!vertices || !instances || cb->encoding != VKM_RENDER || !vkm_view(cb) || !vkm_flush(cb, 0))
      return;
   for (i = 0; i < VKM_MAX_VERTEX_BUFFERS; i++)
      if (cb->has_pipeline->vertex_buffers & (1u << i))
      {
         if (!cb->vertex_buffers[i].buffer)
         {
            vkm_refuse(d, "a draw with no vertex buffer");
            return;
         }
         vkm_put_buffer(cb, 0, 0, VKM_VERTEX_BUFFER(i), cb->vertex_buffers[i].buffer, cb->vertex_buffers[i].offset);
      }
   /* (from another instance than the first: not on every GPU there is, and
    * asked only where it is needed) */
   if (first_instance)
      VKM_SEND(void, (id, SEL, vkm_uint, vkm_uint, vkm_uint, vkm_uint, vkm_uint))(cb->encoder, d->sel.draw_from_instance,
            cb->has_pipeline->primitive, first_vertex, vertices, instances, first_instance);
   else if (instances > 1)
      VKM_SEND(void, (id, SEL, vkm_uint, vkm_uint, vkm_uint, vkm_uint))(cb->encoder, d->sel.draw_instances,
            cb->has_pipeline->primitive, first_vertex, vertices, instances);
   else
      VKM_SEND(void, (id, SEL, vkm_uint, vkm_uint, vkm_uint))(cb->encoder, d->sel.draw, cb->has_pipeline->primitive,
            first_vertex, vertices);
}

/* ---- copies into images, and clears ---- */

static VKAPI_ATTR void VKAPI_CALL vkm_CmdCopyBufferToImage(VkCommandBuffer buffer, VkBuffer source, VkImage destination,
      VkImageLayout layout, uint32_t count, const VkBufferImageCopy *regions)
{
   vkm_command_buffer *cb = VKM_PTR(vkm_command_buffer, buffer);
   const vkm_buffer *src = VKM_PTR(vkm_buffer, source);
   const vkm_image *dst = VKM_PTR(vkm_image, destination);
   unsigned bytes = 0;
   uint32_t i, k;
   (void)layout;
   vkm_format(dst->format, &bytes);
   for (i = 0; i < count; i++)
   {
      const VkBufferImageCopy *r = &regions[i];
      const vkm_uint pitch = (vkm_uint)(r->bufferRowLength ? r->bufferRowLength : r->imageExtent.width) * bytes;
      const vkm_uint image = pitch * (r->bufferImageHeight ? r->bufferImageHeight : r->imageExtent.height);
      vkm_size size;
      vkm_origin at;
      size.width = r->imageExtent.width;
      size.height = r->imageExtent.height;
      size.depth = 1;
      at.x = (vkm_uint)r->imageOffset.x;
      at.y = (vkm_uint)r->imageOffset.y;
      at.z = 0;
      for (k = 0; k < r->imageSubresource.layerCount; k++)
         VKM_SEND(void, (id, SEL, id, vkm_uint, vkm_uint, vkm_uint, vkm_size, id, vkm_uint, vkm_uint, vkm_origin))(
               vkm_encoder(cb, VKM_BLIT),
               VKM_SEL("copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:"
                  "toTexture:destinationSlice:destinationLevel:destinationOrigin:"),
               src->buffer, (vkm_uint)(src->offset + r->bufferOffset) + k * image, pitch, image, size, dst->texture,
               r->imageSubresource.baseArrayLayer + k, r->imageSubresource.mipLevel, at);
   }
}

/* A pass for each level and layer that only clears. */
static VKAPI_ATTR void VKAPI_CALL vkm_CmdClearColorImage(VkCommandBuffer buffer, VkImage image, VkImageLayout layout,
      const VkClearColorValue *color, uint32_t count, const VkImageSubresourceRange *ranges)
{
   vkm_command_buffer *cb = VKM_PTR(vkm_command_buffer, buffer);
   const vkm_image *dst = VKM_PTR(vkm_image, image);
   const vkm_color clear = vkm_clear_color(dst->format, color);
   uint32_t i, level, layer;
   (void)layout;
   for (i = 0; i < count; i++)
   {
      const VkImageSubresourceRange *r = &ranges[i];
      const uint32_t levels = r->levelCount == VK_REMAINING_MIP_LEVELS ? dst->levels : r->baseMipLevel + r->levelCount;
      const uint32_t layers = r->layerCount == VK_REMAINING_ARRAY_LAYERS ? dst->layers : r->baseArrayLayer + r->layerCount;
      for (level = r->baseMipLevel; level < levels; level++)
         for (layer = r->baseArrayLayer; layer < layers; layer++)
         {
            const id pool = vkm_pool_new(), desc = vkm_pass_descriptor();
            vkm_attach(vkm_pass_color(desc, 0), dst, level, layer, VKM_LOAD_CLEAR, VKM_STORE, &clear);
            vkm_begin_pass(cb, desc, dst->width, dst->height);
            vkm_end_encoder(cb);
            vkm_pool_drain(pool);
         }
   }
}

static VKAPI_ATTR void VKAPI_CALL vkm_CmdClearDepthStencilImage(VkCommandBuffer buffer, VkImage image, VkImageLayout layout,
      const VkClearDepthStencilValue *value, uint32_t count, const VkImageSubresourceRange *ranges)
{
   (void)image;
   (void)layout;
   (void)value;
   (void)count;
   (void)ranges;
   vkm_refuse(VKM_PTR(vkm_command_buffer, buffer)->dev, "a depth image cleared outside a render pass, which the renderer has no use for");
}

/* ---- vkCmdBlitImage: Metal's copies do not scale, so one is drawn ---- */

/* The pipeline that draws a blit to a target of @format. The one the
 * renderer uses is made when the pipeline cache is, not at the first blit. */
static vkm_pipeline *vkm_blit_pipeline(vkm_device *d, vkm_uint format)
{
   VkPipelineShaderStageCreateInfo stages[2];
   VkGraphicsPipelineCreateInfo info;
   vkm_render_pass pass;
   vkm_pipeline *p;
   id pool;
   unsigned i;
   for (i = 0; i < d->blit.n_pipelines; i++)
      if (d->blit.pipelines[i].format == format)
         return d->blit.pipelines[i].pipeline;
   if (d->blit.n_pipelines == VKM_BLIT_PIPELINES)
      return NULL;
   memset(stages, 0, sizeof(stages));
   memset(&info, 0, sizeof(info));
   memset(&pass, 0, sizeof(pass));
   stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
   stages[0].module = VKM_HANDLE(VkShaderModule, &d->blit.vertex);
   stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
   stages[1].module = VKM_HANDLE(VkShaderModule, &d->blit.pixel);
   info.stageCount = 2;
   info.pStages = stages;
   pass.count = pass.color_count = 1;
   pass.depth = -1;
   pass.attachments[0].format = format == 71 ? VK_FORMAT_R8G8B8A8_SRGB : format == 80 ? VK_FORMAT_B8G8R8A8_UNORM
      : format == 81 ? VK_FORMAT_B8G8R8A8_SRGB : format == 10 ? VK_FORMAT_R8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
   if (vkm_format(pass.attachments[0].format, NULL) != format)
      return NULL;
   pool = vkm_pool_new();
   p = vkm_graphics_pipeline(d, d->blit.cache, &info, &pass);
   vkm_pool_drain(pool);
   if (p)
   {
      d->blit.pipelines[d->blit.n_pipelines].format = format;
      d->blit.pipelines[d->blit.n_pipelines++].pipeline = p;
   }
   return p;
}

static VKAPI_ATTR void VKAPI_CALL vkm_CmdBlitImage(VkCommandBuffer buffer, VkImage source, VkImageLayout source_layout,
      VkImage destination, VkImageLayout destination_layout, uint32_t count, const VkImageBlit *regions, VkFilter filter)
{
   vkm_command_buffer *cb = VKM_PTR(vkm_command_buffer, buffer);
   vkm_device *d = cb->dev;
   const vkm_image *src = VKM_PTR(vkm_image, source), *dst = VKM_PTR(vkm_image, destination);
   const vkm_pipeline *p = src != dst && !src->is_depth && !dst->is_depth && src->layers == 1
      ? vkm_blit_pipeline(d, vkm_format(dst->format, NULL)) : NULL;
   uint32_t k;
   (void)source_layout;
   (void)destination_layout;
   if (!p)
   {
      vkm_refuse(d, "a scaled copy between images of a kind not known here");
      return;
   }
   for (k = 0; k < count; k++)
   {
      const VkImageBlit *r = &regions[k];
      const uint32_t level = r->srcSubresource.mipLevel, to = r->dstSubresource.mipLevel;
      const uint32_t src_w = (src->width >> level) ? (src->width >> level) : 1u;
      const uint32_t src_h = (src->height >> level) ? (src->height >> level) : 1u;
      const uint32_t dst_w = (dst->width >> to) ? (dst->width >> to) : 1u;
      const uint32_t dst_h = (dst->height >> to) ? (dst->height >> to) : 1u;
      const int whole = r->dstOffsets[0].x <= 0 && r->dstOffsets[0].y <= 0 && r->dstOffsets[1].x >= (int32_t)dst_w
         && r->dstOffsets[1].y >= (int32_t)dst_h;
      const vkm_viewport viewport = cb->viewport;
      const VkRect2D scissor = cb->scissor;
      id pool, desc, view = NULL;
      float rect[4];
      unsigned i;
      if (r->dstOffsets[1].x <= r->dstOffsets[0].x || r->dstOffsets[1].y <= r->dstOffsets[0].y)
         continue;
      pool = vkm_pool_new();
      desc = vkm_pass_descriptor();
      vkm_attach(vkm_pass_color(desc, 0), dst, to, r->dstSubresource.baseArrayLayer, whole ? VKM_LOAD_NOT : VKM_LOAD, VKM_STORE,
            NULL);
      vkm_begin_pass(cb, desc, dst_w, dst_h);
      cb->viewport.x = r->dstOffsets[0].x;
      cb->viewport.y = r->dstOffsets[0].y;
      cb->viewport.width = r->dstOffsets[1].x - r->dstOffsets[0].x;
      cb->viewport.height = r->dstOffsets[1].y - r->dstOffsets[0].y;
      cb->viewport.znear = 0;
      cb->viewport.zfar = 1;
      cb->scissor.offset.x = r->dstOffsets[0].x;
      cb->scissor.offset.y = r->dstOffsets[0].y;
      cb->scissor.extent.width = (uint32_t)(r->dstOffsets[1].x - r->dstOffsets[0].x);
      cb->scissor.extent.height = (uint32_t)(r->dstOffsets[1].y - r->dstOffsets[0].y);
      rect[0] = (float)(r->srcOffsets[1].x - r->srcOffsets[0].x) / (float)src_w;
      rect[1] = (float)(r->srcOffsets[1].y - r->srcOffsets[0].y) / (float)src_h;
      rect[2] = (float)r->srcOffsets[0].x / (float)src_w;
      rect[3] = (float)r->srcOffsets[0].y / (float)src_h;
      if (vkm_view(cb))
      {
         vkm_range levels, layers;
         id texture = src->texture;
         /* (its shader reads level 0 of what it is given) */
         if (level)
         {
            levels.location = level;
            layers.location = 0;
            levels.length = layers.length = 1;
            texture = view = VKM_SEND(id, (id, SEL, vkm_uint, vkm_uint, vkm_range, vkm_range))(src->texture,
                  VKM_SEL("newTextureViewWithPixelFormat:textureType:levels:slices:"), vkm_format(src->format, NULL),
                  VKM_TEXTURE_2D, levels, layers);
         }
         VKM_SEND(void, (id, SEL, id))(cb->encoder, d->sel.render_state, p->state);
         for (i = 0; i < 2; i++)
         {
            unsigned at;
            for (at = 0; at < p->stages[i].info.n_places; at++)
            {
               const spvg_air_place *place = &p->stages[i].info.places[at];
               if (place->kind == SPVG_AIR_PUSH)
                  VKM_SEND(void, (id, SEL, const void*, vkm_uint, vkm_uint))(cb->encoder, d->sel.bytes[i], rect,
                        sizeof(rect), place->index);
               else if (place->kind == SPVG_AIR_TEXTURE)
                  VKM_SEND(void, (id, SEL, id, vkm_uint))(cb->encoder, d->sel.texture[i], texture, place->index);
               else if (place->kind == SPVG_AIR_SAMPLER)
                  VKM_SEND(void, (id, SEL, id, vkm_uint))(cb->encoder, d->sel.sampler[i],
                        d->blit.samplers[filter == VK_FILTER_LINEAR], place->index);
            }
         }
         VKM_SEND(void, (id, SEL, vkm_uint, vkm_uint, vkm_uint))(cb->encoder, d->sel.draw, VKM_TRIANGLES, 0, 3);
      }
      vkm_end_encoder(cb);
      cb->viewport = viewport;
      cb->scissor = scissor;
      vkm_release(view);
      vkm_pool_drain(pool);
   }
}

/* ---- semaphores: one queue runs its command buffers in the order it is given them ---- */

static VKAPI_ATTR VkResult VKAPI_CALL vkm_CreateSemaphore(VkDevice device, const VkSemaphoreCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkSemaphore *semaphore)
{
   (void)device;
   (void)info;
   (void)alloc;
   *semaphore = VKM_HANDLE(VkSemaphore, 1);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkm_DestroySemaphore(VkDevice device, VkSemaphore semaphore, const VkAllocationCallbacks *alloc)
{
   (void)device;
   (void)semaphore;
   (void)alloc;
}

/* ---- fences and the queue ---- */

/* 1: the GPU is done with @commands. With @wait it is waited for. */
static int vkm_done(vkm_device *d, id commands, int wait)
{
   vkm_uint status = VKM_SEND(vkm_uint, (id, SEL))(commands, d->sel.status);
   if (status < VKM_STATUS_COMPLETED)
   {
      if (!wait)
         return 0;
      vkm_send(commands, "waitUntilCompleted");
      status = VKM_SEND(vkm_uint, (id, SEL))(commands, d->sel.status);
   }
   if (status == VKM_STATUS_ERROR)
   {
      const id pool = vkm_pool_new();
      vkm_refuse_why(d, "the GPU gave up on a command buffer", vkm_send(commands, "error"));
      vkm_pool_drain(pool);
   }
   return 1;
}

static void vkm_fence_clear(vkm_fence *f)
{
   while (f->n)
      vkm_release(f->behind[--f->n]);
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_CreateFence(VkDevice device, const VkFenceCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkFence *fence)
{
   vkm_fence *f = (vkm_fence*)calloc(1, sizeof(*f));
   (void)device;
   (void)alloc;
   if (!f)
      return VK_ERROR_OUT_OF_HOST_MEMORY;
   f->signaled = (info->flags & VK_FENCE_CREATE_SIGNALED_BIT) != 0;
   *fence = VKM_HANDLE(VkFence, f);
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkm_DestroyFence(VkDevice device, VkFence fence, const VkAllocationCallbacks *alloc)
{
   vkm_fence *f = VKM_PTR(vkm_fence, fence);
   (void)device;
   (void)alloc;
   if (!f)
      return;
   vkm_fence_clear(f);
   free(f);
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_ResetFences(VkDevice device, uint32_t count, const VkFence *fences)
{
   uint32_t i;
   (void)device;
   for (i = 0; i < count; i++)
   {
      vkm_fence_clear(VKM_PTR(vkm_fence, fences[i]));
      VKM_PTR(vkm_fence, fences[i])->signaled = 0;
   }
   return VK_SUCCESS;
}

/* Every fence (@all) or any one of them. A timeout of zero asks; any other
 * waits until Metal says so, however long. */
static VKAPI_ATTR VkResult VKAPI_CALL vkm_WaitForFences(VkDevice device, uint32_t count, const VkFence *fences, VkBool32 all,
      uint64_t timeout)
{
   vkm_device *d = VKM_PTR(vkm_device, device);
   uint32_t i, passed = 0;
   for (i = 0; i < count; i++)
   {
      vkm_fence *f = VKM_PTR(vkm_fence, fences[i]);
      const int wait = timeout && (all || (!passed && i + 1 == count));
      if (!f->signaled && f->n)
      {
         while (f->n && vkm_done(d, f->behind[f->n - 1], wait))
            vkm_release(f->behind[--f->n]);
         f->signaled = !f->n;
      }
      if (f->signaled)
         passed++;
   }
   return (all ? passed == count : passed > 0) ? VK_SUCCESS : VK_TIMEOUT;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_QueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo *submits, VkFence fence)
{
   vkm_device *d = VKM_PTR(vkm_device, queue);
   uint32_t i, k;
   for (i = 0; i < count; i++)
      for (k = 0; k < submits[i].commandBufferCount; k++)
      {
         vkm_command_buffer *cb = VKM_PTR(vkm_command_buffer, submits[i].pCommandBuffers[k]);
         if (!cb->commands)
            continue;
         vkm_send(cb->commands, "commit");
         if (d->n_behind == VKM_MAX_BEHIND)
         {
            /* (so many with no fence after them: the renderer's frames
             * have a few) */
            vkm_done(d, d->behind[0], 1);
            vkm_release(d->behind[0]);
            memmove(d->behind, d->behind + 1, sizeof(d->behind) - sizeof(d->behind[0]));
            d->n_behind--;
         }
         d->behind[d->n_behind++] = cb->commands;
         vkm_release(d->last);
         d->last = vkm_retain(cb->commands);
         cb->commands = NULL;
      }
   if (fence)
   {
      vkm_fence *f = VKM_PTR(vkm_fence, fence);
      vkm_fence_clear(f);
      memcpy(f->behind, d->behind, d->n_behind * sizeof(d->behind[0]));
      f->n = d->n_behind;
      if (!f->n && d->last)
         f->behind[f->n++] = vkm_retain(d->last);
      f->signaled = !f->n;
      d->n_behind = 0;
   }
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_DeviceWaitIdle(VkDevice device)
{
   vkm_device *d = VKM_PTR(vkm_device, device);
   while (d->n_behind)
   {
      vkm_done(d, d->behind[--d->n_behind], 1);
      vkm_release(d->behind[d->n_behind]);
   }
   if (d->last)
      vkm_done(d, d->last, 1);
   return VK_SUCCESS;
}

/* ---- the device ---- */

static VKAPI_ATTR void VKAPI_CALL vkm_DestroyDevice(VkDevice device, const VkAllocationCallbacks *alloc)
{
   vkm_device *d = VKM_PTR(vkm_device, device);
   unsigned i;
   (void)alloc;
   if (!d)
      return;
   vkm_DeviceWaitIdle(device);
   for (i = 0; i < d->n_fills; i++)
      vkm_release(d->fills[i].buffer);
   for (i = 0; i < d->blit.n_pipelines; i++)
      vkm_pipeline_free(d->blit.pipelines[i].pipeline);
   vkm_release(d->blit.samplers[0]);
   vkm_release(d->blit.samplers[1]);
   vkm_release(d->last);
   vkm_release(d->queue);
   vkm_release(d->dev);
   free(d);
}

static VKAPI_ATTR void VKAPI_CALL vkm_GetDeviceQueue(VkDevice device, uint32_t family, uint32_t index, VkQueue *queue)
{
   (void)family;
   (void)index;
   /* (the one queue is the device: both are the frontend's) */
   *queue = (VkQueue)device;
}

/* Whether the GPU dispatches as many groups as a buffer says: every Mac's
 * does, and Apple's from the A9 on. */
static int vkm_has_indirect(id dev)
{
#if TARGET_OS_IPHONE
   if (vkm_responds(dev, "supportsFamily:"))
      return VKM_SEND(BOOL, (id, SEL, long))(dev, VKM_SEL("supportsFamily:"), 1003L) != 0;
#if defined(TARGET_OS_TV) && TARGET_OS_TV
   return VKM_SEND(BOOL, (id, SEL, vkm_uint))(dev, VKM_SEL("supportsFeatureSet:"), 30003) != 0;
#else
   return VKM_SEND(BOOL, (id, SEL, vkm_uint))(dev, VKM_SEL("supportsFeatureSet:"), 4) != 0;
#endif
#else
   (void)dev;
   return 1;
#endif
}

int vkmtl_open(void *device, void *queue, vkmtl_handles *out)
{
   static const char *const stages[3] = { "Vertex", "Fragment", "" };
   vkm_device *d;
   VkSamplerCreateInfo sampler;
   const char *env;
   unsigned i;
   if (!device || !queue || !(d = (vkm_device*)calloc(1, sizeof(*d))))
      return 0;
   for (i = 0; i < 3; i++)
      retro_atomic_int_init(&d->counts[i], 0);
   d->dev = vkm_retain((id)device);
   d->queue = vkm_retain((id)queue);
   d->blit.vertex.words = (uint32_t*)vkd12_blit_vert;
   d->blit.vertex.count = sizeof(vkd12_blit_vert) / 4;
   d->blit.vertex.key = vkm_key_words(vkd12_blit_vert, sizeof(vkd12_blit_vert) / 4);
   d->blit.pixel.words = (uint32_t*)vkd12_blit_frag;
   d->blit.pixel.count = sizeof(vkd12_blit_frag) / 4;
   d->blit.pixel.key = vkm_key_words(vkd12_blit_frag, sizeof(vkd12_blit_frag) / 4);
   memset(&sampler, 0, sizeof(sampler));
   sampler.addressModeU = sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
   d->blit.samplers[0] = vkm_sampler(d, &sampler);
   sampler.minFilter = sampler.magFilter = VK_FILTER_LINEAR;
   d->blit.samplers[1] = vkm_sampler(d, &sampler);
   for (i = 0; i < 3; i++)
   {
      char name[64];
      sprintf(name, "set%sBuffer:offset:atIndex:", stages[i]);
      d->sel.buffer[i] = VKM_SEL(name);
      sprintf(name, "set%sBufferOffset:atIndex:", stages[i]);
      d->sel.offset[i] = VKM_SEL(name);
      sprintf(name, "set%sTexture:atIndex:", stages[i]);
      d->sel.texture[i] = VKM_SEL(name);
      sprintf(name, "set%sSamplerState:atIndex:", stages[i]);
      d->sel.sampler[i] = VKM_SEL(name);
      sprintf(name, "set%sBytes:length:atIndex:", stages[i]);
      d->sel.bytes[i] = VKM_SEL(name);
   }
   d->sel.compute_state      = VKM_SEL("setComputePipelineState:");
   d->sel.dispatch           = VKM_SEL("dispatchThreadgroups:threadsPerThreadgroup:");
   d->sel.dispatch_indirect  = VKM_SEL("dispatchThreadgroupsWithIndirectBuffer:indirectBufferOffset:threadsPerThreadgroup:");
   d->sel.barrier            = VKM_SEL("memoryBarrierWithScope:");
   d->sel.render_state       = VKM_SEL("setRenderPipelineState:");
   d->sel.depth_state        = VKM_SEL("setDepthStencilState:");
   d->sel.viewport           = VKM_SEL("setViewport:");
   d->sel.scissor            = VKM_SEL("setScissorRect:");
   d->sel.cull               = VKM_SEL("setCullMode:");
   d->sel.winding            = VKM_SEL("setFrontFacingWinding:");
   d->sel.draw               = VKM_SEL("drawPrimitives:vertexStart:vertexCount:");
   d->sel.draw_instances     = VKM_SEL("drawPrimitives:vertexStart:vertexCount:instanceCount:");
   d->sel.draw_from_instance = VKM_SEL("drawPrimitives:vertexStart:vertexCount:instanceCount:baseInstance:");
   d->sel.status             = VKM_SEL("status");
   d->indirect = vkm_has_indirect(d->dev);
   /* memory the CPU and the GPU both have: every iPhone, and a Mac that says so */
   if (vkm_responds(d->dev, "hasUnifiedMemory"))
      d->unified = VKM_SEND(BOOL, (id, SEL))(d->dev, VKM_SEL("hasUnifiedMemory")) != 0;
   else if (vkm_responds(d->dev, "isLowPower"))
      d->unified = VKM_SEND(BOOL, (id, SEL))(d->dev, VKM_SEL("isLowPower")) != 0;
   else
      d->unified = 1;
   d->most_bytes = vkm_responds(d->dev, "maxBufferLength")
      ? VKM_SEND(vkm_uint, (id, SEL))(d->dev, VKM_SEL("maxBufferLength")) : 256ul << 20;
   d->page = (size_t)getpagesize();
   /* dispatches side by side, on a system that has them and their barrier */
   {
      const id pool = vkm_pool_new(), commands = vkm_send(d->queue, "commandBuffer");
      d->concurrent = vkm_responds(commands, "computeCommandEncoderWithDispatchType:");
      vkm_pool_drain(pool);
   }
   /* (for the tests: a GPU without what later ones have) */
   env = getenv("PARALLEL_RDP_METAL_INDIRECT");
   if (env && !atoi(env))
      d->indirect = 0;
   env = getenv("PARALLEL_RDP_METAL_CONCURRENT");
   if (env && !atoi(env))
      d->concurrent = 0;
   env = getenv("PARALLEL_RDP_METAL_UMA");
   if (env)
      d->unified = atoi(env) != 0;
   strcpy(d->name, d->unified ? "Metal (shared memory)" : "Metal");
   out->instance = (VkInstance)d;
   out->gpu = (VkPhysicalDevice)d;
   out->device = (VkDevice)d;
   out->queue = (VkQueue)d;
   out->queue_family = 0;
   return 1;
}

/* ---- what the instance and the physical device answer ---- */

static VKAPI_ATTR VkResult VKAPI_CALL vkm_EnumerateInstanceVersion(uint32_t *version)
{
   *version = VK_API_VERSION_1_1;
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_EnumeratePhysicalDevices(VkInstance instance, uint32_t *count, VkPhysicalDevice *gpus)
{
   if (gpus && *count)
      gpus[0] = (VkPhysicalDevice)instance;
   else if (gpus)
      return VK_INCOMPLETE;
   *count = 1;
   return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL vkm_GetPhysicalDeviceProperties(VkPhysicalDevice gpu, VkPhysicalDeviceProperties *props)
{
   const vkm_device *d = VKM_PTR(vkm_device, gpu);
   memset(props, 0, sizeof(*props));
   props->apiVersion = VK_API_VERSION_1_1;
   props->driverVersion = 1;
   /* (a device that shares the CPU's memory keeps RDRAM where both see it) */
   props->deviceType = d->unified ? VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU : VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
   strcpy(props->deviceName, d->name);
   memcpy(props->pipelineCacheUUID, "parallel-RDP MTL", 16);
   props->limits.maxImageDimension2D = 8192;
   props->limits.maxImageArrayLayers = 2048;
   props->limits.maxUniformBufferRange = 65536;
   props->limits.maxStorageBufferRange = d->most_bytes < 0x40000000u ? (uint32_t)d->most_bytes : 0x40000000u;
   props->limits.maxPushConstantsSize = VKM_MAX_PUSH_BYTES;
   props->limits.maxBoundDescriptorSets = VKM_MAX_SETS;
   props->limits.maxColorAttachments = 8;
   props->limits.maxVertexInputAttributes = 16;
   props->limits.maxVertexInputBindings = VKM_MAX_VERTEX_BUFFERS;
   props->limits.maxComputeWorkGroupCount[0] = props->limits.maxComputeWorkGroupCount[1]
      = props->limits.maxComputeWorkGroupCount[2] = 65535;
   props->limits.maxComputeWorkGroupInvocations = 512;
   props->limits.maxComputeWorkGroupSize[0] = props->limits.maxComputeWorkGroupSize[1]
      = props->limits.maxComputeWorkGroupSize[2] = 512;
   props->limits.maxDrawIndirectCount = d->indirect != 0;
   props->limits.maxViewports = 1;
   props->limits.maxViewportDimensions[0] = props->limits.maxViewportDimensions[1] = 8192;
   props->limits.maxFramebufferWidth = props->limits.maxFramebufferHeight = 8192;
   props->limits.maxFramebufferLayers = 1;
   props->limits.minMemoryMapAlignment = 64;
   props->limits.minTexelBufferOffsetAlignment = 16;
   props->limits.minUniformBufferOffsetAlignment = 256;
   props->limits.minStorageBufferOffsetAlignment = 16;
   props->limits.optimalBufferCopyOffsetAlignment = 256;
   props->limits.optimalBufferCopyRowPitchAlignment = 256;
   props->limits.nonCoherentAtomSize = 64;
   props->limits.bufferImageGranularity = 1;
   props->limits.framebufferColorSampleCounts = props->limits.framebufferDepthSampleCounts = VK_SAMPLE_COUNT_1_BIT;
   props->limits.maxSamplerAnisotropy = 16.0f;
}

static VKAPI_ATTR void VKAPI_CALL vkm_GetPhysicalDeviceProperties2(VkPhysicalDevice gpu, VkPhysicalDeviceProperties2 *props)
{
   VkBaseOutStructure *next;
   vkm_GetPhysicalDeviceProperties(gpu, &props->properties);
   for (next = (VkBaseOutStructure*)props->pNext; next; next = next->pNext)
      if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES)
      {
         /* (Metal 1.1 has no subgroup operations) */
         VkPhysicalDeviceSubgroupProperties *s = (VkPhysicalDeviceSubgroupProperties*)next;
         s->subgroupSize = 1;
         s->supportedStages = 0;
         s->supportedOperations = 0;
         s->quadOperationsInAllStages = VK_FALSE;
      }
      else if (next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT)
         ((VkPhysicalDeviceExternalMemoryHostPropertiesEXT*)next)->minImportedHostPointerAlignment
            = VKM_PTR(vkm_device, gpu)->page;
}

static VKAPI_ATTR void VKAPI_CALL vkm_GetPhysicalDeviceFeatures2(VkPhysicalDevice gpu, VkPhysicalDeviceFeatures2 *features)
{
   /* (what follows in the chain stays as the caller cleared it: none of 8-
    * and 16-bit storage, small integer types, timeline semaphores, subgroup
    * size control or a pipeline only if it is made already) */
   (void)gpu;
   memset(&features->features, 0, sizeof(features->features));
   features->features.independentBlend = VK_TRUE;
   features->features.fragmentStoresAndAtomics = VK_TRUE;
   features->features.shaderStorageImageExtendedFormats = VK_TRUE;
   features->features.samplerAnisotropy = VK_TRUE;
}

static VKAPI_ATTR void VKAPI_CALL vkm_GetPhysicalDeviceMemoryProperties2(VkPhysicalDevice gpu,
      VkPhysicalDeviceMemoryProperties2 *props)
{
   vkm_GetPhysicalDeviceMemoryProperties(gpu, &props->memoryProperties);
}

static VKAPI_ATTR void VKAPI_CALL vkm_GetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice gpu, uint32_t *count,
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

static VKAPI_ATTR void VKAPI_CALL vkm_GetPhysicalDeviceFormatProperties2(VkPhysicalDevice gpu, VkFormat format,
      VkFormatProperties2 *props)
{
   const vkm_uint known = vkm_format(format, NULL);
   VkFormatFeatureFlags features = 0;
   VkBaseOutStructure *next;
   (void)gpu;
   if (known)
   {
      const int is_integer = format == VK_FORMAT_R8G8B8A8_UINT || format == VK_FORMAT_R8_UINT;
      const int is_srgb = format == VK_FORMAT_R8G8B8A8_SRGB || format == VK_FORMAT_B8G8R8A8_SRGB;
      const int is_wide = format == VK_FORMAT_R32_SFLOAT || format == VK_FORMAT_R32G32_SFLOAT
         || format == VK_FORMAT_R32G32B32A32_SFLOAT;
      features = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
      if (known == VKM_FORMAT_D32)
         features |= VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
      else
      {
         features |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
         if (!is_integer)
            features |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT;
         if (!is_srgb)
            features |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
         /* (Apple's GPUs filter no 32-bit floats) */
         if (!is_integer && !is_wide)
            features |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
      }
   }
   memset(&props->formatProperties, 0, sizeof(props->formatProperties));
   props->formatProperties.optimalTilingFeatures = features;
   props->formatProperties.bufferFeatures = VK_FORMAT_FEATURE_UNIFORM_TEXEL_BUFFER_BIT
      | (vkm_vertex_format(format) ? VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT : 0);
   for (next = (VkBaseOutStructure*)props->pNext; next; next = next->pNext)
      if (next->sType == VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3_KHR)
      {
         VkFormatProperties3KHR *p = (VkFormatProperties3KHR*)next;
         p->linearTilingFeatures = 0;
         p->optimalTilingFeatures = features;
         p->bufferFeatures = props->formatProperties.bufferFeatures;
      }
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_EnumerateDeviceExtensionProperties(VkPhysicalDevice gpu, const char *layer,
      uint32_t *count, VkExtensionProperties *props)
{
   (void)gpu;
   (void)layer;
   if (props)
   {
      if (!*count)
         return VK_INCOMPLETE;
      memset(&props[0], 0, sizeof(props[0]));
      strcpy(props[0].extensionName, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
      props[0].specVersion = VK_EXT_EXTERNAL_MEMORY_HOST_SPEC_VERSION;
   }
   *count = 1;
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_GetPhysicalDeviceToolPropertiesEXT(VkPhysicalDevice gpu, uint32_t *count,
      VkPhysicalDeviceToolPropertiesEXT *props)
{
   (void)gpu;
   (void)props;
   *count = 0;
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_GetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice gpu, uint32_t family,
      VkSurfaceKHR surface, VkBool32 *supported)
{
   (void)gpu;
   (void)family;
   (void)surface;
   *supported = VK_FALSE;
   return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL vkm_CreateDevice(VkPhysicalDevice gpu, const VkDeviceCreateInfo *info,
      const VkAllocationCallbacks *alloc, VkDevice *device)
{
   /* (the one there is: the frontend's) */
   (void)info;
   (void)alloc;
   *device = (VkDevice)gpu;
   return VK_SUCCESS;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkm_GetDeviceProcAddr(VkDevice device, const char *name)
{
   return vkmtl_get_instance_proc_addr((VkInstance)device, name);
}

void *vkmtl_image_texture(VkImage image)
{
   return (void*)VKM_PTR(vkm_image, image)->texture;
}

/* ---- by name ---- */

PFN_vkVoidFunction VKAPI_CALL vkmtl_get_instance_proc_addr(VkInstance instance, const char *name)
{
   static const struct { const char *name; PFN_vkVoidFunction fn; } known[] = {
#define VKM_FN(n) { "vk" #n, (PFN_vkVoidFunction)vkm_##n }
      VKM_FN(GetPhysicalDeviceMemoryProperties),
      VKM_FN(AllocateMemory), VKM_FN(FreeMemory), VKM_FN(MapMemory), VKM_FN(UnmapMemory),
      VKM_FN(GetMemoryHostPointerPropertiesEXT), VKM_FN(FlushMappedMemoryRanges),
      { "vkInvalidateMappedMemoryRanges", (PFN_vkVoidFunction)vkm_FlushMappedMemoryRanges },
      VKM_FN(CreateBuffer), VKM_FN(DestroyBuffer), VKM_FN(GetBufferMemoryRequirements2), VKM_FN(BindBufferMemory),
      VKM_FN(CreateBufferView), VKM_FN(DestroyBufferView), VKM_FN(CreateShaderModule), VKM_FN(DestroyShaderModule),
      VKM_FN(CreateDescriptorSetLayout), VKM_FN(DestroyDescriptorSetLayout),
      VKM_FN(CreatePipelineLayout), VKM_FN(DestroyPipelineLayout),
      VKM_FN(CreatePipelineCache), VKM_FN(DestroyPipelineCache), VKM_FN(GetPipelineCacheData),
      VKM_FN(CreateComputePipelines), VKM_FN(DestroyPipeline),
      VKM_FN(CreateDescriptorPool), VKM_FN(DestroyDescriptorPool), VKM_FN(ResetDescriptorPool), VKM_FN(AllocateDescriptorSets),
      VKM_FN(CreateDescriptorUpdateTemplate), VKM_FN(DestroyDescriptorUpdateTemplate), VKM_FN(UpdateDescriptorSetWithTemplate),
      { "vkUpdateDescriptorSetWithTemplateKHR", (PFN_vkVoidFunction)vkm_UpdateDescriptorSetWithTemplate },
      VKM_FN(CreateCommandPool), VKM_FN(DestroyCommandPool), VKM_FN(ResetCommandPool), VKM_FN(TrimCommandPool),
      VKM_FN(AllocateCommandBuffers), VKM_FN(FreeCommandBuffers), VKM_FN(BeginCommandBuffer), VKM_FN(EndCommandBuffer),
      VKM_FN(CmdBindPipeline), VKM_FN(CmdBindDescriptorSets), VKM_FN(CmdPushConstants),
      VKM_FN(CmdDispatch), VKM_FN(CmdDispatchIndirect), VKM_FN(CmdCopyBuffer), VKM_FN(CmdFillBuffer), VKM_FN(CmdPipelineBarrier),
      VKM_FN(CreateFence), VKM_FN(DestroyFence), VKM_FN(ResetFences), VKM_FN(WaitForFences),
      VKM_FN(QueueSubmit), VKM_FN(DeviceWaitIdle), VKM_FN(DestroyDevice), VKM_FN(GetDeviceQueue),
      VKM_FN(CreateImage), VKM_FN(DestroyImage), VKM_FN(GetImageMemoryRequirements), VKM_FN(GetImageMemoryRequirements2),
      VKM_FN(BindImageMemory), VKM_FN(CreateImageView), VKM_FN(DestroyImageView), VKM_FN(CreateSampler), VKM_FN(DestroySampler),
      VKM_FN(CreateRenderPass), VKM_FN(DestroyRenderPass), VKM_FN(CreateFramebuffer), VKM_FN(DestroyFramebuffer),
      VKM_FN(CmdBeginRenderPass), VKM_FN(CmdEndRenderPass), VKM_FN(CreateGraphicsPipelines),
      VKM_FN(CmdSetViewport), VKM_FN(CmdSetScissor), VKM_FN(CmdBindVertexBuffers), VKM_FN(CmdDraw),
      VKM_FN(CmdCopyBufferToImage), VKM_FN(CmdClearColorImage), VKM_FN(CmdClearDepthStencilImage), VKM_FN(CmdBlitImage),
      VKM_FN(CreateSemaphore), VKM_FN(DestroySemaphore),
      VKM_FN(EnumerateInstanceVersion), VKM_FN(EnumeratePhysicalDevices), VKM_FN(GetPhysicalDeviceProperties),
      VKM_FN(GetPhysicalDeviceProperties2), VKM_FN(GetPhysicalDeviceFeatures2), VKM_FN(GetPhysicalDeviceMemoryProperties2),
      VKM_FN(GetPhysicalDeviceQueueFamilyProperties), VKM_FN(GetPhysicalDeviceFormatProperties2),
      VKM_FN(EnumerateDeviceExtensionProperties), VKM_FN(GetPhysicalDeviceToolPropertiesEXT),
      VKM_FN(GetPhysicalDeviceSurfaceSupportKHR), VKM_FN(CreateDevice), VKM_FN(GetDeviceProcAddr)
#undef VKM_FN
   };
   unsigned i;
   (void)instance;
   for (i = 0; i < sizeof(known) / sizeof(known[0]); i++)
      if (!strcmp(known[i].name, name))
         return known[i].fn;
   return NULL;
}

#else
/* (not an empty file where there is no Metal) */
typedef int vkmtl_not_here;
#endif
