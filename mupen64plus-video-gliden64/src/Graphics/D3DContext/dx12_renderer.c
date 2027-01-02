/* The vkr_* renderer on the frontend's D3D12 device. C89.
 *
 * The shaders are the Vulkan backend's SPIR-V, translated to DXIL by
 * spv_dxil.c: GLideN64, Glide64, Rice and glN64 draw the same here as
 * they do there. Vertices, indices, uniforms and texels are written once,
 * in their final form, into rings in upload heaps the GPU reads from; a
 * ring's memory is written again once the fence says the lists that read
 * it have run, which is polled, not waited for. Images are placed in
 * heaps made at load (vkr_reserve) and keep one descriptor each in a
 * shader-visible heap for as long as they live, so binding one copies
 * nothing: a root table a unit points at it.
 *
 * A draw never waits for a pipeline state. D3D12 has one for every blend,
 * depth and cull state a shader draws with, so they are keyed and built
 * as vk_renderer.c builds Vulkan's without dynamic state: on a worker
 * thread, a combiner's own while the generic shader's draws in its place.
 * The generic and special shaders' are built at creation, for every state
 * there is (vkr_states.h) and every one an earlier session drew with, which
 * the cache handed back at the end lists, ahead of the pipeline library they
 * are then loaded from: no draw is left out. Depth bias is dynamic where the device has it (RSSetDepthBias),
 * else one more part of the key.
 *
 * Commands are recorded into one list and submitted on the frontend's
 * queue when the frame is handed over (or a reader waits). Under
 * interface version 2 the frame is one texture per sync index, handed
 * over with the fence its commands signal; under version 1 it is one
 * texture the frontend copies inside video_refresh.
 *
 * Offscreen targets keep the Vulkan backend's layout (GL's: row 0 is the
 * bottom of the picture); the window is top-down. The shaders negate y
 * and multiply it by a constant (b2) that is 1 for offscreen targets and
 * -1 for the window. */

#if defined(HAVE_VKR_D3D12) && defined(_WIN32)

#define COBJMACROS
#define CINTERFACE
#include <d3d12.h>
#include <dxgi1_4.h>

#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <libretro.h>
#include <libretro_d3d12.h>
#include <retro_atomic.h>
#include <queues/mpsc_stack.h>
#include <rdp_worker.h>

#define VKR_NAME(n) vkr_d3d12_##n
#include "vkr_names.h"
#include "vk_renderer.h"
#include "vkr_backend.h"
#include "dx_shader.h"
#include "../VulkanContext/vkr_states.h"
#include "dx_quads.h"

/* ---- capacity: fixed at creation ---- */
#define D12_MAX_IMAGES     8192
#define D12_MAX_SLOTS      (D12_MAX_IMAGES + 4096)  /* resources alive, those let go among them */
#define D12_MAX_FBOS       4096
#define D12_MAX_STOCK      1024
#define D12_MAX_PROGRAMS   4096
#define D12_MAX_JOBS       512
#define D12_MAX_PIPELINES  (1 << 15)
#define D12_MAX_FRAMES     16
/* an image format of the renderer's own, after its clients': the motion
 * vectors a frontend's temporal upscaler is given */
#define D12_FMT_MOTION     VKR_FMT_COUNT
/* what a frame brings such an upscaler */
enum { D12_UP_MOTION = 0, D12_UP_MASK, D12_UP_DEPTH,
   D12_UP_STEPS, /* the depth as it is handed over (DXQ_MOTION_STEPS_FS) */
   D12_UP_COUNT };
/* read by any shader, ours or a frontend's */
#define D12_STATE_READ     ((uint32_t)(D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE \
         | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE))
#define D12_MAX_ALLOCATORS 8
#define D12_MAX_SUBMITS    64
#define D12_MAX_GARBAGE    4096
#define D12_MAX_SAMPLERS   256
#define D12_SAMPLER_SLOTS  256
#define D12_MAX_ANISO      64
#define D12_MAX_BIAS       8
#define D12_MAX_BLOCKS     16
#define D12_MAX_SPANS      2048
/* the uploads that go ahead of a list's draws; past them they go among those */
#define D12_MAX_FILLS      1024
#define D12_BLOCK_BYTES    ((UINT64)128 * 1024 * 1024)
#define D12_GEO_BYTES      (32u * 1024 * 1024)
#define D12_CB_BYTES       (8u * 1024 * 1024)
#define D12_UP_BYTES       (32u * 1024 * 1024)
#define D12_CHUNK_BYTES    (4u * 1024 * 1024)
#define D12_CB_ALIGN       256u
#define D12_VALUES_BYTES   (((unsigned)sizeof(CombinerValues) + 255u) & ~255u)
#define D12_PUSH_BYTES     256u
#define D12_NO_HOLD        (~(uint64_t)0)

/* registers: the combined samplers' bindings less one, the depth images'
 * UAVs, the push block, the values, the flip */
#define D12_UAV_Z     1
#define D12_UAV_DZ    2
#define D12_CB_PUSH   0
#define D12_CB_VALUES 1
#define D12_CB_FLIP   2
#define D12_UNITS     (VKR_BIND_DEPTH_Z - VKR_BIND_TEX0)

/* root parameters */
#define D12_ROOT_PUSH    0
#define D12_ROOT_VALUES  1
#define D12_ROOT_FLIP    2
#define D12_ROOT_SRV     3
#define D12_ROOT_SAMPLER (D12_ROOT_SRV + D12_UNITS)
#define D12_ROOT_UAV     (D12_ROOT_SAMPLER + D12_UNITS)
#define D12_ROOT_COUNT   (D12_ROOT_UAV + 2)

/* a render target's format, in a pipeline's key */
enum { D12_RT_NONE = 0, D12_RT_RGBA8, D12_RT_R8, D12_RT_R32F, D12_RT_COUNT };

/* Methods the oldest headers the core builds with do not declare, and the
 * ones that return a structure (which C callers of those headers get
 * wrong), called by their place in the interface: these are fixed for
 * good by the interface's identifier. */
typedef void (*d12_method)(void);
#define D12_METHOD(obj, slot) ((d12_method)(*(FARPROC**)(obj))[slot])
#define D12_SLOT_HEAP_CPU_START        9   /* ID3D12DescriptorHeap */
#define D12_SLOT_HEAP_GPU_START        10
#define D12_SLOT_DEVICE_ALLOC_INFO     25  /* ID3D12Device::GetResourceAllocationInfo */
#define D12_SLOT_DEVICE_ADAPTER_LUID   43  /* ID3D12Device::GetAdapterLuid */
#define D12_SLOT_LIBRARY_STORE         8   /* ID3D12PipelineLibrary */
#define D12_SLOT_LIBRARY_LOAD_GRAPHICS 9
#define D12_SLOT_LIBRARY_SIZE          11
#define D12_SLOT_LIBRARY_SERIALIZE     12
#define D12_SLOT_LIST9_DEPTH_BIAS      82  /* ID3D12GraphicsCommandList9::RSSetDepthBias */
#define D12_FEATURE_OPTIONS13          42  /* its first BOOL: copies of any row pitch */
#define D12_FEATURE_OPTIONS16          45  /* its first BOOL: dynamic depth bias */
#define D12_PSO_FLAG_DYNAMIC_DEPTH_BIAS 0x4

typedef D3D12_CPU_DESCRIPTOR_HANDLE *(STDMETHODCALLTYPE *d12_cpu_start_fn)(ID3D12DescriptorHeap*, D3D12_CPU_DESCRIPTOR_HANDLE*);
typedef D3D12_GPU_DESCRIPTOR_HANDLE *(STDMETHODCALLTYPE *d12_gpu_start_fn)(ID3D12DescriptorHeap*, D3D12_GPU_DESCRIPTOR_HANDLE*);
typedef D3D12_RESOURCE_ALLOCATION_INFO *(STDMETHODCALLTYPE *d12_alloc_info_fn)(ID3D12Device*,
      D3D12_RESOURCE_ALLOCATION_INFO*, UINT, UINT, const D3D12_RESOURCE_DESC*);
typedef LUID *(STDMETHODCALLTYPE *d12_luid_fn)(ID3D12Device*, LUID*);
typedef HRESULT (STDMETHODCALLTYPE *d12_lib_store_fn)(IUnknown*, LPCWSTR, ID3D12PipelineState*);
typedef HRESULT (STDMETHODCALLTYPE *d12_lib_load_fn)(IUnknown*, LPCWSTR, const D3D12_GRAPHICS_PIPELINE_STATE_DESC*,
      REFIID, void**);
typedef SIZE_T (STDMETHODCALLTYPE *d12_lib_size_fn)(IUnknown*);
typedef HRESULT (STDMETHODCALLTYPE *d12_lib_serialize_fn)(IUnknown*, void*, SIZE_T);
typedef void (STDMETHODCALLTYPE *d12_depth_bias_fn)(IUnknown*, FLOAT, FLOAT, FLOAT);

static const GUID d12_iid_resource = { 0x696442be, 0xa72e, 0x4059, { 0xbc, 0x79, 0x5b, 0x5c, 0x98, 0x04, 0x0f, 0xad } };
static const GUID d12_iid_heap = { 0x6b3b2502, 0x6e51, 0x45b3, { 0x90, 0xee, 0x98, 0x84, 0x26, 0x5e, 0x8d, 0xf3 } };
static const GUID d12_iid_descriptor_heap = { 0x8efb471d, 0x616c, 0x4f49, { 0x90, 0xf7, 0x12, 0x7b, 0xb7, 0x63, 0xfa, 0x51 } };
static const GUID d12_iid_list = { 0x5b160d0f, 0xac1b, 0x4185, { 0x8b, 0xa8, 0xb3, 0xae, 0x42, 0xa5, 0xa4, 0x55 } };
static const GUID d12_iid_list9 = { 0x34ed2808, 0xffe6, 0x4c2b, { 0xb1, 0x1a, 0xca, 0xbd, 0x2b, 0x0c, 0x59, 0xe1 } };
static const GUID d12_iid_root_signature = { 0xc54a6b66, 0x72df, 0x4ee8, { 0x8b, 0xe5, 0xa9, 0x46, 0xa1, 0x42, 0x92, 0x14 } };
static const GUID d12_iid_pipeline_state = { 0x765a30f3, 0xf624, 0x4c6f, { 0xa8, 0x28, 0xac, 0xe9, 0x48, 0x62, 0x24, 0x45 } };
static const GUID d12_iid_fence = { 0x0a753dcf, 0xc4d8, 0x4b91, { 0xad, 0xf6, 0xbe, 0x5a, 0x60, 0xd9, 0x5a, 0x76 } };
static const GUID d12_iid_allocator = { 0x6102dee4, 0xaf59, 0x4b09, { 0xb9, 0x99, 0xb4, 0x4d, 0x73, 0xf0, 0x9b, 0x24 } };
static const GUID d12_iid_device1 = { 0x77acce80, 0x638e, 0x4e65, { 0x88, 0x95, 0xc1, 0xf2, 0x33, 0x86, 0x86, 0x3e } };
static const GUID d12_iid_pipeline_library = { 0xc64226a8, 0x9201, 0x46af, { 0xb4, 0xcc, 0x53, 0xfb, 0x9f, 0xf7, 0x41, 0x4f } };
static const GUID d12_iid_factory1 = { 0x770aae78, 0xf26f, 0x4dba, { 0xa8, 0x29, 0x25, 0x3c, 0x83, 0xd1, 0xb3, 0x87 } };
static const GUID d12_iid_adapter3 = { 0x645967a4, 0x1392, 0x4310, { 0xa7, 0x98, 0x80, 0x53, 0xce, 0x3e, 0x93, 0xfd } };

typedef struct d12_span { UINT64 offset, size; } d12_span;

typedef struct d12_block
{
   ID3D12Heap *heap;
   UINT64      size;
   int         kind;     /* 0: textures, 1: render targets and depth */
   d12_span   *free_spans;
   unsigned    n_free;
} d12_block;

/* An image's resource: where it is placed, its descriptors' slot (the
 * same in each heap) and the state it was last left in */
typedef struct d12_tex
{
   ID3D12Resource *res;
   UINT64   mem_offset, mem_size;
   int      mem_block;
   uint32_t slot;
   uint32_t state;
   uint16_t w, h;
   uint8_t  samples, levels, is_depth, has_rtv, has_uav;
   int      fmt;
   UINT64   used;        /* the last list with it in, by the value it signals */
   UINT64   filled;      /* and the last one a fill of it goes ahead of */
} d12_tex;

/* An upload of an image nothing in the list being recorded has used */
typedef struct d12_fill
{
   ID3D12Resource *res;
   uint32_t from;        /* the state it is in; D12_FILL_AGAIN: the fill before is of it too */
   unsigned level, x, y;
   D3D12_PLACED_SUBRESOURCE_FOOTPRINT at;
} d12_fill;
#define D12_FILL_AGAIN    (~(uint32_t)0)

typedef struct d12_image
{
   d12_tex  t;
   uint16_t sampler;     /* its slot in the sampler heap */
   uint8_t  live, attached;
   int      filter_mag, filter_min, filter_mip, wrap_s, wrap_t;
   float    max_lod, aniso;
   unsigned writer;      /* the image of who wrote its pixels, once drawn into so */
} d12_image;

typedef struct d12_fbo
{
   unsigned color, depth;
   uint8_t  live;
} d12_fbo;

typedef struct d12_garbage
{
   IUnknown *obj;
   UINT64    value;      /* gone once the fence has it */
   UINT64    mem_offset, mem_size;
   int       mem_block;  /* -1: no memory of a block */
   uint32_t  slot;       /* 0: none */
} d12_garbage;

/* Written once, read by the GPU: positions count up for good, the place
 * being the position modulo the size. What lies between tail and head is
 * not written again. */
typedef struct d12_ring
{
   ID3D12Resource *buf;
   uint8_t *map;
   UINT64   va;
   size_t   bytes;
   uint64_t head, tail;
   uint64_t hold;        /* the tail stays at or before this */
} d12_ring;

typedef struct d12_submit
{
   UINT64   value;
   uint64_t geo, cb, up;
} d12_submit;

typedef struct d12_code
{
   uint8_t *data;
   size_t   size;
   uint64_t tag;         /* names it in the pipeline library */
} d12_code;

/* D12_PS_LISTED: only with GLIDEN64_D3D12_NO_PREWARM, for tools/ci on a software
 * driver, which takes megabytes and a tenth of a second for each: known at
 * load and built when it is drawn with, waited for. What is not listed is
 * still missed. */
enum { D12_PS_EMPTY = 0, D12_PS_PENDING, D12_PS_READY, D12_PS_FAILED, D12_PS_LISTED };

typedef struct d12_pipe
{
   uint64_t key;
   uint32_t prog;
   uint32_t used;
   ID3D12PipelineState *pso;
   retro_atomic_int_t status;
} d12_pipe;

struct vkr_program
{
   vkr_renderer *r;
   uint32_t id;
   vkr_combiner_desc desc;
   int  rect;
   int  vs_kind, fs_kind;
   int  is_special;
   int  is_client;
   d12_code client_vs;       /* a client's own, or its fallback's */
   int  owns_vs;
   vkr_client_layout layout;
   vkr_client_writer write_fs;
   int  client_key[VKR_CLIENT_KEY];
   vkr_program *fallback;
   float special[4];
   /* made by the worker with the program's first pipeline, read by it only */
   d12_code fs;
   int  fs_failed;
   /* the values this frame: where in the ring, and a copy to compare */
   CombinerValues last;
   size_t   last_bytes;
   uint32_t slot_offset;
   uint32_t slot_stamp;
   int      has_slot;
   int      in_pool;
};

typedef struct d12_job
{
   mpsc_stack_node_t node;
   d12_pipe    *entry;
   vkr_program *program;     /* NULL: the fixed shaders below */
   const d12_code *vs, *fs;
   uint64_t     key;
} d12_job;

struct vkr_readback
{
   uint8_t         backend;  /* first: vkr_dispatch.c reads it */
   ID3D12Resource *buf;
   uint8_t        *map;
   size_t          buf_bytes;
   unsigned        x, y, w, h, bpp, pitch;
   int             whole;    /* the image was copied whole: x and y are in it */
   uint8_t        *data;     /* tight rows, where the copy's are not */
   const uint8_t  *rows;     /* what vkr_readback_data lends */
   size_t          bytes;
   UINT64          value;
   int             pending;
};

/* what a pipeline state is built from, packed into its key */
typedef struct d12_state
{
   unsigned blend_en : 1, src : 4, dst : 4, src_a : 4, dst_a : 4, no_rgb : 1, no_alpha : 1;
   unsigned cull : 2, depth_clamp : 1, depth_test : 1, depth_write : 1, depth_cmp : 2;
   unsigned rect : 1, lines : 1;
   unsigned rt : 2, has_depth : 1, multisampled : 1;
   unsigned bias : 4;
   unsigned writer : 1;    /* with who wrote each pixel as the second colour */
   unsigned padding : 27;
} d12_state;

/* the push block: the shaders' own, and what a draw says of its writer */
typedef struct d12_push
{
   vkr_push draw;
   float    writer[VKR_PUSH_WRITER_FLOATS];
} d12_push;

/* the motion pass's shaders and pipeline states: by the primitives'
 * outlines; by those that are solid; and by who wrote each pixel */
enum { D12_MOTION_OUTLINES = 0, D12_MOTION_SOLID, D12_MOTION_WRITER,
   /* of what may be seen through: its motion, and the mask alone, the largest kept */
   D12_MOTION_OVER, D12_MOTION_SEEN,
   D12_MOTION_STEPS, /* and the depth handed over */
   D12_MOTION_BESIDE, /* and the mask of what goes with something nearer */
   D12_MOTION_COUNT };

struct vkr_renderer
{
   uint8_t backend;   /* first: vkr_dispatch.c reads it */
   const struct retro_hw_render_interface_d3d12 *d3d;
   ID3D12Device       *dev;
   ID3D12CommandQueue *queue;
   int v2;
   vkr_shader_config cfg;
   vkr_caps caps;
   int free_pitch;           /* copies from a buffer take any row pitch */
   int force_generic;

   /* commands */
   ID3D12GraphicsCommandList *list;
   /* and one that runs before it: the uploads, one barrier before and one
    * after for all of them */
   ID3D12GraphicsCommandList *ahead;
   d12_fill *fills;
   D3D12_RESOURCE_BARRIER *fill_barriers;
   unsigned n_fills;
   IUnknown *list9;          /* dynamic depth bias; NULL: in the key */
   struct { ID3D12CommandAllocator *a; UINT64 value; } allocators[D12_MAX_ALLOCATORS];
   unsigned n_allocators, allocator;
   ID3D12Fence *fence;
   HANDLE   fence_event;
   UINT64   submitted;       /* the value the last submit signals */
   int      recording;
   d12_submit submits[D12_MAX_SUBMITS];
   unsigned submit_head, submit_tail;
   d12_garbage *garbage;
   unsigned garbage_head, garbage_tail, garbage_cap;
   unsigned stock_cap;       /* images let go of that are kept for the next of their shape */

   /* descriptors */
   ID3D12RootSignature *root;
   ID3D12DescriptorHeap *srv_heap, *sampler_heap, *rtv_heap, *dsv_heap;
   SIZE_T srv_cpu, sampler_cpu, rtv_cpu, dsv_cpu;
   UINT64 srv_gpu, sampler_gpu;
   UINT   srv_step, sampler_step, rtv_step, dsv_step;
   uint32_t *slot_free;
   unsigned  n_slot_free;

   /* memory */
   d12_block blocks[D12_MAX_BLOCKS];
   d12_span *spans;
   unsigned  n_blocks;
   int       reserved;
   unsigned  grown;
   int       strict;
   unsigned  listing, listed; /* D12_PS_LISTED */

   /* shaders */
   void *scratch, *worker_scratch;
   spv_module spv, worker_spv;
   dx_bindings bindings;
   dx_blob blob, worker_blob;
   d12_code vs[VKR_VS_COUNT];
   d12_code generic_fs;
   d12_code fixed_vs[VKR_VS_COUNT]; /* vs, told what the pipelines they are in have not */
   d12_code special_fs[VKR_FS_COUNT];
   d12_code quad_vs;
   d12_code quad_fs[DXQ_COUNT];
   ID3D12PipelineState *quad_pso[DXQ_COUNT][D12_RT_COUNT][2][2][4];
   /* a frontend's temporal upscaler: the motion pass's shaders, and its
    * pipeline states by depth test (bit 0) and depth write (bit 1) */
   d12_code upscaler_vs[D12_MOTION_COUNT], upscaler_fs[D12_MOTION_COUNT];
   ID3D12PipelineState *upscaler_pso[D12_MOTION_COUNT][4];
   int       upscaler_ready;
   /* who wrote each pixel, kept while an upscaler takes the frames: the
    * pass that goes by it can be drawn; it is kept; its pipelines are made;
    * the draw's name */
   int       writers_ready, writers, writers_awaited;
   unsigned  writer_name;
   struct retro_hw_upscaler_inputs upscaler_inputs;
   IUnknown *library;        /* ID3D12PipelineLibrary; NULL: none */
   void     *library_blob;   /* what it was made from, kept for it */
   int       library_changed;
   unsigned  states_lent;    /* the states the cache lent listed */
   int       wait_fixed;     /* tools: a pipeline not built yet is waited for */
   int       dynamic_bias;
   struct { float units, factor; } bias[D12_MAX_BIAS];
   unsigned n_bias;

   /* objects */
   d12_image *images;
   uint32_t  *image_free;
   unsigned   n_image_free;
   d12_fbo   *fbos;
   uint32_t  *fbo_free;
   unsigned   n_fbo_free;
   d12_tex   *stock;
   unsigned   n_stock;
   vkr_shape_made_t shape_made;
   void *shape_made_ctx;
   uint16_t sampler_slot[D12_SAMPLER_SLOTS];   /* slot + 1 */
   struct { uint32_t key; float max_lod, aniso; uint16_t slot; } aniso_samplers[D12_MAX_ANISO];
   unsigned n_aniso, n_samplers;
   uint16_t point_clamp, linear_clamp;
   unsigned dummy_color, dummy_ms, dummy_uint, dummy_depth, dummy_storage;

   /* rings */
   d12_ring geo, cb, up;
   const uint8_t *lent_last; /* the last texels lent */
   uint32_t stamp;           /* the values' slots: of this round of the ring */

   /* frames */
   d12_tex   frames[D12_MAX_FRAMES];
   d12_tex   upscaler_tex[D12_MAX_FRAMES][D12_UP_COUNT];
   d12_tex   upscaler_spare[D12_UP_COUNT];
   int       upscaler_stepped; /* the depth handed over is the one in steps */
   unsigned  upscaler_before; /* the frame whose mask is of the frame before the next, plus 1 */
   unsigned  n_frames;
   d12_tex  *f;
   int       window_wait;    /* a frame was handed over: wait for the next index */
   unsigned  window_w, window_h, presented_w, presented_h;

   /* the worker */
   rdp_worker_t *worker;
   d12_job *jobs;
   mpsc_stack_t job_free_returned;
   mpsc_stack_node_t *job_free;
   retro_atomic_int_t job_count;
   d12_pipe *pipes;
   vkr_program *programs;
   unsigned n_programs;
   uint32_t next_program;

   /* state, as vk_renderer.c keeps it */
   int enable[5];
   int depth_clamp, clip;
   int depth_write_on, cull_mode, depth_cmp;
   int blend_src, blend_dst, blend_src_a, blend_dst_a;
   int no_rgb, no_alpha;
   float vp[4];          /* x y w h, GL's */
   int   sc[4];          /* x y w h, GL's */
   float blend_color[4];
   float bias_factor, bias_units;
   unsigned bound[VKR_BIND_COUNT];
   unsigned read_fbo, draw_fbo;
   vkr_program *current;
   uint32_t values_offset;
   int depth_ro;
   float jitter[2];

   /* the draw's targets, for its pipeline's key */
   unsigned target_rt, target_depth, target_ms;
   const d12_tex *target_color_tex, *target_depth_tex;
   d12_tex *target_writer;

   /* what the list has: set again when it changed or the list is new */
   int dirty_targets, dirty_vp;
   uint32_t set_writer;
   uint32_t set_rtv, set_dsv;        /* slots; the read-only view is slot | 0x80000000 */
   uint32_t set_uav[2];
   uint32_t set_srv[D12_UNITS];
   uint32_t set_smp[D12_UNITS];
   float set_blend_color[4];
   int   set_blend_color_valid;
   float set_bias[2];
   int   set_bias_valid;
   ID3D12PipelineState *set_pso;
   int set_topology;
   UINT64 set_vb_offset;
   UINT set_vb_stride;
   int set_ib;
   int set_flip;
   uint32_t set_values, set_push;
   d12_push push;          /* what the push block has, as last written */
   int push_valid;
   uint32_t push_offset;
   uint64_t vb_at, ib_at;  /* positions in the vertex ring */
   uint64_t open_at, open_end;
   int open_valid;
   vkr_rect_vertex *quad_vertices;
   uint64_t quad_at;
};

/* ---- formats ---- */

/* what an image is made as (@view 0), read as (1) and drawn into as (2) */
static DXGI_FORMAT dxgi_format(int fmt, int view)
{
   switch (fmt)
   {
      case VKR_FMT_RGBA8:
      case VKR_FMT_RGB8:     return DXGI_FORMAT_R8G8B8A8_UNORM;
      case VKR_FMT_L8:
      case VKR_FMT_I8:
      case VKR_FMT_R8:       return DXGI_FORMAT_R8_UNORM;
      case VKR_FMT_LA8:      return DXGI_FORMAT_R8G8_UNORM;
      case VKR_FMT_RGBA4:
      case VKR_FMT_ARGB4444: return DXGI_FORMAT_B4G4R4A4_UNORM;
      case VKR_FMT_RGB5A1:
      case VKR_FMT_ARGB1555: return DXGI_FORMAT_B5G5R5A1_UNORM;
      case VKR_FMT_RGB565:   return DXGI_FORMAT_B5G6R5_UNORM;
      case VKR_FMT_BGRA8:    return DXGI_FORMAT_B8G8R8A8_UNORM;
      case VKR_FMT_R16F:     return DXGI_FORMAT_R16_FLOAT;
      case VKR_FMT_R32F:     return DXGI_FORMAT_R32_FLOAT;
      case VKR_FMT_R32UI:    return DXGI_FORMAT_R32_UINT;
      case VKR_FMT_R16UI:    return DXGI_FORMAT_R16_UINT;
      case D12_FMT_MOTION:   return DXGI_FORMAT_R16G16_FLOAT;
      case VKR_FMT_DEPTH:    return view == 0 ? DXGI_FORMAT_R32_TYPELESS
                                : view == 1 ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_D32_FLOAT;
      default: break;
   }
   return DXGI_FORMAT_R8G8B8A8_UNORM;
}

/* Which of the memory's components, or 0 (4) or 1 (5), a view reads as
 * red, green, blue and alpha: what Vulkan's views swizzle, so texels are
 * kept as they are given. */
#define D12_MAPPING(a, b, c, d) ((UINT)((a) | (b) << 3 | (c) << 6 | (d) << 9 | 1 << 12))
static UINT component_mapping(int fmt)
{
   switch (fmt)
   {
      case VKR_FMT_RGB8:  return D12_MAPPING(0, 1, 2, 5);
      case VKR_FMT_L8:    return D12_MAPPING(0, 0, 0, 5);
      case VKR_FMT_I8:    return D12_MAPPING(0, 0, 0, 0);
      case VKR_FMT_LA8:   return D12_MAPPING(0, 0, 0, 1);
      /* R G B A from the top nibble down, in a format with A R G B there */
      case VKR_FMT_RGBA4: return D12_MAPPING(3, 0, 1, 2);
      default: break;
   }
   return D12_MAPPING(0, 1, 2, 3);
}

/* bytes a texel takes, as the caller gives it and as the image has it */
static unsigned texel_bytes(int fmt)
{
   switch (fmt)
   {
      case VKR_FMT_R8: case VKR_FMT_L8: case VKR_FMT_I8: return 1;
      case VKR_FMT_RGBA4: case VKR_FMT_RGB5A1: case VKR_FMT_R16F: case VKR_FMT_R16UI:
      case VKR_FMT_LA8: case VKR_FMT_RGB565: case VKR_FMT_ARGB1555: case VKR_FMT_ARGB4444: return 2;
      default: break;
   }
   return 4;
}

/* The one format no view reads as given: R G B from the top with alpha at
 * the bottom, written as the format has it, alpha at the top. @dst may be
 * @src. */
static void convert_rgb5a1(const uint8_t *src, uint8_t *dst, size_t n)
{
   size_t i;
   for (i = 0; i < n; i++)
   {
      uint16_t t;
      memcpy(&t, src + i * 2, 2);
      t = (uint16_t)(((t & 1u) << 15) | (t >> 1));
      memcpy(dst + i * 2, &t, 2);
   }
}

static int color_attachable(int fmt)
{
   return fmt == VKR_FMT_RGBA8 || fmt == VKR_FMT_RGB8 || fmt == VKR_FMT_R8 || fmt == D12_FMT_MOTION;
}

static unsigned rt_kind(int fmt)
{
   switch (fmt)
   {
      case VKR_FMT_RGBA8: case VKR_FMT_RGB8: return D12_RT_RGBA8;
      case VKR_FMT_R8:   return D12_RT_R8;
      case VKR_FMT_R32F: return D12_RT_R32F;
      default: break;
   }
   return D12_RT_NONE;
}

static DXGI_FORMAT rt_format(unsigned kind)
{
   static const DXGI_FORMAT f[D12_RT_COUNT] = {
      DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R32_FLOAT
   };
   return f[kind];
}

static void release(void *p)
{
   if (p)
      IUnknown_Release((IUnknown*)p);
}

/* ---- descriptors ---- */

static D3D12_CPU_DESCRIPTOR_HANDLE cpu_at(SIZE_T start, UINT step, uint32_t index)
{
   D3D12_CPU_DESCRIPTOR_HANDLE h;
   h.ptr = start + (SIZE_T)step * index;
   return h;
}

static D3D12_GPU_DESCRIPTOR_HANDLE gpu_at(UINT64 start, UINT step, uint32_t index)
{
   D3D12_GPU_DESCRIPTOR_HANDLE h;
   h.ptr = start + (UINT64)step * index;
   return h;
}

#define SRV_CPU(r, slot)    cpu_at((r)->srv_cpu, (r)->srv_step, (slot))
#define UAV_CPU(r, slot)    cpu_at((r)->srv_cpu, (r)->srv_step, D12_MAX_SLOTS + (slot))
#define SRV_GPU(r, slot)    gpu_at((r)->srv_gpu, (r)->srv_step, (slot))
#define UAV_GPU(r, slot)    gpu_at((r)->srv_gpu, (r)->srv_step, D12_MAX_SLOTS + (slot))
#define RTV_CPU(r, slot)    cpu_at((r)->rtv_cpu, (r)->rtv_step, (slot))
#define DSV_CPU(r, slot, ro) cpu_at((r)->dsv_cpu, (r)->dsv_step, (slot) * 2 + ((ro) ? 1 : 0))

static ID3D12DescriptorHeap *make_descriptor_heap(vkr_renderer *r, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count,
      int visible, SIZE_T *cpu, UINT64 *gpu, UINT *step)
{
   D3D12_DESCRIPTOR_HEAP_DESC d;
   ID3D12DescriptorHeap *heap = NULL;
   D3D12_CPU_DESCRIPTOR_HANDLE c;
   memset(&d, 0, sizeof(d));
   d.Type = type;
   d.NumDescriptors = count;
   d.Flags = visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
   if (FAILED(ID3D12Device_CreateDescriptorHeap(r->dev, &d, &d12_iid_descriptor_heap, (void**)&heap)))
      return NULL;
   ((d12_cpu_start_fn)D12_METHOD(heap, D12_SLOT_HEAP_CPU_START))(heap, &c);
   *cpu = c.ptr;
   if (visible)
   {
      D3D12_GPU_DESCRIPTOR_HANDLE g;
      ((d12_gpu_start_fn)D12_METHOD(heap, D12_SLOT_HEAP_GPU_START))(heap, &g);
      *gpu = g.ptr;
   }
   *step = ID3D12Device_GetDescriptorHandleIncrementSize(r->dev, type);
   return heap;
}

/* ---- the queue: what was submitted, and what of it has run ---- */

static void forget_bindings(vkr_renderer *r)
{
   r->dirty_targets = r->dirty_vp = 1;
   r->set_rtv = r->set_dsv = r->set_writer = 0;
   r->set_uav[0] = r->set_uav[1] = 0;
   memset(r->set_srv, 0, sizeof(r->set_srv));
   memset(r->set_smp, 0xff, sizeof(r->set_smp));
   r->set_blend_color_valid = 0;
   r->set_bias_valid = 0;
   r->set_pso = NULL;
   r->set_topology = -1;
   r->set_vb_stride = 0;
   r->set_ib = 0;
   r->set_flip = -1;
   r->set_values = r->set_push = 0xffffffffu;
}

static void wait_value(vkr_renderer *r, UINT64 value)
{
   /* (the fence is only ever signalled up to what was submitted) */
   if (value > r->submitted)
      value = r->submitted;
   if (ID3D12Fence_GetCompletedValue(r->fence) >= value)
      return;
   if (SUCCEEDED(ID3D12Fence_SetEventOnCompletion(r->fence, value, r->fence_event)))
      WaitForSingleObject(r->fence_event, INFINITE);
}

static void block_give(d12_block *b, UINT64 offset, UINT64 size);

static void ring_tail(d12_ring *g, uint64_t done)
{
   if (done > g->hold)
      done = g->hold;
   if (done > g->tail)
      g->tail = done;
}

/* What the fence says has run: the rings' memory it read is free again,
 * and what was let go while it could still be read is released. Polled. */
static void reclaim(vkr_renderer *r)
{
   const UINT64 done = ID3D12Fence_GetCompletedValue(r->fence);
   while (r->submit_tail != r->submit_head && r->submits[r->submit_tail % D12_MAX_SUBMITS].value <= done)
   {
      const d12_submit *s = &r->submits[r->submit_tail % D12_MAX_SUBMITS];
      ring_tail(&r->geo, s->geo);
      ring_tail(&r->cb, s->cb);
      ring_tail(&r->up, s->up);
      r->submit_tail++;
   }
   while (r->garbage_tail != r->garbage_head && r->garbage[r->garbage_tail % r->garbage_cap].value <= done)
   {
      d12_garbage *g = &r->garbage[r->garbage_tail % r->garbage_cap];
      release(g->obj);
      if (g->mem_block >= 0)
         block_give(&r->blocks[g->mem_block], g->mem_offset, g->mem_size);
      if (g->slot)
         r->slot_free[r->n_slot_free++] = g->slot;
      r->garbage_tail++;
   }
}

static void begin_cmds(vkr_renderer *r)
{
   const UINT64 done = ID3D12Fence_GetCompletedValue(r->fence);
   ID3D12DescriptorHeap *heaps[2];
   unsigned i, pick = D12_MAX_ALLOCATORS, oldest = 0;

   if (r->recording)
      return;
   for (i = 0; i < r->n_allocators; i++)
   {
      if (r->allocators[i].value <= done)
      {
         pick = i;
         break;
      }
      if (r->allocators[i].value < r->allocators[oldest].value)
         oldest = i;
   }
   if (pick == D12_MAX_ALLOCATORS && r->n_allocators < D12_MAX_ALLOCATORS
         && SUCCEEDED(ID3D12Device_CreateCommandAllocator(r->dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &d12_iid_allocator,
               (void**)&r->allocators[r->n_allocators].a)))
      pick = r->n_allocators++;
   if (pick == D12_MAX_ALLOCATORS)
   {
      /* every list submitted is still running: the GPU is that far behind */
      wait_value(r, r->allocators[oldest].value);
      pick = oldest;
   }
   r->allocator = pick;
   r->allocators[pick].value = ~(UINT64)0;
   ID3D12CommandAllocator_Reset(r->allocators[pick].a);
   ID3D12GraphicsCommandList_Reset(r->list, r->allocators[pick].a, NULL);
   heaps[0] = r->srv_heap;
   heaps[1] = r->sampler_heap;
   ID3D12GraphicsCommandList_SetDescriptorHeaps(r->list, 2, heaps);
   ID3D12GraphicsCommandList_SetGraphicsRootSignature(r->list, r->root);
   forget_bindings(r);
   r->recording = 1;
   reclaim(r);
}

/* Every image filled, from the state it is in to be written, or then to be read */
static void fill_barriers(vkr_renderer *r, int after)
{
   unsigned k, n = 0;
   memset(r->fill_barriers, 0, r->n_fills * sizeof(r->fill_barriers[0]));
   for (k = 0; k < r->n_fills; k++)
   {
      const d12_fill *f = &r->fills[k];
      D3D12_RESOURCE_BARRIER *b = &r->fill_barriers[n];
      if (f->from == D12_FILL_AGAIN || (!after && f->from == D3D12_RESOURCE_STATE_COPY_DEST))
         continue;
      b->Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      b->Transition.pResource = f->res;
      b->Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
      b->Transition.StateBefore = after ? D3D12_RESOURCE_STATE_COPY_DEST : (D3D12_RESOURCE_STATES)f->from;
      b->Transition.StateAfter = after ? D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE : D3D12_RESOURCE_STATE_COPY_DEST;
      n++;
   }
   if (n)
      ID3D12GraphicsCommandList_ResourceBarrier(r->ahead, n, r->fill_barriers);
}

/* The fills into the list ahead, of the allocator of the one just closed */
static void fills_record(vkr_renderer *r)
{
   unsigned k;
   ID3D12GraphicsCommandList_Reset(r->ahead, r->allocators[r->allocator].a, NULL);
   fill_barriers(r, 0);
   for (k = 0; k < r->n_fills; k++)
   {
      const d12_fill *f = &r->fills[k];
      D3D12_TEXTURE_COPY_LOCATION from, to;
      memset(&from, 0, sizeof(from));
      memset(&to, 0, sizeof(to));
      from.pResource = r->up.buf;
      from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
      from.PlacedFootprint = f->at;
      to.pResource = f->res;
      to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
      to.SubresourceIndex = f->level;
      ID3D12GraphicsCommandList_CopyTextureRegion(r->ahead, &to, f->x, f->y, 0, &from, NULL);
   }
   fill_barriers(r, 1);
   ID3D12GraphicsCommandList_Close(r->ahead);
   r->n_fills = 0;
}

/* The list so far to the queue. The value the fence has once it has run. */
static UINT64 submit(vkr_renderer *r)
{
   ID3D12CommandList *lists[2];
   unsigned n = 0;
   d12_submit *s;
   if (!r->recording)
      return r->submitted;
   ID3D12GraphicsCommandList_Close(r->list);
   if (r->n_fills)
   {
      fills_record(r);
      lists[n++] = (ID3D12CommandList*)r->ahead;
   }
   lists[n++] = (ID3D12CommandList*)r->list;
   ID3D12CommandQueue_ExecuteCommandLists(r->queue, n, lists);
   r->submitted++;
   ID3D12CommandQueue_Signal(r->queue, r->fence, r->submitted);
   r->allocators[r->allocator].value = r->submitted;
   r->recording = 0;
   if (r->submit_head - r->submit_tail >= D12_MAX_SUBMITS)
   {
      wait_value(r, r->submits[r->submit_tail % D12_MAX_SUBMITS].value);
      reclaim(r);
   }
   s = &r->submits[r->submit_head++ % D12_MAX_SUBMITS];
   s->value = r->submitted;
   s->geo = r->geo.head;
   s->cb = r->cb.head;
   s->up = r->up.head;
   return r->submitted;
}

/* The one wait on the draw path, and only where a ring or a queue has
 * gone all the way round within what the GPU has yet to run: the list so
 * far is submitted and the oldest one waited for. */
static void stall(vkr_renderer *r)
{
   submit(r);
   if (r->submit_tail != r->submit_head)
      wait_value(r, r->submits[r->submit_tail % D12_MAX_SUBMITS].value);
   else
      wait_value(r, r->submitted);
   begin_cmds(r);
}

/* The renderer's turn: where a frame was handed over since, the frontend
 * is done with the window texture of the sync index the next one is drawn
 * into. */
static void frame_begin(vkr_renderer *r)
{
   if (r->window_wait)
   {
      unsigned idx = 0;
      if (r->v2)
      {
         idx = r->d3d->get_sync_index(r->d3d->handle);
         r->d3d->wait_sync_index(r->d3d->handle);
      }
      if (idx >= r->n_frames)
         idx = 0;
      r->f = &r->frames[idx];
      r->window_wait = 0;
   }
   if (!r->recording)
      begin_cmds(r);
}

/* An object, its memory and its descriptors' slot, let go once the lists
 * that may use them have run */
static void trash(vkr_renderer *r, void *obj, int mem_block, UINT64 mem_offset, UINT64 mem_size, uint32_t slot)
{
   d12_garbage *g;
   if (r->garbage_head - r->garbage_tail >= r->garbage_cap)
   {
      reclaim(r);
      while (r->garbage_head - r->garbage_tail >= r->garbage_cap)
      {
         const int was = r->recording;
         submit(r);
         wait_value(r, r->garbage[r->garbage_tail % r->garbage_cap].value);
         reclaim(r);
         if (was)
            begin_cmds(r);
      }
   }
   g = &r->garbage[r->garbage_head++ % r->garbage_cap];
   g->obj = (IUnknown*)obj;
   /* The list being recorded may use it, and has the next value. With no
    * list open nothing later can, and the last one submitted is the last
    * that did: the next value is then one no submit may ever signal, and
    * a queue that filled up with such (a game's textures deleted as the
    * content closes) waited for it for ever. */
   g->value = r->recording ? r->submitted + 1 : r->submitted;
   g->mem_block = mem_block;
   g->mem_offset = mem_offset;
   g->mem_size = mem_size;
   g->slot = slot;
}

/* ---- rings ---- */

static int ring_make(vkr_renderer *r, d12_ring *g, size_t bytes)
{
   D3D12_HEAP_PROPERTIES hp;
   D3D12_RESOURCE_DESC d;
   D3D12_RANGE none;
   void *map = NULL;
   memset(&hp, 0, sizeof(hp));
   hp.Type = D3D12_HEAP_TYPE_UPLOAD;
   memset(&d, 0, sizeof(d));
   d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
   d.Width = bytes;
   d.Height = 1;
   d.DepthOrArraySize = 1;
   d.MipLevels = 1;
   d.SampleDesc.Count = 1;
   d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
   if (FAILED(ID3D12Device_CreateCommittedResource(r->dev, &hp, D3D12_HEAP_FLAG_NONE, &d,
               D3D12_RESOURCE_STATE_GENERIC_READ, NULL, &d12_iid_resource, (void**)&g->buf)))
      return 0;
   none.Begin = none.End = 0;
   if (FAILED(ID3D12Resource_Map(g->buf, 0, &none, &map)))
      return 0;
   g->map = (uint8_t*)map;
   g->va = ID3D12Resource_GetGPUVirtualAddress(g->buf);
   g->bytes = bytes;
   g->head = g->tail = 0;
   g->hold = D12_NO_HOLD;
   return 1;
}

/* @bytes of a ring at a multiple of @align, never across its end; NULL if
 * they cannot fit. @at: their position. */
static uint8_t *ring_take(vkr_renderer *r, d12_ring *g, size_t bytes, size_t align, uint64_t *at)
{
   uint64_t head;
   size_t pos;
   if (bytes > g->bytes / 2)
      return NULL;
   for (;;)
   {
      head = g->head;
      pos = (size_t)(head % g->bytes);
      if ((pos + align - 1) / align * align + bytes > g->bytes)
         head += g->bytes - pos;
      else
         head += (pos + align - 1) / align * align - pos;
      if (head + bytes - g->tail <= g->bytes)
         break;
      reclaim(r);
      if (head + bytes - g->tail <= g->bytes)
         break;
      if (g->hold != D12_NO_HOLD && g->hold + g->bytes < head + bytes)
         return NULL; /* what is held cannot be written over */
      stall(r);
      reclaim(r);
   }
   *at = head;
   g->head = head + bytes;
   return g->map + (size_t)(head % g->bytes);
}

/* @bytes in the vertex ring: kept until drawn */
static uint8_t *geo_reserve(vkr_renderer *r, size_t bytes, size_t align, uint64_t *at)
{
   uint8_t *p;
   frame_begin(r);
   p = ring_take(r, &r->geo, bytes, align, at);
   if (p && r->geo.hold == D12_NO_HOLD)
      r->geo.hold = *at;
   return p;
}

/* @bytes of uniforms. Round the ring, the slots written before are no
 * longer kept: each is written again where it is next used. Until then
 * they are, however long ago they were drawn with. */
static uint8_t *cb_reserve(vkr_renderer *r, size_t bytes, uint32_t *offset)
{
   /* the round of the ring they will be in: one that ends short of the
    * ring's end, or exactly at it, starts the next */
   const size_t pos = (size_t)(r->cb.head % r->cb.bytes);
   const size_t aligned = (pos + D12_CB_ALIGN - 1) & ~(size_t)(D12_CB_ALIGN - 1);
   const uint64_t lap = r->cb.head / r->cb.bytes + (aligned + bytes > r->cb.bytes ? 1 : 0);
   const int round = r->cb.hold == D12_NO_HOLD || lap != r->cb.hold / r->cb.bytes;
   uint64_t at;
   uint8_t *p;
   if (round)
   {
      r->cb.hold = D12_NO_HOLD;
      r->stamp++;
      r->push_valid = 0;
   }
   p = ring_take(r, &r->cb, bytes, D12_CB_ALIGN, &at);
   if (!p)
      return NULL;
   if (round)
      r->cb.hold = at;
   *offset = (uint32_t)(at % r->cb.bytes);
   return p;
}

/* ---- memory: images placed in heaps made at load ---- */

static int block_add(vkr_renderer *r, int kind, UINT64 size)
{
   D3D12_HEAP_DESC d;
   d12_block *b;
   if (r->n_blocks >= D12_MAX_BLOCKS)
      return -1;
   b = &r->blocks[r->n_blocks];
   b->free_spans = r->spans + (size_t)r->n_blocks * D12_MAX_SPANS;
   memset(&d, 0, sizeof(d));
   d.SizeInBytes = size;
   d.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
   d.Alignment = kind && r->cfg.msaa > 1 ? D3D12_DEFAULT_MSAA_RESOURCE_PLACEMENT_ALIGNMENT
      : D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
   d.Flags = kind ? D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES : D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
   if (FAILED(ID3D12Device_CreateHeap(r->dev, &d, &d12_iid_heap, (void**)&b->heap)))
      return -1;
   b->size = size;
   b->kind = kind;
   b->free_spans[0].offset = 0;
   b->free_spans[0].size = size;
   b->n_free = 1;
   return (int)r->n_blocks++;
}

static int block_take(d12_block *b, UINT64 size, UINT64 align, UINT64 *out)
{
   unsigned i;
   for (i = 0; i < b->n_free; i++)
   {
      d12_span *s = &b->free_spans[i];
      const UINT64 at = (s->offset + align - 1) & ~(align - 1);
      const UINT64 pad = at - s->offset;
      UINT64 after;
      if (s->size < pad + size)
         continue;
      after = s->size - pad - size;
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
         if (after)
         {
            if (b->n_free >= D12_MAX_SPANS)
               return 0;
            memmove(s + 2, s + 1, (b->n_free - i - 1) * sizeof(*s));
            b->n_free++;
            s[1].offset = at + size;
            s[1].size = after;
         }
      }
      *out = at;
      return 1;
   }
   return 0;
}

static void block_give(d12_block *b, UINT64 offset, UINT64 size)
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
         memmove(&b->free_spans[i], &b->free_spans[i + 1], (b->n_free - i - 1) * sizeof(d12_span));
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
   if (b->n_free >= D12_MAX_SPANS)
      return; /* lost until the context goes: the list cannot hold it */
   memmove(&b->free_spans[i + 1], &b->free_spans[i], (b->n_free - i) * sizeof(d12_span));
   b->free_spans[i].offset = offset;
   b->free_spans[i].size = size;
   b->n_free++;
}

static int mem_alloc(vkr_renderer *r, int kind, UINT64 size, UINT64 align, int *block, UINT64 *offset)
{
   unsigned i;
   UINT64 block_size = D12_BLOCK_BYTES;
   int made;
   for (i = 0; i < r->n_blocks; i++)
      if (r->blocks[i].kind == kind && block_take(&r->blocks[i], size, align, offset))
      {
         *block = (int)i;
         return 1;
      }
   if (size > block_size)
      block_size = (size + 0xffffffu) & ~(UINT64)0xffffffu;
   /* the reservation fell short: made now, a hitch rather than an image
    * without memory; tools/ci fails on it, so the estimate is raised */
   if (r->reserved)
   {
      if (r->strict)
         abort();
      r->grown++;
   }
   made = block_add(r, kind, block_size);
   if (made < 0 || !block_take(&r->blocks[made], size, align, offset))
      return 0;
   *block = made;
   return 1;
}

void vkr_reserve(vkr_renderer *r, uint64_t textures, uint64_t colors, uint64_t depths)
{
   uint64_t want[2];
   uint64_t total;
   unsigned k, b;

   want[0] = textures;
   want[1] = colors + depths;
   /* never past the memory free: the textures' share gives first */
   total = want[0] + want[1];
   if (r->caps.memory_budget != 0 && total > r->caps.memory_budget)
   {
      const uint64_t over = total - r->caps.memory_budget;
      want[0] = want[0] > over ? want[0] - over : 0;
   }
   for (k = 0; k < 2; k++)
   {
      uint64_t have = 0;
      if (want[k] == 0)
         continue;
      for (b = 0; b < r->n_blocks; b++)
         if (r->blocks[b].kind == (int)k)
            have += r->blocks[b].size;
      /* two blocks left for what the reservation misses */
      while (have < want[k] && r->n_blocks + 2 < D12_MAX_BLOCKS)
      {
         if (block_add(r, (int)k, D12_BLOCK_BYTES) < 0)
            break;
         have += D12_BLOCK_BYTES;
      }
   }
   r->reserved = 1;
}

unsigned vkr_blocks_grown(const vkr_renderer *r) { return r->grown; }

/* ---- images ---- */

/* @t in @state for what the list does next */
static void want_state(vkr_renderer *r, d12_tex *t, uint32_t state)
{
   D3D12_RESOURCE_BARRIER b;
   t->used = r->submitted + 1;
   if (t->state == state)
      return;
   memset(&b, 0, sizeof(b));
   b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
   b.Transition.pResource = t->res;
   b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
   b.Transition.StateBefore = (D3D12_RESOURCE_STATES)t->state;
   b.Transition.StateAfter = (D3D12_RESOURCE_STATES)state;
   ID3D12GraphicsCommandList_ResourceBarrier(r->list, 1, &b);
   t->state = state;
}

static void tex_zero(vkr_renderer *r, d12_tex *t)
{
   static const float zero[4] = { 0.f, 0.f, 0.f, 0.f };
   frame_begin(r);
   if (t->is_depth)
   {
      want_state(r, t, D3D12_RESOURCE_STATE_DEPTH_WRITE);
      ID3D12GraphicsCommandList_ClearDepthStencilView(r->list, DSV_CPU(r, t->slot, 0), D3D12_CLEAR_FLAG_DEPTH,
            0.f, 0, 0, NULL);
   }
   else if (t->has_rtv)
   {
      want_state(r, t, D3D12_RESOURCE_STATE_RENDER_TARGET);
      ID3D12GraphicsCommandList_ClearRenderTargetView(r->list, RTV_CPU(r, t->slot), zero, 0, NULL);
   }
}

/* @cleared_to: what a target is cleared to before each use, so the
 * device can clear it the fast way; NULL for one whose first content is
 * zero and that is cleared to anything after: such a target names the
 * values the plugins clear to most, depth 1 and colour 0, and a clear to
 * another is the ordinary one it was. */
static int tex_make_cleared(vkr_renderer *r, d12_tex *t, int fmt, unsigned samples, unsigned w, unsigned h,
      unsigned levels, const D3D12_CLEAR_VALUE *cleared_to, int written)
{
   D3D12_RESOURCE_DESC desc;
   D3D12_RESOURCE_ALLOCATION_INFO info;
   D3D12_SHADER_RESOURCE_VIEW_DESC sv;
   const int depth = fmt == VKR_FMT_DEPTH;
   const int ms = samples > 1;
   const int zeroed = cleared_to == NULL;
   D3D12_CLEAR_VALUE usual;
   int kind;
   uint32_t state;

   memset(t, 0, sizeof(*t));
   if (!r->n_slot_free)
      return 0;
   memset(&desc, 0, sizeof(desc));
   desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
   desc.Width = w;
   desc.Height = h;
   desc.DepthOrArraySize = 1;
   desc.MipLevels = (UINT16)levels;
   desc.Format = dxgi_format(fmt, 0);
   desc.SampleDesc.Count = samples ? samples : 1;
   if (depth)
      desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
   else if (color_attachable(fmt))
      desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
   if (fmt == VKR_FMT_R32F && r->caps.storage_images && !ms)
      desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS | D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
   /* (told what it is cleared to: a target) */
   if (fmt == VKR_FMT_R32F && cleared_to)
      desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
   /* D3D12 has no multisampled image that is no target */
   if (ms && !depth)
      desc.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
   kind = (desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)) ? 1 : 0;
   if (!cleared_to && (depth || ((desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)
               && (color_attachable(fmt) || fmt == VKR_FMT_R32F))))
   {
      memset(&usual, 0, sizeof(usual));
      usual.Format = dxgi_format(fmt, 2);
      if (depth)
         usual.DepthStencil.Depth = 1.f;
      cleared_to = &usual;
   }

   /* a small texture takes a small place where the device has those */
   memset(&info, 0, sizeof(info));
   info.SizeInBytes = ~(UINT64)0;
   if (!kind && !ms)
   {
      desc.Alignment = D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT;
      ((d12_alloc_info_fn)D12_METHOD(r->dev, D12_SLOT_DEVICE_ALLOC_INFO))(r->dev, &info, 0, 1, &desc);
   }
   if (info.SizeInBytes == ~(UINT64)0 || info.SizeInBytes == 0)
   {
      desc.Alignment = 0;
      ((d12_alloc_info_fn)D12_METHOD(r->dev, D12_SLOT_DEVICE_ALLOC_INFO))(r->dev, &info, 0, 1, &desc);
      if (info.SizeInBytes == ~(UINT64)0 || info.SizeInBytes == 0)
         return 0;
   }
   if (!mem_alloc(r, kind, info.SizeInBytes, info.Alignment ? info.Alignment : 65536, &t->mem_block, &t->mem_offset))
      return 0;
   t->mem_size = info.SizeInBytes;
   /* (a target copied into first is made as that: a barrier from the state it
    * would be cleared in is a use of it too, before anything is in it) */
   state = depth ? D3D12_RESOURCE_STATE_DEPTH_WRITE
      : (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) && !written ? D3D12_RESOURCE_STATE_RENDER_TARGET
      : D3D12_RESOURCE_STATE_COPY_DEST;
   if (FAILED(ID3D12Device_CreatePlacedResource(r->dev, r->blocks[t->mem_block].heap, t->mem_offset, &desc,
               (D3D12_RESOURCE_STATES)state, cleared_to, &d12_iid_resource, (void**)&t->res)))
   {
      block_give(&r->blocks[t->mem_block], t->mem_offset, t->mem_size);
      t->res = NULL;
      return 0;
   }
   t->slot = r->slot_free[--r->n_slot_free];
   t->state = state;
   t->w = (uint16_t)w;
   t->h = (uint16_t)h;
   t->samples = (uint8_t)(samples ? samples : 1);
   t->levels = (uint8_t)levels;
   t->is_depth = (uint8_t)depth;
   t->fmt = fmt;

   memset(&sv, 0, sizeof(sv));
   sv.Format = dxgi_format(fmt, 1);
   sv.ViewDimension = ms ? D3D12_SRV_DIMENSION_TEXTURE2DMS : D3D12_SRV_DIMENSION_TEXTURE2D;
   sv.Shader4ComponentMapping = component_mapping(fmt);
   if (!ms)
      sv.Texture2D.MipLevels = levels;
   ID3D12Device_CreateShaderResourceView(r->dev, t->res, &sv, SRV_CPU(r, t->slot));
   if (depth)
   {
      D3D12_DEPTH_STENCIL_VIEW_DESC dv;
      memset(&dv, 0, sizeof(dv));
      dv.Format = DXGI_FORMAT_D32_FLOAT;
      dv.ViewDimension = ms ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
      ID3D12Device_CreateDepthStencilView(r->dev, t->res, &dv, DSV_CPU(r, t->slot, 0));
      dv.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH;
      ID3D12Device_CreateDepthStencilView(r->dev, t->res, &dv, DSV_CPU(r, t->slot, 1));
   }
   else if (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET)
   {
      ID3D12Device_CreateRenderTargetView(r->dev, t->res, NULL, RTV_CPU(r, t->slot));
      t->has_rtv = 1;
   }
   if (desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)
   {
      ID3D12Device_CreateUnorderedAccessView(r->dev, t->res, NULL, NULL, UAV_CPU(r, t->slot));
      t->has_uav = 1;
   }
   /* a target is never garbage until written: @written, it is next, all of it */
   if (zeroed && !written)
      tex_zero(r, t);
   return 1;
}

static int tex_make(vkr_renderer *r, d12_tex *t, int fmt, unsigned samples, unsigned w, unsigned h, unsigned levels,
      int written)
{
   return tex_make_cleared(r, t, fmt, samples, w, h, levels, NULL, written);
}

static void tex_free(vkr_renderer *r, d12_tex *t)
{
   if (!t->res)
      return;
   trash(r, t->res, t->mem_block, t->mem_offset, t->mem_size, t->slot);
   memset(t, 0, sizeof(*t));
}

static int small_shape(int fmt, unsigned samples, unsigned w, unsigned h, unsigned levels)
{
   return samples <= 1 && levels == 1 && fmt != VKR_FMT_DEPTH && w * h <= 64u * 64u;
}

/* An image let go of: kept for the next texture of its shape where there
 * is room, else released once nothing reads it */
static void image_let_go(vkr_renderer *r, d12_image *i)
{
   if (!i->t.res)
      return;
   if (i->t.levels == 1 && r->n_stock < r->stock_cap)
   {
      r->stock[r->n_stock++] = i->t;
      memset(&i->t, 0, sizeof(i->t));
      return;
   }
   tex_free(r, &i->t);
}

/* @written: all of it is by what comes next, and it is not zeroed for that */
static int image_create(vkr_renderer *r, d12_image *i, int fmt, unsigned samples,
      unsigned w, unsigned h, unsigned levels, int written)
{
   unsigned k, found = r->n_stock;
   if (!samples)
      samples = 1;
   for (k = 0; k < r->n_stock; k++)
   {
      const d12_tex *s = &r->stock[k];
      if (s->fmt != fmt || s->w != w || s->h != h || s->levels != levels || s->samples != samples)
         continue;
      found = k;
      /* one the list being recorded uses only if there is no other */
      if (s->used != r->submitted + 1)
         break;
   }
   if (found < r->n_stock)
   {
      i->t = r->stock[found];
      r->stock[found] = r->stock[--r->n_stock];
      if (!written)
         tex_zero(r, &i->t);
      return 1;
   }
   if (r->shape_made && levels == 1 && small_shape(fmt, samples, w, h, levels))
      r->shape_made(r->shape_made_ctx, fmt, samples, w, h);
   return tex_make(r, &i->t, fmt, samples, w, h, levels, written);
}

void vkr_on_shape_made(vkr_renderer *r, vkr_shape_made_t cb, void *ctx)
{
   r->shape_made = cb;
   r->shape_made_ctx = ctx;
}

unsigned vkr_texture_new(vkr_renderer *r)
{
   unsigned h;
   d12_image *i;
   if (!r->n_image_free)
      return 0;
   h = r->image_free[--r->n_image_free];
   i = &r->images[h];
   memset(i, 0, sizeof(*i));
   i->live = 1;
   i->sampler = r->point_clamp;
   i->filter_mag = i->filter_min = i->filter_mip = VKR_FILTER_NEAREST;
   i->wrap_s = i->wrap_t = VKR_WRAP_CLAMP;
   i->max_lod = 1000.f;
   return h;
}

void vkr_texture_delete(vkr_renderer *r, unsigned h)
{
   d12_image *i;
   unsigned u;
   if (!h || h >= D12_MAX_IMAGES || !r->images[h].live)
      return;
   i = &r->images[h];
   image_let_go(r, i);
   if (i->attached)
   {
      unsigned f;
      for (f = 1; f < D12_MAX_FBOS; f++)
      {
         if (r->fbos[f].color == h)
            r->fbos[f].color = 0;
         if (r->fbos[f].depth == h)
            r->fbos[f].depth = 0;
      }
      r->dirty_targets = 1;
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

/* @from of the upload ring to texel @x, @y of level @level: ahead of the list,
 * where nothing in it uses the image yet and there is room, else in it */
static void copy_in(vkr_renderer *r, d12_tex *t, unsigned level, unsigned x, unsigned y,
      const D3D12_PLACED_SUBRESOURCE_FOOTPRINT *from)
{
   const UINT64 list = r->submitted + 1;
   D3D12_TEXTURE_COPY_LOCATION at, to;
   if (t->used != list && r->n_fills < D12_MAX_FILLS && r->ahead)
   {
      d12_fill *f = &r->fills[r->n_fills++];
      f->res   = t->res;
      f->from  = t->filled == list ? D12_FILL_AGAIN : t->state;
      f->level = level;
      f->x     = x;
      f->y     = y;
      f->at    = *from;
      t->filled = list;
      t->state  = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
      return;
   }
   want_state(r, t, D3D12_RESOURCE_STATE_COPY_DEST);
   memset(&at, 0, sizeof(at));
   memset(&to, 0, sizeof(to));
   at.pResource = r->up.buf;
   at.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
   at.PlacedFootprint = *from;
   to.pResource = t->res;
   to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   to.SubresourceIndex = level;
   ID3D12GraphicsCommandList_CopyTextureRegion(r->list, &to, x, y, 0, &at, NULL);
}

/* Texels from the upload ring into rows @y.. of level @level. Lent memory
 * of a pitch the device copies from is read where it lies; anything else
 * is written to the ring once, a chunk of rows at a time. */
static void upload(vkr_renderer *r, d12_tex *t, unsigned level, unsigned x, unsigned y,
      unsigned w, unsigned h, const void *data)
{
   const unsigned bpp = texel_bytes(t->fmt);
   const size_t tight = (size_t)w * bpp;
   const uint8_t *src = (const uint8_t*)data;
   const int lent = src >= r->up.map && src < r->up.map + r->up.bytes;
   const int convert = t->fmt == VKR_FMT_RGB5A1;
   const size_t pitch = r->free_pitch ? tight : (tight + 255u) & ~(size_t)255u;
   D3D12_PLACED_SUBRESOURCE_FOOTPRINT from;
   unsigned done, rows;

   frame_begin(r);
   memset(&from, 0, sizeof(from));
   from.Footprint.Format = dxgi_format(t->fmt, 0);
   from.Footprint.Width = w;
   from.Footprint.Depth = 1;

   if (lent && pitch == tight && (r->free_pitch || (size_t)(src - r->up.map) % 512u == 0))
   {
      if (convert)
         convert_rgb5a1(src, (uint8_t*)(size_t)src, (size_t)w * h);
      from.Offset = (UINT64)(src - r->up.map);
      from.Footprint.Height = h;
      from.Footprint.RowPitch = (UINT)pitch;
      copy_in(r, t, level, x, y, &from);
      if (src >= r->lent_last)
         r->up.hold = D12_NO_HOLD;
      return;
   }
   rows = (unsigned)(D12_CHUNK_BYTES / pitch);
   if (rows == 0)
      rows = 1;
   for (done = 0; done < h; done += rows)
   {
      const unsigned n = h - done < rows ? h - done : rows;
      uint64_t at;
      uint8_t *dst = ring_take(r, &r->up, pitch * n, 512, &at);
      unsigned row;
      if (!dst)
         break;
      if (pitch == tight && !convert)
         memcpy(dst, src + (size_t)done * tight, tight * n);
      else
         for (row = 0; row < n; row++)
         {
            if (convert)
               convert_rgb5a1(src + (size_t)(done + row) * tight, dst + (size_t)row * pitch, w);
            else
               memcpy(dst + (size_t)row * pitch, src + (size_t)(done + row) * tight, tight);
         }
      from.Offset = at % r->up.bytes;
      from.Footprint.Height = n;
      from.Footprint.RowPitch = (UINT)pitch;
      copy_in(r, t, level, x, y + done, &from);
   }
   if (lent && src >= r->lent_last)
      r->up.hold = D12_NO_HOLD;
}

void vkr_texture_init(vkr_renderer *r, unsigned h, int fmt, unsigned samples,
      unsigned w, unsigned hgt, unsigned level, unsigned levels, const void *data, size_t data_bytes)
{
   d12_image *i;
   if (!h || h >= D12_MAX_IMAGES)
      return;
   i = &r->images[h];
   frame_begin(r);
   if (samples > 1)
      samples = r->cfg.msaa > 1 ? (unsigned)r->cfg.msaa : 1;
   if (!levels)
      levels = 1;
   if (level == 0 && (!i->t.res || i->t.w != w || i->t.h != hgt || i->t.fmt != fmt
            || i->t.samples != (samples ? samples : 1) || i->t.levels != levels))
   {
      image_let_go(r, i);
      if (!image_create(r, i, fmt, samples, w, hgt, levels,
               /* (in one copy: a part of it is no first write of a target) */
               data && data_bytes && samples <= 1 && levels == 1 && fmt != VKR_FMT_DEPTH
               && (((size_t)w * texel_bytes(fmt) + 255u) & ~(size_t)255u) * hgt <= D12_CHUNK_BYTES))
         return;
      r->dirty_targets = 1;
   }
   if (data && data_bytes && i->t.res && i->t.samples == 1 && !i->t.is_depth)
      upload(r, &i->t, level, 0, 0, w, hgt, data);
}

void vkr_texture_stock(vkr_renderer *r, int fmt, unsigned samples, unsigned w, unsigned h, unsigned count)
{
   unsigned k;
   samples = samples > 1 && r->cfg.msaa > 1 ? (unsigned)r->cfg.msaa : 1;
   for (k = 0; k < r->n_stock && count != 0; k++)
      if (r->stock[k].fmt == fmt && r->stock[k].w == w && r->stock[k].h == h && r->stock[k].levels == 1
            && r->stock[k].samples == samples)
         count--;
   for (k = 0; k < count && r->n_stock < D12_MAX_STOCK; k++)
   {
      d12_tex t;
      if (!tex_make(r, &t, fmt, samples, w, h, 1, 0))
         return;
      r->stock[r->n_stock++] = t;
   }
}

/* D3D12 has no framebuffer objects to make ahead */
void vkr_framebuffer_stock(vkr_renderer *r, unsigned w, unsigned h)
{
   (void)r;
   (void)w;
   (void)h;
}

/* Lent from the upload ring: the copy into the texture reads it there */
void *vkr_texture_lend(vkr_renderer *r, size_t bytes)
{
   uint64_t at;
   uint8_t *p;
   frame_begin(r);
   if (bytes > r->up.bytes / 4)
      return NULL;
   p = ring_take(r, &r->up, bytes, 512, &at);
   /* kept from the first one lent to the last one copied from */
   if (p && r->up.hold == D12_NO_HOLD)
      r->up.hold = at;
   if (p)
      r->lent_last = p;
   return p;
}

void vkr_texture_update(vkr_renderer *r, unsigned h, unsigned level,
      unsigned x, unsigned y, unsigned w, unsigned hgt, const void *data, size_t data_bytes)
{
   d12_image *i;
   (void)data_bytes;
   if (!h || h >= D12_MAX_IMAGES)
      return;
   i = &r->images[h];
   if (!i->t.res || !data || i->t.samples != 1 || i->t.is_depth)
      return;
   upload(r, &i->t, level, x, y, w, hgt, data);
}

static uint16_t get_sampler(vkr_renderer *r, int filter_mag, int filter_min, int mip_linear, int wrap_s, int wrap_t,
      float max_lod, float aniso)
{
   static const D3D12_TEXTURE_ADDRESS_MODE modes[3] = {
      D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_MIRROR
   };
   const uint32_t key = (uint32_t)(filter_mag | filter_min << 1 | mip_linear << 2 | wrap_s << 3 | wrap_t << 5);
   uint16_t *slot = NULL;
   uint16_t made;
   D3D12_SAMPLER_DESC d;
   unsigned i;

   /* as vk_renderer.c: a limit is the image's last level, which it has */
   if (max_lod > 0.f)
      max_lod = D3D12_FLOAT32_MAX;
   if (aniso <= 1.f)
   {
      slot = &r->sampler_slot[key | (max_lod > 0.f ? 1u : 0u) << 7];
      if (*slot)
         return (uint16_t)(*slot - 1);
      aniso = 0.f;
   }
   else
   {
      for (i = 0; i < r->n_aniso; i++)
         if (r->aniso_samplers[i].key == key && r->aniso_samplers[i].max_lod == max_lod
               && r->aniso_samplers[i].aniso == aniso)
            return r->aniso_samplers[i].slot;
      if (r->n_aniso >= D12_MAX_ANISO)
         return r->point_clamp;
   }
   if (r->n_samplers >= D12_MAX_SAMPLERS)
      return r->point_clamp;
   memset(&d, 0, sizeof(d));
   if (aniso > 1.f)
      d.Filter = D3D12_FILTER_ANISOTROPIC;
   else
      d.Filter = (D3D12_FILTER)((filter_min ? 0x10 : 0) | (filter_mag ? 0x4 : 0) | (mip_linear ? 0x1 : 0));
   d.AddressU = modes[wrap_s];
   d.AddressV = modes[wrap_t];
   d.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
   d.MaxAnisotropy = aniso > 1.f ? (UINT)aniso : 1;
   d.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
   d.MinLOD = 0.f;
   d.MaxLOD = max_lod;
   made = (uint16_t)r->n_samplers++;
   ID3D12Device_CreateSampler(r->dev, &d, cpu_at(r->sampler_cpu, r->sampler_step, made));
   if (slot)
      *slot = (uint16_t)(made + 1);
   else
   {
      r->aniso_samplers[r->n_aniso].slot = made;
      r->aniso_samplers[r->n_aniso].key = key;
      r->aniso_samplers[r->n_aniso].max_lod = max_lod;
      r->aniso_samplers[r->n_aniso].aniso = aniso;
      r->n_aniso++;
   }
   return made;
}

void vkr_texture_params(vkr_renderer *r, unsigned h, int filter_mag, int filter_min, int mip_linear,
      int wrap_s, int wrap_t, float max_lod, float anisotropy)
{
   d12_image *i;
   if (!h || h >= D12_MAX_IMAGES)
      return;
   i = &r->images[h];
   if (filter_mag != VKR_KEEP)
      i->filter_mag = filter_mag;
   if (filter_min != VKR_KEEP)
      i->filter_min = filter_min;
   if (mip_linear != VKR_KEEP)
      i->filter_mip = mip_linear;
   if (wrap_s != VKR_KEEP)
      i->wrap_s = wrap_s;
   if (wrap_t != VKR_KEEP)
      i->wrap_t = wrap_t;
   if (max_lod >= 0.f)
      i->max_lod = max_lod;
   if (anisotropy >= 0.f)
      i->aniso = anisotropy;
   i->sampler = get_sampler(r, i->filter_mag, i->filter_min, i->filter_mip, i->wrap_s, i->wrap_t, i->max_lod, i->aniso);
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
   memset(&r->fbos[h], 0, sizeof(d12_fbo));
   r->fbos[h].live = 1;
   return h;
}

void vkr_fbo_delete(vkr_renderer *r, unsigned h)
{
   if (!h || h >= D12_MAX_FBOS || !r->fbos[h].live)
      return;
   if (r->draw_fbo == h)
   {
      r->draw_fbo = 0;
      r->dirty_targets = r->dirty_vp = 1;
   }
   r->fbos[h].live = 0;
   r->fbo_free[r->n_fbo_free++] = h;
}

void vkr_fbo_bind(vkr_renderer *r, int read, int draw, unsigned h)
{
   if (read)
      r->read_fbo = h;
   if (draw && r->draw_fbo != h)
   {
      r->draw_fbo = h;
      r->dirty_targets = r->dirty_vp = 1;
   }
}

void vkr_fbo_color(vkr_renderer *r, unsigned fbo, unsigned tex)
{
   if (!fbo || fbo >= D12_MAX_FBOS || r->fbos[fbo].color == tex)
      return;
   r->fbos[fbo].color = tex;
   if (tex && tex < D12_MAX_IMAGES)
      r->images[tex].attached = 1;
   if (fbo == r->draw_fbo)
      r->dirty_targets = 1;
}

void vkr_fbo_depth(vkr_renderer *r, unsigned fbo, unsigned tex)
{
   if (!fbo || fbo >= D12_MAX_FBOS || r->fbos[fbo].depth == tex)
      return;
   r->fbos[fbo].depth = tex;
   if (tex && tex < D12_MAX_IMAGES)
      r->images[tex].attached = 1;
   if (fbo == r->draw_fbo)
      r->dirty_targets = 1;
}

/* The frame's window texture, of the window's size. False when there is
 * no memory for it: the frame keeps the one it had. */
static int window_image(vkr_renderer *r, d12_tex *f)
{
   d12_tex t;
   if (f->res && f->w == r->window_w && f->h == r->window_h)
      return 1;
   if (!r->window_w || !r->window_h)
   {
      r->window_w = 320;
      r->window_h = 240;
   }
   if (!tex_make(r, &t, VKR_FMT_RGBA8, 1, r->window_w, r->window_h, 1, 0))
      return f->res != NULL;
   tex_free(r, f);
   *f = t;
   r->dirty_targets = 1;
   return 1;
}

static void target_size(vkr_renderer *r, unsigned *w, unsigned *h)
{
   const d12_fbo *o = &r->fbos[r->draw_fbo];
   *w = *h = 0;
   if (!r->draw_fbo)
   {
      *w = r->f->w;
      *h = r->f->h;
   }
   else if (o->color && r->images[o->color].t.res)
   {
      *w = r->images[o->color].t.w;
      *h = r->images[o->color].t.h;
   }
   else if (o->depth && r->images[o->depth].t.res)
   {
      *w = r->images[o->depth].t.w;
      *h = r->images[o->depth].t.h;
   }
}

/* A draw that samples its own depth attachment: read only for it */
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

/* @color and/or @depth as the list's targets, in the states to draw into
 * them, with @writer beside the colour where who writes its pixels is kept;
 * what the next pipeline is keyed by */
static void set_targets(vkr_renderer *r, d12_tex *color, d12_tex *writer, d12_tex *depth, int depth_ro)
{
   const uint32_t rtv = color ? color->slot : 0;
   const uint32_t wtv = writer ? writer->slot : 0;
   const uint32_t dsv = depth ? depth->slot | (depth_ro ? 0x80000000u : 0) : 0;
   if (color)
      want_state(r, color, D3D12_RESOURCE_STATE_RENDER_TARGET);
   if (writer)
      want_state(r, writer, D3D12_RESOURCE_STATE_RENDER_TARGET);
   if (depth)
      want_state(r, depth, depth_ro
            ? (D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
            : D3D12_RESOURCE_STATE_DEPTH_WRITE);
   if (r->dirty_targets || rtv != r->set_rtv || wtv != r->set_writer || dsv != r->set_dsv)
   {
      D3D12_CPU_DESCRIPTOR_HANDLE rh[2], dh;
      rh[0].ptr = rh[1].ptr = dh.ptr = 0;
      if (color)
         rh[0] = RTV_CPU(r, color->slot);
      if (writer)
         rh[1] = RTV_CPU(r, writer->slot);
      if (depth)
         dh = DSV_CPU(r, depth->slot, depth_ro);
      ID3D12GraphicsCommandList_OMSetRenderTargets(r->list, writer ? 2 : color ? 1 : 0, color ? rh : NULL, FALSE,
            depth ? &dh : NULL);
      r->set_rtv = rtv;
      r->set_writer = wtv;
      r->set_dsv = dsv;
      r->dirty_targets = 0;
      r->dirty_vp = 1;
   }
   r->target_color_tex = color;
   r->target_depth_tex = depth_ro ? NULL : depth;
   r->target_writer = writer;
   r->target_rt = color ? rt_kind(color->fmt) : D12_RT_NONE;
   r->target_depth = depth != NULL;
   r->target_ms = (color ? color->samples : depth ? depth->samples : 1) > 1;
}

/* GL's viewport and scissor, bottom-up, as D3D's top-down rectangles of
 * the target: offscreen targets keep GL's rows, the window is flipped */
static void flush_viewport(vkr_renderer *r)
{
   D3D12_VIEWPORT v;
   D3D12_RECT s;
   unsigned tw, th;
   const int win = r->draw_fbo == 0;

   target_size(r, &tw, &th);
   v.TopLeftX = r->vp[0];
   v.TopLeftY = win ? (float)th - r->vp[1] - r->vp[3] : r->vp[1];
   v.Width = r->vp[2] > 0.f ? r->vp[2] : 1.f;
   v.Height = r->vp[3] > 0.f ? r->vp[3] : 1.f;
   v.MinDepth = 0.f;
   v.MaxDepth = 1.f;
   ID3D12GraphicsCommandList_RSSetViewports(r->list, 1, &v);

   if (r->vp[2] <= 0.f || r->vp[3] <= 0.f)
      s.left = s.top = s.right = s.bottom = 0;
   else if (!r->enable[VKR_CAP_SCISSOR])
   {
      s.left = s.top = 0;
      s.right = s.bottom = 32767;
   }
   else
   {
      const int y = win ? (int)th - r->sc[1] - r->sc[3] : r->sc[1];
      s.left = r->sc[0] < 0 ? 0 : r->sc[0];
      s.top = y < 0 ? 0 : y;
      s.right = r->sc[0] + r->sc[2];
      s.bottom = y + r->sc[3];
      if (s.right < s.left)
         s.right = s.left;
      if (s.bottom < s.top)
         s.bottom = s.top;
   }
   ID3D12GraphicsCommandList_RSSetScissorRects(r->list, 1, &s);
   r->dirty_vp = 0;
}

/* ---- pipeline states ---- */

static const D3D12_BLEND blend_factors[11] = {
   D3D12_BLEND_ZERO, D3D12_BLEND_ONE, D3D12_BLEND_SRC_ALPHA, D3D12_BLEND_DEST_ALPHA,
   D3D12_BLEND_INV_SRC_ALPHA, D3D12_BLEND_BLEND_FACTOR, D3D12_BLEND_INV_BLEND_FACTOR,
   D3D12_BLEND_SRC1_COLOR, D3D12_BLEND_INV_SRC1_COLOR, D3D12_BLEND_SRC1_ALPHA, D3D12_BLEND_INV_SRC1_ALPHA
};

/* D3D12 takes no colour factors for alpha: the alpha ones read the same */
static D3D12_BLEND alpha_factor(unsigned f)
{
   const D3D12_BLEND b = blend_factors[f < 11 ? f : 0];
   if (b == D3D12_BLEND_SRC1_COLOR)
      return D3D12_BLEND_SRC1_ALPHA;
   if (b == D3D12_BLEND_INV_SRC1_COLOR)
      return D3D12_BLEND_INV_SRC1_ALPHA;
   return b;
}

/* The depth bias in a key, where the device has no dynamic one: its place
 * among those met, 0 for none (and for one too many, which draws without) */
static unsigned bias_index(vkr_renderer *r)
{
   unsigned i;
   if (r->dynamic_bias || !r->enable[VKR_CAP_POLY_OFFSET] || (r->bias_units == 0.f && r->bias_factor == 0.f))
      return 0;
   for (i = 1; i <= r->n_bias; i++)
      if (r->bias[i].units == r->bias_units && r->bias[i].factor == r->bias_factor)
         return i;
   if (r->n_bias + 1 >= D12_MAX_BIAS)
      return 0;
   i = ++r->n_bias;
   r->bias[i].units = r->bias_units;
   r->bias[i].factor = r->bias_factor;
   return i;
}

/* The key of the pipeline the state draws with, into the targets
 * set_targets or targets_note last took */
static uint64_t state_key(vkr_renderer *r, int rect, int lines)
{
   d12_state s;
   uint64_t k = 0;
   memset(&s, 0, sizeof(s));
   if (r->target_rt != D12_RT_NONE)
   {
      unsigned on = r->enable[VKR_CAP_BLEND] ? 1 : 0, src = (unsigned)r->blend_src, dst = (unsigned)r->blend_dst;
      unsigned src_a = (unsigned)r->blend_src_a, dst_a = (unsigned)r->blend_dst_a;
      vkr_blend_plain(r->target_rt == D12_RT_R8, &on, &src, &dst, &src_a, &dst_a);
      s.blend_en = on;
      s.src      = src;
      s.dst      = dst;
      s.src_a    = src_a;
      s.dst_a    = dst_a;
      s.no_rgb = r->no_rgb ? 1 : 0;
      s.no_alpha = r->no_alpha ? 1 : 0;
   }
   s.depth_clamp = r->depth_clamp ? 1 : 0;
   s.rect = rect ? 1 : 0;
   s.lines = lines ? 1 : 0;
   /* (both faces culled is no state of D3D's: draw_setup leaves the draw out) */
   if (!lines && r->enable[VKR_CAP_CULL] && r->cull_mode != VKR_CULL_BOTH)
      s.cull = (unsigned)r->cull_mode;
   if (r->target_depth && r->enable[VKR_CAP_DEPTH_TEST])
   {
      unsigned test = 1, write = r->depth_write_on && !r->depth_ro ? 1 : 0, cmp = (unsigned)r->depth_cmp;
      vkr_depth_plain(&test, &write, &cmp);
      s.depth_test  = test;
      s.depth_write = write;
      s.depth_cmp   = cmp;
   }
   s.rt = r->target_rt;
   s.has_depth = r->target_depth ? 1 : 0;
   s.multisampled = r->target_ms ? 1 : 0;
   s.bias = s.depth_test && !lines ? bias_index(r) : 0;
   s.writer = r->target_writer ? 1 : 0;
   memcpy(&k, &s, sizeof(s) < sizeof(k) ? sizeof(s) : sizeof(k));
   return k;
}

/* The key of the generic or special pipeline for the state in @key: what the
 * program is told (vkr_shader_config's folded) is not in it, and the depth is
 * always clamped */
static uint64_t fixed_key(uint32_t prog, uint64_t key)
{
   d12_state s;
   memset(&s, 0, sizeof(s));
   memcpy(&s, &key, sizeof(s) < sizeof(key) ? sizeof(s) : sizeof(key));
   s.cull        = 0;
   s.depth_clamp = 1;
   if (prog == 0)
      s.rect = 0; /* (a triangle's vertices and a rect's alike) */
   key = 0;
   memcpy(&key, &s, sizeof(s) < sizeof(key) ? sizeof(s) : sizeof(key));
   return key;
}

static void input_element(D3D12_INPUT_ELEMENT_DESC *e, unsigned location, DXGI_FORMAT format, unsigned offset)
{
   memset(e, 0, sizeof(*e));
   e->SemanticName = "TEXCOORD";
   e->SemanticIndex = location;
   e->Format = format;
   e->AlignedByteOffset = offset;
   e->InputSlotClass = D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA;
}

/* the VkFormats clients give their attributes as */
static DXGI_FORMAT attr_format(uint32_t vk_format)
{
   switch (vk_format)
   {
      case 37:  return DXGI_FORMAT_R8G8B8A8_UNORM;
      case 38:  return DXGI_FORMAT_R8G8B8A8_SNORM;
      case 41:  return DXGI_FORMAT_R8G8B8A8_UINT;
      case 44:  return DXGI_FORMAT_B8G8R8A8_UNORM;
      case 98:  return DXGI_FORMAT_R32_UINT;
      case 99:  return DXGI_FORMAT_R32_SINT;
      case 100: return DXGI_FORMAT_R32_FLOAT;
      case 103: return DXGI_FORMAT_R32G32_FLOAT;
      case 106: return DXGI_FORMAT_R32G32B32_FLOAT;
      case 109: return DXGI_FORMAT_R32G32B32A32_FLOAT;
      default: break;
   }
   return DXGI_FORMAT_UNKNOWN;
}

static uint64_t hash_bytes(uint64_t h, const void *data, size_t n)
{
   const uint8_t *p = (const uint8_t*)data;
   size_t i;
   for (i = 0; i < n; i++)
   {
      h ^= p[i];
      h *= ((uint64_t)0x100 << 32) | 0x1b3u;
   }
   return h;
}

static void hex16(WCHAR *out, uint64_t v)
{
   int i;
   for (i = 0; i < 16; i++)
      out[i] = (WCHAR)L"0123456789abcdef"[(v >> (60 - i * 4)) & 15];
}

/* The pipeline state of @vs, @fs and the state in @key; from the library
 * where an earlier session built it, else built and kept there. Called by
 * the worker, and before there is one. @layout: a client program's
 * vertices, else the renderer's own. */
/* The pipeline state @d describes: the library's, by the shaders'
 * digests and what @named and @shape say of the rest, else made and kept
 * in it. */
static ID3D12PipelineState *described_pipeline(vkr_renderer *r, const D3D12_GRAPHICS_PIPELINE_STATE_DESC *d,
      const d12_code *vs, const d12_code *fs, uint64_t named, uint64_t shape)
{
   ID3D12PipelineState *pso = NULL;
   WCHAR name[65];
   if (r->library)
   {
      hex16(name, vs->tag);
      hex16(name + 16, fs->tag);
      hex16(name + 32, named);
      hex16(name + 48, shape);
      name[64] = 0;
      if (SUCCEEDED(((d12_lib_load_fn)D12_METHOD(r->library, D12_SLOT_LIBRARY_LOAD_GRAPHICS))(r->library, name, d,
                  &d12_iid_pipeline_state, (void**)&pso)) && pso)
         return pso;
      pso = NULL;
   }
   if (FAILED(ID3D12Device_CreateGraphicsPipelineState(r->dev, d, &d12_iid_pipeline_state, (void**)&pso)))
      return NULL;
   if (r->library && SUCCEEDED(((d12_lib_store_fn)D12_METHOD(r->library, D12_SLOT_LIBRARY_STORE))(r->library, name, pso)))
      r->library_changed = 1;
   return pso;
}

static ID3D12PipelineState *build_pipeline(vkr_renderer *r, const d12_code *vs, const d12_code *fs, uint64_t key,
      const vkr_client_layout *layout)
{
   static const D3D12_CULL_MODE culls[4] = { D3D12_CULL_MODE_NONE, D3D12_CULL_MODE_FRONT, D3D12_CULL_MODE_BACK, D3D12_CULL_MODE_NONE };
   static const D3D12_COMPARISON_FUNC cmps[4] = {
      D3D12_COMPARISON_FUNC_LESS_EQUAL, D3D12_COMPARISON_FUNC_LESS, D3D12_COMPARISON_FUNC_ALWAYS, D3D12_COMPARISON_FUNC_ALWAYS
   };
   D3D12_GRAPHICS_PIPELINE_STATE_DESC d;
   D3D12_INPUT_ELEMENT_DESC e[VKR_CLIENT_ATTRS];
   d12_state s;
   uint64_t shape = 0, named;
   unsigned n = 0, i;

   if (!vs || !fs || !vs->data || !fs->data)
      return NULL;
   memset(&s, 0, sizeof(s));
   memcpy(&s, &key, sizeof(s) < sizeof(key) ? sizeof(s) : sizeof(key));
   memset(&d, 0, sizeof(d));
   d.pRootSignature = r->root;
   d.VS.pShaderBytecode = vs->data;
   d.VS.BytecodeLength = vs->size;
   d.PS.pShaderBytecode = fs->data;
   d.PS.BytecodeLength = fs->size;

   d.BlendState.RenderTarget[0].BlendEnable = s.blend_en ? TRUE : FALSE;
   d.BlendState.RenderTarget[0].SrcBlend = blend_factors[s.src < 11 ? s.src : 0];
   d.BlendState.RenderTarget[0].DestBlend = blend_factors[s.dst < 11 ? s.dst : 0];
   d.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
   d.BlendState.RenderTarget[0].SrcBlendAlpha = alpha_factor(s.src_a);
   d.BlendState.RenderTarget[0].DestBlendAlpha = alpha_factor(s.dst_a);
   d.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
   d.BlendState.RenderTarget[0].LogicOp = D3D12_LOGIC_OP_NOOP;
   d.BlendState.RenderTarget[0].RenderTargetWriteMask = (UINT8)((s.no_rgb ? 0 : 7) | (s.no_alpha ? 0 : 8));
   d.SampleMask = 0xffffffffu;

   d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
   d.RasterizerState.CullMode = culls[s.cull];
   d.RasterizerState.FrontCounterClockwise = TRUE;
   d.RasterizerState.DepthClipEnable = s.depth_clamp ? FALSE : TRUE;
   d.RasterizerState.MultisampleEnable = s.multisampled && !s.lines ? TRUE : FALSE;
   if (s.bias)
   {
      /* whole units only, as on D3D11: the description takes no others */
      d.RasterizerState.DepthBias = (INT)r->bias[s.bias].units;
      d.RasterizerState.SlopeScaledDepthBias = r->bias[s.bias].factor;
   }
   if (r->dynamic_bias && s.has_depth)
      d.Flags = (D3D12_PIPELINE_STATE_FLAGS)D12_PSO_FLAG_DYNAMIC_DEPTH_BIAS;

   d.DepthStencilState.DepthEnable = s.depth_test ? TRUE : FALSE;
   d.DepthStencilState.DepthWriteMask = s.depth_write ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
   d.DepthStencilState.DepthFunc = cmps[s.depth_cmp];

   if (layout)
   {
      for (i = 0; i < layout->count && i < VKR_CLIENT_ATTRS; i++)
         input_element(&e[n++], layout->attrs[i].location, attr_format(layout->attrs[i].format), layout->attrs[i].offset);
      shape = hash_bytes(shape, layout, sizeof(*layout));
   }
   else if (s.rect)
   {
      input_element(&e[n++], 0, DXGI_FORMAT_R32G32B32A32_FLOAT, offsetof(vkr_rect_vertex, x));
      input_element(&e[n++], 1, DXGI_FORMAT_R32G32_FLOAT, offsetof(vkr_rect_vertex, s0));
      input_element(&e[n++], 2, DXGI_FORMAT_R32G32_FLOAT, offsetof(vkr_rect_vertex, s1));
   }
   else
   {
      input_element(&e[n++], 0, DXGI_FORMAT_R32G32B32A32_FLOAT, offsetof(vkr_tri_vertex, x));
      input_element(&e[n++], 1, DXGI_FORMAT_R32G32B32A32_FLOAT, offsetof(vkr_tri_vertex, r));
      input_element(&e[n++], 2, DXGI_FORMAT_R32G32_FLOAT, offsetof(vkr_tri_vertex, s));
      input_element(&e[n++], 3, DXGI_FORMAT_R8G8B8A8_SNORM, offsetof(vkr_tri_vertex, modify));
      input_element(&e[n++], 4, DXGI_FORMAT_R32_FLOAT, offsetof(vkr_tri_vertex, num_lights));
   }
   d.InputLayout.pInputElementDescs = e;
   d.InputLayout.NumElements = n;
   d.PrimitiveTopologyType = s.lines ? D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE : D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
   if (s.rt != D12_RT_NONE)
   {
      d.NumRenderTargets = 1;
      d.RTVFormats[0] = rt_format(s.rt);
   }
   if (s.writer)
   {
      /* the name, or by the shader's alpha of one or none the one there */
      D3D12_RENDER_TARGET_BLEND_DESC *b = &d.BlendState.RenderTarget[1];
      d.BlendState.IndependentBlendEnable = TRUE;
      b->BlendEnable = TRUE;
      b->SrcBlend = D3D12_BLEND_ONE;
      b->DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
      b->BlendOp = b->BlendOpAlpha = D3D12_BLEND_OP_ADD;
      b->SrcBlendAlpha = D3D12_BLEND_ONE;
      b->DestBlendAlpha = D3D12_BLEND_ZERO;
      b->LogicOp = D3D12_LOGIC_OP_NOOP;
      b->RenderTargetWriteMask = 7;
      d.NumRenderTargets = 2;
      d.RTVFormats[1] = dxgi_format(VKR_FMT_RGBA8, 2);
   }
   d.DSVFormat = s.has_depth ? DXGI_FORMAT_D32_FLOAT : DXGI_FORMAT_UNKNOWN;
   d.SampleDesc.Count = s.multisampled ? (UINT)r->cfg.msaa : 1;

   /* What the key does not say of the description names it too: a bias
    * in the key is a place in this session's list, so its values; the
    * samples; whether the bias is dynamic. */
   named = key;
   if (s.bias)
      named = hash_bytes(key, &r->bias[s.bias], sizeof(r->bias[0]));
   if (s.multisampled)
      named = hash_bytes(named, &r->cfg.msaa, sizeof(r->cfg.msaa));
   if (d.Flags)
      named = hash_bytes(named, &d.Flags, sizeof(d.Flags));
   return described_pipeline(r, &d, vs, fs, named, shape);
}

/* SPIR-V as DXIL, kept: what a pipeline state is built from */
static int code_make(vkr_renderer *r, void *scratch, dx_blob *blob, const uint32_t *words, unsigned count, d12_code *out)
{
   out->data = NULL;
   out->size = 0;
   if (!words || dxil_from_spirv(scratch, words, count, &r->bindings, blob) != 0 || blob->size < 20)
      return 0;
   out->data = (uint8_t*)malloc(blob->size);
   if (!out->data)
      return 0;
   memcpy(out->data, blob->data, blob->size);
   out->size = blob->size;
   /* the container's digest names it in the library */
   memcpy(&out->tag, blob->data + 4, sizeof(out->tag));
   return 1;
}

static void code_free(d12_code *c)
{
   free(c->data);
   c->data = NULL;
   c->size = 0;
}

static int create_shaders(vkr_renderer *r)
{
   spv_module *m = &r->spv;
   vkr_shader_config fixed;
   vkr_combiner_desc none;
   const uint32_t *w;
   unsigned count = 0;
   int k;

   for (k = 0; k < VKR_VS_COUNT; k++)
   {
      w = vkr_write_vertex(m, &r->cfg, k, &count);
      if (!code_make(r, r->scratch, &r->blob, w, count, &r->vs[k]))
         return 0;
   }
   for (k = 0; k < VKR_FS_COUNT; k++)
   {
      w = vkr_write_special(m, &r->cfg, k, &count);
      if (!code_make(r, r->scratch, &r->blob, w, count, &r->special_fs[k]))
         return 0;
   }
   memset(&none, 0, sizeof(none));
   fixed        = r->cfg;
   fixed.folded = 2;
   for (k = 0; k < VKR_VS_COUNT; k++)
   {
      w = vkr_write_vertex(m, &fixed, k, &count);
      if (!code_make(r, r->scratch, &r->blob, w, count, &r->fixed_vs[k]))
         return 0;
   }
   w = vkr_write_combiner(m, &fixed, &none, 1, &count);
   if (!code_make(r, r->scratch, &r->blob, w, count, &r->generic_fs))
      return 0;
   for (k = DXQ_FS_COPY; k < DXQ_COUNT; k++)
   {
      w = dxq_write(m, k, (unsigned)(r->cfg.msaa > 1 ? r->cfg.msaa : 1), &count);
      if (!code_make(r, r->scratch, &r->blob, w, count, &r->quad_fs[k]))
         return 0;
   }
   w = dxq_write(m, DXQ_VS, 1, &count);
   return code_make(r, r->scratch, &r->blob, w, count, &r->quad_vs);
}

/* The worker: a program's shader once, then its pipeline states. */
static void pipeline_work(void *user, mpsc_stack_node_t *node)
{
   vkr_renderer *r = (vkr_renderer*)user;
   d12_job *job = (d12_job*)node;
   vkr_program *p = job->program;
   ID3D12PipelineState *pso = NULL;

   if (!p)
      pso = build_pipeline(r, job->vs, job->fs, job->key, NULL);
   else
   {
      if (!p->fs.data && !p->fs_failed)
      {
         unsigned count = 0;
         const uint32_t *w = p->is_client
            ? (p->write_fs ? p->write_fs(&r->worker_spv, p->client_key, &count) : NULL)
            : vkr_write_combiner(&r->worker_spv, &r->cfg, &p->desc, 0, &count);
         if (!code_make(r, r->worker_scratch, &r->worker_blob, w, count, &p->fs))
            p->fs_failed = 1;
      }
      if (p->fs.data)
         pso = p->is_client
            ? build_pipeline(r, &p->client_vs, &p->fs, job->key, &p->layout)
            : build_pipeline(r, &r->vs[p->rect ? VKR_VS_RECT : VKR_VS_TRIANGLE], &p->fs, job->key, NULL);
   }
   /* published in its own entry, the moment it exists */
   job->entry->pso = pso;
   retro_atomic_store_release_int(&job->entry->status, pso ? D12_PS_READY : D12_PS_FAILED);
   retro_atomic_fetch_sub_int(&r->job_count, 1);
   mpsc_stack_push(&r->job_free_returned, &job->node);
}

static bool jobs_done(void *ctx)
{
   vkr_renderer *r = (vkr_renderer*)ctx;
   return retro_atomic_load_acquire_int(&r->job_count) == 0;
}

static d12_job *job_take(vkr_renderer *r)
{
   mpsc_stack_node_t *n = r->job_free;
   if (!n)
      n = mpsc_stack_drain(&r->job_free_returned);
   if (!n)
      return NULL;
   r->job_free = n->next;
   return (d12_job*)n;
}

static d12_pipe *pipe_lookup(vkr_renderer *r, uint32_t prog, uint64_t key)
{
   uint64_t h = (key ^ ((uint64_t)prog * (((uint64_t)0x9E3779B9u << 32) | 0x7F4A7C15u)));
   unsigned i, at;
   h ^= h >> 29;
   h *= ((uint64_t)0xBF58476Du << 32) | 0x1CE4E5B9u;
   h ^= h >> 32;
   at = (unsigned)h & (D12_MAX_PIPELINES - 1);
   for (i = 0; i < 256; i++)
   {
      d12_pipe *e = &r->pipes[(at + i) & (D12_MAX_PIPELINES - 1)];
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
static int pipe_queue(vkr_renderer *r, d12_pipe *e, vkr_program *p, const d12_code *vs, const d12_code *fs, uint64_t key)
{
   d12_job *job = job_take(r);
   if (!job)
      return 0;
   job->entry = e;
   job->program = p;
   job->vs = vs;
   job->fs = fs;
   job->key = key;
   retro_atomic_store_release_int(&e->status, D12_PS_PENDING);
   retro_atomic_fetch_add_int(&r->job_count, 1);
   rdp_worker_push(r->worker, &job->node);
   return 1;
}

static uint32_t special_id(int vs, int fs)
{
   return 0x80000000u | ((uint32_t)vs << 8) | (uint32_t)fs;
}

/* The state in @key as it is drawn with for a frontend's upscaler, with who
 * wrote each pixel beside the colour and no multisampling; or, where that is
 * what it is, as it is without one. 0 where there is no other */
static uint64_t twin_key(const vkr_renderer *r, uint64_t key)
{
   d12_state s;
   uint64_t twin = 0;
   memset(&s, 0, sizeof(s));
   memcpy(&s, &key, sizeof(s) < sizeof(key) ? sizeof(s) : sizeof(key));
   if (!r->writers_ready || (s.rt != D12_RT_RGBA8 && s.rt != D12_RT_R8))
      return 0;
   s.writer ^= 1;
   s.multisampled = !s.writer && r->cfg.msaa > 1;
   memcpy(&twin, &s, sizeof(s) < sizeof(twin) ? sizeof(s) : sizeof(twin));
   return twin;
}

/* A state met while a frontend's upscaler takes the frames is drawn with
 * again once it is switched off, and the other way round: its pipeline is
 * built then as this one is, behind, so that no draw is left out there. */
static void queue_twin(vkr_renderer *r, uint32_t prog, const d12_code *vs, const d12_code *fs, uint64_t key)
{
   const uint64_t twin = twin_key(r, key);
   d12_pipe *e = twin ? pipe_lookup(r, prog, twin) : NULL;
   if (e && retro_atomic_load_acquire_int(&e->status) == D12_PS_EMPTY)
      pipe_queue(r, e, NULL, vs, fs, twin);
}

/* A generic or special pipeline. prewarm built every one there is a state
 * for, so this finds it. Should one be missed the draw thread still never
 * compiles: the worker builds it for the next frame. */
static ID3D12PipelineState *fixed_pipeline(vkr_renderer *r, uint32_t prog, const d12_code *vs, const d12_code *fs, uint64_t key)
{
   d12_pipe *e = pipe_lookup(r, prog, key);
   const int status = e ? retro_atomic_load_acquire_int(&e->status) : D12_PS_FAILED;
   if (status == D12_PS_READY)
      return e->pso;
   if (status == D12_PS_LISTED || (r->listing && status == D12_PS_PENDING))
   {
      if (status == D12_PS_LISTED)
         pipe_queue(r, e, NULL, vs, fs, key);
      rdp_worker_wait(r->worker, jobs_done, r);
      return e->pso;
   }
   if (r->strict)
      abort(); /* tools/ci: prewarm no longer covers what the renderer draws */
   if (status == D12_PS_EMPTY)
   {
      pipe_queue(r, e, NULL, vs, fs, key);
      queue_twin(r, prog, vs, fs, key);
   }
   if (r->wait_fixed && e)
   {
      /* tools/ci: every frame as it is with each pipeline built */
      rdp_worker_wait(r->worker, jobs_done, r);
      if (retro_atomic_load_acquire_int(&e->status) == D12_PS_READY)
         return e->pso;
   }
   return NULL;
}

/* The pipeline the current program draws with in the current state, and
 * whether it is one whose ops are pushed. NULL: the draw is left out. */
static ID3D12PipelineState *pipeline_for_draw(vkr_renderer *r, int rect, int lines, int *generic)
{
   vkr_program *p = r->current;
   const uint64_t key = state_key(r, rect, lines);
   d12_pipe *e;
   int status;

   *generic = 0;
   if (p->is_special)
      return fixed_pipeline(r, special_id(p->vs_kind, p->fs_kind), &r->fixed_vs[p->vs_kind], &r->special_fs[p->fs_kind],
            fixed_key(special_id(p->vs_kind, p->fs_kind), key));
   e = pipe_lookup(r, p->id, key);
   status = e ? retro_atomic_load_acquire_int(&e->status) : D12_PS_FAILED;
   if (p->is_client)
   {
      /* tools/ci: every draw through the fallback, its own built or not */
      if (r->force_generic && p->fallback)
         status = D12_PS_FAILED;
      else if (status == D12_PS_EMPTY)
      {
         pipe_queue(r, e, p, NULL, NULL, key);
         status = D12_PS_PENDING;
      }
      if (status != D12_PS_READY && p->fallback)
      {
         /* its own, built behind; the fallback draws the same */
         e = pipe_lookup(r, p->fallback->id, key);
         status = e ? retro_atomic_load_acquire_int(&e->status) : D12_PS_FAILED;
         if (status == D12_PS_EMPTY)
            pipe_queue(r, e, p->fallback, NULL, NULL, key);
      }
      if (status != D12_PS_READY && !r->dynamic_bias)
      {
         /* a depth bias not met before, on a device that has it in the
          * pipeline: the same without it, until its own is built (a decal
          * may lose to what it lies on for as long) */
         d12_state s;
         uint64_t flat = 0;
         memset(&s, 0, sizeof(s));
         memcpy(&s, &key, sizeof(s) < sizeof(key) ? sizeof(s) : sizeof(key));
         if (s.bias)
         {
            s.bias = 0;
            memcpy(&flat, &s, sizeof(s) < sizeof(flat) ? sizeof(s) : sizeof(flat));
            e = pipe_lookup(r, p->fallback ? p->fallback->id : p->id, flat);
            status = e ? retro_atomic_load_acquire_int(&e->status) : D12_PS_FAILED;
         }
      }
      if (status != D12_PS_READY)
      {
         if (r->strict)
            abort(); /* tools/ci: the client's prewarm does not cover what it draws */
         return NULL;
      }
      *generic = 1; /* its ops are pushed, as the generic shader's are */
      return e->pso;
   }
   if (status == D12_PS_READY && !r->force_generic)
      return e->pso;
   if (status == D12_PS_EMPTY)
      pipe_queue(r, e, p, NULL, NULL, key);
   *generic = 1;
   return fixed_pipeline(r, 0, &r->fixed_vs[VKR_VS_TRIANGLE], &r->generic_fs, fixed_key(0, key));
}

/* ---- drawing ---- */

/* The image beside colour image @i that has who wrote its pixels, made with
 * its first draw as the frame buffer itself is; NULL where none is kept */
static d12_tex *writer_image(vkr_renderer *r, d12_image *i)
{
   d12_image *w;
   if (!r->writers || i->t.samples != 1 || i->t.levels != 1 || !color_attachable(i->t.fmt))
      return NULL;
   if (!i->writer && !(i->writer = vkr_texture_new(r)))
      return NULL;
   w = &r->images[i->writer];
   if (!w->t.res || w->t.w != i->t.w || w->t.h != i->t.h)
      vkr_texture_init(r, i->writer, VKR_FMT_RGBA8, 1, i->t.w, i->t.h, 0, 1, NULL, 0);
   return w->t.res ? &w->t : NULL;
}

/* The targets the draw framebuffer gives, and what a key takes of them.
 * 0 when there are none. */
static int targets_pick(vkr_renderer *r, d12_tex **color, d12_tex **depth)
{
   d12_tex *c = NULL, *d = NULL;
   r->target_writer = NULL;
   if (!r->draw_fbo)
   {
      if (!window_image(r, r->f))
         return 0;
      c = r->f;
   }
   else
   {
      const d12_fbo *o = &r->fbos[r->draw_fbo];
      c = o->color ? &r->images[o->color].t : NULL;
      d = o->depth ? &r->images[o->depth].t : NULL;
      if (c && (!c->res || !c->has_rtv))
         c = NULL;
      if (d && (!d->res || !d->is_depth))
         d = NULL;
      if (!c && !d)
         return 0;
      if (c)
         r->target_writer = writer_image(r, &r->images[o->color]);
   }
   *color = c;
   *depth = d;
   r->target_rt = c ? rt_kind(c->fmt) : D12_RT_NONE;
   r->target_depth = d != NULL;
   r->target_ms = (c ? c->samples : d->samples) > 1;
   return 1;
}

static void set_unit(vkr_renderer *r, unsigned k, uint32_t slot, uint16_t sampler)
{
   if (r->set_srv[k] != slot)
   {
      ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(r->list, D12_ROOT_SRV + k, SRV_GPU(r, slot));
      r->set_srv[k] = slot;
   }
   if (r->set_smp[k] != sampler)
   {
      ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(r->list, D12_ROOT_SAMPLER + k,
            gpu_at(r->sampler_gpu, r->sampler_step, sampler));
      r->set_smp[k] = sampler;
   }
}

/* The depth images the shaders read and write as they draw: their tables,
 * and what one draw wrote there seen by the next */
static void set_storage(vkr_renderer *r, d12_tex **z_out, d12_tex **dz_out)
{
   D3D12_RESOURCE_BARRIER b;
   d12_tex *t[2];
   unsigned k;
   t[0] = &r->images[r->bound[VKR_BIND_DEPTH_Z]].t;
   t[1] = &r->images[r->bound[VKR_BIND_DEPTH_DZ]].t;
   for (k = 0; k < 2; k++)
   {
      if (!t[k]->res || !t[k]->has_uav || t[k] == r->target_color_tex)
         t[k] = &r->images[r->dummy_storage].t;
      want_state(r, t[k], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      if (r->set_uav[k] != t[k]->slot)
      {
         ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(r->list, D12_ROOT_UAV + k, UAV_GPU(r, t[k]->slot));
         r->set_uav[k] = t[k]->slot;
      }
   }
   memset(&b, 0, sizeof(b));
   b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
   ID3D12GraphicsCommandList_ResourceBarrier(r->list, 1, &b);
   *z_out = t[0];
   *dz_out = t[1];
}

/* Each unit's image where the draw can read it, a dummy where it cannot:
 * none bound, one of the wrong kind, or one the draw writes (which D3D11
 * unbinds by itself) */
static void set_units(vkr_renderer *r, const d12_tex *z, const d12_tex *dz)
{
   unsigned u;
   for (u = VKR_BIND_TEX0; u < VKR_BIND_DEPTH_Z; u++)
   {
      unsigned h = r->bound[u];
      const unsigned k = u - VKR_BIND_TEX0;
      d12_image *im = &r->images[h];
      unsigned dummy;
      int usable = h && im->t.res && &im->t != r->target_color_tex && &im->t != r->target_depth_tex
         && &im->t != z && &im->t != dz;
      if (u == VKR_BIND_MS0 || u == VKR_BIND_MS1)
      {
         dummy = r->dummy_ms;
         usable = usable && im->t.samples > 1;
      }
      else
      {
         dummy = u == VKR_BIND_ZLUT || u == VKR_BIND_TLUT ? r->dummy_uint
            : u == VKR_BIND_DEPTH ? r->dummy_depth : r->dummy_color;
         usable = usable && im->t.samples == 1;
      }
      if (!usable)
      {
         h = dummy;
         im = &r->images[h];
      }
      if (!h)
      {
         /* no multisampling: nothing reads the unit; slot 0 is a null view */
         set_unit(r, k, 0, r->point_clamp);
         continue;
      }
      if (!(im->t.is_depth && (im->t.state & D3D12_RESOURCE_STATE_DEPTH_READ)))
         want_state(r, &im->t, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
      set_unit(r, k, im->t.slot, im->sampler);
   }
}

static void set_flip(vkr_renderer *r, int window)
{
   static const float flips[2][4] = { { 1.f, 0.f, 0.f, 0.f }, { -1.f, 0.f, 0.f, 0.f } };
   if (r->set_flip != window)
   {
      ID3D12GraphicsCommandList_SetGraphicsRoot32BitConstants(r->list, D12_ROOT_FLIP, 4, flips[window], 0);
      r->set_flip = window;
   }
}

static void set_topology(vkr_renderer *r, int topology)
{
   static const D3D12_PRIMITIVE_TOPOLOGY t[3] = {
      D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST, D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, D3D_PRIMITIVE_TOPOLOGY_LINELIST
   };
   if (r->set_topology != topology)
   {
      ID3D12GraphicsCommandList_IASetPrimitiveTopology(r->list, t[topology]);
      r->set_topology = topology;
   }
}

static void set_pipeline(vkr_renderer *r, ID3D12PipelineState *pso)
{
   if (r->set_pso != pso)
   {
      ID3D12GraphicsCommandList_SetPipelineState(r->list, pso);
      r->set_pso = pso;
      /* a pipeline state brings its own depth bias: the dynamic one is set after it */
      r->set_bias_valid = 0;
   }
}

/* the push block, written to the ring when it changed */
static void write_push(vkr_renderer *r, const d12_push *p)
{
   if (!r->push_valid || memcmp(p, &r->push, sizeof(*p)))
   {
      uint8_t *dst = cb_reserve(r, D12_PUSH_BYTES, &r->push_offset);
      if (!dst)
         return;
      memcpy(dst, p, sizeof(*p));
      r->push = *p;
      r->push_valid = 1;
   }
}

static void set_vertices(vkr_renderer *r, uint64_t at, UINT stride, int indexed)
{
   const UINT64 offset = at % r->geo.bytes;
   /* drawn: no longer kept past the lists that read them */
   r->geo.hold = D12_NO_HOLD;
   if (r->set_vb_stride != stride || r->set_vb_offset != offset)
   {
      D3D12_VERTEX_BUFFER_VIEW v;
      v.BufferLocation = r->geo.va + offset;
      v.SizeInBytes = (UINT)(r->geo.bytes - offset);
      v.StrideInBytes = stride;
      ID3D12GraphicsCommandList_IASetVertexBuffers(r->list, 0, 1, &v);
      r->set_vb_stride = stride;
      r->set_vb_offset = offset;
   }
   if (indexed && !r->set_ib)
   {
      D3D12_INDEX_BUFFER_VIEW v;
      v.BufferLocation = r->geo.va;
      v.SizeInBytes = (UINT)r->geo.bytes;
      v.Format = DXGI_FORMAT_R16_UINT;
      ID3D12GraphicsCommandList_IASetIndexBuffer(r->list, &v);
      r->set_ib = 1;
   }
}

/* clip_enable for the generic and special programs, which are told what
 * their pipeline has not */
static int folded_word(const vkr_renderer *r, int rect, int lines)
{
   int word = (r->clip ? VKR_PUSH_CLIP_FAR : 0) | (r->depth_clamp ? 0 : VKR_PUSH_CLIP_BOTH) | (rect ? VKR_PUSH_RECT : 0);
   if (!lines && r->enable[VKR_CAP_CULL])
      word |= r->cull_mode == VKR_CULL_FRONT ? VKR_PUSH_CULL_FRONT : r->cull_mode == VKR_CULL_BACK ? VKR_PUSH_CULL_BACK : 0;
   return word;
}

static int draw_setup(vkr_renderer *r, int rect, int topology, int indexed)
{
   vkr_program *p = r->current;
   ID3D12PipelineState *pso;
   d12_tex *color = NULL, *depth = NULL, *z = NULL, *dz = NULL;
   d12_push push;
   UINT stride;
   int generic = 0;

   frame_begin(r);
   if (!p)
      return 0;
   /* GL's and Vulkan's both faces culled: no triangle is drawn. D3D has no
    * such state. */
   if (topology != VKR_TOPO_LINES && r->enable[VKR_CAP_CULL] && r->cull_mode == VKR_CULL_BOTH)
      return 0;
   r->depth_ro = samples_depth_attachment(r);
   if (!targets_pick(r, &color, &depth))
      return 0;
   pso = pipeline_for_draw(r, rect, topology == VKR_TOPO_LINES, &generic);
   if (!pso)
      return 0;
   stride = p->is_special || rect ? (UINT)sizeof(vkr_rect_vertex)
      : p->is_client ? p->layout.stride : (UINT)sizeof(vkr_tri_vertex);

   memset(&push, 0, sizeof(push));
   if (generic)
   {
      memcpy(push.draw.ops, p->desc.ops, sizeof(push.draw.ops));
      push.draw.flags = p->desc.flags;
   }
   if (p->is_special || p->is_client)
      memcpy(push.draw.special, p->special, sizeof(push.draw.special));
   push.draw.clip_enable = p->is_special || (generic && !p->is_client)
      ? folded_word(r, rect, topology == VKR_TOPO_LINES) : r->clip;
   if (!rect && r->draw_fbo != 0)
   {
      /* in clip space: twice the pixels over the viewport's */
      push.draw.jitter[0] = r->vp[2] > 0.f ? 2.f * r->jitter[0] / r->vp[2] : 0.f;
      push.draw.jitter[1] = r->vp[3] > 0.f ? 2.f * r->jitter[1] / r->vp[3] : 0.f;
   }
   if (r->target_writer)
      vkr_writer_push(push.writer, r->writer_name, r->enable[VKR_CAP_BLEND], r->blend_src, r->blend_dst, r->no_rgb);
   {
      /* The uniforms first, as the ring may have to wait for the GPU, and
       * the list is then a new one. The values and the push block are in
       * the ring together: where one goes round it, the other is no
       * longer kept, and is written again. */
      uint32_t stamp;
      do
      {
         stamp = r->stamp;
         if (p->has_slot && p->slot_stamp != r->stamp && p->last_bytes)
            vkr_values_raw(r, p, &p->last, p->last_bytes);
         write_push(r, &push);
      } while (stamp != r->stamp);
   }

   set_targets(r, color, r->target_writer, depth, depth && r->depth_ro);
   if (r->cfg.n64_depth_compare)
      set_storage(r, &z, &dz);
   if (r->dirty_vp)
      flush_viewport(r);
   set_pipeline(r, pso);
   if (!r->set_blend_color_valid || memcmp(r->blend_color, r->set_blend_color, sizeof(r->blend_color)))
   {
      ID3D12GraphicsCommandList_OMSetBlendFactor(r->list, r->blend_color);
      memcpy(r->set_blend_color, r->blend_color, sizeof(r->blend_color));
      r->set_blend_color_valid = 1;
   }
   if (r->dynamic_bias)
   {
      const int on = r->enable[VKR_CAP_POLY_OFFSET];
      const float units = on ? r->bias_units : 0.f, factor = on ? r->bias_factor : 0.f;
      if (!r->set_bias_valid || units != r->set_bias[0] || factor != r->set_bias[1])
      {
         ((d12_depth_bias_fn)D12_METHOD(r->list9, D12_SLOT_LIST9_DEPTH_BIAS))(r->list9, units, 0.f, factor);
         r->set_bias[0] = units;
         r->set_bias[1] = factor;
         r->set_bias_valid = 1;
      }
   }
   set_flip(r, r->draw_fbo == 0);
   if (r->set_push != r->push_offset)
   {
      ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(r->list, D12_ROOT_PUSH, r->cb.va + r->push_offset);
      r->set_push = r->push_offset;
   }
   if (r->set_values != r->values_offset)
   {
      ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(r->list, D12_ROOT_VALUES, r->cb.va + r->values_offset);
      r->set_values = r->values_offset;
   }
   set_units(r, z, dz);
   set_topology(r, topology);
   set_vertices(r, r->vb_at, stride, indexed);
   return 1;
}

/* A draw left out leaves its vertices behind */
static int draw_begin(vkr_renderer *r, int rect, int topology, int indexed)
{
   const int ok = draw_setup(r, rect, topology, indexed);
   if (!ok)
      r->geo.hold = D12_NO_HOLD;
   return ok;
}

vkr_tri_vertex *vkr_tri_reserve(vkr_renderer *r, unsigned count)
{
   return (vkr_tri_vertex*)geo_reserve(r, count * sizeof(vkr_tri_vertex), sizeof(vkr_tri_vertex), &r->vb_at);
}

vkr_rect_vertex *vkr_rect_reserve(vkr_renderer *r, unsigned count)
{
   return (vkr_rect_vertex*)geo_reserve(r, count * sizeof(vkr_rect_vertex), sizeof(vkr_rect_vertex), &r->vb_at);
}

uint16_t *vkr_index_reserve(vkr_renderer *r, unsigned count)
{
   return (uint16_t*)geo_reserve(r, count * sizeof(uint16_t), 2, &r->ib_at);
}

void *vkr_vertex_reserve(vkr_renderer *r, unsigned count, size_t stride)
{
   const size_t align = stride && stride % sizeof(float) == 0 ? stride : sizeof(float);
   return geo_reserve(r, (size_t)count * stride, align, &r->vb_at);
}

void *vkr_vertex_open(vkr_renderer *r, unsigned count, size_t stride)
{
   void *v = vkr_vertex_reserve(r, count, stride);
   r->open_at = r->vb_at;
   r->open_end = r->vb_at + (uint64_t)count * stride;
   r->open_valid = v != NULL;
   return v;
}

void vkr_vertex_close(vkr_renderer *r, size_t used)
{
   /* the rest given back while nothing was reserved after it */
   if (r->open_valid && r->geo.head == r->open_end && used <= r->open_end - r->open_at)
      r->geo.head = r->open_at + used;
   r->open_valid = 0;
}

void vkr_draw_tris(vkr_renderer *r, int topology, unsigned vertices, unsigned indices)
{
   if (!draw_begin(r, 0, topology, indices != 0))
      return;
   if (indices)
      ID3D12GraphicsCommandList_DrawIndexedInstanced(r->list, indices, 1,
            (UINT)((r->ib_at % r->geo.bytes) / sizeof(uint16_t)), 0, 0);
   else
      ID3D12GraphicsCommandList_DrawInstanced(r->list, vertices, 1, 0, 0);
}

void vkr_draw_rects(vkr_renderer *r, int topology, unsigned vertices)
{
   if (!draw_begin(r, 1, topology == VKR_TOPO_STRIP ? VKR_TOPO_STRIP : VKR_TOPO_TRIANGLES, 0))
      return;
   ID3D12GraphicsCommandList_DrawInstanced(r->list, vertices, 1, 0, 0);
}

/* D3D12 lines are one pixel wide */
void vkr_draw_line(vkr_renderer *r, unsigned vertices, float width)
{
   (void)width;
   if (!draw_begin(r, 0, VKR_TOPO_LINES, 0))
      return;
   ID3D12GraphicsCommandList_DrawInstanced(r->list, vertices, 1, 0, 0);
}

void vkr_writer(vkr_renderer *r, unsigned name)
{
   r->writer_name = name;
}

int vkr_writers(vkr_renderer *r, int on)
{
   on = on && r->writers_ready;
   if (r->writers == on)
      return on;
   if (on && !r->writers_awaited)
   {
      /* (queued at load: nothing to wait for but in the first moments) */
      rdp_worker_wait(r->worker, jobs_done, r);
      r->writers_awaited = 1;
   }
   r->writers = on;
   r->writer_name = 0;
   r->dirty_targets = 1;
   return on;
}

void vkr_jitter(vkr_renderer *r, float x, float y)
{
   r->jitter[0] = x;
   r->jitter[1] = y;
}

void vkr_get_viewport(const vkr_renderer *r, float *xywh)
{
   memcpy(xywh, r->vp, sizeof(r->vp));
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

/* ---- state setters ---- */

void vkr_enable(vkr_renderer *r, int cap, int on)
{
   if (r->enable[cap] == on)
      return;
   r->enable[cap] = on;
   if (cap == VKR_CAP_SCISSOR)
      r->dirty_vp = 1;
}

int vkr_is_enabled(const vkr_renderer *r, int cap) { return r->enable[cap]; }

void vkr_set_clamp(vkr_renderer *r, int depth_clamp, int clip)
{
   r->depth_clamp = depth_clamp;
   r->clip = clip;
}

void vkr_cull(vkr_renderer *r, int mode) { r->cull_mode = mode; }
void vkr_depth_write(vkr_renderer *r, int on) { r->depth_write_on = on; }
void vkr_depth_compare(vkr_renderer *r, int cmp) { r->depth_cmp = cmp; }

void vkr_viewport(vkr_renderer *r, int x, int y, int w, int h)
{
   if (r->vp[0] == (float)x && r->vp[1] == (float)y && r->vp[2] == (float)w && r->vp[3] == (float)h)
      return;
   r->vp[0] = (float)x;
   r->vp[1] = (float)y;
   r->vp[2] = (float)w;
   r->vp[3] = (float)h;
   r->dirty_vp = 1;
}

void vkr_scissor(vkr_renderer *r, int x, int y, int w, int h)
{
   r->sc[0] = x;
   r->sc[1] = y;
   r->sc[2] = w < 0 ? 0 : w;
   r->sc[3] = h < 0 ? 0 : h;
   r->dirty_vp = 1;
}

void vkr_blend(vkr_renderer *r, int src, int dst, int src_a, int dst_a)
{
   r->blend_src = src;
   r->blend_dst = dst;
   r->blend_src_a = src_a;
   r->blend_dst_a = dst_a;
}

void vkr_color_mask(vkr_renderer *r, int rgb, int alpha)
{
   r->no_rgb = rgb ? 0 : 1;
   r->no_alpha = alpha ? 0 : 1;
}

void vkr_blend_color(vkr_renderer *r, float cr, float g, float b, float a)
{
   r->blend_color[0] = cr;
   r->blend_color[1] = g;
   r->blend_color[2] = b;
   r->blend_color[3] = a;
}

void vkr_polygon_offset(vkr_renderer *r, float factor, float units)
{
   r->bias_factor = factor;
   r->bias_units = units;
}

/* ---- the renderer's own rects: clears, blits and resolves ---- */

/* The rect's four vertices, before anything of it is set in the list: the
 * ring may have to wait for the GPU, and the list is then a new one */
static int quad_reserve(vkr_renderer *r)
{
   r->quad_vertices = (vkr_rect_vertex*)geo_reserve(r, 4 * sizeof(vkr_rect_vertex), sizeof(vkr_rect_vertex), &r->quad_at);
   return r->quad_vertices != NULL;
}

/* One rect over pixels x0..x1, y0..y1 of the targets set (@tw x @th), rows
 * from the top of their memory, giving the fragment shader @a, through
 * the renderer's own shader @kind; @mask: bit 0 writes no colour, bit 1 no
 * alpha. What the draw changes is set again by the next one. */
static void quad(vkr_renderer *r, unsigned tw, unsigned th, float x0, float y0, float x1, float y1,
      float z, const float *a, int kind, unsigned mask)
{
   vkr_rect_vertex *v = r->quad_vertices;
   ID3D12PipelineState *pso;
   D3D12_VIEWPORT vp;
   D3D12_RECT sc;
   unsigned k;
   float xs[4], ys[4];

   if (r->target_rt == D12_RT_NONE)
      mask = 0;
   pso = r->quad_pso[kind][r->target_rt][r->target_depth ? 1 : 0][r->target_ms ? 1 : 0][mask & 3];
   if (!pso)
   {
      r->geo.hold = D12_NO_HOLD;
      return;
   }
   xs[0] = xs[2] = x0; xs[1] = xs[3] = x1;
   ys[0] = ys[1] = y0; ys[2] = ys[3] = y1;
   for (k = 0; k < 4; k++)
   {
      /* Vulkan's clip space for rows from the top; the shader negates y */
      v[k].x = 2.f * xs[k] / (float)tw - 1.f;
      v[k].y = 2.f * ys[k] / (float)th - 1.f;
      v[k].z = z;
      v[k].w = 1.f;
      v[k].s0 = a[0];
      v[k].t0 = a[1];
      v[k].s1 = a[2];
      v[k].t1 = a[3];
   }
   if (a[4] == 1.f)
   {
      /* texture coordinates over the rect: a[0..3] are s0 t0 s1 t1 */
      v[1].s0 = v[3].s0 = a[2];
      v[2].t0 = v[3].t0 = a[3];
      v[0].s1 = v[1].s1 = v[2].s1 = v[3].s1 = 0.f;
      v[0].t1 = v[1].t1 = v[2].t1 = v[3].t1 = 0.f;
   }
   vp.TopLeftX = vp.TopLeftY = 0.f;
   vp.Width = (float)tw;
   vp.Height = (float)th;
   vp.MinDepth = 0.f;
   vp.MaxDepth = 1.f;
   ID3D12GraphicsCommandList_RSSetViewports(r->list, 1, &vp);
   sc.left = sc.top = 0;
   sc.right = (LONG)tw;
   sc.bottom = (LONG)th;
   ID3D12GraphicsCommandList_RSSetScissorRects(r->list, 1, &sc);
   r->dirty_vp = 1;
   set_flip(r, 0);
   set_pipeline(r, pso);
   set_topology(r, VKR_TOPO_STRIP);
   set_vertices(r, r->quad_at, sizeof(vkr_rect_vertex), 0);
   ID3D12GraphicsCommandList_DrawInstanced(r->list, 4, 1, 0, 0);
}

static void quad_source(vkr_renderer *r, d12_tex *t, int unit, uint16_t sampler)
{
   if (!(t->is_depth && (t->state & D3D12_RESOURCE_STATE_DEPTH_READ)))
      want_state(r, t, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
   set_unit(r, (unsigned)unit - VKR_BIND_TEX0, t->slot, sampler);
}

/* Nobody wrote what is cleared of the colour image @h: all of it, or @rect */
static void clear_writer(vkr_renderer *r, unsigned h, const D3D12_RECT *rect)
{
   static const float nobody[4] = { 0.f, 0.f, 0.f, 0.f };
   d12_tex *w = r->writers && r->images[h].writer ? &r->images[r->images[h].writer].t : NULL;
   if (!w || !w->res)
      return;
   want_state(r, w, D3D12_RESOURCE_STATE_RENDER_TARGET);
   ID3D12GraphicsCommandList_ClearRenderTargetView(r->list, RTV_CPU(r, w->slot), nobody, rect ? 1 : 0, rect);
}

void vkr_clear_color(vkr_renderer *r, float cr, float g, float b, float a)
{
   float c[4];
   d12_tex *t = NULL;
   frame_begin(r);
   c[0] = cr; c[1] = g; c[2] = b; c[3] = a;
   if (!r->draw_fbo)
   {
      if (window_image(r, r->f))
         t = r->f;
   }
   else if (r->fbos[r->draw_fbo].color)
      t = &r->images[r->fbos[r->draw_fbo].color].t;
   if (t && t->res && t->has_rtv)
   {
      want_state(r, t, D3D12_RESOURCE_STATE_RENDER_TARGET);
      ID3D12GraphicsCommandList_ClearRenderTargetView(r->list, RTV_CPU(r, t->slot), c, 0, NULL);
      if (r->draw_fbo)
         clear_writer(r, r->fbos[r->draw_fbo].color, NULL);
   }
}

void vkr_clear_depth(vkr_renderer *r, float depth)
{
   d12_tex *t;
   frame_begin(r);
   if (!r->draw_fbo || !r->fbos[r->draw_fbo].depth)
      return;
   t = &r->images[r->fbos[r->draw_fbo].depth].t;
   if (t->res && t->is_depth)
   {
      want_state(r, t, D3D12_RESOURCE_STATE_DEPTH_WRITE);
      ID3D12GraphicsCommandList_ClearDepthStencilView(r->list, DSV_CPU(r, t->slot, 0), D3D12_CLEAR_FLAG_DEPTH,
            depth, 0, 0, NULL);
   }
}

/* As glClear: inside the scissor while it is on, and only what the colour
 * mask writes */
void vkr_clear_masked(vkr_renderer *r, const float *rgba, int depth, float z)
{
   const d12_fbo *o;
   d12_tex *c = NULL, *d = NULL;
   unsigned w, h;
   int x0 = 0, y0 = 0, x1, y1;

   frame_begin(r);
   if (!r->draw_fbo)
      return;
   o = &r->fbos[r->draw_fbo];
   if (rgba && !(r->no_rgb && r->no_alpha) && o->color && r->images[o->color].t.has_rtv)
      c = &r->images[o->color].t;
   if (depth && o->depth && r->images[o->depth].t.is_depth)
      d = &r->images[o->depth].t;
   if ((!c || !c->res) && (!d || !d->res))
      return;
   target_size(r, &w, &h);
   x1 = (int)w;
   y1 = (int)h;
   if (r->enable[VKR_CAP_SCISSOR])
   {
      if (r->sc[0] > x0) x0 = r->sc[0];
      if (r->sc[1] > y0) y0 = r->sc[1];
      if (r->sc[0] + r->sc[2] < x1) x1 = r->sc[0] + r->sc[2];
      if (r->sc[1] + r->sc[3] < y1) y1 = r->sc[1] + r->sc[3];
   }
   if (x1 <= x0 || y1 <= y0)
      return;
   if (!(c && (r->no_rgb || r->no_alpha)))
   {
      /* the views clear a rectangle themselves */
      D3D12_RECT rect;
      rect.left = x0;
      rect.top = y0;
      rect.right = x1;
      rect.bottom = y1;
      if (c)
      {
         want_state(r, c, D3D12_RESOURCE_STATE_RENDER_TARGET);
         ID3D12GraphicsCommandList_ClearRenderTargetView(r->list, RTV_CPU(r, c->slot), rgba, 1, &rect);
         clear_writer(r, o->color, &rect);
      }
      if (d)
      {
         want_state(r, d, D3D12_RESOURCE_STATE_DEPTH_WRITE);
         ID3D12GraphicsCommandList_ClearDepthStencilView(r->list, DSV_CPU(r, d->slot, 0), D3D12_CLEAR_FLAG_DEPTH,
               z, 0, 1, &rect);
      }
      return;
   }
   {
      /* a rect through the mask; offscreen rows are GL's: the scissor's y is the row */
      float a[5];
      if (!quad_reserve(r))
         return;
      a[0] = rgba[0];
      a[1] = rgba[1];
      a[2] = rgba[2];
      a[3] = rgba[3];
      a[4] = 0.f;
      set_targets(r, c, NULL, d, 0);
      quad(r, w, h, (float)x0, (float)y0, (float)x1, (float)y1, z, a, DXQ_FS_CLEAR,
            (unsigned)((r->no_rgb ? 1 : 0) | (r->no_alpha ? 2 : 0)));
      r->dirty_targets = 1;
   }
}

/* ---- blit ---- */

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

int vkr_blit(vkr_renderer *r, unsigned read, unsigned draw,
      int sx0, int sy0, int sx1, int sy1, int dx0, int dy0, int dx1, int dy1,
      int color, int depth, int linear)
{
   d12_tex *src, *dst;
   float a[5];

   frame_begin(r);
   if (color)
   {
      unsigned tw, th;
      if (!read || !r->fbos[read].color)
         return 0;
      src = &r->images[r->fbos[read].color].t;
      if (!src->res)
         return 0;
      blit_clip_axis(src->w, &sx0, &sx1, &dx0, &dx1);
      blit_clip_axis(src->h, &sy0, &sy1, &dy0, &dy1);
      if (draw == 0)
      {
         if (!window_image(r, r->f))
            return 0;
         dst = r->f;
         /* GL's window is bottom-up, this one is top-down */
         dy0 = (int)dst->h - dy0;
         dy1 = (int)dst->h - dy1;
      }
      else
      {
         if (!r->fbos[draw].color)
            return 0;
         dst = &r->images[r->fbos[draw].color].t;
         if (!dst->res || !dst->has_rtv)
            return 0;
      }
      if (dst == src || !quad_reserve(r))
         return 0;
      tw = dst->w;
      th = dst->h;
      set_targets(r, dst, NULL, NULL, 0);
      r->dirty_targets = 1;
      if (src->samples > 1)
      {
         /* a resolve: unscaled, the texel at each pixel's offset */
         const int ox = (sx0 < sx1 ? sx0 : sx1) - (dx0 < dx1 ? dx0 : dx1);
         const int oy = (sy0 < sy1 ? sy0 : sy1) - (dy0 < dy1 ? dy0 : dy1);
         const int x0 = dx0 < dx1 ? dx0 : dx1, y0 = dy0 < dy1 ? dy0 : dy1;
         const int w = abs(sx1 - sx0), h = abs(sy1 - sy0);
         quad_source(r, src, VKR_BIND_MS0, r->point_clamp);
         /* texel coordinates interpolated over the rect: corners' values */
         a[0] = (float)(x0 + ox);
         a[1] = (float)(y0 + oy);
         a[2] = (float)(x0 + ox + w);
         a[3] = (float)(y0 + oy + h);
         a[4] = 1.f;
         quad(r, tw, th, (float)x0, (float)y0, (float)(x0 + w), (float)(y0 + h), 0.f, a, DXQ_FS_COLOR_RESOLVE, 0);
      }
      else
      {
         quad_source(r, src, VKR_BIND_TEX0, linear ? r->linear_clamp : r->point_clamp);
         a[0] = (float)sx0 / (float)src->w;
         a[1] = (float)sy0 / (float)src->h;
         a[2] = (float)sx1 / (float)src->w;
         a[3] = (float)sy1 / (float)src->h;
         a[4] = 1.f;
         quad(r, tw, th, (float)dx0, (float)dy0, (float)dx1, (float)dy1, 0.f, a, DXQ_FS_COPY, 0);
      }
   }

   if (depth)
   {
      if (!read || !draw || !r->fbos[read].depth || !r->fbos[draw].depth)
         return color;
      src = &r->images[r->fbos[read].depth].t;
      dst = &r->images[r->fbos[draw].depth].t;
      if (!src->res || !dst->res || !dst->is_depth || src == dst)
         return color;
      if (src->samples > 1 && dst->samples != 1)
         return 1;
      if (!quad_reserve(r))
         return color;
      set_targets(r, NULL, NULL, dst, 0);
      r->dirty_targets = 1;
      if (src->samples > 1)
      {
         /* no blit takes a multisampled image: a whole, unscaled resolve */
         a[0] = a[1] = a[2] = a[3] = a[4] = 0.f;
         quad_source(r, src, VKR_BIND_MS0, r->point_clamp);
         quad(r, dst->w, dst->h, 0.f, 0.f, (float)dst->w, (float)dst->h, 0.f, a, DXQ_FS_DEPTH_RESOLVE, 0);
         return 1;
      }
      blit_clip_axis(src->w, &sx0, &sx1, &dx0, &dx1);
      blit_clip_axis(src->h, &sy0, &sy1, &dy0, &dy1);
      quad_source(r, src, VKR_BIND_TEX0, r->point_clamp);
      a[0] = (float)sx0 / (float)src->w;
      a[1] = (float)sy0 / (float)src->h;
      a[2] = (float)sx1 / (float)src->w;
      a[3] = (float)sy1 / (float)src->h;
      a[4] = 1.f;
      quad(r, dst->w, dst->h, (float)dx0, (float)dy0, (float)dx1, (float)dy1, 0.f, a, DXQ_FS_DEPTH_COPY, 0);
   }
   return 1;
}

/* ---- readback ---- */

vkr_readback *vkr_readback_new(vkr_renderer *r, size_t bytes)
{
   vkr_readback *rb = (vkr_readback*)calloc(1, sizeof(*rb));
   (void)r;
   if (!rb)
      return NULL;
   rb->backend = VKR_BACKEND_D3D12;
   rb->data = (uint8_t*)malloc(bytes ? bytes : 1);
   if (!rb->data)
   {
      free(rb);
      return NULL;
   }
   rb->rows = rb->data;
   rb->bytes = bytes;
   return rb;
}

void vkr_readback_delete(vkr_renderer *r, vkr_readback *rb)
{
   if (!rb)
      return;
   if (rb->buf)
      trash(r, rb->buf, -1, 0, 0, 0);
   free(rb->data);
   free(rb);
}

void vkr_readback_tex(vkr_renderer *r, vkr_readback *rb, unsigned tex, int x, int y, unsigned w, unsigned hgt)
{
   D3D12_TEXTURE_COPY_LOCATION from, to;
   d12_tex *t;
   unsigned bpp, cw, ch;
   size_t pitch, need;

   if (!rb || !tex || tex >= D12_MAX_IMAGES)
      return;
   t = &r->images[tex].t;
   if (!t->res || t->samples > 1 || x < 0 || y < 0 || x + (int)w > t->w || y + (int)hgt > t->h || !w || !hgt)
      return;
   frame_begin(r);
   bpp = texel_bytes(t->fmt);
   /* a depth image is copied whole */
   cw = t->is_depth ? t->w : w;
   ch = t->is_depth ? t->h : hgt;
   pitch = r->free_pitch && !t->is_depth ? (size_t)cw * bpp : ((size_t)cw * bpp + 255u) & ~(size_t)255u;
   need = pitch * (ch - 1) + (size_t)cw * bpp;
   if (!rb->buf || rb->buf_bytes < need)
   {
      D3D12_HEAP_PROPERTIES hp;
      D3D12_RESOURCE_DESC d;
      ID3D12Resource *buf = NULL;
      void *map = NULL;
      memset(&hp, 0, sizeof(hp));
      hp.Type = D3D12_HEAP_TYPE_READBACK;
      memset(&d, 0, sizeof(d));
      d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
      d.Width = (need + 65535u) & ~(size_t)65535u;
      d.Height = 1;
      d.DepthOrArraySize = 1;
      d.MipLevels = 1;
      d.SampleDesc.Count = 1;
      d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
      if (FAILED(ID3D12Device_CreateCommittedResource(r->dev, &hp, D3D12_HEAP_FLAG_NONE, &d,
                  D3D12_RESOURCE_STATE_COPY_DEST, NULL, &d12_iid_resource, (void**)&buf))
            || FAILED(ID3D12Resource_Map(buf, 0, NULL, &map)))
      {
         release(buf);
         return;
      }
      if (rb->buf)
         trash(r, rb->buf, -1, 0, 0, 0);
      rb->buf = buf;
      rb->map = (uint8_t*)map;
      rb->buf_bytes = (size_t)d.Width;
   }
   want_state(r, t, D3D12_RESOURCE_STATE_COPY_SOURCE);
   memset(&from, 0, sizeof(from));
   memset(&to, 0, sizeof(to));
   from.pResource = t->res;
   from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
   to.pResource = rb->buf;
   to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
   to.PlacedFootprint.Footprint.Format = t->is_depth ? DXGI_FORMAT_R32_TYPELESS : dxgi_format(t->fmt, 0);
   to.PlacedFootprint.Footprint.Width = cw;
   to.PlacedFootprint.Footprint.Height = ch;
   to.PlacedFootprint.Footprint.Depth = 1;
   to.PlacedFootprint.Footprint.RowPitch = (UINT)pitch;
   if (t->is_depth)
      ID3D12GraphicsCommandList_CopyTextureRegion(r->list, &to, 0, 0, 0, &from, NULL);
   else
   {
      D3D12_BOX box;
      box.left = (UINT)x;
      box.top = (UINT)y;
      box.right = (UINT)x + w;
      box.bottom = (UINT)y + hgt;
      box.front = 0;
      box.back = 1;
      ID3D12GraphicsCommandList_CopyTextureRegion(r->list, &to, 0, 0, 0, &from, &box);
   }
   rb->whole = t->is_depth;
   rb->x = (unsigned)x;
   rb->y = (unsigned)y;
   rb->w = w;
   rb->h = hgt;
   rb->bpp = bpp;
   rb->pitch = (unsigned)pitch;
   rb->value = r->submitted + 1;
   rb->pending = 1;
}

void vkr_readback_fbo(vkr_renderer *r, vkr_readback *rb, int x, int y, unsigned w, unsigned hgt, int depth)
{
   d12_fbo *o = &r->fbos[r->read_fbo];
   vkr_readback_tex(r, rb, depth ? o->depth : o->color, x, y, w, hgt);
}

int vkr_readback_ready(vkr_renderer *r, vkr_readback *rb, int wait)
{
   const uint8_t *base;
   size_t tight;
   unsigned row;
   if (!rb || !rb->pending)
      return 1;
   if (rb->value > r->submitted)
   {
      /* still being recorded: a wait is a real CPU reader, so it goes now */
      if (!wait)
         return 0;
      submit(r);
   }
   if (wait)
      wait_value(r, rb->value);
   else if (ID3D12Fence_GetCompletedValue(r->fence) < rb->value)
      return 0;
   tight = (size_t)rb->w * rb->bpp;
   base = rb->map + (rb->whole ? (size_t)rb->y * rb->pitch + (size_t)rb->x * rb->bpp : 0);
   if (rb->pitch == tight)
      /* the copy's rows are tight: lent where they are */
      rb->rows = base;
   else
   {
      for (row = 0; row < rb->h && (size_t)(row + 1) * tight <= rb->bytes; row++)
         memcpy(rb->data + row * tight, base + (size_t)row * rb->pitch, tight);
      rb->rows = rb->data;
   }
   rb->pending = 0;
   return 1;
}

const void *vkr_readback_data(vkr_readback *rb)
{
   return rb ? rb->rows : NULL;
}

/* ---- programs ---- */

static vkr_program *program_new(vkr_renderer *r)
{
   vkr_program *p;
   const int pooled = r->n_programs < D12_MAX_PROGRAMS;
   if (pooled)
      p = &r->programs[r->n_programs++];
   else
      p = (vkr_program*)calloc(1, sizeof(*p));
   if (!p)
      return NULL;
   memset(p, 0, sizeof(*p));
   p->r = r;
   p->id = ++r->next_program;
   p->in_pool = pooled;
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
      p->client_vs = desc->fallback->client_vs;
   else
   {
      code_make(r, r->scratch, &r->blob, desc->vs, desc->vs_words, &p->client_vs);
      p->owns_vs = 1;
   }
   if (desc->fs)
      /* made now: a client's given shader is part of its load */
      code_make(r, r->scratch, &r->blob, desc->fs, desc->fs_words, &p->fs);
   else
   {
      p->write_fs = desc->write_fs;
      memcpy(p->client_key, desc->key, sizeof(p->client_key));
   }
   if (!p->client_vs.data || (!p->fs.data && !p->write_fs))
   {
      vkr_program_delete(r, p);
      return NULL;
   }
   return p;
}

/* The program's pipeline for the state and the draw framebuffer as they
 * are now, asked of the worker */
static int client_prewarm(vkr_renderer *r, vkr_program *p, int wait)
{
   d12_tex *c, *d;
   d12_pipe *e;
   uint64_t key;
   frame_begin(r);
   r->depth_ro = 0;
   if (!targets_pick(r, &c, &d))
      return 1;
   key = state_key(r, 0, 0);
   e = pipe_lookup(r, p->id, key);
   if (!e || retro_atomic_load_acquire_int(&e->status) != D12_PS_EMPTY)
      return 1;
   while (!pipe_queue(r, e, p, NULL, NULL, key))
   {
      if (!wait)
         return 0;
      rdp_worker_wait(r->worker, jobs_done, r);
   }
   return 1;
}

void vkr_client_prewarm(vkr_renderer *r, vkr_program *p) { client_prewarm(r, p, 1); }
int  vkr_client_prewarm_ahead(vkr_renderer *r, vkr_program *p) { return client_prewarm(r, p, 0); }
void vkr_client_prewarm_wait(vkr_renderer *r) { rdp_worker_wait(r->worker, jobs_done, r); }

void vkr_client_prewarm_ahead_wait_for_test(vkr_renderer *r)
{
   if (getenv("PARALLEL_RDP_TEST_WAIT_PIPELINES"))
      rdp_worker_wait(r->worker, jobs_done, r);
}

void vkr_client_push(vkr_renderer *r, vkr_program *p, const int ops[16], int flags, const float special[4])
{
   (void)r;
   memcpy(p->desc.ops, ops, sizeof(p->desc.ops));
   p->desc.flags = flags;
   memcpy(p->special, special, sizeof(p->special));
}

/* Its pipeline states stay in the table until the renderer goes: the
 * lists submitted may still draw with them, and its id is not given again */
void vkr_program_delete(vkr_renderer *r, vkr_program *p)
{
   if (!p)
      return;
   rdp_worker_wait(r->worker, jobs_done, r);
   if (r->current == p)
      r->current = NULL;
   code_free(&p->fs);
   if (p->owns_vs)
      code_free(&p->client_vs);
   p->r = NULL;
   if (!p->in_pool)
      free(p);
}

void vkr_use(vkr_renderer *r, vkr_program *p)
{
   r->current = p;
   if (p && p->has_slot && p->slot_stamp == r->stamp)
      r->values_offset = p->slot_offset;
}

void vkr_values_raw(vkr_renderer *r, vkr_program *p, const void *v, size_t bytes)
{
   uint8_t *dst;
   if (bytes > sizeof(CombinerValues))
      return;
   frame_begin(r);
   /* nothing changed since this round's slot: the GPU reads that one */
   if (p->has_slot && p->slot_stamp == r->stamp && p->last_bytes == bytes && !memcmp(&p->last, v, bytes))
   {
      r->values_offset = p->slot_offset;
      return;
   }
   dst = cb_reserve(r, D12_VALUES_BYTES, &p->slot_offset);
   if (!dst)
      return;
   memcpy(dst, v, bytes);
   if ((const void*)&p->last != v)
      memcpy(&p->last, v, bytes);
   p->last_bytes = bytes;
   p->slot_stamp = r->stamp;
   p->has_slot = 1;
   r->values_offset = p->slot_offset;
}

void vkr_values(vkr_renderer *r, vkr_program *p, const CombinerValues *v)
{
   vkr_values_raw(r, p, v, sizeof(*v));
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
   if (r->vp[2] == 1.f && r->vp[3] == 1.f)
   {
      r->vp[2] = (float)w;
      r->vp[3] = (float)h;
      r->dirty_vp = 1;
   }
}

/* ---- a frontend's temporal upscaler ---- */

/* One of the motion pass's kinds: its two shaders, and its four pipeline
 * states, a depth state each (test, write). Zero when the device does not
 * make them. */
static int upscaler_pipelines(vkr_renderer *r, int kind)
{
   static const DXGI_FORMAT plane = DXGI_FORMAT_R32G32B32_FLOAT;
   static const int shaders[D12_MOTION_COUNT][2] = {
      { DXQ_MOTION_VS, DXQ_MOTION_FS }, { DXQ_MOTION_SOLID_VS, DXQ_MOTION_FS },
      { DXQ_MOTION_WRITER_VS, DXQ_MOTION_WRITER_FS }, { DXQ_MOTION_WRITER_VS, DXQ_MOTION_WRITER_FS },
      { DXQ_MOTION_WRITER_VS, DXQ_MOTION_SEEN_FS }, { DXQ_MOTION_WRITER_VS, DXQ_MOTION_STEPS_FS },
      { DXQ_MOTION_WRITER_VS, DXQ_MOTION_BESIDE_FS }
   };
   d12_code *vs = &r->upscaler_vs[kind], *fs = &r->upscaler_fs[kind];
   D3D12_GRAPHICS_PIPELINE_STATE_DESC d;
   D3D12_INPUT_ELEMENT_DESC e[9];
   const UINT elements = kind == D12_MOTION_OUTLINES ? 8 : 9; /* the primitives' names too */
   const uint32_t *w;
   unsigned count = 0, i, k;
   uint64_t shape;

   w = dxq_write_motion(&r->spv, shaders[kind][0], &count);
   if (!code_make(r, r->scratch, &r->blob, w, count, vs))
      return 0;
   w = dxq_write_motion(&r->spv, shaders[kind][1], &count);
   if (!code_make(r, r->scratch, &r->blob, w, count, fs))
      return 0;

   input_element(&e[0], 0, plane, offsetof(rdp_upscaler_vertex_t, x));
   input_element(&e[1], 1, DXGI_FORMAT_R32G32_FLOAT, offsetof(rdp_upscaler_vertex_t, motion_x));
   for (k = 0; k < 6; k++)
      input_element(&e[2 + k], 2 + k, plane, (unsigned)(offsetof(rdp_upscaler_vertex_t, plane) + k * 3 * sizeof(float)));
   input_element(&e[8], 8, DXGI_FORMAT_R32G32_FLOAT, offsetof(rdp_upscaler_vertex_t, writer_low));
   /* (by its number: a layout's names are pointers) */
   shape = elements | (uint64_t)kind << 8;

   for (i = 0; i < (kind >= D12_MOTION_SEEN ? 1u : 4u); i++)
   {
      memset(&d, 0, sizeof(d));
      d.pRootSignature = r->root;
      d.VS.pShaderBytecode = vs->data;
      d.VS.BytecodeLength = vs->size;
      d.PS.pShaderBytecode = fs->data;
      d.PS.BytecodeLength = fs->size;
      d.BlendState.IndependentBlendEnable = TRUE;
      d.BlendState.RenderTarget[0].RenderTargetWriteMask = 0xf;
      d.BlendState.RenderTarget[1].RenderTargetWriteMask = kind == D12_MOTION_OVER ? 0 : 0xf;
      d.BlendState.RenderTarget[0].LogicOp = D3D12_LOGIC_OP_NOOP;
      d.BlendState.RenderTarget[1].LogicOp = D3D12_LOGIC_OP_NOOP;
      d.SampleMask = 0xffffffffu;
      d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
      d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
      d.RasterizerState.FrontCounterClockwise = TRUE;
      /* (vk_upscaler.c: a vertex's depth is its own, past the near plane too) */
      d.RasterizerState.DepthClipEnable = FALSE;
      /* written without being tested: a test that always passes */
      d.DepthStencilState.DepthEnable = i ? TRUE : FALSE;
      d.DepthStencilState.DepthWriteMask = (i & 2) ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
      d.DepthStencilState.DepthFunc = (i & 1) ? D3D12_COMPARISON_FUNC_LESS_EQUAL : D3D12_COMPARISON_FUNC_ALWAYS;
      d.InputLayout.pInputElementDescs = e;
      d.InputLayout.NumElements = elements;
      d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
      d.NumRenderTargets = 2;
      d.RTVFormats[0] = dxgi_format(D12_FMT_MOTION, 2);
      d.RTVFormats[1] = dxgi_format(VKR_FMT_R8, 2);
      d.DSVFormat = DXGI_FORMAT_D32_FLOAT;
      d.SampleDesc.Count = 1;
      if (kind == D12_MOTION_SEEN || kind == D12_MOTION_BESIDE)
      {
         D3D12_RENDER_TARGET_BLEND_DESC *most = &d.BlendState.RenderTarget[0];
         most->BlendEnable = TRUE;
         most->SrcBlend = most->SrcBlendAlpha = D3D12_BLEND_ONE;
         most->DestBlend = most->DestBlendAlpha = D3D12_BLEND_ONE;
         most->BlendOp = most->BlendOpAlpha = D3D12_BLEND_OP_MAX;
         d.NumRenderTargets = 1;
         d.RTVFormats[0] = d.RTVFormats[1];
         d.RTVFormats[1] = DXGI_FORMAT_UNKNOWN;
         d.DSVFormat = DXGI_FORMAT_UNKNOWN;
      }
      if (kind == D12_MOTION_STEPS)
      {
         d.NumRenderTargets = 1;
         d.RTVFormats[0] = DXGI_FORMAT_R32_FLOAT;
         d.RTVFormats[1] = DXGI_FORMAT_UNKNOWN;
         d.DSVFormat = DXGI_FORMAT_UNKNOWN;
      }
      /* (no client's key names one: a state's top bits are its program's) */
      r->upscaler_pso[kind][i] = described_pipeline(r, &d, vs, fs, ~(uint64_t)i, shape);
      if (!r->upscaler_pso[kind][i])
         return 0;
   }
   return 1;
}

static void prewarm_writers(vkr_renderer *r);

/* At load: the motion pass's shaders and pipeline states, with the rest.
 * Zero when the device makes none of them: the frames then go as without
 * an upscaler. Without those that go by who wrote each pixel the pass goes
 * by the outlines. */
int vkr_upscaler_init(vkr_renderer *r)
{
   if (r->upscaler_ready)
      return 1;
   r->upscaler_ready = upscaler_pipelines(r, D12_MOTION_OUTLINES);
   r->writers_ready = r->upscaler_ready && r->cfg.writers && upscaler_pipelines(r, D12_MOTION_SOLID)
      && upscaler_pipelines(r, D12_MOTION_WRITER) && upscaler_pipelines(r, D12_MOTION_OVER)
      && upscaler_pipelines(r, D12_MOTION_SEEN) && upscaler_pipelines(r, D12_MOTION_STEPS)
      && upscaler_pipelines(r, D12_MOTION_BESIDE);
   if (r->writers_ready)
      prewarm_writers(r);
   return r->upscaler_ready;
}

/* The frame's images, of the window's size: made the first time a
 * frame of that size is handed over, as the window's own is. */
static int upscaler_images(vkr_renderer *r, d12_tex *t, unsigned w, unsigned h)
{
   static const int formats[D12_UP_COUNT] = { D12_FMT_MOTION, VKR_FMT_R8, VKR_FMT_DEPTH, VKR_FMT_R32F };
   d12_tex made[D12_UP_COUNT];
   unsigned i;
   if (t[D12_UP_DEPTH].res && t[D12_UP_DEPTH].w == w && t[D12_UP_DEPTH].h == h)
      return 1;
   for (i = 0; i < D12_UP_COUNT; i++)
   {
      D3D12_CLEAR_VALUE clear;
      memset(&clear, 0, sizeof(clear));
      clear.Format = dxgi_format(formats[i], 2);
      if (formats[i] == VKR_FMT_DEPTH)
         clear.DepthStencil.Depth = 1.f;
      if (!tex_make_cleared(r, &made[i], formats[i], 1, w, h, 1, &clear, 0))
      {
         while (i--)
            tex_free(r, &made[i]);
         return 0;
      }
   }
   for (i = 0; i < D12_UP_COUNT; i++)
   {
      tex_free(r, &t[i]);
      t[i] = made[i];
   }
   return 1;
}

typedef struct d12_motion_draws
{
   int      kind;               /* D12_MOTION_*: its pipeline states */
   uint32_t push_at;
   /* the draws of these flags only, and of none of those */
   unsigned with, without;
   unsigned still_with;         /* but for these of those */
   int      tell_translucent;   /* the translucent ones said to be so */
   int      tell_blended;       /* all of them */
   int      whole;              /* on all their pixels, whoever wrote them, and no depth */
} d12_motion_draws;

static void upscaler_draw(vkr_renderer *r, const vkr_upscaler_frame *u, const d12_motion_draws *how)
{
   unsigned i;
   int bound = -1, sent = -1;
   for (i = 0; i < u->num_draws; i++)
   {
      const rdp_upscaler_draw_t *d = &u->draws[i];
      const int which = how->kind == D12_MOTION_SEEN ? 0 : ((d->flags & RDP_UPSCALER_DEPTH_TEST) ? 1 : 0)
            | ((d->flags & RDP_UPSCALER_DEPTH_WRITE) && !how->whole ? 2 : 0);
      const int translucent = how->whole ? 2 : how->tell_blended
            || (how->kind == D12_MOTION_SEEN && (d->flags & RDP_UPSCALER_BLENDED_SOLID)) || ((d->flags & RDP_UPSCALER_TRANSLUCENT) && how->tell_translucent);
      if ((d->flags & how->with) != how->with || ((d->flags & how->without) && !(d->flags & how->still_with)))
         continue;
      if (which != bound)
      {
         ID3D12GraphicsCommandList_SetPipelineState(r->list, r->upscaler_pso[how->kind][which]);
         bound = which;
      }
      if (translucent != sent)
      {
         ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(r->list, D12_ROOT_PUSH,
               r->cb.va + how->push_at + (uint32_t)translucent * D12_PUSH_BYTES);
         sent = translucent;
      }
      ID3D12GraphicsCommandList_DrawInstanced(r->list, d->count, 1, d->first, 0);
   }
}

/* Who wrote the pixels of the framebuffer shown; NULL where that is not kept */
static d12_tex *upscaler_names(vkr_renderer *r, const vkr_upscaler_frame *u)
{
   d12_tex *w;
   if (!r->writers || !u->shown || u->shown >= D12_MAX_IMAGES || !r->images[u->shown].writer)
      return NULL;
   w = &r->images[r->images[u->shown].writer].t;
   return w->res ? w : NULL;
}

/* Draws what the frame's triangles were to the frame's motion vectors,
 * translucency mask and depth, each image cleared and left in the state
 * it was drawn in, but the mask in that it is read in: the next frame's
 * pass reads it too, while the frontend may still have to. That is the state
 * the frontend is told. False when there is nothing to hand over. */
static int upscaler_pass(vkr_renderer *r, d12_tex *t, const vkr_upscaler_frame *u)
{
   static const float none[4] = { 0.f, 0.f, 0.f, 0.f };
   D3D12_CPU_DESCRIPTOR_HANDLE targets[2], depth;
   D3D12_VIEWPORT v;
   D3D12_RECT sc;
   dxq_motion_push *push;
   uint32_t push_at = 0;
   uint64_t vertices_at = 0;
   d12_motion_draws how;
   d12_tex *names;
   rdp_upscaler_bar_t bars[4];
   D3D12_RECT rects[4];
   unsigned num_bars;
   const unsigned w = r->f->w, h = r->f->h;
   const d12_tex *before = r->upscaler_before && !u->reset ? r->upscaler_tex[r->upscaler_before - 1] : NULL;
   const d12_tex *depth_before = NULL;
   unsigned i;

   r->upscaler_before = 0;
   if (!r->upscaler_ready)
      return 0;
   if (before == t)
   {
      /* a frontend of one index: that one is read from the spare set */
      d12_tex spare[D12_UP_COUNT];
      memcpy(spare, r->upscaler_spare, sizeof(spare));
      memcpy(r->upscaler_spare, t, sizeof(spare));
      memcpy(t, spare, sizeof(spare));
      before = r->upscaler_spare;
   }
   if (!upscaler_images(r, t, w, h))
      return 0;
   if (before)
   {
      depth_before = &before[D12_UP_DEPTH];
      before = depth_before->state != D12_STATE_READ ? NULL : &before[D12_UP_MASK];
      if (before && (!before->res || before->w != w || before->h != h || before->state != D12_STATE_READ))
         before = NULL;
   }
   /* the block the shaders read, as the opaque draws have it, as the
    * translucent ones do and as what is under them does: written once a
    * frame */
   push = (dxq_motion_push*)cb_reserve(r, 3 * D12_PUSH_BYTES, &push_at);
   if (!push)
      return 0;
   for (i = 0; i < 3; i++)
   {
      dxq_motion_push *p = (dxq_motion_push*)((uint8_t*)push + i * D12_PUSH_BYTES);
      p->inv_resolution[0] = 1.f / (float)w;
      p->inv_resolution[1] = 1.f / (float)h;
      p->translucent = i == 2 ? DXQ_GROUND : (float)i;
      memcpy(p->view, u->view, sizeof(p->view));
      p->before = !before ? 0.f : u->still ? 2.f : 1.f;
      p->origin[0] = u->origin[0];
      p->origin[1] = u->origin[1];
      p->farthest = u->farthest;
   }
   r->push_valid = 0;

   if (u->num_vertices)
   {
      rdp_upscaler_vertex_t *dst = (rdp_upscaler_vertex_t*)geo_reserve(r,
            (u->num_vertices + 3) * sizeof(rdp_upscaler_vertex_t), sizeof(float), &vertices_at);
      if (!dst)
         return 0;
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
      rdp_upscaler_ground(&dst[i], w, h);
   }

   names = upscaler_names(r, u);
   if (names)
      want_state(r, names, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
   want_state(r, &t[D12_UP_MOTION], D3D12_RESOURCE_STATE_RENDER_TARGET);
   want_state(r, &t[D12_UP_MASK], D3D12_RESOURCE_STATE_RENDER_TARGET);
   want_state(r, &t[D12_UP_DEPTH], D3D12_RESOURCE_STATE_DEPTH_WRITE);
   targets[0] = RTV_CPU(r, t[D12_UP_MOTION].slot);
   targets[1] = RTV_CPU(r, t[D12_UP_MASK].slot);
   depth = DSV_CPU(r, t[D12_UP_DEPTH].slot, 0);
   ID3D12GraphicsCommandList_OMSetRenderTargets(r->list, 2, targets, FALSE, &depth);
   ID3D12GraphicsCommandList_ClearRenderTargetView(r->list, targets[0], none, 0, NULL);
   ID3D12GraphicsCommandList_ClearRenderTargetView(r->list, targets[1], none, 0, NULL);
   ID3D12GraphicsCommandList_ClearDepthStencilView(r->list, depth, D3D12_CLEAR_FLAG_DEPTH, 1.f, 0, 0, NULL);
   /* In front of all that is drawn: the bars beside the scene */
   num_bars = rdp_upscaler_bars(u->scene, w, h, bars);
   for (i = 0; i < num_bars; i++)
   {
      rects[i].left = bars[i].x0;
      rects[i].top = bars[i].y0;
      rects[i].right = bars[i].x1;
      rects[i].bottom = bars[i].y1;
   }
   if (num_bars)
      ID3D12GraphicsCommandList_ClearDepthStencilView(r->list, depth, D3D12_CLEAR_FLAG_DEPTH, 0.f, 0, num_bars, rects);

   v.TopLeftX = v.TopLeftY = 0.f;
   v.Width = (float)w;
   v.Height = (float)h;
   v.MinDepth = 0.f;
   v.MaxDepth = 1.f;
   ID3D12GraphicsCommandList_RSSetViewports(r->list, 1, &v);
   sc.left = sc.top = 0;
   sc.right = (LONG)w;
   sc.bottom = (LONG)h;
   ID3D12GraphicsCommandList_RSSetScissorRects(r->list, 1, &sc);

   if (u->num_vertices && u->num_draws)
   {
      /* its positions are rows from the top, as the images' are */
      set_flip(r, 0);
      set_topology(r, VKR_TOPO_TRIANGLES);
      set_vertices(r, vertices_at, sizeof(rdp_upscaler_vertex_t), 0);
      memset(&how, 0, sizeof(how));
      how.push_at = push_at;
      if (!names)
      {
         how.kind = D12_MOTION_OUTLINES;
         how.tell_translucent = 1;
         upscaler_draw(r, u, &how);
      }
      else
      {
         /* An outline is more than what was drawn of it (vk_renderer.c):
          * first what is solid, by outline, for what is behind the pixels
          * of those that write no depth; then each primitive on the pixels
          * it wrote. */
         unsigned blended = 0;
         set_unit(r, 0, names->slot, r->point_clamp);
         /* (without a frame before what is bound is not read) */
         set_unit(r, 1, before ? before->slot : names->slot, r->point_clamp);
         set_unit(r, 2, before ? depth_before->slot : names->slot, r->point_clamp);
         /* (and before them what is under them all) */
         ID3D12GraphicsCommandList_SetPipelineState(r->list, r->upscaler_pso[D12_MOTION_WRITER][0]);
         ID3D12GraphicsCommandList_SetGraphicsRootConstantBufferView(r->list, D12_ROOT_PUSH,
               r->cb.va + push_at + 2 * D12_PUSH_BYTES);
         ID3D12GraphicsCommandList_DrawInstanced(r->list, 3, 1, u->num_vertices, 0);
         how.kind = D12_MOTION_SOLID;
         how.without = RDP_UPSCALER_BLENDED;
         upscaler_draw(r, u, &how);
         /* (what of that has no depth test, a road, went over the bars) */
         if (num_bars)
         {
            ID3D12GraphicsCommandList_ClearRenderTargetView(r->list, targets[0], none, num_bars, rects);
            ID3D12GraphicsCommandList_ClearDepthStencilView(r->list, depth, D3D12_CLEAR_FLAG_DEPTH, 0.f, 0, num_bars, rects);
         }
         how.kind = D12_MOTION_WRITER;
         how.still_with = RDP_UPSCALER_BLENDED_SOLID;
         upscaler_draw(r, u, &how);
         for (i = 0; i < u->num_draws; i++)
            blended |= u->draws[i].flags & (RDP_UPSCALER_BLENDED | RDP_UPSCALER_OVER_PLAIN);
         if (blended & RDP_UPSCALER_OVER_PLAIN)
         {
            /* and the motion of what is seen over a plain colour, where
             * nothing of the scene is behind it: at the far end, as that is */
            v.MinDepth = 1.f;
            ID3D12GraphicsCommandList_RSSetViewports(r->list, 1, &v);
            how.without = 0;
            how.with = RDP_UPSCALER_OVER_PLAIN;
            how.kind = D12_MOTION_OVER;
            how.whole = 1;
            upscaler_draw(r, u, &how);
            how.whole = 0;
            v.MinDepth = 0.f;
            ID3D12GraphicsCommandList_RSSetViewports(r->list, 1, &v);
         }
         if (blended)
         {
            /* What may be seen through, over that: how much of the mask it
             * is; and, where it is the pixel's writer, or is seen over what
             * no draw wrote, its motion */
            want_state(r, &t[D12_UP_MOTION], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            ID3D12GraphicsCommandList_OMSetRenderTargets(r->list, 1, &targets[1], FALSE, NULL);
            if (!before || !u->still)
               set_unit(r, 1, t[D12_UP_MOTION].slot, r->point_clamp);
            how.without = 0;
            how.with = RDP_UPSCALER_BLENDED;
            how.kind = D12_MOTION_SEEN;
            upscaler_draw(r, u, &how);
            want_state(r, &t[D12_UP_MOTION], D3D12_RESOURCE_STATE_RENDER_TARGET);
            ID3D12GraphicsCommandList_OMSetRenderTargets(r->list, 2, targets, FALSE, &depth);
            set_unit(r, 1, before ? before->slot : names->slot, r->point_clamp);
            how.kind = D12_MOTION_OVER;
            how.tell_blended = 1;
            upscaler_draw(r, u, &how);
         }
      }
   }
   /* (the frame after reads both) */
   want_state(r, &t[D12_UP_DEPTH], D12_STATE_READ);
   r->upscaler_stepped = names && u->num_vertices && u->num_draws;
   if (r->upscaler_stepped)
   {
      /* The depth as it is handed over; the one drawn stays for the frame
       * after, which tells by it what was hidden */
      targets[0] = RTV_CPU(r, t[D12_UP_STEPS].slot);
      want_state(r, &t[D12_UP_STEPS], D3D12_RESOURCE_STATE_RENDER_TARGET);
      ID3D12GraphicsCommandList_OMSetRenderTargets(r->list, 1, targets, FALSE, NULL);
      set_unit(r, 0, t[D12_UP_DEPTH].slot, r->point_clamp);
      ID3D12GraphicsCommandList_SetPipelineState(r->list, r->upscaler_pso[D12_MOTION_STEPS][0]);
      ID3D12GraphicsCommandList_DrawInstanced(r->list, 3, 1, u->num_vertices, 0);
      /* (a frame shown again has the mask it had) */
      if (before && !u->still)
      {
         want_state(r, &t[D12_UP_STEPS], D12_STATE_READ);
         want_state(r, &t[D12_UP_MOTION], D12_STATE_READ);
         ID3D12GraphicsCommandList_OMSetRenderTargets(r->list, 1, &targets[1], FALSE, NULL);
         set_unit(r, 0, t[D12_UP_STEPS].slot, r->point_clamp);
         set_unit(r, 1, t[D12_UP_MOTION].slot, r->point_clamp);
         set_unit(r, 2, depth_before->slot, r->point_clamp);
         ID3D12GraphicsCommandList_SetPipelineState(r->list, r->upscaler_pso[D12_MOTION_BESIDE][0]);
         ID3D12GraphicsCommandList_DrawInstanced(r->list, 3, 1, u->num_vertices, 0);
      }
   }
   want_state(r, &t[D12_UP_MASK], D12_STATE_READ);
   if (names)
      r->upscaler_before = (unsigned)(r->f - r->frames) + 1;
   r->geo.hold = D12_NO_HOLD;
   /* the list's state is the pass's now */
   forget_bindings(r);
   return 1;
}

static void upscaler_image(struct retro_hw_upscaler_image *out, const d12_tex *t, DXGI_FORMAT format)
{
   out->image = (uint64_t)(uintptr_t)t->res;
   out->view = 0;
   out->format = (unsigned)format;
   out->state = (unsigned)t->state;
   out->width = t->w;
   out->height = t->h;
}

/* vkr_present, the frame's motion vectors, translucency mask and depth
 * handed over first: drawn in the frame's own list, so with its fence. */
void vkr_present_upscaled(vkr_renderer *r, const vkr_upscaler_frame *u)
{
   d12_tex *f, *t;
   UINT64 value;
   int inputs = 0;

   if (u && u->again)
   {
      /* (the frontend's next index is for the next texture handed to it:
       * this one is drawn on. What it has so far is on its way.) */
      submit(r);
      return;
   }
   frame_begin(r);
   f = r->f;
   if (!window_image(r, f))
   {
      /* no memory for this frame's: nothing new is handed over */
      submit(r);
      r->up.hold = D12_NO_HOLD;
      return;
   }
   t = r->upscaler_tex[f - r->frames];
   if (u && u->iface)
      inputs = upscaler_pass(r, t, u);
   want_state(r, f, (uint32_t)r->d3d->required_state);
   r->dirty_targets = 1;
   value = submit(r);

   if (inputs)
   {
      /* (valid until the frame is: the frontend reads it in video_refresh) */
      struct retro_hw_upscaler_inputs *in = &r->upscaler_inputs;
      memset(in, 0, sizeof(*in));
      in->flags = u->reset ? RETRO_HW_UPSCALER_RESET : 0;
      upscaler_image(&in->motion_vectors, &t[D12_UP_MOTION], dxgi_format(D12_FMT_MOTION, 2));
      if (r->upscaler_stepped)
         upscaler_image(&in->depth, &t[D12_UP_STEPS], DXGI_FORMAT_R32_FLOAT);
      else
         upscaler_image(&in->depth, &t[D12_UP_DEPTH], DXGI_FORMAT_D32_FLOAT);
      upscaler_image(&in->transparency_mask, &t[D12_UP_MASK], dxgi_format(VKR_FMT_R8, 2));
      in->jitter_x = u->jitter[0];
      in->jitter_y = u->jitter[1];
      in->mv_scale_x = 1.f;
      in->mv_scale_y = 1.f;
      in->pre_exposure = 1.f;
      in->exposure_scale = 1.f;
      u->iface->set_inputs(u->iface->handle, in);
   }

   if (r->v2)
      r->d3d->set_texture_fenced(r->d3d->handle, f->res, DXGI_FORMAT_R8G8B8A8_UNORM, r->fence, value);
   else
      r->d3d->set_texture(r->d3d->handle, f->res, DXGI_FORMAT_R8G8B8A8_UNORM);
   r->presented_w = f->w;
   r->presented_h = f->h;
   r->window_wait = 1;
   r->up.hold = D12_NO_HOLD;
}

/* The frame handed over: its texture in the state the frontend reads it
 * in, the list submitted, and (version 2) the fence that says it has run.
 * Nothing waits here. */
void vkr_present(vkr_renderer *r)
{
   vkr_present_upscaled(r, NULL);
}

void vkr_presented_size(const vkr_renderer *r, unsigned *w, unsigned *h)
{
   *w = r->presented_w;
   *h = r->presented_h;
}

const vkr_caps *vkr_get_caps(const vkr_renderer *r) { return &r->caps; }

/* ---- creation ---- */

static unsigned make_dummy(vkr_renderer *r, int fmt, unsigned samples)
{
   static const uint8_t zero[4] = { 0, 0, 0, 0 };
   const unsigned h = vkr_texture_new(r);
   /* what is no target is written: zero, as the others are cleared to */
   vkr_texture_init(r, h, fmt, samples, 1, 1, 0, 1, zero, sizeof(zero));
   return h;
}

/* The adapter's memory free for the renderer, 0 where it does not say */
static uint64_t memory_budget(vkr_renderer *r)
{
   typedef HRESULT (WINAPI *create_factory_fn)(REFIID, void**);
   HMODULE dxgi = LoadLibraryA("dxgi.dll");
   create_factory_fn create = dxgi ? (create_factory_fn)(d12_method)GetProcAddress(dxgi, "CreateDXGIFactory1") : NULL;
   IDXGIFactory1 *factory = NULL;
   IDXGIAdapter1 *adapter = NULL;
   uint64_t budget = 0;
   LUID luid;
   UINT i;

   if (!create || FAILED(create(&d12_iid_factory1, (void**)&factory)))
      return 0;
   memset(&luid, 0, sizeof(luid));
   ((d12_luid_fn)D12_METHOD(r->dev, D12_SLOT_DEVICE_ADAPTER_LUID))(r->dev, &luid);
   for (i = 0; !budget && IDXGIFactory1_EnumAdapters1(factory, i, &adapter) == S_OK; i++)
   {
      DXGI_ADAPTER_DESC1 d;
      IDXGIAdapter3 *a3 = NULL;
      if (SUCCEEDED(IDXGIAdapter1_GetDesc1(adapter, &d)) && d.AdapterLuid.LowPart == luid.LowPart
            && d.AdapterLuid.HighPart == luid.HighPart)
      {
         DXGI_QUERY_VIDEO_MEMORY_INFO info;
         if (SUCCEEDED(IDXGIAdapter1_QueryInterface(adapter, &d12_iid_adapter3, (void**)&a3))
               && SUCCEEDED(IDXGIAdapter3_QueryVideoMemoryInfo(a3, 0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)))
            budget = info.Budget > info.CurrentUsage ? info.Budget - info.CurrentUsage : 0;
         if (!budget)
            budget = d.DedicatedVideoMemory;
         release(a3);
      }
      release(adapter);
      adapter = NULL;
   }
   release(factory);
   return budget;
}

static int create_root_signature(vkr_renderer *r)
{
   D3D12_ROOT_PARAMETER params[D12_ROOT_COUNT];
   D3D12_DESCRIPTOR_RANGE ranges[D12_ROOT_COUNT];
   D3D12_ROOT_SIGNATURE_DESC d;
   typedef HRESULT (WINAPI *serialize_fn)(const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**, ID3DBlob**);
   const HMODULE d3d12 = GetModuleHandleA("d3d12.dll");
   serialize_fn serialize;
   ID3DBlob *blob = NULL, *errors = NULL;
   unsigned k;
   int ok;

   memset(params, 0, sizeof(params));
   memset(ranges, 0, sizeof(ranges));
   params[D12_ROOT_PUSH].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
   params[D12_ROOT_PUSH].Descriptor.ShaderRegister = D12_CB_PUSH;
   params[D12_ROOT_VALUES].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
   params[D12_ROOT_VALUES].Descriptor.ShaderRegister = D12_CB_VALUES;
   params[D12_ROOT_FLIP].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
   params[D12_ROOT_FLIP].Constants.ShaderRegister = D12_CB_FLIP;
   params[D12_ROOT_FLIP].Constants.Num32BitValues = 4;
   for (k = D12_ROOT_SRV; k < D12_ROOT_COUNT; k++)
   {
      ranges[k].NumDescriptors = 1;
      if (k < D12_ROOT_SAMPLER)
      {
         ranges[k].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
         ranges[k].BaseShaderRegister = k - D12_ROOT_SRV;
      }
      else if (k < D12_ROOT_UAV)
      {
         ranges[k].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
         ranges[k].BaseShaderRegister = k - D12_ROOT_SAMPLER;
      }
      else
      {
         ranges[k].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
         ranges[k].BaseShaderRegister = k == D12_ROOT_UAV ? D12_UAV_Z : D12_UAV_DZ;
      }
      params[k].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
      params[k].DescriptorTable.NumDescriptorRanges = 1;
      params[k].DescriptorTable.pDescriptorRanges = &ranges[k];
   }
   memset(&d, 0, sizeof(d));
   d.NumParameters = D12_ROOT_COUNT;
   d.pParameters = params;
   d.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
   /* asked of the library the frontend made the device with: the core
    * loads where there is no D3D12 */
   serialize = d3d12 ? (serialize_fn)(d12_method)GetProcAddress(d3d12, "D3D12SerializeRootSignature") : NULL;
   if (!serialize || FAILED(serialize(&d, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)))
   {
      release(errors);
      return 0;
   }
   ok = SUCCEEDED(ID3D12Device_CreateRootSignature(r->dev, 0, ID3D10Blob_GetBufferPointer(blob),
            ID3D10Blob_GetBufferSize(blob), &d12_iid_root_signature, (void**)&r->root));
   release(blob);
   release(errors);
   return ok;
}

/* The renderer's own rects' pipeline states, every one, made here */
static int create_quad_pipelines(vkr_renderer *r)
{
   unsigned kind, rt, depth, ms, mask;
   for (kind = DXQ_FS_COPY; kind < DXQ_COUNT; kind++)
      for (rt = 0; rt < D12_RT_COUNT; rt++)
         for (depth = 0; depth < 2; depth++)
            for (ms = 0; ms < (r->cfg.msaa > 1 ? 2u : 1u); ms++)
               for (mask = 0; mask < 4; mask++)
               {
                  d12_state s;
                  uint64_t key = 0;
                  const int colour = kind == DXQ_FS_COPY || kind == DXQ_FS_COLOR_RESOLVE;
                  const int deep = kind == DXQ_FS_DEPTH_COPY || kind == DXQ_FS_DEPTH_RESOLVE;
                  if ((colour && (rt == D12_RT_NONE || depth || mask)) || (deep && (rt != D12_RT_NONE || !depth || mask))
                        || (rt == D12_RT_NONE && (!depth || mask)) || mask == 3)
                     continue;
                  memset(&s, 0, sizeof(s));
                  s.no_rgb = mask & 1;
                  s.no_alpha = (mask >> 1) & 1;
                  s.depth_clamp = 1;
                  s.depth_test = s.depth_write = depth;
                  s.depth_cmp = VKR_CMP_ALWAYS;
                  s.rect = 1;
                  s.rt = rt;
                  s.has_depth = depth;
                  s.multisampled = ms;
                  memcpy(&key, &s, sizeof(s) < sizeof(key) ? sizeof(s) : sizeof(key));
                  r->quad_pso[kind][rt][depth][ms][mask] = build_pipeline(r, &r->quad_vs, &r->quad_fs[kind], key, NULL);
                  if (!r->quad_pso[kind][rt][depth][ms][mask])
                     return 0;
               }
   return 1;
}

/* Queues one pipeline; at load, and only here, waits for room. */
static void prewarm_one(vkr_renderer *r, uint32_t prog, const d12_code *vs, const d12_code *fs, uint64_t key)
{
   d12_pipe *e = pipe_lookup(r, prog, key);
   if (!e && r->strict)
      abort(); /* tools/ci: the table has no room for what is built at load */
   if (!e || retro_atomic_load_acquire_int(&e->status) != D12_PS_EMPTY)
      return;
   if (r->listing && (r->listing == 1 || ++r->listed % r->listing))
   {
      retro_atomic_store_release_int(&e->status, D12_PS_LISTED);
      return;
   }
   while (!pipe_queue(r, e, NULL, vs, fs, key))
      rdp_worker_wait(r->worker, jobs_done, r);
}

/* ---- the cache: the states drawn with, then the pipeline library ---- */

#define D12_CACHE_MAGIC 0x32315256u /* "VR12" */

typedef struct d12_cache_header
{
   uint32_t magic;
   uint32_t header_bytes;
   uint64_t probe;        /* a known state's key: how this build packs one */
   uint32_t n_states;
   uint32_t library_bytes;
} d12_cache_header;

typedef struct d12_cache_state
{
   uint64_t key;
   uint32_t prog;
   uint32_t padding;
} d12_cache_state;

static uint64_t cache_probe(void)
{
   d12_state s;
   uint64_t k = 0;
   memset(&s, 0, sizeof(s));
   s.blend_en = 1;
   s.src = 5;
   s.dst_a = 9;
   s.cull = 2;
   s.depth_cmp = 1;
   s.lines = 1;
   s.rt = 3;
   s.multisampled = 1;
   memcpy(&k, &s, sizeof(s) < sizeof(k) ? sizeof(s) : sizeof(k));
   return k;
}

/* What @cache holds, if it is one of this build's: its states, and where
 * its library is. 0: a miss. */
static int cache_open(const void *cache, size_t size, d12_cache_header *h, const uint8_t **states, const uint8_t **library)
{
   if (!cache || size < sizeof(*h))
      return 0;
   memcpy(h, cache, sizeof(*h));
   if (h->magic != D12_CACHE_MAGIC || h->header_bytes != sizeof(*h) || h->probe != cache_probe()
         || h->n_states > D12_MAX_PIPELINES
         || (uint64_t)sizeof(*h) + (uint64_t)h->n_states * sizeof(d12_cache_state) + h->library_bytes != (uint64_t)size)
      return 0;
   *states = (const uint8_t*)cache + sizeof(*h);
   *library = *states + (size_t)h->n_states * sizeof(d12_cache_state);
   return 1;
}

/* the generic or special shaders a pipeline's id and key name; 0: neither */
static int fixed_shaders(vkr_renderer *r, uint32_t prog, uint64_t key, const d12_code **vs, const d12_code **fs)
{
   d12_state s;
   memset(&s, 0, sizeof(s));
   memcpy(&s, &key, sizeof(s) < sizeof(key) ? sizeof(s) : sizeof(key));
   if (key != fixed_key(prog, key)) /* (another build's) */
      return 0;
   if (s.bias || s.rt >= D12_RT_COUNT || (s.multisampled && r->cfg.msaa <= 1) || (s.writer && !r->cfg.writers))
      return 0;
   if (prog == 0)
   {
      *vs = &r->fixed_vs[VKR_VS_TRIANGLE];
      *fs = &r->generic_fs;
      return 1;
   }
   if ((prog & 0xffff0000u) == 0x80000000u && ((prog >> 8) & 0xff) < VKR_VS_COUNT && (prog & 0xff) < VKR_FS_COUNT)
   {
      *vs = &r->fixed_vs[(prog >> 8) & 0xff];
      *fs = &r->special_fs[prog & 0xff];
      return 1;
   }
   return 0;
}

/* The generic and special pipelines before the first frame, so no draw
 * with them compiles, waits or is left out: for every state of vkr_states.h,
 * into each colour format a frame buffer has, with depth and without,
 * multisampled where that is on, and the window. The first session builds
 * them; later ones load them from the library. */
static void prewarm_targets(vkr_renderer *r)
{
   /* (with the N64's own compare no draw tests its depth) */
   const unsigned keys = VKR_KEYS_BLEND | (r->cfg.n64_depth_compare ? 0u : (unsigned)VKR_KEYS_DEPTH)
      | (r->dynamic_bias ? 0u : (unsigned)VKR_KEYS_BIAS);
   const float factor = r->bias_factor, units = r->bias_units;
   const int writes = r->depth_write_on, cmp = r->depth_cmp;
   unsigned target, at, i;
   vkr_draw_state_t d;
   vkr_draw_target_t t;
   int draws;

   for (target = 0; vkr_draw_target_at(target, r->cfg.msaa > 1 && !r->target_writer, &t); target++)
   {
      r->target_rt    = t.mono ? D12_RT_R8 : D12_RT_RGBA8;
      r->target_depth = t.depth;
      r->target_ms    = t.ms;
      for (draws = VKR_DRAWS_GENERIC; draws <= VKR_DRAWS_COPIES; draws++)
         for (at = 0; vkr_draw_state_at(at, keys, draws, &t, &d); at++)
         {
            uint64_t key;
            r->enable[VKR_CAP_BLEND]       = d.blend;
            r->blend_src = r->blend_src_a  = d.src;
            r->blend_dst = r->blend_dst_a  = d.dst;
            r->enable[VKR_CAP_DEPTH_TEST]  = d.depth_test;
            r->depth_write_on              = d.depth_write;
            r->depth_cmp                   = d.depth_cmp;
            /* (GraphicsDrawer.c's: the only one GLideN64 sets here) */
            r->enable[VKR_CAP_POLY_OFFSET] = d.bias;
            r->bias_factor = r->bias_units = -3.f;
            key = state_key(r, draws != VKR_DRAWS_GENERIC, 0);
            if (draws == VKR_DRAWS_GENERIC)
               prewarm_one(r, 0, &r->fixed_vs[VKR_VS_TRIANGLE], &r->generic_fs, fixed_key(0, key));
            else
               for (i = draws == VKR_DRAWS_SHADOW ? 0 : 1; i < (draws == VKR_DRAWS_SHADOW ? 1u : (unsigned)VKR_FS_COUNT); i++)
               {
                  const uint32_t id = special_id(vkr_specials[i][0], vkr_specials[i][1]);
                  prewarm_one(r, id, &r->fixed_vs[vkr_specials[i][0]], &r->special_fs[vkr_specials[i][1]], fixed_key(id, key));
               }
         }
   }
   r->enable[VKR_CAP_BLEND] = r->enable[VKR_CAP_DEPTH_TEST] = r->enable[VKR_CAP_CULL] = r->enable[VKR_CAP_POLY_OFFSET] = 0;
   r->depth_clamp    = 0;
   r->depth_write_on = writes;
   r->depth_cmp      = cmp;
   r->cull_mode      = 0;
   r->bias_factor    = factor;
   r->bias_units     = units;
   r->blend_src = r->blend_dst = r->blend_src_a = r->blend_dst_a = 0;
   r->target_rt = D12_RT_NONE;
   r->target_depth = r->target_ms = 0;
}

/* prewarm_targets, and before them the states of the cache: @states */
static void prewarm(vkr_renderer *r, const uint8_t *states, unsigned n_states)
{
   unsigned i;

   for (i = 0; i < n_states; i++)
   {
      d12_cache_state c;
      const d12_code *vs, *fs;
      memcpy(&c, states + (size_t)i * sizeof(c), sizeof(c));
      if (fixed_shaders(r, c.prog, c.key, &vs, &fs))
         prewarm_one(r, c.prog, vs, fs, c.key);
   }
   prewarm_targets(r);
   rdp_worker_wait(r->worker, jobs_done, r);
}

/* The same for the targets with who wrote each pixel beside the colour, and
 * the states of the cache: queued at load where a frontend has an upscaler,
 * so that it is there when it is switched on. What is set stays. */
static void prewarm_writers(vkr_renderer *r)
{
   d12_tex beside;
   int enable[sizeof(r->enable) / sizeof(r->enable[0])];
   const int clamped = r->depth_clamp, src = r->blend_src, dst = r->blend_dst;
   const int src_a = r->blend_src_a, dst_a = r->blend_dst_a;
   const int no_rgb = r->no_rgb, no_alpha = r->no_alpha;
   const int writes = r->depth_write_on, cmp = r->depth_cmp, read_only = r->depth_ro;
   unsigned i;

   for (i = 0; i < D12_MAX_PIPELINES; i++)
   {
      const d12_pipe *e = &r->pipes[i];
      const d12_code *vs, *fs;
      d12_state s;
      uint64_t key = 0, twin;
      if (!e->used || (twin = twin_key(r, e->key)) == 0)
         continue;
      memset(&s, 0, sizeof(s));
      memcpy(&s, &twin, sizeof(s) < sizeof(twin) ? sizeof(s) : sizeof(twin));
      /* (a bias's place in the list is this session's, as the key is) */
      s.bias = 0;
      memcpy(&key, &s, sizeof(s) < sizeof(key) ? sizeof(s) : sizeof(key));
      if (s.writer && fixed_shaders(r, e->prog, key, &vs, &fs))
         prewarm_one(r, e->prog, vs, fs, twin);
   }

   /* as they are at load */
   memcpy(enable, r->enable, sizeof(enable));
   memset(r->enable, 0, sizeof(r->enable));
   r->no_rgb = r->no_alpha = r->depth_ro = 0;
   r->depth_write_on = 1;
   r->depth_cmp = VKR_CMP_LEQUAL;
   memset(&beside, 0, sizeof(beside));
   r->target_writer = &beside; /* (for the keys: that there is one) */
   prewarm_targets(r);
   r->target_writer = NULL;
   memcpy(r->enable, enable, sizeof(enable));
   r->depth_clamp = clamped;
   r->blend_src = src;
   r->blend_dst = dst;
   r->blend_src_a = src_a;
   r->blend_dst_a = dst_a;
   r->no_rgb = no_rgb;
   r->no_alpha = no_alpha;
   r->depth_write_on = writes;
   r->depth_cmp = cmp;
   r->depth_ro = read_only;
}

static void destroy(vkr_renderer *r, void **cache, size_t *size, int *changed);

vkr_renderer *vkr_create_d3d12(const struct retro_hw_render_interface_d3d12 *d3d, const vkr_shader_config *cfg,
      const void *cache, size_t cache_size)
{
   vkr_renderer *r;
   d12_cache_header cached;
   const uint8_t *cached_states = NULL, *cached_library = NULL;
   unsigned i;
   int k;

   if (!d3d || !d3d->device || !d3d->queue)
      return NULL;
   {
      /* DXIL: shader model 6.0 */
      D3D12_FEATURE_DATA_SHADER_MODEL sm;
      sm.HighestShaderModel = (D3D_SHADER_MODEL)0x60;
      if (FAILED(ID3D12Device_CheckFeatureSupport(d3d->device, D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm)))
            || (unsigned)sm.HighestShaderModel < 0x60)
         return NULL;
   }
   r = (vkr_renderer*)calloc(1, sizeof(*r));
   if (!r)
      return NULL;
   r->backend = VKR_BACKEND_D3D12;
   r->d3d = d3d;
   r->dev = d3d->device;
   r->queue = d3d->queue;
   r->v2 = d3d->interface_version >= RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2;
   r->cfg = *cfg;
   r->cfg.interlock = 0;
   r->force_generic = getenv("GLIDEN64_VULKAN") != NULL && strcmp(getenv("GLIDEN64_VULKAN"), "generic") == 0;
   r->strict = getenv("GLIDEN64_VULKAN_STRICT") != NULL;
   if (getenv("GLIDEN64_D3D12_NO_PREWARM"))
      r->listing = atoi(getenv("GLIDEN64_D3D12_NO_PREWARM")) > 1 ? (unsigned)atoi(getenv("GLIDEN64_D3D12_NO_PREWARM")) : 1;
   r->wait_fixed = getenv("PARALLEL_RDP_TEST_WAIT_PIPELINES") != NULL;
   memset(&cached, 0, sizeof(cached));
   if (!cache_open(cache, cache_size, &cached, &cached_states, &cached_library))
   {
      memset(&cached, 0, sizeof(cached));
      r->library_changed = cache != NULL && cache_size != 0;
   }
   r->states_lent = cached.n_states;
   {
      BOOL feature[6];
      memset(feature, 0, sizeof(feature));
      if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(r->dev, (D3D12_FEATURE)D12_FEATURE_OPTIONS13, feature, 6 * sizeof(BOOL))))
         r->free_pitch = feature[0] != 0;
      memset(feature, 0, sizeof(feature));
      if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(r->dev, (D3D12_FEATURE)D12_FEATURE_OPTIONS16, feature, 2 * sizeof(BOOL))))
         r->dynamic_bias = feature[0] != 0;
      if (getenv("GLIDEN64_D3D12_BASE"))
         r->free_pitch = r->dynamic_bias = 0; /* tools/ci: as a device without them */
   }

   r->caps.max_texture_size = 16384;
   r->caps.max_anisotropy = 16.f;
   r->caps.max_line_width = 0.f; /* (every line a quad: they are one pixel wide) */
   r->caps.storage_images = 1;
   r->caps.n64_depth_compare = r->cfg.n64_depth_compare;
   r->caps.interlock = 0;
   r->caps.memory_budget = memory_budget(r);
   {
      unsigned count;
      r->caps.max_samples = 1;
      for (count = 8; count > 1; count >>= 1)
      {
         D3D12_FEATURE_DATA_MULTISAMPLE_QUALITY_LEVELS q1, q2;
         memset(&q1, 0, sizeof(q1));
         q1.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
         q1.SampleCount = count;
         q2 = q1;
         q2.Format = DXGI_FORMAT_D32_FLOAT;
         if (SUCCEEDED(ID3D12Device_CheckFeatureSupport(r->dev, D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &q1, sizeof(q1)))
               && SUCCEEDED(ID3D12Device_CheckFeatureSupport(r->dev, D3D12_FEATURE_MULTISAMPLE_QUALITY_LEVELS, &q2, sizeof(q2)))
               && q1.NumQualityLevels && q2.NumQualityLevels)
         {
            r->caps.max_samples = (int)count;
            break;
         }
      }
      if (r->cfg.msaa > r->caps.max_samples)
         r->cfg.msaa = r->caps.max_samples > 1 ? r->caps.max_samples : 0;
   }

   memset(&r->bindings, DX_NONE, sizeof(r->bindings));
   for (k = VKR_BIND_TEX0; k < VKR_BIND_DEPTH_Z; k++)
   {
      r->bindings.srv[k] = (uint8_t)(k - VKR_BIND_TEX0);
      r->bindings.sampler[k] = (uint8_t)(k - VKR_BIND_TEX0);
   }
   r->bindings.uav[VKR_BIND_DEPTH_Z] = D12_UAV_Z;
   r->bindings.uav[VKR_BIND_DEPTH_DZ] = D12_UAV_DZ;
   r->bindings.cbv[VKR_BIND_VALUES] = D12_CB_VALUES;
   r->bindings.push_cbv = D12_CB_PUSH;
   r->bindings.flip_cbv = D12_CB_FLIP;

   r->images = (d12_image*)calloc(D12_MAX_IMAGES, sizeof(d12_image));
   r->image_free = (uint32_t*)malloc(D12_MAX_IMAGES * sizeof(uint32_t));
   r->fbos = (d12_fbo*)calloc(D12_MAX_FBOS, sizeof(d12_fbo));
   r->fbo_free = (uint32_t*)malloc(D12_MAX_FBOS * sizeof(uint32_t));
   r->stock = (d12_tex*)calloc(D12_MAX_STOCK, sizeof(d12_tex));
   r->jobs = (d12_job*)calloc(D12_MAX_JOBS, sizeof(d12_job));
   r->pipes = (d12_pipe*)calloc(D12_MAX_PIPELINES, sizeof(d12_pipe));
   r->programs = (vkr_program*)calloc(D12_MAX_PROGRAMS, sizeof(vkr_program));
   r->garbage = (d12_garbage*)calloc(D12_MAX_GARBAGE, sizeof(d12_garbage));
   r->garbage_cap = D12_MAX_GARBAGE;
   r->stock_cap = D12_MAX_STOCK;
   /* tools/ci: a queue of what waits to be released short enough to fill,
    * and no more images than that kept back from it */
   if (getenv("GLIDEN64_D3D12_GARBAGE"))
   {
      const unsigned long cap = strtoul(getenv("GLIDEN64_D3D12_GARBAGE"), NULL, 0);
      /* (a power of two: the queue's places are its counters' low bits) */
      if (cap >= 1 && cap < D12_MAX_GARBAGE && !(cap & (cap - 1)))
      {
         r->garbage_cap = (unsigned)cap;
         r->stock_cap = (unsigned)cap;
      }
   }
   r->slot_free = (uint32_t*)malloc(D12_MAX_SLOTS * sizeof(uint32_t));
   r->spans = (d12_span*)calloc((size_t)D12_MAX_BLOCKS * D12_MAX_SPANS, sizeof(d12_span));
   r->scratch = malloc(dxil_scratch_size());
   r->worker_scratch = malloc(dxil_scratch_size());
   if (!r->images || !r->image_free || !r->fbos || !r->fbo_free || !r->stock || !r->jobs || !r->pipes || !r->programs
         || !r->garbage || !r->slot_free || !r->spans || !r->scratch || !r->worker_scratch)
      goto fail;
   for (i = D12_MAX_IMAGES - 1; i > 0; i--)
      r->image_free[r->n_image_free++] = i;
   for (i = D12_MAX_FBOS - 1; i > 0; i--)
      r->fbo_free[r->n_fbo_free++] = i;
   for (i = D12_MAX_SLOTS - 1; i > 0; i--)
      r->slot_free[r->n_slot_free++] = i;
   mpsc_stack_init(&r->job_free_returned);
   retro_atomic_int_init(&r->job_count, 0);
   for (i = 0; i < D12_MAX_JOBS; i++)
   {
      r->jobs[i].node.next = r->job_free;
      r->job_free = &r->jobs[i].node;
   }
   for (i = 0; i < D12_MAX_PIPELINES; i++)
      retro_atomic_int_init(&r->pipes[i].status, D12_PS_EMPTY);
   if (!spv_init(&r->spv) || !spv_init(&r->worker_spv))
      goto fail;

   r->n_frames = r->v2 ? d3d->get_sync_index_mask(d3d->handle) + 1 : 1;
   if (r->v2)
   {
      /* one frame for each index of the mask: the highest bit set, plus one */
      unsigned mask = d3d->get_sync_index_mask(d3d->handle);
      r->n_frames = 0;
      while (mask)
      {
         r->n_frames++;
         mask >>= 1;
      }
   }
   if (r->n_frames < 1)
      r->n_frames = 1;
   if (r->n_frames > D12_MAX_FRAMES)
      r->n_frames = D12_MAX_FRAMES;
   r->window_wait = 1;
   r->f = &r->frames[0];

   /* GL's defaults, which the plugins rely on until they set their own */
   r->sc[2] = r->sc[3] = 32767;
   r->vp[2] = r->vp[3] = 1.f;
   r->depth_write_on = 1;

   /* commands */
   r->fence_event = CreateEventA(NULL, FALSE, FALSE, NULL);
   if (!r->fence_event
         || FAILED(ID3D12Device_CreateFence(r->dev, 0, D3D12_FENCE_FLAG_NONE, &d12_iid_fence, (void**)&r->fence))
         || FAILED(ID3D12Device_CreateCommandAllocator(r->dev, D3D12_COMMAND_LIST_TYPE_DIRECT, &d12_iid_allocator,
               (void**)&r->allocators[0].a)))
      goto fail;
   r->n_allocators = 1;
   if (FAILED(ID3D12Device_CreateCommandList(r->dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, r->allocators[0].a, NULL,
               &d12_iid_list, (void**)&r->list)))
      goto fail;
   ID3D12GraphicsCommandList_Close(r->list);
   r->fills = (d12_fill*)malloc(D12_MAX_FILLS * sizeof(r->fills[0]));
   r->fill_barriers = (D3D12_RESOURCE_BARRIER*)malloc(D12_MAX_FILLS * sizeof(r->fill_barriers[0]));
   if (!r->fills || !r->fill_barriers
         || FAILED(ID3D12Device_CreateCommandList(r->dev, 0, D3D12_COMMAND_LIST_TYPE_DIRECT, r->allocators[0].a, NULL,
               &d12_iid_list, (void**)&r->ahead)))
      goto fail;
   ID3D12GraphicsCommandList_Close(r->ahead);
   if (r->dynamic_bias && FAILED(ID3D12GraphicsCommandList_QueryInterface(r->list, &d12_iid_list9, (void**)&r->list9)))
   {
      r->list9 = NULL;
      r->dynamic_bias = 0;
   }

   /* descriptors: one of each kind an image can have, at its slot */
   r->srv_heap = make_descriptor_heap(r, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, D12_MAX_SLOTS * 2, 1,
         &r->srv_cpu, &r->srv_gpu, &r->srv_step);
   r->sampler_heap = make_descriptor_heap(r, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, D12_MAX_SAMPLERS, 1,
         &r->sampler_cpu, &r->sampler_gpu, &r->sampler_step);
   r->rtv_heap = make_descriptor_heap(r, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, D12_MAX_SLOTS, 0, &r->rtv_cpu, NULL, &r->rtv_step);
   r->dsv_heap = make_descriptor_heap(r, D3D12_DESCRIPTOR_HEAP_TYPE_DSV, D12_MAX_SLOTS * 2, 0, &r->dsv_cpu, NULL, &r->dsv_step);
   if (!r->srv_heap || !r->sampler_heap || !r->rtv_heap || !r->dsv_heap || !create_root_signature(r))
      goto fail;
   {
      /* slot 0: no image */
      D3D12_SHADER_RESOURCE_VIEW_DESC sv;
      memset(&sv, 0, sizeof(sv));
      sv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
      sv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
      sv.Shader4ComponentMapping = D12_MAPPING(0, 1, 2, 3);
      sv.Texture2D.MipLevels = 1;
      ID3D12Device_CreateShaderResourceView(r->dev, NULL, &sv, SRV_CPU(r, 0));
   }

   /* rings; tools/ci: small enough to go round many times in a short test */
   {
      size_t geo = D12_GEO_BYTES, cb = D12_CB_BYTES, up = D12_UP_BYTES;
      if (getenv("GLIDEN64_RING_BYTES"))
      {
         const size_t want = (size_t)strtoul(getenv("GLIDEN64_RING_BYTES"), NULL, 0) & ~(size_t)65535u;
         if (want >= 64u * 1024 && want < geo)
            geo = cb = want;
      }
      if (!ring_make(r, &r->geo, geo) || !ring_make(r, &r->cb, cb) || !ring_make(r, &r->up, up))
         goto fail;
   }

   {
      /* every sampler a texture of the cache can ask for */
      int f, s, t, lod;
      D3D12_SAMPLER_DESC sd;
      memset(&sd, 0, sizeof(sd));
      sd.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
      sd.AddressU = sd.AddressV = sd.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
      sd.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
      sd.MaxAnisotropy = 1;
      r->point_clamp = (uint16_t)r->n_samplers++;
      ID3D12Device_CreateSampler(r->dev, &sd, cpu_at(r->sampler_cpu, r->sampler_step, r->point_clamp));
      sd.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
      r->linear_clamp = (uint16_t)r->n_samplers++;
      ID3D12Device_CreateSampler(r->dev, &sd, cpu_at(r->sampler_cpu, r->sampler_step, r->linear_clamp));
      for (f = 0; f < 2; f++)
         for (s = 0; s < 3; s++)
            for (t = 0; t < 3; t++)
               for (lod = 0; lod < 2; lod++)
                  get_sampler(r, f, f, 0, s, t, lod ? 1000.f : 0.f, 0.f);
   }

   if (!create_shaders(r))
      goto fail;

   {
      /* The pipeline library: an earlier session's, lent for the call and
       * so copied (the library reads it for as long as it lives), or an
       * empty one where there is none, or it is of another GPU or driver */
      ID3D12Device1 *dev1 = NULL;
      if (SUCCEEDED(ID3D12Device_QueryInterface(r->dev, &d12_iid_device1, (void**)&dev1)))
      {
         if (cached.library_bytes && (r->library_blob = malloc(cached.library_bytes)) != NULL)
         {
            memcpy(r->library_blob, cached_library, cached.library_bytes);
            if (FAILED(ID3D12Device1_CreatePipelineLibrary(dev1, r->library_blob, cached.library_bytes, &d12_iid_pipeline_library,
                        (void**)&r->library)))
            {
               r->library = NULL;
               free(r->library_blob);
               r->library_blob = NULL;
               r->library_changed = 1;
            }
         }
         if (!r->library && FAILED(ID3D12Device1_CreatePipelineLibrary(dev1, NULL, 0, &d12_iid_pipeline_library,
                     (void**)&r->library)))
            r->library = NULL;
         release(dev1);
      }
   }
   if (!create_quad_pipelines(r))
      goto fail;

   r->dummy_color = make_dummy(r, VKR_FMT_RGBA8, 1);
   r->dummy_uint = make_dummy(r, VKR_FMT_R32UI, 1);
   r->dummy_depth = make_dummy(r, VKR_FMT_R32F, 1);
   r->dummy_storage = make_dummy(r, VKR_FMT_R32F, 1);
   r->dummy_ms = r->cfg.msaa ? make_dummy(r, VKR_FMT_RGBA8, (unsigned)r->cfg.msaa) : 0;

   r->worker = rdp_worker_new(NULL, pipeline_work, r, 0);
   if (!r->worker)
      goto fail;
   prewarm(r, cached_states, cached.n_states);
   return r;

fail:
   destroy(r, NULL, NULL, NULL);
   return NULL;
}

static void destroy(vkr_renderer *r, void **cache, size_t *size, int *changed)
{
   unsigned i, a, b, c, d;
   int k;
   if (cache)
   {
      *cache = NULL;
      *size = 0;
      *changed = 0;
   }
   if (!r)
      return;
   rdp_worker_free(r->worker);
   if (r->list && r->fence)
   {
      /* everything submitted has run before anything it reads goes */
      submit(r);
      wait_value(r, r->submitted);
      if (r->v2)
         r->d3d->set_texture_fenced(r->d3d->handle, NULL, DXGI_FORMAT_R8G8B8A8_UNORM, NULL, 0);
      reclaim(r);
   }
   if (cache && r->pipes)
   {
      /* the generic and special shaders' states drawn with, then the library */
      d12_cache_header h;
      const SIZE_T n = r->library ? ((d12_lib_size_fn)D12_METHOD(r->library, D12_SLOT_LIBRARY_SIZE))(r->library) : 0;
      const d12_code *vs, *fs;
      uint8_t *data;
      unsigned count = 0;
      for (i = 0; i < D12_MAX_PIPELINES; i++)
         if (r->pipes[i].used && r->pipes[i].pso && fixed_shaders(r, r->pipes[i].prog, r->pipes[i].key, &vs, &fs))
            count++;
      data = (uint8_t*)malloc(sizeof(h) + (size_t)count * sizeof(d12_cache_state) + n);
      if (data && (!n || SUCCEEDED(((d12_lib_serialize_fn)D12_METHOD(r->library, D12_SLOT_LIBRARY_SERIALIZE))(r->library,
                     data + sizeof(h) + (size_t)count * sizeof(d12_cache_state), n))))
      {
         uint8_t *at = data + sizeof(h);
         memset(&h, 0, sizeof(h));
         h.magic = D12_CACHE_MAGIC;
         h.header_bytes = sizeof(h);
         h.probe = cache_probe();
         h.n_states = count;
         h.library_bytes = (uint32_t)n;
         memcpy(data, &h, sizeof(h));
         for (i = 0; i < D12_MAX_PIPELINES; i++)
            if (r->pipes[i].used && r->pipes[i].pso && fixed_shaders(r, r->pipes[i].prog, r->pipes[i].key, &vs, &fs))
            {
               d12_cache_state c;
               memset(&c, 0, sizeof(c));
               c.key = r->pipes[i].key;
               c.prog = r->pipes[i].prog;
               memcpy(at, &c, sizeof(c));
               at += sizeof(c);
            }
         *cache = data;
         *size = sizeof(h) + (size_t)count * sizeof(d12_cache_state) + n;
         *changed = r->library_changed || count != r->states_lent;
      }
      else
         free(data);
   }
   if (r->pipes)
      for (i = 0; i < D12_MAX_PIPELINES; i++)
         release(r->pipes[i].pso);
   for (a = 0; a < DXQ_COUNT; a++)
      for (b = 0; b < D12_RT_COUNT; b++)
         for (c = 0; c < 2; c++)
            for (d = 0; d < 2; d++)
               for (i = 0; i < 4; i++)
                  release(r->quad_pso[a][b][c][d][i]);
   release(r->library);
   free(r->library_blob);
   if (r->programs)
      for (i = 0; i < r->n_programs; i++)
         if (r->programs[i].r)
         {
            code_free(&r->programs[i].fs);
            if (r->programs[i].owns_vs)
               code_free(&r->programs[i].client_vs);
         }
   if (r->garbage)
      for (; r->garbage_tail != r->garbage_head; r->garbage_tail++)
         release(r->garbage[r->garbage_tail % r->garbage_cap].obj);
   if (r->images)
      for (i = 0; i < D12_MAX_IMAGES; i++)
         release(r->images[i].t.res);
   if (r->stock)
      for (i = 0; i < r->n_stock; i++)
         release(r->stock[i].res);
   for (i = 0; i < D12_MAX_FRAMES; i++)
   {
      release(r->frames[i].res);
      for (k = 0; k < D12_UP_COUNT; k++)
         release(r->upscaler_tex[i][k].res);
   }
   for (k = 0; k < D12_UP_COUNT; k++)
      release(r->upscaler_spare[k].res);
   for (k = 0; k < D12_MOTION_COUNT; k++)
   {
      for (i = 0; i < 4; i++)
         release(r->upscaler_pso[k][i]);
      code_free(&r->upscaler_vs[k]);
      code_free(&r->upscaler_fs[k]);
   }
   for (i = 0; i < r->n_blocks; i++)
      release(r->blocks[i].heap);
   for (k = 0; k < VKR_VS_COUNT; k++)
   {
      code_free(&r->vs[k]);
      code_free(&r->fixed_vs[k]);
   }
   for (k = 0; k < VKR_FS_COUNT; k++)
      code_free(&r->special_fs[k]);
   for (k = 0; k < DXQ_COUNT; k++)
      code_free(&r->quad_fs[k]);
   code_free(&r->quad_vs);
   code_free(&r->generic_fs);
   release(r->geo.buf);
   release(r->cb.buf);
   release(r->up.buf);
   release(r->root);
   release(r->srv_heap);
   release(r->sampler_heap);
   release(r->rtv_heap);
   release(r->dsv_heap);
   release(r->list9);
   release(r->list);
   release(r->ahead);
   free(r->fills);
   free(r->fill_barriers);
   for (i = 0; i < r->n_allocators; i++)
      release(r->allocators[i].a);
   release(r->fence);
   if (r->fence_event)
      CloseHandle(r->fence_event);
   spv_free(&r->spv);
   spv_free(&r->worker_spv);
   dx_blob_free(&r->blob);
   dx_blob_free(&r->worker_blob);
   free(r->scratch);
   free(r->worker_scratch);
   free(r->images);
   free(r->image_free);
   free(r->fbos);
   free(r->fbo_free);
   free(r->stock);
   free(r->jobs);
   free(r->pipes);
   free(r->programs);
   free(r->garbage);
   free(r->slot_free);
   free(r->spans);
   free(r);
}

void vkr_destroy(vkr_renderer *r)
{
   destroy(r, NULL, NULL, NULL);
}

/* The states drawn with and the pipeline library, handed back for the
 * next session's renderer */
void *vkr_destroy_taking_cache(vkr_renderer *r, size_t *size, int *changed)
{
   void *cache = NULL;
   destroy(r, &cache, size, changed);
   return cache;
}

#endif
