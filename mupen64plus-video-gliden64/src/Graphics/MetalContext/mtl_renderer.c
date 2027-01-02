/* The vkr_* renderer on the frontend's Metal device and queue. C89.
 *
 * Metal has no C interface: this sends its objects their messages through
 * the Objective-C runtime, and links to that alone. There is no Metal
 * source: the shaders are the Vulkan backend's SPIR-V, made AIR in a
 * .metallib by spv_air.c, so GLideN64, Glide64, Rice and glN64 draw the same
 * here as they do there.
 *
 * A draw never waits for a pipeline state. Metal has one for every blend
 * and colour mask a shader draws with (depth, culling, clamping and bias
 * are the encoder's), so they are keyed and built as dx12_renderer.c builds
 * D3D12's: a combiner's own on a worker thread while the generic shader's
 * draws in its place; the generic and special shaders', and the renderer's
 * own rects', at creation, for every state there is (vkr_states.h) and every
 * one an earlier session drew with (the cache handed back at the end lists
 * them; the system keeps what it compiled): no draw is left out.
 *
 * What the CPU writes for the GPU - vertices, indices, uniforms, texels -
 * is written once, in its final form, into chunks of shared memory the GPU
 * reads it from. A chunk is written again once the command buffer that read
 * it last has completed, which is asked and never waited for: where every
 * chunk is still being read one more is made, and kept.
 *
 * What is recorded goes into two command buffers, committed together: one
 * of copies into textures the frame has not used yet, which runs ahead, so
 * that a texture loaded mid-frame does not end the pass being drawn, and one
 * of passes. Command buffers keep what they use, so what is let go is
 * released at once, and Metal orders who writes a texture and who reads it,
 * so nothing here fences. A clear waits for the pass that draws into its
 * texture and is that pass's load action.
 *
 * The one wait is a readback the caller says it needs now.
 *
 * Offscreen targets keep the Vulkan backend's layout (GL's: row 0 is the
 * bottom of the picture); the window is top-down. The shaders negate y and
 * multiply it by a constant that is 1 for offscreen targets and -1 for the
 * window. */

#ifdef HAVE_VKR_METAL

#include <stddef.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#include <TargetConditionals.h>
#include <objc/message.h>
#include <objc/runtime.h>

#include <boolean.h>
#include <libretro.h>
#include <libretro_metal.h>
#include <retro_atomic.h>
#include <queues/mpsc_stack.h>
#include <rdp_worker.h>

#define VKR_NAME(n) vkr_mtl_##n
#include "../D3DContext/vkr_names.h"
#include "../D3DContext/vkr_backend.h"
#include "../D3DContext/dx_quads.h"
#include "../VulkanContext/vkr_states.h"
#include "mtl_renderer.h"
#include "spv_air.h"

/* Of libdispatch. Its header has this only where the compiler has blocks.
 * Without a destructor the data is copied. */
extern id dispatch_data_create(const void *buffer, size_t size, void *queue, void *destructor);

/* the frontend's log (libretro.c); NULL where it has none */
extern retro_log_printf_t log_cb;

typedef unsigned long mtr_uint;   /* NSUInteger */

/* From Metal's headers */
#define MTR_FORMAT_R8            10
#define MTR_FORMAT_R16UI         23
#define MTR_FORMAT_R16F          25
#define MTR_FORMAT_B5G6R5        40
#define MTR_FORMAT_A1BGR5        41
#define MTR_FORMAT_ABGR4         42
#define MTR_FORMAT_BGR5A1        43
#define MTR_FORMAT_R32UI         53
#define MTR_FORMAT_R32F          55
#define MTR_FORMAT_RGBA8         70
#define MTR_FORMAT_BGRA8         80
#define MTR_FORMAT_DEPTH32       252
#define MTR_FORMAT_R32F          55
#define MTR_STORAGE_SHARED       0
#define MTR_STORAGE_PRIVATE      2
#define MTR_STORAGE_MEMORYLESS   3
#define MTR_RESOURCE_STORAGE(m)  ((mtr_uint)(m) << 4)
#define MTR_USAGE_SHADER_READ    1
#define MTR_USAGE_RENDER_TARGET  4
#define MTR_TEXTURE_2D_MS        4
#define MTR_VERTEX_UINT          36
#define MTR_VERTEX_INT           32
#define MTR_VERTEX_UCHAR4        3
#define MTR_VERTEX_UCHAR4_NORM   9
#define MTR_VERTEX_CHAR4_NORM    12
#define MTR_VERTEX_FLOAT         28
#define MTR_VERTEX_BGRA_NORM     42
#define MTR_FILTER_NEAREST       0
#define MTR_FILTER_LINEAR        1
#define MTR_MIP_NONE             0
#define MTR_PRIMITIVE_LINE       1
#define MTR_PRIMITIVE_TRIANGLE   3
#define MTR_PRIMITIVE_STRIP      4
#define MTR_INDEX_UINT16         0
#define MTR_LOAD                 1
#define MTR_LOAD_CLEAR           2
#define MTR_STORE_NOT            0
#define MTR_STORE                1
#define MTR_WINDING_CCW          1
#define MTR_MASK_ALPHA           1
#define MTR_MASK_RGB             14
#define MTR_STATUS_COMPLETED     4
#define MTR_FAMILY_APPLE1        1001L
#define MTR_FAMILY_APPLE3        1003L

typedef struct { mtr_uint width, height, depth; } mtr_size;
typedef struct { mtr_uint x, y, z; } mtr_origin;
typedef struct { mtr_uint x, y, width, height; } mtr_rect;
typedef struct { double red, green, blue, alpha; } mtr_color;
typedef struct { double x, y, width, height, znear, zfar; } mtr_viewport;

/* ---- capacity: fixed at creation ---- */
#define MTR_MAX_IMAGES     8192
#define MTR_MAX_FBOS       4096
#define MTR_MAX_STOCK      1024
#define MTR_MAX_PROGRAMS   4096
#define MTR_MAX_JOBS       512
#define MTR_MAX_PIPELINES  (1 << 14)
#define MTR_MAX_FRAMES     16
#define MTR_MAX_FLIGHTS    64
#define MTR_MAX_CHUNKS     64
#define MTR_MAX_ANISO      64
#define MTR_GEO_BYTES      (4u * 1024 * 1024)   /* a chunk, and how many at load */
#define MTR_GEO_CHUNKS     6
#define MTR_CB_BYTES       (1u * 1024 * 1024)
#define MTR_CB_CHUNKS      6
#define MTR_UP_BYTES       (8u * 1024 * 1024)
#define MTR_UP_CHUNKS      4
#define MTR_CB_ALIGN       256u
#define MTR_VALUES_BYTES   (((unsigned)sizeof(CombinerValues) + 255u) & ~255u)
#define MTR_PUSH_BYTES     256u

#define MTR_UNITS     (VKR_BIND_DEPTH_Z - VKR_BIND_TEX0)

/* a render target's kind, in a pipeline's key. One of three colours is one
 * of four whose alpha is one and stays that. */
enum { MTR_RT_NONE = 0, MTR_RT_RGBA8, MTR_RT_R8, MTR_RT_RGB8, MTR_RT_COUNT };

typedef struct mtr_tex
{
   id       obj;
   uint16_t w, h;
   uint8_t  samples, levels, is_depth, target;
   uint8_t  no_memory;   /* a pass's alone: zeroes as it begins, gone at its end */
   uint8_t  to_clear;    /* cleared, once something looks at it, to: */
   float    clear[4];
   int      fmt;
   uint32_t used;        /* the submission whose passes used it last */
   uint32_t written;     /* a depth image: changes with what is in it */
} mtr_tex;

typedef struct mtr_image
{
   mtr_tex  t;
   uint16_t sampler;
   uint8_t  live, attached;
   int      mag, min, mip, wrap_s, wrap_t;
   float    max_lod, aniso;
   /* of a depth image read by the draws that test against it: a copy, and
    * what was in the image when it was made */
   mtr_tex  copy;
   uint32_t copied;
} mtr_image;

typedef struct mtr_fbo
{
   unsigned color, depth;
   uint8_t  live;
} mtr_fbo;

typedef struct mtr_chunk
{
   id       buf;
   uint8_t *map;
   uint32_t serial;      /* the submission that reads it last */
   uint8_t  held;        /* lent out of this frame: not before the next */
} mtr_chunk;

typedef struct mtr_pool
{
   mtr_chunk chunks[MTR_MAX_CHUNKS];
   unsigned  n, now;
   size_t    bytes, at;
} mtr_pool;

/* a place in a pool */
typedef struct mtr_place
{
   mtr_chunk *c;
   size_t     offset;
} mtr_place;

typedef struct mtr_flight
{
   id       cmd;
   uint32_t serial;
} mtr_flight;

enum { MTR_PS_EMPTY = 0, MTR_PS_PENDING, MTR_PS_READY, MTR_PS_FAILED };

typedef struct mtr_pipe
{
   uint32_t key, prog, used;
   id       pso;
   retro_atomic_int_t status;
} mtr_pipe;

struct vkr_program
{
   vkr_renderer *r;
   uint32_t id;
   vkr_combiner_desc desc;
   int  rect;
   int  vs_kind, fs_kind;
   int  is_special;
   int  is_client;
   id   client_vs;           /* a client's own function, or its fallback's */
   int  owns_vs;
   vkr_client_layout layout;
   vkr_client_writer write_fs;
   int  client_key[VKR_CLIENT_KEY];
   vkr_program *fallback;
   float special[4];
   /* made by the worker with the program's first pipeline, read by it only */
   id   fs;
   int  fs_failed;
   /* the values this submission: where, and a copy to compare */
   CombinerValues last;
   size_t   last_bytes;
   mtr_place slot;
   uint32_t slot_serial;
   int      has_slot;
   int      in_pool;
};

typedef struct mtr_job
{
   mpsc_stack_node_t node;   /* first */
   mtr_pipe    *entry;
   vkr_program *program; /* NULL: the fixed functions below */
   id           vs, fs;
   uint32_t     key;
} mtr_job;

struct vkr_readback
{
   uint8_t  backend;         /* first: vkr_dispatch.c reads it */
   id       buf;
   uint8_t *map;
   size_t   bytes;
   uint32_t serial;
   int      pending;
};

/* The N64 depth compare's two images, colours 1 and 2 of every pass a frame
 * buffer or the window is drawn into with it: not there; there, and not
 * written; written */
enum { MTR_IMAGES_NONE = 0, MTR_IMAGES_KEPT, MTR_IMAGES_WRITTEN };

/* what a pipeline state is built from, packed into its key */
typedef struct mtr_state
{
   unsigned blend, src, dst, src_a, dst_a;
   unsigned no_rgb, no_alpha;
   unsigned shape;       /* 0 triangles' or a client's vertices, 1 rects' */
   unsigned rt, depth, ms;
   unsigned images;      /* MTR_IMAGES_* */
} mtr_state;

struct vkr_renderer
{
   uint8_t backend;          /* first: vkr_dispatch.c reads it */
   const struct retro_hw_render_interface_metal *metal;
   id  dev, queue;
   vkr_shader_config cfg;
   vkr_caps caps;
   int packed16;             /* the 16-bit formats: Apple's GPUs have them */
   int force_generic, strict, wait_fixed;

   /* commands: retained while they are recorded */
   id  cmd, enc;             /* passes, and the one open */
   id  copies, blit;         /* copies ahead of them */
   uint32_t serial;          /* of what is recorded now */
   uint32_t done;            /* and the last that has completed */
   mtr_flight flights[MTR_MAX_FLIGHTS];
   unsigned flight_head, flight_tail;
   int gave_up;              /* the GPU, on one of them: said once */

   mtr_pool geo, cb, up;
   unsigned grown;
   id  flip;                 /* two rows: offscreen, window */

   /* shaders */
   void *scratch;            /* the translator's, this thread's */
   void *worker_scratch;     /* the worker's */
   spv_module spv, worker_spv;
   air_blob blob, worker_blob;
   id  vs[VKR_VS_COUNT];
   id  generic_fs;
   id  special_fs[VKR_FS_COUNT];
   id  quad_vs, quad_fs[DXQ_COUNT];
   id  quad_pso[DXQ_COUNT][MTR_RT_COUNT][2][2][4];
   id  depth_state[4][2];    /* always, less or equal, less; writing */

   /* objects */
   mtr_image *images;
   uint32_t  *image_free;
   unsigned   n_image_free;
   mtr_fbo   *fbos;
   uint32_t  *fbo_free;
   unsigned   n_fbo_free;
   mtr_tex   *stock;
   unsigned   n_stock;
   vkr_shape_made_t shape_made;
   void *shape_made_ctx;
   id  samplers[256 + MTR_MAX_ANISO];
   struct { uint32_t key; float aniso; } aniso[MTR_MAX_ANISO];
   unsigned n_aniso;
   unsigned dummy_color, dummy_ms, dummy_uint, dummy_depth;
   mtr_tex  no_images[2];    /* in the depth images' place where none are bound */
   uint32_t writes;          /* numbers what is written into depth images */

   /* frames */
   mtr_tex   frames[MTR_MAX_FRAMES];
   unsigned  n_frames;
   mtr_tex  *f;
   int       window_wait;    /* a frame was handed over: wait for the next index */
   unsigned  window_w, window_h, presented_w, presented_h;

   /* the worker */
   rdp_worker_t *worker;
   mtr_job *jobs;
   mpsc_stack_t job_free_returned;
   mpsc_stack_node_t *job_free;
   retro_atomic_int_t job_count;
   mtr_pipe *pipes;
   vkr_program *programs;
   unsigned n_programs;
   uint32_t next_program;
   unsigned states_lent;

   /* state, as vk_renderer.c keeps it */
   int enable[5];
   int depth_clamp, clip;
   int depth_write_on, cull_mode, depth_cmp;
   int blend_src, blend_dst, blend_src_a, blend_dst_a;
   int no_rgb, no_alpha;
   float vp[4];              /* x y w h, GL's */
   int   sc[4];              /* x y w h, GL's */
   float blend_color[4];
   float bias_factor, bias_units;
   unsigned bound[VKR_BIND_COUNT];
   unsigned read_fbo, draw_fbo;
   vkr_program *current;
   mtr_place values;
   int depth_ro;
   float jitter[2];

   /* the pass that is open */
   const mtr_tex *pass_color, *pass_depth, *pass_images[2];
   id  pass_color_obj, pass_depth_obj, pass_images_obj[2];
   unsigned pass_w, pass_h;

   /* what its encoder has: set again when it changed or the pass is new */
   int dirty_vp, vp_empty;
   id  set_pso, set_depth;
   id  set_tex[MTR_UNITS], set_smp[MTR_UNITS];
   int set_cull, set_clamp;
   float set_blend_color[4];
   int   set_blend_color_valid;
   float set_bias[2];
   int   set_flip;
   mtr_place set_vb, set_values, set_push;
   vkr_push push;            /* what the push block has, as last written */
   mtr_place push_at;
   uint32_t push_serial;
   mtr_place vb, ib, open;
   size_t open_end;
   int open_valid;

   struct
   {
      SEL set_pipeline, set_depth, set_viewport, set_scissor, set_cull, set_clip, set_bias, set_blend_color;
      SEL vertex_buffer, vertex_offset, fragment_buffer, fragment_offset, fragment_texture, fragment_sampler;
      SEL draw, draw_indexed, status;
   } sel;
   int has_clip_mode;
};

/* ---- messages, by what they take and return ---- */

/* objc_msgSend() goes on to the method with the arguments as they are: it
 * has to be called as what the method is, never as what it is declared. */
static void (*mtr_message)(void) = (void (*)(void))objc_msgSend;
#define MTR_SEND(ret, params) ((ret (*) params)mtr_message)
#define MTR_SEL(name) sel_registerName(name)

static id mtr_send(id object, const char *name) { return MTR_SEND(id, (id, SEL))(object, MTR_SEL(name)); }
static id mtr_send_id(id object, const char *name, id v) { return MTR_SEND(id, (id, SEL, id))(object, MTR_SEL(name), v); }
static id mtr_send_uint(id object, const char *name, mtr_uint v)
{
   return MTR_SEND(id, (id, SEL, mtr_uint))(object, MTR_SEL(name), v);
}
static void mtr_set_uint(id object, const char *name, mtr_uint v)
{
   MTR_SEND(void, (id, SEL, mtr_uint))(object, MTR_SEL(name), v);
}
static void mtr_set_bool(id object, const char *name, int v)
{
   MTR_SEND(void, (id, SEL, BOOL))(object, MTR_SEL(name), v ? 1 : 0);
}
static void mtr_set_id(id object, const char *name, id v)
{
   MTR_SEND(void, (id, SEL, id))(object, MTR_SEL(name), v);
}
static int mtr_responds(id object, const char *name)
{
   return object && MTR_SEND(BOOL, (id, SEL, SEL))(object, MTR_SEL("respondsToSelector:"), MTR_SEL(name)) != 0;
}

/* the caller's to release */
static id mtr_make(const char *name) { return mtr_send((id)objc_getClass(name), "new"); }
static id mtr_retain(id object) { return object ? mtr_send(object, "retain") : NULL; }
static void mtr_release(id object)
{
   if (object)
      mtr_send(object, "release");
}
#define RELEASE(p) do { mtr_release(p); (p) = NULL; } while (0)

/* What Metal hands out without a reference goes with this: every part of
 * the renderer that can meet such an object has one round it. */
static id mtr_pool_new(void) { return mtr_make("NSAutoreleasePool"); }
static void mtr_pool_drain(id pool) { mtr_send(pool, "drain"); }

static void log_error(const char *what, id error)
{
   id text = error ? mtr_send(error, "localizedDescription") : NULL;
   if (log_cb)
      log_cb(RETRO_LOG_ERROR, "Metal: %s: %s\n", what, text ? (const char*)mtr_send(text, "UTF8String") : "no reason given");
}

/* ---- formats ---- */

static mtr_uint pixel_format(const vkr_renderer *r, int fmt)
{
   switch (fmt)
   {
      case VKR_FMT_R8:       return MTR_FORMAT_R8;
      case VKR_FMT_R16F:     return MTR_FORMAT_R16F;
      case VKR_FMT_R32F:     return MTR_FORMAT_R32F;
      case VKR_FMT_R32UI:    return MTR_FORMAT_R32UI;
      case VKR_FMT_R16UI:    return MTR_FORMAT_R16UI;
      case VKR_FMT_DEPTH:    return MTR_FORMAT_DEPTH32;
      case VKR_FMT_BGRA8:    return MTR_FORMAT_BGRA8;
      case VKR_FMT_RGB565:   return r->packed16 ? MTR_FORMAT_B5G6R5 : MTR_FORMAT_RGBA8;
      case VKR_FMT_RGB5A1:   return r->packed16 ? MTR_FORMAT_A1BGR5 : MTR_FORMAT_RGBA8;
      case VKR_FMT_ARGB1555: return r->packed16 ? MTR_FORMAT_BGR5A1 : MTR_FORMAT_RGBA8;
      case VKR_FMT_RGBA4:
      case VKR_FMT_ARGB4444: return r->packed16 ? MTR_FORMAT_ABGR4 : MTR_FORMAT_RGBA8;
      default: break;
   }
   return MTR_FORMAT_RGBA8;
}

/* bytes a texel takes as the caller gives it */
static unsigned given_bytes(int fmt)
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

/* and as the texture has it */
static unsigned stored_bytes(const vkr_renderer *r, int fmt)
{
   switch (pixel_format(r, fmt))
   {
      case MTR_FORMAT_R8: return 1;
      case MTR_FORMAT_R16F: case MTR_FORMAT_R16UI: case MTR_FORMAT_B5G6R5: case MTR_FORMAT_A1BGR5:
      case MTR_FORMAT_BGR5A1: case MTR_FORMAT_ABGR4: return 2;
      default: break;
   }
   return 4;
}

static int needs_convert(const vkr_renderer *r, int fmt)
{
   return fmt == VKR_FMT_RGB8 || given_bytes(fmt) != stored_bytes(r, fmt) || fmt == VKR_FMT_ARGB4444;
}

static void put_rgba(uint8_t *dst, unsigned red, unsigned green, unsigned blue, unsigned alpha)
{
   dst[0] = (uint8_t)red;
   dst[1] = (uint8_t)green;
   dst[2] = (uint8_t)blue;
   dst[3] = (uint8_t)alpha;
}

#define MTR_WIDE5(v) (((v) & 31u) << 3 | ((v) & 31u) >> 2)
#define MTR_WIDE6(v) (((v) & 63u) << 2 | ((v) & 63u) >> 4)
#define MTR_WIDE4(v) (((v) & 15u) * 17u)

/* What Vulkan's views read differently is written as it is read, and a
 * format this GPU has not as four bytes: @n texels, none narrowed. @dst may
 * be @src where the sizes are the same. */
static void convert_texels(const vkr_renderer *r, int fmt, const uint8_t *src, uint8_t *dst, size_t n)
{
   size_t i;
   if (fmt == VKR_FMT_RGB8)
   {
      for (i = 0; i < n; i++)
         put_rgba(dst + i * 4, src[i * 4], src[i * 4 + 1], src[i * 4 + 2], 0xff);
      return;
   }
   if (fmt == VKR_FMT_L8 || fmt == VKR_FMT_I8)
   {
      for (i = 0; i < n; i++)
         put_rgba(dst + i * 4, src[i], src[i], src[i], fmt == VKR_FMT_I8 ? src[i] : 0xffu);
      return;
   }
   if (fmt == VKR_FMT_LA8)
   {
      for (i = 0; i < n; i++)
         put_rgba(dst + i * 4, src[i * 2], src[i * 2], src[i * 2], src[i * 2 + 1]);
      return;
   }
   for (i = 0; i < n; i++)
   {
      uint16_t t;
      memcpy(&t, src + i * 2, 2);
      if (r->packed16)
      {
         /* A R G B from the top nibble down, as R G B A */
         t = (uint16_t)(t << 4 | t >> 12);
         memcpy(dst + i * 2, &t, 2);
         continue;
      }
      switch (fmt)
      {
         case VKR_FMT_RGB565:
            put_rgba(dst + i * 4, MTR_WIDE5(t >> 11), MTR_WIDE6(t >> 5), MTR_WIDE5(t), 0xff);
            break;
         case VKR_FMT_RGB5A1:
            put_rgba(dst + i * 4, MTR_WIDE5(t >> 11), MTR_WIDE5(t >> 6), MTR_WIDE5(t >> 1), (t & 1u) * 255u);
            break;
         case VKR_FMT_ARGB1555:
            put_rgba(dst + i * 4, MTR_WIDE5(t >> 10), MTR_WIDE5(t >> 5), MTR_WIDE5(t), (unsigned)(t >> 15) * 255u);
            break;
         case VKR_FMT_RGBA4:
            put_rgba(dst + i * 4, MTR_WIDE4(t >> 12), MTR_WIDE4(t >> 8), MTR_WIDE4(t >> 4), MTR_WIDE4(t));
            break;
         default: /* ARGB4444 */
            put_rgba(dst + i * 4, MTR_WIDE4(t >> 8), MTR_WIDE4(t >> 4), MTR_WIDE4(t), MTR_WIDE4(t >> 12));
            break;
      }
   }
}

static unsigned rt_kind(int fmt)
{
   switch (fmt)
   {
      case VKR_FMT_RGBA8: return MTR_RT_RGBA8;
      case VKR_FMT_RGB8:  return MTR_RT_RGB8;
      case VKR_FMT_R8:    return MTR_RT_R8;
      default: break;
   }
   return MTR_RT_NONE;
}

/* ---- commands ---- */

/* What has completed, asked. */
static void poll_done(vkr_renderer *r)
{
   while (r->flight_tail != r->flight_head)
   {
      mtr_flight *f = &r->flights[r->flight_tail % MTR_MAX_FLIGHTS];
      const mtr_uint status = MTR_SEND(mtr_uint, (id, SEL))(f->cmd, r->sel.status);
      if (status < MTR_STATUS_COMPLETED)
         return;
      /* (the first alone: the system ignores what comes after it) */
      if (status > MTR_STATUS_COMPLETED && !r->gave_up)
      {
         r->gave_up = 1;
         log_error("the GPU gave up on a command buffer", mtr_send(f->cmd, "error"));
      }
      r->done = f->serial;
      RELEASE(f->cmd);
      r->flight_tail++;
   }
}

static id command_buffer(vkr_renderer *r)
{
   id pool = mtr_pool_new();
   id cmd  = mtr_retain(mtr_send(r->queue, "commandBuffer"));
   mtr_pool_drain(pool);
   return cmd;
}

static id passes(vkr_renderer *r)
{
   if (!r->cmd)
      r->cmd = command_buffer(r);
   return r->cmd;
}

static void end_encoder(id *enc)
{
   if (*enc)
      mtr_send(*enc, "endEncoding");
   RELEASE(*enc);
}

static void end_pass(vkr_renderer *r)
{
   end_encoder(&r->enc);
   r->pass_color = r->pass_depth = NULL;
}

static id blit_encoder(id cmd)
{
   id pool = mtr_pool_new();
   id enc  = mtr_retain(mtr_send(cmd, "blitCommandEncoder"));
   mtr_pool_drain(pool);
   return enc;
}

/* Everything recorded handed to the GPU. */
static void submit(vkr_renderer *r)
{
   id last;
   end_pass(r);
   end_encoder(&r->blit);
   last = r->cmd ? r->cmd : r->copies;
   if (!last)
      return;
   if (r->copies)
      mtr_send(r->copies, "commit");
   if (r->cmd)
   {
      mtr_send(r->cmd, "commit");
      RELEASE(r->copies);
   }
   if (r->flight_head - r->flight_tail >= MTR_MAX_FLIGHTS)
      poll_done(r);
   if (r->flight_head - r->flight_tail >= MTR_MAX_FLIGHTS)
      /* as many still run: the last of them is known by this one, which
       * completes after it */
      mtr_release(r->flights[--r->flight_head % MTR_MAX_FLIGHTS].cmd);
   r->flights[r->flight_head % MTR_MAX_FLIGHTS].cmd    = last;
   r->flights[r->flight_head % MTR_MAX_FLIGHTS].serial = r->serial;
   r->flight_head++;
   r->serial++;
   r->cmd = r->copies = NULL;
}

/* The renderer's turn: where a frame was handed over since, the frontend has
 * committed its uses of the window texture of the sync index the next one is
 * drawn into. */
static void frame_begin(vkr_renderer *r)
{
   unsigned idx;
   if (!r->window_wait)
      return;
   idx = r->metal->get_sync_index(r->metal->handle);
   r->metal->wait_sync_index(r->metal->handle);
   if (idx >= r->n_frames)
      idx = 0;
   r->f = &r->frames[idx];
   /* nothing of the frame it held before shows in the next */
   if (r->f->obj)
   {
      r->f->to_clear = 1;
      memset(r->f->clear, 0, sizeof(r->f->clear));
   }
   r->window_wait = 0;
   poll_done(r);
}

/* ---- memory the CPU writes ---- */

static id buffer_new(vkr_renderer *r, size_t bytes)
{
   return MTR_SEND(id, (id, SEL, mtr_uint, mtr_uint))(r->dev, MTR_SEL("newBufferWithLength:options:"),
         (mtr_uint)bytes, MTR_RESOURCE_STORAGE(MTR_STORAGE_SHARED));
}

static int chunk_add(vkr_renderer *r, mtr_pool *g)
{
   mtr_chunk *c = &g->chunks[g->n];
   if (g->n >= MTR_MAX_CHUNKS || !(c->buf = buffer_new(r, g->bytes)))
      return 0;
   c->map = (uint8_t*)mtr_send(c->buf, "contents");
   if (!c->map)
   {
      RELEASE(c->buf);
      return 0;
   }
   c->serial = 0;
   c->held   = 0;
   g->n++;
   return 1;
}

/* @bytes in a row at a multiple of @align; NULL if they cannot fit a chunk,
 * or there is no memory for one more */
static uint8_t *mtr_take(vkr_renderer *r, mtr_pool *g, size_t bytes, size_t align, mtr_place *at)
{
   mtr_chunk *c = &g->chunks[g->now];
   size_t from = (g->at + align - 1) / align * align;
   if (bytes > g->bytes)
      return NULL;
   if (from + bytes > g->bytes)
   {
      unsigned k, pick = 0;
      poll_done(r);
      for (k = 1; k < g->n; k++)
      {
         pick = (g->now + k) % g->n;
         if (!g->chunks[pick].held && g->chunks[pick].serial <= r->done)
            break;
      }
      if (k == g->n)
      {
         /* The GPU still reads all of them. Waiting for it, or leaving the
          * draw out, is not for the frame path: one more is made. */
         if (!chunk_add(r, g))
            return NULL;
         r->grown++;
         pick = g->n - 1;
      }
      g->now = pick;
      c    = &g->chunks[pick];
      from = 0;
   }
   c->serial = r->serial;
   g->at     = from + bytes;
   at->c      = c;
   at->offset = from;
   return c->map + from;
}

static uint8_t *geo_take(vkr_renderer *r, size_t bytes, mtr_place *at)
{
   uint8_t *p;
   frame_begin(r);
   p = mtr_take(r, &r->geo, bytes, 16, at);
   if (p)
      at->c->held = 1; /* until it is drawn, whatever is submitted before */
   return p;
}

static void mtr_let_go(mtr_pool *g)
{
   unsigned k;
   for (k = 0; k < g->n; k++)
      g->chunks[k].held = 0;
}

/* ---- textures ---- */

/* @target: something is drawn into it; 2: and nothing else done with it */
static id texture_new(vkr_renderer *r, int fmt, unsigned samples, unsigned w, unsigned h, unsigned levels, int target)
{
   id desc = mtr_make("MTLTextureDescriptor"), tex;
   if (samples > 1)
   {
      mtr_set_uint(desc, "setTextureType:", MTR_TEXTURE_2D_MS);
      mtr_set_uint(desc, "setSampleCount:", samples);
   }
   mtr_set_uint(desc, "setPixelFormat:", pixel_format(r, fmt));
   mtr_set_uint(desc, "setWidth:", w);
   mtr_set_uint(desc, "setHeight:", h);
   mtr_set_uint(desc, "setMipmapLevelCount:", levels);
   mtr_set_uint(desc, "setStorageMode:", target == 2 ? MTR_STORAGE_MEMORYLESS : MTR_STORAGE_PRIVATE);
   mtr_set_uint(desc, "setUsage:", (target == 2 ? 0 : MTR_USAGE_SHADER_READ) | (target ? MTR_USAGE_RENDER_TARGET : 0));
   tex = mtr_send_id(r->dev, "newTextureWithDescriptor:", desc);
   mtr_release(desc);
   return tex;
}

/* what an image has before anything is written: zeroes */
static void tex_zero(mtr_tex *t)
{
   if (!t->target)
      return;
   t->to_clear = 1;
   t->clear[0] = t->clear[1] = t->clear[2] = 0.f;
   t->clear[3] = t->fmt == VKR_FMT_RGB8 ? 1.f : 0.f;
}

static int tex_make(vkr_renderer *r, mtr_tex *t, int fmt, unsigned samples, unsigned w, unsigned h, unsigned levels)
{
   memset(t, 0, sizeof(*t));
   if (!samples)
      samples = 1;
   t->is_depth = fmt == VKR_FMT_DEPTH;
   t->target   = t->is_depth || rt_kind(fmt) != MTR_RT_NONE || (fmt == VKR_FMT_R32F && r->cfg.n64_depth_compare);
   if (!w || !h || !(t->obj = texture_new(r, fmt, samples, w, h, levels, t->target)))
      return 0;
   t->w       = (uint16_t)w;
   t->h       = (uint16_t)h;
   t->samples = (uint8_t)samples;
   t->levels  = (uint8_t)levels;
   t->fmt     = fmt;
   t->written = ++r->writes;
   tex_zero(t);
   return 1;
}

/* (the command buffers that use it keep it) */
static void tex_free(mtr_tex *t)
{
   mtr_release(t->obj);
   memset(t, 0, sizeof(*t));
}

static int small_shape(int fmt, unsigned samples, unsigned w, unsigned h)
{
   return samples <= 1 && fmt != VKR_FMT_DEPTH && w * h <= 64u * 64u;
}

/* An image let go of: kept for the next texture of its shape where there
 * is room */
static void image_let_go(vkr_renderer *r, mtr_tex *t)
{
   if (t->obj && t->levels == 1 && r->n_stock < MTR_MAX_STOCK)
   {
      r->stock[r->n_stock++] = *t;
      memset(t, 0, sizeof(*t));
      return;
   }
   tex_free(t);
}

static int image_create(vkr_renderer *r, mtr_tex *t, int fmt, unsigned samples, unsigned w, unsigned h, unsigned levels)
{
   unsigned k, found = r->n_stock;
   if (!samples)
      samples = 1;
   /* one the passes recorded do not use, where there is one: it is filled
    * ahead of them, not between two */
   for (k = 0; k < r->n_stock; k++)
   {
      const mtr_tex *s = &r->stock[k];
      if (s->fmt != fmt || s->w != w || s->h != h || s->levels != levels || s->samples != samples)
         continue;
      found = k;
      if (s->used != r->serial)
         break;
   }
   if (found < r->n_stock)
   {
      *t = r->stock[found];
      r->stock[found] = r->stock[--r->n_stock];
      t->written = ++r->writes;
      tex_zero(t);
      return 1;
   }
   if (r->shape_made && levels == 1 && small_shape(fmt, samples, w, h))
      r->shape_made(r->shape_made_ctx, fmt, samples, w, h);
   return tex_make(r, t, fmt, samples, w, h, levels);
}

/* ---- passes ---- */

static void mtr_attach(id a, mtr_tex *t)
{
   mtr_set_id(a, "setTexture:", t->obj);
   mtr_set_uint(a, "setLoadAction:", t->to_clear || t->no_memory ? MTR_LOAD_CLEAR : MTR_LOAD);
   mtr_set_uint(a, "setStoreAction:", t->no_memory ? MTR_STORE_NOT : MTR_STORE);
   if (t->to_clear && t->is_depth)
      MTR_SEND(void, (id, SEL, double))(a, MTR_SEL("setClearDepth:"), t->clear[0]);
   else if (t->to_clear || t->no_memory)
   {
      mtr_color c;
      c.red   = t->clear[0];
      c.green = t->clear[1];
      c.blue  = t->clear[2];
      c.alpha = t->clear[3];
      MTR_SEND(void, (id, SEL, mtr_color))(a, MTR_SEL("setClearColor:"), c);
   }
   t->to_clear = 0;
}

/* @images: the two depth images, or NULL */
static id pass_encoder(vkr_renderer *r, id cmd, mtr_tex *color, mtr_tex *depth, mtr_tex *const *images)
{
   id pool = mtr_pool_new(), enc;
   id desc = mtr_send((id)objc_getClass("MTLRenderPassDescriptor"), "renderPassDescriptor");
   unsigned k;
   (void)r;
   if (color)
      mtr_attach(mtr_send_uint(mtr_send(desc, "colorAttachments"), "objectAtIndexedSubscript:", 0), color);
   for (k = 0; images && k < 2; k++)
      mtr_attach(mtr_send_uint(mtr_send(desc, "colorAttachments"), "objectAtIndexedSubscript:", k + 1), images[k]);
   if (depth)
      mtr_attach(mtr_send(desc, "depthAttachment"), depth);
   enc = mtr_retain(mtr_send_id(cmd, "renderCommandEncoderWithDescriptor:", desc));
   mtr_pool_drain(pool);
   return enc;
}

/* A clear asked for of a texture something is about to read, or a part of
 * which is about to be written: done, by a pass of its own. @ahead: among the
 * copies. */
static void mtr_settle(vkr_renderer *r, mtr_tex *t, int ahead)
{
   id enc;
   if (!t->to_clear || !t->obj)
      return;
   if (ahead)
      end_encoder(&r->blit);
   else
   {
      end_pass(r);
      passes(r);
      t->used = r->serial;
   }
   enc = pass_encoder(r, ahead ? r->copies : r->cmd, t->is_depth ? NULL : t, t->is_depth ? t : NULL, NULL);
   end_encoder(&enc);
}

/* An encoder for a copy into @t, or from it: among the copies ahead of the
 * passes where none of those has used it, else between them (@after: always
 * there). What was asked of it before is done first, but for a clear that
 * @whole says is written over. End it with copy_end. */
static id copy_begin(vkr_renderer *r, mtr_tex *t, int after, int whole)
{
   const int ahead = !after && t->used != r->serial;
   if (ahead && !r->copies)
      r->copies = command_buffer(r);
   if (whole)
      t->to_clear = 0;
   mtr_settle(r, t, ahead);
   if (ahead)
   {
      if (!r->blit)
         r->blit = blit_encoder(r->copies);
      return r->blit;
   }
   end_pass(r);
   t->used = r->serial;
   return blit_encoder(passes(r));
}

static void copy_end(vkr_renderer *r, id enc)
{
   if (enc != r->blit)
      end_encoder(&enc);
}

static void forget_bindings(vkr_renderer *r)
{
   unsigned k;
   r->dirty_vp = 1;
   r->set_pso = r->set_depth = NULL;
   for (k = 0; k < MTR_UNITS; k++)
      r->set_tex[k] = r->set_smp[k] = NULL;
   r->set_cull = r->set_clamp = 0;  /* (an encoder's own) */
   r->set_blend_color_valid = 0;
   r->set_bias[0] = r->set_bias[1] = 0.f;
   r->set_flip = -1;
   memset(&r->set_vb, 0, sizeof(r->set_vb));
   memset(&r->set_values, 0, sizeof(r->set_values));
   memset(&r->set_push, 0, sizeof(r->set_push));
}

/* whether the open pass has these depth images, as they are */
static int has_images(const vkr_renderer *r, mtr_tex *const *images)
{
   unsigned k;
   for (k = 0; k < 2; k++)
      if (r->pass_images[k] != (images ? images[k] : NULL)
            || (images && (r->pass_images_obj[k] != images[k]->obj || images[k]->to_clear)))
         return 0;
   return 1;
}

/* @color and/or @depth as what is drawn into, and the two depth images
 * @images has or NULL: the pass that is open, or a new one */
static void set_targets(vkr_renderer *r, mtr_tex *color, mtr_tex *depth, mtr_tex *const *images)
{
   unsigned k;
   if (r->enc && r->pass_color == color && r->pass_depth == depth
         && (!color || (r->pass_color_obj == color->obj && !color->to_clear))
         && (!depth || (r->pass_depth_obj == depth->obj && !depth->to_clear)) && has_images(r, images))
      return;
   end_pass(r);
   r->enc = pass_encoder(r, passes(r), color, depth, images);
   for (k = 0; k < 2; k++)
   {
      r->pass_images[k]     = images ? images[k] : NULL;
      r->pass_images_obj[k] = images ? images[k]->obj : NULL;
      if (images)
         images[k]->used = r->serial;
   }
   r->pass_color = color;
   r->pass_depth = depth;
   r->pass_color_obj = color ? color->obj : NULL;
   r->pass_depth_obj = depth ? depth->obj : NULL;
   r->pass_w = color ? color->w : depth->w;
   r->pass_h = color ? color->h : depth->h;
   if (color)
      color->used = r->serial;
   if (depth)
      depth->used = r->serial;
   forget_bindings(r);
   /* a front face is GL's and Vulkan's */
   mtr_set_uint(r->enc, "setFrontFacingWinding:", MTR_WINDING_CCW);
}

/* ---- textures, for the plugins ---- */

void vkr_on_shape_made(vkr_renderer *r, vkr_shape_made_t cb, void *ctx)
{
   r->shape_made = cb;
   r->shape_made_ctx = ctx;
}

/* The memory is the system's to give: nothing to set aside */
void vkr_reserve(vkr_renderer *r, uint64_t textures, uint64_t colors, uint64_t depths)
{
   (void)r;
   (void)textures;
   (void)colors;
   (void)depths;
}

/* chunks made since load, where the GPU was behind with all there were */
unsigned vkr_blocks_grown(const vkr_renderer *r) { return r->grown; }

/* samplers: filters, wraps and whether there are levels, all made at load */
static unsigned sampler_key(int mag, int min, int mip, int wrap_s, int wrap_t, float max_lod)
{
   return (unsigned)(mag | min << 1 | mip << 2 | wrap_s << 3 | wrap_t << 5 | (max_lod > 0.f ? 1 : 0) << 7);
}

unsigned vkr_texture_new(vkr_renderer *r)
{
   unsigned h;
   mtr_image *i;
   if (!r->n_image_free)
      return 0;
   h = r->image_free[--r->n_image_free];
   i = &r->images[h];
   memset(i, 0, sizeof(*i));
   i->live = 1;
   i->mag = i->min = i->mip = VKR_FILTER_NEAREST;
   i->wrap_s = i->wrap_t = VKR_WRAP_CLAMP;
   i->max_lod = 1000.f;
   i->sampler = (uint16_t)sampler_key(0, 0, 0, 0, 0, 1.f);
   return h;
}

void vkr_texture_delete(vkr_renderer *r, unsigned h)
{
   mtr_image *i;
   unsigned u;
   if (!h || h >= MTR_MAX_IMAGES || !r->images[h].live)
      return;
   i = &r->images[h];
   if (r->pass_color == &i->t || r->pass_depth == &i->t || r->pass_images[0] == &i->t || r->pass_images[1] == &i->t)
      end_pass(r);
   image_let_go(r, &i->t);
   image_let_go(r, &i->copy);
   if (i->attached)
   {
      unsigned f;
      for (f = 1; f < MTR_MAX_FBOS; f++)
      {
         if (r->fbos[f].color == h)
            r->fbos[f].color = 0;
         if (r->fbos[f].depth == h)
            r->fbos[f].depth = 0;
      }
   }
   i->live = 0;
   r->image_free[r->n_image_free++] = h;
   for (u = 0; u < VKR_BIND_COUNT; u++)
      if (r->bound[u] == h)
         r->bound[u] = 0;
}

static void copy_rows(id enc, const mtr_place *from, size_t pitch, const mtr_tex *t, unsigned level,
      unsigned x, unsigned y, unsigned w, unsigned h)
{
   mtr_size size;
   mtr_origin at;
   size.width  = w;
   size.height = h;
   size.depth  = 1;
   at.x = x;
   at.y = y;
   at.z = 0;
   MTR_SEND(void, (id, SEL, id, mtr_uint, mtr_uint, mtr_uint, mtr_size, id, mtr_uint, mtr_uint, mtr_origin))(enc,
         MTR_SEL("copyFromBuffer:sourceOffset:sourceBytesPerRow:sourceBytesPerImage:sourceSize:"
            "toTexture:destinationSlice:destinationLevel:destinationOrigin:"),
         from->c->buf, (mtr_uint)from->offset, (mtr_uint)pitch, (mtr_uint)(pitch * h), size,
         t->obj, 0, level, at);
}

/* where in the upload pool @p is; 0: it is not */
static int lent_place(const vkr_renderer *r, const uint8_t *p, mtr_place *at)
{
   unsigned k;
   for (k = 0; k < r->up.n; k++)
   {
      const mtr_chunk *c = &r->up.chunks[k];
      if (p >= c->map && p < c->map + r->up.bytes)
      {
         at->c      = (mtr_chunk*)&r->up.chunks[k];
         at->offset = (size_t)(p - c->map);
         return 1;
      }
   }
   return 0;
}

/* Texels into rows @y.. of level @level. Lent memory is read where it lies
 * unless the texture has them wider; anything else is written into the pool
 * once, as many rows at a time as fit. */
static void mtr_upload(vkr_renderer *r, mtr_tex *t, unsigned level, unsigned x, unsigned y,
      unsigned w, unsigned h, const void *data)
{
   const size_t given = (size_t)w * given_bytes(t->fmt), pitch = (size_t)w * stored_bytes(r, t->fmt);
   const int convert = needs_convert(r, t->fmt);
   const int whole = !level && !x && !y && w == t->w && h == t->h;
   const uint8_t *src = (const uint8_t*)data;
   mtr_place at;
   unsigned done, rows;
   id enc;

   if (!w || !h || level >= t->levels)
      return;
   frame_begin(r);
   if (lent_place(r, src, &at) && given == pitch)
   {
      if (convert)
         convert_texels(r, t->fmt, src, at.c->map + at.offset, (size_t)w * h);
      enc = copy_begin(r, t, 0, whole);
      copy_rows(enc, &at, pitch, t, level, x, y, w, h);
      at.c->serial = r->serial;
      copy_end(r, enc);
      return;
   }
   rows = (unsigned)(r->up.bytes / pitch);
   if (!rows)
      return;
   for (done = 0; done < h; done += rows)
   {
      const unsigned n = h - done < rows ? h - done : rows;
      uint8_t *dst = mtr_take(r, &r->up, pitch * n, 16, &at);
      if (!dst)
         return;
      if (convert)
         convert_texels(r, t->fmt, src + (size_t)done * given, dst, (size_t)w * n);
      else
         memcpy(dst, src + (size_t)done * given, pitch * n);
      enc = copy_begin(r, t, 0, whole);
      copy_rows(enc, &at, pitch, t, level, x, y + done, w, n);
      copy_end(r, enc);
   }
}

void vkr_texture_init(vkr_renderer *r, unsigned h, int fmt, unsigned samples,
      unsigned w, unsigned hgt, unsigned level, unsigned levels, const void *data, size_t data_bytes)
{
   mtr_tex *t;
   if (!h || h >= MTR_MAX_IMAGES)
      return;
   t = &r->images[h].t;
   if (samples > 1)
      samples = r->cfg.msaa > 1 ? (unsigned)r->cfg.msaa : 1;
   if (!samples)
      samples = 1;
   if (!levels)
      levels = 1;
   if (level == 0 && (!t->obj || t->w != w || t->h != hgt || t->fmt != fmt
            || t->samples != samples || t->levels != levels))
   {
      if (r->pass_color == t || r->pass_depth == t || r->pass_images[0] == t || r->pass_images[1] == t)
         end_pass(r);
      image_let_go(r, t);
      image_let_go(r, &r->images[h].copy);
      if (!image_create(r, t, fmt, samples, w, hgt, levels))
         return;
   }
   if (data && data_bytes && t->obj && t->samples == 1 && !t->is_depth)
      mtr_upload(r, t, level, 0, 0, w, hgt, data);
}

void vkr_texture_stock(vkr_renderer *r, int fmt, unsigned samples, unsigned w, unsigned h, unsigned count)
{
   unsigned k;
   samples = samples > 1 && r->cfg.msaa > 1 ? (unsigned)r->cfg.msaa : 1;
   for (k = 0; k < r->n_stock && count != 0; k++)
      if (r->stock[k].fmt == fmt && r->stock[k].w == w && r->stock[k].h == h && r->stock[k].levels == 1
            && r->stock[k].samples == samples)
         count--;
   for (k = 0; k < count && r->n_stock < MTR_MAX_STOCK; k++)
   {
      if (!tex_make(r, &r->stock[r->n_stock], fmt, samples, w, h, 1))
         return;
      r->n_stock++;
   }
}

/* Metal has no framebuffer objects to make ahead */
void vkr_framebuffer_stock(vkr_renderer *r, unsigned w, unsigned h)
{
   (void)r;
   (void)w;
   (void)h;
}

/* Lent from the upload pool: the copy into the texture reads it there */
void *vkr_texture_lend(vkr_renderer *r, size_t bytes)
{
   mtr_place at;
   uint8_t *p;
   frame_begin(r);
   p = mtr_take(r, &r->up, bytes, 16, &at);
   if (p)
      at.c->held = 1; /* to the frame's end: given back whenever it is */
   return p;
}

void vkr_texture_update(vkr_renderer *r, unsigned h, unsigned level,
      unsigned x, unsigned y, unsigned w, unsigned hgt, const void *data, size_t data_bytes)
{
   mtr_tex *t;
   (void)data_bytes;
   if (!h || h >= MTR_MAX_IMAGES)
      return;
   t = &r->images[h].t;
   if (!t->obj || !data || t->samples != 1 || t->is_depth)
      return;
   mtr_upload(r, t, level, x, y, w, hgt, data);
}

static id make_sampler(vkr_renderer *r, unsigned key, float aniso)
{
   static const mtr_uint modes[3] = { 0, 2, 3 }; /* to the edge, repeated, mirrored */
   id desc = mtr_make("MTLSamplerDescriptor"), s;
   mtr_set_uint(desc, "setMagFilter:", key & 1u);
   mtr_set_uint(desc, "setMinFilter:", (key >> 1) & 1u);
   /* as vk_renderer.c: a limit is the image's last level, which it has */
   mtr_set_uint(desc, "setMipFilter:", (key >> 7) & 1u ? 1u + ((key >> 2) & 1u) : MTR_MIP_NONE);
   mtr_set_uint(desc, "setSAddressMode:", modes[(key >> 3) % 4u % 3u]);
   mtr_set_uint(desc, "setTAddressMode:", modes[(key >> 5) % 4u % 3u]);
   if (aniso > 1.f)
      mtr_set_uint(desc, "setMaxAnisotropy:", (mtr_uint)(aniso > 16.f ? 16.f : aniso));
   s = mtr_send_id(r->dev, "newSamplerStateWithDescriptor:", desc);
   mtr_release(desc);
   return s;
}

static uint16_t get_sampler(vkr_renderer *r, unsigned key, float aniso)
{
   unsigned i;
   if (aniso <= 1.f)
      return (uint16_t)key;
   for (i = 0; i < r->n_aniso; i++)
      if (r->aniso[i].key == key && r->aniso[i].aniso == aniso)
         return (uint16_t)(256 + i);
   if (r->n_aniso >= MTR_MAX_ANISO || !(r->samplers[256 + r->n_aniso] = make_sampler(r, key, aniso)))
      return (uint16_t)key;
   r->aniso[r->n_aniso].key   = key;
   r->aniso[r->n_aniso].aniso = aniso;
   return (uint16_t)(256 + r->n_aniso++);
}

void vkr_texture_params(vkr_renderer *r, unsigned h, int mag, int min, int mip_linear,
      int wrap_s, int wrap_t, float max_lod, float anisotropy)
{
   mtr_image *i;
   if (!h || h >= MTR_MAX_IMAGES)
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
   i->sampler = get_sampler(r, sampler_key(i->mag, i->min, i->mip, i->wrap_s, i->wrap_t,
            i->max_lod), i->aniso);
}

void vkr_bind(vkr_renderer *r, unsigned unit, unsigned h)
{
   if (unit < VKR_BIND_COUNT)
      r->bound[unit] = h;
}

void vkr_bind_image(vkr_renderer *r, unsigned unit, unsigned h) { vkr_bind(r, unit, h); }

/* ---- framebuffers ---- */

unsigned vkr_fbo_new(vkr_renderer *r)
{
   unsigned h;
   if (!r->n_fbo_free)
      return 0;
   h = r->fbo_free[--r->n_fbo_free];
   memset(&r->fbos[h], 0, sizeof(mtr_fbo));
   r->fbos[h].live = 1;
   return h;
}

void vkr_fbo_delete(vkr_renderer *r, unsigned h)
{
   if (!h || h >= MTR_MAX_FBOS || !r->fbos[h].live)
      return;
   if (r->draw_fbo == h)
   {
      r->draw_fbo = 0;
      r->dirty_vp = 1;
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
      r->dirty_vp = 1;
   }
}

static int no_images_fit(vkr_renderer *r, unsigned w, unsigned h);

void vkr_fbo_color(vkr_renderer *r, unsigned fbo, unsigned tex)
{
   if (!fbo || fbo >= MTR_MAX_FBOS)
      return;
   r->fbos[fbo].color = tex;
   r->dirty_vp = 1;
   if (tex && tex < MTR_MAX_IMAGES)
   {
      r->images[tex].attached = 1;
      no_images_fit(r, r->images[tex].t.w, r->images[tex].t.h);
   }
}

void vkr_fbo_depth(vkr_renderer *r, unsigned fbo, unsigned tex)
{
   if (!fbo || fbo >= MTR_MAX_FBOS)
      return;
   r->fbos[fbo].depth = tex;
   r->dirty_vp = 1;
   if (tex && tex < MTR_MAX_IMAGES)
      r->images[tex].attached = 1;
}

/* The frame's window texture, of the window's size. False when there is
 * no memory for it: the frame keeps the one it had. */
static int window_image(vkr_renderer *r)
{
   mtr_tex t;
   if (!r->window_w || !r->window_h)
   {
      r->window_w = 320;
      r->window_h = 240;
   }
   if (r->f->obj && r->f->w == r->window_w && r->f->h == r->window_h)
      return 1;
   if (!tex_make(r, &t, VKR_FMT_RGBA8, 1, r->window_w, r->window_h, 1))
      return r->f->obj != NULL;
   if (r->pass_color == r->f)
      end_pass(r);
   tex_free(r->f);
   *r->f = t;
   no_images_fit(r, t.w, t.h);
   return 1;
}

/* what the draw framebuffer has; 0 when it has nothing */
static int targets_pick(vkr_renderer *r, mtr_tex **color, mtr_tex **depth)
{
   mtr_tex *c = NULL, *d = NULL;
   if (!r->draw_fbo)
   {
      if (!window_image(r))
         return 0;
      c = r->f;
   }
   else
   {
      const mtr_fbo *o = &r->fbos[r->draw_fbo];
      /* (a depth image is one too: to be cleared) */
      if (o->color && r->images[o->color].t.obj && !r->images[o->color].t.is_depth && r->images[o->color].t.target)
         c = &r->images[o->color].t;
      if (o->depth && r->images[o->depth].t.obj && r->images[o->depth].t.is_depth)
         d = &r->images[o->depth].t;
      /* (GL refuses such a framebuffer; Metal's pass would end the program) */
      if (c && d && (c->w != d->w || c->h != d->h || c->samples != d->samples))
         d = NULL;
   }
   *color = c;
   *depth = d;
   return c || d;
}

/* ---- pipeline states ---- */

static uint32_t pack_state(const mtr_state *s)
{
   return s->blend | s->src << 1 | s->dst << 5 | s->src_a << 9 | s->dst_a << 13
      | s->no_rgb << 17 | s->no_alpha << 18 | s->shape << 19 | s->rt << 20 | s->depth << 22
      | s->ms << 23 | s->images << 24;
}

static void unpack_state(uint32_t key, mtr_state *s)
{
   s->blend    = key & 1u;
   s->src      = (key >> 1) & 15u;
   s->dst      = (key >> 5) & 15u;
   s->src_a    = (key >> 9) & 15u;
   s->dst_a    = (key >> 13) & 15u;
   s->no_rgb   = (key >> 17) & 1u;
   s->no_alpha = (key >> 18) & 1u;
   s->shape    = (key >> 19) & 1u;
   s->rt       = (key >> 20) & 3u;
   s->depth    = (key >> 22) & 1u;
   s->ms       = (key >> 23) & 1u;
   s->images   = (key >> 24) & 3u;
}

/* The key of the pipeline the state draws into @rt with */
static uint32_t state_key(const vkr_renderer *r, int rect, unsigned rt, int depth, int ms, unsigned images)
{
   mtr_state s;
   memset(&s, 0, sizeof(s));
   if (rt != MTR_RT_NONE)
   {
      s.blend = r->enable[VKR_CAP_BLEND] ? 1 : 0;
      s.src   = (unsigned)r->blend_src;
      s.dst   = (unsigned)r->blend_dst;
      s.src_a = (unsigned)r->blend_src_a;
      s.dst_a = (unsigned)r->blend_dst_a;
      vkr_blend_plain(rt == MTR_RT_R8, &s.blend, &s.src, &s.dst, &s.src_a, &s.dst_a);
      s.no_rgb   = r->no_rgb ? 1 : 0;
      s.no_alpha = r->no_alpha ? 1 : 0;
   }
   s.shape = rect ? 1 : 0;
   s.rt    = rt;
   s.depth = depth ? 1 : 0;
   s.ms    = ms ? 1 : 0;
   s.images = images;
   return pack_state(&s);
}

static void mtr_attribute(id desc, unsigned location, mtr_uint format, size_t offset)
{
   id a = mtr_send_uint(mtr_send(desc, "attributes"), "objectAtIndexedSubscript:", location);
   mtr_set_uint(a, "setFormat:", format);
   mtr_set_uint(a, "setOffset:", (mtr_uint)offset);
   mtr_set_uint(a, "setBufferIndex:", AIR_BUFFER_VERTICES);
}

/* the VkFormats clients give their attributes as */
static mtr_uint attr_format(uint32_t vk_format)
{
   switch (vk_format)
   {
      case 37:  return MTR_VERTEX_UCHAR4_NORM;
      case 38:  return MTR_VERTEX_CHAR4_NORM;
      case 41:  return MTR_VERTEX_UCHAR4;
      case 44:  return MTR_VERTEX_BGRA_NORM;
      case 98:  return MTR_VERTEX_UINT;
      case 99:  return MTR_VERTEX_INT;
      case 100: return MTR_VERTEX_FLOAT;
      case 103: return MTR_VERTEX_FLOAT + 1;
      case 106: return MTR_VERTEX_FLOAT + 2;
      default: break;
   }
   return MTR_VERTEX_FLOAT + 3;
}

/* The pipeline state of @vs, @fs and the state in @key. Called by the
 * worker, and before there is one. @layout: a client program's vertices,
 * else the renderer's own. */
static id build_pipeline(vkr_renderer *r, id vs, id fs, uint32_t key, const vkr_client_layout *layout)
{
   /* by VKR_BLEND_*. (No shader here gives a second colour: those are the
    * first's.) */
   static const mtr_uint factors[16] = { 0, 1, 4, 8, 5, 11, 12, 2, 3, 4, 5, 0, 0, 0, 0, 0 };
   id pool, desc, vertices, l, color, pso, error = NULL;
   mtr_state s;
   unsigned i;

   if (!vs || !fs)
      return NULL;
   unpack_state(key, &s);
   pool = mtr_pool_new();
   desc = mtr_make("MTLRenderPipelineDescriptor");
   mtr_set_id(desc, "setVertexFunction:", vs);
   mtr_set_id(desc, "setFragmentFunction:", fs);
   vertices = mtr_send((id)objc_getClass("MTLVertexDescriptor"), "vertexDescriptor");
   if (layout)
      for (i = 0; i < layout->count && i < VKR_CLIENT_ATTRS; i++)
         mtr_attribute(vertices, layout->attrs[i].location, attr_format(layout->attrs[i].format), layout->attrs[i].offset);
   else if (s.shape)
   {
      mtr_attribute(vertices, 0, MTR_VERTEX_FLOAT + 3, offsetof(vkr_rect_vertex, x));
      mtr_attribute(vertices, 1, MTR_VERTEX_FLOAT + 1, offsetof(vkr_rect_vertex, s0));
      mtr_attribute(vertices, 2, MTR_VERTEX_FLOAT + 1, offsetof(vkr_rect_vertex, s1));
   }
   else
   {
      mtr_attribute(vertices, 0, MTR_VERTEX_FLOAT + 3, offsetof(vkr_tri_vertex, x));
      mtr_attribute(vertices, 1, MTR_VERTEX_FLOAT + 3, offsetof(vkr_tri_vertex, r));
      mtr_attribute(vertices, 2, MTR_VERTEX_FLOAT + 1, offsetof(vkr_tri_vertex, s));
      mtr_attribute(vertices, 3, MTR_VERTEX_CHAR4_NORM, offsetof(vkr_tri_vertex, modify));
      mtr_attribute(vertices, 4, MTR_VERTEX_FLOAT, offsetof(vkr_tri_vertex, num_lights));
   }
   l = mtr_send_uint(mtr_send(vertices, "layouts"), "objectAtIndexedSubscript:", AIR_BUFFER_VERTICES);
   mtr_set_uint(l, "setStride:", layout ? layout->stride : s.shape ? sizeof(vkr_rect_vertex) : sizeof(vkr_tri_vertex));
   mtr_set_id(desc, "setVertexDescriptor:", vertices);
   if (s.ms)
      mtr_set_uint(desc, "setSampleCount:", (mtr_uint)r->cfg.msaa);
   if (s.depth)
      mtr_set_uint(desc, "setDepthAttachmentPixelFormat:", MTR_FORMAT_DEPTH32);
   if (s.rt != MTR_RT_NONE)
   {
      color = mtr_send_uint(mtr_send(desc, "colorAttachments"), "objectAtIndexedSubscript:", 0);
      mtr_set_uint(color, "setPixelFormat:", s.rt == MTR_RT_R8 ? MTR_FORMAT_R8 : MTR_FORMAT_RGBA8);
      mtr_set_uint(color, "setWriteMask:", (s.no_rgb ? 0u : MTR_MASK_RGB)
            | (s.no_alpha || s.rt == MTR_RT_RGB8 ? 0u : MTR_MASK_ALPHA));
      if (s.blend)
      {
         mtr_set_bool(color, "setBlendingEnabled:", 1);
         mtr_set_uint(color, "setSourceRGBBlendFactor:", factors[s.src]);
         mtr_set_uint(color, "setDestinationRGBBlendFactor:", factors[s.dst]);
         mtr_set_uint(color, "setSourceAlphaBlendFactor:", factors[s.src_a]);
         mtr_set_uint(color, "setDestinationAlphaBlendFactor:", factors[s.dst_a]);
      }
   }
   for (i = 1; s.images != MTR_IMAGES_NONE && i < 3; i++)
   {
      color = mtr_send_uint(mtr_send(desc, "colorAttachments"), "objectAtIndexedSubscript:", i);
      mtr_set_uint(color, "setPixelFormat:", MTR_FORMAT_R32F);
      mtr_set_uint(color, "setWriteMask:", s.images == MTR_IMAGES_WRITTEN ? MTR_MASK_RGB | MTR_MASK_ALPHA : 0u);
   }
   pso = MTR_SEND(id, (id, SEL, id, id*))(r->dev, MTR_SEL("newRenderPipelineStateWithDescriptor:error:"), desc, &error);
   if (!pso)
      log_error("a pipeline state was refused", error);
   mtr_release(desc);
   mtr_pool_drain(pool);
   return pso;
}

/* SPIR-V as a Metal function. @what and @number: said of one refused. */
static id make_function(vkr_renderer *r, void *scratch, air_blob *blob, const uint32_t *words, unsigned count,
      const char *what, int number)
{
   char said[80];
   id pool, data, lib, name, fn = NULL, error = NULL;
   if (!words || air_from_spirv(scratch, words, count, TARGET_OS_IPHONE ? AIR_IOS : AIR_MACOS, blob))
   {
      if (log_cb)
         log_cb(RETRO_LOG_ERROR, "Metal: %s shader %d was not translated (line %d)\n", what, number,
               words ? air_refused_at(scratch) : 0);
      return NULL;
   }
   pool = mtr_pool_new();
   data = dispatch_data_create(blob->air_data, blob->air_size, NULL, NULL);
   lib  = MTR_SEND(id, (id, SEL, id, id*))(r->dev, MTR_SEL("newLibraryWithData:error:"), data, &error);
   mtr_release(data);
   if (!lib)
   {
      sprintf(said, "the library of %.32s shader %d was refused", what, number);
      log_error(said, error);
   }
   else
   {
      name = MTR_SEND(id, (id, SEL, const char*))((id)objc_getClass("NSString"), MTR_SEL("stringWithUTF8String:"),
            AIR_FUNCTION_NAME);
      fn = mtr_send_id(lib, "newFunctionWithName:", name);
      mtr_release(lib);
      if (!fn)
      {
         sprintf(said, "the library of %.32s shader %d has no function", what, number);
         log_error(said, NULL);
      }
   }
   mtr_pool_drain(pool);
   return fn;
}

static int create_shaders(vkr_renderer *r)
{
   spv_module *m = &r->spv;
   vkr_combiner_desc none;
   const uint32_t *w;
   unsigned count = 0;
   int k, all = 1;

   /* (every one, so that each that is refused is said) */
#define MAKE(into, what, number) \
   do { if (!((into) = make_function(r, r->scratch, &r->blob, w, count, what, number))) all = 0; } while (0)
   for (k = 0; k < VKR_VS_COUNT; k++)
   {
      w = vkr_write_vertex(m, &r->cfg, k, &count);
      MAKE(r->vs[k], "vertex", k);
   }
   for (k = 0; k < VKR_FS_COUNT; k++)
   {
      /* (one refused is said, and what it would draw left out) */
      w = vkr_write_special(m, &r->cfg, k, &count);
      r->special_fs[k] = make_function(r, r->scratch, &r->blob, w, count, "special", k);
   }
   memset(&none, 0, sizeof(none));
   w = vkr_write_combiner(m, &r->cfg, &none, 1, &count);
   MAKE(r->generic_fs, "generic", 0);
   for (k = DXQ_FS_COPY; k < DXQ_COUNT; k++)
   {
      w = dxq_write(m, k, (unsigned)(r->cfg.msaa > 1 ? r->cfg.msaa : 1), &count);
      MAKE(r->quad_fs[k], "rect", k);
   }
   w = dxq_write(m, DXQ_VS, 1, &count);
   MAKE(r->quad_vs, "rect", DXQ_VS);
#undef MAKE
   return all;
}

static void free_shaders(vkr_renderer *r)
{
   int k;
   for (k = 0; k < VKR_VS_COUNT; k++)
      mtr_release(r->vs[k]);
   for (k = 0; k < VKR_FS_COUNT; k++)
      mtr_release(r->special_fs[k]);
   for (k = 0; k < DXQ_COUNT; k++)
      mtr_release(r->quad_fs[k]);
   mtr_release(r->generic_fs);
   mtr_release(r->quad_vs);
   memset(r->vs, 0, sizeof(r->vs));
   memset(r->special_fs, 0, sizeof(r->special_fs));
   memset(r->quad_fs, 0, sizeof(r->quad_fs));
   r->generic_fs = r->quad_vs = NULL;
}

static void find_caps(vkr_renderer *r);

/* Whether this system makes a pipeline of a shader that reads its pixel's
 * depth images, at load. One that will not has the plain depth test, as a
 * GPU that cannot has: every shader again, without. */
static int depth_compare_taken(vkr_renderer *r, int msaa)
{
   id pso;
   if (!r->cfg.n64_depth_compare)
      return 1;
   pso = build_pipeline(r, r->vs[VKR_VS_TRIANGLE], r->generic_fs,
         state_key(r, 0, MTR_RT_RGBA8, 1, 0, MTR_IMAGES_WRITTEN), NULL);
   if (pso)
   {
      mtr_release(pso);
      return 1;
   }
   if (log_cb)
      log_cb(RETRO_LOG_WARN, "Metal: the N64 depth compare is not taken here: the plain depth test instead\n");
   free_shaders(r);
   r->cfg.n64_depth_compare = 0;
   r->cfg.msaa = msaa;
   find_caps(r);
   return create_shaders(r);
}

/* The worker: a program's function once, then its pipeline states. */
static void pipeline_work(void *user, mpsc_stack_node_t *node)
{
   vkr_renderer *r = (vkr_renderer*)user;
   mtr_job *job = (mtr_job*)node;
   vkr_program *p = job->program;
   id pso = NULL;

   if (!p)
      pso = build_pipeline(r, job->vs, job->fs, job->key, NULL);
   else
   {
      if (!p->fs && !p->fs_failed)
      {
         unsigned count = 0;
         const uint32_t *w = p->is_client
            ? (p->write_fs ? p->write_fs(&r->worker_spv, p->client_key, &count) : NULL)
            : vkr_write_combiner(&r->worker_spv, &r->cfg, &p->desc, 0, &count);
         p->fs = make_function(r, r->worker_scratch, &r->worker_blob, w, count,
               p->is_client ? "client" : "combiner", (int)p->id);
         p->fs_failed = !p->fs;
      }
      if (p->fs)
         pso = p->is_client
            ? build_pipeline(r, p->client_vs, p->fs, job->key, &p->layout)
            : build_pipeline(r, r->vs[p->rect ? VKR_VS_RECT : VKR_VS_TRIANGLE], p->fs, job->key, NULL);
   }
   /* published in its own entry, the moment it exists */
   job->entry->pso = pso;
   retro_atomic_store_release_int(&job->entry->status, pso ? MTR_PS_READY : MTR_PS_FAILED);
   retro_atomic_fetch_sub_int(&r->job_count, 1);
   mpsc_stack_push(&r->job_free_returned, &job->node);
}

static bool jobs_done(void *ctx)
{
   vkr_renderer *r = (vkr_renderer*)ctx;
   return retro_atomic_load_acquire_int(&r->job_count) == 0;
}

static mtr_job *job_take(vkr_renderer *r)
{
   mpsc_stack_node_t *n = r->job_free;
   if (!n)
      n = mpsc_stack_drain(&r->job_free_returned);
   if (!n)
      return NULL;
   r->job_free = n->next;
   return (mtr_job*)n;
}

static mtr_pipe *pipe_lookup(vkr_renderer *r, uint32_t prog, uint32_t key)
{
   uint32_t h = (key ^ prog * 0x9E3779B9u) * 0x85EBCA6Bu;
   unsigned i;
   h ^= h >> 13;
   h *= 0xC2B2AE35u;
   h ^= h >> 16;
   for (i = 0; i < 64; i++)
   {
      mtr_pipe *e = &r->pipes[(h + i) & (MTR_MAX_PIPELINES - 1)];
      if (!e->used)
      {
         e->used = 1;
         e->prog = prog;
         e->key  = key;
         return e;
      }
      if (e->key == key && e->prog == prog)
         return e;
   }
   return NULL; /* a run this long: this state stays on the generic pipeline */
}

/* Hands a pipeline to the worker; a full queue leaves it for next time. */
static int pipe_queue(vkr_renderer *r, mtr_pipe *e, vkr_program *p, id vs, id fs, uint32_t key)
{
   mtr_job *job = job_take(r);
   if (!job)
      return 0;
   job->entry   = e;
   job->program = p;
   job->vs      = vs;
   job->fs      = fs;
   job->key     = key;
   retro_atomic_store_release_int(&e->status, MTR_PS_PENDING);
   retro_atomic_fetch_add_int(&r->job_count, 1);
   rdp_worker_push(r->worker, &job->node);
   return 1;
}

static uint32_t special_id(int vs, int fs) { return 0x80000000u | ((uint32_t)vs << 8) | (uint32_t)fs; }

/* A generic or special pipeline. prewarm built every one there is a state
 * for, so this finds it. Should one be missed the draw thread still never
 * compiles: the worker builds it for the next frame. */
static id fixed_pipeline(vkr_renderer *r, uint32_t prog, id vs, id fs, uint32_t key)
{
   mtr_pipe *e = pipe_lookup(r, prog, key);
   const int status = e ? retro_atomic_load_acquire_int(&e->status) : MTR_PS_FAILED;
   if (status == MTR_PS_READY)
      return e->pso;
   if (r->strict)
      abort(); /* tools/ci: prewarm no longer covers what the renderer draws */
   if (status == MTR_PS_EMPTY)
      pipe_queue(r, e, NULL, vs, fs, key);
   if (r->wait_fixed && e)
   {
      /* tools/ci: every frame as it is with each pipeline built */
      rdp_worker_wait(r->worker, jobs_done, r);
      if (retro_atomic_load_acquire_int(&e->status) == MTR_PS_READY)
         return e->pso;
   }
   return NULL;
}

/* The pipeline the current program draws with in the current state, and
 * whether it is one whose ops are pushed. NULL: the draw is left out. */
static id pipeline_for_draw(vkr_renderer *r, int rect, uint32_t key, int *generic)
{
   vkr_program *p = r->current;
   mtr_pipe *e;
   int status;

   *generic = 0;
   if (p->is_special)
      return fixed_pipeline(r, special_id(p->vs_kind, p->fs_kind), r->vs[p->vs_kind], r->special_fs[p->fs_kind], key);
   e = pipe_lookup(r, p->id, key);
   status = e ? retro_atomic_load_acquire_int(&e->status) : MTR_PS_FAILED;
   if (p->is_client)
   {
      /* tools/ci: every draw through the fallback, its own built or not */
      if (r->force_generic && p->fallback)
         status = MTR_PS_FAILED;
      else if (status == MTR_PS_EMPTY)
      {
         pipe_queue(r, e, p, NULL, NULL, key);
         status = MTR_PS_PENDING;
      }
      if (status != MTR_PS_READY && p->fallback)
      {
         /* its own, built behind; the fallback draws the same */
         e = pipe_lookup(r, p->fallback->id, key);
         status = e ? retro_atomic_load_acquire_int(&e->status) : MTR_PS_FAILED;
         if (status == MTR_PS_EMPTY)
            pipe_queue(r, e, p->fallback, NULL, NULL, key);
      }
      if (status != MTR_PS_READY)
      {
         if (r->strict)
            abort(); /* tools/ci: the client's prewarm does not cover what it draws */
         return NULL;
      }
      *generic = 1; /* its ops are pushed, as the generic shader's are */
      return e->pso;
   }
   if (status == MTR_PS_READY && !r->force_generic)
      return e->pso;
   if (status == MTR_PS_EMPTY)
      pipe_queue(r, e, p, NULL, NULL, key);
   *generic = 1;
   return fixed_pipeline(r, 0, r->vs[rect ? VKR_VS_RECT : VKR_VS_TRIANGLE], r->generic_fs, key);
}

/* ---- drawing ---- */

/* GL's viewport and scissor, bottom-up, as Metal's top-down rectangles of
 * the target: offscreen targets keep GL's rows, the window is flipped */
static void flush_viewport(vkr_renderer *r)
{
   const int win = r->draw_fbo == 0;
   const int tw = (int)r->pass_w, th = (int)r->pass_h;
   mtr_viewport v;
   mtr_rect s;
   int x0 = 0, y0 = 0, x1 = tw, y1 = th;

   r->dirty_vp = 0;
   if (r->enable[VKR_CAP_SCISSOR])
   {
      const int y = win ? th - r->sc[1] - r->sc[3] : r->sc[1];
      if (r->sc[0] > x0) x0 = r->sc[0];
      if (y > y0) y0 = y;
      if (r->sc[0] < x1 && r->sc[2] < x1 - r->sc[0]) x1 = r->sc[0] + r->sc[2];
      if (y < y1 && r->sc[3] < y1 - y) y1 = y + r->sc[3];
   }
   /* (Metal has no empty scissor: such a draw is left out) */
   r->vp_empty = r->vp[2] <= 0.f || r->vp[3] <= 0.f || x1 <= x0 || y1 <= y0;
   if (r->vp_empty)
      return;
   v.x      = r->vp[0];
   v.y      = win ? (double)th - r->vp[1] - r->vp[3] : r->vp[1];
   v.width  = r->vp[2];
   v.height = r->vp[3];
   v.znear  = 0.0;
   v.zfar   = 1.0;
   MTR_SEND(void, (id, SEL, mtr_viewport))(r->enc, r->sel.set_viewport, v);
   s.x      = (mtr_uint)x0;
   s.y      = (mtr_uint)y0;
   s.width  = (mtr_uint)(x1 - x0);
   s.height = (mtr_uint)(y1 - y0);
   MTR_SEND(void, (id, SEL, mtr_rect))(r->enc, r->sel.set_scissor, s);
}

static int same_place(const mtr_place *a, const mtr_place *b)
{
   return a->c == b->c && a->offset == b->offset;
}

/* a buffer, or only another offset of the one there */
static void bind_place(vkr_renderer *r, SEL whole, SEL offset, const mtr_place *at, const mtr_place *was, unsigned index)
{
   if (was->c == at->c)
      MTR_SEND(void, (id, SEL, mtr_uint, mtr_uint))(r->enc, offset, (mtr_uint)at->offset, index);
   else
      MTR_SEND(void, (id, SEL, id, mtr_uint, mtr_uint))(r->enc, whole, at->c->buf, (mtr_uint)at->offset, index);
}

/* a block both stages read */
static void set_block(vkr_renderer *r, const mtr_place *at, mtr_place *was, unsigned index)
{
   if (same_place(at, was))
      return;
   bind_place(r, r->sel.vertex_buffer, r->sel.vertex_offset, at, was, index);
   bind_place(r, r->sel.fragment_buffer, r->sel.fragment_offset, at, was, index);
   at->c->serial = r->serial;
   *was = *at;
}

static void set_vertices(vkr_renderer *r, const mtr_place *at)
{
   if (!same_place(at, &r->set_vb))
   {
      bind_place(r, r->sel.vertex_buffer, r->sel.vertex_offset, at, &r->set_vb, AIR_BUFFER_VERTICES);
      r->set_vb = *at;
   }
   at->c->serial = r->serial;
}

static void set_unit(vkr_renderer *r, unsigned k, id tex, id sampler)
{
   if (r->set_tex[k] != tex)
   {
      MTR_SEND(void, (id, SEL, id, mtr_uint))(r->enc, r->sel.fragment_texture, tex, k);
      r->set_tex[k] = tex;
   }
   if (r->set_smp[k] != sampler)
   {
      MTR_SEND(void, (id, SEL, id, mtr_uint))(r->enc, r->sel.fragment_sampler, sampler, k);
      r->set_smp[k] = sampler;
   }
}

static void set_flip(vkr_renderer *r, int window)
{
   if (r->set_flip == window)
      return;
   if (r->set_flip < 0)
      MTR_SEND(void, (id, SEL, id, mtr_uint, mtr_uint))(r->enc, r->sel.vertex_buffer, r->flip,
            window ? MTR_CB_ALIGN : 0, AIR_BUFFER_FLIP);
   else
      MTR_SEND(void, (id, SEL, mtr_uint, mtr_uint))(r->enc, r->sel.vertex_offset, window ? MTR_CB_ALIGN : 0, AIR_BUFFER_FLIP);
   r->set_flip = window;
}

static void set_pipeline(vkr_renderer *r, id pso)
{
   if (r->set_pso != pso)
   {
      MTR_SEND(void, (id, SEL, id))(r->enc, r->sel.set_pipeline, pso);
      r->set_pso = pso;
   }
}

/* @compare: 0 always, else VKR_CMP_* plus one */
static void set_depth_state(vkr_renderer *r, unsigned compare, int write)
{
   id s = r->depth_state[compare][write ? 1 : 0];
   if (r->set_depth != s)
   {
      MTR_SEND(void, (id, SEL, id))(r->enc, r->sel.set_depth, s);
      r->set_depth = s;
   }
}

static void set_raster(vkr_renderer *r, int cull, int clamped, float units, float factor)
{
   if (r->set_cull != cull)
   {
      MTR_SEND(void, (id, SEL, mtr_uint))(r->enc, r->sel.set_cull, (mtr_uint)cull);
      r->set_cull = cull;
   }
   if (r->set_clamp != clamped && r->has_clip_mode)
   {
      MTR_SEND(void, (id, SEL, mtr_uint))(r->enc, r->sel.set_clip, (mtr_uint)clamped);
      r->set_clamp = clamped;
   }
   if (r->set_bias[0] != units || r->set_bias[1] != factor)
   {
      MTR_SEND(void, (id, SEL, float, float, float))(r->enc, r->sel.set_bias, units, factor, 0.f);
      r->set_bias[0] = units;
      r->set_bias[1] = factor;
   }
}

/* A copy of depth image @i, for draws that read it while they test against
 * it: Metal has no reading of what a pass has as its depth. Made again only
 * where something was drawn into the image since. */
static mtr_tex *depth_copy(vkr_renderer *r, mtr_image *i)
{
   mtr_size size;
   mtr_origin at;
   id enc;
   if (!i->copy.obj && !image_create(r, &i->copy, VKR_FMT_DEPTH, i->t.samples, i->t.w,
            i->t.h, 1))
      return NULL;
   if (i->copied == i->t.written && !i->copy.to_clear)
      return &i->copy;
   i->copy.to_clear = 0;
   enc = copy_begin(r, &i->t, 1, 0);
   memset(&at, 0, sizeof(at));
   size.width  = i->t.w;
   size.height = i->t.h;
   size.depth  = 1;
   MTR_SEND(void, (id, SEL, id, mtr_uint, mtr_uint, mtr_origin, mtr_size, id, mtr_uint, mtr_uint, mtr_origin))(enc,
         MTR_SEL("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
            "toTexture:destinationSlice:destinationLevel:destinationOrigin:"),
         i->t.obj, 0, 0, at, size, i->copy.obj, 0, 0, at);
   copy_end(r, enc);
   i->copy.used = r->serial;
   i->copied = i->t.written;
   return &i->copy;
}

/* formats Metal filters on every GPU */
static int filters(const mtr_tex *t)
{
   return t->fmt != VKR_FMT_R32F && t->fmt != VKR_FMT_DEPTH && t->fmt != VKR_FMT_R32UI && t->fmt != VKR_FMT_R16UI;
}

/* Each unit's texture where the draw can read it, a dummy where it cannot:
 * none bound, one of the wrong kind, or a colour the draw writes. Before
 * the pass: what one needs done to it (a clear, a copy) is done first. */
static void pick_units(vkr_renderer *r, const mtr_tex *color, const mtr_tex *depth, mtr_tex *const *images,
      id *tex, id *smp)
{
   unsigned u;
   for (u = VKR_BIND_TEX0; u < VKR_BIND_DEPTH_Z; u++)
   {
      const unsigned k = u - VKR_BIND_TEX0;
      unsigned h = r->bound[u], s;
      mtr_image *im = &r->images[h];
      mtr_tex *t = h ? &im->t : NULL;
      const int ms = u == VKR_BIND_MS0 || u == VKR_BIND_MS1;
      const int whole = u == VKR_BIND_ZLUT || u == VKR_BIND_TLUT;
      if (t && (!t->obj || t == color || (images && (t == images[0] || t == images[1])) || (t->samples > 1) != ms
               || whole != (t->fmt == VKR_FMT_R32UI || t->fmt == VKR_FMT_R16UI)))
         t = NULL;
      if (t && t == depth)
         t = depth_copy(r, im);
      if (!t)
      {
         h = ms ? r->dummy_ms : whole ? r->dummy_uint : u == VKR_BIND_DEPTH ? r->dummy_depth : r->dummy_color;
         im = &r->images[h];
         t = &im->t;
         if (!h)
         {
            tex[k] = smp[k] = NULL; /* no multisampling: nothing reads the unit */
            continue;
         }
      }
      mtr_settle(r, t, 0);
      t->used = r->serial;
      s = im->sampler;
      if (!filters(t))
         s = (s < 256 ? s : r->aniso[s - 256].key) & ~7u;
      tex[k] = t->obj;
      smp[k] = r->samplers[s];
   }
}

/* A draw that samples its own depth attachment: read only for it */
static int samples_depth_attachment(const vkr_renderer *r)
{
   const unsigned d = r->draw_fbo ? r->fbos[r->draw_fbo].depth : 0;
   unsigned u;
   for (u = VKR_BIND_TEX0; d && u < VKR_BIND_DEPTH_Z; u++)
      if (r->bound[u] == d)
         return 1;
   return 0;
}

/* the push block, written when it changed or was the last submission's */
static int write_push(vkr_renderer *r, const vkr_push *p)
{
   uint8_t *dst;
   if (r->push_serial == r->serial && !memcmp(p, &r->push, sizeof(*p)))
      return 1;
   dst = mtr_take(r, &r->cb, MTR_PUSH_BYTES, MTR_CB_ALIGN, &r->push_at);
   if (!dst)
      return 0;
   memcpy(dst, p, sizeof(*p));
   r->push = *p;
   r->push_serial = r->serial;
   return 1;
}

/* Something for shaders that read depth images to find where none are bound:
 * zeroes, as Vulkan's have there. At least as large as what is drawn into;
 * they have no memory. */
static int no_images_fit(vkr_renderer *r, unsigned w, unsigned h)
{
   unsigned k;
   if (!r->cfg.n64_depth_compare || (r->no_images[1].obj && r->no_images[1].w >= w && r->no_images[1].h >= h))
      return 1;
   end_pass(r);
   if (w < r->no_images[0].w)
      w = r->no_images[0].w;
   if (h < r->no_images[0].h)
      h = r->no_images[0].h;
   for (k = 0; k < 2; k++)
   {
      mtr_tex *t = &r->no_images[k];
      tex_free(t);
      if (!(t->obj = texture_new(r, VKR_FMT_R32F, 1, w, h, 1, 2)))
         return 0;
      t->w         = (uint16_t)w;
      t->h         = (uint16_t)h;
      t->samples   = t->levels = t->target = t->no_memory = 1;
      t->fmt       = VKR_FMT_R32F;
   }
   return 1;
}

/* The depth images a draw into @color and @depth has in its pass, and
 * whether it writes them. A special shader reads one at most; a combiner's
 * keeps the order by itself: Metal gives each fragment what those before it
 * left, which is all Vulkan's interlock is for. */
static unsigned images_pick(vkr_renderer *r, const mtr_tex *color, const mtr_tex *depth, mtr_tex **images)
{
   const mtr_tex *t = color ? color : depth;
   unsigned k;
   if (!r->cfg.n64_depth_compare || r->current->is_client)
      return MTR_IMAGES_NONE;
   for (k = 0; k < 2; k++)
   {
      const unsigned h = r->bound[VKR_BIND_DEPTH_Z + k];
      images[k] = &r->images[h].t;
      if (!h || !images[k]->obj || images[k]->fmt != VKR_FMT_R32F || images[k] == color || images[k]->w != t->w
            || images[k]->h != t->h)
         break;
   }
   if (k == 2 && images[0] != images[1])
      return r->current->is_special ? MTR_IMAGES_KEPT : MTR_IMAGES_WRITTEN;
   if (!no_images_fit(r, t->w, t->h))
      return MTR_IMAGES_NONE;
   images[0] = &r->no_images[0];
   images[1] = &r->no_images[1];
   return MTR_IMAGES_KEPT;
}

static int draw_begin(vkr_renderer *r, int rect, int lines)
{
   vkr_program *p = r->current;
   mtr_tex *color = NULL, *depth = NULL, *images[2];
   id tex[MTR_UNITS], smp[MTR_UNITS], pso;
   vkr_push push;
   unsigned k, compare = 0, with;
   int generic = 0, write = 0;

   frame_begin(r);
   if (!p || !r->vb.c)
      return 0;
   /* GL's and Vulkan's both faces culled: no triangle is drawn. Metal has no
    * such state. */
   if (!lines && r->enable[VKR_CAP_CULL] && r->cull_mode == VKR_CULL_BOTH)
      return 0;
   if (!targets_pick(r, &color, &depth) || (color && rt_kind(color->fmt) == MTR_RT_NONE))
      return 0;
   with = images_pick(r, color, depth, images);
   pso = pipeline_for_draw(r, rect, state_key(r, rect, color ? rt_kind(color->fmt) : MTR_RT_NONE, depth != NULL,
            (color ? color : depth)->samples > 1, with), &generic);
   if (!pso)
      return 0;
   r->depth_ro = samples_depth_attachment(r);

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
   if (p->has_slot && p->slot_serial != r->serial && p->last_bytes)
      vkr_values_raw(r, p, &p->last, p->last_bytes);
   if (!write_push(r, &push))
      return 0;
   if (!r->values.c)
      r->values = r->push_at; /* (a program that reads none) */

   pick_units(r, color, depth, with == MTR_IMAGES_NONE ? NULL : images, tex, smp);
   set_targets(r, color, depth, with == MTR_IMAGES_NONE ? NULL : images);
   if (r->dirty_vp)
      flush_viewport(r);
   if (r->vp_empty)
      return 0;
   set_pipeline(r, pso);
   if (depth && r->enable[VKR_CAP_DEPTH_TEST])
   {
      write   = r->depth_write_on && !r->depth_ro;
      compare = r->depth_cmp == VKR_CMP_ALWAYS ? 0u : (unsigned)r->depth_cmp + 1u;
      if (write)
         depth->written = ++r->writes;
   }
   if (depth)
      set_depth_state(r, compare, write);
   {
      const int bias = depth && !lines && r->enable[VKR_CAP_POLY_OFFSET];
      set_raster(r, !lines && r->enable[VKR_CAP_CULL] ? r->cull_mode : VKR_CULL_NONE, r->depth_clamp ? 1 : 0,
            bias ? r->bias_units : 0.f, bias ? r->bias_factor : 0.f);
   }
   if (!r->set_blend_color_valid || memcmp(r->blend_color, r->set_blend_color, sizeof(r->blend_color)))
   {
      MTR_SEND(void, (id, SEL, float, float, float, float))(r->enc, r->sel.set_blend_color,
            r->blend_color[0], r->blend_color[1], r->blend_color[2], r->blend_color[3]);
      memcpy(r->set_blend_color, r->blend_color, sizeof(r->blend_color));
      r->set_blend_color_valid = 1;
   }
   set_flip(r, r->draw_fbo == 0);
   set_block(r, &r->values, &r->set_values, AIR_BUFFER_VALUES);
   set_block(r, &r->push_at, &r->set_push, AIR_BUFFER_PUSH);
   for (k = 0; k < MTR_UNITS; k++)
      if (tex[k])
         set_unit(r, k, tex[k], smp[k]);
   set_vertices(r, &r->vb);
   return 1;
}

vkr_tri_vertex *vkr_tri_reserve(vkr_renderer *r, unsigned count)
{
   return (vkr_tri_vertex*)geo_take(r, count * sizeof(vkr_tri_vertex), &r->vb);
}

vkr_rect_vertex *vkr_rect_reserve(vkr_renderer *r, unsigned count)
{
   return (vkr_rect_vertex*)geo_take(r, count * sizeof(vkr_rect_vertex), &r->vb);
}

uint16_t *vkr_index_reserve(vkr_renderer *r, unsigned count)
{
   return (uint16_t*)geo_take(r, count * sizeof(uint16_t), &r->ib);
}

void *vkr_vertex_reserve(vkr_renderer *r, unsigned count, size_t stride)
{
   return geo_take(r, (size_t)count * stride, &r->vb);
}

void *vkr_vertex_open(vkr_renderer *r, unsigned count, size_t stride)
{
   void *v = vkr_vertex_reserve(r, count, stride);
   r->open       = r->vb;
   r->open_end   = r->geo.at;
   r->open_valid = v != NULL;
   return v;
}

void vkr_vertex_close(vkr_renderer *r, size_t used)
{
   /* the rest given back while nothing was reserved after it */
   if (r->open_valid && r->open.c == &r->geo.chunks[r->geo.now] && r->geo.at == r->open_end
         && used <= r->open_end - r->open.offset)
      r->geo.at = r->open.offset + used;
   r->open_valid = 0;
}

static void mtr_draw(vkr_renderer *r, mtr_uint primitive, unsigned vertices)
{
   if (vertices)
      MTR_SEND(void, (id, SEL, mtr_uint, mtr_uint, mtr_uint))(r->enc, r->sel.draw, primitive, 0, vertices);
}

void vkr_draw_tris(vkr_renderer *r, int topology, unsigned vertices, unsigned indices)
{
   static const mtr_uint primitives[3] = { MTR_PRIMITIVE_TRIANGLE, MTR_PRIMITIVE_STRIP, MTR_PRIMITIVE_LINE };
   if (!draw_begin(r, 0, topology == VKR_TOPO_LINES))
      return;
   if (!indices)
      mtr_draw(r, primitives[topology], vertices);
   else if (r->ib.c)
   {
      MTR_SEND(void, (id, SEL, mtr_uint, mtr_uint, mtr_uint, id, mtr_uint))(r->enc, r->sel.draw_indexed,
            primitives[topology], indices, MTR_INDEX_UINT16, r->ib.c->buf, (mtr_uint)r->ib.offset);
      r->ib.c->serial = r->serial;
   }
}

void vkr_draw_rects(vkr_renderer *r, int topology, unsigned vertices)
{
   if (draw_begin(r, 1, 0))
      mtr_draw(r, topology == VKR_TOPO_STRIP ? MTR_PRIMITIVE_STRIP : MTR_PRIMITIVE_TRIANGLE, vertices);
}

/* Metal's lines are one pixel wide: wider ones come as quads (max_line_width) */
void vkr_draw_line(vkr_renderer *r, unsigned vertices, float width)
{
   (void)width;
   if (draw_begin(r, 0, 1))
      mtr_draw(r, MTR_PRIMITIVE_LINE, vertices);
}

/* Not offered: a frontend's upscaler has no interface for Metal */
void vkr_writer(vkr_renderer *r, unsigned name) { (void)r; (void)name; }
int vkr_writers(vkr_renderer *r, int on) { (void)r; (void)on; return 0; }
int vkr_upscaler_init(vkr_renderer *r) { (void)r; return 0; }

void vkr_jitter(vkr_renderer *r, float x, float y)
{
   r->jitter[0] = x;
   r->jitter[1] = y;
}

void vkr_get_viewport(const vkr_renderer *r, float *xywh) { memcpy(xywh, r->vp, sizeof(r->vp)); }
unsigned vkr_draw_fbo(const vkr_renderer *r) { return r->draw_fbo; }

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

/* One rect over pixels x0..x1, y0..y1 of @color and/or @depth, rows from the
 * top of their memory, giving the fragment shader @a, through the renderer's
 * own shader @kind, from @src where it reads one; @mask: bit 0 writes no
 * colour, bit 1 no alpha; @write_depth. What it changes in the pass is set
 * again by the next draw. */
static void mtr_quad(vkr_renderer *r, mtr_tex *color, mtr_tex *depth, float x0, float y0, float x1, float y1,
      float z, const float *a, int kind, mtr_tex *src, int linear, unsigned mask, int write_depth)
{
   const mtr_tex *t = color ? color : depth;
   const unsigned rt = color ? rt_kind(color->fmt) : MTR_RT_NONE;
   id pso = r->quad_pso[kind][rt][depth ? 1 : 0][t->samples > 1 ? 1 : 0][rt == MTR_RT_NONE ? 0 : mask & 3u];
   vkr_rect_vertex *v;
   mtr_place at;
   mtr_viewport vp;
   mtr_rect sc;
   unsigned k;
   float xs[4], ys[4];

   if (!pso || !(v = (vkr_rect_vertex*)mtr_take(r, &r->geo, 4 * sizeof(*v), 16, &at)))
      return;
   if (src)
   {
      mtr_settle(r, src, 0);
      src->used = r->serial;
   }
   set_targets(r, color, depth, NULL);
   xs[0] = xs[2] = x0; xs[1] = xs[3] = x1;
   ys[0] = ys[1] = y0; ys[2] = ys[3] = y1;
   for (k = 0; k < 4; k++)
   {
      /* Vulkan's clip space for rows from the top; the shader negates y */
      v[k].x = 2.f * xs[k] / (float)t->w - 1.f;
      v[k].y = 2.f * ys[k] / (float)t->h - 1.f;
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
   vp.x = vp.y = vp.znear = 0.0;
   vp.width  = t->w;
   vp.height = t->h;
   vp.zfar   = 1.0;
   MTR_SEND(void, (id, SEL, mtr_viewport))(r->enc, r->sel.set_viewport, vp);
   sc.x = sc.y = 0;
   sc.width  = t->w;
   sc.height = t->h;
   MTR_SEND(void, (id, SEL, mtr_rect))(r->enc, r->sel.set_scissor, sc);
   r->dirty_vp = 1;
   set_flip(r, 0);
   set_pipeline(r, pso);
   if (depth)
   {
      set_depth_state(r, 0, write_depth);
      if (write_depth)
         depth->written = ++r->writes;
   }
   set_raster(r, VKR_CULL_NONE, 1, 0.f, 0.f);
   if (src)
      set_unit(r, (src->samples > 1 ? VKR_BIND_MS0 : VKR_BIND_TEX0) - VKR_BIND_TEX0, src->obj,
            r->samplers[sampler_key(linear, linear, 0, 0, 0, 1.f)]);
   set_vertices(r, &at);
   mtr_draw(r, MTR_PRIMITIVE_STRIP, 4);
}

static void clear_tex(vkr_renderer *r, mtr_tex *t, float c0, float c1, float c2, float c3)
{
   t->to_clear = 1;
   t->clear[0] = c0;
   t->clear[1] = c1;
   t->clear[2] = c2;
   t->clear[3] = t->fmt == VKR_FMT_RGB8 ? 1.f : c3;
   if (t->is_depth)
      t->written = ++r->writes;
}

void vkr_clear_color(vkr_renderer *r, float cr, float g, float b, float a)
{
   mtr_tex *c, *d;
   frame_begin(r);
   if (targets_pick(r, &c, &d) && c)
      clear_tex(r, c, cr, g, b, a);
}

void vkr_clear_depth(vkr_renderer *r, float depth)
{
   mtr_tex *c, *d;
   frame_begin(r);
   if (r->draw_fbo && targets_pick(r, &c, &d) && d)
      clear_tex(r, d, depth, 0.f, 0.f, 0.f);
}

/* As glClear: inside the scissor while it is on, and only what the colour
 * mask writes */
void vkr_clear_masked(vkr_renderer *r, const float *rgba, int depth, float z)
{
   static const float none[4] = { 0.f, 0.f, 0.f, 0.f };
   mtr_tex *c, *d;
   const unsigned mask = (r->no_rgb ? 1u : 0u) | (r->no_alpha ? 2u : 0u);
   int x0 = 0, y0 = 0, x1, y1;
   int colors, whole;
   float a[5];

   frame_begin(r);
   if (!r->draw_fbo || !targets_pick(r, &c, &d))
      return;
   colors = c && rgba && mask != 3;
   if (!d)
      depth = 0;
   if (!colors && !depth)
      return;
   x1 = (c ? c : d)->w;
   y1 = (c ? c : d)->h;
   whole = 1;
   if (r->enable[VKR_CAP_SCISSOR])
   {
      const int w = x1, h = y1;
      if (r->sc[0] > x0) x0 = r->sc[0];
      if (r->sc[1] > y0) y0 = r->sc[1];
      if (r->sc[0] < x1 && r->sc[2] < x1 - r->sc[0]) x1 = r->sc[0] + r->sc[2];
      if (r->sc[1] < y1 && r->sc[3] < y1 - r->sc[1]) y1 = r->sc[1] + r->sc[3];
      whole = !x0 && !y0 && x1 == w && y1 == h;
   }
   if (x1 <= x0 || y1 <= y0)
      return;
   if (whole && depth)
   {
      clear_tex(r, d, z, 0.f, 0.f, 0.f);
      depth = 0;
   }
   if (whole && colors && !mask)
   {
      clear_tex(r, c, rgba[0], rgba[1], rgba[2], rgba[3]);
      colors = 0;
   }
   if (!colors && !depth)
      return;
   /* a rect, in the pass as it is; offscreen rows are GL's: the scissor's y
    * is the row */
   memcpy(a, colors ? rgba : none, 4 * sizeof(float));
   a[4] = 0.f;
   mtr_quad(r, c, d, (float)x0, (float)y0, (float)x1, (float)y1, z, a, DXQ_FS_CLEAR, NULL, 0, colors ? mask : 3u, depth);
}

/* ---- blit ---- */

/* GL clips the source rectangle, scaling the destination with it. */
static void blit_clip_axis(int size, int *s0, int *s1, int *d0, int *d1)
{
   int sa = *s0, sb = *s1, da = *d0, db = *d1;
   int lo = sa < sb ? sa : sb, hi = sa < sb ? sb : sa;
   float scale;
   const int len = hi - lo;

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

int vkr_blit(vkr_renderer *r, unsigned read, unsigned drawn,
      int sx0, int sy0, int sx1, int sy1, int dx0, int dy0, int dx1, int dy1,
      int color, int depth, int linear)
{
   mtr_tex *src, *dst;
   float a[5];

   frame_begin(r);
   a[4] = 1.f;
   if (color)
   {
      if (!read || !r->fbos[read].color)
         return 0;
      src = &r->images[r->fbos[read].color].t;
      if (!src->obj)
         return 0;
      blit_clip_axis(src->w, &sx0, &sx1, &dx0, &dx1);
      blit_clip_axis(src->h, &sy0, &sy1, &dy0, &dy1);
      if (drawn == 0)
      {
         if (!window_image(r))
            return 0;
         dst = r->f;
         /* GL's window is bottom-up, this one is top-down */
         dy0 = (int)dst->h - dy0;
         dy1 = (int)dst->h - dy1;
      }
      else
      {
         if (!r->fbos[drawn].color)
            return 0;
         dst = &r->images[r->fbos[drawn].color].t;
         if (!dst->obj || rt_kind(dst->fmt) == MTR_RT_NONE)
            return 0;
      }
      if (dst == src)
         return 0;
      if (src->samples > 1)
      {
         /* a resolve: unscaled, the texel at each pixel's offset */
         const int ox = (sx0 < sx1 ? sx0 : sx1) - (dx0 < dx1 ? dx0 : dx1);
         const int oy = (sy0 < sy1 ? sy0 : sy1) - (dy0 < dy1 ? dy0 : dy1);
         const int x0 = dx0 < dx1 ? dx0 : dx1, y0 = dy0 < dy1 ? dy0 : dy1;
         const int w = abs(sx1 - sx0), h = abs(sy1 - sy0);
         a[0] = (float)(x0 + ox);
         a[1] = (float)(y0 + oy);
         a[2] = (float)(x0 + ox + w);
         a[3] = (float)(y0 + oy + h);
         mtr_quad(r, dst, NULL, (float)x0, (float)y0, (float)(x0 + w), (float)(y0 + h), 0.f, a, DXQ_FS_COLOR_RESOLVE, src, 0, 0, 0);
      }
      else
      {
         a[0] = (float)sx0 / (float)src->w;
         a[1] = (float)sy0 / (float)src->h;
         a[2] = (float)sx1 / (float)src->w;
         a[3] = (float)sy1 / (float)src->h;
         mtr_quad(r, dst, NULL, (float)dx0, (float)dy0, (float)dx1, (float)dy1, 0.f, a, DXQ_FS_COPY, src, linear, 0, 0);
      }
   }

   if (depth)
   {
      if (!read || !drawn || !r->fbos[read].depth || !r->fbos[drawn].depth)
         return color;
      src = &r->images[r->fbos[read].depth].t;
      dst = &r->images[r->fbos[drawn].depth].t;
      if (!src->obj || !dst->obj || !dst->is_depth || src == dst)
         return color;
      if (src->samples > 1 && dst->samples != 1)
         return 1;
      if (src->samples > 1)
      {
         /* no blit takes a multisampled image: a whole, unscaled resolve */
         a[0] = a[1] = a[2] = a[3] = a[4] = 0.f;
         mtr_quad(r, NULL, dst, 0.f, 0.f, (float)dst->w, (float)dst->h, 0.f, a, DXQ_FS_DEPTH_RESOLVE, src, 0, 0, 1);
         return 1;
      }
      blit_clip_axis(src->w, &sx0, &sx1, &dx0, &dx1);
      blit_clip_axis(src->h, &sy0, &sy1, &dy0, &dy1);
      a[0] = (float)sx0 / (float)src->w;
      a[1] = (float)sy0 / (float)src->h;
      a[2] = (float)sx1 / (float)src->w;
      a[3] = (float)sy1 / (float)src->h;
      mtr_quad(r, NULL, dst, (float)dx0, (float)dy0, (float)dx1, (float)dy1, 0.f, a, DXQ_FS_DEPTH_COPY, src, 0, 0, 1);
   }
   return 1;
}

/* ---- readback ---- */

vkr_readback *vkr_readback_new(vkr_renderer *r, size_t bytes)
{
   vkr_readback *rb = (vkr_readback*)calloc(1, sizeof(*rb));
   if (!rb)
      return NULL;
   rb->backend   = VKR_BACKEND_METAL;
   rb->bytes = bytes ? bytes : 4;
   if (!(rb->buf = buffer_new(r, rb->bytes)) || !(rb->map = (uint8_t*)mtr_send(rb->buf, "contents")))
   {
      mtr_release(rb->buf);
      free(rb);
      return NULL;
   }
   memset(rb->map, 0, rb->bytes);
   return rb;
}

/* (a copy into it still under way keeps the buffer) */
void vkr_readback_delete(vkr_renderer *r, vkr_readback *rb)
{
   (void)r;
   if (!rb)
      return;
   mtr_release(rb->buf);
   free(rb);
}

void vkr_readback_tex(vkr_renderer *r, vkr_readback *rb, unsigned tex, int x, int y, unsigned w, unsigned hgt)
{
   mtr_tex *t;
   mtr_size size;
   mtr_origin at;
   size_t pitch;
   id enc;

   if (!rb || !tex || tex >= MTR_MAX_IMAGES)
      return;
   t = &r->images[tex].t;
   if (!t->obj || t->samples > 1 || x < 0 || y < 0 || x + (int)w > t->w || y + (int)hgt > t->h || !w || !hgt)
      return;
   pitch = (size_t)w * stored_bytes(r, t->fmt);
   if (pitch * hgt > rb->bytes)
      return;
   frame_begin(r);
   enc = copy_begin(r, t, 1, 0);
   size.width  = w;
   size.height = hgt;
   size.depth  = 1;
   at.x = (mtr_uint)x;
   at.y = (mtr_uint)y;
   at.z = 0;
   MTR_SEND(void, (id, SEL, id, mtr_uint, mtr_uint, mtr_origin, mtr_size, id, mtr_uint, mtr_uint, mtr_uint))(enc,
         MTR_SEL("copyFromTexture:sourceSlice:sourceLevel:sourceOrigin:sourceSize:"
            "toBuffer:destinationOffset:destinationBytesPerRow:destinationBytesPerImage:"),
         t->obj, 0, 0, at, size, rb->buf, 0, (mtr_uint)pitch, (mtr_uint)(pitch * hgt));
   copy_end(r, enc);
   rb->serial  = r->serial;
   rb->pending = 1;
}

void vkr_readback_fbo(vkr_renderer *r, vkr_readback *rb, int x, int y, unsigned w, unsigned hgt, int depth)
{
   const mtr_fbo *o = &r->fbos[r->read_fbo];
   vkr_readback_tex(r, rb, depth ? o->depth : o->color, x, y, w, hgt);
}

int vkr_readback_ready(vkr_renderer *r, vkr_readback *rb, int wait)
{
   if (!rb || !rb->pending)
      return 1;
   poll_done(r);
   if (rb->serial > r->done)
   {
      unsigned k;
      if (!wait)
         return 0;
      /* still being recorded: a wait is a real CPU reader, so it goes now */
      if (rb->serial == r->serial)
         submit(r);
      for (k = r->flight_tail; k != r->flight_head; k++)
         if (r->flights[k % MTR_MAX_FLIGHTS].serial >= rb->serial)
         {
            mtr_send(r->flights[k % MTR_MAX_FLIGHTS].cmd, "waitUntilCompleted");
            break;
         }
      poll_done(r);
   }
   rb->pending = 0;
   return 1;
}

const void *vkr_readback_data(vkr_readback *rb) { return rb ? rb->map : NULL; }

/* ---- programs ---- */

static vkr_program *program_new(vkr_renderer *r)
{
   vkr_program *p;
   const int pooled = r->n_programs < MTR_MAX_PROGRAMS;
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
      p->client_vs = make_function(r, r->scratch, &r->blob, desc->vs, desc->vs_words, "client vertex", (int)p->id);
      p->owns_vs = 1;
   }
   if (desc->fs)
      /* made now: a client's given shader is part of its load */
      p->fs = make_function(r, r->scratch, &r->blob, desc->fs, desc->fs_words, "client", (int)p->id);
   else
   {
      p->write_fs = desc->write_fs;
      memcpy(p->client_key, desc->key, sizeof(p->client_key));
   }
   if (!p->client_vs || (!p->fs && !p->write_fs))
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
   mtr_tex *c, *d;
   mtr_pipe *e;
   uint32_t key;
   frame_begin(r);
   if (!targets_pick(r, &c, &d))
      return 1;
   key = state_key(r, 0, c ? rt_kind(c->fmt) : MTR_RT_NONE, d != NULL, (c ? c : d)->samples > 1,
         MTR_IMAGES_NONE);
   e = pipe_lookup(r, p->id, key);
   if (!e || retro_atomic_load_acquire_int(&e->status) != MTR_PS_EMPTY)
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
   if (r->wait_fixed)
      rdp_worker_wait(r->worker, jobs_done, r);
}

void vkr_client_push(vkr_renderer *r, vkr_program *p, const int ops[16], int flags, const float special[4])
{
   (void)r;
   memcpy(p->desc.ops, ops, sizeof(p->desc.ops));
   p->desc.flags = flags;
   memcpy(p->special, special, sizeof(p->special));
}

/* Its pipeline states stay in the table until the renderer goes: its id is
 * not given again */
void vkr_program_delete(vkr_renderer *r, vkr_program *p)
{
   if (!p)
      return;
   if (r->worker)
      rdp_worker_wait(r->worker, jobs_done, r);
   if (r->current == p)
      r->current = NULL;
   RELEASE(p->fs);
   if (p->owns_vs)
      RELEASE(p->client_vs);
   p->r = NULL;
   if (!p->in_pool)
      free(p);
}

void vkr_use(vkr_renderer *r, vkr_program *p)
{
   r->current = p;
   if (p && p->has_slot && p->slot_serial == r->serial)
      r->values = p->slot;
}

void vkr_values_raw(vkr_renderer *r, vkr_program *p, const void *v, size_t bytes)
{
   uint8_t *dst;
   if (bytes > sizeof(CombinerValues))
      return;
   frame_begin(r);
   /* nothing changed since this submission's: the GPU reads that one */
   if (!p->has_slot || p->slot_serial != r->serial || p->last_bytes != bytes || memcmp(&p->last, v, bytes))
   {
      dst = mtr_take(r, &r->cb, MTR_VALUES_BYTES, MTR_CB_ALIGN, &p->slot);
      if (!dst)
         return;
      memcpy(dst, v, bytes);
      if ((const void*)&p->last != v)
         memcpy(&p->last, v, bytes);
      p->last_bytes  = bytes;
      p->slot_serial = r->serial;
      p->has_slot    = 1;
   }
   r->values = p->slot;
}

void vkr_values(vkr_renderer *r, vkr_program *p, const CombinerValues *v) { vkr_values_raw(r, p, v, sizeof(*v)); }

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

/* The frame handed over: everything recorded committed, ahead of what the
 * frontend commits on the same queue. Nothing waits here. */
void vkr_present(vkr_renderer *r)
{
   frame_begin(r);
   if (window_image(r))
   {
      mtr_settle(r, r->f, 0);  /* (nothing was drawn into it) */
      submit(r);
      r->metal->set_texture(r->metal->handle, r->f->obj);
      r->presented_w = r->f->w;
      r->presented_h = r->f->h;
      r->window_wait = 1;
   }
   else
      submit(r);
   mtr_let_go(&r->up);
   mtr_let_go(&r->geo);
   r->open_valid = 0;
}

void vkr_present_upscaled(vkr_renderer *r, const vkr_upscaler_frame *u)
{
   (void)u;
   vkr_present(r);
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
   vkr_texture_init(r, h, fmt, samples, 1, 1, 0, 1, zero, sizeof(zero));
   return h;
}

/* The renderer's own rects' pipeline states, every one, made here */
static int create_quad_pipelines(vkr_renderer *r)
{
   unsigned kind, rt, depth, ms, mask;
   for (kind = DXQ_FS_COPY; kind < DXQ_COUNT; kind++)
      for (rt = 0; rt < MTR_RT_COUNT; rt++)
         for (depth = 0; depth < 2; depth++)
            for (ms = 0; ms < (r->cfg.msaa > 1 ? 2u : 1u); ms++)
               for (mask = 0; mask < 4; mask++)
               {
                  mtr_state s;
                  const int colour = kind == DXQ_FS_COPY || kind == DXQ_FS_COLOR_RESOLVE;
                  const int deep = kind == DXQ_FS_DEPTH_COPY || kind == DXQ_FS_DEPTH_RESOLVE;
                  if ((colour && (rt == MTR_RT_NONE || depth || mask)) || (deep && (rt != MTR_RT_NONE || !depth))
                        || (rt == MTR_RT_NONE && (!depth || mask)))
                     continue;
                  memset(&s, 0, sizeof(s));
                  s.no_rgb   = mask & 1u;
                  s.no_alpha = mask >> 1;
                  s.shape = 1;
                  s.rt    = rt;
                  s.depth = depth;
                  s.ms    = ms;
                  r->quad_pso[kind][rt][depth][ms][mask] = build_pipeline(r, r->quad_vs, r->quad_fs[kind], pack_state(&s), NULL);
                  if (!r->quad_pso[kind][rt][depth][ms][mask])
                     return 0;
               }
   return 1;
}

/* Queues one pipeline; at load, and only here, waits for room. */
static void prewarm_one(vkr_renderer *r, uint32_t prog, id vs, id fs, uint32_t key)
{
   mtr_pipe *e = pipe_lookup(r, prog, key);
   if (!e && r->strict)
      abort(); /* tools/ci: the table has no room for what is built at load */
   if (!e || retro_atomic_load_acquire_int(&e->status) != MTR_PS_EMPTY)
      return;
   while (!pipe_queue(r, e, NULL, vs, fs, key))
      rdp_worker_wait(r->worker, jobs_done, r);
}

/* ---- the cache: the states drawn with ---- */

#define MTR_CACHE_MAGIC 0x31524d56u /* "VMR1" */

typedef struct mtr_cache_header
{
   uint32_t magic, states;
} mtr_cache_header;

typedef struct mtr_cache_state
{
   uint32_t prog, key;
} mtr_cache_state;

/* the generic or special functions a pipeline's id and key name; 0: neither */
static int fixed_shaders(const vkr_renderer *r, uint32_t prog, uint32_t key, id *vs, id *fs)
{
   mtr_state s;
   unpack_state(key, &s);
   if (key >> 26 || s.images > MTR_IMAGES_WRITTEN || (s.images != MTR_IMAGES_NONE) != (r->cfg.n64_depth_compare != 0)
         || (s.ms && r->cfg.msaa <= 1) || s.src > 10 || s.dst > 10 || s.src_a > 10
         || s.dst_a > 10 || (s.rt == MTR_RT_NONE && !s.depth))
      return 0;
   if (prog == 0)
   {
      *vs = r->vs[s.shape ? VKR_VS_RECT : VKR_VS_TRIANGLE];
      *fs = r->generic_fs;
      return 1;
   }
   if ((prog & 0xffff0000u) == 0x80000000u && ((prog >> 8) & 0xff) < VKR_VS_COUNT && (prog & 0xff) < VKR_FS_COUNT)
   {
      /* (each is of a rect's vertices) */
      if (!s.shape || s.images == MTR_IMAGES_WRITTEN)
         return 0;
      *vs = r->vs[(prog >> 8) & 0xff];
      *fs = r->special_fs[prog & 0xff];
      return 1;
   }
   return 0;
}

/* The generic and special pipelines before the first frame, so no draw with
 * them compiles, waits or is left out: for every state of vkr_states.h, of
 * which a pipeline has the blending here, into each colour format a frame
 * buffer has, with depth and without, multisampled where that is on, and the
 * window; and for those an earlier session drew with. The system keeps what
 * it made of them for the next session. */
static void prewarm(vkr_renderer *r, const uint8_t *cache, size_t cache_size)
{
   mtr_cache_header h;
   vkr_draw_state_t d;
   vkr_draw_target_t t;
   unsigned target, at, i;
   int draws;

   if (cache && cache_size >= sizeof(h))
   {
      memcpy(&h, cache, sizeof(h));
      if (h.magic == MTR_CACHE_MAGIC && h.states <= MTR_MAX_PIPELINES
            && cache_size == sizeof(h) + (size_t)h.states * sizeof(mtr_cache_state))
      {
         r->states_lent = h.states;
         for (i = 0; i < h.states; i++)
         {
            mtr_cache_state c;
            id vs, fs;
            memcpy(&c, cache + sizeof(h) + (size_t)i * sizeof(c), sizeof(c));
            if (fixed_shaders(r, c.prog, c.key, &vs, &fs))
               prewarm_one(r, c.prog, vs, fs, c.key);
         }
      }
   }
   for (target = 0; vkr_draw_target_at(target, r->cfg.msaa > 1, &t); target++)
      for (draws = VKR_DRAWS_GENERIC; draws <= VKR_DRAWS_COPIES; draws++)
         for (at = 0; vkr_draw_state_at(at, VKR_KEYS_BLEND | VKR_KEYS_RECTS, draws, &t, &d); at++)
         {
            const int rect = d.shape == VKR_SHAPE_RECTS;
            const unsigned rt = t.mono ? MTR_RT_R8 : MTR_RT_RGBA8;
            const unsigned images = r->cfg.n64_depth_compare ? MTR_IMAGES_KEPT : MTR_IMAGES_NONE;
            uint32_t key;
            r->enable[VKR_CAP_BLEND]      = d.blend;
            r->blend_src = r->blend_src_a = d.src;
            r->blend_dst = r->blend_dst_a = d.dst;
            key = state_key(r, rect, rt, t.depth, t.ms, images);
            if (draws != VKR_DRAWS_GENERIC)
            {
               for (i = draws == VKR_DRAWS_SHADOW ? 0 : 1; i < (draws == VKR_DRAWS_SHADOW ? 1u : (unsigned)VKR_FS_COUNT); i++)
                  prewarm_one(r, special_id(vkr_specials[i][0], vkr_specials[i][1]), r->vs[vkr_specials[i][0]],
                        r->special_fs[vkr_specials[i][1]], key);
               continue;
            }
            prewarm_one(r, 0, r->vs[rect ? VKR_VS_RECT : VKR_VS_TRIANGLE], r->generic_fs, key);
            if (images != MTR_IMAGES_NONE)
               prewarm_one(r, 0, r->vs[rect ? VKR_VS_RECT : VKR_VS_TRIANGLE], r->generic_fs,
                     state_key(r, rect, rt, t.depth, t.ms, MTR_IMAGES_WRITTEN));
         }
   r->enable[VKR_CAP_BLEND] = 0;
   r->blend_src = r->blend_dst = r->blend_src_a = r->blend_dst_a = 0;
   rdp_worker_wait(r->worker, jobs_done, r);
}

static int gpu_family(const vkr_renderer *r, long family)
{
   return mtr_responds(r->dev, "supportsFamily:")
      && MTR_SEND(BOOL, (id, SEL, long))(r->dev, MTR_SEL("supportsFamily:"), family) != 0;
}

static void find_caps(vkr_renderer *r)
{
   unsigned count;
   r->packed16 = TARGET_OS_IPHONE || gpu_family(r, MTR_FAMILY_APPLE1);
   r->caps.max_texture_size = !TARGET_OS_IPHONE || gpu_family(r, MTR_FAMILY_APPLE3) ? 16384 : 8192;
   r->caps.max_anisotropy = 16.f;
   r->caps.max_line_width = 0.f; /* (every line a quad: they are one pixel wide) */
   r->caps.max_samples = 1;
   /* The N64's own depth compare: a fragment reads what its pixel has in the
    * depth images, which Apple's GPUs keep at hand and no other Metal GPU
    * does. (Nor are the images multisampled.) */
   if (r->cfg.n64_depth_compare && !gpu_family(r, MTR_FAMILY_APPLE1))
      r->cfg.n64_depth_compare = 0;
   if (r->cfg.n64_depth_compare)
      r->cfg.msaa = 0;
   for (count = r->cfg.n64_depth_compare ? 1 : 8; count > 1; count >>= 1)
      if (MTR_SEND(BOOL, (id, SEL, mtr_uint))(r->dev, MTR_SEL("supportsTextureSampleCount:"), count))
      {
         r->caps.max_samples = (int)count;
         break;
      }
   if (r->cfg.msaa > r->caps.max_samples)
      r->cfg.msaa = r->caps.max_samples > 1 ? r->caps.max_samples : 0;
   /* (three samples, or five, are none) */
   while (r->cfg.msaa > 1 && !MTR_SEND(BOOL, (id, SEL, mtr_uint))(r->dev, MTR_SEL("supportsTextureSampleCount:"),
            (mtr_uint)r->cfg.msaa))
      r->cfg.msaa--;
   if (mtr_responds(r->dev, "recommendedMaxWorkingSetSize"))
   {
      const uint64_t most = MTR_SEND(uint64_t, (id, SEL))(r->dev, MTR_SEL("recommendedMaxWorkingSetSize"));
      const uint64_t used = mtr_responds(r->dev, "currentAllocatedSize")
         ? MTR_SEND(mtr_uint, (id, SEL))(r->dev, MTR_SEL("currentAllocatedSize")) : 0;
      r->caps.memory_budget = most > used ? most - used : 0;
   }
}

static int create_states(vkr_renderer *r)
{
   static const mtr_uint compares[4] = { 7, 3, 1, 7 }; /* always, less or equal, less */
   unsigned k, w, key;
   for (k = 0; k < 4; k++)
      for (w = 0; w < 2; w++)
      {
         id desc = mtr_make("MTLDepthStencilDescriptor");
         mtr_set_uint(desc, "setDepthCompareFunction:", compares[k]);
         mtr_set_bool(desc, "setDepthWriteEnabled:", (int)w);
         r->depth_state[k][w] = mtr_send_id(r->dev, "newDepthStencilStateWithDescriptor:", desc);
         mtr_release(desc);
         if (!r->depth_state[k][w])
            return 0;
      }
   /* every sampler a texture can ask for, but the anisotropic ones */
   for (key = 0; key < 256; key++)
      if ((key >> 3) % 4u != 3 && (key >> 5) % 4u != 3 && !(r->samplers[key] = make_sampler(r, key, 0.f)))
         return 0;
   r->sel.set_pipeline     = MTR_SEL("setRenderPipelineState:");
   r->sel.set_depth        = MTR_SEL("setDepthStencilState:");
   r->sel.set_viewport     = MTR_SEL("setViewport:");
   r->sel.set_scissor      = MTR_SEL("setScissorRect:");
   r->sel.set_cull         = MTR_SEL("setCullMode:");
   r->sel.set_clip         = MTR_SEL("setDepthClipMode:");
   r->sel.set_bias         = MTR_SEL("setDepthBias:slopeScale:clamp:");
   r->sel.set_blend_color  = MTR_SEL("setBlendColorRed:green:blue:alpha:");
   r->sel.vertex_buffer    = MTR_SEL("setVertexBuffer:offset:atIndex:");
   r->sel.vertex_offset    = MTR_SEL("setVertexBufferOffset:atIndex:");
   r->sel.fragment_buffer  = MTR_SEL("setFragmentBuffer:offset:atIndex:");
   r->sel.fragment_offset  = MTR_SEL("setFragmentBufferOffset:atIndex:");
   r->sel.fragment_texture = MTR_SEL("setFragmentTexture:atIndex:");
   r->sel.fragment_sampler = MTR_SEL("setFragmentSamplerState:atIndex:");
   r->sel.draw             = MTR_SEL("drawPrimitives:vertexStart:vertexCount:");
   r->sel.draw_indexed     = MTR_SEL("drawIndexedPrimitives:indexCount:indexType:indexBuffer:indexBufferOffset:");
   r->sel.status           = MTR_SEL("status");
   return 1;
}

static int create_pools(vkr_renderer *r)
{
   unsigned k;
   float *flips;
   r->geo.bytes = MTR_GEO_BYTES;
   r->cb.bytes  = MTR_CB_BYTES;
   r->up.bytes  = MTR_UP_BYTES;
   if (getenv("GLIDEN64_RING_BYTES"))
   {
      /* tools/ci: small enough to go round many times in a short test */
      const size_t want = ((size_t)strtoul(getenv("GLIDEN64_RING_BYTES"), NULL, 0) & ~(size_t)65535u) / 2;
      if (want >= 32u * 1024 && want < MTR_CB_BYTES)
         r->geo.bytes = r->cb.bytes = want;
      else if (want >= MTR_CB_BYTES && want < MTR_GEO_BYTES)
         r->geo.bytes = want;
   }
   for (k = 0; k < MTR_GEO_CHUNKS; k++)
      if (!chunk_add(r, &r->geo))
         return 0;
   for (k = 0; k < MTR_CB_CHUNKS; k++)
      if (!chunk_add(r, &r->cb))
         return 0;
   for (k = 0; k < MTR_UP_CHUNKS; k++)
      if (!chunk_add(r, &r->up))
         return 0;
   if (!(r->flip = buffer_new(r, 2 * MTR_CB_ALIGN)) || !(flips = (float*)mtr_send(r->flip, "contents")))
      return 0;
   memset(flips, 0, 2 * MTR_CB_ALIGN);
   flips[0] = 1.f;
   flips[MTR_CB_ALIGN / sizeof(float)] = -1.f;
   return 1;
}

static void destroy(vkr_renderer *r, void **cache, size_t *size, int *changed);

vkr_renderer *vkr_create_metal(const struct retro_hw_render_interface_metal *metal, const vkr_shader_config *cfg,
      const void *cache, size_t cache_size)
{
   vkr_renderer *r;
   id pool;
   unsigned i, mask;
   int ok = 0;

   if (!metal || !metal->device || !metal->command_queue)
      return NULL;
   r = (vkr_renderer*)calloc(1, sizeof(*r));
   if (!r)
      return NULL;
   pool = mtr_pool_new();
   r->backend = VKR_BACKEND_METAL;
   r->metal   = metal;
   r->dev     = mtr_retain((id)metal->device);
   r->queue   = mtr_retain((id)metal->command_queue);
   r->cfg     = *cfg;
   r->cfg.interlock = r->cfg.depth_targets = r->cfg.writers = r->cfg.ms_resolved = 0;
   r->force_generic = getenv("GLIDEN64_VULKAN") != NULL && strcmp(getenv("GLIDEN64_VULKAN"), "generic") == 0;
   r->strict     = getenv("GLIDEN64_VULKAN_STRICT") != NULL;
   r->wait_fixed = getenv("PARALLEL_RDP_TEST_WAIT_PIPELINES") != NULL;
   r->serial     = 1;
   mpsc_stack_init(&r->job_free_returned);
   retro_atomic_int_init(&r->job_count, 0);
   find_caps(r);

   r->images         = (mtr_image*)calloc(MTR_MAX_IMAGES, sizeof(mtr_image));
   r->image_free     = (uint32_t*)malloc(MTR_MAX_IMAGES * sizeof(uint32_t));
   r->fbos           = (mtr_fbo*)calloc(MTR_MAX_FBOS, sizeof(mtr_fbo));
   r->fbo_free       = (uint32_t*)malloc(MTR_MAX_FBOS * sizeof(uint32_t));
   r->stock          = (mtr_tex*)calloc(MTR_MAX_STOCK, sizeof(mtr_tex));
   r->jobs           = (mtr_job*)calloc(MTR_MAX_JOBS, sizeof(mtr_job));
   r->pipes          = (mtr_pipe*)calloc(MTR_MAX_PIPELINES, sizeof(mtr_pipe));
   r->programs       = (vkr_program*)calloc(MTR_MAX_PROGRAMS, sizeof(vkr_program));
   r->scratch        = malloc(air_scratch_size());
   r->worker_scratch = malloc(air_scratch_size());
   if (!r->images || !r->image_free || !r->fbos || !r->fbo_free || !r->stock || !r->jobs || !r->pipes || !r->programs
         || !r->scratch || !r->worker_scratch || !spv_init(&r->spv) || !spv_init(&r->worker_spv))
      goto end;
   for (i = MTR_MAX_IMAGES - 1; i > 0; i--)
      r->image_free[r->n_image_free++] = i;
   for (i = MTR_MAX_FBOS - 1; i > 0; i--)
      r->fbo_free[r->n_fbo_free++] = i;
   for (i = 0; i < MTR_MAX_JOBS; i++)
   {
      r->jobs[i].node.next = r->job_free;
      r->job_free = &r->jobs[i].node;
   }
   for (i = 0; i < MTR_MAX_PIPELINES; i++)
      retro_atomic_int_init(&r->pipes[i].status, MTR_PS_EMPTY);

   /* one frame for each index of the mask: the highest bit set, plus one */
   for (mask = metal->get_sync_index_mask(metal->handle); mask; mask >>= 1)
      r->n_frames++;
   if (r->n_frames < 1)
      r->n_frames = 1;
   if (r->n_frames > MTR_MAX_FRAMES)
      r->n_frames = MTR_MAX_FRAMES;
   r->window_wait = 1;
   r->f = &r->frames[0];

   /* GL's defaults, which the plugins rely on until they set their own */
   r->sc[2] = r->sc[3] = 32767;
   r->vp[2] = r->vp[3] = 1.f;
   r->depth_write_on = 1;

   if (!create_states(r) || !create_pools(r) || !create_shaders(r) || !depth_compare_taken(r, cfg->msaa)
         || !create_quad_pipelines(r))
      goto end;
   r->caps.n64_depth_compare = r->cfg.n64_depth_compare;
   r->dummy_color = make_dummy(r, VKR_FMT_RGBA8, 1);
   r->dummy_uint  = make_dummy(r, VKR_FMT_R32UI, 1);
   r->dummy_depth = make_dummy(r, VKR_FMT_R32F, 1);
   r->dummy_ms    = r->cfg.msaa > 1 ? make_dummy(r, VKR_FMT_RGBA8, (unsigned)r->cfg.msaa) : 0;
   {
      /* depth outside the range brought into it: macOS 10.11, iOS 11 */
      mtr_tex *t = &r->images[r->dummy_color].t;
      if (!t->obj)
         goto end;
      set_targets(r, t, NULL, NULL);
      r->has_clip_mode = mtr_responds(r->enc, "setDepthClipMode:");
      end_pass(r);
   }

   r->worker = rdp_worker_new(NULL, pipeline_work, r, 0);
   if (!r->worker)
      goto end;
   prewarm(r, (const uint8_t*)cache, cache_size);
   ok = 1;

end:
   mtr_pool_drain(pool);
   if (!ok)
   {
      if (log_cb)
         log_cb(RETRO_LOG_ERROR, "Metal: the renderer could not be made\n");
      destroy(r, NULL, NULL, NULL);
      return NULL;
   }
   return r;
}

/* Nothing is waited for but the worker: the command buffers in flight keep
 * what they use until they are done. */
static void destroy(vkr_renderer *r, void **cache, size_t *size, int *changed)
{
   unsigned i, a, b, c, d;
   id vs, fs;
   if (cache)
   {
      *cache = NULL;
      *size = 0;
      *changed = 0;
   }
   if (!r)
      return;
   rdp_worker_free(r->worker);
   submit(r);
   for (; r->flight_tail != r->flight_head; r->flight_tail++)
      mtr_release(r->flights[r->flight_tail % MTR_MAX_FLIGHTS].cmd);
   r->metal->set_texture(r->metal->handle, NULL);
   if (cache && r->pipes)
   {
      mtr_cache_header h;
      uint8_t *data;
      h.magic  = MTR_CACHE_MAGIC;
      h.states = 0;
      for (i = 0; i < MTR_MAX_PIPELINES; i++)
         if (r->pipes[i].pso && fixed_shaders(r, r->pipes[i].prog, r->pipes[i].key, &vs, &fs))
            h.states++;
      data = (uint8_t*)malloc(sizeof(h) + (size_t)h.states * sizeof(mtr_cache_state));
      if (data)
      {
         uint8_t *at = data + sizeof(h);
         memcpy(data, &h, sizeof(h));
         for (i = 0; i < MTR_MAX_PIPELINES; i++)
            if (r->pipes[i].pso && fixed_shaders(r, r->pipes[i].prog, r->pipes[i].key, &vs, &fs))
            {
               mtr_cache_state one;
               one.prog = r->pipes[i].prog;
               one.key  = r->pipes[i].key;
               memcpy(at, &one, sizeof(one));
               at += sizeof(one);
            }
         *cache   = data;
         *size    = (size_t)(at - data);
         *changed = h.states != r->states_lent;
      }
   }
   if (r->pipes)
      for (i = 0; i < MTR_MAX_PIPELINES; i++)
         mtr_release(r->pipes[i].pso);
   for (a = 0; a < DXQ_COUNT; a++)
      for (b = 0; b < MTR_RT_COUNT; b++)
         for (c = 0; c < 2; c++)
            for (d = 0; d < 2; d++)
               for (i = 0; i < 4; i++)
                  mtr_release(r->quad_pso[a][b][c][d][i]);
   if (r->programs)
      for (i = 0; i < r->n_programs; i++)
         if (r->programs[i].r)
         {
            mtr_release(r->programs[i].fs);
            if (r->programs[i].owns_vs)
               mtr_release(r->programs[i].client_vs);
         }
   if (r->images)
      for (i = 0; i < MTR_MAX_IMAGES; i++)
      {
         mtr_release(r->images[i].t.obj);
         mtr_release(r->images[i].copy.obj);
      }
   for (i = 0; i < r->n_stock; i++)
      mtr_release(r->stock[i].obj);
   for (i = 0; i < MTR_MAX_FRAMES; i++)
      mtr_release(r->frames[i].obj);
   for (i = 0; i < 256 + MTR_MAX_ANISO; i++)
      mtr_release(r->samplers[i]);
   for (i = 0; i < 4; i++)
   {
      mtr_release(r->depth_state[i][0]);
      mtr_release(r->depth_state[i][1]);
   }
   mtr_release(r->no_images[0].obj);
   mtr_release(r->no_images[1].obj);
   free_shaders(r);
   for (i = 0; i < MTR_MAX_CHUNKS; i++)
   {
      mtr_release(r->geo.chunks[i].buf);
      mtr_release(r->cb.chunks[i].buf);
      mtr_release(r->up.chunks[i].buf);
   }
   mtr_release(r->flip);
   mtr_release(r->queue);
   mtr_release(r->dev);
   spv_free(&r->spv);
   spv_free(&r->worker_spv);
   air_blob_free(&r->blob);
   air_blob_free(&r->worker_blob);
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
   free(r);
}

void vkr_destroy(vkr_renderer *r) { destroy(r, NULL, NULL, NULL); }

/* The states drawn with, handed back for the next session's renderer */
void *vkr_destroy_taking_cache(vkr_renderer *r, size_t *size, int *changed)
{
   void *cache = NULL;
   destroy(r, &cache, size, changed);
   return cache;
}

#endif
