#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <libretro_vulkan.h>

#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <queues/mpsc_stack.h>
#include <encodings/xxh3.h>
#include <rdp_worker.h>

#include "vk_device.h"
#if defined(HAVE_VKR_D3D) || defined(HAVE_DEKO3D_VULKAN) || defined(HAVE_VKR_METAL)
/* beside the D3D backends, deko3d's or Metal's: vkr_dispatch.c calls these */
#define VKR_NAME(n) vkr_vk_##n
#include "../D3DContext/vkr_names.h"
#endif
#include "vk_renderer.h"
#include "vkr_states.h"
#include "../D3DContext/dx_quads.h"
#define UPSCALER_SHADERS_MOTION_ONLY
#include <upscaler_shaders.h>

/* ---- capacity: every pool is fixed at creation, exhaustion is defined ---- */
#define MAX_IMAGES      8192
#define MAX_FBOS        4096
#define MAX_FB_CACHE    256
#define MAX_STOCK       4096
/* the larger shapes whose images let go are kept */
#define MAX_KEPT_SHAPES 64
#define STOCK_TEXELS    (64u * 64u)
#define MAX_RPS         16
#define MAX_SAMPLERS    64
/* a sampler of each filter, mip mode and wraps (get_sampler's key), with
 * mip levels and without, made with the renderer */
#define SAMPLER_SLOTS   256
#define MAX_PIPELINES   (1 << 15)
#define MAX_JOBS        512
#define MAX_PROGRAMS    4096
#define MAX_FRAMES      16
#define MAX_SUBMITS     64
#define MAX_GARBAGE     4096
#define MAX_DESC_SETS   8192
#define DESC_CACHE      (1 << 13)
#define RING_BYTES      (32u * 1024 * 1024)
#define BLOCK_BYTES     (128u * 1024 * 1024)
#define MAX_BLOCKS      16
#define MAX_SPANS       2048
/* the clears and uploads recorded together, ahead of the draws */
#define MAX_FILLS       128

#define VKR_DEVICE_FUNCS(X) \
   X(CreateImage) X(DestroyImage) X(CreateImageView) X(DestroyImageView) \
   X(GetImageMemoryRequirements) X(BindImageMemory) X(AllocateMemory) X(FreeMemory) \
   X(MapMemory) X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) X(BindBufferMemory) \
   X(CreateSampler) X(DestroySampler) X(CreateRenderPass) X(DestroyRenderPass) \
   X(CreateFramebuffer) X(DestroyFramebuffer) X(CreateShaderModule) X(DestroyShaderModule) \
   X(CreatePipelineLayout) X(DestroyPipelineLayout) X(CreateGraphicsPipelines) X(DestroyPipeline) \
   X(CreatePipelineCache) X(DestroyPipelineCache) X(GetPipelineCacheData) \
   X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) X(CreateDescriptorPool) \
   X(DestroyDescriptorPool) X(ResetDescriptorPool) X(AllocateDescriptorSets) X(UpdateDescriptorSets) \
   X(CreateCommandPool) X(DestroyCommandPool) X(ResetCommandPool) X(AllocateCommandBuffers) \
   X(BeginCommandBuffer) X(EndCommandBuffer) X(QueueSubmit) \
   X(CreateFence) X(DestroyFence) X(WaitForFences) X(ResetFences) X(GetFenceStatus) X(DeviceWaitIdle) \
   X(InvalidateMappedMemoryRanges) \
   X(CmdPipelineBarrier) X(CmdBeginRenderPass) X(CmdEndRenderPass) X(CmdBindPipeline) \
   X(CmdBindDescriptorSets) X(CmdBindVertexBuffers) X(CmdBindIndexBuffer) X(CmdPushConstants) \
   X(CmdSetViewport) X(CmdSetScissor) X(CmdSetDepthBias) X(CmdSetBlendConstants) X(CmdSetLineWidth) \
   X(CmdDraw) X(CmdDrawIndexed) X(CmdClearAttachments) X(CmdClearColorImage) X(CmdClearDepthStencilImage) \
   X(CmdCopyBufferToImage) X(CmdCopyImageToBuffer) X(CmdBlitImage) X(CmdResolveImage)

#define VKR_EDS_FUNCS(X) \
   X(CmdSetCullModeEXT) X(CmdSetFrontFaceEXT) X(CmdSetDepthTestEnableEXT) X(CmdSetDepthWriteEnableEXT) \
   X(CmdSetDepthCompareOpEXT) X(CmdSetPrimitiveTopologyEXT) \
   X(CmdSetColorBlendEnableEXT) X(CmdSetColorBlendEquationEXT) X(CmdSetDepthClampEnableEXT)

typedef struct vkr_fn
{
#define X(N) PFN_vk##N N;
   VKR_DEVICE_FUNCS(X)
   VKR_EDS_FUNCS(X)
#undef X
} vkr_fn;

/* ---- device memory: first fit over a few big blocks ---- */
typedef struct vkr_span { VkDeviceSize offset, size; } vkr_span;

typedef struct vkr_block
{
   VkDeviceMemory mem;
   VkDeviceSize   size;
   uint32_t       type;
   vkr_span      *free_spans;
   unsigned       n_free;
} vkr_block;

typedef struct vkr_alloc { int block; VkDeviceSize offset, size; } vkr_alloc;

typedef struct vkr_image
{
   VkImage     image;
   VkImageView view;
   VkFormat    format;
   VkImageLayout layout;
   vkr_alloc   alloc;
   uint32_t    used_serial;
   uint32_t    fill_batch;  /* where fill_batch is the renderer's: its fill is fills[fill_at] */
   uint32_t    fill_at;
   uint16_t    gen;
   uint16_t    w, h;
   uint8_t     samples, levels, is_depth, live, attached;
   int         fmt;
   VkSampler   sampler;
   int         mag, min, mip, wrap_s, wrap_t;
   float       max_lod, aniso;
   unsigned    writer;       /* the image of who wrote its pixels, once drawn into so */
} vkr_image;

/* An image made and kept for the next texture of its shape: made at load
 * for the shapes the texture cache takes most and for the screen's frame
 * buffers (vkr_texture_stock), or a small single-sampled colour one given
 * back by a texture let go or reshaped. Taking one makes no GPU object
 * mid-game; past the stock one is made. */
typedef struct vkr_stock
{
   VkImage       image;
   VkImageView   view;
   VkImageLayout layout;
   vkr_alloc     alloc;
   uint32_t      used_serial;
   uint32_t      fill_batch, fill_at;
   uint16_t      w, h;
   uint8_t       levels, samples;
   int           fmt;
} vkr_stock;

/* A built framebuffer, kept for the views it holds: a frame buffer handed
 * images let go, or taken from the stock, finds this one here; those of the
 * stocked main frame buffer are built at load (vkr_framebuffer_stock).
 * kind FBC_DRAW holds (color, depth), FBC_RESOLVE (multisampled depth, its
 * resolve target). Freed when one of its views goes, or when the cache is
 * full and it was used least recently. */
enum { FBC_EMPTY = 0, FBC_DRAW, FBC_RESOLVE };
typedef struct vkr_fbc
{
   VkFramebuffer fb;
   VkRenderPass  rp;
   uint32_t      rp_index;
   uint32_t      used;
   VkImageView   a, b;
   VkImageView   c;          /* FBC_DRAW: the writers' */
   uint16_t      w, h;
   uint8_t       kind;
} vkr_fbc;

typedef struct vkr_fbo
{
   unsigned    color, depth;
   VkFramebuffer fb;
   VkRenderPass  rp;
   uint32_t      rp_index;
   uint16_t      w, h;
   uint8_t       live;
   vkr_fbc      *cached;     /* the cache's entry for fb */
} vkr_fbo;


/* rp_ro: the same pass with its depth read only, for draws that sample it */
typedef struct vkr_rp { VkFormat color, depth; uint32_t samples; int writer; VkRenderPass rp, rp_ro; } vkr_rp;

typedef struct vkr_sampler_entry { uint32_t key; float max_lod; float aniso; VkSampler s; } vkr_sampler_entry;

/* A clear or an upload of an image nothing recorded reads yet */
typedef struct vkr_fill
{
   VkImage            image;
   VkImageLayout      from;
   VkImageAspectFlags aspect;
   uint8_t            clear, samples;
   VkBufferImageCopy  copy;
} vkr_fill;

enum { G_IMAGE = 0, G_VIEW, G_FB, G_BUFFER, G_MEMORY };
typedef struct vkr_garbage { int kind; uint64_t handle; vkr_alloc alloc; } vkr_garbage;

typedef struct desc_entry { uint32_t key[VKR_BIND_COUNT]; VkDescriptorSet set; uint32_t stamp; } desc_entry;

/* Beside a frame's window, for a temporal upscaler: motion vectors, the
 * translucency mask, depth and the depth handed over, of its size */
typedef struct vkr_up_set
{
   VkImage         image[4];
   VkImageView     view[4];
   VkDeviceMemory  mem[4];
   VkFramebuffer   fb, seen_fb, steps_fb;
   unsigned        w, h;
   int             stepped; /* the depth handed over is the one in steps */
} vkr_up_set;

typedef struct vkr_frame
{
   VkCommandPool   pool;
   VkCommandBuffer cmd[MAX_SUBMITS];
   VkCommandBuffer xfer[MAX_SUBMITS];
   unsigned        n_cmd;
   VkBuffer        ring;
   VkDeviceMemory  ring_mem;
   uint8_t        *ring_map;
   VkDeviceSize    ring_at;
   VkDescriptorPool dpool;
   unsigned        n_sets;
   /* the sets made from dpool, kept across frames: what an entry names
    * is found again while its images keep their generation */
   desc_entry     *desc_cache;
   uint32_t        set_stamp;
   uint32_t        last_serial;
   vkr_garbage     garbage[MAX_GARBAGE];
   unsigned        n_garbage;
   VkImage         win_image;
   VkImageView     win_view;
   VkDeviceMemory  win_mem;
   VkFramebuffer   win_fb;
   unsigned        win_w, win_h;
   VkImageLayout   win_layout;
   /* what set_image() is given of it: the frontend keeps the pointer, and
    * reads it at video_refresh and again for every frame duped after */
   struct retro_vulkan_image handed;
   vkr_up_set      up;
} vkr_frame;

struct vkr_program
{
   vkr_renderer *r;
   vkr_combiner_desc desc;
   int  rect;
   int  vs_kind, fs_kind;
   int  is_special;
   /* the user's own shaders and vertices (vkr_client_new) */
   int  is_client;
   VkShaderModule client_vs;
   int  owns_vs;
   vkr_client_layout layout;
   /* a client's own shader, written by the worker from its key; until its
    * pipeline is built the fallback (prewarmed) draws in its place */
   vkr_client_writer write_fs;
   int  client_key[VKR_CLIENT_KEY];
   vkr_program *fallback;
   uint32_t id;
   float special[4];
   /* only the worker reads and writes this once it is queued */
   VkShaderModule fs;
   /* the values last written to the ring this frame */
   const CombinerValues *slot;
   uint32_t   slot_stamp;
   uint32_t   slot_offset;
   int        has_slot;
};

/* PS_LISTED: only with GLIDEN64_VULKAN_NO_PREWARM, for tools/ci on a software
 * driver, which takes megabytes and a tenth of a second for each: known at
 * load and built when it is drawn with, waited for. What is not listed is
 * still missed. Given a number above one, one of so many is built at load
 * after all. */
enum { PS_EMPTY = 0, PS_PENDING, PS_READY, PS_FAILED, PS_LISTED };

typedef struct pipe_entry
{
   uint64_t key;
   uint32_t prog;
   VkPipeline pipeline;
   retro_atomic_int_t status;
   uint8_t used;
} pipe_entry;

typedef struct pipe_job
{
   mpsc_stack_node_t node;
   pipe_entry *entry;
   vkr_program *program;       /* NULL: vs and fs below are all it needs */
   VkShaderModule vs, fs;
   uint64_t key;
} pipe_job;

struct vkr_readback
{
   uint8_t backend; /* first, zero: as the renderer's */
   VkBuffer buffer;
   VkDeviceMemory mem;
   void *map;
   size_t bytes;
   uint32_t serial;
};

/* the fixed part of a pipeline: everything else is dynamic state */
typedef struct pipe_state
{
   unsigned blend_en : 1, src : 4, dst : 4, src_a : 4, dst_a : 4;
   unsigned rp : 5;
   unsigned rect : 1, kind : 3;
   unsigned depth_clamp : 1, lines : 1;
   unsigned cull : 2, depth_test : 1, depth_write : 1, depth_cmp : 2, strip : 1;
   /* the colour or the alpha not written (vkr_color_mask) */
   unsigned no_rgb : 1, no_alpha : 1;
} pipe_state;

struct vkr_renderer
{
   uint8_t backend; /* first, zero: vkr_dispatch.c reads it (vkr_backend.h) */
   const struct retro_hw_render_interface_vulkan *vk;
   VkDevice device;
   VkPhysicalDeviceProperties props;
   VkPhysicalDeviceMemoryProperties mem;
   vkr_fn fn;
   vkr_shader_config cfg;
   vkr_caps caps;
   int eds;
   int eds3; /* blending and depth clamp are dynamic state */
   unsigned listing, listed; /* PS_LISTED */
   VkFormat depth_format;

   VkPipelineCache cache;
   VkDescriptorSetLayout set_layout;
   VkPipelineLayout layout;
   VkShaderModule vs[VKR_VS_COUNT];
   VkShaderModule generic_fs;
   /* the vertex shaders of the generic and special pipelines: vs, or, with
    * folded, ones that are told what those have not */
   VkShaderModule fixed_vs[VKR_VS_COUNT];
   int folded;
   VkShaderModule special_fs[VKR_FS_COUNT];
   VkBuffer unused;

   vkr_image *images;
   uint32_t *image_free;
   unsigned n_image_free;
   vkr_fbo *fbos;
   uint32_t *fbo_free;
   unsigned n_fbo_free;
   vkr_fbc *fbc;
   vkr_stock *stock;
   unsigned n_stock;
   vkr_shape_made_t shape_made;
   void *shape_made_ctx;
   /* the shapes, past the small single-sampled colour ones, stocked or
    * made mid-game: one let go of these is kept, not made again */
   struct { uint16_t w, h; uint8_t samples, fmt; } kept[MAX_KEPT_SHAPES];
   unsigned n_kept;
   vkr_rp rps[MAX_RPS];
   unsigned n_rps;
   vkr_sampler_entry samplers[MAX_SAMPLERS]; /* with anisotropy */
   unsigned n_samplers;
   VkSampler sampler_slot[SAMPLER_SLOTS];
   vkr_block blocks[MAX_BLOCKS];
   unsigned n_blocks;
   vkr_span *spans; /* every block's free list, made with the renderer */
   int reserved;     /* vkr_reserve made the blocks: one made after is a miss */
   unsigned grown;   /* blocks made past the reservation, mid-game */
   unsigned dummy_color, dummy_ms, dummy_uint, dummy_depth, dummy_storage;

   vkr_frame frames[MAX_FRAMES];
   unsigned n_frames;
   vkr_frame *f;
   unsigned sync_index;
   int frame_open;
   VkCommandBuffer cmd, xfer;
   int xfer_open;
   /* what goes ahead of the draws, put into xfer all at once: one barrier
    * before and one after for all of it. An image is in it once */
   vkr_fill fills[MAX_FILLS];
   VkImageMemoryBarrier fill_barriers[MAX_FILLS];
   unsigned n_fills;
   uint32_t fill_batch;
   int pass_open;
   int depth_ro;              /* the next pass reads its depth attachment as a texture */
   int pass_depth_ro;         /* the open pass does */
   VkRenderPass depth_resolve_rp;  /* MSAA depth into single sampled, sample zero */
   PFN_vkCreateRenderPass2KHR CreateRenderPass2;
   int storage_written;       /* N64 depth compare: a draw since the last barrier wrote the depth images */
   uint32_t serial;           /* of the commands being recorded */
   VkFence fences[MAX_SUBMITS];
   uint32_t fence_serial[MAX_SUBMITS];
   unsigned window_w, window_h;

   desc_entry *desc_cache;
   uint32_t desc_stamp;

   /* pipelines */
   pipe_entry *pipes;
   rdp_worker_t *worker;
   pipe_job *jobs;
   mpsc_stack_t job_free_returned;
   mpsc_stack_node_t *job_free;
   retro_atomic_int_t job_count;
   spv_module worker_spv;
   uint32_t next_program;
   vkr_program *programs;
   unsigned n_programs;

   /* state */
   pipe_state st;
   int enable[5];
   int depth_clamp, clip;
   int depth_write_on, cull_mode, depth_cmp;
   VkViewport viewport;
   VkRect2D scissor;
   float blend_color[4];
   float bias_factor, bias_units;
   float line_width;
   unsigned bound[VKR_BIND_COUNT];
   unsigned read_fbo, draw_fbo;
   vkr_program *current;
   uint32_t values_offset;
   uint32_t dirty;
   VkPipeline bound_pipe;
   VkDescriptorSet bound_set;
   uint32_t bound_set_offset;
   int push_clip_sent;
   /* the next triangles' jitter in pixels, and what the shader has */
   float jitter[2];
   float push_jitter[2];
   int push_jitter_sent;
   /* the pixels keep who wrote them, and who the next draws are */
   int writers, writers_made;
   int pass_writer;          /* the pass open does */
   unsigned writer_name;
   float push_writer[VKR_PUSH_WRITER_FLOATS];
   int push_writer_sent;
   int cur_rect;
   int force_generic;
   int strict; /* tools/ci: a pipeline prewarm did not build is a failure */
   int wait_client; /* tools: a client's own pipelines waited for */
   unsigned max_sets; /* of a frame's descriptor pool */
   int strict_own;  /* tools/ci: a client's own pipeline not built ahead is a failure */
   int prewarmed;
   /* the pipeline cache it was lent, to tell whether it changed */
   size_t cache_size;
   uint64_t cache_hash;
   /* where the next draw's vertices and indices are; the ring is bound
    * at vb_base (0 while vertices fall on their stride) and indices at 0,
    * and draws start at their place in it */
   VkDeviceSize vb_offset, ib_offset, vb_base;
   int vb_valid, ib_valid;
   uint32_t first_vertex, first_index;
   int topology; /* the one set in this command buffer, or -1 */
   /* vkr_vertex_open's room: where it ends, in which frame's ring */
   VkDeviceSize open_at, open_end;
   const void *open_frame;

   /* the temporal upscaler's motion pass */
   VkRenderPass up_rp, up_over_rp, up_seen_rp, up_steps_rp;
   VkPipelineLayout up_layout;
   VkPipeline up_pipe[4]; /* depth test, depth write */
   /* with who wrote each pixel: what is solid by its outline, then every
    * primitive where it is the pixel's writer */
   VkDescriptorSetLayout up_set_layout;
   VkPipelineLayout up_writer_layout;
   VkDescriptorPool up_dpool;
   VkDescriptorSet up_set[MAX_FRAMES][4]; /* [1]: for the mask alone, [2]: for the depth in steps, [3]: for up_beside */
   /* the frame whose mask is of the frame before the next, plus 1 */
   unsigned up_before;
   VkPipeline up_solid[4], up_writer[4];
   VkPipeline up_steps;
   vkr_up_set up_spare;
   VkPipeline up_beside; /* the mask of what goes with something nearer */
   VkPipeline up_over[4], up_seen; /* and of what may be seen through: its motion, and the mask */
   int up_writer_ready;
   VkFormat up_depth_format;
   int up_ready;
   struct retro_hw_upscaler_inputs up_inputs;
   unsigned presented_w, presented_h;
};

enum { D_VIEWPORT = 1, D_SCISSOR = 2, D_BIAS = 4, D_BLEND = 8, D_LINE = 16, D_EDS = 32, D_EDS3 = 64, D_ALL = 127 };

#define F(N) (r->fn.N)

/* ---- formats ---- */
static VkFormat to_vk_format(vkr_renderer *r, int fmt)
{
   switch (fmt)
   {
      case VKR_FMT_RGBA8:  return VK_FORMAT_R8G8B8A8_UNORM;
      case VKR_FMT_RGB8:   return VK_FORMAT_R8G8B8A8_UNORM;
      case VKR_FMT_RGBA4:  return VK_FORMAT_B4G4R4A4_UNORM_PACK16;
      case VKR_FMT_RGB5A1: return VK_FORMAT_R5G5B5A1_UNORM_PACK16;
      case VKR_FMT_R8:     return VK_FORMAT_R8_UNORM;
      case VKR_FMT_R16F:   return VK_FORMAT_R16_SFLOAT;
      case VKR_FMT_R32F:   return VK_FORMAT_R32_SFLOAT;
      case VKR_FMT_R32UI:  return VK_FORMAT_R32_UINT;
      case VKR_FMT_R16UI:  return VK_FORMAT_R16_UINT;
      case VKR_FMT_DEPTH:  return r->depth_format;
      /* all of these sampled and filtered on every device */
      case VKR_FMT_L8:
      case VKR_FMT_I8:     return VK_FORMAT_R8_UNORM;
      case VKR_FMT_LA8:    return VK_FORMAT_R8G8_UNORM;
      case VKR_FMT_RGB565: return VK_FORMAT_R5G6B5_UNORM_PACK16;
      case VKR_FMT_ARGB1555: return VK_FORMAT_A1R5G5B5_UNORM_PACK16;
      case VKR_FMT_ARGB4444: return VK_FORMAT_B4G4R4A4_UNORM_PACK16;
      case VKR_FMT_BGRA8:  return VK_FORMAT_B8G8R8A8_UNORM;
      default: break;
   }
   return VK_FORMAT_R8G8B8A8_UNORM;
}

/* ---- layouts ---- */
static void layout_info(VkImageLayout l, VkPipelineStageFlags *stage, VkAccessFlags *access)
{
   switch (l)
   {
      case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
         *stage  = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
         *access = VK_ACCESS_SHADER_READ_BIT;
         break;
      case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
         *stage  = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
         *access = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
         break;
      case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
         *stage  = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
         *access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
         break;
      case VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL:
         /* tested by the pass and sampled by its draws */
         *stage  = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
            | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
         *access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
         break;
      case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
         *stage  = VK_PIPELINE_STAGE_TRANSFER_BIT;
         *access = VK_ACCESS_TRANSFER_WRITE_BIT;
         break;
      case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
         *stage  = VK_PIPELINE_STAGE_TRANSFER_BIT;
         *access = VK_ACCESS_TRANSFER_READ_BIT;
         break;
      case VK_IMAGE_LAYOUT_GENERAL:
         *stage  = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
         *access = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
         break;
      default:
         *stage  = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
         *access = 0;
         break;
   }
}

static void image_barrier(vkr_renderer *r, VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect,
      VkImageLayout from, VkImageLayout to)
{
   VkImageMemoryBarrier b;
   VkPipelineStageFlags src, dst;
   VkAccessFlags sa, da;

   layout_info(from, &src, &sa);
   layout_info(to, &dst, &da);
   memset(&b, 0, sizeof(b));
   b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
   b.srcAccessMask = sa;
   b.dstAccessMask = da;
   b.oldLayout = from;
   b.newLayout = to;
   b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
   b.image = image;
   b.subresourceRange.aspectMask = aspect;
   b.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
   b.subresourceRange.layerCount = 1;
   F(CmdPipelineBarrier)(cmd, src, dst, 0, 0, NULL, 0, NULL, 1, &b);
}

static VkImageAspectFlags aspect_of(const vkr_image *i)
{
   return i->is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
}

/* ---- memory ---- */
static int find_memory_type(vkr_renderer *r, uint32_t bits, VkMemoryPropertyFlags want)
{
   uint32_t i;
   for (i = 0; i < r->mem.memoryTypeCount; i++)
      if ((bits & (1u << i)) && (r->mem.memoryTypes[i].propertyFlags & want) == want)
         return (int)i;
   return -1;
}

static int block_add(vkr_renderer *r, uint32_t type, VkDeviceSize size)
{
   VkMemoryAllocateInfo info;
   vkr_block *b;

   if (r->n_blocks >= MAX_BLOCKS)
      return -1;
   b = &r->blocks[r->n_blocks];
   b->free_spans = r->spans + (size_t)r->n_blocks * MAX_SPANS;
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   info.allocationSize = size;
   info.memoryTypeIndex = type;
   if (F(AllocateMemory)(r->device, &info, NULL, &b->mem) != VK_SUCCESS)
      return -1;
   b->size = size;
   b->type = type;
   b->free_spans[0].offset = 0;
   b->free_spans[0].size = size;
   b->n_free = 1;
   return (int)r->n_blocks++;
}

static int block_take(vkr_block *b, VkDeviceSize size, VkDeviceSize align, VkDeviceSize *out)
{
   unsigned i;
   for (i = 0; i < b->n_free; i++)
   {
      vkr_span *s = &b->free_spans[i];
      VkDeviceSize at = (s->offset + align - 1) & ~(align - 1);
      VkDeviceSize pad = at - s->offset;
      if (s->size < pad + size)
         continue;
      {
         VkDeviceSize after = s->size - pad - size;
         VkDeviceSize orig = s->offset;
         if (pad == 0 && after == 0)
         {
            memmove(s, s + 1, (b->n_free - i - 1) * sizeof(*s));
            b->n_free--;
         }
         else if (pad == 0)
         {
            s->offset = at + size;
            s->size = after;
         }
         else
         {
            s->size = pad;
            (void)orig;
            if (after)
            {
               if (b->n_free >= MAX_SPANS)
                  return 0;
               memmove(s + 2, s + 1, (b->n_free - i - 1) * sizeof(*s));
               b->n_free++;
               s[1].offset = at + size;
               s[1].size = after;
            }
         }
      }
      *out = at;
      return 1;
   }
   return 0;
}

static void block_give(vkr_block *b, VkDeviceSize offset, VkDeviceSize size)
{
   unsigned i = 0;
   while (i < b->n_free && b->free_spans[i].offset < offset)
      i++;
   if (i > 0 && b->free_spans[i - 1].offset + b->free_spans[i - 1].size == offset)
   {
      b->free_spans[i - 1].size += size;
      if (i < b->n_free && b->free_spans[i - 1].offset + b->free_spans[i - 1].size == b->free_spans[i].offset)
      {
         b->free_spans[i - 1].size += b->free_spans[i].size;
         memmove(&b->free_spans[i], &b->free_spans[i + 1], (b->n_free - i - 1) * sizeof(vkr_span));
         b->n_free--;
      }
      return;
   }
   if (i < b->n_free && offset + size == b->free_spans[i].offset)
   {
      b->free_spans[i].offset = offset;
      b->free_spans[i].size += size;
      return;
   }
   if (b->n_free >= MAX_SPANS)
      return; /* lost until the context goes: the list cannot hold it */
   memmove(&b->free_spans[i + 1], &b->free_spans[i], (b->n_free - i) * sizeof(vkr_span));
   b->free_spans[i].offset = offset;
   b->free_spans[i].size = size;
   b->n_free++;
}

static int mem_alloc(vkr_renderer *r, const VkMemoryRequirements *req, VkMemoryPropertyFlags want, vkr_alloc *a)
{
   int type = find_memory_type(r, req->memoryTypeBits, want);
   unsigned i;
   VkDeviceSize block_size = BLOCK_BYTES;

   if (type < 0)
      return 0;
   for (i = 0; i < r->n_blocks; i++)
   {
      if (r->blocks[i].type != (uint32_t)type)
         continue;
      if (block_take(&r->blocks[i], req->size, req->alignment, &a->offset))
      {
         a->block = (int)i;
         a->size = req->size;
         return 1;
      }
   }
   if (req->size > block_size)
      block_size = req->size;
   /* the reservation fell short: made now, a hitch rather than an image
    * without memory; tools/ci fails on it, so the estimate is raised */
   if (r->reserved)
   {
      if (r->strict)
         abort();
      r->grown++;
   }
   i = (unsigned)block_add(r, (uint32_t)type, block_size);
   if ((int)i < 0 || !block_take(&r->blocks[i], req->size, req->alignment, &a->offset))
      return 0;
   a->block = (int)i;
   a->size = req->size;
   return 1;
}

/* The memory type images of @format and @usage take: one made and
 * destroyed again, no memory bound to it; -1 where it cannot be made */
static int probe_type(vkr_renderer *r, VkFormat format, VkImageUsageFlags usage)
{
   VkImageCreateInfo info;
   VkMemoryRequirements req;
   VkImage image;
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   info.imageType = VK_IMAGE_TYPE_2D;
   info.format = format;
   info.extent.width = 64;
   info.extent.height = 64;
   info.extent.depth = 1;
   info.mipLevels = 1;
   info.arrayLayers = 1;
   info.samples = VK_SAMPLE_COUNT_1_BIT;
   info.tiling = VK_IMAGE_TILING_OPTIMAL;
   info.usage = usage | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
   info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
   info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
   if (F(CreateImage)(r->device, &info, NULL, &image) != VK_SUCCESS)
      return -1;
   F(GetImageMemoryRequirements)(r->device, image, &req);
   F(DestroyImage)(r->device, image, NULL);
   return find_memory_type(r, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
}

void vkr_reserve(vkr_renderer *r, uint64_t textures, uint64_t colors, uint64_t depths)
{
   int type[3];
   uint64_t want[3];
   uint64_t total;
   unsigned k, j, b;

   type[0] = probe_type(r, VK_FORMAT_R8G8B8A8_UNORM, 0);
   type[1] = probe_type(r, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
   type[2] = probe_type(r, r->depth_format, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
   want[0] = textures;
   want[1] = colors;
   want[2] = depths;
   /* never past the memory free: the textures' share gives first */
   total = want[0] + want[1] + want[2];
   if (r->caps.memory_budget != 0 && total > r->caps.memory_budget)
   {
      const uint64_t over = total - r->caps.memory_budget;
      want[0] = want[0] > over ? want[0] - over : 0;
   }
   /* kinds of one type share its blocks */
   for (k = 1; k < 3; k++)
      for (j = 0; j < k; j++)
         if (type[j] == type[k] && want[k] != 0)
         {
            want[j] += want[k];
            want[k] = 0;
         }
   for (k = 0; k < 3; k++)
   {
      uint64_t have = 0;
      if (type[k] < 0 || want[k] == 0)
         continue;
      for (b = 0; b < r->n_blocks; b++)
         if (r->blocks[b].type == (uint32_t)type[k])
            have += r->blocks[b].size;
      /* two blocks left for what the reservation misses */
      while (have < want[k] && r->n_blocks + 2 < MAX_BLOCKS)
      {
         if (block_add(r, (uint32_t)type[k], BLOCK_BYTES) < 0)
            break;
         have += BLOCK_BYTES;
      }
   }
   r->reserved = 1;
}

unsigned vkr_blocks_grown(const vkr_renderer *r)
{
   return r->grown;
}

/* ---- the frame ---- */
static void wait_serial(vkr_renderer *r, uint32_t serial)
{
   unsigned i;
   if (!serial)
      return;
   i = serial % MAX_SUBMITS;
   if (r->fence_serial[i] != serial)
      return; /* that fence has been reused, so it has signalled */
   F(WaitForFences)(r->device, 1, &r->fences[i], VK_TRUE, ~(uint64_t)0);
}

static void retire(vkr_renderer *r, vkr_frame *f, unsigned i)
{
   vkr_garbage *g = &f->garbage[i];
   switch (g->kind)
   {
      case G_IMAGE:  F(DestroyImage)(r->device, (VkImage)(uintptr_t)g->handle, NULL); break;
      case G_VIEW:   F(DestroyImageView)(r->device, (VkImageView)(uintptr_t)g->handle, NULL); break;
      case G_FB:     F(DestroyFramebuffer)(r->device, (VkFramebuffer)(uintptr_t)g->handle, NULL); break;
      case G_BUFFER: F(DestroyBuffer)(r->device, (VkBuffer)(uintptr_t)g->handle, NULL); break;
      case G_MEMORY: F(FreeMemory)(r->device, (VkDeviceMemory)(uintptr_t)g->handle, NULL); break;
      default: break;
   }
   if (g->alloc.block >= 0)
      block_give(&r->blocks[g->alloc.block], g->alloc.offset, g->alloc.size);
}

static void trash(vkr_renderer *r, int kind, uint64_t handle, const vkr_alloc *alloc)
{
   vkr_frame *f = r->f;
   vkr_garbage *g;

   if (!f)
      f = &r->frames[0];
   if (f->n_garbage >= MAX_GARBAGE)
   {
      /* the list is full: what it holds retires now, once the GPU is done
       * (the queue is the frontend's too: not waited for while it submits) */
      unsigned i;
      r->vk->lock_queue(r->vk->handle);
      F(DeviceWaitIdle)(r->device);
      r->vk->unlock_queue(r->vk->handle);
      for (i = 0; i < f->n_garbage; i++)
         retire(r, f, i);
      f->n_garbage = 0;
   }
   g = &f->garbage[f->n_garbage++];
   g->kind = kind;
   g->handle = handle;
   if (alloc)
      g->alloc = *alloc;
   else
      g->alloc.block = -1;
}

static void begin_cmds(vkr_renderer *r)
{
   VkCommandBufferBeginInfo info;
   vkr_frame *f = r->f;

   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
   info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   r->cmd  = f->cmd[f->n_cmd];
   r->xfer = f->xfer[f->n_cmd];
   F(BeginCommandBuffer)(r->cmd, &info);
   F(BeginCommandBuffer)(r->xfer, &info);
   r->xfer_open = 0;
   r->dirty = D_ALL;
   r->bound_pipe = VK_NULL_HANDLE;
   r->bound_set = VK_NULL_HANDLE;
   r->push_clip_sent = -1;
   r->push_jitter_sent = 0;
   r->push_writer_sent = 0;
   r->vb_valid = r->ib_valid = 0;
   r->topology = -1;
   f->n_cmd++;
}

static void frame_begin(vkr_renderer *r)
{
   vkr_frame *f;
   unsigned i;

   if (r->frame_open)
      return;
   r->vk->wait_sync_index(r->vk->handle);
   r->sync_index = r->vk->get_sync_index(r->vk->handle);
   if (r->sync_index >= r->n_frames)
      r->sync_index = 0;
   f = &r->frames[r->sync_index];
   wait_serial(r, f->last_serial);
   for (i = 0; i < f->n_garbage; i++)
      retire(r, f, i);
   f->n_garbage = 0;
   F(ResetCommandPool)(r->device, f->pool, 0);
   /* sets stay made while half the pool is left for new ones */
   if (f->n_sets > MAX_DESC_SETS / 2)
   {
      F(ResetDescriptorPool)(r->device, f->dpool, 0);
      f->n_sets = 0;
      f->set_stamp++;
   }
   f->n_cmd = 0;
   f->ring_at = 0;
   r->desc_stamp++;
   r->f = f;
   r->frame_open = 1;
   begin_cmds(r);
   r->serial++;
}

static void end_pass(vkr_renderer *r)
{
   if (!r->pass_open)
      return;
   F(CmdEndRenderPass)(r->cmd);
   r->pass_open = 0;
}

static void fills_record(vkr_renderer *r);

/* Sends what is recorded. Returns its fence's serial. */
static uint32_t submit(vkr_renderer *r)
{
   vkr_frame *f = r->f;
   VkSubmitInfo si;
   VkCommandBuffer cmds[2];
   unsigned idx = r->serial % MAX_SUBMITS;
   uint32_t done = r->serial;

   end_pass(r);
   fills_record(r);
   F(EndCommandBuffer)(r->cmd);
   F(EndCommandBuffer)(r->xfer);
   cmds[0] = r->xfer;
   cmds[1] = r->cmd;

   if (r->fence_serial[idx])
      F(WaitForFences)(r->device, 1, &r->fences[idx], VK_TRUE, ~(uint64_t)0);
   F(ResetFences)(r->device, 1, &r->fences[idx]);
   r->fence_serial[idx] = r->serial;

   memset(&si, 0, sizeof(si));
   si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
   si.commandBufferCount = r->xfer_open ? 2 : 1;
   si.pCommandBuffers = r->xfer_open ? cmds : &cmds[1];
   r->vk->lock_queue(r->vk->handle);
   F(QueueSubmit)(r->vk->queue, 1, &si, r->fences[idx]);
   r->vk->unlock_queue(r->vk->handle);
   f->last_serial = r->serial;
   r->serial++;
   return done;
}

static void flush(vkr_renderer *r)
{
   submit(r);
   if (r->f->n_cmd >= MAX_SUBMITS)
   {
      /* out of command buffers for this frame: the GPU catches up */
      uint32_t last = r->f->last_serial;
      wait_serial(r, last);
      F(ResetCommandPool)(r->device, r->f->pool, 0);
      r->f->n_cmd = 0;
   }
   begin_cmds(r);
}

static void fill_barrier_all(vkr_renderer *r, int after)
{
   VkPipelineStageFlags src = 0, dst = 0, s, d;
   unsigned k;
   memset(r->fill_barriers, 0, r->n_fills * sizeof(r->fill_barriers[0]));
   for (k = 0; k < r->n_fills; k++)
   {
      VkImageMemoryBarrier *b = &r->fill_barriers[k];
      const vkr_fill *f = &r->fills[k];
      b->sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
      b->oldLayout = after ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : f->from;
      b->newLayout = after ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      layout_info(b->oldLayout, &s, &b->srcAccessMask);
      layout_info(b->newLayout, &d, &b->dstAccessMask);
      src |= s;
      dst |= d;
      b->srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      b->dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      b->image = f->image;
      b->subresourceRange.aspectMask = f->aspect;
      b->subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
      b->subresourceRange.layerCount = 1;
   }
   F(CmdPipelineBarrier)(r->xfer, src, dst, 0, 0, NULL, 0, NULL, r->n_fills, r->fill_barriers);
}

static void clear_image(vkr_renderer *r, VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, unsigned samples)
{
   VkImageSubresourceRange range;
   memset(&range, 0, sizeof(range));
   range.aspectMask = aspect;
   range.levelCount = VK_REMAINING_MIP_LEVELS;
   range.layerCount = 1;
   if (aspect & VK_IMAGE_ASPECT_DEPTH_BIT)
   {
      VkClearDepthStencilValue v;
      v.depth = 0.f;
      v.stencil = 0;
      F(CmdClearDepthStencilImage)(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &v, 1, &range);
   }
   else if (samples <= 1)
   {
      VkClearColorValue c;
      memset(&c, 0, sizeof(c));
      F(CmdClearColorImage)(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &c, 1, &range);
   }
}

static void fills_record(vkr_renderer *r)
{
   unsigned k;
   if (!r->n_fills)
      return;
   r->xfer_open = 1;
   fill_barrier_all(r, 0);
   for (k = 0; k < r->n_fills; k++)
   {
      const vkr_fill *f = &r->fills[k];
      if (f->clear)
         clear_image(r, r->xfer, f->image, f->aspect, f->samples);
      else
         F(CmdCopyBufferToImage)(r->xfer, r->f->ring, f->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &f->copy);
   }
   fill_barrier_all(r, 1);
   r->n_fills = 0;
   r->fill_batch++;
}

/* Ahead of the draws, @i written as @copy says, or cleared: read as a texture
 * from then on. A clear all of which is written over is not made. */
static void fill_add(vkr_renderer *r, vkr_image *i, const VkBufferImageCopy *copy)
{
   vkr_fill *f;
   if (i->fill_batch == r->fill_batch)
   {
      f = &r->fills[i->fill_at];
      if (copy && f->clear && i->levels == 1 && copy->imageOffset.x == 0 && copy->imageOffset.y == 0
            && copy->imageExtent.width == i->w && copy->imageExtent.height == i->h)
      {
         f->clear = 0;
         f->copy  = *copy;
         return;
      }
      fills_record(r);
   }
   else if (r->n_fills == MAX_FILLS)
      fills_record(r);
   i->fill_batch = r->fill_batch;
   i->fill_at    = r->n_fills;
   f = &r->fills[r->n_fills++];
   f->image   = i->image;
   f->from    = i->layout;
   f->aspect  = aspect_of(i);
   f->samples = i->samples;
   f->clear   = !copy;
   if (copy)
      f->copy = *copy;
   i->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

/* ---- ring ---- */
static void *ring_reserve(vkr_renderer *r, VkDeviceSize bytes, VkDeviceSize align, VkDeviceSize *offset)
{
   vkr_frame *f;
   VkDeviceSize at;

   frame_begin(r);
   f = r->f;
   /* align: a power of two, or a vertex's size */
   at = f->ring_at + (align - f->ring_at % align) % align;
   if (at + bytes > RING_BYTES)
   {
      /* more than a frame's worth: everything recorded runs first */
      uint32_t last;
      flush(r);
      last = f->last_serial;
      wait_serial(r, last);
      at = 0;
   }
   f->ring_at = at + bytes;
   *offset = at;
   return f->ring_map + at;
}

/* ---- images ---- */
static void ensure_layout(vkr_renderer *r, vkr_image *i, VkImageLayout l)
{
   if (i->layout == l)
      return;
   end_pass(r);
   image_barrier(r, r->cmd, i->image, aspect_of(i), i->layout, l);
   i->layout = l;
}

static void fbo_reset(vkr_renderer *r, vkr_fbo *f);
static int get_render_pass(vkr_renderer *r, VkFormat color, VkFormat depth, uint32_t samples);
static int render_pass_of(vkr_renderer *r, VkFormat color, VkFormat depth, uint32_t samples, int writer);
static void end_pass(vkr_renderer *r);

static vkr_fbc *fbc_find(vkr_renderer *r, unsigned kind, VkImageView a, VkImageView b, VkImageView c)
{
   unsigned e;
   for (e = 0; e < MAX_FB_CACHE; e++)
      if (r->fbc[e].kind == kind && r->fbc[e].a == a && r->fbc[e].b == b && r->fbc[e].c == c)
      {
         r->fbc[e].used = r->serial;
         return &r->fbc[e];
      }
   return NULL;
}

/* Frame buffer objects pointing at it let go of it, then it is destroyed
 * once the GPU is past it */
static void fbc_drop(vkr_renderer *r, vkr_fbc *c)
{
   unsigned f;
   if (c->kind == FBC_DRAW)
      for (f = 1; f < MAX_FBOS; f++)
         if (r->fbos[f].live && r->fbos[f].cached == c)
         {
            if (f == r->draw_fbo)
               end_pass(r);
            r->fbos[f].fb = VK_NULL_HANDLE;
            r->fbos[f].cached = NULL;
         }
   trash(r, G_FB, (uint64_t)(uintptr_t)c->fb, NULL);
   memset(c, 0, sizeof(*c));
}

/* An empty entry, or the one used least recently made empty */
static vkr_fbc *fbc_slot(vkr_renderer *r)
{
   unsigned e;
   vkr_fbc *old = &r->fbc[0];
   for (e = 0; e < MAX_FB_CACHE; e++)
   {
      if (r->fbc[e].kind == FBC_EMPTY)
         return &r->fbc[e];
      if ((int32_t)(r->fbc[e].used - old->used) < 0)
         old = &r->fbc[e];
   }
   fbc_drop(r, old);
   return old;
}

/* The framebuffer built with @view and kept, of @kind, or one built */
static vkr_fbc *fbc_get(vkr_renderer *r, unsigned kind, VkRenderPass rp, uint32_t rp_index,
      VkImageView a, VkImageView b, VkImageView c, unsigned w, unsigned h)
{
   VkFramebufferCreateInfo fbi;
   VkImageView views[3];
   uint32_t n = 0;
   vkr_fbc *e = fbc_find(r, kind, a, b, c);
   if (e)
      return e;
   if (a != VK_NULL_HANDLE)
      views[n++] = a;
   if (c != VK_NULL_HANDLE)
      views[n++] = c;
   if (b != VK_NULL_HANDLE)
      views[n++] = b;
   memset(&fbi, 0, sizeof(fbi));
   fbi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
   fbi.renderPass = rp;
   fbi.attachmentCount = n;
   fbi.pAttachments = views;
   fbi.width = w;
   fbi.height = h;
   fbi.layers = 1;
   e = fbc_slot(r);
   if (F(CreateFramebuffer)(r->device, &fbi, NULL, &e->fb) != VK_SUCCESS)
   {
      memset(e, 0, sizeof(*e));
      return NULL;
   }
   e->kind = (uint8_t)kind;
   e->a = a;
   e->b = b;
   e->c = c;
   e->rp = rp;
   e->rp_index = rp_index;
   e->w = (uint16_t)w;
   e->h = (uint16_t)h;
   e->used = r->serial;
   return e;
}

/* Frame buffer objects holding the image let go of the framebuffer they
 * had; those built with its view are freed where @view_goes, else kept for
 * the next image to take that view from the stock */
static void forget_framebuffers_of(vkr_renderer *r, const vkr_image *i, int view_goes)
{
   unsigned h = (unsigned)(i - r->images);
   unsigned e;
   if (i->attached)
      for (e = 1; e < MAX_FBOS; e++)
         if (r->fbos[e].live && r->fbos[e].fb != VK_NULL_HANDLE
               && (r->fbos[e].color == h || r->fbos[e].depth == h))
         {
            if (e == r->draw_fbo)
               end_pass(r);
            fbo_reset(r, &r->fbos[e]);
         }
   if (view_goes && i->view != VK_NULL_HANDLE)
      for (e = 0; e < MAX_FB_CACHE; e++)
         if (r->fbc[e].kind != FBC_EMPTY && (r->fbc[e].a == i->view || r->fbc[e].b == i->view
                  || r->fbc[e].c == i->view))
            fbc_drop(r, &r->fbc[e]);
}

/* Kept in the stock where there is room */
static int stock_keep(vkr_renderer *r, const vkr_image *i)
{
   vkr_stock *s;
   if (i->image == VK_NULL_HANDLE || i->view == VK_NULL_HANDLE || i->alloc.block < 0
         || r->n_stock >= MAX_STOCK)
      return 0;
   s = &r->stock[r->n_stock++];
   s->image = i->image;
   s->view = i->view;
   s->layout = i->layout;
   s->alloc = i->alloc;
   s->used_serial = i->used_serial;
   s->fill_batch = i->fill_batch;
   s->fill_at = i->fill_at;
   s->w = i->w;
   s->h = i->h;
   s->levels = i->levels;
   s->samples = i->samples;
   s->fmt = i->fmt;
   return 1;
}

/* A small single-sampled colour one-level shape: one let go of it always
 * kept */
static int small_shape(int fmt, unsigned samples, unsigned w, unsigned h, unsigned levels)
{
   return fmt != VKR_FMT_DEPTH && samples == 1 && levels == 1 && w * h <= STOCK_TEXELS;
}

/* Where a one-level shape past the small ones is among those kept; @add
 * adds it where there is room */
static int kept_shape(vkr_renderer *r, int fmt, unsigned samples, unsigned w, unsigned h, int add)
{
   unsigned k;
   for (k = 0; k < r->n_kept; k++)
      if (r->kept[k].fmt == fmt && r->kept[k].samples == samples && r->kept[k].w == w && r->kept[k].h == h)
         return 1;
   if (!add || r->n_kept >= MAX_KEPT_SHAPES)
      return 0;
   r->kept[r->n_kept].w = (uint16_t)w;
   r->kept[r->n_kept].h = (uint16_t)h;
   r->kept[r->n_kept].samples = (uint8_t)samples;
   r->kept[r->n_kept].fmt = (uint8_t)fmt;
   r->n_kept++;
   return 1;
}

/* One let go kept where it is small single-sampled colour, or of a shape
 * stocked or made mid-game before: one of a frame buffer of a shape met
 * once is not hoarded, and one of a shape the game makes again is not
 * made again */
static int stock_put(vkr_renderer *r, const vkr_image *i)
{
   if (!small_shape(i->fmt, i->samples, i->w, i->h, i->levels)
         && (i->levels != 1 || !kept_shape(r, i->fmt, i->samples, i->w, i->h, 0)))
      return 0;
   return stock_keep(r, i);
}

static void destroy_image_now(vkr_renderer *r, vkr_image *i)
{
   const int kept = stock_put(r, i);
   forget_framebuffers_of(r, i, !kept);
   if (kept)
   {
      i->view = VK_NULL_HANDLE;
      i->image = VK_NULL_HANDLE;
      return;
   }
   if (i->view != VK_NULL_HANDLE)
      trash(r, G_VIEW, (uint64_t)(uintptr_t)i->view, NULL);
   if (i->image != VK_NULL_HANDLE)
      trash(r, G_IMAGE, (uint64_t)(uintptr_t)i->image, &i->alloc);
   i->view = VK_NULL_HANDLE;
   i->image = VK_NULL_HANDLE;
}

/* The formats drawn into; the others are cleared as transfers */
static int color_attachable(int fmt)
{
   return fmt == VKR_FMT_RGBA8 || fmt == VKR_FMT_RGB8 || fmt == VKR_FMT_R8;
}

/* @i zeroed in @cmd, from the layout it has, then read as a texture */
static void image_zero(vkr_renderer *r, vkr_image *i, VkCommandBuffer cmd)
{
   image_barrier(r, cmd, i->image, aspect_of(i), i->layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   clear_image(r, cmd, i->image, aspect_of(i), i->samples);
   image_barrier(r, cmd, i->image, aspect_of(i), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
   i->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

static int image_make(vkr_renderer *r, vkr_image *i, int fmt, unsigned samples,
      unsigned w, unsigned h, unsigned levels)
{
   VkImageCreateInfo info;
   VkImageViewCreateInfo view;
   VkMemoryRequirements req;
   VkFormat format = to_vk_format(r, fmt);
   int depth = fmt == VKR_FMT_DEPTH;

   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   info.imageType = VK_IMAGE_TYPE_2D;
   info.format = format;
   info.extent.width = w;
   info.extent.height = h;
   info.extent.depth = 1;
   info.mipLevels = levels;
   info.arrayLayers = 1;
   info.samples = (VkSampleCountFlagBits)(samples ? samples : 1);
   info.tiling = VK_IMAGE_TILING_OPTIMAL;
   info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
   if (depth)
      info.usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
   else if (color_attachable(fmt))
      info.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
   if (fmt == VKR_FMT_R32F && r->caps.storage_images)
      info.usage |= VK_IMAGE_USAGE_STORAGE_BIT;
   info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
   info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

   if (F(CreateImage)(r->device, &info, NULL, &i->image) != VK_SUCCESS)
   {
      i->image = VK_NULL_HANDLE;
      return 0;
   }
   F(GetImageMemoryRequirements)(r->device, i->image, &req);
   if (!mem_alloc(r, &req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &i->alloc)
         || F(BindImageMemory)(r->device, i->image, r->blocks[i->alloc.block].mem, i->alloc.offset) != VK_SUCCESS)
   {
      F(DestroyImage)(r->device, i->image, NULL);
      i->image = VK_NULL_HANDLE;
      return 0;
   }

   memset(&view, 0, sizeof(view));
   view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   view.image = i->image;
   view.viewType = VK_IMAGE_VIEW_TYPE_2D;
   view.format = format;
   view.components.r = VK_COMPONENT_SWIZZLE_R;
   view.components.g = VK_COMPONENT_SWIZZLE_G;
   view.components.b = VK_COMPONENT_SWIZZLE_B;
   view.components.a = VK_COMPONENT_SWIZZLE_A;
   if (fmt == VKR_FMT_RGB8)
      view.components.a = VK_COMPONENT_SWIZZLE_ONE;
   if (fmt == VKR_FMT_RGBA4)
   {
      /* R4G4B4A4 is not mandatory; this one is, and swizzling it reads
       * the same bits */
      view.components.r = VK_COMPONENT_SWIZZLE_B;
      view.components.b = VK_COMPONENT_SWIZZLE_R;
   }
   switch (fmt)
   {
      case VKR_FMT_L8:
         view.components.g = view.components.b = VK_COMPONENT_SWIZZLE_R;
         view.components.a = VK_COMPONENT_SWIZZLE_ONE;
         break;
      case VKR_FMT_I8:
         view.components.g = view.components.b = view.components.a = VK_COMPONENT_SWIZZLE_R;
         break;
      case VKR_FMT_LA8:
         view.components.g = view.components.b = VK_COMPONENT_SWIZZLE_R;
         view.components.a = VK_COMPONENT_SWIZZLE_G;
         break;
      case VKR_FMT_ARGB4444:
         /* A R G B from the top nibble down: the format's B G R A */
         view.components.r = VK_COMPONENT_SWIZZLE_G;
         view.components.g = VK_COMPONENT_SWIZZLE_R;
         view.components.b = VK_COMPONENT_SWIZZLE_A;
         view.components.a = VK_COMPONENT_SWIZZLE_B;
         break;
      default:
         break;
   }
   view.subresourceRange.aspectMask = depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
   view.subresourceRange.levelCount = levels;
   view.subresourceRange.layerCount = 1;
   if (F(CreateImageView)(r->device, &view, NULL, &i->view) != VK_SUCCESS)
   {
      i->view = VK_NULL_HANDLE;
      return 0;
   }

   i->format = format;
   i->w = (uint16_t)w;
   i->h = (uint16_t)h;
   i->samples = (uint8_t)(samples ? samples : 1);
   i->levels = (uint8_t)levels;
   i->is_depth = (uint8_t)depth;
   i->fmt = fmt;
   i->layout = VK_IMAGE_LAYOUT_UNDEFINED;
   i->used_serial = 0;
   i->fill_batch = r->fill_batch - 1;

   /* a texture is never garbage until written: zero it, on the side */
   frame_begin(r);
   fill_add(r, i, NULL);
   return 1;
}

/* An image of the shape from the stock, zeroed as a new one is, or made */
static int image_create(vkr_renderer *r, vkr_image *i, int fmt, unsigned samples,
      unsigned w, unsigned h, unsigned levels)
{
   unsigned k, found = r->n_stock;
   if (!samples)
      samples = 1;
   for (k = 0; k < r->n_stock; k++)
   {
      const vkr_stock *s = &r->stock[k];
      if (s->fmt != fmt || s->w != w || s->h != h || s->levels != levels || s->samples != samples)
         continue;
      found = k;
      /* one that is read by what is being recorded only if there is no other */
      if (!r->frame_open || s->used_serial != r->serial)
         break;
   }
   if (found < r->n_stock)
   {
      const vkr_stock *s = &r->stock[k = found];
      i->image = s->image;
      i->view = s->view;
      i->alloc = s->alloc;
      i->layout = s->layout;
      i->used_serial = s->used_serial;
      i->fill_batch = s->fill_batch;
      i->fill_at = s->fill_at;
      i->format = to_vk_format(r, fmt);
      i->w = (uint16_t)w;
      i->h = (uint16_t)h;
      i->samples = s->samples;
      i->levels = (uint8_t)levels;
      i->is_depth = (uint8_t)(fmt == VKR_FMT_DEPTH);
      i->fmt = fmt;
      r->stock[k] = r->stock[--r->n_stock];
      /* read by what is being recorded under the texture it was: the
       * zeroing goes after that, else ahead of it */
      frame_begin(r);
      if (i->used_serial == r->serial)
      {
         end_pass(r);
         image_zero(r, i, r->cmd);
      }
      else
         fill_add(r, i, NULL);
      return 1;
   }
   /* one of a larger shape is kept when let go from now on, and the next
    * load stocks it, where there is room for its shape */
   if (r->shape_made && levels == 1 && (small_shape(fmt, samples, w, h, levels)
         || kept_shape(r, fmt, samples, w, h, 1)))
      r->shape_made(r->shape_made_ctx, fmt, samples, w, h);
   return image_make(r, i, fmt, samples, w, h, levels);
}

void vkr_on_shape_made(vkr_renderer *r, vkr_shape_made_t cb, void *ctx)
{
   r->shape_made = cb;
   r->shape_made_ctx = ctx;
}

/* The sets kept name images by handle and generation; a generation come
 * round again could name an image gone, so none are found again. */
static void image_regen(vkr_renderer *r, vkr_image *i)
{
   unsigned f;
   if (++i->gen)
      return;
   for (f = 0; f < r->n_frames; f++)
      r->frames[f].set_stamp++;
}

unsigned vkr_texture_new(vkr_renderer *r)
{
   unsigned h;
   vkr_image *i;
   if (!r->n_image_free)
      return 0;
   h = r->image_free[--r->n_image_free];
   i = &r->images[h];
   i->live = 1;
   i->attached = 0;
   image_regen(r, i);
   i->sampler = VK_NULL_HANDLE;
   i->mag = i->min = i->mip = VKR_FILTER_NEAREST;
   i->wrap_s = i->wrap_t = VKR_WRAP_CLAMP;
   i->max_lod = 1000.f;
   i->aniso = 0.f;
   return h;
}

void vkr_texture_delete(vkr_renderer *r, unsigned h)
{
   vkr_image *i;
   unsigned u;
   if (!h || h >= MAX_IMAGES || !r->images[h].live)
      return;
   i = &r->images[h];
   destroy_image_now(r, i);
   if (i->attached)
   {
      unsigned f;
      for (f = 1; f < MAX_FBOS; f++)
      {
         if (r->fbos[f].color == h)
            r->fbos[f].color = 0;
         if (r->fbos[f].depth == h)
            r->fbos[f].depth = 0;
      }
   }
   i->live = 0;
   r->image_free[r->n_image_free++] = h;
   if (i->writer)
   {
      const unsigned writer = i->writer;
      i->writer = 0;
      vkr_texture_delete(r, writer);
   }
   for (u = 0; u < VKR_BIND_COUNT; u++)
      if (r->bound[u] == h)
         r->bound[u] = 0;
}

static void upload(vkr_renderer *r, vkr_image *i, unsigned level, unsigned x, unsigned y,
      unsigned w, unsigned h, const void *data, size_t bytes)
{
   VkDeviceSize offset;
   VkBufferImageCopy c;
   VkCommandBuffer cmd;
   int in_this_cmd = i->used_serial == r->serial;
   const uint8_t *from = (const uint8_t*)data;

   /* decoded in place: it is in the ring already */
   if (from >= r->f->ring_map && from < r->f->ring_map + RING_BYTES)
      offset = (VkDeviceSize)(from - r->f->ring_map);
   else
      memcpy(ring_reserve(r, bytes, 16, &offset), data, bytes);

   memset(&c, 0, sizeof(c));
   c.bufferOffset = offset;
   c.imageSubresource.aspectMask = aspect_of(i);
   c.imageSubresource.mipLevel = level;
   c.imageSubresource.layerCount = 1;
   c.imageOffset.x = (int)x;
   c.imageOffset.y = (int)y;
   c.imageExtent.width = w;
   c.imageExtent.height = h;
   c.imageExtent.depth = 1;

   /* Not read yet by what is being recorded: it goes ahead of it, and the
    * render pass stays open. */
   if (!in_this_cmd)
   {
      fill_add(r, i, &c);
      return;
   }
   end_pass(r);
   cmd = r->cmd;
   image_barrier(r, cmd, i->image, aspect_of(i), i->layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
   F(CmdCopyBufferToImage)(cmd, r->f->ring, i->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
   image_barrier(r, cmd, i->image, aspect_of(i), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
   i->layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
}

void vkr_texture_init(vkr_renderer *r, unsigned h, int fmt, unsigned samples,
      unsigned w, unsigned hgt, unsigned level, unsigned levels, const void *data, size_t data_bytes)
{
   vkr_image *i;

   if (!h || h >= MAX_IMAGES)
      return;
   i = &r->images[h];
   frame_begin(r);
   if (samples > 1)
      samples = r->cfg.msaa > 1 ? (unsigned)r->cfg.msaa : 1;
   if (level == 0 && (i->image == VK_NULL_HANDLE || i->w != w || i->h != hgt
            || i->fmt != fmt || i->samples != (samples ? samples : 1) || i->levels != levels))
   {
      destroy_image_now(r, i);
      /* descriptor sets made for the image it had are not found again */
      image_regen(r, i);
      if (!image_create(r, i, fmt, samples, w, hgt, levels ? levels : 1))
         return;
   }
   if (data && data_bytes)
      upload(r, i, level, 0, 0, w, hgt, data, data_bytes);
}

void vkr_texture_stock(vkr_renderer *r, int fmt, unsigned samples, unsigned w, unsigned h, unsigned count)
{
   vkr_image i;
   unsigned k;
   /* as vkr_texture_init takes it */
   samples = samples > 1 && r->cfg.msaa > 1 ? (unsigned)r->cfg.msaa : 1;
   if (count != 0 && !small_shape(fmt, samples, w, h, 1))
      kept_shape(r, fmt, samples, w, h, 1);
   /* made again on a context reset: only what is not there */
   for (k = 0; k < r->n_stock && count != 0; k++)
      if (r->stock[k].fmt == fmt && r->stock[k].w == w && r->stock[k].h == h && r->stock[k].levels == 1
            && r->stock[k].samples == samples)
         count--;
   for (k = 0; k < count; k++)
   {
      memset(&i, 0, sizeof(i));
      if (!image_make(r, &i, fmt, samples, w, h, 1))
         return;
      if (!stock_keep(r, &i))
      {
         trash(r, G_VIEW, (uint64_t)(uintptr_t)i.view, NULL);
         trash(r, G_IMAGE, (uint64_t)(uintptr_t)i.image, &i.alloc);
         return;
      }
   }
}

/* The stocked single-level image of the shape, NULL if none */
static const vkr_stock *stock_find(const vkr_renderer *r, int fmt, unsigned samples, unsigned w, unsigned h)
{
   unsigned k;
   for (k = 0; k < r->n_stock; k++)
      if (r->stock[k].fmt == fmt && r->stock[k].w == w && r->stock[k].h == h && r->stock[k].levels == 1
            && r->stock[k].samples == samples)
         return &r->stock[k];
   return NULL;
}

/* The draw framebuffer of a stocked colour image and a stocked depth one, or
 * the colour one alone */
static void stock_draw_fb(vkr_renderer *r, const vkr_stock *c, const vkr_stock *d)
{
   const VkImageView dv = d ? d->view : VK_NULL_HANDLE;
   int idx;
   if (fbc_find(r, FBC_DRAW, c->view, dv, VK_NULL_HANDLE))
      return;
   idx = get_render_pass(r, to_vk_format(r, c->fmt), d ? to_vk_format(r, d->fmt) : VK_FORMAT_UNDEFINED, c->samples);
   if (idx >= 0)
      fbc_get(r, FBC_DRAW, r->rps[idx].rp, (uint32_t)idx, c->view, dv, VK_NULL_HANDLE, c->w, c->h);
}

void vkr_framebuffer_stock(vkr_renderer *r, unsigned w, unsigned h)
{
   const unsigned samples = r->cfg.msaa > 1 ? (unsigned)r->cfg.msaa : 1;
   const vkr_stock *c = stock_find(r, VKR_FMT_RGBA8, samples, w, h);
   const vkr_stock *d = stock_find(r, VKR_FMT_DEPTH, samples, w, h);
   const vkr_stock *resolved = samples > 1 ? stock_find(r, VKR_FMT_DEPTH, 1, w, h) : NULL;
   if (c)
   {
      stock_draw_fb(r, c, NULL);
      if (d)
         stock_draw_fb(r, c, d);
   }
   if (d && resolved && r->depth_resolve_rp != VK_NULL_HANDLE)
      fbc_get(r, FBC_RESOLVE, r->depth_resolve_rp, 0, d->view, resolved->view, VK_NULL_HANDLE, w, h);
}

void *vkr_texture_lend(vkr_renderer *r, size_t bytes)
{
   VkDeviceSize offset;
   /* one texture must not be able to end the frame's ring early */
   if (bytes > RING_BYTES / 4)
      return NULL;
   frame_begin(r);
   return ring_reserve(r, bytes, 16, &offset);
}

void vkr_texture_update(vkr_renderer *r, unsigned h, unsigned level,
      unsigned x, unsigned y, unsigned w, unsigned hgt, const void *data, size_t data_bytes)
{
   vkr_image *i;
   if (!h || h >= MAX_IMAGES)
      return;
   i = &r->images[h];
   if (i->image == VK_NULL_HANDLE || !data)
      return;
   frame_begin(r);
   upload(r, i, level, x, y, w, hgt, data, data_bytes);
}

static VkSampler get_sampler(vkr_renderer *r, int mag, int min, int mip_linear, int wrap_s, int wrap_t,
      float max_lod, float aniso)
{
   uint32_t key = (uint32_t)(mag | min << 1 | mip_linear << 2 | wrap_s << 3 | wrap_t << 5);
   VkSamplerCreateInfo info;
   vkr_sampler_entry *e;
   unsigned i;
   static const VkSamplerAddressMode modes[3] = {
      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT
   };
   VkSampler *slot = NULL;
   VkSampler s;

   /* A limit of mip levels is the image's last one (Textures.c's
    * maxLevel), which its view already holds sampling to: none is the
    * same. */
   if (max_lod > 0.f)
      max_lod = VK_LOD_CLAMP_NONE;
   if (aniso <= 1.f)
   {
      slot = &r->sampler_slot[key | (max_lod > 0.f ? 1u : 0u) << 7];
      if (*slot != VK_NULL_HANDLE)
         return *slot;
      aniso = 0.f;
   }
   else
   {
      for (i = 0; i < r->n_samplers; i++)
         if (r->samplers[i].key == key && r->samplers[i].max_lod == max_lod && r->samplers[i].aniso == aniso)
            return r->samplers[i].s;
      if (r->n_samplers >= MAX_SAMPLERS)
         return r->samplers[0].s;
   }
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
   info.magFilter = mag ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
   info.minFilter = min ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
   info.mipmapMode = mip_linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
   info.addressModeU = modes[wrap_s];
   info.addressModeV = modes[wrap_t];
   info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
   info.anisotropyEnable = aniso > 1.f ? VK_TRUE : VK_FALSE;
   info.maxAnisotropy = aniso > 1.f ? aniso : 1.f;
   info.maxLod = max_lod;
   if (F(CreateSampler)(r->device, &info, NULL, &s) != VK_SUCCESS)
      return r->samplers[0].s;
   if (slot)
      return *slot = s;
   e = &r->samplers[r->n_samplers++];
   e->s = s;
   e->key = key;
   e->max_lod = max_lod;
   e->aniso = aniso;
   return s;
}

/* Every sampler a texture of the cache can ask for: nearest or linear,
 * any wraps, with mip levels or without (gli_tex_sampler_get). */
static void make_samplers(vkr_renderer *r)
{
   int f, s, t, lod;
   for (f = 0; f < 2; f++)
      for (s = 0; s < 3; s++)
         for (t = 0; t < 3; t++)
            for (lod = 0; lod < 2; lod++)
               get_sampler(r, f, f, 0, s, t, lod ? VK_LOD_CLAMP_NONE : 0.f, 0.f);
}

/* What is passed as VKR_KEEP, or a negative limit, stays as it was. */
void vkr_texture_params(vkr_renderer *r, unsigned h, int mag, int min, int mip_linear,
      int wrap_s, int wrap_t, float max_lod, float anisotropy)
{
   vkr_image *i;
   VkSampler s;
   if (!h || h >= MAX_IMAGES)
      return;
   i = &r->images[h];
   if (mag != VKR_KEEP)
      i->mag = mag;
   if (min != VKR_KEEP)
      i->min = min;
   if (mip_linear != VKR_KEEP)
      i->mip = mip_linear;
   if (wrap_s != VKR_KEEP)
      i->wrap_s = wrap_s;
   if (wrap_t != VKR_KEEP)
      i->wrap_t = wrap_t;
   if (max_lod >= 0.f)
      i->max_lod = max_lod;
   if (anisotropy >= 0.f)
      i->aniso = anisotropy;
   s = get_sampler(r, i->mag, i->min, i->mip, i->wrap_s, i->wrap_t, i->max_lod, i->aniso);
   /* the same sampler: the sets made with it are still right */
   if (s != i->sampler)
   {
      i->sampler = s;
      image_regen(r, i);
   }
}

void vkr_bind(vkr_renderer *r, unsigned unit, unsigned h)
{
   if (unit < VKR_BIND_COUNT)
      r->bound[unit] = h;
}

void vkr_bind_image(vkr_renderer *r, unsigned unit, unsigned h)
{
   vkr_bind(r, unit, h);
}

/* ---- framebuffers ---- */
unsigned vkr_fbo_new(vkr_renderer *r)
{
   unsigned h;
   if (!r->n_fbo_free)
      return 0;
   h = r->fbo_free[--r->n_fbo_free];
   memset(&r->fbos[h], 0, sizeof(vkr_fbo));
   r->fbos[h].live = 1;
   return h;
}

/* Its framebuffer stays in the cache for whoever holds the same images */
static void fbo_reset(vkr_renderer *r, vkr_fbo *f)
{
   (void)r;
   f->fb = VK_NULL_HANDLE;
   f->cached = NULL;
}

void vkr_fbo_delete(vkr_renderer *r, unsigned h)
{
   if (!h || h >= MAX_FBOS || !r->fbos[h].live)
      return;
   if (r->draw_fbo == h)
   {
      end_pass(r);
      r->draw_fbo = 0;
   }
   fbo_reset(r, &r->fbos[h]);
   r->fbos[h].live = 0;
   r->fbo_free[r->n_fbo_free++] = h;
}

void vkr_fbo_bind(vkr_renderer *r, int read, int draw, unsigned h)
{
   if (read)
      r->read_fbo = h;
   if (draw && r->draw_fbo != h)
   {
      end_pass(r);
      r->draw_fbo = h;
      r->dirty |= D_VIEWPORT | D_SCISSOR;
   }
}

void vkr_fbo_color(vkr_renderer *r, unsigned fbo, unsigned tex)
{
   if (!fbo || fbo >= MAX_FBOS || r->fbos[fbo].color == tex)
      return;
   if (fbo == r->draw_fbo)
      end_pass(r);
   r->fbos[fbo].color = tex;
   if (tex && tex < MAX_IMAGES)
      r->images[tex].attached = 1;
   fbo_reset(r, &r->fbos[fbo]);
}

void vkr_fbo_depth(vkr_renderer *r, unsigned fbo, unsigned tex)
{
   if (!fbo || fbo >= MAX_FBOS || r->fbos[fbo].depth == tex)
      return;
   if (fbo == r->draw_fbo)
      end_pass(r);
   r->fbos[fbo].depth = tex;
   if (tex && tex < MAX_IMAGES)
      r->images[tex].attached = 1;
   fbo_reset(r, &r->fbos[fbo]);
}

static int get_render_pass(vkr_renderer *r, VkFormat color, VkFormat depth, uint32_t samples)
{
   return render_pass_of(r, color, depth, samples, 0);
}

/* @writer: with who wrote each pixel as the second colour */
static int render_pass_of(vkr_renderer *r, VkFormat color, VkFormat depth, uint32_t samples, int writer)
{
   VkAttachmentDescription att[3];
   VkAttachmentReference cref[2], dref;
   VkSubpassDescription sub;
   VkRenderPassCreateInfo info;
   unsigned i;
   unsigned n = 0;

   for (i = 0; i < r->n_rps; i++)
      if (r->rps[i].color == color && r->rps[i].depth == depth && r->rps[i].samples == samples
            && r->rps[i].writer == writer)
         return (int)i;
   if (r->strict && r->prewarmed)
      abort(); /* tools/ci: a format prewarm does not cover */
   if (r->n_rps >= MAX_RPS)
      return -1;

   memset(att, 0, sizeof(att));
   memset(&sub, 0, sizeof(sub));
   memset(&info, 0, sizeof(info));
   cref[0].attachment = cref[1].attachment = VK_ATTACHMENT_UNUSED;
   cref[0].layout = cref[1].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
   dref.attachment = VK_ATTACHMENT_UNUSED;
   dref.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
   if (color != VK_FORMAT_UNDEFINED)
   {
      att[n].format = color;
      att[n].samples = (VkSampleCountFlagBits)samples;
      att[n].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
      att[n].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      att[n].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      att[n].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
      att[n].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      att[n].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      cref[0].attachment = n++;
      sub.colorAttachmentCount = 1;
      sub.pColorAttachments = cref;
      if (writer)
      {
         att[n] = att[n - 1];
         att[n].format = VK_FORMAT_R8G8B8A8_UNORM;
         cref[1].attachment = n++;
         sub.colorAttachmentCount = 2;
      }
   }
   if (depth != VK_FORMAT_UNDEFINED)
   {
      att[n].format = depth;
      att[n].samples = (VkSampleCountFlagBits)samples;
      att[n].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
      att[n].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      att[n].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      att[n].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
      att[n].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
      att[n].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
      dref.attachment = n++;
      sub.pDepthStencilAttachment = &dref;
   }
   sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
   info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
   info.attachmentCount = n;
   info.pAttachments = att;
   info.subpassCount = 1;
   info.pSubpasses = &sub;
   if (r->cfg.n64_depth_compare)
   {
      /* each draw reads the depth images the draws before it wrote */
      static VkSubpassDependency self;
      self.srcSubpass = 0;
      self.dstSubpass = 0;
      self.srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
      self.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
      self.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
      self.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
      self.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
      info.dependencyCount = 1;
      info.pDependencies = &self;
   }
   if (F(CreateRenderPass)(r->device, &info, NULL, &r->rps[r->n_rps].rp) != VK_SUCCESS)
      return -1;
   r->rps[r->n_rps].rp_ro = VK_NULL_HANDLE;
   if (depth != VK_FORMAT_UNDEFINED)
   {
      /* compatible with the pass above: the same framebuffers and pipelines */
      att[n - 1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
      att[n - 1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
      dref.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
      if (gliden64_vulkan_has_store_none())
         att[n - 1].storeOp = VK_ATTACHMENT_STORE_OP_NONE_KHR;
      if (F(CreateRenderPass)(r->device, &info, NULL, &r->rps[r->n_rps].rp_ro) != VK_SUCCESS)
      {
         F(DestroyRenderPass)(r->device, r->rps[r->n_rps].rp, NULL);
         return -1;
      }
   }
   r->rps[r->n_rps].color = color;
   r->rps[r->n_rps].depth = depth;
   r->rps[r->n_rps].samples = samples;
   r->rps[r->n_rps].writer = writer;
   return (int)r->n_rps++;
}

/* The frame's window image, of the window's size. False when the device
 * has no memory for it (a window of several thousand pixels a side is a
 * hundred megabytes a frame): the frame then keeps the image it had, of
 * the size before, which is not drawn to and stays what the frontend was
 * last handed, and the next use of the frame asks again. */
static int window_image(vkr_renderer *r, vkr_frame *f)
{
   VkImageCreateInfo info;
   VkImageViewCreateInfo view;
   VkMemoryRequirements req;
   VkMemoryAllocateInfo ma;
   VkFramebufferCreateInfo fbi;
   VkImage image = VK_NULL_HANDLE;
   VkDeviceMemory mem = VK_NULL_HANDLE;
   VkImageView iv = VK_NULL_HANDLE;
   VkFramebuffer fb = VK_NULL_HANDLE;
   int rp, type;

   if (f->win_image != VK_NULL_HANDLE && f->win_w == r->window_w && f->win_h == r->window_h)
      return 1;

   if (!r->window_w || !r->window_h)
   {
      r->window_w = 320;
      r->window_h = 240;
   }
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
   info.imageType = VK_IMAGE_TYPE_2D;
   info.format = VK_FORMAT_R8G8B8A8_UNORM;
   info.extent.width = r->window_w;
   info.extent.height = r->window_h;
   info.extent.depth = 1;
   info.mipLevels = 1;
   info.arrayLayers = 1;
   info.samples = VK_SAMPLE_COUNT_1_BIT;
   info.tiling = VK_IMAGE_TILING_OPTIMAL;
   info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT
      | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
   rp = get_render_pass(r, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_UNDEFINED, 1);
   if (rp < 0 || F(CreateImage)(r->device, &info, NULL, &image) != VK_SUCCESS)
      return 0;
   F(GetImageMemoryRequirements)(r->device, image, &req);
   type = find_memory_type(r, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
   memset(&ma, 0, sizeof(ma));
   ma.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   ma.allocationSize = req.size;
   ma.memoryTypeIndex = (uint32_t)type;
   memset(&view, 0, sizeof(view));
   view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   view.image = image;
   view.viewType = VK_IMAGE_VIEW_TYPE_2D;
   view.format = info.format;
   view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   view.subresourceRange.levelCount = 1;
   view.subresourceRange.layerCount = 1;
   memset(&fbi, 0, sizeof(fbi));
   fbi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
   fbi.renderPass = r->rps[rp].rp;
   fbi.attachmentCount = 1;
   fbi.pAttachments = &iv;
   fbi.width = info.extent.width;
   fbi.height = info.extent.height;
   fbi.layers = 1;
   if (type < 0
         || F(AllocateMemory)(r->device, &ma, NULL, &mem) != VK_SUCCESS
         || F(BindImageMemory)(r->device, image, mem, 0) != VK_SUCCESS
         || F(CreateImageView)(r->device, &view, NULL, &iv) != VK_SUCCESS
         || F(CreateFramebuffer)(r->device, &fbi, NULL, &fb) != VK_SUCCESS)
   {
      /* (nothing has used them) */
      if (iv != VK_NULL_HANDLE)
         F(DestroyImageView)(r->device, iv, NULL);
      F(DestroyImage)(r->device, image, NULL);
      if (mem != VK_NULL_HANDLE)
         F(FreeMemory)(r->device, mem, NULL);
      return 0;
   }

   if (f->win_fb != VK_NULL_HANDLE)
      trash(r, G_FB, (uint64_t)(uintptr_t)f->win_fb, NULL);
   if (f->win_view != VK_NULL_HANDLE)
      trash(r, G_VIEW, (uint64_t)(uintptr_t)f->win_view, NULL);
   if (f->win_image != VK_NULL_HANDLE)
      trash(r, G_IMAGE, (uint64_t)(uintptr_t)f->win_image, NULL);
   if (f->win_mem != VK_NULL_HANDLE)
      trash(r, G_MEMORY, (uint64_t)(uintptr_t)f->win_mem, NULL);
   f->win_image = image;
   f->win_mem = mem;
   f->win_view = iv;
   f->win_fb = fb;
   f->win_w = r->window_w;
   f->win_h = r->window_h;
   f->win_layout = VK_IMAGE_LAYOUT_UNDEFINED;
   return 1;
}

/* An image the draw also reads and writes as a storage image: it stays in
 * the general layout, which sampling it takes too */
static int storage_bound(const vkr_renderer *r, unsigned h)
{
   return r->cfg.n64_depth_compare && h
      && (r->bound[VKR_BIND_DEPTH_Z] == h || r->bound[VKR_BIND_DEPTH_DZ] == h);
}

/* A draw that samples its own depth attachment. The N64 read that image
 * through TMEM, as it was before the draw: the attachment stays read only
 * for it, and the draw does not write depth. */
static int samples_depth_attachment(const vkr_renderer *r)
{
   unsigned u, d;
   if (!r->draw_fbo)
      return 0;
   d = r->fbos[r->draw_fbo].depth;
   if (!d)
      return 0;
   for (u = VKR_BIND_TEX0; u < VKR_BIND_COUNT; u++)
      if (r->bound[u] == d && u != VKR_BIND_DEPTH_Z && u != VKR_BIND_DEPTH_DZ)
         return 1;
   return 0;
}

static void end_pass(vkr_renderer *r);

/* The next pass reads its depth or not: an open pass of the other kind ends */
static void want_depth_ro(vkr_renderer *r, int ro)
{
   if (r->pass_open && r->pass_depth_ro != ro)
      end_pass(r);
   if (r->depth_ro != ro)
      r->dirty |= D_EDS;
   r->depth_ro = ro;
}

/* Everything the draw reads, in the layouts it reads them in. */
static void prepare_textures(vkr_renderer *r)
{
   unsigned u;
   for (u = VKR_BIND_TEX0; u < VKR_BIND_COUNT; u++)
   {
      vkr_image *i;
      unsigned h = r->bound[u];
      if (!h || h >= MAX_IMAGES)
         continue;
      i = &r->images[h];
      if (i->image == VK_NULL_HANDLE)
         continue;
      if (u == VKR_BIND_DEPTH_Z || u == VKR_BIND_DEPTH_DZ || storage_bound(r, h))
         ensure_layout(r, i, VK_IMAGE_LAYOUT_GENERAL);
      else if (r->depth_ro && h == r->fbos[r->draw_fbo].depth)
         ensure_layout(r, i, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
      else
         ensure_layout(r, i, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
      i->used_serial = r->serial;
   }
}

/* N64 depth compare reads and writes its depth images in the fragment
 * shader: a draw sees what the draws before it wrote */
static void storage_barrier(vkr_renderer *r, int in_pass)
{
   VkMemoryBarrier mb;
   if (!r->storage_written)
      return;
   memset(&mb, 0, sizeof(mb));
   mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
   mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
   mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
   F(CmdPipelineBarrier)(r->cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
         in_pass ? VK_DEPENDENCY_BY_REGION_BIT : 0, 1, &mb, 0, NULL, 0, NULL);
   r->storage_written = 0;
}

/* The image beside colour image @i that has who wrote its pixels, made with
 * its first draw as the frame buffer itself is; NULL where none is kept */
static vkr_image *writer_image(vkr_renderer *r, vkr_image *i)
{
   vkr_image *w;
   if (!r->writers || !i || i->samples != 1 || !color_attachable(i->fmt) || i->levels != 1)
      return NULL;
   if (!i->writer && !(i->writer = vkr_texture_new(r)))
      return NULL;
   w = &r->images[i->writer];
   if (w->image == VK_NULL_HANDLE || w->w != i->w || w->h != i->h)
      vkr_texture_init(r, i->writer, VKR_FMT_RGBA8, 1, i->w, i->h, 0, 1, NULL, 0);
   return w->image != VK_NULL_HANDLE ? w : NULL;
}

static int begin_pass(vkr_renderer *r)
{
   VkRenderPassBeginInfo info;
   VkRenderPass rp;
   VkFramebuffer fb;
   unsigned w, h;
   vkr_frame *f = r->f;

   if (r->pass_open)
      return 1;
   r->pass_writer = 0;
   memset(&info, 0, sizeof(info));
   if (r->draw_fbo == 0)
   {
      int idx;
      if (!window_image(r, f))
         return 0;
      if (f->win_layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL)
      {
         image_barrier(r, r->cmd, f->win_image, VK_IMAGE_ASPECT_COLOR_BIT, f->win_layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
         f->win_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      }
      idx = get_render_pass(r, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_UNDEFINED, 1);
      r->st.rp = (unsigned)idx;
      rp = r->rps[idx].rp;
      fb = f->win_fb;
      w = f->win_w;
      h = f->win_h;
   }
   else
   {
      vkr_fbo *o = &r->fbos[r->draw_fbo];
      vkr_image *c = o->color ? &r->images[o->color] : NULL;
      vkr_image *d = o->depth ? &r->images[o->depth] : NULL;
      vkr_image *wr;
      if (c && c->image == VK_NULL_HANDLE)
         c = NULL;
      if (d && d->image == VK_NULL_HANDLE)
         d = NULL;
      if (!c && !d)
         return 0;
      wr = writer_image(r, c);
      if (wr)
      {
         ensure_layout(r, wr, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
         wr->used_serial = r->serial;
      }
      r->pass_writer = wr != NULL;
      if (c)
      {
         ensure_layout(r, c, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
         c->used_serial = r->serial;
      }
      if (d)
      {
         ensure_layout(r, d, r->depth_ro ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
               : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
         d->used_serial = r->serial;
      }
      if (o->fb == VK_NULL_HANDLE)
      {
         const VkImageView cv = c ? c->view : VK_NULL_HANDLE;
         const VkImageView dv = d ? d->view : VK_NULL_HANDLE;
         const VkImageView wv = wr ? wr->view : VK_NULL_HANDLE;
         vkr_fbc *e = fbc_find(r, FBC_DRAW, cv, dv, wv);
         if (!e)
         {
            int idx = render_pass_of(r, c ? c->format : VK_FORMAT_UNDEFINED, d ? d->format : VK_FORMAT_UNDEFINED,
                  c ? c->samples : d->samples, wr != NULL);
            if (idx < 0)
               return 0;
            e = fbc_get(r, FBC_DRAW, r->rps[idx].rp, (uint32_t)idx, cv, dv, wv, c ? c->w : d->w, c ? c->h : d->h);
            if (!e)
               return 0;
         }
         o->cached = e;
         o->fb = e->fb;
         o->rp = e->rp;
         o->rp_index = e->rp_index;
         o->w = e->w;
         o->h = e->h;
      }
      o->cached->used = r->serial;
      r->st.rp = o->rp_index;
      rp = o->rp;
      if (r->depth_ro && d && r->rps[o->rp_index].rp_ro != VK_NULL_HANDLE)
         rp = r->rps[o->rp_index].rp_ro;
      fb = o->fb;
      w = o->w;
      h = o->h;
   }
   storage_barrier(r, 0);
   info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
   info.renderPass = rp;
   info.framebuffer = fb;
   info.renderArea.extent.width = w;
   info.renderArea.extent.height = h;
   F(CmdBeginRenderPass)(r->cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
   r->pass_open = 1;
   r->pass_depth_ro = r->depth_ro;
   r->dirty |= D_VIEWPORT | D_SCISSOR;
   return 1;
}

static void framebuffer_height(const vkr_renderer *r, int *h)
{
   *h = (int)r->f->win_h;
}

static const VkBlendFactor blend_factors[11] = {
   VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA,
   VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_CONSTANT_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
   VK_BLEND_FACTOR_SRC1_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR, VK_BLEND_FACTOR_SRC1_ALPHA,
   VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA
};

static void flush_dynamic(vkr_renderer *r)
{
   if (r->dirty & D_VIEWPORT)
   {
      VkViewport v = r->viewport;
      if (r->draw_fbo == 0)
      {
         /* the window is presented top-down: the N64's image is drawn with
          * GL's bottom-left origin everywhere else */
         int h;
         framebuffer_height(r, &h);
         v.y = (float)h - v.y;
         v.height = -v.height;
      }
      /* zero-sized in GL draws nothing: the scissor keeps that */
      if (v.width <= 0.f)
         v.width = 1.f;
      if (v.height == 0.f)
         v.height = 1.f;
      F(CmdSetViewport)(r->cmd, 0, 1, &v);
   }
   if (r->dirty & D_SCISSOR)
   {
      VkRect2D s = r->scissor;
      if (r->viewport.width <= 0.f || r->viewport.height <= 0.f)
      {
         s.offset.x = 0;
         s.offset.y = 0;
         s.extent.width = 0;
         s.extent.height = 0;
         F(CmdSetScissor)(r->cmd, 0, 1, &s);
         goto scissor_done;
      }
      if (!r->enable[VKR_CAP_SCISSOR])
      {
         s.offset.x = 0;
         s.offset.y = 0;
         s.extent.width = 32767;
         s.extent.height = 32767;
      }
      else if (r->draw_fbo == 0)
      {
         int h;
         framebuffer_height(r, &h);
         s.offset.y = h - (int)s.offset.y - (int)s.extent.height;
      }
      if (s.offset.x < 0)
      {
         if ((int)s.extent.width + s.offset.x < 0)
            s.extent.width = 0;
         else
            s.extent.width = (uint32_t)((int)s.extent.width + s.offset.x);
         s.offset.x = 0;
      }
      if (s.offset.y < 0)
      {
         if ((int)s.extent.height + s.offset.y < 0)
            s.extent.height = 0;
         else
            s.extent.height = (uint32_t)((int)s.extent.height + s.offset.y);
         s.offset.y = 0;
      }
      F(CmdSetScissor)(r->cmd, 0, 1, &s);
   }
scissor_done:
   if (r->dirty & D_BIAS)
   {
      int on = r->enable[VKR_CAP_POLY_OFFSET];
      F(CmdSetDepthBias)(r->cmd, on ? r->bias_units : 0.f, 0.f, on ? r->bias_factor : 0.f);
   }
   if (r->dirty & D_BLEND)
      F(CmdSetBlendConstants)(r->cmd, r->blend_color);
   if (r->dirty & D_LINE)
      F(CmdSetLineWidth)(r->cmd, r->line_width);
   if ((r->dirty & D_EDS) && r->eds)
   {
      static const VkCullModeFlags cull[4] = { VK_CULL_MODE_NONE, VK_CULL_MODE_FRONT_BIT, VK_CULL_MODE_BACK_BIT, VK_CULL_MODE_FRONT_AND_BACK };
      static const VkCompareOp cmp[3] = { VK_COMPARE_OP_LESS_OR_EQUAL, VK_COMPARE_OP_LESS, VK_COMPARE_OP_ALWAYS };
      F(CmdSetFrontFaceEXT)(r->cmd, VK_FRONT_FACE_COUNTER_CLOCKWISE);
      F(CmdSetCullModeEXT)(r->cmd, cull[r->enable[VKR_CAP_CULL] ? r->cull_mode : 0]);
      F(CmdSetDepthTestEnableEXT)(r->cmd, r->enable[VKR_CAP_DEPTH_TEST] ? VK_TRUE : VK_FALSE);
      F(CmdSetDepthWriteEnableEXT)(r->cmd, r->depth_write_on && !r->depth_ro ? VK_TRUE : VK_FALSE);
      F(CmdSetDepthCompareOpEXT)(r->cmd, cmp[r->depth_cmp]);
   }
   if ((r->dirty & D_EDS3) && r->eds3)
   {
      VkBool32 on[2];
      VkColorBlendEquationEXT eqs[2], eq;
      const uint32_t n = r->writers ? 2 : 1;
      on[0] = r->enable[VKR_CAP_BLEND] ? VK_TRUE : VK_FALSE;
      on[1] = VK_TRUE;
      eq.srcColorBlendFactor = blend_factors[r->st.src];
      eq.dstColorBlendFactor = blend_factors[r->st.dst];
      eq.colorBlendOp = VK_BLEND_OP_ADD;
      eq.srcAlphaBlendFactor = blend_factors[r->st.src_a];
      eq.dstAlphaBlendFactor = blend_factors[r->st.dst_a];
      eq.alphaBlendOp = VK_BLEND_OP_ADD;
      eqs[0] = eqs[1] = eq;
      eqs[1].srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
      eqs[1].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
      eqs[1].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
      eqs[1].dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
      F(CmdSetColorBlendEnableEXT)(r->cmd, 0, n, on);
      F(CmdSetColorBlendEquationEXT)(r->cmd, 0, n, eqs);
      F(CmdSetDepthClampEnableEXT)(r->cmd, r->depth_clamp ? VK_TRUE : VK_FALSE);
   }
   r->dirty = 0;
}

/* ---- pipelines ---- */
static uint64_t state_key(const vkr_renderer *r, int rect, int lines, int strip)
{
   pipe_state s = r->st;
   uint64_t k = 0;

   {
      unsigned on = r->enable[VKR_CAP_BLEND] ? 1 : 0, src = s.src, dst = s.dst, src_a = s.src_a, dst_a = s.dst_a;
      vkr_blend_plain(r->rps[s.rp].color == VK_FORMAT_R8_UNORM, &on, &src, &dst, &src_a, &dst_a);
      s.blend_en = on;
      s.src      = src;
      s.dst      = dst;
      s.src_a    = src_a;
      s.dst_a    = dst_a;
   }
   s.depth_clamp = r->depth_clamp ? 1 : 0;
   if (r->eds3)
   {
      s.blend_en = s.src = s.dst = s.src_a = s.dst_a = 0;
      s.depth_clamp = 0;
   }
   s.rect        = rect ? 1 : 0;
   s.lines       = lines ? 1 : 0;
   s.kind        = 0;
   if (r->eds)
   {
      s.cull = s.depth_test = s.depth_write = s.depth_cmp = 0;
      s.strip = 0;
   }
   else
   {
      unsigned test = r->enable[VKR_CAP_DEPTH_TEST] && r->rps[s.rp].depth != VK_FORMAT_UNDEFINED ? 1 : 0;
      unsigned write = r->depth_write_on && !r->depth_ro ? 1 : 0, cmp = (unsigned)r->depth_cmp;
      vkr_depth_plain(&test, &write, &cmp);
      s.cull        = r->enable[VKR_CAP_CULL] && !lines ? (unsigned)r->cull_mode : 0;
      s.depth_test  = test;
      s.depth_write = write;
      s.depth_cmp   = cmp;
      s.strip       = strip ? 1 : 0;
   }
   memcpy(&k, &s, sizeof(s) < sizeof(k) ? sizeof(s) : sizeof(k));
   return k;
}

/* The key of the generic or special pipeline for the state in @key: what the
 * program is told is not in it, and the depth is always clamped */
static uint64_t fixed_key(const vkr_renderer *r, uint64_t key)
{
   pipe_state s;
   if (!r->folded)
      return key;
   memset(&s, 0, sizeof(s));
   memcpy(&s, &key, sizeof(s) < sizeof(key) ? sizeof(s) : sizeof(key));
   s.cull        = 0;
   s.depth_clamp = 1;
   key = 0;
   memcpy(&key, &s, sizeof(s) < sizeof(key) ? sizeof(s) : sizeof(key));
   return key;
}

/* clip_enable for the generic and special programs, which are told what
 * their pipeline has not (vkr_shader_config's folded) */
static int folded_word(const vkr_renderer *r, int rect, int lines)
{
   int word = (r->clip ? VKR_PUSH_CLIP_FAR : 0) | (r->depth_clamp ? 0 : VKR_PUSH_CLIP_BOTH) | (rect ? VKR_PUSH_RECT : 0);
   if (!r->eds && !lines && r->enable[VKR_CAP_CULL])
      word |= r->cull_mode == VKR_CULL_FRONT ? VKR_PUSH_CULL_FRONT : r->cull_mode == VKR_CULL_BACK ? VKR_PUSH_CULL_BACK : 0;
   return word;
}

static VkPipeline build_pipeline_for(vkr_renderer *r, VkShaderModule vs, VkShaderModule fs, uint64_t key,
      const vkr_client_layout *layout);

static VkPipeline build_pipeline(vkr_renderer *r, VkShaderModule vs, VkShaderModule fs, uint64_t key)
{
   return build_pipeline_for(r, vs, fs, key, NULL);
}

/* @layout: a client program's vertices, else the renderer's own */
static VkPipeline build_pipeline_for(vkr_renderer *r, VkShaderModule vs, VkShaderModule fs, uint64_t key,
      const vkr_client_layout *layout)
{
   static const VkCullModeFlags cull[4] = { VK_CULL_MODE_NONE, VK_CULL_MODE_FRONT_BIT, VK_CULL_MODE_BACK_BIT, VK_CULL_MODE_FRONT_AND_BACK };
   static const VkCompareOp cmp[3] = { VK_COMPARE_OP_LESS_OR_EQUAL, VK_COMPARE_OP_LESS, VK_COMPARE_OP_ALWAYS };
   static const VkDynamicState base_dyn[5] = {
      VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS,
      VK_DYNAMIC_STATE_BLEND_CONSTANTS, VK_DYNAMIC_STATE_LINE_WIDTH
   };
   static const VkDynamicState eds_dyn[6] = {
      VK_DYNAMIC_STATE_CULL_MODE_EXT, VK_DYNAMIC_STATE_FRONT_FACE_EXT, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE_EXT,
      VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE_EXT, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP_EXT, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY_EXT
   };
   VkDynamicState dyn[14];
   pipe_state s;
   VkPipelineShaderStageCreateInfo stages[2];
   VkVertexInputBindingDescription vb;
   VkVertexInputAttributeDescription va[VKR_CLIENT_ATTRS];
   VkPipelineVertexInputStateCreateInfo vi;
   VkPipelineInputAssemblyStateCreateInfo ia;
   VkPipelineViewportStateCreateInfo vp;
   VkPipelineRasterizationStateCreateInfo rs;
   VkPipelineMultisampleStateCreateInfo ms;
   VkPipelineDepthStencilStateCreateInfo ds;
   VkPipelineColorBlendAttachmentState cba, both[2];
   VkPipelineColorBlendStateCreateInfo cb;
   VkPipelineDynamicStateCreateInfo dy;
   VkGraphicsPipelineCreateInfo info;
   VkPipeline pipe = VK_NULL_HANDLE;
   const vkr_rp *rp;
   unsigned n = 5;
   unsigned i;

   memcpy(&s, &key, sizeof(s) < sizeof(key) ? sizeof(s) : sizeof(key));
   rp = &r->rps[s.rp];
   memcpy(dyn, base_dyn, sizeof(base_dyn));
   if (r->eds)
   {
      for (i = 0; i < 6; i++)
         dyn[n++] = eds_dyn[i];
   }

   memset(stages, 0, sizeof(stages));
   for (i = 0; i < 2; i++)
   {
      stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      stages[i].pName = "main";
   }
   stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
   stages[0].module = vs;
   stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
   stages[1].module = fs;

   memset(&vi, 0, sizeof(vi));
   memset(va, 0, sizeof(va));
   vb.binding = 0;
   vb.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
   vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
   vi.vertexBindingDescriptionCount = 1;
   vi.pVertexBindingDescriptions = &vb;
   vi.pVertexAttributeDescriptions = va;
   if (layout)
   {
      vb.stride = layout->stride;
      for (i = 0; i < layout->count; i++)
      {
         va[i].location = layout->attrs[i].location;
         va[i].format = (VkFormat)layout->attrs[i].format;
         va[i].offset = layout->attrs[i].offset;
      }
      vi.vertexAttributeDescriptionCount = layout->count;
   }
   else if (s.rect)
   {
      vb.stride = sizeof(vkr_rect_vertex);
      va[0].location = 0; va[0].format = VK_FORMAT_R32G32B32A32_SFLOAT; va[0].offset = offsetof(vkr_rect_vertex, x);
      va[1].location = 1; va[1].format = VK_FORMAT_R32G32_SFLOAT; va[1].offset = offsetof(vkr_rect_vertex, s0);
      va[2].location = 2; va[2].format = VK_FORMAT_R32G32_SFLOAT; va[2].offset = offsetof(vkr_rect_vertex, s1);
      vi.vertexAttributeDescriptionCount = 3;
   }
   else
   {
      vb.stride = sizeof(vkr_tri_vertex);
      va[0].location = 0; va[0].format = VK_FORMAT_R32G32B32A32_SFLOAT; va[0].offset = offsetof(vkr_tri_vertex, x);
      va[1].location = 1; va[1].format = VK_FORMAT_R32G32B32A32_SFLOAT; va[1].offset = offsetof(vkr_tri_vertex, r);
      va[2].location = 2; va[2].format = VK_FORMAT_R32G32_SFLOAT; va[2].offset = offsetof(vkr_tri_vertex, s);
      va[3].location = 3; va[3].format = VK_FORMAT_R8G8B8A8_SNORM; va[3].offset = offsetof(vkr_tri_vertex, modify);
      va[4].location = 4; va[4].format = VK_FORMAT_R32_SFLOAT; va[4].offset = offsetof(vkr_tri_vertex, num_lights);
      vi.vertexAttributeDescriptionCount = 5;
   }

   memset(&ia, 0, sizeof(ia));
   ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
   ia.topology = s.lines ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST
      : (s.strip ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);

   memset(&vp, 0, sizeof(vp));
   vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
   vp.viewportCount = 1;
   vp.scissorCount = 1;

   memset(&rs, 0, sizeof(rs));
   rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
   rs.depthClampEnable = s.depth_clamp ? VK_TRUE : VK_FALSE;
   rs.polygonMode = VK_POLYGON_MODE_FILL;
   rs.cullMode = cull[s.cull];
   rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
   rs.depthBiasEnable = VK_TRUE; /* off is zero: one pipeline less each way */
   rs.lineWidth = 1.f;

   memset(&ms, 0, sizeof(ms));
   ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
   ms.rasterizationSamples = (VkSampleCountFlagBits)rp->samples;

   memset(&ds, 0, sizeof(ds));
   ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
   ds.depthTestEnable = s.depth_test ? VK_TRUE : VK_FALSE;
   ds.depthWriteEnable = s.depth_write ? VK_TRUE : VK_FALSE;
   ds.depthCompareOp = cmp[s.depth_cmp];

   memset(&cba, 0, sizeof(cba));
   cba.blendEnable = s.blend_en ? VK_TRUE : VK_FALSE;
   cba.srcColorBlendFactor = blend_factors[s.src];
   cba.dstColorBlendFactor = blend_factors[s.dst];
   cba.colorBlendOp = VK_BLEND_OP_ADD;
   cba.srcAlphaBlendFactor = blend_factors[s.src_a];
   cba.dstAlphaBlendFactor = blend_factors[s.dst_a];
   cba.alphaBlendOp = VK_BLEND_OP_ADD;
   cba.colorWriteMask = (s.no_rgb ? 0u : (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT))
      | (s.no_alpha ? 0u : VK_COLOR_COMPONENT_A_BIT);

   memset(&cb, 0, sizeof(cb));
   cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
   cb.attachmentCount = rp->color != VK_FORMAT_UNDEFINED ? 1 : 0;
   cb.pAttachments = &cba;
   if (rp->writer)
   {
      /* the name, or by the shader's alpha of one or none the one there */
      both[0] = both[1] = cba;
      both[1].blendEnable = VK_TRUE;
      both[1].srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
      both[1].dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
      both[1].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
      both[1].dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
      both[1].colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
      cb.attachmentCount = 2;
      cb.pAttachments = both;
   }

   memset(&dy, 0, sizeof(dy));
   if (r->eds3)
   {
      dyn[n++] = VK_DYNAMIC_STATE_COLOR_BLEND_ENABLE_EXT;
      dyn[n++] = VK_DYNAMIC_STATE_COLOR_BLEND_EQUATION_EXT;
      dyn[n++] = VK_DYNAMIC_STATE_DEPTH_CLAMP_ENABLE_EXT;
   }
   dy.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
   dy.dynamicStateCount = n;
   dy.pDynamicStates = dyn;

   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
   info.stageCount = 2;
   info.pStages = stages;
   info.pVertexInputState = &vi;
   info.pInputAssemblyState = &ia;
   info.pViewportState = &vp;
   info.pRasterizationState = &rs;
   info.pMultisampleState = &ms;
   info.pDepthStencilState = rp->depth != VK_FORMAT_UNDEFINED ? &ds : NULL;
   info.pColorBlendState = &cb;
   info.pDynamicState = &dy;
   info.layout = r->layout;
   info.renderPass = rp->rp;

   if (F(CreateGraphicsPipelines)(r->device, r->cache, 1, &info, NULL, &pipe) != VK_SUCCESS)
      return VK_NULL_HANDLE;
   return pipe;
}

static VkShaderModule make_module(vkr_renderer *r, const uint32_t *words, unsigned count)
{
   VkShaderModuleCreateInfo info;
   VkShaderModule mod = VK_NULL_HANDLE;
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
   info.codeSize = count * sizeof(uint32_t);
   info.pCode = words;
   if (F(CreateShaderModule)(r->device, &info, NULL, &mod) != VK_SUCCESS)
      return VK_NULL_HANDLE;
   return mod;
}

/* The worker: a combiner's module once, then its pipelines. */
static void pipeline_work(void *user, mpsc_stack_node_t *node)
{
   vkr_renderer *r = (vkr_renderer*)user;
   pipe_job *job = (pipe_job*)node;
   vkr_program *p = job->program;
   VkPipeline pipe = VK_NULL_HANDLE;

   if (!p)
      pipe = build_pipeline(r, job->vs, job->fs, job->key);
   else if (p->is_client)
   {
      if (p->fs == VK_NULL_HANDLE && p->write_fs)
      {
         unsigned count = 0;
         const uint32_t *words = p->write_fs(&r->worker_spv, p->client_key, &count);
         if (words)
            p->fs = make_module(r, words, count);
      }
      if (p->fs != VK_NULL_HANDLE)
         pipe = build_pipeline_for(r, p->client_vs, p->fs, job->key, &p->layout);
   }
   else
   {
      if (p->fs == VK_NULL_HANDLE)
      {
         unsigned count = 0;
         const uint32_t *words = vkr_write_combiner(&r->worker_spv, &r->cfg, &p->desc, 0, &count);
         if (words)
            p->fs = make_module(r, words, count);
      }
      if (p->fs != VK_NULL_HANDLE)
         pipe = build_pipeline(r, r->vs[p->rect ? VKR_VS_RECT : VKR_VS_TRIANGLE], p->fs, job->key);
   }

   /* published in its own entry, the moment it exists */
   job->entry->pipeline = pipe;
   retro_atomic_store_release_int(&job->entry->status, pipe != VK_NULL_HANDLE ? PS_READY : PS_FAILED);
   retro_atomic_fetch_sub_int(&r->job_count, 1);
   mpsc_stack_push(&r->job_free_returned, &job->node);
}

static pipe_job *job_take(vkr_renderer *r)
{
   mpsc_stack_node_t *n = r->job_free;
   if (!n)
      n = mpsc_stack_drain(&r->job_free_returned);
   if (!n)
      return NULL;
   r->job_free = n->next;
   return (pipe_job*)n;
}

static pipe_entry *pipe_lookup(vkr_renderer *r, uint32_t prog, uint64_t key)
{
   uint64_t h = (key ^ ((uint64_t)prog * (((uint64_t)0x9E3779B9u << 32) | 0x7F4A7C15u)));
   unsigned i;
   unsigned at;
   /* (the states of one pass differ in few bits: unmixed they would crowd
    * together, and some find no place) */
   h ^= h >> 29;
   h *= ((uint64_t)0xBF58476Du << 32) | 0x1CE4E5B9u;
   h ^= h >> 32;
   at = (unsigned)h & (MAX_PIPELINES - 1);
   for (i = 0; i < 256; i++)
   {
      pipe_entry *e = &r->pipes[(at + i) & (MAX_PIPELINES - 1)];
      if (!e->used)
      {
         e->used = 1;
         e->prog = prog;
         e->key = key;
         return e;
      }
      if (e->key == key && e->prog == prog)
         return e;
   }
   return NULL; /* a run this long: this state stays on the generic pipeline */
}

/* Hands a pipeline to the worker; a full queue leaves it for next time. */
static int pipe_queue(vkr_renderer *r, pipe_entry *e, vkr_program *p,
      VkShaderModule vs, VkShaderModule fs, uint64_t key)
{
   pipe_job *job = job_take(r);
   if (!job)
      return 0;
   job->entry = e;
   job->program = p;
   job->vs = vs;
   job->fs = fs;
   job->key = key;
   retro_atomic_store_release_int(&e->status, PS_PENDING);
   retro_atomic_fetch_add_int(&r->job_count, 1);
   rdp_worker_push(r->worker, &job->node);
   return 1;
}

static uint32_t special_id(int vs, int fs)
{
   return 0x80000000u | ((uint32_t)vs << 8) | (uint32_t)fs;
}

/* A generic or special pipeline. prewarm built every one the renderer can
 * ask for, so this finds it. Should a state ever be missed, the draw thread
 * still never compiles: the worker builds it for the next frame. */
static bool jobs_done(void *ctx);

static VkPipeline fixed_pipeline(vkr_renderer *r, uint32_t prog, VkShaderModule vs, VkShaderModule fs, uint64_t key)
{
   pipe_entry *e = pipe_lookup(r, prog, key);
   int status = e ? retro_atomic_load_acquire_int(&e->status) : PS_FAILED;

   if (status == PS_READY)
      return e->pipeline;
   if (status == PS_LISTED || (r->listing && status == PS_PENDING))
   {
      if (status == PS_LISTED)
         pipe_queue(r, e, NULL, vs, fs, key);
      rdp_worker_wait(r->worker, jobs_done, r);
      return e->pipeline;
   }
   if (r->strict)
      abort(); /* tools/ci: prewarm no longer covers what the renderer draws */
   if (status == PS_EMPTY)
      pipe_queue(r, e, NULL, vs, fs, key);
   return VK_NULL_HANDLE;
}

static int bind_for_draw(vkr_renderer *r, int rect, int lines, int strip)
{
   vkr_program *p = r->current;
   VkPipeline pipe = VK_NULL_HANDLE;
   vkr_push push;
   uint64_t key;
   int generic = 0;

   if (!p)
      return 0;
   key = state_key(r, rect, lines, strip);

   if (p->is_special)
      pipe = fixed_pipeline(r, special_id(p->vs_kind, p->fs_kind), r->fixed_vs[p->vs_kind], r->special_fs[p->fs_kind],
            fixed_key(r, key));
   else if (p->is_client)
   {
      /* vkr_client_prewarm built every state the client can ask for;
       * should one be missed, the draw is left out and the worker builds
       * it for the next: the draw thread never compiles */
      pipe_entry *e = pipe_lookup(r, p->id, key);
      int status = e ? retro_atomic_load_acquire_int(&e->status) : PS_FAILED;
      /* tools/ci: every draw through the fallback, its own built or not */
      if (r->force_generic && p->fallback)
         status = PS_FAILED;
      if (status != PS_READY && p->fallback && !r->force_generic)
      {
         if (r->strict_own)
            abort(); /* tools/ci: what an earlier session met was not built at load */
         /* its own pipeline, built behind; the fallback draws the same */
         if (status == PS_EMPTY)
            pipe_queue(r, e, p, VK_NULL_HANDLE, VK_NULL_HANDLE, key);
         if (r->wait_client)
         {
            /* tools: each draw through the program's own pipeline */
            rdp_worker_wait(r->worker, jobs_done, r);
            status = retro_atomic_load_acquire_int(&e->status);
         }
      }
      if (status != PS_READY && p->fallback)
      {
         e = pipe_lookup(r, p->fallback->id, key);
         status = e ? retro_atomic_load_acquire_int(&e->status) : PS_FAILED;
      }
      if (status != PS_READY)
      {
         if (r->strict)
            abort(); /* tools/ci: the client's prewarm does not cover what it draws */
         if (status == PS_EMPTY)
            pipe_queue(r, e, p->fallback ? p->fallback : p, VK_NULL_HANDLE, VK_NULL_HANDLE, key);
         return 0;
      }
      pipe = e->pipeline;
      generic = 1; /* its ops are pushed, as the generic shader's are */
   }
   else
   {
      pipe_entry *e = pipe_lookup(r, p->id, key);
      int status = e ? retro_atomic_load_acquire_int(&e->status) : PS_FAILED;
      if (status == PS_READY && !r->force_generic)
         pipe = e->pipeline;
      else
      {
         if (status == PS_EMPTY)
            pipe_queue(r, e, p, VK_NULL_HANDLE, VK_NULL_HANDLE, key);
         pipe = fixed_pipeline(r, 0, r->fixed_vs[rect ? VKR_VS_RECT : VKR_VS_TRIANGLE], r->generic_fs, fixed_key(r, key));
         generic = 1;
      }
   }
   if (pipe == VK_NULL_HANDLE)
      return 0;
   if (pipe != r->bound_pipe)
   {
      F(CmdBindPipeline)(r->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
      r->bound_pipe = pipe;
   }

   if (generic)
   {
      memcpy(push.ops, p->desc.ops, sizeof(push.ops));
      push.flags = p->desc.flags;
      push.clip_enable = r->folded && !p->is_client ? folded_word(r, rect, lines) : r->clip;
      F(CmdPushConstants)(r->cmd, r->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
            0, 72, &push);
      if (p->is_client)
      {
         memcpy(push.special, p->special, sizeof(push.special));
         F(CmdPushConstants)(r->cmd, r->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
               (uint32_t)offsetof(vkr_push, special), sizeof(push.special), push.special);
      }
      r->push_clip_sent = push.clip_enable;
   }
   else if (p->is_special)
   {
      memcpy(push.special, p->special, sizeof(push.special));
      push.clip_enable = r->folded ? folded_word(r, rect, lines) : r->clip;
      F(CmdPushConstants)(r->cmd, r->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
            68, 4, &push.clip_enable);
      F(CmdPushConstants)(r->cmd, r->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
            80, 16, push.special);
      r->push_clip_sent = push.clip_enable;
   }
   else if (r->push_clip_sent != r->clip)
   {
      push.clip_enable = r->clip;
      F(CmdPushConstants)(r->cmd, r->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
            68, 4, &push.clip_enable);
      r->push_clip_sent = r->clip;
   }
   if (!rect)
   {
      /* in clip space: twice the pixels over the viewport's */
      float j[2];
      j[0] = r->viewport.width > 0.f ? 2.f * r->jitter[0] / r->viewport.width : 0.f;
      j[1] = r->viewport.height > 0.f ? 2.f * r->jitter[1] / r->viewport.height : 0.f;
      if (r->draw_fbo == 0)
         j[0] = j[1] = 0.f;
      if (!r->push_jitter_sent || j[0] != r->push_jitter[0] || j[1] != r->push_jitter[1])
      {
         F(CmdPushConstants)(r->cmd, r->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
               (uint32_t)offsetof(vkr_push, jitter), sizeof(j), j);
         r->push_jitter[0] = j[0];
         r->push_jitter[1] = j[1];
         r->push_jitter_sent = 1;
      }
   }
   if (r->pass_writer)
   {
      float w[VKR_PUSH_WRITER_FLOATS];
      vkr_writer_push(w, r->writer_name, r->enable[VKR_CAP_BLEND], (int)r->st.src, (int)r->st.dst, (int)r->st.no_rgb);
      if (!r->push_writer_sent || memcmp(w, r->push_writer, sizeof(w)))
      {
         F(CmdPushConstants)(r->cmd, r->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
               (uint32_t)sizeof(vkr_push), VKR_PUSH_WRITER_BYTES, w);
         memcpy(r->push_writer, w, sizeof(w));
         r->push_writer_sent = 1;
      }
   }
   return 1;
}

static uint32_t image_key(const vkr_renderer *r, unsigned h)
{
   if (!h || h >= MAX_IMAGES)
      return 0;
   return (uint32_t)r->images[h].gen << 16 | h;
}

/* Room for one more set, before a draw begins its pass: with the pool spent,
 * as when a frame goes on without being shown, what is recorded runs, the GPU
 * catches up and it starts over. That ends the pass, and with it what is
 * bound. */
static void descriptors_room(vkr_renderer *r)
{
   vkr_frame *f = r->f;
   uint32_t last;

   if (f->n_sets < r->max_sets)
      return;
   flush(r);
   last = f->last_serial;
   wait_serial(r, last);
   F(ResetDescriptorPool)(r->device, f->dpool, 0);
   f->n_sets = 0;
   f->set_stamp++;
}

static VkDescriptorSet descriptors(vkr_renderer *r)
{
   uint32_t key[VKR_BIND_COUNT];
   uint32_t hash = 2166136261u;
   desc_entry *e = NULL;
   VkDescriptorSetAllocateInfo ai;
   VkDescriptorSet set;
   VkDescriptorImageInfo infos[VKR_BIND_COUNT];
   VkDescriptorBufferInfo ubo;
   VkWriteDescriptorSet writes[VKR_BIND_COUNT];
   unsigned u, i, n = 0;
   vkr_frame *f = r->f;

   for (u = 0; u < VKR_BIND_COUNT; u++)
   {
      key[u] = image_key(r, r->bound[u]);
      if (r->depth_ro && r->bound[u] && r->bound[u] == r->fbos[r->draw_fbo].depth)
         key[u] |= 0x8000; /* the read only layout; handles stay below it */
      hash = (hash ^ key[u]) * 16777619u;
   }
   for (i = 0; i < 16; i++)
   {
      desc_entry *c = &f->desc_cache[(hash + i) & (DESC_CACHE - 1)];
      if (c->stamp != f->set_stamp)
      {
         e = c;
         break;
      }
      if (memcmp(c->key, key, sizeof(key)) == 0)
         return c->set;
   }

   memset(&ai, 0, sizeof(ai));
   ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
   ai.descriptorPool = f->dpool;
   ai.descriptorSetCount = 1;
   ai.pSetLayouts = &r->set_layout;
   if (F(AllocateDescriptorSets)(r->device, &ai, &set) != VK_SUCCESS)
      return VK_NULL_HANDLE;
   f->n_sets++;

   ubo.buffer = f->ring;
   ubo.offset = 0;
   ubo.range = sizeof(CombinerValues);
   memset(writes, 0, sizeof(writes));
   writes[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
   writes[n].dstSet = set;
   writes[n].dstBinding = VKR_BIND_VALUES;
   writes[n].descriptorCount = 1;
   writes[n].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
   writes[n].pBufferInfo = &ubo;
   n++;

   for (u = VKR_BIND_TEX0; u < VKR_BIND_COUNT; u++)
   {
      unsigned h = r->bound[u];
      const vkr_image *im;
      int storage = u == VKR_BIND_DEPTH_Z || u == VKR_BIND_DEPTH_DZ;
      if (storage && !r->cfg.n64_depth_compare)
         continue;
      if (u == VKR_BIND_MS0 || u == VKR_BIND_MS1)
      {
         if (r->cfg.msaa == 0)
            continue;
         if (!h || r->images[h].samples <= 1 || r->images[h].image == VK_NULL_HANDLE)
            h = r->dummy_ms;
      }
      else if (u == VKR_BIND_ZLUT || u == VKR_BIND_TLUT)
      {
         if (!h || r->images[h].image == VK_NULL_HANDLE)
            h = r->dummy_uint;
      }
      else if (storage)
      {
         if (!h || r->images[h].image == VK_NULL_HANDLE)
            h = r->dummy_storage;
      }
      else if (u == VKR_BIND_DEPTH)
      {
         if (!h || r->images[h].image == VK_NULL_HANDLE)
            h = r->dummy_depth;
      }
      else
      {
         if (!h || r->images[h].image == VK_NULL_HANDLE)
            h = r->dummy_color;
      }
      im = &r->images[h];
      infos[u].sampler = im->sampler != VK_NULL_HANDLE ? im->sampler : r->samplers[0].s;
      infos[u].imageView = im->view;
      infos[u].imageLayout = storage || storage_bound(r, h) ? VK_IMAGE_LAYOUT_GENERAL
            : (key[u] & 0x8000) ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      writes[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[n].dstSet = set;
      writes[n].dstBinding = u;
      writes[n].descriptorCount = 1;
      writes[n].descriptorType = storage ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      writes[n].pImageInfo = &infos[u];
      n++;
   }
   F(UpdateDescriptorSets)(r->device, n, writes, 0, NULL);

   if (e)
   {
      memcpy(e->key, key, sizeof(key));
      e->set = set;
      e->stamp = f->set_stamp;
   }
   return set;
}

static int draw_begin(vkr_renderer *r, int rect, int lines, int strip)
{
   VkDescriptorSet set;
   VkBuffer ring;
   VkDeviceSize stride, base;

   frame_begin(r);
   if (!r->current)
      return 0;
   /* both faces culled: no triangle is drawn, and no pipeline is there for it */
   if (!lines && r->enable[VKR_CAP_CULL] && r->cull_mode == VKR_CULL_BOTH)
      return 0;

   descriptors_room(r);
   want_depth_ro(r, samples_depth_attachment(r));
   prepare_textures(r);
   if (!begin_pass(r))
      return 0;

   storage_barrier(r, 1);
   if (r->cfg.n64_depth_compare)
      r->storage_written = 1;

   if (r->dirty)
      flush_dynamic(r);
   if (!bind_for_draw(r, rect, lines, strip))
      return 0;

   set = descriptors(r);
   if (set == VK_NULL_HANDLE)
      return 0;
   if (set != r->bound_set || r->values_offset != r->bound_set_offset)
   {
      uint32_t off = r->values_offset;
      F(CmdBindDescriptorSets)(r->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r->layout, 0, 1, &set, 1, &off);
      r->bound_set = set;
      r->bound_set_offset = off;
   }
   /* the ring stays bound: a draw starts at its vertices' place in it,
    * when they fall on the stride, else the ring is bound where they are */
   stride = r->current->is_client ? r->current->layout.stride
      : (VkDeviceSize)(rect ? sizeof(vkr_rect_vertex) : sizeof(vkr_tri_vertex));
   base = stride && r->vb_offset % stride == 0 ? 0 : r->vb_offset;
   if (!r->vb_valid || r->vb_base != base)
   {
      ring = r->f->ring;
      F(CmdBindVertexBuffers)(r->cmd, 0, 1, &ring, &base);
      r->vb_base = base;
      r->vb_valid = 1;
   }
   r->first_vertex = stride ? (uint32_t)((r->vb_offset - base) / stride) : 0;
   if (!r->ib_valid)
   {
      F(CmdBindIndexBuffer)(r->cmd, r->f->ring, 0, VK_INDEX_TYPE_UINT16);
      r->ib_valid = 1;
   }
   r->first_index = (uint32_t)(r->ib_offset / sizeof(uint16_t));
   return 1;
}

vkr_tri_vertex *vkr_tri_reserve(vkr_renderer *r, unsigned count)
{
   VkDeviceSize offset;
   /* on the stride: the draw finds them in the ring as bound */
   vkr_tri_vertex *v = (vkr_tri_vertex*)ring_reserve(r, count * sizeof(vkr_tri_vertex), sizeof(vkr_tri_vertex), &offset);
   r->vb_offset = offset;
   return v;
}

void *vkr_vertex_reserve(vkr_renderer *r, unsigned count, size_t stride)
{
   VkDeviceSize offset;
   /* on the stride, which keeps the floats aligned too, as the draw finds
    * them in the ring as bound */
   const size_t align = stride && stride % sizeof(float) == 0 ? stride : sizeof(float);
   void *v = ring_reserve(r, (VkDeviceSize)count * stride, align, &offset);
   r->vb_offset = offset;
   return v;
}

void *vkr_vertex_open(vkr_renderer *r, unsigned count, size_t stride)
{
   void *v = vkr_vertex_reserve(r, count, stride);
   r->open_at = r->vb_offset;
   r->open_end = r->vb_offset + (VkDeviceSize)count * stride;
   r->open_frame = r->f;
   return v;
}

void vkr_vertex_close(vkr_renderer *r, size_t used)
{
   /* the rest given back while nothing was reserved after it */
   if (r->open_frame == r->f && r->f->ring_at == r->open_end && used <= r->open_end - r->open_at)
      r->f->ring_at = r->open_at + used;
   r->open_frame = NULL;
}

vkr_rect_vertex *vkr_rect_reserve(vkr_renderer *r, unsigned count)
{
   VkDeviceSize offset;
   vkr_rect_vertex *v = (vkr_rect_vertex*)ring_reserve(r, count * sizeof(vkr_rect_vertex), sizeof(vkr_rect_vertex), &offset);
   r->vb_offset = offset;
   return v;
}

uint16_t *vkr_index_reserve(vkr_renderer *r, unsigned count)
{
   VkDeviceSize offset;
   uint16_t *i = (uint16_t*)ring_reserve(r, count * sizeof(uint16_t), 2, &offset);
   r->ib_offset = offset;
   return i;
}

static void set_topology(vkr_renderer *r, int topology)
{
   VkPrimitiveTopology t = topology == VKR_TOPO_STRIP ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP
      : (topology == VKR_TOPO_LINES ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
   if (r->eds && r->topology != (int)t)
   {
      F(CmdSetPrimitiveTopologyEXT)(r->cmd, t);
      r->topology = (int)t;
   }
}

/* Where a pipeline has its topology in it, a strip is drawn as the list of
 * its triangles, each with the corner first that it has in the strip: the
 * same pixels, and no pipeline of its own to be there. Returns the indices
 * written, 0 with no room for them. */
static unsigned strip_to_list(vkr_renderer *r, unsigned vertices, unsigned indices)
{
   const unsigned n = indices ? indices : vertices;
   const uint16_t *from = indices ? (const uint16_t*)((const uint8_t*)r->f->ring_map + r->ib_offset) : NULL;
   uint16_t *to;
   unsigned t, k;
   if (n < 3 || !(to = vkr_index_reserve(r, 3 * (n - 2))))
      return 0;
   for (t = 0; t + 2 < n; t++)
      for (k = 0; k < 3; k++)
      {
         const unsigned at = t + (t & 1 && k ? 3 - k : k);
         *to++ = from ? from[at] : (uint16_t)at;
      }
   return 3 * (n - 2);
}

void vkr_draw_tris(vkr_renderer *r, int topology, unsigned vertices, unsigned indices)
{
   if (!r->eds && topology == VKR_TOPO_STRIP)
   {
      if (!(indices = strip_to_list(r, vertices, indices)))
         return;
      topology = VKR_TOPO_TRIANGLES;
   }
   if (!draw_begin(r, 0, topology == VKR_TOPO_LINES, topology == VKR_TOPO_STRIP))
      return;
   set_topology(r, topology);
   if (indices)
      F(CmdDrawIndexed)(r->cmd, indices, 1, r->first_index, (int32_t)r->first_vertex, 0);
   else
      F(CmdDraw)(r->cmd, vertices, 1, r->first_vertex, 0);
}

void vkr_jitter(vkr_renderer *r, float x, float y)
{
   r->jitter[0] = x;
   r->jitter[1] = y;
}

void vkr_writer(vkr_renderer *r, unsigned name)
{
   r->writer_name = name;
}

static void prewarm_writers(vkr_renderer *r);

int vkr_writers(vkr_renderer *r, int on)
{
   unsigned f;
   on = on && r->cfg.writers && r->up_writer_ready;
   if (r->writers == on)
      return on;
   end_pass(r);
   if (on && !r->writers_made)
      prewarm_writers(r);
   r->writers = on;
   r->writer_name = 0;
   /* the framebuffers are others */
   for (f = 1; f < MAX_FBOS; f++)
      if (r->fbos[f].live)
         fbo_reset(r, &r->fbos[f]);
   r->dirty = D_ALL;
   r->bound_pipe = VK_NULL_HANDLE;
   return on;
}

void vkr_get_viewport(const vkr_renderer *r, float *xywh)
{
   xywh[0] = r->viewport.x;
   xywh[1] = r->viewport.y;
   xywh[2] = r->viewport.width;
   xywh[3] = r->viewport.height;
}

unsigned vkr_draw_fbo(const vkr_renderer *r)
{
   return r->draw_fbo;
}

unsigned vkr_draw_state(const vkr_renderer *r, int *cull)
{
   unsigned state = 0;
   if (r->enable[VKR_CAP_DEPTH_TEST])
   {
      if (r->depth_cmp != VKR_CMP_ALWAYS)
         state |= 1;
      if (r->depth_write_on)
         state |= 2;
   }
   if (r->enable[VKR_CAP_BLEND])
      state |= 4;
   *cull = r->enable[VKR_CAP_CULL] ? r->cull_mode : VKR_CULL_NONE;
   return state;
}

void vkr_draw_rects(vkr_renderer *r, int topology, unsigned vertices)
{
   unsigned indices = 0;
   if (!r->eds && topology == VKR_TOPO_STRIP)
   {
      if (!(indices = strip_to_list(r, vertices, 0)))
         return;
      topology = VKR_TOPO_TRIANGLES;
   }
   if (!draw_begin(r, 1, 0, topology == VKR_TOPO_STRIP))
      return;
   set_topology(r, topology);
   if (indices)
      F(CmdDrawIndexed)(r->cmd, indices, 1, r->first_index, (int32_t)r->first_vertex, 0);
   else
      F(CmdDraw)(r->cmd, vertices, 1, r->first_vertex, 0);
}

void vkr_draw_line(vkr_renderer *r, unsigned vertices, float width)
{
   if (!draw_begin(r, 0, 1, 0))
      return;
   if (r->line_width != width)
   {
      r->line_width = width;
      F(CmdSetLineWidth)(r->cmd, width);
   }
   set_topology(r, VKR_TOPO_LINES);
   F(CmdDraw)(r->cmd, vertices, 1, r->first_vertex, 0);
}

/* ---- state setters ---- */
void vkr_enable(vkr_renderer *r, int cap, int on)
{
   if (r->enable[cap] == on)
      return;
   r->enable[cap] = on;
   if (cap == VKR_CAP_SCISSOR)
      r->dirty |= D_SCISSOR;
   else if (cap == VKR_CAP_CULL || cap == VKR_CAP_DEPTH_TEST)
      r->dirty |= D_EDS;
   else if (cap == VKR_CAP_POLY_OFFSET)
      r->dirty |= D_BIAS;
   else if (cap == VKR_CAP_BLEND)
      r->dirty |= D_EDS3;
}

int vkr_is_enabled(const vkr_renderer *r, int cap) { return r->enable[cap]; }

void vkr_set_clamp(vkr_renderer *r, int depth_clamp, int clip)
{
   r->depth_clamp = depth_clamp;
   r->dirty |= D_EDS3;
   r->clip = clip;
}

void vkr_cull(vkr_renderer *r, int mode)
{
   if (r->cull_mode != mode)
   {
      r->cull_mode = mode;
      r->dirty |= D_EDS;
   }
}

void vkr_depth_write(vkr_renderer *r, int on)
{
   if (r->depth_write_on != on)
   {
      r->depth_write_on = on;
      r->dirty |= D_EDS;
   }
}

void vkr_depth_compare(vkr_renderer *r, int cmp)
{
   if (r->depth_cmp != cmp)
   {
      r->depth_cmp = cmp;
      r->dirty |= D_EDS;
   }
}

void vkr_viewport(vkr_renderer *r, int x, int y, int w, int h)
{
   int was_empty = r->viewport.width <= 0.f || r->viewport.height <= 0.f;
   if (r->viewport.x == (float)x && r->viewport.y == (float)y
         && r->viewport.width == (float)w && r->viewport.height == (float)h)
      return;
   r->viewport.x = (float)x;
   r->viewport.y = (float)y;
   r->viewport.width = (float)w;
   r->viewport.height = (float)h;
   r->viewport.minDepth = 0.f;
   r->viewport.maxDepth = 1.f;
   r->dirty |= D_VIEWPORT;
   /* an empty viewport draws nothing through the scissor */
   if (was_empty != (w <= 0 || h <= 0))
      r->dirty |= D_SCISSOR;
}

void vkr_scissor(vkr_renderer *r, int x, int y, int w, int h)
{
   if (r->scissor.offset.x == x && r->scissor.offset.y == y
         && r->scissor.extent.width == (uint32_t)(w < 0 ? 0 : w)
         && r->scissor.extent.height == (uint32_t)(h < 0 ? 0 : h))
      return;
   r->scissor.offset.x = x;
   r->scissor.offset.y = y;
   r->scissor.extent.width = (uint32_t)(w < 0 ? 0 : w);
   r->scissor.extent.height = (uint32_t)(h < 0 ? 0 : h);
   r->dirty |= D_SCISSOR;
}

void vkr_blend(vkr_renderer *r, int src, int dst, int src_a, int dst_a)
{
   r->st.src = (unsigned)src;
   r->st.dst = (unsigned)dst;
   r->dirty |= D_EDS3;
   r->st.src_a = (unsigned)src_a;
   r->st.dst_a = (unsigned)dst_a;
}

void vkr_color_mask(vkr_renderer *r, int rgb, int alpha)
{
   r->st.no_rgb = rgb ? 0 : 1;
   r->st.no_alpha = alpha ? 0 : 1;
}

void vkr_blend_color(vkr_renderer *r, float cr, float g, float b, float a)
{
   r->blend_color[0] = cr;
   r->blend_color[1] = g;
   r->blend_color[2] = b;
   r->blend_color[3] = a;
   r->dirty |= D_BLEND;
}

void vkr_polygon_offset(vkr_renderer *r, float factor, float units)
{
   r->bias_factor = factor;
   r->bias_units = units;
   r->dirty |= D_BIAS;
}

static void clear_attachment(vkr_renderer *r, VkImageAspectFlags aspect, const VkClearValue *v, unsigned w, unsigned h)
{
   VkClearAttachment a[2];
   VkClearRect rect;
   memset(a, 0, sizeof(a));
   memset(&rect, 0, sizeof(rect));
   a[0].aspectMask = aspect;
   a[0].clearValue = *v;
   /* (nobody wrote what is cleared) */
   a[1].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   a[1].colorAttachment = 1;
   rect.rect.extent.width = w;
   rect.rect.extent.height = h;
   rect.layerCount = 1;
   F(CmdClearAttachments)(r->cmd, r->pass_writer && aspect == VK_IMAGE_ASPECT_COLOR_BIT ? 2 : 1, a, 1, &rect);
}

static void target_size(vkr_renderer *r, unsigned *w, unsigned *h)
{
   if (r->draw_fbo)
   {
      *w = r->fbos[r->draw_fbo].w;
      *h = r->fbos[r->draw_fbo].h;
   }
   else
   {
      *w = r->f->win_w;
      *h = r->f->win_h;
   }
}

void vkr_clear_color(vkr_renderer *r, float cr, float g, float b, float a)
{
   VkClearValue v;
   unsigned w, h;
   frame_begin(r);
   if (r->draw_fbo && !r->fbos[r->draw_fbo].color)
      return;
   if (r->draw_fbo)
   {
      /* N64 depth compare's depth images: storage, cleared outside a pass */
      vkr_image *c = &r->images[r->fbos[r->draw_fbo].color];
      if (c->image == VK_NULL_HANDLE)
         return;
      if (!color_attachable(c->fmt))
      {
         VkClearColorValue cv;
         VkImageSubresourceRange range;
         cv.float32[0] = cr;
         cv.float32[1] = g;
         cv.float32[2] = b;
         cv.float32[3] = a;
         memset(&range, 0, sizeof(range));
         range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
         range.levelCount = VK_REMAINING_MIP_LEVELS;
         range.layerCount = 1;
         ensure_layout(r, c, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
         F(CmdClearColorImage)(r->cmd, c->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &range);
         c->used_serial = r->serial;
         return;
      }
   }
   want_depth_ro(r, r->pass_open ? r->pass_depth_ro : 0);
   if (!begin_pass(r))
      return;
   v.color.float32[0] = cr;
   v.color.float32[1] = g;
   v.color.float32[2] = b;
   v.color.float32[3] = a;
   target_size(r, &w, &h);
   clear_attachment(r, VK_IMAGE_ASPECT_COLOR_BIT, &v, w, h);
}

void vkr_clear_depth(vkr_renderer *r, float depth)
{
   VkClearValue v;
   unsigned w, h;
   frame_begin(r);
   if (!r->draw_fbo || !r->fbos[r->draw_fbo].depth)
      return;
   want_depth_ro(r, 0);
   if (!begin_pass(r))
      return;
   v.depthStencil.depth = depth;
   v.depthStencil.stencil = 0;
   target_size(r, &w, &h);
   clear_attachment(r, VK_IMAGE_ASPECT_DEPTH_BIT, &v, w, h);
}

/* As glClear: inside the scissor while it is on, and only what the colour
 * mask writes. */
void vkr_clear_masked(vkr_renderer *r, const float *rgba, int depth, float z)
{
   VkClearAttachment a[3];
   VkClearRect rect;
   unsigned w, h, n = 0;
   int x0 = 0, y0 = 0, x1, y1;

   frame_begin(r);
   if (!r->draw_fbo)
      return;
   if (!rgba || (r->st.no_rgb && r->st.no_alpha) || !r->fbos[r->draw_fbo].color)
      rgba = NULL;
   if (!r->fbos[r->draw_fbo].depth)
      depth = 0;
   if (!rgba && !depth)
      return;
   want_depth_ro(r, 0);
   if (!begin_pass(r))
      return;
   target_size(r, &w, &h);
   x1 = (int)w;
   y1 = (int)h;
   if (r->enable[VKR_CAP_SCISSOR])
   {
      if (r->scissor.offset.x > x0) x0 = r->scissor.offset.x;
      if (r->scissor.offset.y > y0) y0 = r->scissor.offset.y;
      if (r->scissor.offset.x + (int)r->scissor.extent.width < x1) x1 = r->scissor.offset.x + (int)r->scissor.extent.width;
      if (r->scissor.offset.y + (int)r->scissor.extent.height < y1) y1 = r->scissor.offset.y + (int)r->scissor.extent.height;
   }
   if (x1 <= x0 || y1 <= y0)
      return;
   memset(a, 0, sizeof(a));
   memset(&rect, 0, sizeof(rect));
   if (rgba)
   {
      if (r->st.no_rgb || r->st.no_alpha)
      {
         /* a partly masked colour: a clear attachment writes it all */
         rgba = NULL;
         if (!depth)
            return;
      }
      else
      {
         a[n].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
         a[n].clearValue.color.float32[0] = rgba[0];
         a[n].clearValue.color.float32[1] = rgba[1];
         a[n].clearValue.color.float32[2] = rgba[2];
         a[n].clearValue.color.float32[3] = rgba[3];
         n++;
         if (r->pass_writer)
         {
            a[n].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            a[n].colorAttachment = 1;
            n++;
         }
      }
   }
   if (depth)
   {
      a[n].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
      a[n].clearValue.depthStencil.depth = z;
      n++;
   }
   rect.rect.offset.x = x0;
   rect.rect.offset.y = y0;
   rect.rect.extent.width = (uint32_t)(x1 - x0);
   rect.rect.extent.height = (uint32_t)(y1 - y0);
   rect.layerCount = 1;
   F(CmdClearAttachments)(r->cmd, n, a, 1, &rect);
}

/* ---- blit ---- */

static int resolve_depth(vkr_renderer *r, vkr_image *src, vkr_image *dst);

/* GL clips the source rectangle, scaling the destination with it. */
static void blit_clip_axis(int size, int *s0, int *s1, int *d0, int *d1)
{
   int sa = *s0, sb = *s1, da = *d0, db = *d1;
   int lo = sa < sb ? sa : sb, hi = sa < sb ? sb : sa;
   float scale;
   int len = hi - lo;

   if (lo >= 0 && hi <= size)
      return;
   scale = len ? (float)(db - da) / (float)(sb - sa) : 0.f;
   if (lo < 0)
      lo = 0;
   if (hi > size)
      hi = size;
   if (sa < sb)
   {
      *d0 = da + (int)((float)(lo - sa) * scale);
      *d1 = da + (int)((float)(hi - sa) * scale);
      *s0 = lo;
      *s1 = hi;
   }
   else
   {
      *d0 = da + (int)((float)(hi - sa) * scale);
      *d1 = da + (int)((float)(lo - sa) * scale);
      *s0 = hi;
      *s1 = lo;
   }
}

static void blit_clip(unsigned w, unsigned h, int *sx0, int *sy0, int *sx1, int *sy1,
      int *dx0, int *dy0, int *dx1, int *dy1)
{
   blit_clip_axis((int)w, sx0, sx1, dx0, dx1);
   blit_clip_axis((int)h, sy0, sy1, dy0, dy1);
}

/* A copy's destination. Already one, it waits for the copy, upload or
 * clear that wrote it last: GL runs them one after the other. */
static void transfer_dst(vkr_renderer *r, vkr_image *i)
{
   if (i->layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)
      image_barrier(r, r->cmd, i->image, aspect_of(i), i->layout, i->layout);
   else
      ensure_layout(r, i, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
}

int vkr_blit(vkr_renderer *r, unsigned read, unsigned draw,
      int sx0, int sy0, int sx1, int sy1, int dx0, int dy0, int dx1, int dy1,
      int color, int depth, int linear)
{
   vkr_image *src, *dst;
   vkr_image dst_window;
   int window = draw == 0;
   VkImageBlit b;
   VkImageResolve rv;

   frame_begin(r);
   end_pass(r);

   if (color)
   {
      if (!read || !r->fbos[read].color)
         return 0;
      src = &r->images[r->fbos[read].color];
      if (src->image == VK_NULL_HANDLE)
         return 0;
      blit_clip(src->w, src->h, &sx0, &sy0, &sx1, &sy1, &dx0, &dy0, &dx1, &dy1);
      if (window)
      {
         if (!window_image(r, r->f))
            return 0;
         memset(&dst_window, 0, sizeof(dst_window));
         dst_window.image = r->f->win_image;
         dst_window.layout = r->f->win_layout;
         dst_window.w = (uint16_t)r->f->win_w;
         dst_window.h = (uint16_t)r->f->win_h;
         dst_window.samples = 1;
         dst = &dst_window;
         /* GL's window is bottom-up, this one is top-down */
         dy0 = dst_window.h - dy0;
         dy1 = dst_window.h - dy1;
      }
      else
      {
         if (!r->fbos[draw].color)
            return 0;
         dst = &r->images[r->fbos[draw].color];
      }
      if (src->image == VK_NULL_HANDLE || dst->image == VK_NULL_HANDLE)
         return 0;
      ensure_layout(r, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
      src->used_serial = r->serial;
      transfer_dst(r, dst);
      dst->used_serial = r->serial;
      if (window)
         r->f->win_layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;

      if (src->samples > 1)
      {
         memset(&rv, 0, sizeof(rv));
         rv.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
         rv.srcSubresource.layerCount = 1;
         rv.dstSubresource = rv.srcSubresource;
         rv.srcOffset.x = sx0 < sx1 ? sx0 : sx1;
         rv.srcOffset.y = sy0 < sy1 ? sy0 : sy1;
         rv.dstOffset.x = dx0 < dx1 ? dx0 : dx1;
         rv.dstOffset.y = dy0 < dy1 ? dy0 : dy1;
         rv.extent.width = (uint32_t)abs(sx1 - sx0);
         rv.extent.height = (uint32_t)abs(sy1 - sy0);
         rv.extent.depth = 1;
         F(CmdResolveImage)(r->cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst->image,
               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rv);
      }
      else
      {
         memset(&b, 0, sizeof(b));
         b.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
         b.srcSubresource.layerCount = 1;
         b.dstSubresource = b.srcSubresource;
         b.srcOffsets[0].x = sx0; b.srcOffsets[0].y = sy0; b.srcOffsets[1].x = sx1; b.srcOffsets[1].y = sy1;
         b.srcOffsets[1].z = 1;
         b.dstOffsets[0].x = dx0; b.dstOffsets[0].y = dy0; b.dstOffsets[1].x = dx1; b.dstOffsets[1].y = dy1;
         b.dstOffsets[1].z = 1;
         F(CmdBlitImage)(r->cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst->image,
               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
      }
   }

   if (depth)
   {
      if (!read || !draw || !r->fbos[read].depth || !r->fbos[draw].depth)
         return color;
      src = &r->images[r->fbos[read].depth];
      dst = &r->images[r->fbos[draw].depth];
      if (src->image == VK_NULL_HANDLE || dst->image == VK_NULL_HANDLE)
         return color;
      if (src->samples > 1)
      {
         /* no blit takes a multisampled image: a whole, unscaled resolve */
         if (dst->samples == 1)
            resolve_depth(r, src, dst);
         return 1;
      }
      blit_clip(src->w, src->h, &sx0, &sy0, &sx1, &sy1, &dx0, &dy0, &dx1, &dy1);
      ensure_layout(r, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
      transfer_dst(r, dst);
      src->used_serial = r->serial;
      dst->used_serial = r->serial;
      memset(&b, 0, sizeof(b));
      b.srcSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
      b.srcSubresource.layerCount = 1;
      b.dstSubresource = b.srcSubresource;
      b.srcOffsets[0].x = sx0; b.srcOffsets[0].y = sy0; b.srcOffsets[1].x = sx1; b.srcOffsets[1].y = sy1;
      b.srcOffsets[1].z = 1;
      b.dstOffsets[0].x = dx0; b.dstOffsets[0].y = dy0; b.dstOffsets[1].x = dx1; b.dstOffsets[1].y = dy1;
      b.dstOffsets[1].z = 1;
      F(CmdBlitImage)(r->cmd, src->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst->image,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
   }
   return 1;
}

/* ---- readback ---- */
vkr_readback *vkr_readback_new(vkr_renderer *r, size_t bytes)
{
   vkr_readback *rb = (vkr_readback*)calloc(1, sizeof(*rb));
   VkBufferCreateInfo info;
   VkMemoryRequirements req;
   VkMemoryAllocateInfo ma;
   int type;

   if (!rb)
      return NULL;
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   info.size = bytes;
   info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
   if (F(CreateBuffer)(r->device, &info, NULL, &rb->buffer) != VK_SUCCESS)
   {
      free(rb);
      return NULL;
   }
   F(GetBufferMemoryRequirements)(r->device, rb->buffer, &req);
   type = find_memory_type(r, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
   if (type < 0)
      type = find_memory_type(r, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   memset(&ma, 0, sizeof(ma));
   ma.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   ma.allocationSize = req.size;
   ma.memoryTypeIndex = (uint32_t)type;
   if (type < 0
         || F(AllocateMemory)(r->device, &ma, NULL, &rb->mem) != VK_SUCCESS
         || F(BindBufferMemory)(r->device, rb->buffer, rb->mem, 0) != VK_SUCCESS
         || F(MapMemory)(r->device, rb->mem, 0, VK_WHOLE_SIZE, 0, &rb->map) != VK_SUCCESS)
   {
      /* no memory for it: there is none, and what would be read through
       * it is not (the callers take NULL for no pixels) */
      F(DestroyBuffer)(r->device, rb->buffer, NULL);
      if (rb->mem != VK_NULL_HANDLE)
         F(FreeMemory)(r->device, rb->mem, NULL);
      free(rb);
      return NULL;
   }
   rb->bytes = bytes;
   return rb;
}

void vkr_readback_delete(vkr_renderer *r, vkr_readback *rb)
{
   if (!rb)
      return;
   trash(r, G_BUFFER, (uint64_t)(uintptr_t)rb->buffer, NULL);
   trash(r, G_MEMORY, (uint64_t)(uintptr_t)rb->mem, NULL);
   free(rb);
}

static void readback_copy(vkr_renderer *r, vkr_readback *rb, vkr_image *i, int x, int y, unsigned w, unsigned h)
{
   VkBufferImageCopy c;
   frame_begin(r);
   end_pass(r);
   ensure_layout(r, i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
   i->used_serial = r->serial;
   memset(&c, 0, sizeof(c));
   c.imageSubresource.aspectMask = aspect_of(i);
   c.imageSubresource.layerCount = 1;
   c.imageOffset.x = x;
   c.imageOffset.y = y;
   c.imageExtent.width = w;
   c.imageExtent.height = h;
   c.imageExtent.depth = 1;
   F(CmdCopyImageToBuffer)(r->cmd, i->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb->buffer, 1, &c);
   rb->serial = r->serial;
}

void vkr_readback_tex(vkr_renderer *r, vkr_readback *rb, unsigned tex, int x, int y, unsigned w, unsigned hgt)
{
   vkr_image *i;
   if (!rb || !tex || tex >= MAX_IMAGES)
      return;
   i = &r->images[tex];
   if (i->image == VK_NULL_HANDLE)
      return;
   readback_copy(r, rb, i, x, y, w, hgt);
}

void vkr_readback_fbo(vkr_renderer *r, vkr_readback *rb, int x, int y, unsigned w, unsigned hgt, int depth)
{
   vkr_fbo *o = &r->fbos[r->read_fbo];
   unsigned t = depth ? o->depth : o->color;
   vkr_readback_tex(r, rb, t, x, y, w, hgt);
}

int vkr_readback_ready(vkr_renderer *r, vkr_readback *rb, int wait)
{
   unsigned i;
   if (!rb || !rb->serial)
      return 1;
   if (rb->serial == r->serial && r->frame_open)
   {
      /* still being recorded: a wait is a real CPU reader, so it goes now */
      if (!wait)
         return 0;
      flush(r);
   }
   i = rb->serial % MAX_SUBMITS;
   if (r->fence_serial[i] != rb->serial)
      return 1;
   if (wait)
   {
      F(WaitForFences)(r->device, 1, &r->fences[i], VK_TRUE, ~(uint64_t)0);
      return 1;
   }
   return F(GetFenceStatus)(r->device, r->fences[i]) == VK_SUCCESS;
}

const void *vkr_readback_data(vkr_readback *rb)
{
   return rb ? rb->map : NULL;
}

/* ---- programs ---- */
static bool jobs_done(void *ctx)
{
   vkr_renderer *r = (vkr_renderer*)ctx;
   return retro_atomic_load_acquire_int(&r->job_count) == 0;
}

static vkr_program *program_new(vkr_renderer *r)
{
   vkr_program *p;
   if (r->n_programs < MAX_PROGRAMS)
      p = &r->programs[r->n_programs++];
   else
      p = (vkr_program*)calloc(1, sizeof(*p));
   if (!p)
      return NULL;
   memset(p, 0, sizeof(*p));
   p->r = r;
   p->id = ++r->next_program;
   return p;
}

vkr_program *vkr_combiner_new(vkr_renderer *r, const vkr_combiner_desc *desc, int rect)
{
   vkr_program *p = program_new(r);
   if (!p)
      return NULL;
   p->desc = *desc;
   p->rect = rect;
   return p;
}

vkr_program *vkr_special_new(vkr_renderer *r, int vs_kind, int fs_kind)
{
   vkr_program *p = program_new(r);
   if (!p)
      return NULL;
   p->is_special = 1;
   p->vs_kind = vs_kind;
   p->fs_kind = fs_kind;
   return p;
}

vkr_program *vkr_client_new(vkr_renderer *r, const vkr_client_desc *desc)
{
   vkr_program *p;
   if (desc->layout.count > VKR_CLIENT_ATTRS)
      return NULL;
   p = program_new(r);
   if (!p)
      return NULL;
   p->is_client = 1;
   p->layout = desc->layout;
   p->fallback = desc->fallback;
   if (desc->fallback && !desc->vs)
      p->client_vs = desc->fallback->client_vs; /* its vertex shader is the fallback's */
   else
   {
      p->client_vs = make_module(r, desc->vs, desc->vs_words);
      p->owns_vs = 1;
   }
   if (desc->fs)
      p->fs = make_module(r, desc->fs, desc->fs_words);
   else
   {
      /* written by the worker with its first pipeline */
      p->write_fs = desc->write_fs;
      memcpy(p->client_key, desc->key, sizeof(p->client_key));
   }
   if (p->client_vs == VK_NULL_HANDLE || (p->fs == VK_NULL_HANDLE && !p->write_fs))
   {
      vkr_program_delete(r, p);
      return NULL;
   }
   return p;
}

/* The pipeline of the state set now, given to the worker; where the
 * queue is full, waited for room when @wait, left out where not (0) */
static int client_prewarm(vkr_renderer *r, vkr_program *p, int wait)
{
   const vkr_fbo *o = &r->fbos[r->draw_fbo];
   const vkr_image *c = o->color ? &r->images[o->color] : NULL;
   const vkr_image *d = o->depth ? &r->images[o->depth] : NULL;
   pipe_entry *e;
   uint64_t key;
   int rp;

   if (!r->draw_fbo || (!c && !d))
      return 1;
   rp = get_render_pass(r, c ? c->format : VK_FORMAT_UNDEFINED, d ? d->format : VK_FORMAT_UNDEFINED,
         c ? c->samples : d->samples);
   if (rp < 0)
      return 1;
   r->st.rp = (unsigned)rp;
   key = state_key(r, 0, 0, 0);
   e = pipe_lookup(r, p->id, key);
   if (!e || retro_atomic_load_acquire_int(&e->status) != PS_EMPTY)
      return 1;
   while (!pipe_queue(r, e, p, VK_NULL_HANDLE, VK_NULL_HANDLE, key))
   {
      if (!wait)
         return 0;
      rdp_worker_wait(r->worker, jobs_done, r);
   }
   return 1;
}

void vkr_client_prewarm(vkr_renderer *r, vkr_program *p)
{
   client_prewarm(r, p, 1);
}

int vkr_client_prewarm_ahead(vkr_renderer *r, vkr_program *p)
{
   return client_prewarm(r, p, 0);
}

void vkr_client_prewarm_ahead_wait_for_test(vkr_renderer *r)
{
   if (r->wait_client)
      rdp_worker_wait(r->worker, jobs_done, r);
}

/* At load: what vkr_client_prewarm asked for, built */
void vkr_client_prewarm_wait(vkr_renderer *r)
{
   rdp_worker_wait(r->worker, jobs_done, r);
}

void vkr_client_push(vkr_renderer *r, vkr_program *p, const int ops[16], int flags, const float special[4])
{
   (void)r;
   memcpy(p->desc.ops, ops, sizeof(p->desc.ops));
   p->desc.flags = flags;
   memcpy(p->special, special, sizeof(p->special));
}

void vkr_program_delete(vkr_renderer *r, vkr_program *p)
{
   if (!p)
      return;
   /* its pipelines were published under its id and stay valid; the jobs
    * referring to it must be done first */
   rdp_worker_wait(r->worker, jobs_done, r);
   if (r->current == p)
      r->current = NULL;
   if (p->fs != VK_NULL_HANDLE)
      F(DestroyShaderModule)(r->device, p->fs, NULL);
   if (p->client_vs != VK_NULL_HANDLE && p->owns_vs)
      F(DestroyShaderModule)(r->device, p->client_vs, NULL);
   if (p < r->programs || p >= r->programs + MAX_PROGRAMS)
      free(p);
}

void vkr_use(vkr_renderer *r, vkr_program *p)
{
   r->current = p;
   if (p && p->has_slot && p->slot_stamp == r->desc_stamp)
      r->values_offset = p->slot_offset;
}

void vkr_values(vkr_renderer *r, vkr_program *p, const CombinerValues *v)
{
   VkDeviceSize offset;
   void *dst;

   frame_begin(r);
   /* Nothing changed since this frame's slot: the GPU reads that one. */
   if (p->has_slot && p->slot_stamp == r->desc_stamp && memcmp(p->slot, v, sizeof(*v)) == 0)
   {
      r->values_offset = p->slot_offset;
      return;
   }
   dst = ring_reserve(r, sizeof(*v), r->props.limits.minUniformBufferOffsetAlignment, &offset);
   memcpy(dst, v, sizeof(*v));
   p->slot = (const CombinerValues*)dst;
   p->slot_offset = (uint32_t)offset;
   p->slot_stamp = r->desc_stamp;
   p->has_slot = 1;
   r->values_offset = (uint32_t)offset;
}

void vkr_values_raw(vkr_renderer *r, vkr_program *p, const void *v, size_t bytes)
{
   VkDeviceSize offset;
   void *dst;

   if (bytes > sizeof(CombinerValues))
      return;
   frame_begin(r);
   if (p->has_slot && p->slot_stamp == r->desc_stamp && memcmp(p->slot, v, bytes) == 0)
   {
      r->values_offset = p->slot_offset;
      return;
   }
   /* the block's whole range, as the descriptor has it */
   dst = ring_reserve(r, sizeof(CombinerValues), r->props.limits.minUniformBufferOffsetAlignment, &offset);
   memcpy(dst, v, bytes);
   p->slot = (const CombinerValues*)dst;
   p->slot_offset = (uint32_t)offset;
   p->slot_stamp = r->desc_stamp;
   p->has_slot = 1;
   r->values_offset = (uint32_t)offset;
}

void vkr_special_params(vkr_renderer *r, vkr_program *p, float a, float b, float c, float d)
{
   (void)r;
   p->special[0] = a;
   p->special[1] = b;
   p->special[2] = c;
   p->special[3] = d;
}

/* ---- present ---- */
void vkr_set_window(vkr_renderer *r, unsigned w, unsigned h)
{
   r->window_w = w;
   r->window_h = h;
   if (r->viewport.width == 1.f && r->viewport.height == 1.f)
   {
      r->viewport.width = (float)w;
      r->viewport.height = (float)h;
      r->dirty |= D_VIEWPORT;
   }
}

/* ---- the temporal upscaler's inputs ---- */
#define UP_MV    0
#define UP_MASK  1
#define UP_DEPTH 2
#define UP_STEPS 3 /* the depth as it is handed over (DXQ_MOTION_STEPS_FS) */
#define UP_COUNT 4
#define UP_SETS  4 /* a frame */

/* what a kind of the motion pass's pipelines draws */
enum
{
   UP_DRAWS_ALL = 0,   /* the motion and the mask */
   UP_DRAWS_MOTION,    /* the mask is left as it is */
   UP_DRAWS_SEEN,      /* the mask alone, in a pass of its own, the largest kept */
   UP_DRAWS_STEPS      /* the depth handed over, in one too */
};

/* The motion pass's four pipelines, a depth state each (test, write), or
 * the one of UP_DRAWS_SEEN or UP_DRAWS_STEPS, of @vs and @fs into @out. @names: the
 * primitives' names are read too. */
static int upscaler_pipelines(vkr_renderer *r, VkShaderModule vs, VkShaderModule fs, VkPipelineLayout layout,
      int names, int draws, VkPipeline *out)
{
   unsigned i;
   int ok = 1;
   for (i = 0; i < (draws >= UP_DRAWS_SEEN ? 1u : 4u); i++)
   {
      static const VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
      VkPipelineShaderStageCreateInfo stages[2];
      VkVertexInputBindingDescription vb;
      VkVertexInputAttributeDescription va[9];
      VkPipelineVertexInputStateCreateInfo vi;
      VkPipelineInputAssemblyStateCreateInfo ia;
      VkPipelineViewportStateCreateInfo vp;
      VkPipelineRasterizationStateCreateInfo rs;
      VkPipelineMultisampleStateCreateInfo ms;
      VkPipelineDepthStencilStateCreateInfo ds;
      VkPipelineColorBlendAttachmentState cba[2];
      VkPipelineColorBlendStateCreateInfo cb;
      VkPipelineDynamicStateCreateInfo dy;
      VkGraphicsPipelineCreateInfo info;
      unsigned k;

      memset(stages, 0, sizeof(stages));
      stages[0].sType = stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
      stages[0].pName = stages[1].pName = "main";
      stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
      stages[0].module = vs;
      stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
      stages[1].module = fs;

      memset(&vb, 0, sizeof(vb));
      vb.stride = sizeof(rdp_upscaler_vertex_t);
      vb.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
      memset(va, 0, sizeof(va));
      va[0].location = 0; va[0].format = VK_FORMAT_R32G32B32_SFLOAT; va[0].offset = offsetof(rdp_upscaler_vertex_t, x);
      va[1].location = 1; va[1].format = VK_FORMAT_R32G32_SFLOAT; va[1].offset = offsetof(rdp_upscaler_vertex_t, motion_x);
      for (k = 0; k < 6; k++)
      {
         va[2 + k].location = 2 + k;
         va[2 + k].format = VK_FORMAT_R32G32B32_SFLOAT;
         va[2 + k].offset = (uint32_t)(offsetof(rdp_upscaler_vertex_t, plane) + k * 3 * sizeof(float));
      }
      va[8].location = 8; va[8].format = VK_FORMAT_R32G32_SFLOAT; va[8].offset = offsetof(rdp_upscaler_vertex_t, writer_low);
      memset(&vi, 0, sizeof(vi));
      vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
      vi.vertexBindingDescriptionCount = 1;
      vi.pVertexBindingDescriptions = &vb;
      vi.vertexAttributeDescriptionCount = names ? 9 : 8;
      vi.pVertexAttributeDescriptions = va;

      memset(&ia, 0, sizeof(ia));
      ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
      ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
      memset(&vp, 0, sizeof(vp));
      vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
      vp.viewportCount = 1;
      vp.scissorCount = 1;
      memset(&rs, 0, sizeof(rs));
      rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
      /* (vk_upscaler.c: a vertex's depth is its own, past the near plane too) */
      rs.depthClampEnable = VK_TRUE;
      rs.polygonMode = VK_POLYGON_MODE_FILL;
      rs.cullMode = VK_CULL_MODE_NONE;
      rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
      rs.lineWidth = 1.f;
      memset(&ms, 0, sizeof(ms));
      ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
      ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
      memset(&ds, 0, sizeof(ds));
      ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
      ds.depthTestEnable = (i & 1) ? VK_TRUE : VK_FALSE;
      ds.depthWriteEnable = (i & 2) ? VK_TRUE : VK_FALSE;
      /* (writing depth takes the test on: a write without it always passes) */
      if ((i & 2) && !(i & 1))
         ds.depthTestEnable = VK_TRUE;
      ds.depthCompareOp = (i & 1) ? VK_COMPARE_OP_LESS_OR_EQUAL : VK_COMPARE_OP_ALWAYS;
      memset(cba, 0, sizeof(cba));
      cba[0].colorWriteMask = 0xf;
      cba[1].colorWriteMask = draws == UP_DRAWS_ALL ? 0xf : 0;
      if (draws == UP_DRAWS_SEEN)
      {
         cba[0].blendEnable = VK_TRUE;
         cba[0].srcColorBlendFactor = cba[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
         cba[0].dstColorBlendFactor = cba[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
         cba[0].colorBlendOp = cba[0].alphaBlendOp = VK_BLEND_OP_MAX;
      }
      memset(&cb, 0, sizeof(cb));
      cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
      cb.attachmentCount = draws >= UP_DRAWS_SEEN ? 1 : 2;
      cb.pAttachments = cba;
      memset(&dy, 0, sizeof(dy));
      dy.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
      dy.dynamicStateCount = 2;
      dy.pDynamicStates = dyn;

      memset(&info, 0, sizeof(info));
      info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
      info.stageCount = 2;
      info.pStages = stages;
      info.pVertexInputState = &vi;
      info.pInputAssemblyState = &ia;
      info.pViewportState = &vp;
      info.pRasterizationState = &rs;
      info.pMultisampleState = &ms;
      info.pDepthStencilState = &ds;
      info.pColorBlendState = &cb;
      info.pDynamicState = &dy;
      info.layout = layout;
      info.renderPass = draws == UP_DRAWS_SEEN ? r->up_seen_rp : draws == UP_DRAWS_STEPS ? r->up_steps_rp : r->up_rp;
      if (F(CreateGraphicsPipelines)(r->device, r->cache, 1, &info, NULL, &out[i]) != VK_SUCCESS)
         ok = 0;
   }
   return ok;
}

/* The pass that goes by who wrote each pixel: its own three shaders, the
 * names a texture to them */
/* What it reads: who wrote each pixel, then of the frame before the mask (or
 * the motion drawn first) and the depth */
#define UP_READS 4
static const uint32_t up_reads[UP_READS] = { VKR_BIND_TEX0, VKR_BIND_TEX1, VKR_BIND_NOISE, VKR_BIND_ZLUT };

static int upscaler_writer_init(vkr_renderer *r)
{
   static const int kinds[7] = { DXQ_MOTION_SOLID_VS, DXQ_MOTION_FS, DXQ_MOTION_WRITER_VS, DXQ_MOTION_WRITER_FS,
         DXQ_MOTION_SEEN_FS, DXQ_MOTION_STEPS_FS, DXQ_MOTION_BESIDE_FS };
   VkShaderModule mod[7];
   VkDescriptorSetLayoutBinding b[UP_READS];
   VkDescriptorSetLayoutCreateInfo dsl;
   VkDescriptorPoolSize size;
   VkDescriptorPoolCreateInfo dp;
   VkDescriptorSetAllocateInfo ai;
   VkPushConstantRange range;
   VkPipelineLayoutCreateInfo pl;
   spv_module spv;
   unsigned i, count;
   int ok = 1;

   memset(b, 0, sizeof(b));
   for (i = 0; i < UP_READS; i++)
   {
      b[i].binding = up_reads[i];
      b[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      b[i].descriptorCount = 1;
      b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
   }
   memset(&dsl, 0, sizeof(dsl));
   dsl.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
   dsl.bindingCount = UP_READS;
   dsl.pBindings = b;
   if (F(CreateDescriptorSetLayout)(r->device, &dsl, NULL, &r->up_set_layout) != VK_SUCCESS)
      return 0;
   size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
   size.descriptorCount = UP_SETS * UP_READS * r->n_frames;
   memset(&dp, 0, sizeof(dp));
   dp.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
   dp.maxSets = UP_SETS * r->n_frames;
   dp.poolSizeCount = 1;
   dp.pPoolSizes = &size;
   if (F(CreateDescriptorPool)(r->device, &dp, NULL, &r->up_dpool) != VK_SUCCESS)
      return 0;
   memset(&ai, 0, sizeof(ai));
   ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
   ai.descriptorPool = r->up_dpool;
   ai.descriptorSetCount = 1;
   ai.pSetLayouts = &r->up_set_layout;
   for (i = 0; i < UP_SETS * r->n_frames; i++)
      if (F(AllocateDescriptorSets)(r->device, &ai, &r->up_set[i / UP_SETS][i % UP_SETS]) != VK_SUCCESS)
         return 0;
   range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
   range.offset = 0;
   range.size = sizeof(dxq_motion_push);
   memset(&pl, 0, sizeof(pl));
   pl.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
   pl.setLayoutCount = 1;
   pl.pSetLayouts = &r->up_set_layout;
   pl.pushConstantRangeCount = 1;
   pl.pPushConstantRanges = &range;
   if (F(CreatePipelineLayout)(r->device, &pl, NULL, &r->up_writer_layout) != VK_SUCCESS)
      return 0;

   if (!spv_init(&spv))
      return 0;
   for (i = 0; i < 7; i++)
   {
      const uint32_t *w = dxq_write_motion(&spv, kinds[i], &count);
      mod[i] = w ? make_module(r, w, count) : VK_NULL_HANDLE;
      ok = ok && mod[i] != VK_NULL_HANDLE;
   }
   ok = ok && upscaler_pipelines(r, mod[0], mod[1], r->up_writer_layout, 1, UP_DRAWS_ALL, r->up_solid)
      && upscaler_pipelines(r, mod[2], mod[3], r->up_writer_layout, 1, UP_DRAWS_ALL, r->up_writer)
      && upscaler_pipelines(r, mod[2], mod[3], r->up_writer_layout, 1, UP_DRAWS_MOTION, r->up_over)
      && upscaler_pipelines(r, mod[2], mod[4], r->up_writer_layout, 1, UP_DRAWS_SEEN, &r->up_seen)
      && upscaler_pipelines(r, mod[2], mod[5], r->up_writer_layout, 1, UP_DRAWS_STEPS, &r->up_steps)
      && upscaler_pipelines(r, mod[2], mod[6], r->up_writer_layout, 1, UP_DRAWS_SEEN, &r->up_beside);
   for (i = 0; i < 7; i++)
      if (mod[i] != VK_NULL_HANDLE)
         F(DestroyShaderModule)(r->device, mod[i], NULL);
   spv_free(&spv);
   return ok;
}

/* The passes the inputs are drawn in: of all three, cleared; of all three as
 * the ones before left them; of the mask alone, so; and of the depth handed
 * over, which is all drawn. Each leaves them to
 * be read, by the next or the frontend. */
static int upscaler_passes(vkr_renderer *r)
{
   static const VkPipelineStageFlags drawn = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
      | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
   static const VkAccessFlags writes = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
   static const VkAccessFlags reads = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
   VkAttachmentDescription att[UP_COUNT];
   VkAttachmentReference refs[UP_COUNT];
   VkSubpassDependency dep[2];
   VkSubpassDescription sub;
   VkRenderPassCreateInfo rpi;
   unsigned i, k;
   for (k = 0; k < 4; k++)
   {
      VkRenderPass *out = k == 0 ? &r->up_rp : k == 1 ? &r->up_over_rp : k == 2 ? &r->up_seen_rp : &r->up_steps_rp;
      const int alone = k >= 2;
      memset(att, 0, sizeof(att));
      for (i = 0; i < UP_COUNT; i++)
      {
         att[i].samples = VK_SAMPLE_COUNT_1_BIT;
         att[i].loadOp = k == 3 ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : k ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
         att[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
         att[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
         att[i].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
         att[i].initialLayout = k && k < 3 ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
         att[i].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
         refs[i].attachment = i;
         refs[i].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      }
      att[UP_MV].format = VK_FORMAT_R16G16_SFLOAT;
      att[UP_MASK].format = VK_FORMAT_R8_UNORM;
      att[UP_DEPTH].format = r->up_depth_format;
      att[UP_STEPS].format = VK_FORMAT_R32_SFLOAT;
      refs[UP_DEPTH].layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
      memset(&sub, 0, sizeof(sub));
      sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
      sub.colorAttachmentCount = alone ? 1 : 2;
      sub.pColorAttachments = refs;
      sub.pDepthStencilAttachment = alone ? NULL : &refs[UP_DEPTH];
      memset(dep, 0, sizeof(dep));
      dep[0].srcSubpass = VK_SUBPASS_EXTERNAL;
      dep[0].srcStageMask = drawn | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
      dep[0].srcAccessMask = writes;
      dep[0].dstStageMask = drawn | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
      dep[0].dstAccessMask = reads | writes | VK_ACCESS_SHADER_READ_BIT;
      dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
      dep[1].srcStageMask = drawn;
      dep[1].srcAccessMask = writes;
      dep[1].dstStageMask = drawn | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
      dep[1].dstAccessMask = reads | writes | VK_ACCESS_SHADER_READ_BIT;
      memset(&rpi, 0, sizeof(rpi));
      rpi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
      rpi.attachmentCount = alone ? 1 : 3;
      rpi.pAttachments = k == 2 ? &att[UP_MASK] : k == 3 ? &att[UP_STEPS] : att;
      rpi.subpassCount = 1;
      rpi.pSubpasses = &sub;
      rpi.dependencyCount = 2;
      rpi.pDependencies = dep;
      if (F(CreateRenderPass)(r->device, &rpi, NULL, out) != VK_SUCCESS)
         return 0;
   }
   return 1;
}

int vkr_upscaler_init(vkr_renderer *r)
{
   VkPushConstantRange range;
   VkPipelineLayoutCreateInfo pl;
   VkFormatProperties fp;
   VkShaderModule vs, fs;
   PFN_vkGetPhysicalDeviceFormatProperties get_format;
   unsigned i;
   int ok = 1;

   if (r->up_ready)
      return 1;
   get_format = (PFN_vkGetPhysicalDeviceFormatProperties)r->vk->get_instance_proc_addr(r->vk->instance,
         "vkGetPhysicalDeviceFormatProperties");
   memset(&fp, 0, sizeof(fp));
   if (get_format)
      get_format(r->vk->gpu, VK_FORMAT_D32_SFLOAT, &fp);
   r->up_depth_format = ((fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
         && (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
      ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_D16_UNORM;

   if (!upscaler_passes(r))
      return 0;

   /* upscaler_motion.vert and .frag: inv_resolution, translucent, origin, farthest */
   range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
   range.offset = 0;
   range.size = 28;
   memset(&pl, 0, sizeof(pl));
   pl.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
   pl.pushConstantRangeCount = 1;
   pl.pPushConstantRanges = &range;
   if (F(CreatePipelineLayout)(r->device, &pl, NULL, &r->up_layout) != VK_SUCCESS)
      return 0;

   vs = make_module(r, upscaler_motion_vert, sizeof(upscaler_motion_vert) / sizeof(uint32_t));
   fs = make_module(r, upscaler_motion_frag, sizeof(upscaler_motion_frag) / sizeof(uint32_t));
   ok = vs != VK_NULL_HANDLE && fs != VK_NULL_HANDLE && upscaler_pipelines(r, vs, fs, r->up_layout, 0, UP_DRAWS_ALL, r->up_pipe);
   if (vs == VK_NULL_HANDLE || fs == VK_NULL_HANDLE)
      ok = 0;
   if (vs != VK_NULL_HANDLE)
      F(DestroyShaderModule)(r->device, vs, NULL);
   if (fs != VK_NULL_HANDLE)
      F(DestroyShaderModule)(r->device, fs, NULL);
   r->up_ready = ok;
   r->up_writer_ready = ok && r->cfg.writers && upscaler_writer_init(r);
   return ok;
}

static void upscaler_images_free(vkr_renderer *r, vkr_up_set *up, int now)
{
   unsigned i;
   if (up->fb != VK_NULL_HANDLE)
   {
      if (now)
         F(DestroyFramebuffer)(r->device, up->fb, NULL);
      else
         trash(r, G_FB, (uint64_t)(uintptr_t)up->fb, NULL);
   }
   if (up->seen_fb != VK_NULL_HANDLE)
   {
      if (now)
         F(DestroyFramebuffer)(r->device, up->seen_fb, NULL);
      else
         trash(r, G_FB, (uint64_t)(uintptr_t)up->seen_fb, NULL);
   }
   if (up->steps_fb != VK_NULL_HANDLE)
   {
      if (now)
         F(DestroyFramebuffer)(r->device, up->steps_fb, NULL);
      else
         trash(r, G_FB, (uint64_t)(uintptr_t)up->steps_fb, NULL);
   }
   up->fb = up->seen_fb = up->steps_fb = VK_NULL_HANDLE;
   for (i = 0; i < UP_COUNT; i++)
   {
      if (now)
      {
         if (up->view[i] != VK_NULL_HANDLE)
            F(DestroyImageView)(r->device, up->view[i], NULL);
         if (up->image[i] != VK_NULL_HANDLE)
            F(DestroyImage)(r->device, up->image[i], NULL);
         if (up->mem[i] != VK_NULL_HANDLE)
            F(FreeMemory)(r->device, up->mem[i], NULL);
      }
      else
      {
         if (up->view[i] != VK_NULL_HANDLE)
            trash(r, G_VIEW, (uint64_t)(uintptr_t)up->view[i], NULL);
         if (up->image[i] != VK_NULL_HANDLE)
            trash(r, G_IMAGE, (uint64_t)(uintptr_t)up->image[i], NULL);
         if (up->mem[i] != VK_NULL_HANDLE)
            trash(r, G_MEMORY, (uint64_t)(uintptr_t)up->mem[i], NULL);
      }
      up->view[i] = VK_NULL_HANDLE;
      up->image[i] = VK_NULL_HANDLE;
      up->mem[i] = VK_NULL_HANDLE;
   }
   up->w = up->h = 0;
}

/* Of the window's size, made when it changes: never while it stands */
static int upscaler_images(vkr_renderer *r, vkr_frame *f)
{
   VkFormat formats[UP_COUNT];
   VkFramebufferCreateInfo fbi;
   unsigned i;

   if (f->up.fb != VK_NULL_HANDLE && f->up.w == f->win_w && f->up.h == f->win_h)
      return 1;
   upscaler_images_free(r, &f->up, 0);
   formats[UP_MV] = VK_FORMAT_R16G16_SFLOAT;
   formats[UP_MASK] = VK_FORMAT_R8_UNORM;
   formats[UP_DEPTH] = r->up_depth_format;
   formats[UP_STEPS] = VK_FORMAT_R32_SFLOAT;
   for (i = 0; i < UP_COUNT; i++)
   {
      VkImageCreateInfo info;
      VkImageViewCreateInfo view;
      VkMemoryRequirements req;
      VkMemoryAllocateInfo ma;

      memset(&info, 0, sizeof(info));
      info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
      info.imageType = VK_IMAGE_TYPE_2D;
      info.format = formats[i];
      info.extent.width = f->win_w;
      info.extent.height = f->win_h;
      info.extent.depth = 1;
      info.mipLevels = 1;
      info.arrayLayers = 1;
      info.samples = VK_SAMPLE_COUNT_1_BIT;
      info.tiling = VK_IMAGE_TILING_OPTIMAL;
      info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT
         | (i == UP_DEPTH ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
      if (F(CreateImage)(r->device, &info, NULL, &f->up.image[i]) != VK_SUCCESS)
         goto fail;
      F(GetImageMemoryRequirements)(r->device, f->up.image[i], &req);
      memset(&ma, 0, sizeof(ma));
      ma.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
      ma.allocationSize = req.size;
      ma.memoryTypeIndex = (uint32_t)find_memory_type(r, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
      if (F(AllocateMemory)(r->device, &ma, NULL, &f->up.mem[i]) != VK_SUCCESS)
         goto fail;
      F(BindImageMemory)(r->device, f->up.image[i], f->up.mem[i], 0);
      memset(&view, 0, sizeof(view));
      view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
      view.image = f->up.image[i];
      view.viewType = VK_IMAGE_VIEW_TYPE_2D;
      view.format = formats[i];
      view.subresourceRange.aspectMask = i == UP_DEPTH ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
      view.subresourceRange.levelCount = 1;
      view.subresourceRange.layerCount = 1;
      if (F(CreateImageView)(r->device, &view, NULL, &f->up.view[i]) != VK_SUCCESS)
         goto fail;
   }
   memset(&fbi, 0, sizeof(fbi));
   fbi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
   fbi.renderPass = r->up_rp;
   fbi.attachmentCount = 3;
   fbi.pAttachments = f->up.view;
   fbi.width = f->win_w;
   fbi.height = f->win_h;
   fbi.layers = 1;
   if (F(CreateFramebuffer)(r->device, &fbi, NULL, &f->up.fb) != VK_SUCCESS)
      goto fail;
   fbi.renderPass = r->up_seen_rp;
   fbi.attachmentCount = 1;
   fbi.pAttachments = &f->up.view[UP_MASK];
   if (F(CreateFramebuffer)(r->device, &fbi, NULL, &f->up.seen_fb) != VK_SUCCESS)
      goto fail;
   fbi.renderPass = r->up_steps_rp;
   fbi.pAttachments = &f->up.view[UP_STEPS];
   if (F(CreateFramebuffer)(r->device, &fbi, NULL, &f->up.steps_fb) != VK_SUCCESS)
      goto fail;
   f->up.w = f->win_w;
   f->up.h = f->win_h;
   return 1;

fail:
   upscaler_images_free(r, &f->up, 0);
   return 0;
}

typedef struct up_draws
{
   const VkPipeline *pipes;     /* one a depth state */
   VkPipelineLayout layout;
   int one;                     /* or one of them, whatever that is */
   /* the draws of these flags only, and of none of those */
   unsigned with, without;
   unsigned still_with;         /* but for these of those */
   int tell_translucent;        /* the translucent ones said to be so */
   int tell_blended;            /* all of them */
   int whole;                   /* on all their pixels, whoever wrote them, and no depth */
} up_draws;

static void upscaler_draw(vkr_renderer *r, const vkr_upscaler_frame *u, const up_draws *how, dxq_motion_push *pc)
{
   unsigned i;
   int bound = -1, pushed = 0;
   for (i = 0; i < u->num_draws; i++)
   {
      const rdp_upscaler_draw_t *d = &u->draws[i];
      const int which = how->one ? 0 : ((d->flags & RDP_UPSCALER_DEPTH_TEST) ? 1 : 0)
            | ((d->flags & RDP_UPSCALER_DEPTH_WRITE) && !how->whole ? 2 : 0);
      const float translucent = how->whole ? DXQ_GROUND : how->tell_blended
            || (how->one && (d->flags & RDP_UPSCALER_BLENDED_SOLID))
            || ((d->flags & RDP_UPSCALER_TRANSLUCENT) && how->tell_translucent) ? 1.f : 0.f;
      if ((d->flags & how->with) != how->with || ((d->flags & how->without) && !(d->flags & how->still_with)))
         continue;
      if (which != bound)
      {
         F(CmdBindPipeline)(r->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, how->pipes[which]);
         bound = which;
      }
      if (!pushed || translucent != pc->translucent)
      {
         pc->translucent = translucent;
         F(CmdPushConstants)(r->cmd, how->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
               0, sizeof(*pc), pc);
         pushed = 1;
      }
      F(CmdDraw)(r->cmd, d->count, 1, d->first, 0);
   }
}

/* The @count @bars beside the scene, in the pass begun: in front of all, and
 * with @still without a motion too */
static void upscaler_bars(vkr_renderer *r, const rdp_upscaler_bar_t *bars, unsigned count, int still)
{
   VkClearAttachment to[2];
   VkClearRect rects[4];
   unsigned i;
   memset(to, 0, sizeof(to));
   memset(rects, 0, sizeof(rects));
   to[0].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
   to[1].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   to[1].colorAttachment = 0;
   for (i = 0; i < count; i++)
   {
      rects[i].rect.offset.x = bars[i].x0;
      rects[i].rect.offset.y = bars[i].y0;
      rects[i].rect.extent.width = (uint32_t)(bars[i].x1 - bars[i].x0);
      rects[i].rect.extent.height = (uint32_t)(bars[i].y1 - bars[i].y0);
      rects[i].layerCount = 1;
   }
   F(CmdClearAttachments)(r->cmd, still ? 2 : 1, to, count, rects);
}

/* Who wrote the pixels of the framebuffer shown, for the pass to read: its
 * sets given this frame's, and @before's mask and depth. Zero where that is not kept. */
static int upscaler_names(vkr_renderer *r, const vkr_frame *f, const vkr_up_set *before, const vkr_upscaler_frame *u)
{
   VkDescriptorImageInfo ii[UP_SETS * UP_READS];
   VkWriteDescriptorSet wr[UP_SETS * UP_READS];
   vkr_image *w;
   unsigned i;
   if (!r->writers || !u->shown || u->shown >= MAX_IMAGES || !r->images[u->shown].writer)
      return 0;
   w = &r->images[r->images[u->shown].writer];
   if (w->image == VK_NULL_HANDLE)
      return 0;
   ensure_layout(r, w, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
   w->used_serial = r->serial;
   /* (and the motion drawn first, for the mask of what is drawn over it;
    * without a frame before what is bound is not read, and one shown again
    * has the mask it had) */
   memset(wr, 0, sizeof(wr));
   for (i = 0; i < UP_SETS * UP_READS; i++)
   {
      const unsigned what = i % UP_READS;
      ii[i].sampler = r->samplers[0].s;
      ii[i].imageView = i / UP_READS == 2 ? f->up.view[UP_DEPTH]
         : i / UP_READS == 3 && what < 2 ? f->up.view[what ? UP_MV : UP_STEPS]
         : what == 1 && i > UP_READS && !(before && u->still) ? f->up.view[UP_MV]
         : what && before ? before->view[what == 2 ? UP_DEPTH : UP_MASK] : w->view;
      ii[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      wr[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      wr[i].dstSet = r->up_set[f - r->frames][i / UP_READS];
      wr[i].dstBinding = up_reads[what];
      wr[i].descriptorCount = 1;
      wr[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      wr[i].pImageInfo = &ii[i];
   }
   F(UpdateDescriptorSets)(r->device, UP_SETS * UP_READS, wr, 0, NULL);
   return 1;
}

/* The motion pass: the frame's triangles again, each writing how far it
 * moved since the frame before, whether it is translucent, and its depth */
static int upscaler_pass(vkr_renderer *r, vkr_frame *f, const vkr_upscaler_frame *u)
{
   VkRenderPassBeginInfo info;
   VkClearValue clear[3];
   VkViewport v;
   VkRect2D sc;
   dxq_motion_push pc;
   up_draws how;
   int names;
   rdp_upscaler_bar_t bars[4];
   unsigned num_bars;
   unsigned i, blended = 0;
   const vkr_up_set *before = r->up_before && !u->reset ? &r->frames[r->up_before - 1].up : NULL;

   r->up_before = 0;
   if (!r->up_ready)
      return 0;
   if (before == &f->up)
   {
      /* The frontend's frames have come round while it showed that one
       * again: it is read from the spare set, which has been out of use
       * for as long */
      const vkr_up_set spare = r->up_spare;
      r->up_spare = f->up;
      f->up = spare;
      before = &r->up_spare;
   }
   if (!upscaler_images(r, f))
      return 0;
   if ((before && (before->fb == VK_NULL_HANDLE || before->w != f->up.w || before->h != f->up.h)))
      before = NULL;
   /* (more than the ring holds: a frame without inputs, shown as it is) */
   if ((VkDeviceSize)(u->num_vertices + 3) * sizeof(rdp_upscaler_vertex_t) > RING_BYTES / 2)
      return 0;
   names = upscaler_names(r, f, before, u);

   if (u->num_vertices)
   {
      VkDeviceSize offset;
      rdp_upscaler_vertex_t *dst = (rdp_upscaler_vertex_t*)ring_reserve(r,
            (u->num_vertices + 3) * sizeof(rdp_upscaler_vertex_t), sizeof(float), &offset);
      /* written once, where the GPU reads them, moved to where the window shows them */
      for (i = 0; i < u->num_vertices; i++)
      {
         const rdp_upscaler_vertex_t *src = &u->vertices[i];
         dst[i].x = src->x * u->scale[0] + u->offset[0];
         dst[i].y = src->y * u->scale[1] + u->offset[1];
         dst[i].z = src->z;
         dst[i].motion_x = src->motion_x * u->scale[0];
         dst[i].motion_y = src->motion_y * u->scale[1];
         /* (its planes are over the framebuffer's pixels: the window's,
          * where it shows them one for one) */
         if (u->scale[0] == 1.f && u->scale[1] == 1.f)
            memcpy(dst[i].plane, src->plane, sizeof(dst[i].plane));
         else
            memset(dst[i].plane, 0, sizeof(dst[i].plane));
         dst[i].writer_low = src->writer_low;
         dst[i].writer_high = src->writer_high;
      }
      rdp_upscaler_ground(&dst[i], f->up.w, f->up.h);
      r->vb_valid = 0;
      end_pass(r);
      F(CmdBindVertexBuffers)(r->cmd, 0, 1, &f->ring, &offset);
   }
   end_pass(r);

   memset(clear, 0, sizeof(clear));
   clear[UP_DEPTH].depthStencil.depth = 1.f;
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
   info.renderPass = r->up_rp;
   info.framebuffer = f->up.fb;
   info.renderArea.extent.width = f->up.w;
   info.renderArea.extent.height = f->up.h;
   info.clearValueCount = 3;
   info.pClearValues = clear;
   F(CmdBeginRenderPass)(r->cmd, &info, VK_SUBPASS_CONTENTS_INLINE);

   memset(&v, 0, sizeof(v));
   v.width = (float)f->up.w;
   v.height = (float)f->up.h;
   v.maxDepth = 1.f;
   memset(&sc, 0, sizeof(sc));
   sc.extent.width = f->up.w;
   sc.extent.height = f->up.h;
   F(CmdSetViewport)(r->cmd, 0, 1, &v);
   F(CmdSetScissor)(r->cmd, 0, 1, &sc);

   /* In front of all that is drawn: the bars beside the scene */
   num_bars = rdp_upscaler_bars(u->scene, f->up.w, f->up.h, bars);
   if (num_bars)
      upscaler_bars(r, bars, num_bars, 0);

   memset(&pc, 0, sizeof(pc));
   pc.inv_resolution[0] = 1.f / (float)f->up.w;
   pc.inv_resolution[1] = 1.f / (float)f->up.h;
   pc.origin[0] = u->origin[0];
   pc.origin[1] = u->origin[1];
   pc.farthest = u->farthest;
   memcpy(pc.view, u->view, sizeof(pc.view));
   pc.before = !before ? 0.f : u->still ? 2.f : 1.f;
   memset(&how, 0, sizeof(how));
   if (!names)
   {
      how.pipes = r->up_pipe;
      how.layout = r->up_layout;
      how.tell_translucent = 1;
      upscaler_draw(r, u, &how, &pc);
   }
   else
   {
      /* An outline is more than what was drawn of it: a texel its alpha cut
       * out, a pixel that failed a test. First what is solid, by outline,
       * for what is behind the pixels of those that write no depth; then
       * each primitive on the pixels it wrote. */
      F(CmdBindDescriptorSets)(r->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r->up_writer_layout, 0, 1,
            &r->up_set[f - r->frames][0], 0, NULL);
      how.layout = r->up_writer_layout;
      if (u->num_vertices)
      {
         /* (and before them what is under them all) */
         pc.translucent = DXQ_GROUND;
         F(CmdBindPipeline)(r->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r->up_writer[0]);
         F(CmdPushConstants)(r->cmd, how.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
               0, sizeof(pc), &pc);
         F(CmdDraw)(r->cmd, 3, 1, u->num_vertices, 0);
      }
      how.pipes = r->up_solid;
      how.without = RDP_UPSCALER_BLENDED;
      upscaler_draw(r, u, &how, &pc);
      /* (what of that has no depth test, a road, went over the bars) */
      if (num_bars)
         upscaler_bars(r, bars, num_bars, 1);
      how.pipes = r->up_writer;
      how.still_with = RDP_UPSCALER_BLENDED_SOLID;
      upscaler_draw(r, u, &how, &pc);
      for (i = 0; i < u->num_draws; i++)
         blended |= u->draws[i].flags & (RDP_UPSCALER_BLENDED | RDP_UPSCALER_OVER_PLAIN);
      if (blended & RDP_UPSCALER_OVER_PLAIN)
      {
         /* and the motion of what is seen over a plain colour, where nothing
          * of the scene is behind it: at the far end, as that is */
         v.minDepth = 1.f;
         F(CmdSetViewport)(r->cmd, 0, 1, &v);
         how.pipes = r->up_over;
         how.without = 0;
         how.with = RDP_UPSCALER_OVER_PLAIN;
         how.whole = 1;
         upscaler_draw(r, u, &how, &pc);
         how.whole = 0;
      }
   }
   F(CmdEndRenderPass)(r->cmd);
   if (blended)
   {
      /* What may be seen through, over that: how much of the mask it is */
      info.renderPass = r->up_seen_rp;
      info.framebuffer = f->up.seen_fb;
      info.clearValueCount = 0;
      F(CmdBeginRenderPass)(r->cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
      how.without = 0;
      how.with = RDP_UPSCALER_BLENDED;
      how.one = 1;
      how.pipes = &r->up_seen;
      F(CmdBindDescriptorSets)(r->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r->up_writer_layout, 0, 1,
            &r->up_set[f - r->frames][1], 0, NULL);
      upscaler_draw(r, u, &how, &pc);
      F(CmdEndRenderPass)(r->cmd);
      /* and, where it is the pixel's writer, or is seen over what no draw
       * wrote, its motion */
      info.renderPass = r->up_over_rp;
      info.framebuffer = f->up.fb;
      F(CmdBeginRenderPass)(r->cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
      how.one = 0;
      how.pipes = r->up_over;
      v.minDepth = 0.f;
      F(CmdSetViewport)(r->cmd, 0, 1, &v);
      F(CmdBindDescriptorSets)(r->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r->up_writer_layout, 0, 1,
            &r->up_set[f - r->frames][0], 0, NULL);
      how.tell_blended = 1;
      upscaler_draw(r, u, &how, &pc);
      F(CmdEndRenderPass)(r->cmd);
   }
   f->up.stepped = names && u->num_vertices;
   if (f->up.stepped)
   {
      /* The depth as it is handed over; the one drawn stays for the frame
       * after, which tells by it what was hidden */
      info.renderPass = r->up_steps_rp;
      info.framebuffer = f->up.steps_fb;
      info.clearValueCount = 0;
      F(CmdBeginRenderPass)(r->cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
      F(CmdBindDescriptorSets)(r->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r->up_writer_layout, 0, 1,
            &r->up_set[f - r->frames][2], 0, NULL);
      F(CmdBindPipeline)(r->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r->up_steps);
      F(CmdDraw)(r->cmd, 3, 1, u->num_vertices, 0);
      F(CmdEndRenderPass)(r->cmd);
      /* (a frame shown again has the mask it had) */
      if (before && !u->still)
      {
         info.renderPass = r->up_seen_rp;
         info.framebuffer = f->up.seen_fb;
         F(CmdBeginRenderPass)(r->cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
         F(CmdBindDescriptorSets)(r->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r->up_writer_layout, 0, 1,
               &r->up_set[f - r->frames][3], 0, NULL);
         F(CmdBindPipeline)(r->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, r->up_beside);
         F(CmdDraw)(r->cmd, 3, 1, u->num_vertices, 0);
         F(CmdEndRenderPass)(r->cmd);
      }
   }

   /* this command buffer's state is the pass's now */
   r->dirty = D_ALL;
   r->bound_pipe = VK_NULL_HANDLE;
   r->bound_set = VK_NULL_HANDLE;
   r->push_clip_sent = -1;
   r->push_jitter_sent = 0;
   r->push_writer_sent = 0;
   r->vb_valid = r->ib_valid = 0;
   r->topology = -1;
   if (names)
      r->up_before = (unsigned)(f - r->frames) + 1;
   return 1;
}

static void upscaler_image(struct retro_hw_upscaler_image *out, const vkr_frame *f, unsigned i, VkFormat format)
{
   out->image = (uint64_t)(uintptr_t)f->up.image[i];
   out->view = (uint64_t)(uintptr_t)f->up.view[i];
   out->format = (unsigned)format;
   out->state = (unsigned)VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   out->width = f->up.w;
   out->height = f->up.h;
}

void vkr_present_upscaled(vkr_renderer *r, const vkr_upscaler_frame *u)
{
   vkr_frame *f;
   struct retro_vulkan_image *image;
   int inputs = 0;

   if (u && u->again)
   {
      /* The frontend's frame goes by all the same, and with it this one:
       * what was drawn ahead for the next is on its way */
      if (r->frame_open)
      {
         submit(r);
         r->frame_open = 0;
         r->f = NULL;
      }
      return;
   }
   /* tools/ci: a client's open vertices are this frame's ring's: drawn
    * after the frame is gone, they would be read from the next one's */
   if (r->strict && r->open_frame)
      abort();

   frame_begin(r);
   f = r->f;
   if (!window_image(r, f))
   {
      /* no memory for this frame's: nothing new is handed over, and the
       * frontend shows the image it has */
      end_pass(r);
      submit(r);
      r->frame_open = 0;
      r->f = NULL;
      return;
   }
   end_pass(r);
   if (f->win_layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
   {
      image_barrier(r, r->cmd, f->win_image, VK_IMAGE_ASPECT_COLOR_BIT, f->win_layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
      f->win_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   }
   if (u && u->iface)
      inputs = upscaler_pass(r, f, u);
   submit(r);

   if (inputs)
   {
      /* (valid until the frame is: the frontend reads it in video_refresh) */
      struct retro_hw_upscaler_inputs *in = &r->up_inputs;
      memset(in, 0, sizeof(*in));
      in->flags = u->reset ? RETRO_HW_UPSCALER_RESET : 0;
      upscaler_image(&in->motion_vectors, f, UP_MV, VK_FORMAT_R16G16_SFLOAT);
      if (f->up.stepped)
         upscaler_image(&in->depth, f, UP_STEPS, VK_FORMAT_R32_SFLOAT);
      else
         upscaler_image(&in->depth, f, UP_DEPTH, r->up_depth_format);
      upscaler_image(&in->transparency_mask, f, UP_MASK, VK_FORMAT_R8_UNORM);
      in->jitter_x = u->jitter[0];
      in->jitter_y = u->jitter[1];
      in->mv_scale_x = 1.f;
      in->mv_scale_y = 1.f;
      in->pre_exposure = 1.f;
      in->exposure_scale = 1.f;
      u->iface->set_inputs(u->iface->handle, in);
   }

   /* (the frame's own, not a local: read after this returns) */
   image = &f->handed;
   memset(image, 0, sizeof(*image));
   image->image_view = f->win_view;
   image->image_layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
   image->create_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
   image->create_info.image = f->win_image;
   image->create_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
   image->create_info.format = VK_FORMAT_R8G8B8A8_UNORM;
   image->create_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   image->create_info.subresourceRange.levelCount = 1;
   image->create_info.subresourceRange.layerCount = 1;
   r->vk->set_image(r->vk->handle, image, 0, NULL, VK_QUEUE_FAMILY_IGNORED);
   r->presented_w = f->win_w;
   r->presented_h = f->win_h;

   r->frame_open = 0;
   r->f = NULL;
}

void vkr_presented_size(const vkr_renderer *r, unsigned *w, unsigned *h)
{
   *w = r->presented_w;
   *h = r->presented_h;
}

void vkr_present(vkr_renderer *r)
{
   vkr_present_upscaled(r, NULL);
}

const vkr_caps *vkr_get_caps(const vkr_renderer *r) { return &r->caps; }

/* ---- the driver's pipeline cache, across sessions ---- */

/* Whether @blob, @size bytes, is a pipeline cache of this GPU and driver:
 * one of another, or a damaged one, is a miss. */
static int cache_fits(const vkr_renderer *r, const void *blob, size_t size)
{
   uint32_t h[4];
   if (!blob || size < 16 + VK_UUID_SIZE || size > 256u * 1024u * 1024u)
      return 0;
   memcpy(h, blob, sizeof(h));
   return h[0] >= 16 + VK_UUID_SIZE && h[0] <= size && h[1] == VK_PIPELINE_CACHE_HEADER_VERSION_ONE
         && h[2] == r->props.vendorID && h[3] == r->props.deviceID
         && memcmp((const uint8_t*)blob + 16, r->props.pipelineCacheUUID, VK_UUID_SIZE) == 0;
}

/* The pipeline cache as it is now, in a buffer taken here; NULL where
 * there is none. @changed set when it is not what the renderer was lent. */
static void *take_cache(vkr_renderer *r, size_t *size, int *changed)
{
   void *data;
   *size = 0;
   *changed = 0;
   if (r->cache == VK_NULL_HANDLE
         || F(GetPipelineCacheData)(r->device, r->cache, size, NULL) != VK_SUCCESS || !*size
         || !(data = malloc(*size)))
      return NULL;
   if (F(GetPipelineCacheData)(r->device, r->cache, size, data) != VK_SUCCESS)
   {
      free(data);
      *size = 0;
      return NULL;
   }
   *changed = *size != r->cache_size || xxh3_64(data, *size, 0) != r->cache_hash;
   return data;
}

/* ---- creation ---- */
static int create_frame(vkr_renderer *r, vkr_frame *f)
{
   VkCommandPoolCreateInfo cpi;
   VkCommandBufferAllocateInfo cai;
   VkBufferCreateInfo bi;
   VkMemoryRequirements req;
   VkMemoryAllocateInfo ma;
   VkDescriptorPoolCreateInfo dpi;
   VkDescriptorPoolSize sizes[3];
   int type;

   memset(&cpi, 0, sizeof(cpi));
   cpi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
   cpi.queueFamilyIndex = r->vk->queue_index;
   if (F(CreateCommandPool)(r->device, &cpi, NULL, &f->pool) != VK_SUCCESS)
      return 0;
   memset(&cai, 0, sizeof(cai));
   cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
   cai.commandPool = f->pool;
   cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   cai.commandBufferCount = MAX_SUBMITS;
   if (F(AllocateCommandBuffers)(r->device, &cai, f->cmd) != VK_SUCCESS
         || F(AllocateCommandBuffers)(r->device, &cai, f->xfer) != VK_SUCCESS)
      return 0;

   memset(&bi, 0, sizeof(bi));
   bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
   bi.size = RING_BYTES;
   bi.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT
      | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
   if (F(CreateBuffer)(r->device, &bi, NULL, &f->ring) != VK_SUCCESS)
      return 0;
   F(GetBufferMemoryRequirements)(r->device, f->ring, &req);
   type = find_memory_type(r, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
   if (type < 0)
      return 0;
   memset(&ma, 0, sizeof(ma));
   ma.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
   ma.allocationSize = req.size;
   ma.memoryTypeIndex = (uint32_t)type;
   if (F(AllocateMemory)(r->device, &ma, NULL, &f->ring_mem) != VK_SUCCESS)
      return 0;
   F(BindBufferMemory)(r->device, f->ring, f->ring_mem, 0);
   if (F(MapMemory)(r->device, f->ring_mem, 0, VK_WHOLE_SIZE, 0, (void**)&f->ring_map) != VK_SUCCESS)
      return 0;

   memset(&dpi, 0, sizeof(dpi));
   sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
   sizes[0].descriptorCount = MAX_DESC_SETS;
   sizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
   sizes[1].descriptorCount = MAX_DESC_SETS * 8;
   sizes[2].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
   sizes[2].descriptorCount = MAX_DESC_SETS * 2;
   dpi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
   dpi.maxSets = MAX_DESC_SETS;
   dpi.poolSizeCount = r->cfg.n64_depth_compare ? 3 : 2;
   dpi.pPoolSizes = sizes;
   if (F(CreateDescriptorPool)(r->device, &dpi, NULL, &f->dpool) != VK_SUCCESS)
      return 0;
   return 1;
}

static int create_layouts(vkr_renderer *r)
{
   VkDescriptorSetLayoutBinding b[VKR_BIND_COUNT];
   VkDescriptorSetLayoutCreateInfo dsl;
   VkPipelineLayoutCreateInfo pl;
   VkPushConstantRange range;
   unsigned u, n = 0;

   memset(b, 0, sizeof(b));
   b[n].binding = VKR_BIND_VALUES;
   b[n].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
   b[n].descriptorCount = 1;
   b[n].stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
   n++;
   for (u = VKR_BIND_TEX0; u < VKR_BIND_COUNT; u++)
   {
      int storage = u == VKR_BIND_DEPTH_Z || u == VKR_BIND_DEPTH_DZ;
      if (storage && !r->cfg.n64_depth_compare)
         continue;
      if ((u == VKR_BIND_MS0 || u == VKR_BIND_MS1) && r->cfg.msaa == 0)
         continue;
      b[n].binding = u;
      b[n].descriptorType = storage ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      b[n].descriptorCount = 1;
      b[n].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
      n++;
   }
   memset(&dsl, 0, sizeof(dsl));
   dsl.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
   dsl.bindingCount = n;
   dsl.pBindings = b;
   if (F(CreateDescriptorSetLayout)(r->device, &dsl, NULL, &r->set_layout) != VK_SUCCESS)
      return 0;

   range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
   range.offset = 0;
   range.size = sizeof(vkr_push) + (r->cfg.writers ? VKR_PUSH_WRITER_BYTES : 0);
   memset(&pl, 0, sizeof(pl));
   pl.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
   pl.setLayoutCount = 1;
   pl.pSetLayouts = &r->set_layout;
   pl.pushConstantRangeCount = 1;
   pl.pPushConstantRanges = &range;
   return F(CreatePipelineLayout)(r->device, &pl, NULL, &r->layout) == VK_SUCCESS;
}

static int create_shaders(vkr_renderer *r)
{
   spv_module *m = &r->worker_spv;
   vkr_combiner_desc none;
   const uint32_t *w;
   unsigned count = 0;
   int k;

   for (k = 0; k < VKR_VS_COUNT; k++)
   {
      w = vkr_write_vertex(m, &r->cfg, k, &count);
      if (!w || (r->vs[k] = make_module(r, w, count)) == VK_NULL_HANDLE)
         return 0;
   }
   for (k = 0; k < VKR_FS_COUNT; k++)
   {
      w = vkr_write_special(m, &r->cfg, k, &count);
      if (!w || (r->special_fs[k] = make_module(r, w, count)) == VK_NULL_HANDLE)
         return 0;
   }
   memset(&none, 0, sizeof(none));
   {
      vkr_shader_config fixed = r->cfg;
      fixed.folded = r->folded;
      for (k = 0; k < VKR_VS_COUNT; k++)
      {
         w = r->folded ? vkr_write_vertex(m, &fixed, k, &count) : NULL;
         r->fixed_vs[k] = r->folded ? (w ? make_module(r, w, count) : VK_NULL_HANDLE) : r->vs[k];
         if (r->fixed_vs[k] == VK_NULL_HANDLE)
            return 0;
      }
      w = vkr_write_combiner(m, &fixed, &none, 1, &count);
   }
   return w && (r->generic_fs = make_module(r, w, count)) != VK_NULL_HANDLE;
}

static void load_functions(vkr_renderer *r)
{
   PFN_vkGetDeviceProcAddr get = r->vk->get_device_proc_addr;
#define X(N) r->fn.N = (PFN_vk##N)get(r->device, "vk" #N);
   VKR_DEVICE_FUNCS(X)
   VKR_EDS_FUNCS(X)
#undef X
   r->CreateRenderPass2 = gliden64_vulkan_has_depth_resolve()
      ? (PFN_vkCreateRenderPass2KHR)get(r->device, "vkCreateRenderPass2KHR") : NULL;
}

/* A pass with no draws whose end resolves the MSAA depth attachment into the
 * single sampled one, as GL's depth blit from a multisampled framebuffer */
static void create_depth_resolve_pass(vkr_renderer *r)
{
   VkAttachmentDescription2 att[2];
   VkAttachmentReference2 ms, single;
   VkSubpassDescriptionDepthStencilResolve dsr;
   VkSubpassDescription2 sub;
   VkSubpassDependency2 dep[2];
   VkRenderPassCreateInfo2 info;
   unsigned k;

   r->depth_resolve_rp = VK_NULL_HANDLE;
   if (!r->cfg.msaa || !r->CreateRenderPass2)
      return;
   memset(att, 0, sizeof(att));
   for (k = 0; k < 2; k++)
   {
      att[k].sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2;
      att[k].format = r->depth_format;
      att[k].samples = k ? VK_SAMPLE_COUNT_1_BIT : (VkSampleCountFlagBits)r->cfg.msaa;
      att[k].loadOp = k ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_LOAD;
      att[k].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
      att[k].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
      att[k].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
      att[k].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
      att[k].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
   }
   memset(&ms, 0, sizeof(ms));
   ms.sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2;
   ms.attachment = 0;
   ms.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
   ms.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
   single = ms;
   single.attachment = 1;
   memset(&dsr, 0, sizeof(dsr));
   dsr.sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE;
   dsr.depthResolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
   dsr.stencilResolveMode = VK_RESOLVE_MODE_NONE;
   dsr.pDepthStencilResolveAttachment = &single;
   memset(&sub, 0, sizeof(sub));
   sub.sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2;
   sub.pNext = &dsr;
   sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
   sub.pDepthStencilAttachment = &ms;
   /* the resolve writes in the colour output stage */
   memset(dep, 0, sizeof(dep));
   dep[0].sType = VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2;
   dep[0].srcSubpass = VK_SUBPASS_EXTERNAL;
   dep[0].dstSubpass = 0;
   dep[0].srcStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
      | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
   dep[0].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
   dep[0].dstStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
      | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
   dep[0].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
      | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
   dep[1].sType = VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2;
   dep[1].srcSubpass = 0;
   dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
   dep[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
   dep[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
   dep[1].dstStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
      | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
   dep[1].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
      | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2;
   info.attachmentCount = 2;
   info.pAttachments = att;
   info.subpassCount = 1;
   info.pSubpasses = &sub;
   info.dependencyCount = 2;
   info.pDependencies = dep;
   if (r->CreateRenderPass2(r->device, &info, NULL, &r->depth_resolve_rp) != VK_SUCCESS)
      r->depth_resolve_rp = VK_NULL_HANDLE;
}

/* Resolves the multisampled depth of the read framebuffer into the draw one's */
static int resolve_depth(vkr_renderer *r, vkr_image *src, vkr_image *dst)
{
   vkr_fbc *e;
   VkRenderPassBeginInfo info;

   if (r->depth_resolve_rp == VK_NULL_HANDLE || src->w != dst->w || src->h != dst->h)
      return 0;
   e = fbc_get(r, FBC_RESOLVE, r->depth_resolve_rp, 0, src->view, dst->view, VK_NULL_HANDLE, src->w, src->h);
   if (!e)
      return 0;
   ensure_layout(r, src, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
   ensure_layout(r, dst, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
   src->used_serial = r->serial;
   dst->used_serial = r->serial;
   memset(&info, 0, sizeof(info));
   info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
   info.renderPass = r->depth_resolve_rp;
   info.framebuffer = e->fb;
   info.renderArea.extent.width = src->w;
   info.renderArea.extent.height = src->h;
   F(CmdBeginRenderPass)(r->cmd, &info, VK_SUBPASS_CONTENTS_INLINE);
   F(CmdEndRenderPass)(r->cmd);
   return 1;
}

/* Queues one pipeline; at load, and only here, waits for room. */
static void prewarm_one(vkr_renderer *r, uint32_t prog, VkShaderModule vs, VkShaderModule fs, uint64_t key)
{
   pipe_entry *e = pipe_lookup(r, prog, key);
   if (!e && r->strict)
      abort(); /* tools/ci: the table has no room for what is built at load */
   if (!e || retro_atomic_load_acquire_int(&e->status) != PS_EMPTY)
      return;
   if (r->listing && (r->listing == 1 || ++r->listed % r->listing))
   {
      retro_atomic_store_release_int(&e->status, PS_LISTED);
      return;
   }
   while (!pipe_queue(r, e, NULL, vs, fs, key))
      rdp_worker_wait(r->worker, jobs_done, r);
}

/* Every generic and special pipeline the renderer can ask for, before the
 * first frame, so no draw ever compiles, waits or is left out: the states of
 * vkr_states.h, of which the device sets some beside the pipeline. */
static void prewarm_passes(vkr_renderer *r, const int *rps, unsigned n_rps)
{
   const unsigned keys = VKR_KEYS_RECTS | (r->eds3 ? 0u : (unsigned)VKR_KEYS_BLEND)
      /* (with the N64's own compare no draw tests its depth) */
      | (r->eds || r->cfg.n64_depth_compare ? 0u : (unsigned)VKR_KEYS_DEPTH)
      | (r->caps.max_line_width > 0.f ? (unsigned)VKR_KEYS_LINES : 0u);
   vkr_draw_state_t d;
   vkr_draw_target_t t;
   unsigned k, i, at;
   int draws;

   memset(&t, 0, sizeof(t));
   for (k = 0; k < n_rps; k++)
   {
      if (rps[k] < 0)
         continue;
      r->st.rp = (unsigned)rps[k];
      t.mono   = r->rps[rps[k]].color == VK_FORMAT_R8_UNORM;
      t.depth  = r->rps[rps[k]].depth != VK_FORMAT_UNDEFINED;
      for (draws = VKR_DRAWS_GENERIC; draws <= VKR_DRAWS_COPIES; draws++)
         for (at = 0; vkr_draw_state_at(at, keys, draws, &t, &d); at++)
         {
            const int rect = d.shape == VKR_SHAPE_RECTS, lines = d.shape == VKR_SHAPE_LINES;
            uint64_t key;
            r->enable[VKR_CAP_BLEND]      = d.blend;
            r->st.src = r->st.src_a       = d.src;
            r->st.dst = r->st.dst_a       = d.dst;
            r->enable[VKR_CAP_DEPTH_TEST] = d.depth_test;
            r->depth_write_on             = d.depth_write;
            r->depth_cmp                  = d.depth_cmp;
            key = fixed_key(r, state_key(r, rect, lines, 0));
            if (draws == VKR_DRAWS_GENERIC)
               prewarm_one(r, 0, r->fixed_vs[rect ? VKR_VS_RECT : VKR_VS_TRIANGLE], r->generic_fs, key);
            else
               for (i = draws == VKR_DRAWS_SHADOW ? 0 : 1; i < (draws == VKR_DRAWS_SHADOW ? 1u : (unsigned)VKR_FS_COUNT); i++)
                  prewarm_one(r, special_id(vkr_specials[i][0], vkr_specials[i][1]), r->fixed_vs[vkr_specials[i][0]],
                        r->special_fs[vkr_specials[i][1]], key);
         }
   }
   r->enable[VKR_CAP_BLEND] = r->enable[VKR_CAP_DEPTH_TEST] = r->enable[VKR_CAP_CULL] = 0;
   r->depth_clamp    = 0;
   r->depth_write_on = 1;
   r->depth_cmp = r->cull_mode = 0;
   r->st.src = r->st.dst = r->st.src_a = r->st.dst_a = 0;
   rdp_worker_wait(r->worker, jobs_done, r);
   r->prewarmed = 1;
}

static void prewarm(vkr_renderer *r)
{
   int rps[8];
   unsigned n = 0;
   vkr_draw_target_t t;
   while (n < 8 && vkr_draw_target_at(n, r->cfg.msaa > 1, &t))
      rps[n++] = get_render_pass(r, t.mono ? VK_FORMAT_R8_UNORM : VK_FORMAT_R8G8B8A8_UNORM,
            t.depth ? r->depth_format : VK_FORMAT_UNDEFINED, t.ms ? (uint32_t)r->cfg.msaa : 1);
   prewarm_passes(r, rps, n);
}

/* The same for the passes that keep who wrote each pixel: when a
 * frontend's upscaler first asks for them, the window being made again
 * then too. What the draws have set stays. */
static void prewarm_writers(vkr_renderer *r)
{
   const pipe_state st = r->st;
   const int clamp = r->depth_clamp, writes = r->depth_write_on, cmp = r->depth_cmp, cull = r->cull_mode;
   int enable[sizeof(r->enable) / sizeof(r->enable[0])];
   int rps[4];
   memcpy(enable, r->enable, sizeof(enable));
   r->prewarmed = 0;
   rps[0] = render_pass_of(r, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_UNDEFINED, 1, 1);
   rps[1] = render_pass_of(r, VK_FORMAT_R8G8B8A8_UNORM, r->depth_format, 1, 1);
   rps[2] = render_pass_of(r, VK_FORMAT_R8_UNORM, VK_FORMAT_UNDEFINED, 1, 1);
   rps[3] = render_pass_of(r, VK_FORMAT_R8_UNORM, r->depth_format, 1, 1);
   prewarm_passes(r, rps, 4);
   memcpy(r->enable, enable, sizeof(enable));
   r->st = st;
   r->depth_clamp    = clamp;
   r->depth_write_on = writes;
   r->depth_cmp      = cmp;
   r->cull_mode      = cull;
   r->writers_made = 1;
}

static unsigned make_dummy(vkr_renderer *r, int fmt, unsigned samples)
{
   unsigned h = vkr_texture_new(r);
   vkr_texture_init(r, h, fmt, samples, 1, 1, 0, 1, NULL, 0);
   return h;
}

/* The device-local bytes free to take: the largest device-local heap's
 * budget less its use where VK_EXT_memory_budget gives them, else its size;
 * never past what the blocks can hold */
static uint64_t memory_budget(const vkr_renderer *r, const struct retro_hw_render_interface_vulkan *vk)
{
   PFN_vkEnumerateDeviceExtensionProperties enum_ext = (PFN_vkEnumerateDeviceExtensionProperties)
      vk->get_instance_proc_addr(vk->instance, "vkEnumerateDeviceExtensionProperties");
   PFN_vkGetPhysicalDeviceMemoryProperties2 get_mem2 = NULL;
   VkPhysicalDeviceMemoryBudgetPropertiesEXT budget;
   VkPhysicalDeviceMemoryProperties2 mem2;
   uint32_t i, n = 0, heap = VK_MAX_MEMORY_HEAPS;

   for (i = 0; i < r->mem.memoryHeapCount; i++)
      if ((r->mem.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
            && (heap == VK_MAX_MEMORY_HEAPS || r->mem.memoryHeaps[i].size > r->mem.memoryHeaps[heap].size))
         heap = i;
   if (heap == VK_MAX_MEMORY_HEAPS)
      return 0;

   /* the extension's query is the physical device's: it only has to have it */
   if (r->props.apiVersion >= VK_API_VERSION_1_1 && enum_ext
         && enum_ext(vk->gpu, NULL, &n, NULL) == VK_SUCCESS && n != 0)
   {
      VkExtensionProperties *ext = (VkExtensionProperties*)malloc(n * sizeof(*ext));
      if (ext && enum_ext(vk->gpu, NULL, &n, ext) >= VK_SUCCESS)
         for (i = 0; i < n; i++)
            if (strcmp(ext[i].extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME) == 0)
            {
               get_mem2 = (PFN_vkGetPhysicalDeviceMemoryProperties2)
                  vk->get_instance_proc_addr(vk->instance, "vkGetPhysicalDeviceMemoryProperties2");
               break;
            }
      free(ext);
   }
   if (get_mem2)
   {
      memset(&budget, 0, sizeof(budget));
      budget.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;
      memset(&mem2, 0, sizeof(mem2));
      mem2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
      mem2.pNext = &budget;
      get_mem2(vk->gpu, &mem2);
      if (budget.heapBudget[heap] != 0)
         return budget.heapBudget[heap] > budget.heapUsage[heap]
            ? budget.heapBudget[heap] - budget.heapUsage[heap] : 0;
   }
   return r->mem.memoryHeaps[heap].size;
}

vkr_renderer *vkr_create_lent(const struct retro_hw_render_interface_vulkan *vk, const vkr_shader_config *cfg,
      const void *cache, size_t cache_size)
{
   vkr_renderer *r = (vkr_renderer*)calloc(1, sizeof(*r));
   PFN_vkGetPhysicalDeviceProperties get_props;
   PFN_vkGetPhysicalDeviceMemoryProperties get_mem;
   PFN_vkGetPhysicalDeviceFormatProperties get_format;
   PFN_vkGetPhysicalDeviceFeatures get_features;
   VkPhysicalDeviceFeatures feats;
   VkFormatProperties fp;
   VkFenceCreateInfo fi;
   VkPipelineCacheCreateInfo pc;
   VkSamplerCreateInfo sci;
   unsigned i;

   if (!r)
      return NULL;
   r->vk = vk;
   r->device = vk->device;
   r->cfg = *cfg;
   load_functions(r);
   get_props = (PFN_vkGetPhysicalDeviceProperties)vk->get_instance_proc_addr(vk->instance, "vkGetPhysicalDeviceProperties");
   get_mem = (PFN_vkGetPhysicalDeviceMemoryProperties)vk->get_instance_proc_addr(vk->instance, "vkGetPhysicalDeviceMemoryProperties");
   get_format = (PFN_vkGetPhysicalDeviceFormatProperties)vk->get_instance_proc_addr(vk->instance, "vkGetPhysicalDeviceFormatProperties");
   get_features = (PFN_vkGetPhysicalDeviceFeatures)vk->get_instance_proc_addr(vk->instance, "vkGetPhysicalDeviceFeatures");
   get_props(vk->gpu, &r->props);
   get_mem(vk->gpu, &r->mem);
   get_features(vk->gpu, &feats);

   /* (tools/ci: as a device without it, too) */
   r->eds = r->fn.CmdSetCullModeEXT != NULL && r->fn.CmdSetDepthCompareOpEXT != NULL
         && getenv("GLIDEN64_VULKAN_NO_EDS") == NULL;
   /* for tools/ci: every combiner through the generic shader */
   r->force_generic = getenv("GLIDEN64_VULKAN") != NULL && strcmp(getenv("GLIDEN64_VULKAN"), "generic") == 0;
   r->strict = getenv("GLIDEN64_VULKAN_STRICT") != NULL;
   r->max_sets = MAX_DESC_SETS;
   if (getenv("GLIDEN64_VULKAN_SETS"))
   {
      /* tools/ci: a pool that is soon spent */
      const int sets = atoi(getenv("GLIDEN64_VULKAN_SETS"));
      if (sets > 0 && sets < MAX_DESC_SETS)
         r->max_sets = (unsigned)sets;
   }
   if (getenv("GLIDEN64_VULKAN_NO_PREWARM"))
      r->listing = atoi(getenv("GLIDEN64_VULKAN_NO_PREWARM")) > 1 ? (unsigned)atoi(getenv("GLIDEN64_VULKAN_NO_PREWARM")) : 1;
   r->wait_client = getenv("PARALLEL_RDP_TEST_WAIT_PIPELINES") != NULL;
   r->strict_own = r->strict && strcmp(getenv("GLIDEN64_VULKAN_STRICT"), "own") == 0;
   /* tools/ci: GPUs without it take the other path, and it stays tested */
   r->eds3 = r->eds && r->fn.CmdSetColorBlendEnableEXT != NULL && gliden64_vulkan_has_dynamic_blend()
         && getenv("GLIDEN64_VULKAN_NO_EDS3") == NULL;
   get_format(vk->gpu, VK_FORMAT_D32_SFLOAT, &fp);
   r->depth_format = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
      ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_X8_D24_UNORM_PACK32;

   r->caps.max_texture_size = (int)r->props.limits.maxImageDimension2D;
   r->caps.max_anisotropy = feats.samplerAnisotropy ? r->props.limits.maxSamplerAnisotropy : 1.f;
   r->caps.memory_budget = memory_budget(r, vk);
   if (r->caps.memory_budget > (uint64_t)MAX_BLOCKS * BLOCK_BYTES)
      r->caps.memory_budget = (uint64_t)MAX_BLOCKS * BLOCK_BYTES;
   {
      /* the highest level below 16 every attachment kind supports */
      VkSampleCountFlags have = r->props.limits.framebufferColorSampleCounts
         & r->props.limits.framebufferDepthSampleCounts
         & r->props.limits.sampledImageColorSampleCounts;
      unsigned count;
      r->caps.max_samples = 1;
      for (count = 16; count > 1; count >>= 1)
         if (have & count)
         {
            r->caps.max_samples = (int)count;
            break;
         }
      /* a level the device lacks: the nearest one above, or the highest */
      if (r->cfg.msaa > 0 && !(have & (unsigned)r->cfg.msaa))
      {
         unsigned want = 2;
         while (want < 16 && (!(have & want) || want < (unsigned)r->cfg.msaa))
            want <<= 1;
         r->cfg.msaa = (have & want) ? (int)want : r->caps.max_samples;
         if (r->cfg.msaa <= 1)
            r->cfg.msaa = 0;
      }
   }
   /* 0: every line a quad. So where the blending is a pipeline's, too: no
    * pipelines of their own for lines */
   r->caps.max_line_width = feats.wideLines && r->eds3 ? r->props.limits.lineWidthRange[1] : 0.f;
   r->caps.storage_images = feats.fragmentStoresAndAtomics != 0;

   r->cfg.writers = cfg->writers && gliden64_vulkan_has_independent_blend();
   if (cfg->n64_depth_compare && !r->caps.storage_images)
      r->cfg.n64_depth_compare = 0;
   r->caps.n64_depth_compare = r->cfg.n64_depth_compare;

   r->fill_batch = 1;
   r->images = (vkr_image*)calloc(MAX_IMAGES, sizeof(vkr_image));
   r->image_free = (uint32_t*)malloc(MAX_IMAGES * sizeof(uint32_t));
   r->fbos = (vkr_fbo*)calloc(MAX_FBOS, sizeof(vkr_fbo));
   r->fbo_free = (uint32_t*)malloc(MAX_FBOS * sizeof(uint32_t));
   r->fbc = (vkr_fbc*)calloc(MAX_FB_CACHE, sizeof(vkr_fbc));
   r->stock = (vkr_stock*)calloc(MAX_STOCK, sizeof(vkr_stock));
   r->pipes = (pipe_entry*)calloc(MAX_PIPELINES, sizeof(pipe_entry));
   r->jobs = (pipe_job*)calloc(MAX_JOBS, sizeof(pipe_job));
   r->programs = (vkr_program*)calloc(MAX_PROGRAMS, sizeof(vkr_program));
   r->spans = (vkr_span*)malloc((size_t)MAX_BLOCKS * MAX_SPANS * sizeof(vkr_span));
   if (!r->spans || !r->images || !r->image_free || !r->fbos || !r->fbo_free || !r->fbc || !r->stock || !r->pipes || !r->jobs || !r->programs)
      goto fail;
   for (i = MAX_IMAGES - 1; i > 0; i--)
      r->image_free[r->n_image_free++] = i;
   for (i = MAX_FBOS - 1; i > 0; i--)
      r->fbo_free[r->n_fbo_free++] = i;
   for (i = 0; i < MAX_PIPELINES; i++)
      retro_atomic_int_init(&r->pipes[i].status, PS_EMPTY);

   mpsc_stack_init(&r->job_free_returned);
   retro_atomic_int_init(&r->job_count, 0);
   for (i = 0; i < MAX_JOBS; i++)
   {
      r->jobs[i].node.next = r->job_free;
      r->job_free = &r->jobs[i].node;
   }

   if (!spv_init(&r->worker_spv))
      goto fail;

   r->n_frames = vk->get_sync_index_mask(vk->handle) + 1;
   if (r->n_frames > MAX_FRAMES)
      r->n_frames = MAX_FRAMES;
   r->desc_cache = (desc_entry*)calloc((size_t)DESC_CACHE * r->n_frames, sizeof(desc_entry));
   if (!r->desc_cache)
      goto fail;
   for (i = 0; i < r->n_frames; i++)
   {
      r->frames[i].desc_cache = r->desc_cache + (size_t)DESC_CACHE * i;
      /* the cache's zeroed stamps are not this one */
      r->frames[i].set_stamp = 1;
   }
   /* GL's defaults, which GLideN64 relies on until it sets its own */
   r->enable[VKR_CAP_SCISSOR] = 0;
   r->scissor.extent.width = 32767;
   r->scissor.extent.height = 32767;
   r->viewport.width = 1.f;
   r->viewport.height = 1.f;
   r->viewport.maxDepth = 1.f;
   r->depth_write_on = 1;
   r->line_width = 1.f;
   r->serial = 0;

   memset(&fi, 0, sizeof(fi));
   fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
   for (i = 0; i < MAX_SUBMITS; i++)
      if (F(CreateFence)(r->device, &fi, NULL, &r->fences[i]) != VK_SUCCESS)
         goto fail;

   memset(&pc, 0, sizeof(pc));
   pc.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
   /* the driver takes its own copy of what it is lent */
   if (cache_fits(r, cache, cache_size))
   {
      pc.initialDataSize = cache_size;
      pc.pInitialData = cache;
      r->cache_size = cache_size;
      r->cache_hash = xxh3_64(cache, cache_size, 0);
   }
   F(CreatePipelineCache)(r->device, &pc, NULL, &r->cache);

   memset(&sci, 0, sizeof(sci));
   sci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
   sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
   sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
   sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
   sci.maxLod = 0.f;
   if (F(CreateSampler)(r->device, &sci, NULL, &r->samplers[0].s) != VK_SUCCESS)
      goto fail;
   r->samplers[0].key = 0xffffffffu;
   r->n_samplers = 1;
   make_samplers(r);

   r->folded = !r->eds3;
   if (!create_layouts(r) || !create_shaders(r))
      goto fail;
   for (i = 0; i < r->n_frames; i++)
      if (!create_frame(r, &r->frames[i]))
         goto fail;

   r->dummy_color = make_dummy(r, VKR_FMT_RGBA8, 1);
   r->dummy_uint = make_dummy(r, VKR_FMT_R32UI, 1);
   r->dummy_depth = make_dummy(r, VKR_FMT_R32F, 1);
   r->dummy_storage = make_dummy(r, VKR_FMT_R32F, 1);
   r->dummy_ms = r->cfg.msaa ? make_dummy(r, VKR_FMT_RGBA8, (unsigned)r->cfg.msaa) : 0;
   /* storage images live in GENERAL */
   if (r->cfg.n64_depth_compare)
   {
      vkr_image *d = &r->images[r->dummy_storage];
      fills_record(r);
      image_barrier(r, r->xfer, d->image, VK_IMAGE_ASPECT_COLOR_BIT, d->layout, VK_IMAGE_LAYOUT_GENERAL);
      d->layout = VK_IMAGE_LAYOUT_GENERAL;
   }

   r->worker = rdp_worker_new(NULL, pipeline_work, r, RDP_WORKER_COMPILES);
   if (!r->worker)
      goto fail;
   create_depth_resolve_pass(r);
   prewarm(r);
   return r;

fail:
   vkr_destroy(r);
   return NULL;
}

/* stop admitting, join, drain, then destroy, the pipeline cache handed
 * back when @cache, or saved at its path */
static void destroy(vkr_renderer *r, void **cache, size_t *size, int *changed)
{
   unsigned i;

   if (!r)
      return;
   if (r->worker)
      rdp_worker_free(r->worker);
   if (r->device)
   {
      /* (the queue is the frontend's too: not waited for while it submits) */
      r->vk->lock_queue(r->vk->handle);
      F(DeviceWaitIdle)(r->device);
      r->vk->unlock_queue(r->vk->handle);
      if (cache)
         *cache = take_cache(r, size, changed);
   }

   upscaler_images_free(r, &r->up_spare, 1);
   for (i = 0; i < r->n_frames; i++)
   {
      vkr_frame *f = &r->frames[i];
      unsigned g;
      for (g = 0; g < f->n_garbage; g++)
         retire(r, f, g);
      f->n_garbage = 0;
      if (f->win_fb != VK_NULL_HANDLE)
         F(DestroyFramebuffer)(r->device, f->win_fb, NULL);
      if (f->win_view != VK_NULL_HANDLE)
         F(DestroyImageView)(r->device, f->win_view, NULL);
      if (f->win_image != VK_NULL_HANDLE)
         F(DestroyImage)(r->device, f->win_image, NULL);
      if (f->win_mem != VK_NULL_HANDLE)
         F(FreeMemory)(r->device, f->win_mem, NULL);
      upscaler_images_free(r, &f->up, 1);
      if (f->dpool != VK_NULL_HANDLE)
         F(DestroyDescriptorPool)(r->device, f->dpool, NULL);
      if (f->pool != VK_NULL_HANDLE)
         F(DestroyCommandPool)(r->device, f->pool, NULL);
      if (f->ring != VK_NULL_HANDLE)
         F(DestroyBuffer)(r->device, f->ring, NULL);
      if (f->ring_mem != VK_NULL_HANDLE)
         F(FreeMemory)(r->device, f->ring_mem, NULL);
   }

   if (r->images)
      for (i = 1; i < MAX_IMAGES; i++)
         if (r->images[i].live)
         {
            if (r->images[i].view != VK_NULL_HANDLE)
               F(DestroyImageView)(r->device, r->images[i].view, NULL);
            if (r->images[i].image != VK_NULL_HANDLE)
               F(DestroyImage)(r->device, r->images[i].image, NULL);
         }
   if (r->fbc)
      for (i = 0; i < MAX_FB_CACHE; i++)
         if (r->fbc[i].kind != FBC_EMPTY)
            F(DestroyFramebuffer)(r->device, r->fbc[i].fb, NULL);
   if (r->stock)
      for (i = 0; i < r->n_stock; i++)
      {
         F(DestroyImageView)(r->device, r->stock[i].view, NULL);
         F(DestroyImage)(r->device, r->stock[i].image, NULL);
      }
   if (r->pipes)
      for (i = 0; i < MAX_PIPELINES; i++)
         if (r->pipes[i].pipeline != VK_NULL_HANDLE)
            F(DestroyPipeline)(r->device, r->pipes[i].pipeline, NULL);
   if (r->depth_resolve_rp != VK_NULL_HANDLE)
      F(DestroyRenderPass)(r->device, r->depth_resolve_rp, NULL);
   for (i = 0; i < 4; i++)
   {
      if (r->up_solid[i] != VK_NULL_HANDLE)
         F(DestroyPipeline)(r->device, r->up_solid[i], NULL);
      if (r->up_writer[i] != VK_NULL_HANDLE)
         F(DestroyPipeline)(r->device, r->up_writer[i], NULL);
      if (r->up_over[i] != VK_NULL_HANDLE)
         F(DestroyPipeline)(r->device, r->up_over[i], NULL);
   }
   if (r->up_dpool != VK_NULL_HANDLE)
      F(DestroyDescriptorPool)(r->device, r->up_dpool, NULL);
   if (r->up_writer_layout != VK_NULL_HANDLE)
      F(DestroyPipelineLayout)(r->device, r->up_writer_layout, NULL);
   if (r->up_set_layout != VK_NULL_HANDLE)
      F(DestroyDescriptorSetLayout)(r->device, r->up_set_layout, NULL);
   for (i = 0; i < 4; i++)
      if (r->up_pipe[i] != VK_NULL_HANDLE)
         F(DestroyPipeline)(r->device, r->up_pipe[i], NULL);
   if (r->up_layout != VK_NULL_HANDLE)
      F(DestroyPipelineLayout)(r->device, r->up_layout, NULL);
   if (r->up_seen != VK_NULL_HANDLE)
      F(DestroyPipeline)(r->device, r->up_seen, NULL);
   if (r->up_steps != VK_NULL_HANDLE)
      F(DestroyPipeline)(r->device, r->up_steps, NULL);
   if (r->up_beside != VK_NULL_HANDLE)
      F(DestroyPipeline)(r->device, r->up_beside, NULL);
   if (r->up_rp != VK_NULL_HANDLE)
      F(DestroyRenderPass)(r->device, r->up_rp, NULL);
   if (r->up_over_rp != VK_NULL_HANDLE)
      F(DestroyRenderPass)(r->device, r->up_over_rp, NULL);
   if (r->up_seen_rp != VK_NULL_HANDLE)
      F(DestroyRenderPass)(r->device, r->up_seen_rp, NULL);
   if (r->up_steps_rp != VK_NULL_HANDLE)
      F(DestroyRenderPass)(r->device, r->up_steps_rp, NULL);
   for (i = 0; i < r->n_rps; i++)
   {
      F(DestroyRenderPass)(r->device, r->rps[i].rp, NULL);
      if (r->rps[i].rp_ro != VK_NULL_HANDLE)
         F(DestroyRenderPass)(r->device, r->rps[i].rp_ro, NULL);
   }
   for (i = 0; i < r->n_samplers; i++)
      F(DestroySampler)(r->device, r->samplers[i].s, NULL);
   for (i = 0; i < SAMPLER_SLOTS; i++)
      if (r->sampler_slot[i] != VK_NULL_HANDLE)
         F(DestroySampler)(r->device, r->sampler_slot[i], NULL);
   for (i = 0; i < VKR_VS_COUNT; i++)
      if (r->vs[i] != VK_NULL_HANDLE)
         F(DestroyShaderModule)(r->device, r->vs[i], NULL);
   for (i = 0; r->folded && i < VKR_VS_COUNT; i++)
      if (r->fixed_vs[i] != VK_NULL_HANDLE)
         F(DestroyShaderModule)(r->device, r->fixed_vs[i], NULL);
   for (i = 0; i < VKR_FS_COUNT; i++)
      if (r->special_fs[i] != VK_NULL_HANDLE)
         F(DestroyShaderModule)(r->device, r->special_fs[i], NULL);
   if (r->generic_fs != VK_NULL_HANDLE)
      F(DestroyShaderModule)(r->device, r->generic_fs, NULL);
   if (r->layout != VK_NULL_HANDLE)
      F(DestroyPipelineLayout)(r->device, r->layout, NULL);
   if (r->set_layout != VK_NULL_HANDLE)
      F(DestroyDescriptorSetLayout)(r->device, r->set_layout, NULL);
   if (r->cache != VK_NULL_HANDLE)
      F(DestroyPipelineCache)(r->device, r->cache, NULL);
   for (i = 0; i < MAX_SUBMITS; i++)
      if (r->fences[i] != VK_NULL_HANDLE)
         F(DestroyFence)(r->device, r->fences[i], NULL);
   for (i = 0; i < r->n_blocks; i++)
      F(FreeMemory)(r->device, r->blocks[i].mem, NULL);
   free(r->spans);
   spv_free(&r->worker_spv);
   free(r->images);
   free(r->image_free);
   free(r->fbos);
   free(r->fbc);
   free(r->stock);
   free(r->fbo_free);
   free(r->pipes);
   free(r->desc_cache);
   free(r->jobs);
   free(r->programs);
   free(r);
}

void vkr_destroy(vkr_renderer *r)
{
   destroy(r, NULL, NULL, NULL);
}

void *vkr_destroy_taking_cache(vkr_renderer *r, size_t *size, int *changed)
{
   void *cache = NULL;
   *size = 0;
   *changed = 0;
   destroy(r, &cache, size, changed);
   return cache;
}
