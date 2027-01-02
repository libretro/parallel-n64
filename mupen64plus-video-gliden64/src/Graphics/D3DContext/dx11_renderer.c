/* The vkr_* renderer on the frontend's D3D11 device. C89.
 *
 * The shaders are the Vulkan backend's SPIR-V, translated to DXBC by
 * spv_dxbc.c: GLideN64, Glide64, Rice and glN64 draw the same here as
 * they do there. Vertices, indices and uniforms are written once, in
 * their final form, into rings the GPU reads from (dynamic buffers mapped
 * without overwrite; uniforms bound at their offset, D3D11.1). A draw
 * never waits for a shader: a combiner's own is made on a worker thread
 * while the generic one draws in its place, and the specials, the
 * generic one and the renderer's own are made at creation.
 *
 * The context is the device's immediate one. Under interface version 2 it
 * is taken (lock_context) from the first call of a frame until the frame
 * is handed over (vkr_present), and every binding is set again when the
 * frontend had it in between; the frame is one texture per sync index,
 * kept until the frontend says it is done with it. Under version 1 the
 * frontend draws on this thread and the frame is left at pixel shader
 * slot 0.
 *
 * Offscreen targets keep the Vulkan backend's layout (GL's: row 0 is the
 * bottom of the picture); the window is top-down. The shaders negate y
 * and multiply it by a constant (b2) that is 1 for offscreen targets and
 * -1 for the window, which is how Vulkan's flipped viewport for the
 * window comes out here. */

#if defined(HAVE_VKR_D3D) && defined(_WIN32)

#define COBJMACROS
#define CINTERFACE
#include <d3d11_1.h>
#include <dxgi1_4.h>

#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <libretro.h>
#include <libretro_d3d11.h>
#include <retro_atomic.h>
#include <queues/mpsc_stack.h>
#include <rdp_worker.h>

#define VKR_NAME(n) vkr_d3d11_##n
#include "vkr_names.h"
#include "vk_renderer.h"
#include "vkr_backend.h"
#include "dx_shader.h"
#include "dx_quads.h"

/* ---- capacity: fixed at creation ---- */
#define D11_MAX_IMAGES     8192
#define D11_MAX_FBOS       4096
#define D11_MAX_STOCK      1024
#define D11_MAX_PROGRAMS   4096
#define D11_MAX_JOBS       512
#define D11_MAX_FRAMES     16
#define D11_MAX_SAMPLERS   64
#define D11_SAMPLER_SLOTS  256
#define D11_MAX_BLENDS     256
#define D11_MAX_RASTERS    64
#define D11_GEO_BYTES      (32u * 1024 * 1024)
#define D11_CB_BYTES       (8u * 1024 * 1024)
#define D11_LEND_BYTES     (32u * 1024 * 1024)
#define D11_CONVERT_BYTES  (4u * 1024 * 1024)
/* a uniform window: D3D11.1 binds them in multiples of 16 constants */
#define D11_CB_ALIGN       256u
#define D11_VALUES_BYTES   (((unsigned)sizeof(CombinerValues) + 255u) & ~255u)
#define D11_PUSH_BYTES     256u

/* registers: the combined samplers' bindings less one, the depth images'
 * UAVs after the one render target, the push block, the values, the flip */
#define D11_UAV_Z   1
#define D11_UAV_DZ  2
#define D11_CB_PUSH 0
#define D11_CB_VALUES 1
#define D11_CB_FLIP 2
#define D11_UNITS   (VKR_BIND_DEPTH_Z - VKR_BIND_TEX0)

typedef struct d11_image
{
   ID3D11Texture2D           *tex;
   ID3D11ShaderResourceView  *srv;
   ID3D11RenderTargetView    *rtv;
   ID3D11DepthStencilView    *dsv;
   ID3D11DepthStencilView    *dsv_ro;   /* read only: a draw samples it too */
   ID3D11UnorderedAccessView *uav;
   ID3D11SamplerState        *sampler;
   uint16_t w, h;
   uint8_t  samples, levels, is_depth, live, attached;
   int      fmt;
   int      mag, min, mip, wrap_s, wrap_t;
   float    max_lod, aniso;
} d11_image;

/* an image made and kept for the next texture of its shape */
typedef struct d11_stock
{
   ID3D11Texture2D           *tex;
   ID3D11ShaderResourceView  *srv;
   ID3D11RenderTargetView    *rtv;
   ID3D11DepthStencilView    *dsv, *dsv_ro;
   ID3D11UnorderedAccessView *uav;
   uint16_t w, h;
   uint8_t  levels, samples;
   int      fmt;
} d11_stock;

typedef struct d11_fbo
{
   unsigned color, depth;
   uint8_t  live;
} d11_fbo;

typedef struct d11_frame
{
   ID3D11Texture2D          *win;
   ID3D11ShaderResourceView *win_srv;
   ID3D11RenderTargetView   *win_rtv;
   unsigned                  win_w, win_h;
} d11_frame;

enum { D11_PS_EMPTY = 0, D11_PS_PENDING, D11_PS_READY, D11_PS_FAILED };

struct vkr_program
{
   vkr_renderer *r;
   vkr_combiner_desc desc;
   int  rect;
   int  vs_kind, fs_kind;
   int  is_special;
   int  is_client;
   ID3D11VertexShader *client_vs;
   ID3D11InputLayout  *client_layout;
   int  owns_vs;
   vkr_client_layout layout;
   vkr_client_writer write_fs;
   int  client_key[VKR_CLIENT_KEY];
   vkr_program *fallback;
   const uint32_t *fs_words; /* a client's own, translated on the worker */
   unsigned fs_count;
   float special[4];
   /* published by the worker: its own pixel shader */
   ID3D11PixelShader *ps;
   retro_atomic_int_t status;
   /* the values this frame: where in the ring, and a copy to compare */
   CombinerValues last;
   size_t   last_bytes;
   uint32_t slot_offset;
   uint32_t slot_stamp;
   int      has_slot;
   int      in_pool;
};

typedef struct d11_job
{
   mpsc_stack_node_t node;
   vkr_program *program;
} d11_job;

struct vkr_readback
{
   uint8_t          backend;   /* first: vkr_dispatch.c reads it */
   ID3D11Texture2D *staging;
   int              fmt;
   unsigned         samples, tex_w, tex_h;
   unsigned         x, y, w, h, bpp;
   uint8_t         *data;      /* tight rows, as Vulkan's buffer has them */
   size_t           bytes;
   ID3D11Query     *done;
   int              pending;
};

typedef struct d11_raster_key
{
   int   cull, clamp, lines;
   float units, factor;
} d11_raster_key;

struct vkr_renderer
{
   uint8_t backend;   /* first: vkr_dispatch.c reads it */
   const struct retro_hw_render_interface_d3d11 *d3d;
   ID3D11Device         *dev;
   ID3D11DeviceContext  *ctx;
   ID3D11DeviceContext1 *ctx1;   /* uniforms at offsets; NULL: copied in */
   int v2;
   vkr_shader_config cfg;
   vkr_caps caps;

   /* shaders */
   void *scratch;                 /* the translator's, this thread's */
   void *worker_scratch;          /* the worker's */
   spv_module spv, worker_spv;
   dx_bindings bindings;
   dx_blob blob, worker_blob;
   ID3D11VertexShader *vs[VKR_VS_COUNT];
   ID3D11InputLayout  *layout_tri, *layout_rect, *layout_quad;
   ID3D11PixelShader  *generic_ps;
   ID3D11PixelShader  *special_ps[VKR_FS_COUNT];
   ID3D11VertexShader *quad_vs;
   ID3D11PixelShader  *quad_ps[DXQ_COUNT];

   /* objects */
   d11_image *images;
   uint32_t  *image_free;
   unsigned   n_image_free;
   d11_fbo   *fbos;
   uint32_t  *fbo_free;
   unsigned   n_fbo_free;
   d11_stock *stock;
   unsigned   n_stock;
   vkr_shape_made_t shape_made;
   void *shape_made_ctx;
   ID3D11SamplerState *sampler_slot[D11_SAMPLER_SLOTS];
   struct { uint32_t key; float max_lod, aniso; ID3D11SamplerState *s; } samplers[D11_MAX_SAMPLERS];
   unsigned n_samplers;
   ID3D11SamplerState *point_clamp, *linear_clamp;
   struct { uint32_t key; ID3D11BlendState *s; } blends[D11_MAX_BLENDS];
   unsigned n_blends;
   struct { d11_raster_key key; ID3D11RasterizerState *s; } rasters[D11_MAX_RASTERS];
   unsigned n_rasters;
   ID3D11DepthStencilState *depths[16];
   unsigned dummy_color, dummy_ms, dummy_uint, dummy_depth, dummy_storage;

   /* rings */
   ID3D11Buffer *geo;
   uint8_t *geo_map;
   size_t   geo_at;
   size_t   geo_pending;          /* the first reservation not drawn yet */
   size_t   geo_bytes, cb_bytes;  /* the rings' sizes */
   int      geo_discard;
   ID3D11Buffer *cb;
   uint8_t *cb_map;
   size_t   cb_at;
   int      cb_discard;
   uint8_t *cb_cpu;              /* without D3D11.1: the ring, here */
   ID3D11Buffer *cb_push, *cb_values;  /* without D3D11.1: copied into these */
   ID3D11Buffer *flip[2];        /* offscreen, window */
   uint8_t *lend;
   size_t   lend_at;
   uint8_t *convert;
   uint32_t stamp;               /* the values' slots: of this frame */

   /* frames */
   d11_frame frames[D11_MAX_FRAMES];
   unsigned  n_frames;
   d11_frame *f;
   int       locked;         /* the renderer's turn with the context */
   int       window_wait;    /* a frame was handed over: wait for the next index */
   int       frontend_drew;  /* version 1: the frontend drew since the turn */
   unsigned  window_w, window_h, presented_w, presented_h;

   /* the worker */
   rdp_worker_t *worker;
   d11_job *jobs;
   mpsc_stack_t job_free_returned;
   mpsc_stack_node_t *job_free;
   retro_atomic_int_t job_count;
   vkr_program *programs;
   unsigned n_programs;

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

   /* what the context has: set again when it changed or was the frontend's */
   int dirty_targets, dirty_vp, dirty_all;
   ID3D11RenderTargetView *set_rtv;
   ID3D11DepthStencilView *set_dsv;
   ID3D11UnorderedAccessView *set_uav[2];
   ID3D11ShaderResourceView *set_srv[D11_UNITS];
   ID3D11SamplerState *set_smp[D11_UNITS];
   ID3D11BlendState *set_blend;
   float set_blend_color[4];
   ID3D11RasterizerState *set_raster;
   ID3D11DepthStencilState *set_depth;
   ID3D11VertexShader *set_vs;
   ID3D11PixelShader *set_ps;
   ID3D11InputLayout *set_layout;
   int set_topology;
   UINT set_vb_offset, set_vb_stride;
   int set_ib;
   int set_flip;
   uint32_t set_values, set_push;
   vkr_push push;          /* what the push block has, as last written */
   int push_valid;
   uint32_t push_offset;
   size_t vb_offset, ib_offset;
   size_t open_at, open_end;
   int open_valid;
   int force_generic;
};

/* the interfaces asked for, here rather than from dxguid */
static const GUID d11_iid_context1 = { 0xbb2c6faa, 0xb5fb, 0x4082, { 0x8e, 0x6b, 0x38, 0x8b, 0x8c, 0xfa, 0x90, 0xe1 } };
static const GUID d11_iid_dxgi_device = { 0x54ec77fa, 0x1377, 0x44e6, { 0x8c, 0x32, 0x88, 0xfd, 0x5f, 0x44, 0xc8, 0x4c } };
static const GUID d11_iid_adapter3 = { 0x645967a4, 0x1392, 0x4310, { 0xa7, 0x98, 0x80, 0x53, 0xce, 0x3e, 0x93, 0xfd } };

/* ---- formats ---- */

/* what an image is made as; @typeless for a depth image's resource */
static DXGI_FORMAT dxgi_format(const vkr_renderer *r, int fmt, int view)
{
   (void)r;
   switch (fmt)
   {
      case VKR_FMT_RGBA8:
      case VKR_FMT_RGB8:
      case VKR_FMT_L8:
      case VKR_FMT_I8:
      case VKR_FMT_LA8:      return DXGI_FORMAT_R8G8B8A8_UNORM;
      case VKR_FMT_RGBA4:
      case VKR_FMT_ARGB4444: return DXGI_FORMAT_B4G4R4A4_UNORM;
      case VKR_FMT_RGB5A1:
      case VKR_FMT_ARGB1555: return DXGI_FORMAT_B5G5R5A1_UNORM;
      case VKR_FMT_RGB565:   return DXGI_FORMAT_B5G6R5_UNORM;
      case VKR_FMT_BGRA8:    return DXGI_FORMAT_B8G8R8A8_UNORM;
      case VKR_FMT_R8:       return DXGI_FORMAT_R8_UNORM;
      case VKR_FMT_R16F:     return DXGI_FORMAT_R16_FLOAT;
      case VKR_FMT_R32F:     return DXGI_FORMAT_R32_FLOAT;
      case VKR_FMT_R32UI:    return DXGI_FORMAT_R32_UINT;
      case VKR_FMT_R16UI:    return DXGI_FORMAT_R16_UINT;
      case VKR_FMT_DEPTH:    return view == 0 ? DXGI_FORMAT_R32_TYPELESS
                                : view == 1 ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_D32_FLOAT;
      default: break;
   }
   return DXGI_FORMAT_R8G8B8A8_UNORM;
}

/* bytes a texel takes as the caller gives it */
static unsigned given_bpp(int fmt)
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

/* bytes a texel takes as the image has it */
static unsigned stored_bpp(int fmt)
{
   switch (fmt)
   {
      case VKR_FMT_L8: case VKR_FMT_I8: case VKR_FMT_LA8: return 4;
      default: break;
   }
   return given_bpp(fmt);
}

/* D3D11 views have no swizzle: what Vulkan's views read differently is
 * written as it is read, @n texels from @src into @dst (which may be
 * @src where the sizes are the same) */
static void convert_texels(int fmt, const uint8_t *src, uint8_t *dst, size_t n)
{
   size_t i;
   switch (fmt)
   {
      case VKR_FMT_RGB8:
         if (dst != src)
            memcpy(dst, src, n * 4);
         for (i = 0; i < n; i++)
            dst[i * 4 + 3] = 0xff;
         break;
      case VKR_FMT_L8:
         for (i = n; i-- > 0;)
         {
            uint8_t l = src[i];
            dst[i * 4] = dst[i * 4 + 1] = dst[i * 4 + 2] = l;
            dst[i * 4 + 3] = 0xff;
         }
         break;
      case VKR_FMT_I8:
         for (i = n; i-- > 0;)
         {
            uint8_t l = src[i];
            dst[i * 4] = dst[i * 4 + 1] = dst[i * 4 + 2] = dst[i * 4 + 3] = l;
         }
         break;
      case VKR_FMT_LA8:
         for (i = n; i-- > 0;)
         {
            uint8_t l = src[i * 2], a = src[i * 2 + 1];
            dst[i * 4] = dst[i * 4 + 1] = dst[i * 4 + 2] = l;
            dst[i * 4 + 3] = a;
         }
         break;
      case VKR_FMT_RGBA4:
         /* R G B A from the top nibble down, to B G R A from the bottom up */
         for (i = 0; i < n; i++)
         {
            uint16_t t;
            memcpy(&t, src + i * 2, 2);
            t = (uint16_t)(((t & 0xfu) << 12) | (t >> 4));
            memcpy(dst + i * 2, &t, 2);
         }
         break;
      case VKR_FMT_RGB5A1:
         /* R G B from the top, alpha at the bottom, to alpha at the top */
         for (i = 0; i < n; i++)
         {
            uint16_t t;
            memcpy(&t, src + i * 2, 2);
            t = (uint16_t)(((t & 1u) << 15) | (t >> 1));
            memcpy(dst + i * 2, &t, 2);
         }
         break;
      default:
         if (dst != src)
            memcpy(dst, src, n * given_bpp(fmt));
         break;
   }
}

static int needs_convert(int fmt)
{
   return fmt == VKR_FMT_RGB8 || fmt == VKR_FMT_L8 || fmt == VKR_FMT_I8 || fmt == VKR_FMT_LA8
      || fmt == VKR_FMT_RGBA4 || fmt == VKR_FMT_RGB5A1;
}

static int color_attachable(int fmt)
{
   return fmt == VKR_FMT_RGBA8 || fmt == VKR_FMT_RGB8 || fmt == VKR_FMT_R8;
}

/* ---- the context ---- */

static void release(void *p)
{
   if (p)
      IUnknown_Release((IUnknown*)p);
}

#define RELEASE(p) do { release(p); (p) = NULL; } while (0)

static void forget_bindings(vkr_renderer *r)
{
   r->dirty_targets = r->dirty_vp = r->dirty_all = 1;
   r->set_rtv = NULL;
   r->set_dsv = NULL;
   r->set_uav[0] = r->set_uav[1] = NULL;
   memset(r->set_srv, 0, sizeof(r->set_srv));
   memset(r->set_smp, 0, sizeof(r->set_smp));
   r->set_blend = NULL;
   r->set_raster = NULL;
   r->set_depth = NULL;
   r->set_vs = NULL;
   r->set_ps = NULL;
   r->set_layout = NULL;
   r->set_topology = -1;
   r->set_vb_stride = 0;
   r->set_ib = 0;
   r->set_flip = -1;
   r->set_values = r->set_push = 0xffffffffu;
}

static void unmap_rings(vkr_renderer *r)
{
   if (r->geo_map)
   {
      ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource*)r->geo, 0);
      r->geo_map = NULL;
   }
   if (r->cb_map)
   {
      ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource*)r->cb, 0);
      r->cb_map = NULL;
   }
}

/* The context taken for the renderer's turn. Under version 2: first, where
 * a frame was handed over since, the frontend done with the window
 * texture of the sync index the next one is drawn into (waited for before
 * the lock, never with it); then the lock, every binding set again when
 * the frontend had the context in between. The turn ends at vkr_present,
 * or at vkr_d3d11_end_turn before the core returns or calls video_refresh. */
static void frame_begin(vkr_renderer *r)
{
   if (r->locked)
      return;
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
   if (r->v2)
   {
      if (r->d3d->lock_context(r->d3d->handle))
         forget_bindings(r);
   }
   else if (r->frontend_drew)
      /* the frontend drew its frame on this thread since */
      forget_bindings(r);
   r->frontend_drew = 0;
   r->locked = 1;
}

/* the context given back */
static void end_turn(vkr_renderer *r)
{
   if (!r->locked)
      return;
   unmap_rings(r);
   if (r->v2)
      r->d3d->unlock_context(r->d3d->handle);
   else
      r->frontend_drew = 1;
   r->locked = 0;
}

static vkr_renderer *d11_current;

void vkr_d3d11_end_turn(void)
{
   if (d11_current)
      end_turn(d11_current);
}

/* @bytes in the vertex ring, at a multiple of @align; NULL if they cannot fit */
#define D11_NONE_PENDING ((size_t)-1)

/* An offset of the vertex ring reserved before a wrap, moved with it */
static void geo_moved(size_t *offset, size_t from)
{
   if (*offset >= from && *offset != D11_NONE_PENDING)
      *offset -= from;
}

/* @bytes in the vertex ring, at a multiple of @align; NULL if they cannot fit */
static uint8_t *geo_reserve(vkr_renderer *r, size_t bytes, size_t align, size_t *offset)
{
   size_t at, keep = 0;
   frame_begin(r);
   if (bytes > r->geo_bytes / 2)
      return NULL;
   at = (r->geo_at + align - 1) / align * align;
   if (at + bytes > r->geo_bytes)
   {
      /* round: the draws before read the memory they were given, renamed
       * by the discard; what was reserved since the last draw and is not
       * drawn yet comes along to the start (rare: once a ring) */
      if (r->geo_pending != D11_NONE_PENDING && r->geo_map)
      {
         keep = r->geo_at - r->geo_pending;
         if (keep > D11_CONVERT_BYTES)
            keep = 0;
         else
            memcpy(r->convert, r->geo_map + r->geo_pending, keep);
      }
      if (r->geo_map)
      {
         ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource*)r->geo, 0);
         r->geo_map = NULL;
      }
      r->geo_discard = 1;
   }
   if (!r->geo_map)
   {
      D3D11_MAPPED_SUBRESOURCE m;
      if (FAILED(ID3D11DeviceContext_Map(r->ctx, (ID3D11Resource*)r->geo, 0,
                  r->geo_discard ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE, 0, &m)))
         return NULL;
      r->geo_map = (uint8_t*)m.pData;
      if (r->geo_discard)
      {
         if (keep)
         {
            memcpy(r->geo_map, r->convert, keep);
            geo_moved(&r->vb_offset, r->geo_pending);
            geo_moved(&r->ib_offset, r->geo_pending);
            geo_moved(&r->open_at, r->geo_pending);
            geo_moved(&r->open_end, r->geo_pending);
            r->geo_pending = 0;
         }
         else
            r->geo_pending = D11_NONE_PENDING;
         r->geo_at = keep;
         at = (keep + align - 1) / align * align;
      }
      r->geo_discard = 0;
   }
   if (r->geo_pending == D11_NONE_PENDING)
      r->geo_pending = at;
   r->geo_at = at + bytes;
   *offset = at;
   return r->geo_map + at;
}

/* @bytes of uniforms, at a window D3D11.1 can bind */
static uint8_t *cb_reserve(vkr_renderer *r, size_t bytes, uint32_t *offset)
{
   size_t at = (r->cb_at + D11_CB_ALIGN - 1) & ~(size_t)(D11_CB_ALIGN - 1);
   if (at + bytes > r->cb_bytes)
   {
      if (r->cb_map)
      {
         ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource*)r->cb, 0);
         r->cb_map = NULL;
      }
      r->cb_discard = 1;
      /* the slots written before are gone, the push block's too */
      r->stamp++;
      r->push_valid = 0;
      at = 0;
   }
   r->cb_at = at + bytes;
   *offset = (uint32_t)at;
   if (!r->ctx1)
      return r->cb_cpu + at;
   if (!r->cb_map)
   {
      D3D11_MAPPED_SUBRESOURCE m;
      if (FAILED(ID3D11DeviceContext_Map(r->ctx, (ID3D11Resource*)r->cb, 0,
                  r->cb_discard ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE, 0, &m)))
         return NULL;
      r->cb_map = (uint8_t*)m.pData;
      r->cb_discard = 0;
   }
   return r->cb_map + at;
}

/* uniforms at @offset of the ring into slot @slot of both stages */
static void bind_uniforms(vkr_renderer *r, unsigned slot, uint32_t offset, UINT bytes)
{
   if (r->ctx1)
   {
      UINT first = offset / 16u;
      UINT num   = (bytes + 255u) / 256u * 16u;
      ID3D11DeviceContext1_VSSetConstantBuffers1(r->ctx1, slot, 1, &r->cb, &first, &num);
      ID3D11DeviceContext1_PSSetConstantBuffers1(r->ctx1, slot, 1, &r->cb, &first, &num);
   }
   else
   {
      ID3D11Buffer *b = slot == D11_CB_PUSH ? r->cb_push : r->cb_values;
      D3D11_MAPPED_SUBRESOURCE m;
      if (SUCCEEDED(ID3D11DeviceContext_Map(r->ctx, (ID3D11Resource*)b, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
      {
         memcpy(m.pData, r->cb_cpu + offset, bytes);
         ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource*)b, 0);
      }
      ID3D11DeviceContext_VSSetConstantBuffers(r->ctx, slot, 1, &b);
      ID3D11DeviceContext_PSSetConstantBuffers(r->ctx, slot, 1, &b);
   }
}

/* ---- images ---- */

static void image_views_release(d11_image *i)
{
   RELEASE(i->srv);
   RELEASE(i->rtv);
   RELEASE(i->dsv);
   RELEASE(i->dsv_ro);
   RELEASE(i->uav);
   RELEASE(i->tex);
}

static void unbind_views_of(vkr_renderer *r, const d11_image *i)
{
   unsigned u;
   /* what the context holds of it goes with it */
   for (u = 0; u < D11_UNITS; u++)
      if (r->set_srv[u] && r->set_srv[u] == i->srv)
         r->set_srv[u] = NULL, r->dirty_all = 1;
   if ((r->set_rtv && r->set_rtv == i->rtv) || (r->set_dsv && (r->set_dsv == i->dsv || r->set_dsv == i->dsv_ro))
         || (i->uav && (r->set_uav[0] == i->uav || r->set_uav[1] == i->uav)))
   {
      if (r->locked)
         ID3D11DeviceContext_OMSetRenderTargets(r->ctx, 0, NULL, NULL);
      r->set_rtv = NULL;
      r->set_dsv = NULL;
      r->set_uav[0] = r->set_uav[1] = NULL;
      r->dirty_targets = 1;
   }
}

/* a texture is never garbage until written */
static void image_clear(vkr_renderer *r, d11_image *i)
{
   frame_begin(r);
   if (i->dsv)
      ID3D11DeviceContext_ClearDepthStencilView(r->ctx, i->dsv, D3D11_CLEAR_DEPTH, 0.f, 0);
   else if (i->rtv)
   {
      static const float zero[4] = { 0.f, 0.f, 0.f, 0.f };
      ID3D11DeviceContext_ClearRenderTargetView(r->ctx, i->rtv, zero);
   }
}

/* @written: all of it is by what comes next, and it is not cleared for that */
static int image_make(vkr_renderer *r, d11_image *i, int fmt, unsigned samples,
      unsigned w, unsigned h, unsigned levels, int written)
{
   D3D11_TEXTURE2D_DESC desc;
   D3D11_SHADER_RESOURCE_VIEW_DESC sv;
   int depth = fmt == VKR_FMT_DEPTH;
   int ms = samples > 1;

   memset(&desc, 0, sizeof(desc));
   desc.Width = w;
   desc.Height = h;
   desc.MipLevels = levels;
   desc.ArraySize = 1;
   desc.Format = dxgi_format(r, fmt, 0);
   desc.SampleDesc.Count = samples ? samples : 1;
   desc.Usage = D3D11_USAGE_DEFAULT;
   desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
   if (depth)
      desc.BindFlags |= D3D11_BIND_DEPTH_STENCIL;
   else if (color_attachable(fmt))
      desc.BindFlags |= D3D11_BIND_RENDER_TARGET;
   if (fmt == VKR_FMT_R32F && r->caps.storage_images && !ms)
      desc.BindFlags |= D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_RENDER_TARGET;
   if (FAILED(ID3D11Device_CreateTexture2D(r->dev, &desc, NULL, &i->tex)))
   {
      i->tex = NULL;
      return 0;
   }
   memset(&sv, 0, sizeof(sv));
   sv.Format = dxgi_format(r, fmt, 1);
   sv.ViewDimension = ms ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
   sv.Texture2D.MipLevels = levels;
   if (FAILED(ID3D11Device_CreateShaderResourceView(r->dev, (ID3D11Resource*)i->tex, &sv, &i->srv)))
      goto fail;
   if (depth)
   {
      D3D11_DEPTH_STENCIL_VIEW_DESC dv;
      memset(&dv, 0, sizeof(dv));
      dv.Format = DXGI_FORMAT_D32_FLOAT;
      dv.ViewDimension = ms ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
      if (FAILED(ID3D11Device_CreateDepthStencilView(r->dev, (ID3D11Resource*)i->tex, &dv, &i->dsv)))
         goto fail;
      dv.Flags = D3D11_DSV_READ_ONLY_DEPTH;
      if (FAILED(ID3D11Device_CreateDepthStencilView(r->dev, (ID3D11Resource*)i->tex, &dv, &i->dsv_ro)))
         goto fail;
   }
   else if (desc.BindFlags & D3D11_BIND_RENDER_TARGET)
   {
      if (FAILED(ID3D11Device_CreateRenderTargetView(r->dev, (ID3D11Resource*)i->tex, NULL, &i->rtv)))
         goto fail;
   }
   if (desc.BindFlags & D3D11_BIND_UNORDERED_ACCESS)
   {
      if (FAILED(ID3D11Device_CreateUnorderedAccessView(r->dev, (ID3D11Resource*)i->tex, NULL, &i->uav)))
         goto fail;
   }
   i->w = (uint16_t)w;
   i->h = (uint16_t)h;
   i->samples = (uint8_t)(samples ? samples : 1);
   i->levels = (uint8_t)levels;
   i->is_depth = (uint8_t)depth;
   i->fmt = fmt;
   if (!written)
      image_clear(r, i);
   return 1;

fail:
   image_views_release(i);
   return 0;
}

static int small_shape(int fmt, unsigned samples, unsigned w, unsigned h, unsigned levels)
{
   return samples <= 1 && levels == 1 && fmt != VKR_FMT_DEPTH && w * h <= 64u * 64u;
}

/* An image let go of: kept for the next texture of its shape where there
 * is room, else released */
static void image_let_go(vkr_renderer *r, d11_image *i)
{
   if (!i->tex)
      return;
   unbind_views_of(r, i);
   if (i->levels == 1 && r->n_stock < D11_MAX_STOCK)
   {
      d11_stock *s = &r->stock[r->n_stock++];
      s->tex = i->tex;
      s->srv = i->srv;
      s->rtv = i->rtv;
      s->dsv = i->dsv;
      s->dsv_ro = i->dsv_ro;
      s->uav = i->uav;
      s->w = i->w;
      s->h = i->h;
      s->levels = i->levels;
      s->samples = i->samples;
      s->fmt = i->fmt;
      i->tex = NULL;
      i->srv = NULL;
      i->rtv = NULL;
      i->dsv = i->dsv_ro = NULL;
      i->uav = NULL;
      return;
   }
   image_views_release(i);
}

static int image_create(vkr_renderer *r, d11_image *i, int fmt, unsigned samples,
      unsigned w, unsigned h, unsigned levels, int written)
{
   unsigned k;
   if (!samples)
      samples = 1;
   for (k = 0; k < r->n_stock; k++)
   {
      d11_stock *s = &r->stock[k];
      if (s->fmt != fmt || s->w != w || s->h != h || s->levels != levels || s->samples != samples)
         continue;
      i->tex = s->tex;
      i->srv = s->srv;
      i->rtv = s->rtv;
      i->dsv = s->dsv;
      i->dsv_ro = s->dsv_ro;
      i->uav = s->uav;
      i->w = (uint16_t)w;
      i->h = (uint16_t)h;
      i->samples = (uint8_t)samples;
      i->levels = (uint8_t)levels;
      i->is_depth = (uint8_t)(fmt == VKR_FMT_DEPTH);
      i->fmt = fmt;
      *s = r->stock[--r->n_stock];
      if (!written)
         image_clear(r, i);
      return 1;
   }
   if (r->shape_made && levels == 1 && small_shape(fmt, samples, w, h, levels))
      r->shape_made(r->shape_made_ctx, fmt, samples, w, h);
   return image_make(r, i, fmt, samples, w, h, levels, written);
}

void vkr_on_shape_made(vkr_renderer *r, vkr_shape_made_t cb, void *ctx)
{
   r->shape_made = cb;
   r->shape_made_ctx = ctx;
}

unsigned vkr_texture_new(vkr_renderer *r)
{
   unsigned h;
   d11_image *i;
   if (!r->n_image_free)
      return 0;
   h = r->image_free[--r->n_image_free];
   i = &r->images[h];
   i->live = 1;
   i->attached = 0;
   i->sampler = NULL;
   i->mag = i->min = i->mip = VKR_FILTER_NEAREST;
   i->wrap_s = i->wrap_t = VKR_WRAP_CLAMP;
   i->max_lod = 1000.f;
   i->aniso = 0.f;
   return h;
}

void vkr_texture_delete(vkr_renderer *r, unsigned h)
{
   d11_image *i;
   unsigned u;
   if (!h || h >= D11_MAX_IMAGES || !r->images[h].live)
      return;
   i = &r->images[h];
   image_let_go(r, i);
   if (i->attached)
   {
      unsigned f;
      for (f = 1; f < D11_MAX_FBOS; f++)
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
   for (u = 0; u < VKR_BIND_COUNT; u++)
      if (r->bound[u] == h)
         r->bound[u] = 0;
}

/* rows @y0.. of level @level written from @data (the caller's texels),
 * converted where D3D11 cannot read them as given */
static void upload(vkr_renderer *r, d11_image *i, unsigned level, unsigned x, unsigned y,
      unsigned w, unsigned h, const void *data)
{
   const unsigned gb = given_bpp(i->fmt), sb = stored_bpp(i->fmt);
   const uint8_t *src = (const uint8_t*)data;
   D3D11_BOX box;

   frame_begin(r);
   box.front = 0;
   box.back = 1;
   box.left = x;
   box.right = x + w;
   if (!needs_convert(i->fmt))
   {
      box.top = y;
      box.bottom = y + h;
      ID3D11DeviceContext_UpdateSubresource(r->ctx, (ID3D11Resource*)i->tex, level, &box, src, w * gb, 0);
      return;
   }
   {
      /* lent and the same size: converted where it lies, else a chunk of
       * rows at a time through the scratch */
      int in_place = sb == gb && src >= r->lend && src < r->lend + D11_LEND_BYTES;
      unsigned rows = in_place ? h : (unsigned)(D11_CONVERT_BYTES / ((size_t)w * sb));
      unsigned done;
      if (rows == 0)
         return;
      for (done = 0; done < h; done += rows)
      {
         unsigned n = h - done < rows ? h - done : rows;
         uint8_t *dst = in_place ? (uint8_t*)(src + (size_t)done * w * gb) : r->convert;
         convert_texels(i->fmt, src + (size_t)done * w * gb, dst, (size_t)w * n);
         box.top = y + done;
         box.bottom = y + done + n;
         ID3D11DeviceContext_UpdateSubresource(r->ctx, (ID3D11Resource*)i->tex, level, &box, dst, w * sb, 0);
      }
   }
}

void vkr_texture_init(vkr_renderer *r, unsigned h, int fmt, unsigned samples,
      unsigned w, unsigned hgt, unsigned level, unsigned levels, const void *data, size_t data_bytes)
{
   d11_image *i;
   if (!h || h >= D11_MAX_IMAGES)
      return;
   i = &r->images[h];
   frame_begin(r);
   if (samples > 1)
      samples = r->cfg.msaa > 1 ? (unsigned)r->cfg.msaa : 1;
   if (!levels)
      levels = 1;
   if (level == 0 && (!i->tex || i->w != w || i->h != hgt || i->fmt != fmt
            || i->samples != (samples ? samples : 1) || i->levels != levels))
   {
      image_let_go(r, i);
      if (!image_create(r, i, fmt, samples, w, hgt, levels,
               data && data_bytes && samples <= 1 && levels == 1 && fmt != VKR_FMT_DEPTH))
         return;
   }
   if (data && data_bytes && i->samples == 1)
      upload(r, i, level, 0, 0, w, hgt, data);
}

void vkr_texture_stock(vkr_renderer *r, int fmt, unsigned samples, unsigned w, unsigned h, unsigned count)
{
   unsigned k;
   samples = samples > 1 && r->cfg.msaa > 1 ? (unsigned)r->cfg.msaa : 1;
   for (k = 0; k < r->n_stock && count != 0; k++)
      if (r->stock[k].fmt == fmt && r->stock[k].w == w && r->stock[k].h == h && r->stock[k].levels == 1
            && r->stock[k].samples == samples)
         count--;
   for (k = 0; k < count && r->n_stock < D11_MAX_STOCK; k++)
   {
      d11_image i;
      memset(&i, 0, sizeof(i));
      if (!image_make(r, &i, fmt, samples, w, h, 1, 0))
         return;
      image_let_go(r, &i);
   }
}

/* D3D11 has no framebuffer objects to make ahead */
void vkr_framebuffer_stock(vkr_renderer *r, unsigned w, unsigned h)
{
   (void)r;
   (void)w;
   (void)h;
}

void *vkr_texture_lend(vkr_renderer *r, size_t bytes)
{
   size_t at;
   frame_begin(r);
   at = (r->lend_at + 15) & ~(size_t)15;
   if (bytes > D11_LEND_BYTES / 4 || at + bytes > D11_LEND_BYTES)
      return NULL;
   r->lend_at = at + bytes;
   return r->lend + at;
}

void vkr_texture_update(vkr_renderer *r, unsigned h, unsigned level,
      unsigned x, unsigned y, unsigned w, unsigned hgt, const void *data, size_t data_bytes)
{
   d11_image *i;
   (void)data_bytes;
   if (!h || h >= D11_MAX_IMAGES)
      return;
   i = &r->images[h];
   if (!i->tex || !data || i->samples != 1)
      return;
   upload(r, i, level, x, y, w, hgt, data);
}

static ID3D11SamplerState *get_sampler(vkr_renderer *r, int mag, int min, int mip_linear, int wrap_s, int wrap_t,
      float max_lod, float aniso)
{
   static const D3D11_TEXTURE_ADDRESS_MODE modes[3] = {
      D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_MIRROR
   };
   uint32_t key = (uint32_t)(mag | min << 1 | mip_linear << 2 | wrap_s << 3 | wrap_t << 5);
   ID3D11SamplerState **slot = NULL;
   ID3D11SamplerState *s;
   D3D11_SAMPLER_DESC d;
   unsigned i;

   /* as vk_renderer.c: a limit is the image's last level, which it has */
   if (max_lod > 0.f)
      max_lod = D3D11_FLOAT32_MAX;
   if (aniso <= 1.f)
   {
      slot = &r->sampler_slot[key | (max_lod > 0.f ? 1u : 0u) << 7];
      if (*slot)
         return *slot;
      aniso = 0.f;
   }
   else
   {
      for (i = 0; i < r->n_samplers; i++)
         if (r->samplers[i].key == key && r->samplers[i].max_lod == max_lod && r->samplers[i].aniso == aniso)
            return r->samplers[i].s;
      if (r->n_samplers >= D11_MAX_SAMPLERS)
         return r->point_clamp;
   }
   memset(&d, 0, sizeof(d));
   if (aniso > 1.f)
      d.Filter = D3D11_FILTER_ANISOTROPIC;
   else
      d.Filter = (D3D11_FILTER)((min ? 0x10 : 0) | (mag ? 0x4 : 0) | (mip_linear ? 0x1 : 0));
   d.AddressU = modes[wrap_s];
   d.AddressV = modes[wrap_t];
   d.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
   d.MaxAnisotropy = aniso > 1.f ? (UINT)aniso : 1;
   d.ComparisonFunc = D3D11_COMPARISON_NEVER;
   d.MinLOD = 0.f;
   d.MaxLOD = max_lod;
   if (FAILED(ID3D11Device_CreateSamplerState(r->dev, &d, &s)))
      return r->point_clamp;
   if (slot)
      return *slot = s;
   r->samplers[r->n_samplers].s = s;
   r->samplers[r->n_samplers].key = key;
   r->samplers[r->n_samplers].max_lod = max_lod;
   r->samplers[r->n_samplers].aniso = aniso;
   r->n_samplers++;
   return s;
}

void vkr_texture_params(vkr_renderer *r, unsigned h, int mag, int min, int mip_linear,
      int wrap_s, int wrap_t, float max_lod, float anisotropy)
{
   d11_image *i;
   if (!h || h >= D11_MAX_IMAGES)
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
   i->sampler = get_sampler(r, i->mag, i->min, i->mip, i->wrap_s, i->wrap_t, i->max_lod, i->aniso);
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
   memset(&r->fbos[h], 0, sizeof(d11_fbo));
   r->fbos[h].live = 1;
   return h;
}

void vkr_fbo_delete(vkr_renderer *r, unsigned h)
{
   if (!h || h >= D11_MAX_FBOS || !r->fbos[h].live)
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
   if (!fbo || fbo >= D11_MAX_FBOS || r->fbos[fbo].color == tex)
      return;
   r->fbos[fbo].color = tex;
   if (tex && tex < D11_MAX_IMAGES)
      r->images[tex].attached = 1;
   if (fbo == r->draw_fbo)
      r->dirty_targets = 1;
}

void vkr_fbo_depth(vkr_renderer *r, unsigned fbo, unsigned tex)
{
   if (!fbo || fbo >= D11_MAX_FBOS || r->fbos[fbo].depth == tex)
      return;
   r->fbos[fbo].depth = tex;
   if (tex && tex < D11_MAX_IMAGES)
      r->images[tex].attached = 1;
   if (fbo == r->draw_fbo)
      r->dirty_targets = 1;
}

/* The frame's window texture, of the window's size. False when there is
 * no memory for it: the frame keeps the one it had. */
static int window_image(vkr_renderer *r, d11_frame *f)
{
   D3D11_TEXTURE2D_DESC desc;
   ID3D11Texture2D *t = NULL;
   ID3D11ShaderResourceView *srv = NULL;
   ID3D11RenderTargetView *rtv = NULL;

   if (f->win && f->win_w == r->window_w && f->win_h == r->window_h)
      return 1;
   if (!r->window_w || !r->window_h)
   {
      r->window_w = 320;
      r->window_h = 240;
   }
   memset(&desc, 0, sizeof(desc));
   desc.Width = r->window_w;
   desc.Height = r->window_h;
   desc.MipLevels = 1;
   desc.ArraySize = 1;
   desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   desc.SampleDesc.Count = 1;
   desc.Usage = D3D11_USAGE_DEFAULT;
   desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
   if (FAILED(ID3D11Device_CreateTexture2D(r->dev, &desc, NULL, &t))
         || FAILED(ID3D11Device_CreateShaderResourceView(r->dev, (ID3D11Resource*)t, NULL, &srv))
         || FAILED(ID3D11Device_CreateRenderTargetView(r->dev, (ID3D11Resource*)t, NULL, &rtv)))
   {
      release(srv);
      release(t);
      return 0;
   }
   {
      /* never garbage, should a frame be handed over before it is drawn */
      static const float zero[4] = { 0.f, 0.f, 0.f, 0.f };
      ID3D11DeviceContext_ClearRenderTargetView(r->ctx, rtv, zero);
   }
   if (r->set_rtv && r->set_rtv == f->win_rtv)
   {
      r->set_rtv = NULL;
      r->dirty_targets = 1;
   }
   release(f->win_rtv);
   release(f->win_srv);
   release(f->win);
   f->win = t;
   f->win_srv = srv;
   f->win_rtv = rtv;
   f->win_w = r->window_w;
   f->win_h = r->window_h;
   return 1;
}

static void target_size(vkr_renderer *r, unsigned *w, unsigned *h)
{
   const d11_fbo *o = &r->fbos[r->draw_fbo];
   *w = *h = 0;
   if (!r->draw_fbo)
   {
      *w = r->f->win_w;
      *h = r->f->win_h;
   }
   else if (o->color && r->images[o->color].tex)
   {
      *w = r->images[o->color].w;
      *h = r->images[o->color].h;
   }
   else if (o->depth && r->images[o->depth].tex)
   {
      *w = r->images[o->depth].w;
      *h = r->images[o->depth].h;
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

/* The draw's targets bound. 0 when there are none. */
static int bind_targets(vkr_renderer *r, int with_uavs)
{
   ID3D11RenderTargetView *rtv = NULL;
   ID3D11DepthStencilView *dsv = NULL;
   ID3D11UnorderedAccessView *uav[2] = { NULL, NULL };

   if (!r->draw_fbo)
   {
      if (!window_image(r, r->f))
         return 0;
      rtv = r->f->win_rtv;
   }
   else
   {
      const d11_fbo *o = &r->fbos[r->draw_fbo];
      d11_image *c = o->color ? &r->images[o->color] : NULL;
      d11_image *d = o->depth ? &r->images[o->depth] : NULL;
      if (c && !c->tex)
         c = NULL;
      if (d && !d->tex)
         d = NULL;
      if (!c && !d)
         return 0;
      rtv = c ? c->rtv : NULL;
      dsv = d ? (r->depth_ro ? d->dsv_ro : d->dsv) : NULL;
   }
   if (with_uavs && r->cfg.n64_depth_compare)
   {
      unsigned z = r->bound[VKR_BIND_DEPTH_Z], dz = r->bound[VKR_BIND_DEPTH_DZ];
      uav[0] = z && r->images[z].uav ? r->images[z].uav : r->images[r->dummy_storage].uav;
      uav[1] = dz && r->images[dz].uav ? r->images[dz].uav : r->images[r->dummy_storage].uav;
   }
   if (r->dirty_targets || rtv != r->set_rtv || dsv != r->set_dsv || uav[0] != r->set_uav[0] || uav[1] != r->set_uav[1])
   {
      /* a texture about to be a target is no longer read: the runtime
       * would unbind it, so the units are set again after */
      if (uav[0] || uav[1])
         ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(r->ctx, 1, &rtv, dsv,
               D11_UAV_Z, 2, uav, NULL);
      else
         ID3D11DeviceContext_OMSetRenderTargets(r->ctx, 1, &rtv, dsv);
      r->set_rtv = rtv;
      r->set_dsv = dsv;
      r->set_uav[0] = uav[0];
      r->set_uav[1] = uav[1];
      memset(r->set_srv, 0, sizeof(r->set_srv));
      r->dirty_targets = 0;
      r->dirty_vp = 1;
   }
   return 1;
}

/* GL's viewport and scissor, bottom-up, as D3D's top-down rectangles of
 * the target: offscreen targets keep GL's rows, the window is flipped */
static void flush_viewport(vkr_renderer *r)
{
   D3D11_VIEWPORT v;
   D3D11_RECT s;
   unsigned tw, th;
   int win = r->draw_fbo == 0;

   target_size(r, &tw, &th);
   v.TopLeftX = r->vp[0];
   v.TopLeftY = win ? (float)th - r->vp[1] - r->vp[3] : r->vp[1];
   v.Width = r->vp[2] > 0.f ? r->vp[2] : 1.f;
   v.Height = r->vp[3] > 0.f ? r->vp[3] : 1.f;
   v.MinDepth = 0.f;
   v.MaxDepth = 1.f;
   ID3D11DeviceContext_RSSetViewports(r->ctx, 1, &v);

   if (r->vp[2] <= 0.f || r->vp[3] <= 0.f)
      s.left = s.top = s.right = s.bottom = 0;
   else if (!r->enable[VKR_CAP_SCISSOR])
   {
      s.left = s.top = 0;
      s.right = s.bottom = 32767;
   }
   else
   {
      int y = win ? (int)th - r->sc[1] - r->sc[3] : r->sc[1];
      s.left = r->sc[0] < 0 ? 0 : r->sc[0];
      s.top = y < 0 ? 0 : y;
      s.right = r->sc[0] + r->sc[2];
      s.bottom = y + r->sc[3];
      if (s.right < s.left)
         s.right = s.left;
      if (s.bottom < s.top)
         s.bottom = s.top;
   }
   ID3D11DeviceContext_RSSetScissorRects(r->ctx, 1, &s);
   r->dirty_vp = 0;
}

/* ---- state objects ---- */

static const D3D11_BLEND blend_factors[11] = {
   D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_DEST_ALPHA,
   D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_BLEND_FACTOR, D3D11_BLEND_INV_BLEND_FACTOR,
   D3D11_BLEND_SRC1_COLOR, D3D11_BLEND_INV_SRC1_COLOR, D3D11_BLEND_SRC1_ALPHA, D3D11_BLEND_INV_SRC1_ALPHA
};
/* for alpha, the constant's alpha is its alpha: the same factor */

static ID3D11BlendState *blend_state(vkr_renderer *r, int on, int src, int dst, int src_a, int dst_a,
      int no_rgb, int no_alpha)
{
   uint32_t key;
   unsigned i;
   D3D11_BLEND_DESC d;
   ID3D11BlendState *s;

   if (!on)
      src = dst = src_a = dst_a = 0;
   key = (uint32_t)(on | src << 1 | dst << 5 | src_a << 9 | dst_a << 13 | no_rgb << 17 | no_alpha << 18);
   for (i = 0; i < r->n_blends; i++)
      if (r->blends[i].key == key)
         return r->blends[i].s;
   memset(&d, 0, sizeof(d));
   d.RenderTarget[0].BlendEnable = on ? TRUE : FALSE;
   d.RenderTarget[0].SrcBlend = blend_factors[src];
   d.RenderTarget[0].DestBlend = blend_factors[dst];
   d.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
   d.RenderTarget[0].SrcBlendAlpha = blend_factors[src_a];
   d.RenderTarget[0].DestBlendAlpha = blend_factors[dst_a];
   d.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
   /* D3D11 takes no colour factors for alpha: the alpha ones read the same */
   if (d.RenderTarget[0].SrcBlendAlpha == D3D11_BLEND_SRC1_COLOR)
      d.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_SRC1_ALPHA;
   if (d.RenderTarget[0].SrcBlendAlpha == D3D11_BLEND_INV_SRC1_COLOR)
      d.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_INV_SRC1_ALPHA;
   if (d.RenderTarget[0].DestBlendAlpha == D3D11_BLEND_SRC1_COLOR)
      d.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_SRC1_ALPHA;
   if (d.RenderTarget[0].DestBlendAlpha == D3D11_BLEND_INV_SRC1_COLOR)
      d.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC1_ALPHA;
   d.RenderTarget[0].RenderTargetWriteMask = (UINT8)((no_rgb ? 0 : 7) | (no_alpha ? 0 : 8));
   if (FAILED(ID3D11Device_CreateBlendState(r->dev, &d, &s)))
      return NULL;
   if (r->n_blends < D11_MAX_BLENDS)
   {
      r->blends[r->n_blends].key = key;
      r->blends[r->n_blends].s = s;
      r->n_blends++;
   }
   return s;
}

static ID3D11RasterizerState *raster_state(vkr_renderer *r, int cull, int clamp, int lines, float units, float factor)
{
   static const D3D11_CULL_MODE culls[4] = { D3D11_CULL_NONE, D3D11_CULL_FRONT, D3D11_CULL_BACK, D3D11_CULL_NONE };
   d11_raster_key k;
   D3D11_RASTERIZER_DESC d;
   ID3D11RasterizerState *s;
   unsigned i;

   memset(&k, 0, sizeof(k));
   k.cull = cull;
   k.clamp = clamp;
   k.lines = lines;
   k.units = units;
   k.factor = factor;
   for (i = 0; i < r->n_rasters; i++)
      if (!memcmp(&r->rasters[i].key, &k, sizeof(k)))
         return r->rasters[i].s;
   memset(&d, 0, sizeof(d));
   d.FillMode = D3D11_FILL_SOLID;
   d.CullMode = culls[cull & 3];
   d.FrontCounterClockwise = TRUE;
   d.DepthBias = (INT)units;
   d.SlopeScaledDepthBias = factor;
   d.DepthClipEnable = clamp ? FALSE : TRUE;
   d.ScissorEnable = TRUE;
   d.MultisampleEnable = r->cfg.msaa > 1 && !lines ? TRUE : FALSE;
   if (FAILED(ID3D11Device_CreateRasterizerState(r->dev, &d, &s)))
      return NULL;
   if (r->n_rasters < D11_MAX_RASTERS)
   {
      r->rasters[r->n_rasters].key = k;
      r->rasters[r->n_rasters].s = s;
      r->n_rasters++;
   }
   else
   {
      /* past the cache: the oldest goes */
      release(r->rasters[0].s);
      memmove(r->rasters, r->rasters + 1, (D11_MAX_RASTERS - 1) * sizeof(r->rasters[0]));
      r->rasters[D11_MAX_RASTERS - 1].key = k;
      r->rasters[D11_MAX_RASTERS - 1].s = s;
   }
   return s;
}

static ID3D11DepthStencilState *depth_state(vkr_renderer *r, int test, int write, int cmp)
{
   static const D3D11_COMPARISON_FUNC cmps[4] = {
      D3D11_COMPARISON_LESS_EQUAL, D3D11_COMPARISON_LESS, D3D11_COMPARISON_ALWAYS, D3D11_COMPARISON_ALWAYS
   };
   unsigned idx;
   if (!test)
      write = cmp = 0;
   idx = (unsigned)(test | write << 1 | cmp << 2) & 15u;
   if (!r->depths[idx])
   {
      D3D11_DEPTH_STENCIL_DESC d;
      memset(&d, 0, sizeof(d));
      d.DepthEnable = test ? TRUE : FALSE;
      d.DepthWriteMask = write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
      d.DepthFunc = cmps[cmp & 3];
      if (FAILED(ID3D11Device_CreateDepthStencilState(r->dev, &d, &r->depths[idx])))
         r->depths[idx] = NULL;
   }
   return r->depths[idx];
}

/* ---- shaders ---- */

static int translate(vkr_renderer *r, void *scratch, dx_blob *blob, const uint32_t *words, unsigned count)
{
   (void)r;
   return words && dxbc_from_spirv(scratch, words, count, &r->bindings, blob) == 0;
}

static ID3D11PixelShader *make_ps(vkr_renderer *r, void *scratch, dx_blob *blob, const uint32_t *words, unsigned count)
{
   ID3D11PixelShader *ps = NULL;
   if (!translate(r, scratch, blob, words, count)
         || FAILED(ID3D11Device_CreatePixelShader(r->dev, blob->data, blob->size, NULL, &ps)))
      return NULL;
   return ps;
}

static ID3D11VertexShader *make_vs(vkr_renderer *r, const uint32_t *words, unsigned count)
{
   ID3D11VertexShader *vs = NULL;
   if (!translate(r, r->scratch, &r->blob, words, count)
         || FAILED(ID3D11Device_CreateVertexShader(r->dev, r->blob.data, r->blob.size, NULL, &vs)))
      return NULL;
   return vs;
}

/* an input layout for the vertex shader last made (r->blob) */
static ID3D11InputLayout *make_layout(vkr_renderer *r, const D3D11_INPUT_ELEMENT_DESC *e, unsigned n)
{
   ID3D11InputLayout *l = NULL;
   if (FAILED(ID3D11Device_CreateInputLayout(r->dev, e, n, r->blob.data, r->blob.size, &l)))
      return NULL;
   return l;
}

static void element(D3D11_INPUT_ELEMENT_DESC *e, unsigned location, DXGI_FORMAT format, unsigned offset)
{
   memset(e, 0, sizeof(*e));
   e->SemanticName = "TEXCOORD";
   e->SemanticIndex = location;
   e->Format = format;
   e->AlignedByteOffset = offset;
   e->InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
}

/* the VkFormats clients give their attributes as */
static DXGI_FORMAT attr_format(uint32_t vk_format)
{
   switch (vk_format)
   {
      case 37:  return DXGI_FORMAT_R8G8B8A8_UNORM;     /* R8G8B8A8_UNORM */
      case 38:  return DXGI_FORMAT_R8G8B8A8_SNORM;     /* R8G8B8A8_SNORM */
      case 41:  return DXGI_FORMAT_R8G8B8A8_UINT;      /* R8G8B8A8_UINT */
      case 44:  return DXGI_FORMAT_B8G8R8A8_UNORM;     /* B8G8R8A8_UNORM */
      case 98:  return DXGI_FORMAT_R32_UINT;           /* R32_UINT */
      case 99:  return DXGI_FORMAT_R32_SINT;           /* R32_SINT */
      case 100: return DXGI_FORMAT_R32_FLOAT;          /* R32_SFLOAT */
      case 103: return DXGI_FORMAT_R32G32_FLOAT;       /* R32G32_SFLOAT */
      case 106: return DXGI_FORMAT_R32G32B32_FLOAT;    /* R32G32B32_SFLOAT */
      case 109: return DXGI_FORMAT_R32G32B32A32_FLOAT; /* R32G32B32A32_SFLOAT */
      default: break;
   }
   return DXGI_FORMAT_UNKNOWN;
}

static int create_shaders(vkr_renderer *r)
{
   spv_module *m = &r->spv;
   vkr_combiner_desc none;
   D3D11_INPUT_ELEMENT_DESC e[5];
   const uint32_t *w;
   unsigned count = 0;
   int k;

   for (k = 0; k < VKR_VS_COUNT; k++)
   {
      w = vkr_write_vertex(m, &r->cfg, k, &count);
      if (!(r->vs[k] = make_vs(r, w, count)))
         return 0;
      if (k == VKR_VS_TRIANGLE)
      {
         element(&e[0], 0, DXGI_FORMAT_R32G32B32A32_FLOAT, offsetof(vkr_tri_vertex, x));
         element(&e[1], 1, DXGI_FORMAT_R32G32B32A32_FLOAT, offsetof(vkr_tri_vertex, r));
         element(&e[2], 2, DXGI_FORMAT_R32G32_FLOAT, offsetof(vkr_tri_vertex, s));
         element(&e[3], 3, DXGI_FORMAT_R8G8B8A8_SNORM, offsetof(vkr_tri_vertex, modify));
         element(&e[4], 4, DXGI_FORMAT_R32_FLOAT, offsetof(vkr_tri_vertex, num_lights));
         if (!(r->layout_tri = make_layout(r, e, 5)))
            return 0;
      }
      else if (k == VKR_VS_RECT)
      {
         element(&e[0], 0, DXGI_FORMAT_R32G32B32A32_FLOAT, offsetof(vkr_rect_vertex, x));
         element(&e[1], 1, DXGI_FORMAT_R32G32_FLOAT, offsetof(vkr_rect_vertex, s0));
         element(&e[2], 2, DXGI_FORMAT_R32G32_FLOAT, offsetof(vkr_rect_vertex, s1));
         if (!(r->layout_rect = make_layout(r, e, 3)))
            return 0;
      }
   }
   for (k = 0; k < VKR_FS_COUNT; k++)
   {
      w = vkr_write_special(m, &r->cfg, k, &count);
      if (!(r->special_ps[k] = make_ps(r, r->scratch, &r->blob, w, count)))
         return 0;
   }
   memset(&none, 0, sizeof(none));
   w = vkr_write_combiner(m, &r->cfg, &none, 1, &count);
   if (!(r->generic_ps = make_ps(r, r->scratch, &r->blob, w, count)))
      return 0;

   for (k = DXQ_FS_COPY; k < DXQ_COUNT; k++)
   {
      w = dxq_write(m, k, (unsigned)(r->cfg.msaa > 1 ? r->cfg.msaa : 1), &count);
      if (!(r->quad_ps[k] = make_ps(r, r->scratch, &r->blob, w, count)))
         return 0;
   }
   w = dxq_write(m, DXQ_VS, 1, &count);
   if (!(r->quad_vs = make_vs(r, w, count)))
      return 0;
   element(&e[0], 0, DXGI_FORMAT_R32G32B32A32_FLOAT, offsetof(vkr_rect_vertex, x));
   element(&e[1], 1, DXGI_FORMAT_R32G32_FLOAT, offsetof(vkr_rect_vertex, s0));
   element(&e[2], 2, DXGI_FORMAT_R32G32_FLOAT, offsetof(vkr_rect_vertex, s1));
   return (r->layout_quad = make_layout(r, e, 3)) != NULL;
}

/* The worker: a program's own pixel shader, published in it. */
static void shader_work(void *user, mpsc_stack_node_t *node)
{
   vkr_renderer *r = (vkr_renderer*)user;
   d11_job *job = (d11_job*)node;
   vkr_program *p = job->program;
   ID3D11PixelShader *ps = NULL;
   unsigned count = 0;
   const uint32_t *w = NULL;

   if (p->is_client)
   {
      if (p->fs_words)
      {
         w = p->fs_words;
         count = p->fs_count;
      }
      else if (p->write_fs)
         w = p->write_fs(&r->worker_spv, p->client_key, &count);
   }
   else
      w = vkr_write_combiner(&r->worker_spv, &r->cfg, &p->desc, 0, &count);
   if (w)
      ps = make_ps(r, r->worker_scratch, &r->worker_blob, w, count);
   p->ps = ps;
   retro_atomic_store_release_int(&p->status, ps ? D11_PS_READY : D11_PS_FAILED);
   retro_atomic_fetch_sub_int(&r->job_count, 1);
   mpsc_stack_push(&r->job_free_returned, &job->node);
}

static bool jobs_done(void *ctx)
{
   vkr_renderer *r = (vkr_renderer*)ctx;
   return retro_atomic_load_acquire_int(&r->job_count) == 0;
}

static d11_job *job_take(vkr_renderer *r)
{
   mpsc_stack_node_t *n = r->job_free;
   if (!n)
      n = mpsc_stack_drain(&r->job_free_returned);
   if (!n)
      return NULL;
   r->job_free = n->next;
   return (d11_job*)n;
}

/* Hands a program's shader to the worker; a full queue leaves it for the
 * next draw. */
static int shader_queue(vkr_renderer *r, vkr_program *p)
{
   d11_job *job = job_take(r);
   if (!job)
      return 0;
   job->program = p;
   retro_atomic_store_release_int(&p->status, D11_PS_PENDING);
   retro_atomic_fetch_add_int(&r->job_count, 1);
   rdp_worker_push(r->worker, &job->node);
   return 1;
}

/* the program's own pixel shader, NULL until it is made */
static ID3D11PixelShader *own_ps(vkr_renderer *r, vkr_program *p)
{
   int status = retro_atomic_load_acquire_int(&p->status);
   if (status == D11_PS_READY)
      return p->ps;
   if (status == D11_PS_EMPTY)
      shader_queue(r, p);
   return NULL;
}

/* ---- drawing ---- */

static void set_units(vkr_renderer *r)
{
   ID3D11ShaderResourceView *srv[D11_UNITS];
   ID3D11SamplerState *smp[D11_UNITS];
   unsigned u, first = D11_UNITS, last = 0;

   for (u = VKR_BIND_TEX0; u < VKR_BIND_DEPTH_Z; u++)
   {
      unsigned h = r->bound[u];
      unsigned k = u - VKR_BIND_TEX0;
      const d11_image *im;
      if (u == VKR_BIND_MS0 || u == VKR_BIND_MS1)
      {
         if (!h || r->images[h].samples <= 1 || !r->images[h].tex)
            h = r->dummy_ms;
      }
      else if (u == VKR_BIND_ZLUT || u == VKR_BIND_TLUT)
      {
         if (!h || !r->images[h].tex)
            h = r->dummy_uint;
      }
      else if (u == VKR_BIND_DEPTH)
      {
         if (!h || !r->images[h].tex)
            h = r->dummy_depth;
      }
      else if (!h || !r->images[h].tex || r->images[h].samples > 1)
         h = r->dummy_color;
      im = &r->images[h];
      srv[k] = h ? im->srv : NULL;
      smp[k] = h && im->sampler ? im->sampler : r->point_clamp;
      if (srv[k] != r->set_srv[k] || smp[k] != r->set_smp[k])
      {
         if (k < first)
            first = k;
         last = k;
      }
   }
   if (first <= last && first < D11_UNITS)
   {
      ID3D11DeviceContext_PSSetShaderResources(r->ctx, first, last - first + 1, srv + first);
      ID3D11DeviceContext_PSSetSamplers(r->ctx, first, last - first + 1, smp + first);
      memcpy(r->set_srv + first, srv + first, (last - first + 1) * sizeof(srv[0]));
      memcpy(r->set_smp + first, smp + first, (last - first + 1) * sizeof(smp[0]));
   }
}

static void set_state(vkr_renderer *r, int lines)
{
   ID3D11BlendState *b = blend_state(r, r->enable[VKR_CAP_BLEND], r->blend_src, r->blend_dst,
         r->blend_src_a, r->blend_dst_a, r->no_rgb, r->no_alpha);
   int on = r->enable[VKR_CAP_POLY_OFFSET];
   ID3D11RasterizerState *rs = raster_state(r, r->enable[VKR_CAP_CULL] ? r->cull_mode : 0, r->depth_clamp, lines,
         on ? r->bias_units : 0.f, on ? r->bias_factor : 0.f);
   ID3D11DepthStencilState *ds = depth_state(r, r->enable[VKR_CAP_DEPTH_TEST],
         r->depth_write_on && !r->depth_ro, r->depth_cmp);

   if (b != r->set_blend || memcmp(r->blend_color, r->set_blend_color, sizeof(r->blend_color)))
   {
      ID3D11DeviceContext_OMSetBlendState(r->ctx, b, r->blend_color, 0xffffffffu);
      r->set_blend = b;
      memcpy(r->set_blend_color, r->blend_color, sizeof(r->blend_color));
   }
   if (rs != r->set_raster)
   {
      ID3D11DeviceContext_RSSetState(r->ctx, rs);
      r->set_raster = rs;
   }
   if (ds != r->set_depth)
   {
      ID3D11DeviceContext_OMSetDepthStencilState(r->ctx, ds, 0);
      r->set_depth = ds;
   }
}

static void set_flip(vkr_renderer *r, int window)
{
   if (r->set_flip != window)
   {
      ID3D11DeviceContext_VSSetConstantBuffers(r->ctx, D11_CB_FLIP, 1, &r->flip[window]);
      r->set_flip = window;
   }
}

static void set_topology(vkr_renderer *r, int topology)
{
   static const D3D11_PRIMITIVE_TOPOLOGY t[3] = {
      D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP, D3D11_PRIMITIVE_TOPOLOGY_LINELIST
   };
   if (r->set_topology != topology)
   {
      ID3D11DeviceContext_IASetPrimitiveTopology(r->ctx, t[topology]);
      r->set_topology = topology;
   }
}

/* the push block, written to the ring when it changed */
static void set_push(vkr_renderer *r, const vkr_push *p)
{
   if (!r->push_valid || memcmp(p, &r->push, sizeof(*p)))
   {
      uint8_t *dst = cb_reserve(r, D11_PUSH_BYTES, &r->push_offset);
      if (!dst)
         return;
      memcpy(dst, p, sizeof(*p));
      r->push = *p;
      r->push_valid = 1;
   }
   if (r->set_push != r->push_offset || !r->ctx1)
   {
      bind_uniforms(r, D11_CB_PUSH, r->push_offset, D11_PUSH_BYTES);
      r->set_push = r->push_offset;
   }
}

static void set_vertices(vkr_renderer *r, UINT stride, int indexed)
{
   UINT offset = (UINT)r->vb_offset;
   unmap_rings(r);
   r->geo_pending = D11_NONE_PENDING;
   if (r->set_vb_stride != stride || r->set_vb_offset != offset)
   {
      ID3D11DeviceContext_IASetVertexBuffers(r->ctx, 0, 1, &r->geo, &stride, &offset);
      r->set_vb_stride = stride;
      r->set_vb_offset = offset;
   }
   if (indexed && !r->set_ib)
   {
      ID3D11DeviceContext_IASetIndexBuffer(r->ctx, r->geo, DXGI_FORMAT_R16_UINT, 0);
      r->set_ib = 1;
   }
}

static int draw_begin(vkr_renderer *r, int rect, int topology, int indexed)
{
   vkr_program *p = r->current;
   ID3D11VertexShader *vs;
   ID3D11PixelShader *ps = NULL;
   ID3D11InputLayout *layout;
   vkr_push push;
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
   if (!bind_targets(r, 1))
      return 0;
   if (r->dirty_vp)
      flush_viewport(r);
   set_state(r, topology == VKR_TOPO_LINES);
   set_flip(r, r->draw_fbo == 0);

   if (p->is_special)
   {
      vs = r->vs[p->vs_kind];
      ps = r->special_ps[p->fs_kind];
      layout = r->layout_rect;
      stride = sizeof(vkr_rect_vertex);
   }
   else if (p->is_client)
   {
      vs = p->client_vs;
      layout = p->client_layout;
      stride = p->layout.stride;
      if (!(r->force_generic && p->fallback))
         ps = own_ps(r, p);
      if (!ps && p->fallback)
         ps = own_ps(r, p->fallback);
      if (!ps)
         return 0;
      generic = 1;
   }
   else
   {
      vs = r->vs[rect ? VKR_VS_RECT : VKR_VS_TRIANGLE];
      layout = rect ? r->layout_rect : r->layout_tri;
      stride = rect ? sizeof(vkr_rect_vertex) : sizeof(vkr_tri_vertex);
      if (!r->force_generic)
         ps = own_ps(r, p);
      if (!ps)
      {
         ps = r->generic_ps;
         generic = 1;
      }
   }
   if (!vs || !ps || !layout)
      return 0;
   if (vs != r->set_vs)
   {
      ID3D11DeviceContext_VSSetShader(r->ctx, vs, NULL, 0);
      r->set_vs = vs;
   }
   if (ps != r->set_ps)
   {
      ID3D11DeviceContext_PSSetShader(r->ctx, ps, NULL, 0);
      r->set_ps = ps;
   }
   if (layout != r->set_layout)
   {
      ID3D11DeviceContext_IASetInputLayout(r->ctx, layout);
      r->set_layout = layout;
   }

   memset(&push, 0, sizeof(push));
   if (generic)
   {
      memcpy(push.ops, p->desc.ops, sizeof(push.ops));
      push.flags = p->desc.flags;
   }
   if (p->is_special || p->is_client)
      memcpy(push.special, p->special, sizeof(push.special));
   push.clip_enable = r->clip;
   if (!rect && r->draw_fbo != 0)
   {
      /* in clip space: twice the pixels over the viewport's */
      push.jitter[0] = r->vp[2] > 0.f ? 2.f * r->jitter[0] / r->vp[2] : 0.f;
      push.jitter[1] = r->vp[3] > 0.f ? 2.f * r->jitter[1] / r->vp[3] : 0.f;
   }
   {
      /* the values and the push block in the ring together: where one
       * goes round it, the discard takes the other with it, and that one
       * is written again */
      uint32_t stamp;
      do
      {
         stamp = r->stamp;
         if (p->has_slot && p->slot_stamp != r->stamp && p->last_bytes)
            vkr_values_raw(r, p, &p->last, p->last_bytes);
         set_push(r, &push);
      } while (stamp != r->stamp);
   }
   if (r->set_values != r->values_offset || !r->ctx1)
   {
      bind_uniforms(r, D11_CB_VALUES, r->values_offset, D11_VALUES_BYTES);
      r->set_values = r->values_offset;
   }
   set_units(r);
   set_topology(r, topology);
   set_vertices(r, stride, indexed);
   return 1;
}

vkr_tri_vertex *vkr_tri_reserve(vkr_renderer *r, unsigned count)
{
   return (vkr_tri_vertex*)geo_reserve(r, count * sizeof(vkr_tri_vertex), sizeof(vkr_tri_vertex), &r->vb_offset);
}

vkr_rect_vertex *vkr_rect_reserve(vkr_renderer *r, unsigned count)
{
   return (vkr_rect_vertex*)geo_reserve(r, count * sizeof(vkr_rect_vertex), sizeof(vkr_rect_vertex), &r->vb_offset);
}

uint16_t *vkr_index_reserve(vkr_renderer *r, unsigned count)
{
   return (uint16_t*)geo_reserve(r, count * sizeof(uint16_t), 2, &r->ib_offset);
}

void *vkr_vertex_reserve(vkr_renderer *r, unsigned count, size_t stride)
{
   const size_t align = stride && stride % sizeof(float) == 0 ? stride : sizeof(float);
   return geo_reserve(r, (size_t)count * stride, align, &r->vb_offset);
}

void *vkr_vertex_open(vkr_renderer *r, unsigned count, size_t stride)
{
   void *v = vkr_vertex_reserve(r, count, stride);
   r->open_at = r->vb_offset;
   r->open_end = r->vb_offset + (size_t)count * stride;
   r->open_valid = v != NULL;
   return v;
}

void vkr_vertex_close(vkr_renderer *r, size_t used)
{
   /* the rest given back while nothing was reserved after it */
   if (r->open_valid && r->geo_at == r->open_end && used <= r->open_end - r->open_at)
      r->geo_at = r->open_at + used;
   r->open_valid = 0;
}

void vkr_draw_tris(vkr_renderer *r, int topology, unsigned vertices, unsigned indices)
{
   if (!draw_begin(r, 0, topology, indices != 0))
      return;
   if (indices)
      ID3D11DeviceContext_DrawIndexed(r->ctx, indices, (UINT)(r->ib_offset / sizeof(uint16_t)), 0);
   else
      ID3D11DeviceContext_Draw(r->ctx, vertices, 0);
}

void vkr_draw_rects(vkr_renderer *r, int topology, unsigned vertices)
{
   if (!draw_begin(r, 1, topology == VKR_TOPO_STRIP ? VKR_TOPO_STRIP : VKR_TOPO_TRIANGLES, 0))
      return;
   ID3D11DeviceContext_Draw(r->ctx, vertices, 0);
}

/* D3D11 lines are one pixel wide */
void vkr_draw_line(vkr_renderer *r, unsigned vertices, float width)
{
   (void)width;
   if (!draw_begin(r, 0, VKR_TOPO_LINES, 0))
      return;
   ID3D11DeviceContext_Draw(r->ctx, vertices, 0);
}

/* (not kept here: the motion pass goes by the outlines) */
int  vkr_writers(vkr_renderer *r, int on) { (void)r; (void)on; return 0; }
void vkr_writer(vkr_renderer *r, unsigned name) { (void)r; (void)name; }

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

/* One rect over pixels x0..x1, y0..y1 of a target @tw x @th, rows from
 * the top of its memory, giving the fragment shader @a, through @ps. The
 * target, its state and its units are set by the caller; what the draw
 * changes is set again by the next one. */
static void quad(vkr_renderer *r, unsigned tw, unsigned th, float x0, float y0, float x1, float y1,
      float z, const float *a, ID3D11PixelShader *ps)
{
   vkr_rect_vertex *v;
   size_t offset;
   D3D11_VIEWPORT vp;
   D3D11_RECT sc;
   UINT stride = sizeof(vkr_rect_vertex);
   unsigned k;
   float xs[4], ys[4];

   v = (vkr_rect_vertex*)geo_reserve(r, 4 * sizeof(vkr_rect_vertex), sizeof(vkr_rect_vertex), &offset);
   if (!v)
      return;
   xs[0] = xs[2] = x0; xs[1] = xs[3] = x1;
   ys[0] = ys[1] = y0; ys[2] = ys[3] = y1;
   for (k = 0; k < 4; k++)
   {
      /* Vulkan's clip space for rows from the top; the shader negates y */
      v[k].x = 2.f * xs[k] / (float)tw - 1.f;
      v[k].y = 2.f * ys[k] / (float)th - 1.f;
      v[k].z = z;
      v[k].w = 1.f;
   }
   v[0].s0 = v[1].s0 = v[2].s0 = v[3].s0 = a[0];
   v[0].t0 = v[1].t0 = v[2].t0 = v[3].t0 = a[1];
   v[0].s1 = v[1].s1 = v[2].s1 = v[3].s1 = a[2];
   v[0].t1 = v[1].t1 = v[2].t1 = v[3].t1 = a[3];
   if (a[4] == 1.f)
   {
      /* texture coordinates over the rect: a[0..3] are s0 t0 s1 t1 */
      v[1].s0 = v[3].s0 = a[2];
      v[2].t0 = v[3].t0 = a[3];
      v[0].s1 = v[1].s1 = v[2].s1 = v[3].s1 = 0.f;
      v[0].t1 = v[1].t1 = v[2].t1 = v[3].t1 = 0.f;
   }
   unmap_rings(r);
   r->geo_pending = D11_NONE_PENDING;
   vp.TopLeftX = vp.TopLeftY = 0.f;
   vp.Width = (float)tw;
   vp.Height = (float)th;
   vp.MinDepth = 0.f;
   vp.MaxDepth = 1.f;
   ID3D11DeviceContext_RSSetViewports(r->ctx, 1, &vp);
   sc.left = sc.top = 0;
   sc.right = (LONG)tw;
   sc.bottom = (LONG)th;
   ID3D11DeviceContext_RSSetScissorRects(r->ctx, 1, &sc);
   r->dirty_vp = 1;
   set_flip(r, 0);
   ID3D11DeviceContext_IASetInputLayout(r->ctx, r->layout_quad);
   r->set_layout = r->layout_quad;
   ID3D11DeviceContext_VSSetShader(r->ctx, r->quad_vs, NULL, 0);
   r->set_vs = r->quad_vs;
   ID3D11DeviceContext_PSSetShader(r->ctx, ps, NULL, 0);
   r->set_ps = ps;
   set_topology(r, VKR_TOPO_STRIP);
   {
      UINT off = (UINT)offset;
      ID3D11DeviceContext_IASetVertexBuffers(r->ctx, 0, 1, &r->geo, &stride, &off);
      r->set_vb_stride = stride;
      r->set_vb_offset = off;
   }
   ID3D11DeviceContext_Draw(r->ctx, 4, 0);
}

/* targets of the quad: @rtv and/or @dsv, nothing read from them */
static void quad_targets(vkr_renderer *r, ID3D11RenderTargetView *rtv, ID3D11DepthStencilView *dsv)
{
   ID3D11DeviceContext_OMSetRenderTargets(r->ctx, 1, &rtv, dsv);
   r->set_rtv = rtv;
   r->set_dsv = dsv;
   r->set_uav[0] = r->set_uav[1] = NULL;
   memset(r->set_srv, 0, sizeof(r->set_srv));
   r->dirty_targets = 1;
}

static void quad_state(vkr_renderer *r, int rgb, int alpha, int depth_write)
{
   ID3D11BlendState *b = blend_state(r, 0, 0, 0, 0, 0, !rgb, !alpha);
   ID3D11RasterizerState *rs = raster_state(r, 0, 1, 0, 0.f, 0.f);
   ID3D11DepthStencilState *ds = depth_state(r, depth_write, depth_write, VKR_CMP_ALWAYS);
   ID3D11DeviceContext_OMSetBlendState(r->ctx, b, r->blend_color, 0xffffffffu);
   ID3D11DeviceContext_RSSetState(r->ctx, rs);
   ID3D11DeviceContext_OMSetDepthStencilState(r->ctx, ds, 0);
   r->set_blend = b;
   r->set_raster = rs;
   r->set_depth = ds;
}

static void quad_source(vkr_renderer *r, ID3D11ShaderResourceView *srv, int unit, ID3D11SamplerState *s)
{
   unsigned k = (unsigned)unit - VKR_BIND_TEX0;
   ID3D11DeviceContext_PSSetShaderResources(r->ctx, k, 1, &srv);
   ID3D11DeviceContext_PSSetSamplers(r->ctx, k, 1, &s);
   r->set_srv[k] = srv;
   r->set_smp[k] = s;
}

void vkr_clear_color(vkr_renderer *r, float cr, float g, float b, float a)
{
   float c[4];
   frame_begin(r);
   c[0] = cr; c[1] = g; c[2] = b; c[3] = a;
   if (!r->draw_fbo)
   {
      if (window_image(r, r->f))
         ID3D11DeviceContext_ClearRenderTargetView(r->ctx, r->f->win_rtv, c);
      return;
   }
   if (r->fbos[r->draw_fbo].color)
   {
      d11_image *i = &r->images[r->fbos[r->draw_fbo].color];
      if (i->rtv)
         ID3D11DeviceContext_ClearRenderTargetView(r->ctx, i->rtv, c);
      else if (i->uav)
         ID3D11DeviceContext_ClearUnorderedAccessViewFloat(r->ctx, i->uav, c);
   }
}

void vkr_clear_depth(vkr_renderer *r, float depth)
{
   frame_begin(r);
   if (!r->draw_fbo || !r->fbos[r->draw_fbo].depth)
      return;
   {
      d11_image *i = &r->images[r->fbos[r->draw_fbo].depth];
      if (i->dsv)
         ID3D11DeviceContext_ClearDepthStencilView(r->ctx, i->dsv, D3D11_CLEAR_DEPTH, depth, 0);
   }
}

/* As glClear: inside the scissor while it is on, and only what the colour
 * mask writes: a rect where it is not the whole target or all of it */
void vkr_clear_masked(vkr_renderer *r, const float *rgba, int depth, float z)
{
   const d11_fbo *o;
   d11_image *c = NULL, *d = NULL;
   unsigned w, h;
   int x0 = 0, y0 = 0, x1, y1;

   frame_begin(r);
   if (!r->draw_fbo)
      return;
   o = &r->fbos[r->draw_fbo];
   if (rgba && !(r->no_rgb && r->no_alpha) && o->color && r->images[o->color].rtv)
      c = &r->images[o->color];
   if (depth && o->depth && r->images[o->depth].dsv)
      d = &r->images[o->depth];
   if (!c && !d)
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
   if (x0 == 0 && y0 == 0 && x1 == (int)w && y1 == (int)h && !(c && (r->no_rgb || r->no_alpha)))
   {
      if (c)
         ID3D11DeviceContext_ClearRenderTargetView(r->ctx, c->rtv, rgba);
      if (d)
         ID3D11DeviceContext_ClearDepthStencilView(r->ctx, d->dsv, D3D11_CLEAR_DEPTH, z, 0);
      return;
   }
   {
      /* offscreen rows are GL's: the scissor's y is the row */
      float a[5];
      a[0] = c ? rgba[0] : 0.f;
      a[1] = c ? rgba[1] : 0.f;
      a[2] = c ? rgba[2] : 0.f;
      a[3] = c ? rgba[3] : 0.f;
      a[4] = 0.f;
      quad_targets(r, c ? c->rtv : NULL, d ? d->dsv : NULL);
      quad_state(r, c && !r->no_rgb, c && !r->no_alpha, d != NULL);
      quad(r, w, h, (float)x0, (float)y0, (float)x1, (float)y1, z, a, r->quad_ps[DXQ_FS_CLEAR]);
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
   d11_image *src, *dst;
   float a[5];

   frame_begin(r);
   if (color)
   {
      ID3D11RenderTargetView *rtv;
      unsigned tw, th;
      if (!read || !r->fbos[read].color)
         return 0;
      src = &r->images[r->fbos[read].color];
      if (!src->tex)
         return 0;
      blit_clip_axis(src->w, &sx0, &sx1, &dx0, &dx1);
      blit_clip_axis(src->h, &sy0, &sy1, &dy0, &dy1);
      if (draw == 0)
      {
         if (!window_image(r, r->f))
            return 0;
         rtv = r->f->win_rtv;
         tw = r->f->win_w;
         th = r->f->win_h;
         /* GL's window is bottom-up, this one is top-down */
         dy0 = (int)th - dy0;
         dy1 = (int)th - dy1;
      }
      else
      {
         if (!r->fbos[draw].color)
            return 0;
         dst = &r->images[r->fbos[draw].color];
         if (!dst->rtv)
            return 0;
         rtv = dst->rtv;
         tw = dst->w;
         th = dst->h;
      }
      unbind_views_of(r, src);
      quad_targets(r, rtv, NULL);
      quad_state(r, 1, 1, 0);
      if (src->samples > 1)
      {
         /* a resolve: unscaled, the texel at each pixel's offset */
         int ox = (sx0 < sx1 ? sx0 : sx1) - (dx0 < dx1 ? dx0 : dx1);
         int oy = (sy0 < sy1 ? sy0 : sy1) - (dy0 < dy1 ? dy0 : dy1);
         int x0 = dx0 < dx1 ? dx0 : dx1, y0 = dy0 < dy1 ? dy0 : dy1;
         int w = abs(sx1 - sx0), h = abs(sy1 - sy0);
         quad_source(r, src->srv, VKR_BIND_MS0, r->point_clamp);
         /* texel coordinates interpolated over the rect: corners' values */
         a[0] = (float)(x0 + ox);
         a[1] = (float)(y0 + oy);
         a[2] = (float)(x0 + ox + w);
         a[3] = (float)(y0 + oy + h);
         a[4] = 1.f;
         quad(r, tw, th, (float)x0, (float)y0, (float)(x0 + w), (float)(y0 + h), 0.f, a,
               r->quad_ps[DXQ_FS_COLOR_RESOLVE]);
      }
      else
      {
         quad_source(r, src->srv, VKR_BIND_TEX0, linear ? r->linear_clamp : r->point_clamp);
         a[0] = (float)sx0 / (float)src->w;
         a[1] = (float)sy0 / (float)src->h;
         a[2] = (float)sx1 / (float)src->w;
         a[3] = (float)sy1 / (float)src->h;
         a[4] = 1.f;
         quad(r, tw, th, (float)dx0, (float)dy0, (float)dx1, (float)dy1, 0.f, a, r->quad_ps[DXQ_FS_COPY]);
      }
   }

   if (depth)
   {
      if (!read || !draw || !r->fbos[read].depth || !r->fbos[draw].depth)
         return color;
      src = &r->images[r->fbos[read].depth];
      dst = &r->images[r->fbos[draw].depth];
      if (!src->tex || !dst->dsv)
         return color;
      unbind_views_of(r, src);
      quad_targets(r, NULL, dst->dsv);
      quad_state(r, 0, 0, 1);
      if (src->samples > 1)
      {
         /* no blit takes a multisampled image: a whole, unscaled resolve */
         if (dst->samples == 1)
         {
            a[0] = a[1] = a[2] = a[3] = a[4] = 0.f;
            quad_source(r, src->srv, VKR_BIND_MS0, r->point_clamp);
            quad(r, dst->w, dst->h, 0.f, 0.f, (float)dst->w, (float)dst->h, 0.f, a,
                  r->quad_ps[DXQ_FS_DEPTH_RESOLVE]);
         }
         return 1;
      }
      blit_clip_axis(src->w, &sx0, &sx1, &dx0, &dx1);
      blit_clip_axis(src->h, &sy0, &sy1, &dy0, &dy1);
      quad_source(r, src->srv, VKR_BIND_TEX0, r->point_clamp);
      a[0] = (float)sx0 / (float)src->w;
      a[1] = (float)sy0 / (float)src->h;
      a[2] = (float)sx1 / (float)src->w;
      a[3] = (float)sy1 / (float)src->h;
      a[4] = 1.f;
      quad(r, dst->w, dst->h, (float)dx0, (float)dy0, (float)dx1, (float)dy1, 0.f, a,
            r->quad_ps[DXQ_FS_DEPTH_COPY]);
   }
   return 1;
}

/* ---- readback ---- */

vkr_readback *vkr_readback_new(vkr_renderer *r, size_t bytes)
{
   vkr_readback *rb = (vkr_readback*)calloc(1, sizeof(*rb));
   D3D11_QUERY_DESC q;
   if (!rb)
      return NULL;
   rb->backend = VKR_BACKEND_D3D11;
   rb->data = (uint8_t*)malloc(bytes ? bytes : 1);
   q.Query = D3D11_QUERY_EVENT;
   q.MiscFlags = 0;
   if (!rb->data || FAILED(ID3D11Device_CreateQuery(r->dev, &q, &rb->done)))
   {
      free(rb->data);
      free(rb);
      return NULL;
   }
   rb->bytes = bytes;
   return rb;
}

void vkr_readback_delete(vkr_renderer *r, vkr_readback *rb)
{
   (void)r;
   if (!rb)
      return;
   release(rb->staging);
   release(rb->done);
   free(rb->data);
   free(rb);
}

void vkr_readback_tex(vkr_renderer *r, vkr_readback *rb, unsigned tex, int x, int y, unsigned w, unsigned hgt)
{
   d11_image *i;
   if (!rb || !tex || tex >= D11_MAX_IMAGES)
      return;
   i = &r->images[tex];
   if (!i->tex || i->samples > 1 || x < 0 || y < 0 || x + (int)w > i->w || y + (int)hgt > i->h)
      return;
   frame_begin(r);
   if (!rb->staging || rb->fmt != i->fmt || rb->tex_w != i->w || rb->tex_h != i->h)
   {
      D3D11_TEXTURE2D_DESC d;
      release(rb->staging);
      rb->staging = NULL;
      memset(&d, 0, sizeof(d));
      d.Width = i->w;
      d.Height = i->h;
      d.MipLevels = 1;
      d.ArraySize = 1;
      d.Format = dxgi_format(r, i->fmt, 0);
      d.SampleDesc.Count = 1;
      d.Usage = D3D11_USAGE_STAGING;
      d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      if (FAILED(ID3D11Device_CreateTexture2D(r->dev, &d, NULL, &rb->staging)))
      {
         rb->staging = NULL;
         return;
      }
      rb->fmt = i->fmt;
      rb->tex_w = i->w;
      rb->tex_h = i->h;
   }
   if (i->is_depth)
      /* a depth image is copied whole */
      ID3D11DeviceContext_CopyResource(r->ctx, (ID3D11Resource*)rb->staging, (ID3D11Resource*)i->tex);
   else
   {
      D3D11_BOX box;
      box.left = (UINT)x;
      box.top = (UINT)y;
      box.right = (UINT)x + w;
      box.bottom = (UINT)y + hgt;
      box.front = 0;
      box.back = 1;
      ID3D11DeviceContext_CopySubresourceRegion(r->ctx, (ID3D11Resource*)rb->staging, 0, (UINT)x, (UINT)y, 0,
            (ID3D11Resource*)i->tex, 0, &box);
   }
   ID3D11DeviceContext_End(r->ctx, (ID3D11Asynchronous*)rb->done);
   rb->x = (unsigned)x;
   rb->y = (unsigned)y;
   rb->w = w;
   rb->h = hgt;
   rb->bpp = stored_bpp(i->fmt);
   rb->pending = 1;
}

void vkr_readback_fbo(vkr_renderer *r, vkr_readback *rb, int x, int y, unsigned w, unsigned hgt, int depth)
{
   d11_fbo *o = &r->fbos[r->read_fbo];
   vkr_readback_tex(r, rb, depth ? o->depth : o->color, x, y, w, hgt);
}

int vkr_readback_ready(vkr_renderer *r, vkr_readback *rb, int wait)
{
   D3D11_MAPPED_SUBRESOURCE m;
   unsigned row;
   size_t tight;
   if (!rb || !rb->pending)
      return 1;
   frame_begin(r);
   if (!wait && ID3D11DeviceContext_GetData(r->ctx, (ID3D11Asynchronous*)rb->done, NULL, 0, 0) != S_OK)
      return 0;
   /* a real CPU reader: Map waits for the copy */
   if (FAILED(ID3D11DeviceContext_Map(r->ctx, (ID3D11Resource*)rb->staging, 0, D3D11_MAP_READ, 0, &m)))
      return 1;
   tight = (size_t)rb->w * rb->bpp;
   for (row = 0; row < rb->h && (size_t)(row + 1) * tight <= rb->bytes; row++)
      memcpy(rb->data + row * tight,
            (const uint8_t*)m.pData + (size_t)(rb->y + row) * m.RowPitch + (size_t)rb->x * rb->bpp, tight);
   ID3D11DeviceContext_Unmap(r->ctx, (ID3D11Resource*)rb->staging, 0);
   rb->pending = 0;
   return 1;
}

const void *vkr_readback_data(vkr_readback *rb)
{
   return rb ? rb->data : NULL;
}

/* ---- programs ---- */

static vkr_program *program_new(vkr_renderer *r)
{
   vkr_program *p;
   int pooled = r->n_programs < D11_MAX_PROGRAMS;
   if (pooled)
      p = &r->programs[r->n_programs++];
   else
      p = (vkr_program*)calloc(1, sizeof(*p));
   if (!p)
      return NULL;
   memset(p, 0, sizeof(*p));
   p->r = r;
   p->in_pool = pooled;
   retro_atomic_int_init(&p->status, D11_PS_EMPTY);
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
   retro_atomic_store_release_int(&p->status, D11_PS_READY);
   p->ps = r->special_ps[fs_kind];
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
   {
      p->client_vs = desc->fallback->client_vs;
      p->client_layout = desc->fallback->client_layout;
   }
   else
   {
      D3D11_INPUT_ELEMENT_DESC e[VKR_CLIENT_ATTRS];
      unsigned k;
      p->client_vs = make_vs(r, desc->vs, desc->vs_words);
      p->owns_vs = 1;
      for (k = 0; k < desc->layout.count; k++)
         element(&e[k], desc->layout.attrs[k].location, attr_format(desc->layout.attrs[k].format),
               desc->layout.attrs[k].offset);
      if (p->client_vs)
         p->client_layout = make_layout(r, e, desc->layout.count);
   }
   if (desc->fs)
   {
      /* made now: a client's given shader is part of its load */
      p->ps = make_ps(r, r->scratch, &r->blob, desc->fs, desc->fs_words);
      retro_atomic_store_release_int(&p->status, p->ps ? D11_PS_READY : D11_PS_FAILED);
   }
   else
   {
      p->write_fs = desc->write_fs;
      memcpy(p->client_key, desc->key, sizeof(p->client_key));
   }
   if (!p->client_vs || !p->client_layout || (!p->ps && !p->write_fs))
   {
      vkr_program_delete(r, p);
      return NULL;
   }
   return p;
}

/* D3D11's shaders do not depend on the state: the program's own is made
 * once, whatever the state is now */
static int client_prewarm(vkr_renderer *r, vkr_program *p, int wait)
{
   if (retro_atomic_load_acquire_int(&p->status) != D11_PS_EMPTY)
      return 1;
   while (!shader_queue(r, p))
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
void vkr_client_prewarm_ahead_wait_for_test(vkr_renderer *r) { (void)r; }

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
   rdp_worker_wait(r->worker, jobs_done, r);
   if (r->current == p)
      r->current = NULL;
   if (p->ps && !p->is_special)
   {
      if (r->set_ps == p->ps)
         r->set_ps = NULL;
      release(p->ps);
   }
   if (p->owns_vs)
   {
      if (r->set_vs == p->client_vs)
         r->set_vs = NULL;
      if (r->set_layout == p->client_layout)
         r->set_layout = NULL;
      release(p->client_vs);
      release(p->client_layout);
   }
   p->r = NULL; /* (none of it is the renderer's to let go of any more) */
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
   /* nothing changed since this frame's slot: the GPU reads that one */
   if (p->has_slot && p->slot_stamp == r->stamp && p->last_bytes == bytes && !memcmp(&p->last, v, bytes))
   {
      r->values_offset = p->slot_offset;
      return;
   }
   dst = cb_reserve(r, D11_VALUES_BYTES, &p->slot_offset);
   if (!dst)
      return;
   memcpy(dst, v, bytes);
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

void vkr_reserve(vkr_renderer *r, uint64_t textures, uint64_t colors, uint64_t depths)
{
   (void)r; (void)textures; (void)colors; (void)depths;
}

unsigned vkr_blocks_grown(const vkr_renderer *r) { (void)r; return 0; }

/* D3D has no temporal upscaler interface */
int vkr_upscaler_init(vkr_renderer *r) { (void)r; return 0; }

void vkr_present_upscaled(vkr_renderer *r, const vkr_upscaler_frame *u)
{
   (void)u;
   vkr_present(r);
}

void vkr_present(vkr_renderer *r)
{
   d11_frame *f;
   frame_begin(r);
   f = r->f;
   if (window_image(r, f))
   {
      /* the window texture is read now: nothing has it as a target (under
       * version 1 the frontend binds nothing of its own before it reads
       * slot 0, so nothing is left to chance) */
      if (r->set_rtv == f->win_rtv || !r->v2)
      {
         ID3D11DeviceContext_OMSetRenderTargets(r->ctx, 0, NULL, NULL);
         r->set_rtv = NULL;
         r->set_dsv = NULL;
         r->set_uav[0] = r->set_uav[1] = NULL;
         r->dirty_targets = 1;
      }
      if (r->v2)
         r->d3d->set_texture(r->d3d->handle, f->win);
      else
         ID3D11DeviceContext_PSSetShaderResources(r->ctx, 0, 1, &f->win_srv);
      r->presented_w = f->win_w;
      r->presented_h = f->win_h;
      r->window_wait = 1;
   }
   r->lend_at = 0;
   end_turn(r);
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
   unsigned h = vkr_texture_new(r);
   vkr_texture_init(r, h, fmt, samples, 1, 1, 0, 1, NULL, 0);
   return h;
}

static uint64_t memory_budget(vkr_renderer *r)
{
   IDXGIDevice *dxgi = NULL;
   IDXGIAdapter *adapter = NULL;
   IDXGIAdapter3 *a3 = NULL;
   uint64_t budget = 0;
   if (SUCCEEDED(ID3D11Device_QueryInterface(r->dev, &d11_iid_dxgi_device, (void**)&dxgi))
         && SUCCEEDED(IDXGIDevice_GetAdapter(dxgi, &adapter)))
   {
      DXGI_ADAPTER_DESC d;
      if (SUCCEEDED(IDXGIAdapter_QueryInterface(adapter, &d11_iid_adapter3, (void**)&a3)))
      {
         DXGI_QUERY_VIDEO_MEMORY_INFO info;
         if (SUCCEEDED(IDXGIAdapter3_QueryVideoMemoryInfo(a3, 0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)))
            budget = info.Budget > info.CurrentUsage ? info.Budget - info.CurrentUsage : 0;
      }
      if (!budget && SUCCEEDED(IDXGIAdapter_GetDesc(adapter, &d)))
         budget = d.DedicatedVideoMemory;
   }
   release(a3);
   release(adapter);
   release(dxgi);
   return budget;
}

static ID3D11Buffer *make_buffer(vkr_renderer *r, UINT bytes, UINT bind, int dynamic, const void *init)
{
   D3D11_BUFFER_DESC d;
   D3D11_SUBRESOURCE_DATA s;
   ID3D11Buffer *b = NULL;
   memset(&d, 0, sizeof(d));
   d.ByteWidth = bytes;
   d.Usage = dynamic ? D3D11_USAGE_DYNAMIC : D3D11_USAGE_IMMUTABLE;
   d.BindFlags = bind;
   d.CPUAccessFlags = dynamic ? D3D11_CPU_ACCESS_WRITE : 0;
   s.pSysMem = init;
   s.SysMemPitch = s.SysMemSlicePitch = 0;
   if (FAILED(ID3D11Device_CreateBuffer(r->dev, &d, init ? &s : NULL, &b)))
      return NULL;
   return b;
}

vkr_renderer *vkr_create_d3d11(const struct retro_hw_render_interface_d3d11 *d3d, const vkr_shader_config *cfg)
{
   vkr_renderer *r;
   D3D11_FEATURE_DATA_D3D11_OPTIONS opts;
   D3D11_SAMPLER_DESC sd;
   unsigned i;
   int k;

   if (!d3d || !d3d->device || !d3d->context || d3d->featureLevel < D3D_FEATURE_LEVEL_10_0)
      return NULL;
   r = (vkr_renderer*)calloc(1, sizeof(*r));
   if (!r)
      return NULL;
   r->backend = VKR_BACKEND_D3D11;
   r->d3d = d3d;
   r->dev = d3d->device;
   r->ctx = d3d->context;
   r->v2 = d3d->interface_version >= RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2;
   r->cfg = *cfg;
   r->cfg.writers = 0;
   r->cfg.interlock = 0;
   r->force_generic = getenv("GLIDEN64_VULKAN") != NULL && strcmp(getenv("GLIDEN64_VULKAN"), "generic") == 0;
   /* tools/ci: rings small enough to go round many times in a short test */
   r->geo_bytes = D11_GEO_BYTES;
   r->cb_bytes = D11_CB_BYTES;
   if (getenv("GLIDEN64_RING_BYTES"))
   {
      size_t want = (size_t)strtoul(getenv("GLIDEN64_RING_BYTES"), NULL, 0) & ~(size_t)(D11_CB_ALIGN - 1);
      if (want >= 64u * 1024 && want < r->geo_bytes)
         r->geo_bytes = r->cb_bytes = want;
   }

   memset(&opts, 0, sizeof(opts));
   ID3D11Device_CheckFeatureSupport(r->dev, D3D11_FEATURE_D3D11_OPTIONS, &opts, sizeof(opts));
   if (opts.ConstantBufferOffsetting && opts.MapNoOverwriteOnDynamicConstantBuffer)
      ID3D11DeviceContext_QueryInterface(r->ctx, &d11_iid_context1, (void**)&r->ctx1);

   r->caps.max_texture_size = d3d->featureLevel >= D3D_FEATURE_LEVEL_11_0 ? 16384 : 8192;
   r->caps.max_anisotropy = 16.f;
   r->caps.max_line_width = 0.f; /* (every line a quad: they are one pixel wide) */
   r->caps.storage_images = d3d->featureLevel >= D3D_FEATURE_LEVEL_11_0;
   r->caps.interlock = 0;
   r->caps.memory_budget = memory_budget(r);
   {
      UINT q1 = 0, q2 = 0;
      unsigned count;
      r->caps.max_samples = 1;
      for (count = 8; count > 1; count >>= 1)
         if (SUCCEEDED(ID3D11Device_CheckMultisampleQualityLevels(r->dev, DXGI_FORMAT_R8G8B8A8_UNORM, count, &q1))
               && SUCCEEDED(ID3D11Device_CheckMultisampleQualityLevels(r->dev, DXGI_FORMAT_R32_TYPELESS, count, &q2))
               && q1 && q2)
         {
            r->caps.max_samples = (int)count;
            break;
         }
      if (r->cfg.msaa > r->caps.max_samples)
         r->cfg.msaa = r->caps.max_samples > 1 ? r->caps.max_samples : 0;
   }
   if (r->cfg.n64_depth_compare && !r->caps.storage_images)
      r->cfg.n64_depth_compare = 0;
   r->caps.n64_depth_compare = r->cfg.n64_depth_compare;

   memset(&r->bindings, DX_NONE, sizeof(r->bindings));
   for (k = VKR_BIND_TEX0; k < VKR_BIND_DEPTH_Z; k++)
   {
      r->bindings.srv[k] = (uint8_t)(k - VKR_BIND_TEX0);
      r->bindings.sampler[k] = (uint8_t)(k - VKR_BIND_TEX0);
   }
   r->bindings.uav[VKR_BIND_DEPTH_Z] = D11_UAV_Z;
   r->bindings.uav[VKR_BIND_DEPTH_DZ] = D11_UAV_DZ;
   r->bindings.cbv[VKR_BIND_VALUES] = D11_CB_VALUES;
   r->bindings.push_cbv = D11_CB_PUSH;
   r->bindings.flip_cbv = D11_CB_FLIP;

   r->images = (d11_image*)calloc(D11_MAX_IMAGES, sizeof(d11_image));
   r->image_free = (uint32_t*)malloc(D11_MAX_IMAGES * sizeof(uint32_t));
   r->fbos = (d11_fbo*)calloc(D11_MAX_FBOS, sizeof(d11_fbo));
   r->fbo_free = (uint32_t*)malloc(D11_MAX_FBOS * sizeof(uint32_t));
   r->stock = (d11_stock*)calloc(D11_MAX_STOCK, sizeof(d11_stock));
   r->jobs = (d11_job*)calloc(D11_MAX_JOBS, sizeof(d11_job));
   r->programs = (vkr_program*)calloc(D11_MAX_PROGRAMS, sizeof(vkr_program));
   r->lend = (uint8_t*)malloc(D11_LEND_BYTES);
   r->convert = (uint8_t*)malloc(D11_CONVERT_BYTES);
   r->scratch = malloc(dxbc_scratch_size());
   r->worker_scratch = malloc(dxbc_scratch_size());
   if (!r->ctx1)
      r->cb_cpu = (uint8_t*)malloc(r->cb_bytes);
   if (!r->images || !r->image_free || !r->fbos || !r->fbo_free || !r->stock || !r->jobs || !r->programs
         || !r->lend || !r->convert || !r->scratch || !r->worker_scratch || (!r->ctx1 && !r->cb_cpu))
      goto fail;
   for (i = D11_MAX_IMAGES - 1; i > 0; i--)
      r->image_free[r->n_image_free++] = i;
   for (i = D11_MAX_FBOS - 1; i > 0; i--)
      r->fbo_free[r->n_fbo_free++] = i;
   mpsc_stack_init(&r->job_free_returned);
   retro_atomic_int_init(&r->job_count, 0);
   for (i = 0; i < D11_MAX_JOBS; i++)
   {
      r->jobs[i].node.next = r->job_free;
      r->job_free = &r->jobs[i].node;
   }
   if (!spv_init(&r->spv) || !spv_init(&r->worker_spv))
      goto fail;

   r->n_frames = r->v2 ? d3d->get_sync_index_mask(d3d->handle) + 1 : 1;
   r->window_wait = 1;
   r->geo_pending = D11_NONE_PENDING;
   if (r->n_frames > D11_MAX_FRAMES)
      r->n_frames = D11_MAX_FRAMES;

   /* GL's defaults, which the plugins rely on until they set their own */
   r->sc[2] = r->sc[3] = 32767;
   r->vp[2] = r->vp[3] = 1.f;
   r->depth_write_on = 1;
   forget_bindings(r);

   r->geo = make_buffer(r, (UINT)r->geo_bytes, D3D11_BIND_VERTEX_BUFFER | D3D11_BIND_INDEX_BUFFER, 1, NULL);
   if (r->ctx1)
      r->cb = make_buffer(r, (UINT)r->cb_bytes, D3D11_BIND_CONSTANT_BUFFER, 1, NULL);
   else
   {
      r->cb_push = make_buffer(r, D11_PUSH_BYTES, D3D11_BIND_CONSTANT_BUFFER, 1, NULL);
      r->cb_values = make_buffer(r, D11_VALUES_BYTES, D3D11_BIND_CONSTANT_BUFFER, 1, NULL);
   }
   {
      static const float flips[2][4] = { { 1.f, 0.f, 0.f, 0.f }, { -1.f, 0.f, 0.f, 0.f } };
      r->flip[0] = make_buffer(r, 16, D3D11_BIND_CONSTANT_BUFFER, 0, flips[0]);
      r->flip[1] = make_buffer(r, 16, D3D11_BIND_CONSTANT_BUFFER, 0, flips[1]);
   }
   if (!r->geo || !r->flip[0] || !r->flip[1] || (r->ctx1 ? !r->cb : (!r->cb_push || !r->cb_values)))
      goto fail;

   memset(&sd, 0, sizeof(sd));
   sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
   sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
   sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
   sd.MaxLOD = 0.f;
   if (FAILED(ID3D11Device_CreateSamplerState(r->dev, &sd, &r->point_clamp)))
      goto fail;
   sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
   if (FAILED(ID3D11Device_CreateSamplerState(r->dev, &sd, &r->linear_clamp)))
      goto fail;
   {
      /* every sampler a texture of the cache can ask for */
      int f, s, t, lod;
      for (f = 0; f < 2; f++)
         for (s = 0; s < 3; s++)
            for (t = 0; t < 3; t++)
               for (lod = 0; lod < 2; lod++)
                  get_sampler(r, f, f, 0, s, t, lod ? 1000.f : 0.f, 0.f);
   }

   if (!create_shaders(r))
      goto fail;

   /* the first frame's context: dummies are cleared through it */
   frame_begin(r);
   r->dummy_color = make_dummy(r, VKR_FMT_RGBA8, 1);
   r->dummy_uint = make_dummy(r, VKR_FMT_R32UI, 1);
   r->dummy_depth = make_dummy(r, VKR_FMT_R32F, 1);
   r->dummy_storage = make_dummy(r, VKR_FMT_R32F, 1);
   r->dummy_ms = r->cfg.msaa ? make_dummy(r, VKR_FMT_RGBA8, (unsigned)r->cfg.msaa) : 0;

   {
      /* the state objects the plugins' blend modes ask for, made now */
      static const unsigned char pairs[22][2] = {
         { VKR_BLEND_ONE, VKR_BLEND_ZERO }, { VKR_BLEND_ONE, VKR_BLEND_ONE },
         { VKR_BLEND_ONE, VKR_BLEND_SRC_ALPHA }, { VKR_BLEND_ONE, VKR_BLEND_INV_SRC_ALPHA },
         { VKR_BLEND_ONE, VKR_BLEND_DST_ALPHA }, { VKR_BLEND_ONE, VKR_BLEND_CONST_ALPHA },
         { VKR_BLEND_ONE, VKR_BLEND_INV_CONST_ALPHA }, { VKR_BLEND_DST_ALPHA, VKR_BLEND_ZERO },
         { VKR_BLEND_DST_ALPHA, VKR_BLEND_ONE }, { VKR_BLEND_DST_ALPHA, VKR_BLEND_SRC_ALPHA },
         { VKR_BLEND_DST_ALPHA, VKR_BLEND_INV_SRC_ALPHA }, { VKR_BLEND_DST_ALPHA, VKR_BLEND_DST_ALPHA },
         { VKR_BLEND_DST_ALPHA, VKR_BLEND_CONST_ALPHA }, { VKR_BLEND_DST_ALPHA, VKR_BLEND_INV_CONST_ALPHA },
         { VKR_BLEND_ZERO, VKR_BLEND_ONE }, { VKR_BLEND_ZERO, VKR_BLEND_INV_SRC_ALPHA },
         { VKR_BLEND_SRC_ALPHA, VKR_BLEND_INV_SRC_ALPHA }, { VKR_BLEND_SRC_ALPHA, VKR_BLEND_ONE },
         { VKR_BLEND_SRC_ALPHA, VKR_BLEND_DST_ALPHA }, { VKR_BLEND_INV_SRC_ALPHA, VKR_BLEND_SRC_ALPHA },
         { VKR_BLEND_ZERO, VKR_BLEND_SRC_ALPHA }, { VKR_BLEND_ZERO, VKR_BLEND_CONST_ALPHA }
      };
      int p, t, w, c;
      blend_state(r, 0, 0, 0, 0, 0, 0, 0);
      for (p = 0; p < 22; p++)
         blend_state(r, 1, pairs[p][0], pairs[p][1], pairs[p][0], pairs[p][1], 0, 0);
      for (t = 0; t < 2; t++)
         for (w = 0; w < 2; w++)
            for (c = 0; c < 3; c++)
               depth_state(r, t, w, c);
      for (c = 0; c < 4; c++)
         for (t = 0; t < 2; t++)
            raster_state(r, c, t, 0, 0.f, 0.f);
   }

   r->worker = rdp_worker_new(NULL, shader_work, r, 0);
   if (!r->worker)
      goto fail;
   end_turn(r);
   d11_current = r;
   return r;

fail:
   vkr_destroy(r);
   return NULL;
}

void vkr_destroy(vkr_renderer *r)
{
   unsigned i;
   int k;
   if (!r)
      return;
   rdp_worker_free(r->worker);
   if (d11_current == r)
      d11_current = NULL;
   /* nothing of the renderer's stays bound in the frontend's context, nor
    * handed over; the device may be going, so no frame is waited for */
   r->window_wait = 0;
   if (!r->f)
      r->f = &r->frames[0];
   frame_begin(r);
   unmap_rings(r);
   ID3D11DeviceContext_ClearState(r->ctx);
   if (r->v2)
      r->d3d->set_texture(r->d3d->handle, NULL);
   end_turn(r);
   if (r->programs)
      for (i = 0; i < r->n_programs; i++)
         if (r->programs[i].r)
         {
            vkr_program *p = &r->programs[i];
            if (p->ps && !p->is_special)
               release(p->ps);
            if (p->owns_vs)
            {
               release(p->client_vs);
               release(p->client_layout);
            }
         }
   if (r->images)
      for (i = 0; i < D11_MAX_IMAGES; i++)
         image_views_release(&r->images[i]);
   if (r->stock)
      for (i = 0; i < r->n_stock; i++)
      {
         release(r->stock[i].srv);
         release(r->stock[i].rtv);
         release(r->stock[i].dsv);
         release(r->stock[i].dsv_ro);
         release(r->stock[i].uav);
         release(r->stock[i].tex);
      }
   for (i = 0; i < D11_MAX_FRAMES; i++)
   {
      release(r->frames[i].win_rtv);
      release(r->frames[i].win_srv);
      release(r->frames[i].win);
   }
   for (k = 0; k < VKR_VS_COUNT; k++)
      release(r->vs[k]);
   for (k = 0; k < VKR_FS_COUNT; k++)
      release(r->special_ps[k]);
   for (k = 0; k < DXQ_COUNT; k++)
      release(r->quad_ps[k]);
   release(r->quad_vs);
   release(r->generic_ps);
   release(r->layout_tri);
   release(r->layout_rect);
   release(r->layout_quad);
   for (i = 0; i < D11_SAMPLER_SLOTS; i++)
      release(r->sampler_slot[i]);
   for (i = 0; i < r->n_samplers; i++)
      release(r->samplers[i].s);
   for (i = 0; i < r->n_blends; i++)
      release(r->blends[i].s);
   for (i = 0; i < r->n_rasters; i++)
      release(r->rasters[i].s);
   for (i = 0; i < 16; i++)
      release(r->depths[i]);
   release(r->point_clamp);
   release(r->linear_clamp);
   release(r->geo);
   release(r->cb);
   release(r->cb_push);
   release(r->cb_values);
   release(r->flip[0]);
   release(r->flip[1]);
   release(r->ctx1);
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
   free(r->programs);
   free(r->lend);
   free(r->convert);
   free(r->cb_cpu);
   free(r);
}

/* D3D11 has no pipeline cache to hand back: the driver keeps its own */
void *vkr_destroy_taking_cache(vkr_renderer *r, size_t *size, int *changed)
{
   *size = 0;
   *changed = 0;
   vkr_destroy(r);
   return NULL;
}

#endif
