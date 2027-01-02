/* The vkr_* renderer on the frontend's deko3d device. C89.
 *
 * The shaders are the Vulkan backend's SPIR-V, made Maxwell machine code
 * by spv_maxwell.c, or the Switch 2's by uam2 (spv_drako3d.c): GLideN64, Glide64, Rice and glN64 draw the same here
 * as they do there. deko3d has no pipelines, so a draw never waits for
 * one: a combiner's own shader is made on a worker thread, straight into
 * the GPU's code memory, while the generic one draws in its place, and
 * the specials, the generic one and the renderer's own are made at
 * creation.
 *
 * Everything the GPU reads from here is written once, in its final form,
 * where it reads it: vertices, indices, uniforms and texels go into one
 * ring of uncached memory, and a texture decoded into the ring
 * (vkr_texture_lend) is copied from there by the GPU. What Vulkan's views
 * read differently, deko3d's descriptors do too: no texel is converted.
 *
 * The core has a queue of its own. What is recorded is handed to it as a
 * submission: a list of copies and first clears, which run ahead, and the
 * list of draws. Each has a fence, polled when room is needed: memory of
 * the ring, of the command lists, of images and descriptors let go is used
 * again when the submissions that may read it are done. deko3d invalidates
 * the GPU's caches at the start of each, so what the CPU wrote before is
 * seen.
 *
 * The waits there are, all for the GPU to be done with something: the
 * frontend's for the window image of a sync index (wait_sync_index), the
 * oldest submission where the ring, the command memory or the list of
 * submissions is full, a readback the caller says it needs now, and
 * vkr_destroy.
 *
 * All images keep GL's rows, the bottom one first (dk_renderer.h). */

#ifdef HAVE_DEKO3D

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <libretro.h>
#include <retro_atomic.h>
#include <queues/mpsc_stack.h>
#include <rdp_worker.h>

#ifdef HAVE_DEKO3D_VULKAN
/* beside Vulkan's: vkr_dispatch.c calls these */
#define VKR_NAME(n) vkr_dk_##n
#include "../D3DContext/vkr_names.h"
#endif
#include "../D3DContext/vkr_backend.h"
#include "dk_baked.h"
#include "dk_kept.h"
#include "dk_library.h"
#include "dk_renderer.h"
#ifdef __SWITCH2__
#include "spv_drako3d.h"
#else
#include "spv_maxwell.h"
#endif
#include "../D3DContext/dx_quads.h"

/* ---- capacity: fixed at creation ---- */
#define DKR_MAX_IMAGES      8192
#define DKR_MAX_FBOS        4096
#define DKR_MAX_STOCK       1024
#define DKR_MAX_PROGRAMS    4096
#define DKR_MAX_JOBS        512
#define DKR_MAX_FRAMES      8
#define DKR_MAX_DESCRIPTORS 16384
#define DKR_MAX_RETIRED     16384
#define DKR_MAX_BLOCKS      96
#define DKR_MAX_EXTENTS     8192
#define DKR_MAX_SUBMISSIONS 16
#define DKR_RING_BYTES      (48u * 1024 * 1024)
#define DKR_CODE_BYTES      (12u * 1024 * 1024)
#define DKR_CMD_CHUNK       (128u * 1024)
#define DKR_CMD_CHUNKS      96
/* a submission is handed over before it has taken all command memory */
#define DKR_CMD_CHUNKS_ONE  40
/* and before one of its lists has more pieces than deko3d keeps the memory
 * of: 62 of 16 bytes, two for a full barrier and one for a chunk. What is
 * past that kilobyte dkCmdBufClear loses, until the program ends */
#define DKR_PIECES_ONE      44
#define DKR_BLOCK_BYTES     (16u * 1024 * 1024)
#define DKR_VALUES_BYTES    (((unsigned)sizeof(CombinerValues) + 255u) & ~255u)
#define DKR_PUSH_BYTES      256u

/* samplers: filters, wraps and whether there are levels, all made at load;
 * then the anisotropic ones asked for */
#define DKR_SAMPLERS_PLAIN  144
#define DKR_SAMPLERS_ANISO  64
#define DKR_SAMPLERS        (DKR_SAMPLERS_PLAIN + DKR_SAMPLERS_ANISO)

/* combined image samplers keep their SPIR-V bindings as texture ids */
#define DKR_TEXTURES   VKR_BIND_COUNT

/* where a piece of device memory is */
typedef struct dkr_place
{
   uint16_t dkr_block;     /* plus one; 0 none */
   uint32_t dkr_offset;
   uint32_t dkr_bytes;
} dkr_place;

/* deko3d's block and the storage it is on, from malloc(): deko3d ends the
 * process where it can't allocate any itself */
typedef struct dkr_memory
{
   struct dkr_memory *dkr_next;
   DkMemBlock dkr_block;
   void      *dkr_storage;
} dkr_memory;

typedef struct dkr_block
{
   DkMemBlock dkr_mem;
   uint32_t   dkr_bytes;
   uint8_t    dkr_depth;   /* of compressed images: those never share a
                            * block with others, their pages being of
                            * another kind */
} dkr_block;

typedef struct dkr_extent
{
   uint16_t dkr_block;     /* its index */
   uint32_t dkr_offset;
   uint32_t dkr_bytes;
} dkr_extent;

/* an image and what the GPU knows it by */
typedef struct dkr_store
{
   DkImage   dkr_dk;
   dkr_place dkr_at;
   uint16_t  dkr_w, dkr_h;
   uint16_t  dkr_desc;     /* its descriptor, 0 none */
   uint16_t  dkr_desc_rw;  /* as a storage image */
   uint8_t   dkr_levels;
   uint8_t   dkr_made;
   int       dkr_fmt;
   /* in which submission it was last used by a draw, before which
    * barriers of that */
   uint32_t  dkr_used;
   uint32_t  dkr_drawn_epoch, dkr_read_epoch, dkr_full_epoch;
} dkr_store;

typedef struct dkr_image
{
   dkr_store dkr_s;
   uint8_t   dkr_live, dkr_attached;
   uint16_t  dkr_sampler;
   int       dkr_mag, dkr_min, dkr_mip, dkr_wrap_s, dkr_wrap_t;
   float     dkr_max_lod, dkr_aniso;
} dkr_image;

typedef struct dkr_fbo
{
   unsigned dkr_color, dkr_depth;
   uint8_t  dkr_live;
} dkr_fbo;

/* let go, and free once submission dkr_after is done */
typedef struct dkr_retired
{
   dkr_place dkr_at;
   uint16_t  dkr_desc, dkr_desc_rw;
   uint8_t   dkr_depth;
   uint32_t  dkr_after;
} dkr_retired;

typedef struct dkr_submission
{
   DkFence  dkr_fence;
   uint32_t dkr_serial;
   uint64_t dkr_ring_end;
} dkr_submission;

typedef struct dkr_shader
{
   DkShader dkr_dk;
   uint32_t dkr_textures, dkr_images;
} dkr_shader;

typedef struct dkr_layout
{
   DkVtxAttribState dkr_attribs[8];
   unsigned dkr_count;
   uint32_t dkr_stride;
} dkr_layout;

enum { DKR_FS_EMPTY = 0, DKR_FS_PENDING, DKR_FS_READY, DKR_FS_FAILED };

struct vkr_program
{
   vkr_renderer *r;
   vkr_combiner_desc desc;
   int  vs_kind, fs_kind;
   int  is_special;
   int  is_client;
   const dkr_shader *client_vs;
   const dkr_layout *client_layout;
   dkr_shader own_vs;
   dkr_layout own_layout;
   vkr_client_writer write_fs;
   int  client_key[VKR_CLIENT_KEY];
   vkr_program *fallback;
   float special[4];
   /* published by the worker: its own fragment shader */
   dkr_shader fs;
   retro_atomic_int_t status;
   /* the values this submission: where in the ring, and a copy to compare */
   CombinerValues last;
   size_t    last_bytes;
   DkGpuAddr slot;
   uint32_t  slot_serial;
   int       has_slot;
   int       in_pool;
};

typedef struct dkr_job
{
   mpsc_stack_node_t node;
   vkr_program *program;
} dkr_job;

struct vkr_readback
{
   uint8_t    backend;   /* first: vkr_dispatch.c reads it */
   DkMemBlock dkr_mem;
   uint32_t   dkr_bytes;
   uint32_t   dkr_serial;    /* the submission the copy is in */
   int        dkr_pending;
};

/* a command list being recorded */
typedef struct dkr_list
{
   DkCmdBuf dkr_cmd;
   int      dkr_begun;
} dkr_list;

struct vkr_renderer
{
   uint8_t backend;               /* first: vkr_dispatch.c reads it */
   const struct retro_hw_render_interface_deko3d *dk;
   DkDevice dev;
   DkQueue  queue;
   dkr_memory *memory;
   vkr_shader_config cfg;
   vkr_caps caps;

   /* shaders */
   void *scratch;                 /* the translator's, this thread's */
   void *worker_scratch;          /* the worker's */
   spv_module spv, worker_spv;
   dkk_store kept;                /* the combiners' own shaders: the worker's */
#ifndef __SWITCH2__
   mxw_bindings bindings;
#endif
   DkMemBlock code;
   uint8_t *code_cpu;
   retro_atomic_int_t code_at;
   uint32_t warp_scratch;
   dkr_shader vs[VKR_VS_COUNT];
   dkr_shader generic_fs;
   dkr_shader special_fs[VKR_FS_COUNT];
   dkr_shader quad_vs, quad_fs[DXQ_COUNT];
   dkr_layout layout_tri, layout_rect;

   /* device memory for images */
   dkr_block  blocks[DKR_MAX_BLOCKS];
   unsigned   n_blocks, grown;
   int        reserving;
   dkr_extent *extents;
   unsigned   n_extents;

   /* objects */
   dkr_image *images;
   uint32_t  *image_free;
   unsigned   n_image_free;
   dkr_fbo   *fbos;
   uint32_t  *fbo_free;
   unsigned   n_fbo_free;
   dkr_store *stock;
   unsigned   n_stock;
   vkr_shape_made_t shape_made;
   void *shape_made_ctx;
   unsigned dummy_color, dummy_uint, dummy_depth, dummy_storage;

   /* descriptors, uniforms pushed */
   DkMemBlock tables;
   DkImageDescriptor   *image_desc;
   DkSamplerDescriptor *sampler_desc;
   DkGpuAddr image_desc_gpu, sampler_desc_gpu, push_gpu;
   uint16_t *desc_free;
   unsigned  n_desc_free;
   struct { uint32_t key; float aniso; } aniso[DKR_SAMPLERS_ANISO];
   unsigned  n_aniso;
   unsigned  point_clamp, linear_clamp;

   /* what was let go: a ring */
   dkr_retired *retired;
   unsigned   retired_first, n_retired;

   /* the ring: offsets that only grow, of memory used round and round */
   DkMemBlock ring;
   uint8_t   *ring_cpu;
   DkGpuAddr  ring_gpu;
   uint64_t   ring_bytes;
   uint64_t   ring_head, ring_tail;
   uint64_t   geo_pending, lend_pending; /* the first room given and not used yet */

   /* command lists */
   DkMemBlock cmd_mem;
   uint32_t   chunk_serial[DKR_CMD_CHUNKS]; /* the submission it was for */
   unsigned   chunk_next, chunks_taken;
   unsigned   pieces;             /* of the lists being recorded, together */
   dkr_list   draws, copies;
   dkr_submission submissions[DKR_MAX_SUBMISSIONS];
   unsigned   n_submissions, first_submission;
   uint32_t   serial;             /* of what is recorded now */
   uint32_t   done;               /* and the last the GPU is done with */

   /* frames */
   dkr_store window[DKR_MAX_FRAMES];
   unsigned  n_frames;
   dkr_store *win;
   int       window_wait;         /* a frame was handed over: wait for the next index */
   unsigned  window_w, window_h, presented_w, presented_h;

   /* the worker */
   rdp_worker_t *worker;
   dkr_job *jobs;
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
   DkGpuAddr values;
   int depth_ro;
   float jitter[2];
   uint64_t vb_offset, ib_offset;
   uint32_t vb_bytes;
   uint64_t open_at, open_end;
   int open_valid;
   int force_generic;

   /* what the list of draws has set: forgotten with each submission */
   int dirty_targets, dirty_vp;
   const dkr_store *set_color, *set_depth;
   DkGpuAddr set_values;
   const dkr_shader *set_vs, *set_fs;
   const dkr_layout *set_layout;
   uint32_t set_textures[DKR_TEXTURES];
   uint32_t set_images[2];
   uint32_t set_blend, set_mask, set_raster, set_depth_state;
   float set_blend_color[4], set_bias[2], set_line_width;
   int set_index;
   vkr_push push;        /* what the push block has */
   int push_valid;
   uint32_t epoch;       /* a barrier for fragments ends one */
   uint32_t full_epoch;  /* and one for everything */
   int copied;           /* copies recorded among the draws, not waited for */
   int cleared;          /* and clears among the copies */
   int uploaded;         /* and copies there, since a barrier */
   int read_by_cpu;      /* a readback is recorded */
};

#define DKR_NOTHING ((uint64_t)-1)

static void submit(vkr_renderer *r);

int dkr_have_library(void)
{
#define DKR_HAVE(name) && name
   return 1 DKR_LIBRARY(DKR_HAVE);
#undef DKR_HAVE
}

/* The barrier that has every engine wait for all the others: one for
 * fragments or primitives does not have the 3D engine wait for a copy */
static void full_barrier(vkr_renderer *r, DkCmdBuf cmd, uint32_t flags)
{
   dkCmdBufBarrier(cmd, DkBarrier_Full, flags);
   r->pieces += 2;
}

/* ---- formats ---- */

typedef struct dkr_format
{
   DkImageFormat dkr_dk;
   uint8_t dkr_bpp;        /* as the caller gives it, and as the image has it */
   uint8_t dkr_swizzle[4]; /* DkImageSwizzle */
} dkr_format;

#define DKR_R DkImageSwizzle_Red
#define DKR_G DkImageSwizzle_Green
#define DKR_B DkImageSwizzle_Blue
#define DKR_A DkImageSwizzle_Alpha
#define DKR_1 DkImageSwizzle_One

/* by VKR_FMT_*. deko3d names a packed format from its lowest bits up: the
 * 4444 ones have the channels in the descriptor's order */
static const dkr_format dkr_formats[VKR_FMT_COUNT] = {
   { DkImageFormat_RGBA8_Unorm,  4, { DKR_R, DKR_G, DKR_B, DKR_A } }, /* NONE */
   { DkImageFormat_RGBA8_Unorm,  4, { DKR_R, DKR_G, DKR_B, DKR_A } }, /* RGBA8 */
   { DkImageFormat_RGBA8_Unorm,  4, { DKR_R, DKR_G, DKR_B, DKR_1 } }, /* RGB8 */
   { DkImageFormat_RGBA4_Unorm,  2, { DKR_A, DKR_B, DKR_G, DKR_R } }, /* RGBA4: red at the top */
   { DkImageFormat_A1BGR5_Unorm, 2, { DKR_R, DKR_G, DKR_B, DKR_A } }, /* RGB5A1: alpha at the bottom */
   { DkImageFormat_R8_Unorm,     1, { DKR_R, DKR_G, DKR_B, DKR_A } }, /* R8 */
   { DkImageFormat_R16_Float,    2, { DKR_R, DKR_G, DKR_B, DKR_A } }, /* R16F */
   { DkImageFormat_R32_Float,    4, { DKR_R, DKR_G, DKR_B, DKR_A } }, /* R32F */
   { DkImageFormat_R32_Uint,     4, { DKR_R, DKR_G, DKR_B, DKR_A } }, /* R32UI */
   { DkImageFormat_ZF32,         4, { DKR_R, DKR_G, DKR_B, DKR_A } }, /* DEPTH */
   { DkImageFormat_R16_Uint,     2, { DKR_R, DKR_G, DKR_B, DKR_A } }, /* R16UI */
   { DkImageFormat_R8_Unorm,     1, { DKR_R, DKR_R, DKR_R, DKR_1 } }, /* L8 */
   { DkImageFormat_R8_Unorm,     1, { DKR_R, DKR_R, DKR_R, DKR_R } }, /* I8 */
   { DkImageFormat_RG8_Unorm,    2, { DKR_R, DKR_R, DKR_R, DKR_G } }, /* LA8 */
   { DkImageFormat_BGR565_Unorm, 2, { DKR_R, DKR_G, DKR_B, DKR_A } }, /* RGB565: red at the top */
   { DkImageFormat_BGR5A1_Unorm, 2, { DKR_R, DKR_G, DKR_B, DKR_A } }, /* ARGB1555 */
   { DkImageFormat_RGBA4_Unorm,  2, { DKR_B, DKR_G, DKR_R, DKR_A } }, /* ARGB4444 */
   { DkImageFormat_BGRA8_Unorm,  4, { DKR_R, DKR_G, DKR_B, DKR_A } }  /* BGRA8 */
};

static int color_attachable(int fmt)
{
   return fmt == VKR_FMT_RGBA8 || fmt == VKR_FMT_RGB8 || fmt == VKR_FMT_R8;
}

/* ---- submissions: what the GPU is done with ---- */

static void mem_free(vkr_renderer *r, const dkr_place *at);

static dkr_submission *oldest(vkr_renderer *r)
{
   return r->n_submissions ? &r->submissions[r->first_submission] : NULL;
}

/* the oldest submission's memory to be used again */
static void submission_done(vkr_renderer *r)
{
   dkr_submission *s = oldest(r);
   r->done      = s->dkr_serial;
   r->ring_tail = s->dkr_ring_end;
   r->first_submission = (r->first_submission + 1) % DKR_MAX_SUBMISSIONS;
   r->n_submissions--;
   while (r->n_retired)
   {
      dkr_retired *q = &r->retired[r->retired_first];
      if (q->dkr_after > r->done)
         break;
      mem_free(r, &q->dkr_at);
      if (q->dkr_desc)
         r->desc_free[r->n_desc_free++] = q->dkr_desc;
      if (q->dkr_desc_rw)
         r->desc_free[r->n_desc_free++] = q->dkr_desc_rw;
      r->retired_first = (r->retired_first + 1) % DKR_MAX_RETIRED;
      r->n_retired--;
   }
}

/* those done, asked of their fences without waiting */
static void poll_done(vkr_renderer *r)
{
   while (r->n_submissions && dkFenceWait(&oldest(r)->dkr_fence, 0) == DkResult_Success)
      submission_done(r);
}

/* the oldest, waited for; 0 where there is none */
static int wait_oldest(vkr_renderer *r)
{
   if (!r->n_submissions)
      return 0;
   dkFenceWait(&oldest(r)->dkr_fence, -1);
   submission_done(r);
   return 1;
}

/* command memory, as deko3d asks for it */
static void add_commands(void *user, DkCmdBuf cmd, size_t least)
{
   vkr_renderer *r = (vkr_renderer*)user;
   (void)least; /* the longest thing recorded is a few kilobytes */
   for (;;)
   {
      unsigned k;
      for (k = 0; k < DKR_CMD_CHUNKS; k++)
      {
         unsigned at = (r->chunk_next + k) % DKR_CMD_CHUNKS;
         if (r->chunk_serial[at] <= r->done)
         {
            r->chunk_serial[at] = r->serial;
            r->chunk_next = (at + 1) % DKR_CMD_CHUNKS;
            r->chunks_taken++;
            r->pieces++;
            dkCmdBufAddMemory(cmd, r->cmd_mem, at * DKR_CMD_CHUNK, DKR_CMD_CHUNK);
            return;
         }
      }
      if (!wait_oldest(r))
         return;
   }
}

static DkCmdBuf list_begin(vkr_renderer *r, dkr_list *l)
{
   if (!l->dkr_begun)
   {
      dkCmdBufClear(l->dkr_cmd);
      add_commands(r, l->dkr_cmd, 0);
      l->dkr_begun = 1;
   }
   return l->dkr_cmd;
}

/* The list of draws, with what every draw relies on */
static DkCmdBuf draws(vkr_renderer *r)
{
   DkCmdBuf cmd = r->draws.dkr_cmd;
   if (!r->draws.dkr_begun)
   {
      DkBufExtents push;
      DkViewportSwizzle rows;
      list_begin(r, &r->draws);
      push.addr = r->push_gpu;
      push.size = DKR_PUSH_BYTES;
      dkCmdBufBindImageDescriptorSet(cmd, r->image_desc_gpu, DKR_MAX_DESCRIPTORS);
      dkCmdBufBindSamplerDescriptorSet(cmd, r->sampler_desc_gpu, DKR_SAMPLERS);
      dkCmdBufBindUniformBuffers(cmd, DkStage_Vertex, DKR_UBO_PUSH, &push, 1);
      dkCmdBufBindUniformBuffers(cmd, DkStage_Fragment, DKR_UBO_PUSH, &push, 1);
      dkCmdBufSetPrimitiveRestart(cmd, false, 0);
      /* clip space's y -1 is the first row, as GL has it: the device has it
       * the other way (dk_renderer.h) */
      rows.x = DkSwizzle_PositiveX;
      rows.y = DkSwizzle_NegativeY;
      rows.z = DkSwizzle_PositiveZ;
      rows.w = DkSwizzle_PositiveW;
      dkCmdBufSetViewportSwizzles(cmd, 0, &rows, 1);
      /* what the submission before drew is read by this one's, perhaps */
      dkCmdBufBarrier(cmd, DkBarrier_Fragments, DkInvalidateFlags_Image);
      r->dirty_targets = r->dirty_vp = 1;
      r->set_color = r->set_depth = NULL;
      r->set_values = 0;
      r->set_vs = r->set_fs = NULL;
      r->set_layout = NULL;
      memset(r->set_textures, 0xff, sizeof(r->set_textures));
      memset(r->set_images, 0xff, sizeof(r->set_images));
      r->set_blend = r->set_mask = r->set_raster = r->set_depth_state = 0xffffffffu;
      r->set_blend_color[0] = -1.f;
      r->set_bias[0] = r->set_bias[1] = -12345.f;
      r->set_line_width = -1.f;
      r->set_index = 0;
      r->push_valid = 0;
   }
   return cmd;
}

/* The list of copies and first clears, which runs before that of draws. It
 * may write what the submission before still draws with. */
static DkCmdBuf copies(vkr_renderer *r)
{
   if (!r->copies.dkr_begun)
   {
      list_begin(r, &r->copies);
      full_barrier(r, r->copies.dkr_cmd, 0);
      r->cleared = r->uploaded = 0;
   }
   return r->copies.dkr_cmd;
}

/* Everything recorded handed to the GPU. */
static void submit(vkr_renderer *r)
{
   dkr_submission *s;
   uint64_t end = r->ring_head;
   if (!r->draws.dkr_begun && !r->copies.dkr_begun)
      return;
   while (r->n_submissions >= DKR_MAX_SUBMISSIONS)
      wait_oldest(r);
   if (r->copies.dkr_begun)
   {
      /* what is drawn after reads them */
      full_barrier(r, r->copies.dkr_cmd, DkInvalidateFlags_Image);
      dkQueueSubmitCommands(r->queue, dkCmdBufFinishList(r->copies.dkr_cmd));
   }
   if (r->draws.dkr_begun)
   {
      /* the fence is the 3D engine's to signal, and the next submission's
       * draws read what was copied: neither waits for copies by itself */
      if (r->copied)
         full_barrier(r, r->draws.dkr_cmd, DkInvalidateFlags_Image);
      dkQueueSubmitCommands(r->queue, dkCmdBufFinishList(r->draws.dkr_cmd));
   }
   s = &r->submissions[(r->first_submission + r->n_submissions) % DKR_MAX_SUBMISSIONS];
   /* (the GPU's cache written out where the CPU reads what it wrote) */
   dkQueueSignalFence(r->queue, &s->dkr_fence, r->read_by_cpu != 0);
   dkQueueFlush(r->queue);
   /* room given and not used yet is the next submission's */
   if (r->geo_pending < end)
      end = r->geo_pending;
   if (r->lend_pending < end)
      end = r->lend_pending;
   s->dkr_serial   = r->serial;
   s->dkr_ring_end = end;
   r->n_submissions++;
   r->serial++;
   r->chunks_taken = 0;
   r->pieces = 0;
   r->draws.dkr_begun = r->copies.dkr_begun = 0;
   r->copied = r->read_by_cpu = 0;
   r->epoch++;
   r->full_epoch++;
}

/* The next frame's window image waited for, where one was handed over: the
 * frontend done with that of the sync index now */
static void frame_begin(vkr_renderer *r)
{
   unsigned idx;
   if (!r->window_wait)
      return;
   idx = r->dk->get_sync_index(r->dk->handle);
   r->dk->wait_sync_index(r->dk->handle);
   if (idx >= r->n_frames)
      idx = 0;
   r->win = &r->window[idx];
   r->window_wait = 0;
   poll_done(r);
}

/* ---- the ring ---- */

/* @bytes in a row at a multiple of @align; NULL if they cannot fit */
static uint8_t *ring_take(vkr_renderer *r, uint64_t bytes, uint64_t align, uint64_t *at)
{
   uint64_t p, in;
   if (bytes > r->ring_bytes / 4)
      return NULL;
   for (;;)
   {
      in = r->ring_head % r->ring_bytes;
      p  = r->ring_head - in;
      in = (in + align - 1) / align * align;
      if (in + bytes > r->ring_bytes)
      {
         /* round: from its start */
         p += r->ring_bytes;
         in = 0;
      }
      if (p + in + bytes - r->ring_tail <= r->ring_bytes)
         break;
      poll_done(r);
      if (p + in + bytes - r->ring_tail <= r->ring_bytes)
         break;
      if (!r->n_submissions)
      {
         /* the frame itself has filled it (never seen): what is recorded
          * goes, and is waited for */
         submit(r);
         if (!r->n_submissions)
            return NULL;
      }
      wait_oldest(r);
   }
   *at = p + in;
   r->ring_head = p + in + bytes;
   return r->ring_cpu + in;
}

static DkGpuAddr ring_addr(const vkr_renderer *r, uint64_t at) { return r->ring_gpu + at % r->ring_bytes; }

static void *geo_take(vkr_renderer *r, size_t bytes, size_t align, uint64_t *at)
{
   void *p;
   frame_begin(r);
   p = ring_take(r, bytes, align, at);
   if (p && r->geo_pending == DKR_NOTHING)
      r->geo_pending = *at;
   return p;
}

/* ---- device memory ---- */

static DkMemBlock make_memory(vkr_renderer *r, uint32_t bytes, uint32_t flags)
{
   const size_t page = DK_MEMBLOCK_ALIGNMENT;
   dkr_memory *m = (dkr_memory*)malloc(sizeof(*m));
   DkMemBlockMaker mk;
   if (!m)
      return NULL;
   bytes = (bytes + DK_MEMBLOCK_ALIGNMENT - 1) & ~(uint32_t)(DK_MEMBLOCK_ALIGNMENT - 1);
   m->dkr_storage = malloc((size_t)bytes + page - 1);
   if (!m->dkr_storage)
   {
      free(m);
      return NULL;
   }
   dkMemBlockMakerDefaults(&mk, r->dev, bytes);
   mk.flags   = flags;
   mk.storage = (void*)(((size_t)m->dkr_storage + page - 1) & ~(page - 1));
   m->dkr_block = dkMemBlockCreate(&mk);
   if (!m->dkr_block)
   {
      free(m->dkr_storage);
      free(m);
      return NULL;
   }
   m->dkr_next = r->memory;
   r->memory   = m;
   return m->dkr_block;
}

static void drop_memory(vkr_renderer *r, DkMemBlock block)
{
   dkr_memory **at = &r->memory, *m;
   while (*at && (*at)->dkr_block != block)
      at = &(*at)->dkr_next;
   m = *at;
   if (!block || !m)
      return;
   *at = m->dkr_next;
   dkMemBlockDestroy(block);
   free(m->dkr_storage);
   free(m);
}

/* ---- device memory for images ---- */

/* the free extents, kept in order of their place */
static void extent_drop(vkr_renderer *r, unsigned k)
{
   memmove(r->extents + k, r->extents + k + 1, (r->n_extents - k - 1) * sizeof(r->extents[0]));
   r->n_extents--;
}

static void extent_add(vkr_renderer *r, unsigned block, uint32_t offset, uint32_t bytes)
{
   unsigned k;
   dkr_extent *e = r->extents;
   if (!bytes)
      return;
   for (k = 0; k < r->n_extents; k++)
      if (e[k].dkr_block > block || (e[k].dkr_block == block && e[k].dkr_offset > offset))
         break;
   /* joined to the one before, the one after, or both */
   if (k && e[k - 1].dkr_block == block && e[k - 1].dkr_offset + e[k - 1].dkr_bytes == offset)
   {
      e[k - 1].dkr_bytes += bytes;
      if (k < r->n_extents && e[k].dkr_block == block && offset + bytes == e[k].dkr_offset)
      {
         e[k - 1].dkr_bytes += e[k].dkr_bytes;
         extent_drop(r, k);
      }
      return;
   }
   if (k < r->n_extents && e[k].dkr_block == block && offset + bytes == e[k].dkr_offset)
   {
      e[k].dkr_offset = offset;
      e[k].dkr_bytes += bytes;
      return;
   }
   if (r->n_extents >= DKR_MAX_EXTENTS)
      return; /* lost: there are more of them than images can leave */
   memmove(e + k + 1, e + k, (r->n_extents - k) * sizeof(e[0]));
   e[k].dkr_block  = (uint16_t)block;
   e[k].dkr_offset = offset;
   e[k].dkr_bytes  = bytes;
   r->n_extents++;
}

static int block_new(vkr_renderer *r, uint32_t bytes, int depth)
{
   dkr_block *b;
   if (r->n_blocks >= DKR_MAX_BLOCKS)
      return 0;
   b = &r->blocks[r->n_blocks];
   bytes = (bytes + DK_MEMBLOCK_ALIGNMENT - 1) & ~(uint32_t)(DK_MEMBLOCK_ALIGNMENT - 1);
   b->dkr_mem = make_memory(r, bytes, DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image);
   if (!b->dkr_mem)
      return 0;
   b->dkr_bytes = bytes;
   b->dkr_depth = (uint8_t)depth;
   if (!r->reserving)
      r->grown++;
   extent_add(r, r->n_blocks, 0, bytes);
   r->n_blocks++;
   return 1;
}

/* the smallest free extent it fits in */
static int mem_take(vkr_renderer *r, uint32_t bytes, uint32_t align, int depth, dkr_place *at)
{
   int again;
   for (again = 0; again < 2; again++)
   {
      unsigned k, best = r->n_extents;
      uint32_t best_bytes = 0xffffffffu, from = 0;
      for (k = 0; k < r->n_extents; k++)
      {
         const dkr_extent *e = &r->extents[k];
         uint32_t start = (e->dkr_offset + align - 1) & ~(align - 1);
         if (r->blocks[e->dkr_block].dkr_depth != depth || start - e->dkr_offset + (uint64_t)bytes > e->dkr_bytes
               || e->dkr_bytes >= best_bytes)
            continue;
         best = k;
         best_bytes = e->dkr_bytes;
         from = start;
      }
      if (best < r->n_extents)
      {
         dkr_extent e = r->extents[best];
         extent_drop(r, best);
         extent_add(r, e.dkr_block, e.dkr_offset, from - e.dkr_offset);
         extent_add(r, e.dkr_block, from + bytes, e.dkr_offset + e.dkr_bytes - from - bytes);
         at->dkr_block  = (uint16_t)(e.dkr_block + 1);
         at->dkr_offset = from;
         at->dkr_bytes  = bytes;
         return 1;
      }
      if (again)
         break;
      /* let go and done with, perhaps */
      if (r->n_retired)
      {
         poll_done(r);
         for (k = 0; k < r->n_extents; k++)
            if (r->blocks[r->extents[k].dkr_block].dkr_depth == depth && r->extents[k].dkr_bytes >= bytes + align)
               break;
         if (k < r->n_extents)
            continue;
      }
      if (!block_new(r, bytes > DKR_BLOCK_BYTES ? bytes : DKR_BLOCK_BYTES, depth) && !block_new(r, bytes + align, depth))
         return 0;
   }
   return 0;
}

static void mem_free(vkr_renderer *r, const dkr_place *at)
{
   if (at->dkr_block)
      extent_add(r, at->dkr_block - 1u, at->dkr_offset, at->dkr_bytes);
}

/* ---- images ---- */

static void view_of(DkImageView *v, const dkr_store *s)
{
   dkImageViewDefaults(v, &s->dkr_dk);
}

static uint16_t descriptor(vkr_renderer *r, const dkr_store *s, int storage)
{
   DkImageView v;
   uint16_t d;
   unsigned k;
   if (!r->n_desc_free)
      return 0;
   d = r->desc_free[--r->n_desc_free];
   view_of(&v, s);
   for (k = 0; k < 4 && !storage; k++)
      v.swizzle[k] = (DkImageSwizzle)dkr_formats[s->dkr_fmt].dkr_swizzle[k];
   dkImageDescriptorInitialize(&r->image_desc[d], &v, storage != 0, false);
   return d;
}

/* the image made, its memory not written yet */
static int store_make(vkr_renderer *r, dkr_store *s, int fmt, unsigned w, unsigned h, unsigned levels, int window)
{
   DkImageLayoutMaker m;
   DkImageLayout layout;
   int depth = fmt == VKR_FMT_DEPTH || window;

   memset(s, 0, sizeof(*s));
   dkImageLayoutMakerDefaults(&m, r->dev);
   m.format = dkr_formats[fmt].dkr_dk;
   m.dimensions[0] = w;
   m.dimensions[1] = h;
   m.mipLevels = levels;
   if (depth || color_attachable(fmt))
      m.flags |= DkImageFlags_UsageRender;
   if (depth)
      m.flags |= DkImageFlags_HwCompression;
   if (window)
      m.flags |= DkImageFlags_Usage2DEngine;
   if (fmt == VKR_FMT_R32F)
      m.flags |= DkImageFlags_UsageLoadStore | DkImageFlags_UsageRender;
   dkImageLayoutInitialize(&layout, &m);
   if (!mem_take(r, (uint32_t)dkImageLayoutGetSize(&layout), dkImageLayoutGetAlignment(&layout), depth, &s->dkr_at))
      return 0;
   dkImageInitialize(&s->dkr_dk, &layout, r->blocks[s->dkr_at.dkr_block - 1].dkr_mem, s->dkr_at.dkr_offset);
   s->dkr_w = (uint16_t)w;
   s->dkr_h = (uint16_t)h;
   s->dkr_levels = (uint8_t)levels;
   s->dkr_fmt = fmt;
   s->dkr_made = 1;
   if (window)
      return 1;
   s->dkr_desc = descriptor(r, s, 0);
   if (fmt == VKR_FMT_R32F)
      s->dkr_desc_rw = descriptor(r, s, 1);
   if (!s->dkr_desc || (fmt == VKR_FMT_R32F && !s->dkr_desc_rw))
   {
      /* no draw knows it yet */
      mem_free(r, &s->dkr_at);
      if (s->dkr_desc)
         r->desc_free[r->n_desc_free++] = s->dkr_desc;
      memset(s, 0, sizeof(*s));
      return 0;
   }
   return 1;
}

/* what is recorded handed over where one more barrier or two could be too
 * many for a list's memory */
static void pieces_room(vkr_renderer *r)
{
   if (r->pieces >= DKR_PIECES_ONE)
      submit(r);
}

/* cleared ahead of the draws, as one drawn into must be before it is */
static void store_clear(vkr_renderer *r, const dkr_store *s)
{
   DkCmdBuf cmd;
   DkImageView v;
   const DkImageView *views[1];
   DkScissor sc;
   int depth = s->dkr_fmt == VKR_FMT_DEPTH;
   if (!depth && !color_attachable(s->dkr_fmt) && s->dkr_fmt != VKR_FMT_R32F)
      return;
   cmd = copies(r);
   if (r->uploaded)
   {
      /* into this very image, perhaps, before it was let go of */
      full_barrier(r, cmd, 0);
      r->uploaded = 0;
   }
   view_of(&v, s);
   views[0] = &v;
   dkCmdBufBindRenderTargets(cmd, views, depth ? 0 : 1, depth ? &v : NULL);
   sc.x = sc.y = 0;
   sc.width  = s->dkr_w;
   sc.height = s->dkr_h;
   dkCmdBufSetScissors(cmd, 0, &sc, 1);
   if (depth)
      dkCmdBufClearDepthStencil(cmd, true, 0.f, 0, 0);
   else
      dkCmdBufClearColorFloat(cmd, 0, DkColorMask_RGBA, 0.f, 0.f, 0.f, 0.f);
   r->cleared = 1;
}

/* its memory and descriptors free when the GPU is done with them */
static void store_retire(vkr_renderer *r, dkr_store *s)
{
   dkr_retired *q;
   if (!s->dkr_made)
      return;
   while (r->n_retired >= DKR_MAX_RETIRED)
   {
      submit(r);
      if (!wait_oldest(r))
         break;
   }
   q = &r->retired[(r->retired_first + r->n_retired) % DKR_MAX_RETIRED];
   q->dkr_at      = s->dkr_at;
   q->dkr_desc    = s->dkr_desc;
   q->dkr_desc_rw = s->dkr_desc_rw;
   q->dkr_after   = r->serial;
   r->n_retired++;
   if (r->set_color == s || r->set_depth == s)
      r->dirty_targets = 1;
   memset(s, 0, sizeof(*s));
}

/* An image let go of: kept for the next texture of its shape where there
 * is room, else its memory given back */
static void image_let_go(vkr_renderer *r, dkr_image *i)
{
   if (!i->dkr_s.dkr_made)
      return;
   r->dirty_targets = 1;
   if (i->dkr_s.dkr_levels == 1 && r->n_stock < DKR_MAX_STOCK)
   {
      r->stock[r->n_stock++] = i->dkr_s;
      memset(&i->dkr_s, 0, sizeof(i->dkr_s));
      return;
   }
   store_retire(r, &i->dkr_s);
}

/* @filled: the caller writes all of it next, so nothing has to be cleared */
static int image_create(vkr_renderer *r, dkr_image *i, int fmt, unsigned w, unsigned h, unsigned levels, int filled)
{
   unsigned k;
   for (k = 0; k < r->n_stock; k++)
   {
      dkr_store *s = &r->stock[k];
      if (s->dkr_fmt != fmt || s->dkr_w != w || s->dkr_h != h || s->dkr_levels != levels)
         continue;
      /* one the draws recorded read or write is cleared after them: another
       * is taken, or it is made anew */
      if (s->dkr_used == r->serial && !filled)
         continue;
      i->dkr_s = *s;
      *s = r->stock[--r->n_stock];
      if (!filled)
         store_clear(r, &i->dkr_s);
      return 1;
   }
   if (r->shape_made && levels == 1 && fmt != VKR_FMT_DEPTH && w * h <= 64u * 64u)
      r->shape_made(r->shape_made_ctx, fmt, 1, w, h);
   if (!store_make(r, &i->dkr_s, fmt, w, h, levels, 0))
   {
      /* no memory: what the stock keeps goes first */
      if (!r->n_stock)
         return 0;
      while (r->n_stock)
         store_retire(r, &r->stock[--r->n_stock]);
      submit(r);
      while (wait_oldest(r))
         ;
      if (!store_make(r, &i->dkr_s, fmt, w, h, levels, 0))
         return 0;
   }
   if (!filled)
      store_clear(r, &i->dkr_s);
   return 1;
}

void vkr_on_shape_made(vkr_renderer *r, vkr_shape_made_t cb, void *ctx)
{
   r->shape_made = cb;
   r->shape_made_ctx = ctx;
}

unsigned vkr_texture_new(vkr_renderer *r)
{
   unsigned h;
   dkr_image *i;
   if (!r->n_image_free)
      return 0;
   h = r->image_free[--r->n_image_free];
   i = &r->images[h];
   i->dkr_live = 1;
   i->dkr_attached = 0;
   i->dkr_sampler = (uint16_t)r->point_clamp;
   i->dkr_mag = i->dkr_min = i->dkr_mip = VKR_FILTER_NEAREST;
   i->dkr_wrap_s = i->dkr_wrap_t = VKR_WRAP_CLAMP;
   i->dkr_max_lod = 1000.f;
   i->dkr_aniso = 0.f;
   return h;
}

void vkr_texture_delete(vkr_renderer *r, unsigned h)
{
   dkr_image *i;
   unsigned u;
   if (!h || h >= DKR_MAX_IMAGES || !r->images[h].dkr_live)
      return;
   i = &r->images[h];
   image_let_go(r, i);
   if (i->dkr_attached)
   {
      unsigned f;
      for (f = 1; f < DKR_MAX_FBOS; f++)
      {
         if (r->fbos[f].dkr_color == h)
            r->fbos[f].dkr_color = 0;
         if (r->fbos[f].dkr_depth == h)
            r->fbos[f].dkr_depth = 0;
      }
      r->dirty_targets = 1;
   }
   i->dkr_live = 0;
   r->image_free[r->n_image_free++] = h;
   for (u = 0; u < VKR_BIND_COUNT; u++)
      if (r->bound[u] == h)
         r->bound[u] = 0;
}

/* Texels copied by the GPU out of the ring, where they were decoded or are
 * put now. Ahead of the draws, unless one recorded has used the image. */
static void upload(vkr_renderer *r, dkr_store *s, unsigned level, unsigned x, unsigned y,
      unsigned w, unsigned h, const void *data)
{
   const unsigned bpp = dkr_formats[s->dkr_fmt].dkr_bpp;
   const uint8_t *src = (const uint8_t*)data;
   const uint64_t bytes = (uint64_t)w * h * bpp;
   DkCmdBuf cmd;
   DkCopyBuf from;
   DkImageView v;
   DkImageRect to;
   if (!w || !h)
      return;
   pieces_room(r); /* (before room in the ring is taken for this one) */
   if (src >= r->ring_cpu && src < r->ring_cpu + r->ring_bytes)
      from.addr = r->ring_gpu + (uint64_t)(src - r->ring_cpu);
   else
   {
      uint64_t at;
      uint8_t *dst;
      if (bytes > r->ring_bytes / 4)
      {
         /* a part at a time */
         unsigned rows = (unsigned)(r->ring_bytes / 8 / ((uint64_t)w * bpp)), done;
         if (!rows)
            return;
         for (done = 0; done < h; done += rows)
            upload(r, s, level, x, y + done, w, h - done < rows ? h - done : rows, src + (size_t)done * w * bpp);
         return;
      }
      dst = ring_take(r, bytes, 16, &at);
      if (!dst)
         return;
      memcpy(dst, src, (size_t)bytes);
      from.addr = ring_addr(r, at);
   }
   from.rowLength   = w * bpp;
   from.imageHeight = 0;
   if (s->dkr_used == r->serial)
   {
      cmd = draws(r);
      if (s->dkr_full_epoch == r->full_epoch)
      {
         /* a draw reads what was there */
         full_barrier(r, cmd, 0);
         r->full_epoch++;
         r->epoch++;
      }
      r->copied = 1;
   }
   else
   {
      cmd = copies(r);
      if (r->cleared)
      {
         /* of this very image, perhaps */
         full_barrier(r, cmd, 0);
         r->cleared = 0;
      }
      r->uploaded = 1;
   }
   view_of(&v, s);
   v.mipLevelOffset = (uint8_t)level;
   to.x = x;
   to.y = y;
   to.z = 0;
   to.width  = w;
   to.height = h;
   to.depth  = 1;
   dkCmdBufCopyBufferToImage(cmd, &from, &v, &to, 0);
   r->lend_pending = DKR_NOTHING;
}

void vkr_texture_init(vkr_renderer *r, unsigned h, int fmt, unsigned samples,
      unsigned w, unsigned hgt, unsigned level, unsigned levels, const void *data, size_t data_bytes)
{
   dkr_image *i;
   (void)samples; /* one: more are not offered */
   if (!h || h >= DKR_MAX_IMAGES || fmt <= VKR_FMT_NONE || fmt >= VKR_FMT_COUNT)
      return;
   i = &r->images[h];
   frame_begin(r);
   if (!levels)
      levels = 1;
   if (level == 0 && (!i->dkr_s.dkr_made || i->dkr_s.dkr_w != w || i->dkr_s.dkr_h != hgt || i->dkr_s.dkr_fmt != fmt
            || i->dkr_s.dkr_levels != levels))
   {
      image_let_go(r, i);
      if (!w || !hgt || !image_create(r, i, fmt, w, hgt, levels, data != NULL && data_bytes != 0))
         return;
   }
   if (data && data_bytes && i->dkr_s.dkr_made && level < i->dkr_s.dkr_levels)
      upload(r, &i->dkr_s, level, 0, 0, w, hgt, data);
}

void vkr_texture_stock(vkr_renderer *r, int fmt, unsigned samples, unsigned w, unsigned h, unsigned count)
{
   unsigned k;
   (void)samples;
   if (fmt <= VKR_FMT_NONE || fmt >= VKR_FMT_COUNT || !w || !h)
      return;
   for (k = 0; k < r->n_stock && count != 0; k++)
      if (r->stock[k].dkr_fmt == fmt && r->stock[k].dkr_w == w && r->stock[k].dkr_h == h && r->stock[k].dkr_levels == 1)
         count--;
   for (k = 0; k < count && r->n_stock < DKR_MAX_STOCK; k++)
   {
      if (!store_make(r, &r->stock[r->n_stock], fmt, w, h, 1, 0))
         return;
      r->n_stock++;
   }
}

/* deko3d has no framebuffer objects to make ahead */
void vkr_framebuffer_stock(vkr_renderer *r, unsigned w, unsigned h)
{
   (void)r;
   (void)w;
   (void)h;
}

void *vkr_texture_lend(vkr_renderer *r, size_t bytes)
{
   uint64_t at;
   void *p;
   frame_begin(r);
   p = ring_take(r, bytes, 16, &at);
   if (p && r->lend_pending == DKR_NOTHING)
      r->lend_pending = at;
   return p;
}

void vkr_texture_update(vkr_renderer *r, unsigned h, unsigned level,
      unsigned x, unsigned y, unsigned w, unsigned hgt, const void *data, size_t data_bytes)
{
   dkr_image *i;
   (void)data_bytes;
   if (!h || h >= DKR_MAX_IMAGES)
      return;
   i = &r->images[h];
   if (!i->dkr_s.dkr_made || !data || level >= i->dkr_s.dkr_levels)
      return;
   frame_begin(r);
   upload(r, &i->dkr_s, level, x, y, w, hgt, data);
}

/* ---- samplers ---- */

static void sampler_write(vkr_renderer *r, unsigned at, int mag, int min, int mip_linear, int wrap_s, int wrap_t,
      int has_levels, float aniso)
{
   static const DkWrapMode modes[3] = { DkWrapMode_ClampToEdge, DkWrapMode_Repeat, DkWrapMode_MirroredRepeat };
   DkSampler s;
   dkSamplerDefaults(&s);
   s.magFilter = mag ? DkFilter_Linear : DkFilter_Nearest;
   s.minFilter = min ? DkFilter_Linear : DkFilter_Nearest;
   s.mipFilter = mip_linear ? DkMipFilter_Linear : DkMipFilter_Nearest;
   s.wrapMode[0] = modes[wrap_s];
   s.wrapMode[1] = modes[wrap_t];
   s.wrapMode[2] = DkWrapMode_ClampToEdge;
   s.lodClampMax = has_levels ? 1000.f : 0.f;
   s.maxAnisotropy = aniso > 1.f ? aniso : 1.f;
   dkSamplerDescriptorInitialize(&r->sampler_desc[at], &s);
}

static unsigned sampler_plain(int mag, int min, int mip_linear, int wrap_s, int wrap_t, int has_levels)
{
   return (unsigned)((((mag * 2 + min) * 2 + mip_linear) * 3 + wrap_s) * 3 + wrap_t) * 2 + (unsigned)has_levels;
}

static unsigned get_sampler(vkr_renderer *r, int mag, int min, int mip_linear, int wrap_s, int wrap_t,
      float max_lod, float aniso)
{
   /* as vk_renderer.c: a limit is the image's last level, which it has */
   int has_levels = max_lod > 0.f;
   unsigned plain, i;
   mag = mag != 0;
   min = min != 0;
   mip_linear = mip_linear != 0;
   plain = sampler_plain(mag, min, mip_linear, wrap_s, wrap_t, has_levels);
   if (aniso <= 1.f)
      return plain;
   for (i = 0; i < r->n_aniso; i++)
      if (r->aniso[i].key == plain && r->aniso[i].aniso == aniso)
         return DKR_SAMPLERS_PLAIN + i;
   if (r->n_aniso >= DKR_SAMPLERS_ANISO)
      return plain;
   r->aniso[i].key   = plain;
   r->aniso[i].aniso = aniso;
   r->n_aniso++;
   /* one no draw has read: written before the submission that will */
   sampler_write(r, DKR_SAMPLERS_PLAIN + i, mag, min, mip_linear, wrap_s, wrap_t, has_levels, aniso);
   return DKR_SAMPLERS_PLAIN + i;
}

void vkr_texture_params(vkr_renderer *r, unsigned h, int mag, int min, int mip_linear,
      int wrap_s, int wrap_t, float max_lod, float anisotropy)
{
   dkr_image *i;
   if (!h || h >= DKR_MAX_IMAGES)
      return;
   i = &r->images[h];
   if (mag != VKR_KEEP)
      i->dkr_mag = mag;
   if (min != VKR_KEEP)
      i->dkr_min = min;
   if (mip_linear != VKR_KEEP)
      i->dkr_mip = mip_linear;
   if (wrap_s != VKR_KEEP)
      i->dkr_wrap_s = wrap_s;
   if (wrap_t != VKR_KEEP)
      i->dkr_wrap_t = wrap_t;
   if (max_lod >= 0.f)
      i->dkr_max_lod = max_lod;
   if (anisotropy >= 0.f)
      i->dkr_aniso = anisotropy;
   i->dkr_sampler = (uint16_t)get_sampler(r, i->dkr_mag, i->dkr_min, i->dkr_mip, i->dkr_wrap_s, i->dkr_wrap_t,
         i->dkr_max_lod, i->dkr_aniso);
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
   memset(&r->fbos[h], 0, sizeof(r->fbos[h]));
   r->fbos[h].dkr_live = 1;
   return h;
}

void vkr_fbo_delete(vkr_renderer *r, unsigned h)
{
   if (!h || h >= DKR_MAX_FBOS || !r->fbos[h].dkr_live)
      return;
   if (r->draw_fbo == h)
   {
      r->draw_fbo = 0;
      r->dirty_targets = r->dirty_vp = 1;
   }
   if (r->read_fbo == h)
      r->read_fbo = 0;
   r->fbos[h].dkr_live = 0;
   r->fbos[h].dkr_color = r->fbos[h].dkr_depth = 0;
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
   if (!fbo || fbo >= DKR_MAX_FBOS || r->fbos[fbo].dkr_color == tex)
      return;
   r->fbos[fbo].dkr_color = tex;
   if (tex && tex < DKR_MAX_IMAGES)
      r->images[tex].dkr_attached = 1;
   if (fbo == r->draw_fbo)
      r->dirty_targets = r->dirty_vp = 1;
}

void vkr_fbo_depth(vkr_renderer *r, unsigned fbo, unsigned tex)
{
   if (!fbo || fbo >= DKR_MAX_FBOS || r->fbos[fbo].dkr_depth == tex)
      return;
   r->fbos[fbo].dkr_depth = tex;
   if (tex && tex < DKR_MAX_IMAGES)
      r->images[tex].dkr_attached = 1;
   if (fbo == r->draw_fbo)
      r->dirty_targets = r->dirty_vp = 1;
}

/* The frame's window image, of the window's size. False when there is no
 * memory for it. */
static int window_image(vkr_renderer *r)
{
   dkr_store *s = r->win, made;
   if (!r->window_w || !r->window_h)
   {
      r->window_w = 320;
      r->window_h = 240;
   }
   if (s->dkr_made && s->dkr_w == r->window_w && s->dkr_h == r->window_h)
      return 1;
   /* what the frontend has of it was waited for (frame_begin) */
   if (!store_make(r, &made, VKR_FMT_RGBA8, r->window_w, r->window_h, 1, 1))
      return 0;
   store_retire(r, s);
   *s = made;
   /* never garbage, should a frame be handed over before it is drawn */
   store_clear(r, s);
   r->dirty_targets = r->dirty_vp = 1;
   return 1;
}

/* the images drawn into; 0 where there are none */
static int targets(vkr_renderer *r, dkr_store **color, dkr_store **depth)
{
   *color = *depth = NULL;
   if (!r->draw_fbo)
   {
      if (!window_image(r))
         return 0;
      *color = r->win;
   }
   else
   {
      const dkr_fbo *o = &r->fbos[r->draw_fbo];
      if (o->dkr_color && r->images[o->dkr_color].dkr_s.dkr_made)
         *color = &r->images[o->dkr_color].dkr_s;
      if (o->dkr_depth && r->images[o->dkr_depth].dkr_s.dkr_made)
         *depth = &r->images[o->dkr_depth].dkr_s;
   }
   return *color != NULL || *depth != NULL;
}

/* ---- barriers ---- */

/* Fragments wait for those of the draws before: what they wrote is there
 * to be read, and what they read is not written over */
static void fragments_wait(vkr_renderer *r, DkCmdBuf cmd)
{
   dkCmdBufBarrier(cmd, DkBarrier_Fragments, DkInvalidateFlags_Image);
   r->epoch++;
}

static void copies_wait(vkr_renderer *r, DkCmdBuf cmd)
{
   if (!r->copied)
      return;
   full_barrier(r, cmd, DkInvalidateFlags_Image);
   r->copied = 0;
   r->epoch++;
   r->full_epoch++;
}

static int drawn_since(const vkr_renderer *r, const dkr_store *s)
{
   return s && s->dkr_used == r->serial && s->dkr_drawn_epoch == r->epoch;
}

static int read_since(const vkr_renderer *r, const dkr_store *s)
{
   return s && s->dkr_used == r->serial && s->dkr_read_epoch == r->epoch;
}

/* How a draw uses an image. DKR_KEPT: a target it leaves as it is, which no
 * draw after it has to wait for */
#define DKR_READ    0
#define DKR_WRITTEN 1
#define DKR_KEPT    2

/* that a draw recorded now uses it */
static void note_use(const vkr_renderer *r, dkr_store *s, int use)
{
   if (!s)
      return;
   if (s->dkr_used != r->serial)
   {
      s->dkr_used = r->serial;
      s->dkr_drawn_epoch = s->dkr_read_epoch = 0;
   }
   if (use == DKR_WRITTEN)
      s->dkr_drawn_epoch = r->epoch;
   else if (use == DKR_READ)
      s->dkr_read_epoch = r->epoch;
   s->dkr_full_epoch = r->full_epoch;
}

static void bind_targets(vkr_renderer *r, DkCmdBuf cmd, const dkr_store *color, const dkr_store *depth)
{
   DkImageView cv, dv;
   const DkImageView *views[1];
   if (!r->dirty_targets && color == r->set_color && depth == r->set_depth)
      return;
   if (color)
      view_of(&cv, color);
   if (depth)
      view_of(&dv, depth);
   views[0] = &cv;
   dkCmdBufBindRenderTargets(cmd, views, color ? 1 : 0, depth ? &dv : NULL);
   r->set_color = color;
   r->set_depth = depth;
   r->dirty_targets = 0;
   r->dirty_vp = 1;
}

/* ---- state ---- */

/* GL's viewport and scissor: every target has GL's rows. A viewport may
 * begin left of the target or below it: deko3d's transform takes that as it
 * is, and the rectangle it keeps to, unsigned, starts at zero then (the
 * AArch64 conversion of a float below zero). */
static void flush_viewport(vkr_renderer *r, DkCmdBuf cmd)
{
   DkViewport v;
   DkScissor s;
   v.x = r->vp[0];
   v.y = r->vp[1];
   v.width  = r->vp[2] > 0.f ? r->vp[2] : 1.f;
   v.height = r->vp[3] > 0.f ? r->vp[3] : 1.f;
   v.near = 0.f;
   v.far  = 1.f;
   dkCmdBufSetViewports(cmd, 0, &v, 1);
   s.x = s.y = 0;
   if (r->vp[2] <= 0.f || r->vp[3] <= 0.f)
      s.width = s.height = 0;
   else if (!r->enable[VKR_CAP_SCISSOR])
      s.width = s.height = 16384;
   else
   {
      int x0 = r->sc[0] < 0 ? 0 : r->sc[0], y0 = r->sc[1] < 0 ? 0 : r->sc[1];
      int x1 = r->sc[0] + r->sc[2], y1 = r->sc[1] + r->sc[3];
      if (x0 > 16384)
         x0 = 16384;
      if (y0 > 16384)
         y0 = 16384;
      if (x1 > 16384)
         x1 = 16384;
      if (y1 > 16384)
         y1 = 16384;
      s.x = (uint32_t)x0;
      s.y = (uint32_t)y0;
      s.width  = x1 > x0 ? (uint32_t)(x1 - x0) : 0;
      s.height = y1 > y0 ? (uint32_t)(y1 - y0) : 0;
   }
   dkCmdBufSetScissors(cmd, 0, &s, 1);
   r->dirty_vp = 0;
}

static const uint8_t dkr_blend_factors[11] = {
   DkBlendFactor_Zero, DkBlendFactor_One, DkBlendFactor_SrcAlpha, DkBlendFactor_DstAlpha,
   DkBlendFactor_InvSrcAlpha, DkBlendFactor_ConstAlpha, DkBlendFactor_InvConstAlpha,
   DkBlendFactor_Src1Color, DkBlendFactor_InvSrc1Color, DkBlendFactor_Src1Alpha, DkBlendFactor_InvSrc1Alpha
};

#ifndef __SWITCH2__
/* deko3d (0.5.0 and before) gives the GPU the colour's destination factor
 * for the alpha as well (dkCmdBufBindBlendStates, gpu_3d_state.cpp). Where
 * they differ the register is written again: the 3D engine's
 * IndependentBlend[0].FuncAlphaDst. A deko3d that has it right is given what
 * it wrote already. */
static void fix_alpha_factor(DkCmdBuf cmd, unsigned factor)
{
   uint32_t words[2];
   words[0] = (1u << 29) | (1u << 16) | 0x786u;
   words[1] = (factor & 0x1fu) | ((factor & 0x20u) ? 0xc000u : 0u);
   dkCmdBufReplayCmds(cmd, words, 2);
}
#endif

static void set_blend(vkr_renderer *r, DkCmdBuf cmd, int on, int rgb, int alpha)
{
   uint32_t key = on ? 1u | (uint32_t)r->blend_src << 1 | (uint32_t)r->blend_dst << 5 | (uint32_t)r->blend_src_a << 9
      | (uint32_t)r->blend_dst_a << 13 : 0;
   uint32_t mask = (rgb ? 7u : 0u) | (alpha ? 8u : 0u);
   if (key != r->set_blend)
   {
      DkColorState cs;
      if (r->set_blend == 0xffffffffu || (key & 1u) != (r->set_blend & 1u))
      {
         dkColorStateDefaults(&cs);
         dkColorStateSetBlendEnable(&cs, 0, on != 0);
         dkCmdBufBindColorState(cmd, &cs);
      }
      if (on)
      {
         DkBlendState b;
         dkBlendStateDefaults(&b);
         dkBlendStateSetFactors(&b, (DkBlendFactor)dkr_blend_factors[r->blend_src],
               (DkBlendFactor)dkr_blend_factors[r->blend_dst], (DkBlendFactor)dkr_blend_factors[r->blend_src_a],
               (DkBlendFactor)dkr_blend_factors[r->blend_dst_a]);
         dkCmdBufBindBlendStates(cmd, 0, &b, 1);
#ifndef __SWITCH2__
         if (r->blend_dst_a != r->blend_dst)
            fix_alpha_factor(cmd, dkr_blend_factors[r->blend_dst_a]);
#endif
      }
      r->set_blend = key;
   }
   if (on && memcmp(r->blend_color, r->set_blend_color, sizeof(r->blend_color)))
   {
      dkCmdBufSetBlendConst(cmd, r->blend_color[0], r->blend_color[1], r->blend_color[2], r->blend_color[3]);
      memcpy(r->set_blend_color, r->blend_color, sizeof(r->blend_color));
   }
   if (mask != r->set_mask)
   {
      DkColorWriteState ws;
      dkColorWriteStateDefaults(&ws);
      dkColorWriteStateSetMask(&ws, 0, mask);
      dkCmdBufBindColorWriteState(cmd, &ws);
      r->set_mask = mask;
   }
}

/* @cull: VKR_CULL_*, of faces whose front is counter-clockwise as Vulkan
 * sees them: with the first row at the top, which is how deko3d does. An
 * offscreen target has the same rows as there; the window, which Vulkan has
 * the right way up, has the bottom one first here, which turns them round. */
static void set_raster(vkr_renderer *r, DkCmdBuf cmd, int cull, int clamp, float units, float factor)
{
   static const uint8_t faces[4] = { DkFace_None, DkFace_Front, DkFace_Back, DkFace_FrontAndBack };
   int bias = units != 0.f || factor != 0.f, window = r->draw_fbo == 0;
   uint32_t key = (uint32_t)(cull | clamp << 2 | bias << 3 | window << 4);
   if (key != r->set_raster)
   {
      DkRasterizerState s;
      dkRasterizerStateDefaults(&s);
      s.cullMode  = (DkFace)faces[cull & 3];
      s.frontFace = window ? DkFrontFace_CW : DkFrontFace_CCW;
      s.depthClampEnable = clamp ? 1 : 0;
      s.depthBiasEnableMask = bias ? DkPolygonFlag_Fill : 0;
      dkCmdBufBindRasterizerState(cmd, &s);
      r->set_raster = key;
   }
   if (bias && (units != r->set_bias[0] || factor != r->set_bias[1]))
   {
      dkCmdBufSetDepthBias(cmd, units, 0.f, factor);
      r->set_bias[0] = units;
      r->set_bias[1] = factor;
   }
}

static void set_depth(vkr_renderer *r, DkCmdBuf cmd, int test, int write, int cmp)
{
   static const uint8_t cmps[4] = { DkCompareOp_Lequal, DkCompareOp_Less, DkCompareOp_Always, DkCompareOp_Always };
   uint32_t key;
   DkDepthStencilState s;
   if (!test)
      write = cmp = 0;
   key = (uint32_t)(test | write << 1 | cmp << 2);
   if (key == r->set_depth_state)
      return;
   dkDepthStencilStateDefaults(&s);
   s.depthTestEnable  = test ? 1 : 0;
   s.depthWriteEnable = write ? 1 : 0;
   s.depthCompareOp   = (DkCompareOp)cmps[cmp & 3];
   dkCmdBufBindDepthStencilState(cmd, &s);
   r->set_depth_state = key;
}

static void set_shaders(vkr_renderer *r, DkCmdBuf cmd, const dkr_shader *vs, const dkr_shader *fs)
{
   const DkShader *both[2];
   if (vs == r->set_vs && fs == r->set_fs)
      return;
   both[0] = &vs->dkr_dk;
   both[1] = &fs->dkr_dk;
   dkCmdBufBindShaders(cmd, DkStageFlag_GraphicsMask, both, 2);
   r->set_vs = vs;
   r->set_fs = fs;
}

static void set_layout(vkr_renderer *r, DkCmdBuf cmd, const dkr_layout *l)
{
   DkVtxBufferState b;
   if (l == r->set_layout)
      return;
   dkCmdBufBindVtxAttribState(cmd, l->dkr_attribs, l->dkr_count);
   b.stride  = l->dkr_stride;
   b.divisor = 0;
   dkCmdBufBindVtxBufferState(cmd, &b, 1);
   r->set_layout = l;
}

/* the push block: what changed of it goes along in the command list, and
 * the draws before keep what they had */
static void set_push(vkr_renderer *r, DkCmdBuf cmd, const vkr_push *p)
{
   const uint32_t *now = (const uint32_t*)p, *had = (const uint32_t*)&r->push;
   unsigned first = 0, last = sizeof(*p) / 4;
   if (r->push_valid)
   {
      while (first < last && now[first] == had[first])
         first++;
      while (last > first && now[last - 1] == had[last - 1])
         last--;
      if (first == last)
         return;
   }
   dkCmdBufPushConstants(cmd, r->push_gpu, DKR_PUSH_BYTES, first * 4, (last - first) * 4, now + first);
   r->push = *p;
   r->push_valid = 1;
}

/* ---- shaders ---- */

/* The code goes where the GPU runs it from; 0 where there is no more room */
static int place_shader(vkr_renderer *r, const void *control, const void *code, uint32_t size, uint32_t warp_scratch,
      dkr_shader *out)
{
   DkShaderMaker sm;
   int at;
   if (r->queue && warp_scratch > r->warp_scratch)
      return 0; /* (a combiner's own never needs what the generic does not) */
   at = retro_atomic_fetch_add_int(&r->code_at, (int)size);
   if (at < 0 || (uint32_t)at + size > DKR_CODE_BYTES - DK_SHADER_CODE_UNUSABLE_SIZE)
   {
      retro_atomic_fetch_sub_int(&r->code_at, (int)size);
      return 0;
   }
   memcpy(r->code_cpu + at, code, size);
   dkShaderMakerDefaults(&sm, r->code, (uint32_t)at);
   sm.control = control;
   dkShaderInitialize(&out->dkr_dk, &sm);
   if (!r->queue && warp_scratch > r->warp_scratch)
      r->warp_scratch = warp_scratch;
   return 1;
}

#ifdef __SWITCH2__
static uint32_t slot_of(const void *user, enum dk2_kind kind, uint32_t set, uint32_t binding)
{
   (void)user;
   (void)set;
   return DKB_SLOT(kind, binding);
}
#endif

/* 0 where it does not translate either. @kept: where it is kept, NULL for
 * nowhere */
static int compile_shader(vkr_renderer *r, void *scratch, const uint32_t *words, unsigned count, dkk_store *kept,
      dkr_shader *out)
{
   dkk_shader about;
   int ok;
#ifdef __SWITCH2__
   dk2_shader m;
   (void)scratch;
   if (!dk2_from_spirv(words, count, slot_of, NULL, &m, NULL, 0))
      return 0;
   ok = place_shader(r, m.dk2_control, m.dk2_code, m.dk2_code_size, m.dk2_warp_scratch, out);
   out->dkr_textures = m.dk2_textures;
   out->dkr_images   = m.dk2_images;
   if (ok && kept)
   {
      memset(&about, 0, sizeof(about));
      about.dkk_control_size = m.dk2_control_size;
      about.dkk_code_size    = m.dk2_code_size;
      about.dkk_scratch      = m.dk2_warp_scratch;
      about.dkk_textures     = m.dk2_textures;
      about.dkk_images       = m.dk2_images;
      dkk_add(kept, words, count, &about, m.dk2_control, m.dk2_code);
   }
   dk2_free(&m);
#else
   mxw_shader m;
   if (mxw_from_spirv(scratch, words, count, &r->bindings, &m))
      return 0;
   ok = place_shader(r, m.mxw_control, m.mxw_code, m.mxw_code_size, m.mxw_warp_scratch, out);
   out->dkr_textures = m.mxw_textures;
   out->dkr_images   = m.mxw_images;
   if (ok && kept)
   {
      memset(&about, 0, sizeof(about));
      about.dkk_control_size = MXW_CONTROL_SIZE;
      about.dkk_code_size    = m.mxw_code_size;
      about.dkk_scratch      = m.mxw_warp_scratch;
      about.dkk_textures     = m.mxw_textures;
      about.dkk_images       = m.mxw_images;
      dkk_add(kept, words, count, &about, m.mxw_control, m.mxw_code);
   }
#endif
   return ok;
}

/* The renderer's own, made ahead (dk_baked.h) */
static int make_shader(vkr_renderer *r, void *scratch, const uint32_t *words, unsigned count, dkr_shader *out)
{
   const uint8_t *control;
   const dkb_entry *e;
   if (!words)
      return 0;
   if (!(e = dkb_find(words, count, &control)))
      return compile_shader(r, scratch, words, count, NULL, out);
   out->dkr_textures = e->dkb_textures;
   out->dkr_images   = e->dkb_images;
   return place_shader(r, control, control + e->dkb_control_size, e->dkb_code_size, e->dkb_scratch, out);
}

static int attribute(dkr_layout *l, unsigned location, uint32_t vk_format, unsigned offset)
{
   DkVtxAttribState *a;
   if (location >= sizeof(l->dkr_attribs) / sizeof(l->dkr_attribs[0]))
      return 0;
   a = &l->dkr_attribs[location];
   a->isFixed = 0;
   a->offset  = offset;
   if (location >= l->dkr_count)
      l->dkr_count = location + 1;
   /* the VkFormats clients give their attributes as */
   switch (vk_format)
   {
      case 37:  a->size = DkVtxAttribSize_4x8;  a->type = DkVtxAttribType_Unorm; break; /* R8G8B8A8_UNORM */
      case 38:  a->size = DkVtxAttribSize_4x8;  a->type = DkVtxAttribType_Snorm; break; /* R8G8B8A8_SNORM */
      case 41:  a->size = DkVtxAttribSize_4x8;  a->type = DkVtxAttribType_Uint;  break; /* R8G8B8A8_UINT */
      case 44:  a->size = DkVtxAttribSize_4x8;  a->type = DkVtxAttribType_Unorm; a->isBgra = 1; break; /* B8G8R8A8_UNORM */
      case 98:  a->size = DkVtxAttribSize_1x32; a->type = DkVtxAttribType_Uint;  break; /* R32_UINT */
      case 99:  a->size = DkVtxAttribSize_1x32; a->type = DkVtxAttribType_Sint;  break; /* R32_SINT */
      case 100: a->size = DkVtxAttribSize_1x32; a->type = DkVtxAttribType_Float; break; /* R32_SFLOAT */
      case 103: a->size = DkVtxAttribSize_2x32; a->type = DkVtxAttribType_Float; break; /* R32G32_SFLOAT */
      case 106: a->size = DkVtxAttribSize_3x32; a->type = DkVtxAttribType_Float; break; /* R32G32B32_SFLOAT */
      case 109: a->size = DkVtxAttribSize_4x32; a->type = DkVtxAttribType_Float; break; /* R32G32B32A32_SFLOAT */
      default: return 0;
   }
   return 1;
}

static void layout_begin(dkr_layout *l, uint32_t stride)
{
   unsigned k;
   memset(l, 0, sizeof(*l));
   l->dkr_stride = stride;
   /* a location between that has no attribute reads a constant */
   for (k = 0; k < sizeof(l->dkr_attribs) / sizeof(l->dkr_attribs[0]); k++)
   {
      l->dkr_attribs[k].isFixed = 1;
      l->dkr_attribs[k].size = DkVtxAttribSize_1x32;
      l->dkr_attribs[k].type = DkVtxAttribType_Float;
   }
}

static int create_shaders(vkr_renderer *r)
{
   spv_module *m = &r->spv;
   vkr_combiner_desc none;
   const uint32_t *w;
   unsigned count = 0;
   int k;

   for (k = 0; k < VKR_VS_COUNT; k++)
   {
      w = vkr_write_vertex(m, &r->cfg, k, &count);
      if (!make_shader(r, r->scratch, w, count, &r->vs[k]))
         return 0;
   }
   for (k = 0; k < VKR_FS_COUNT; k++)
   {
      w = vkr_write_special(m, &r->cfg, k, &count);
      if (!make_shader(r, r->scratch, w, count, &r->special_fs[k]))
         return 0;
   }
   memset(&none, 0, sizeof(none));
   w = vkr_write_combiner(m, &r->cfg, &none, 1, &count);
   if (!make_shader(r, r->scratch, w, count, &r->generic_fs))
      return 0;
   w = dxq_write(m, DXQ_VS, 1, &count);
   if (!make_shader(r, r->scratch, w, count, &r->quad_vs))
      return 0;
   for (k = DXQ_FS_COPY; k < DXQ_COUNT; k++)
   {
      if (k == DXQ_FS_DEPTH_RESOLVE || k == DXQ_FS_COLOR_RESOLVE)
         continue;
      w = dxq_write(m, k, 1, &count);
      if (!make_shader(r, r->scratch, w, count, &r->quad_fs[k]))
         return 0;
   }
   layout_begin(&r->layout_tri, sizeof(vkr_tri_vertex));
   attribute(&r->layout_tri, 0, 109, offsetof(vkr_tri_vertex, x));
   attribute(&r->layout_tri, 1, 109, offsetof(vkr_tri_vertex, r));
   attribute(&r->layout_tri, 2, 103, offsetof(vkr_tri_vertex, s));
   attribute(&r->layout_tri, 3, 38, offsetof(vkr_tri_vertex, modify));
   attribute(&r->layout_tri, 4, 100, offsetof(vkr_tri_vertex, num_lights));
   layout_begin(&r->layout_rect, sizeof(vkr_rect_vertex));
   attribute(&r->layout_rect, 0, 109, offsetof(vkr_rect_vertex, x));
   attribute(&r->layout_rect, 1, 103, offsetof(vkr_rect_vertex, s0));
   attribute(&r->layout_rect, 2, 103, offsetof(vkr_rect_vertex, s1));
   return 1;
}

/* A combiner's own, on the worker: as an earlier session kept it, or now */
static int make_own_shader(vkr_renderer *r, const uint32_t *words, unsigned count, dkr_shader *out)
{
   const dkk_shader *e;
   const uint8_t *control;
   if (!words)
      return 0;
   if (!(e = dkk_find(&r->kept, words, count)))
      return compile_shader(r, r->worker_scratch, words, count, &r->kept, out);
   control           = (const uint8_t*)(e + 1);
   out->dkr_textures = e->dkk_textures;
   out->dkr_images   = e->dkk_images;
   return place_shader(r, control, control + e->dkk_control_size, e->dkk_code_size, e->dkk_scratch, out);
}

/* The worker: a program's own fragment shader, published in it. */
static void shader_work(void *user, mpsc_stack_node_t *node)
{
   vkr_renderer *r = (vkr_renderer*)user;
   dkr_job *job = (dkr_job*)node;
   vkr_program *p = job->program;
   unsigned count = 0;
   const uint32_t *w = NULL;
   int ok;

   if (!p->is_client)
      w = vkr_write_combiner(&r->worker_spv, &r->cfg, &p->desc, 0, &count);
   else if (p->write_fs)
      w = p->write_fs(&r->worker_spv, p->client_key, &count);
   ok = make_own_shader(r, w, count, &p->fs);
   retro_atomic_store_release_int(&p->status, ok ? DKR_FS_READY : DKR_FS_FAILED);
   retro_atomic_fetch_sub_int(&r->job_count, 1);
   mpsc_stack_push(&r->job_free_returned, &job->node);
}

static bool jobs_done(void *ctx)
{
   vkr_renderer *r = (vkr_renderer*)ctx;
   return retro_atomic_load_acquire_int(&r->job_count) == 0;
}

static dkr_job *job_take(vkr_renderer *r)
{
   mpsc_stack_node_t *n = r->job_free;
   if (!n)
      n = mpsc_stack_drain(&r->job_free_returned);
   if (!n)
      return NULL;
   r->job_free = n->next;
   return (dkr_job*)n;
}

/* Hands a program's shader to the worker; a full queue leaves it for the
 * next draw. */
static int shader_queue(vkr_renderer *r, vkr_program *p)
{
   dkr_job *job = job_take(r);
   if (!job)
      return 0;
   job->program = p;
   retro_atomic_store_release_int(&p->status, DKR_FS_PENDING);
   retro_atomic_fetch_add_int(&r->job_count, 1);
   rdp_worker_push(r->worker, &job->node);
   return 1;
}

/* the program's own fragment shader, NULL until it is made */
static const dkr_shader *own_fs(vkr_renderer *r, vkr_program *p)
{
   int status = retro_atomic_load_acquire_int(&p->status);
   if (status == DKR_FS_READY)
      return &p->fs;
   if (status == DKR_FS_EMPTY)
      shader_queue(r, p);
   return NULL;
}

/* ---- drawing ---- */

/* the texture a unit gives a shader: something of its kind where there is
 * none */
static dkr_image *unit_image(vkr_renderer *r, unsigned u)
{
   unsigned h = r->bound[u];
   int none = !h || !r->images[h].dkr_s.dkr_made;
   if (u == VKR_BIND_ZLUT || u == VKR_BIND_TLUT)
      h = none ? r->dummy_uint : h;
   else if (u == VKR_BIND_DEPTH)
      h = none ? r->dummy_depth : h;
   else if (none)
      h = r->dummy_color;
   return &r->images[h];
}

static void set_textures(vkr_renderer *r, DkCmdBuf cmd, uint32_t used)
{
   uint32_t now[DKR_TEXTURES];
   unsigned u, first = DKR_TEXTURES, last = 0;
   for (u = 0; u < DKR_TEXTURES; u++)
   {
      now[u] = r->set_textures[u];
      if (used & (1u << u))
      {
         dkr_image *i = unit_image(r, u);
         now[u] = dkMakeTextureHandle(i->dkr_s.dkr_desc, i->dkr_sampler);
         if (now[u] != r->set_textures[u])
         {
            if (u < first)
               first = u;
            last = u;
         }
      }
      else if (now[u] == 0xffffffffu)
         now[u] = 0; /* (never read: only filled in between two that are) */
   }
   if (first == DKR_TEXTURES)
      return;
   dkCmdBufBindTextures(cmd, DkStage_Fragment, first, now + first, last - first + 1);
   for (u = first; u <= last; u++)
      r->set_textures[u] = now[u];
}

static dkr_store *storage_store(vkr_renderer *r, unsigned unit)
{
   unsigned h = r->bound[unit];
   if (!h || !r->images[h].dkr_s.dkr_made || !r->images[h].dkr_s.dkr_desc_rw)
      h = r->dummy_storage;
   return &r->images[h].dkr_s;
}

static int draw_begin(vkr_renderer *r, int rect, int topology, int indexed)
{
   vkr_program *p = r->current;
   const dkr_shader *vs, *fs = NULL;
   const dkr_layout *layout;
   dkr_store *color, *depth, *zimg[2];
   DkCmdBuf cmd;
   vkr_push push;
   DkBufExtents vb;
   int generic = 0, on, wait;
   unsigned u;

   frame_begin(r);
   if (!p)
      return 0;
   if (topology != VKR_TOPO_LINES && r->enable[VKR_CAP_CULL] && r->cull_mode == VKR_CULL_BOTH)
      return 0;
   if (r->chunks_taken >= DKR_CMD_CHUNKS_ONE)
      submit(r);
   pieces_room(r);

   if (p->is_special)
   {
      vs = &r->vs[p->vs_kind];
      fs = &r->special_fs[p->fs_kind];
      layout = &r->layout_rect;
   }
   else if (p->is_client)
   {
      vs = p->client_vs;
      layout = p->client_layout;
      if (!(r->force_generic && p->fallback))
         fs = own_fs(r, p);
      if (!fs && p->fallback)
         fs = own_fs(r, p->fallback);
      if (!fs)
         return 0;
      generic = 1;
   }
   else
   {
      vs = &r->vs[rect ? VKR_VS_RECT : VKR_VS_TRIANGLE];
      layout = rect ? &r->layout_rect : &r->layout_tri;
      if (!r->force_generic)
         fs = own_fs(r, p);
      if (!fs)
      {
         fs = &r->generic_fs;
         generic = 1;
      }
   }
   if (!targets(r, &color, &depth))
      return 0;

   /* the values first: they may go round the ring, which may hand over
    * what is recorded */
   if (p->has_slot && p->slot_serial != r->serial && p->last_bytes)
      vkr_values_raw(r, p, &p->last, p->last_bytes);
   cmd = draws(r);
   copies_wait(r, cmd);

   /* what the draws before wrote and this one reads, and the other way */
   r->depth_ro = 0;
   wait = read_since(r, color) || read_since(r, depth);
   for (u = 0; u < DKR_TEXTURES; u++)
      if (fs->dkr_textures & (1u << u))
      {
         const dkr_store *s = &unit_image(r, u)->dkr_s;
         if (depth && s == depth)
            r->depth_ro = 1; /* read only for it, then */
         wait |= drawn_since(r, s);
      }
   zimg[0] = zimg[1] = NULL;
   if (fs->dkr_images)
   {
      zimg[0] = storage_store(r, VKR_BIND_DEPTH_Z);
      zimg[1] = storage_store(r, VKR_BIND_DEPTH_DZ);
      for (u = 0; u < 2; u++)
         wait |= drawn_since(r, zimg[u]) || read_since(r, zimg[u]);
   }
   if (r->depth_ro)
      wait = drawn_since(r, depth) || read_since(r, color) || wait;
   if (wait)
      fragments_wait(r, cmd);
   note_use(r, color, DKR_WRITTEN);
   if (depth)
      note_use(r, depth, r->depth_ro ? DKR_READ
            : r->enable[VKR_CAP_DEPTH_TEST] && r->depth_write_on ? DKR_WRITTEN : DKR_KEPT);
   for (u = 0; u < DKR_TEXTURES; u++)
      if (fs->dkr_textures & (1u << u))
         note_use(r, &unit_image(r, u)->dkr_s, DKR_READ);
   for (u = 0; u < 2; u++)
      if (zimg[u])
      {
         uint32_t handle = dkMakeImageHandle(zimg[u]->dkr_desc_rw);
         note_use(r, zimg[u], DKR_WRITTEN);
         if (handle != r->set_images[u])
         {
            dkCmdBufBindImages(cmd, DkStage_Fragment, u, &handle, 1);
            r->set_images[u] = handle;
         }
      }

   bind_targets(r, cmd, color, depth);
   if (r->dirty_vp)
      flush_viewport(r, cmd);
   set_blend(r, cmd, r->enable[VKR_CAP_BLEND], !r->no_rgb, !r->no_alpha);
   on = r->enable[VKR_CAP_POLY_OFFSET];
   set_raster(r, cmd, r->enable[VKR_CAP_CULL] && topology != VKR_TOPO_LINES ? r->cull_mode : 0, r->depth_clamp,
         on ? r->bias_units : 0.f, on ? r->bias_factor : 0.f);
   set_depth(r, cmd, r->enable[VKR_CAP_DEPTH_TEST], r->depth_write_on && !r->depth_ro, r->depth_cmp);
   set_shaders(r, cmd, vs, fs);
   set_layout(r, cmd, layout);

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
   set_push(r, cmd, &push);
   if (r->set_values != r->values)
   {
      DkBufExtents b;
      b.addr = r->values;
      b.size = DKR_VALUES_BYTES;
      dkCmdBufBindUniformBuffers(cmd, DkStage_Vertex, DKR_UBO_VALUES, &b, 1);
      dkCmdBufBindUniformBuffers(cmd, DkStage_Fragment, DKR_UBO_VALUES, &b, 1);
      r->set_values = r->values;
   }
   set_textures(r, cmd, fs->dkr_textures);
   vb.addr = ring_addr(r, r->vb_offset);
   vb.size = r->vb_bytes;
   dkCmdBufBindVtxBuffers(cmd, 0, &vb, 1);
   if (indexed && !r->set_index)
   {
      dkCmdBufBindIdxBuffer(cmd, DkIdxFormat_Uint16, r->ring_gpu);
      r->set_index = 1;
   }
   r->geo_pending = DKR_NOTHING;
   return 1;
}

vkr_tri_vertex *vkr_tri_reserve(vkr_renderer *r, unsigned count)
{
   return (vkr_tri_vertex*)vkr_vertex_reserve(r, count, sizeof(vkr_tri_vertex));
}

vkr_rect_vertex *vkr_rect_reserve(vkr_renderer *r, unsigned count)
{
   return (vkr_rect_vertex*)vkr_vertex_reserve(r, count, sizeof(vkr_rect_vertex));
}

uint16_t *vkr_index_reserve(vkr_renderer *r, unsigned count)
{
   return (uint16_t*)geo_take(r, count * sizeof(uint16_t), 2, &r->ib_offset);
}

void *vkr_vertex_reserve(vkr_renderer *r, unsigned count, size_t stride)
{
   r->vb_bytes = (uint32_t)(count * stride);
   return geo_take(r, (size_t)count * stride, 16, &r->vb_offset);
}

void *vkr_vertex_open(vkr_renderer *r, unsigned count, size_t stride)
{
   void *v = vkr_vertex_reserve(r, count, stride);
   r->open_at  = r->vb_offset;
   r->open_end = r->vb_offset + (uint64_t)count * stride;
   r->open_valid = v != NULL;
   return v;
}

void vkr_vertex_close(vkr_renderer *r, size_t used)
{
   /* the rest given back while nothing was reserved after it */
   if (r->open_valid && r->ring_head == r->open_end && used <= r->open_end - r->open_at)
      r->ring_head = r->open_at + used;
   r->open_valid = 0;
}

static DkPrimitive primitive(int topology)
{
   return topology == VKR_TOPO_STRIP ? DkPrimitive_TriangleStrip
      : topology == VKR_TOPO_LINES ? DkPrimitive_Lines : DkPrimitive_Triangles;
}

void vkr_draw_tris(vkr_renderer *r, int topology, unsigned vertices, unsigned indices)
{
   if ((!vertices && !indices) || !draw_begin(r, 0, topology, indices != 0))
      return;
   if (indices)
      dkCmdBufDrawIndexed(r->draws.dkr_cmd, primitive(topology), indices, 1,
            (uint32_t)(r->ib_offset % r->ring_bytes / sizeof(uint16_t)), 0, 0);
   else
      dkCmdBufDraw(r->draws.dkr_cmd, primitive(topology), vertices, 1, 0, 0);
}

void vkr_draw_rects(vkr_renderer *r, int topology, unsigned vertices)
{
   topology = topology == VKR_TOPO_STRIP ? VKR_TOPO_STRIP : VKR_TOPO_TRIANGLES;
   if (!vertices || !draw_begin(r, 1, topology, 0))
      return;
   dkCmdBufDraw(r->draws.dkr_cmd, primitive(topology), vertices, 1, 0, 0);
}

void vkr_draw_line(vkr_renderer *r, unsigned vertices, float width)
{
   if (!vertices || !draw_begin(r, 0, VKR_TOPO_LINES, 0))
      return;
   if (width < 1.f)
      width = 1.f;
   if (width > r->caps.max_line_width)
      width = r->caps.max_line_width;
   if (width != r->set_line_width)
   {
      dkCmdBufSetLineWidth(r->draws.dkr_cmd, width);
      r->set_line_width = width;
   }
   dkCmdBufDraw(r->draws.dkr_cmd, DkPrimitive_Lines, vertices, 1, 0, 0);
}

/* (not kept here: the motion pass of an upscaler, which deko3d has none
 * of, is what asks for them) */
int  vkr_writers(vkr_renderer *r, int on) { (void)r; (void)on; return 0; }
void vkr_writer(vkr_renderer *r, unsigned name) { (void)r; (void)name; }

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
   on = on != 0;
   if (r->enable[cap] == on)
      return;
   r->enable[cap] = on;
   if (cap == VKR_CAP_SCISSOR)
      r->dirty_vp = 1;
}

int vkr_is_enabled(const vkr_renderer *r, int cap) { return r->enable[cap]; }

void vkr_set_clamp(vkr_renderer *r, int depth_clamp, int clip)
{
   r->depth_clamp = depth_clamp != 0;
   r->clip = clip;
}

void vkr_cull(vkr_renderer *r, int mode) { r->cull_mode = mode; }
void vkr_depth_write(vkr_renderer *r, int on) { r->depth_write_on = on != 0; }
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

/* ---- the renderer's own rects: clears and blits ---- */

/* the box of pixels a rect covers: the whole of the target's when told so */
typedef struct dkr_box { float x0, y0, x1, y1; } dkr_box;

/* One rect over pixels of @color or @depth, rows as they lie in memory,
 * giving the fragment shader @fs the colour @a, or, with @coords, texture
 * coordinates from a[0], a[1] to a[2], a[3]. What it sets is the next
 * draw's to set again. */
static void quad(vkr_renderer *r, dkr_store *color, dkr_store *depth, const dkr_box *box, float z,
      const float *a, int coords, const dkr_shader *fs, dkr_store *source, unsigned sampler, int rgb, int alpha)
{
   const dkr_store *t = color ? color : depth;
   vkr_rect_vertex *v;
   uint64_t at;
   DkCmdBuf cmd;
   DkViewport vp;
   DkScissor sc;
   DkBufExtents vb;
   unsigned k;

   v = (vkr_rect_vertex*)ring_take(r, 4 * sizeof(*v), 16, &at);
   if (!v)
      return;
   for (k = 0; k < 4; k++)
   {
      v[k].x = 2.f * ((k & 1) ? box->x1 : box->x0) / (float)t->dkr_w - 1.f;
      v[k].y = 2.f * ((k & 2) ? box->y1 : box->y0) / (float)t->dkr_h - 1.f;
      v[k].z = z;
      v[k].w = 1.f;
      if (coords)
      {
         v[k].s0 = (k & 1) ? a[2] : a[0];
         v[k].t0 = (k & 2) ? a[3] : a[1];
         v[k].s1 = v[k].t1 = 0.f;
      }
      else
      {
         v[k].s0 = a[0];
         v[k].t0 = a[1];
         v[k].s1 = a[2];
         v[k].t1 = a[3];
      }
   }
   cmd = draws(r);
   copies_wait(r, cmd);
   if (drawn_since(r, source) || read_since(r, color) || read_since(r, depth))
      fragments_wait(r, cmd);
   note_use(r, source, DKR_READ);
   note_use(r, color, DKR_WRITTEN);
   note_use(r, depth, DKR_WRITTEN);
   bind_targets(r, cmd, color, depth);
   vp.x = vp.y = 0.f;
   vp.width  = (float)t->dkr_w;
   vp.height = (float)t->dkr_h;
   vp.near = 0.f;
   vp.far  = 1.f;
   dkCmdBufSetViewports(cmd, 0, &vp, 1);
   sc.x = sc.y = 0;
   sc.width  = t->dkr_w;
   sc.height = t->dkr_h;
   dkCmdBufSetScissors(cmd, 0, &sc, 1);
   r->dirty_vp = 1;
   set_blend(r, cmd, 0, rgb, alpha);
   set_raster(r, cmd, VKR_CULL_NONE, 1, 0.f, 0.f);
   set_depth(r, cmd, depth != NULL, depth != NULL, VKR_CMP_ALWAYS);
   set_shaders(r, cmd, &r->quad_vs, fs);
   set_layout(r, cmd, &r->layout_rect);
   if (source)
   {
      uint32_t handle = dkMakeTextureHandle(source->dkr_desc, sampler);
      if (handle != r->set_textures[VKR_BIND_TEX0])
      {
         dkCmdBufBindTextures(cmd, DkStage_Fragment, VKR_BIND_TEX0, &handle, 1);
         r->set_textures[VKR_BIND_TEX0] = handle;
      }
   }
   vb.addr = ring_addr(r, at);
   vb.size = 4 * sizeof(*v);
   dkCmdBufBindVtxBuffers(cmd, 0, &vb, 1);
   dkCmdBufDraw(cmd, DkPrimitive_TriangleStrip, 4, 1, 0, 0);
}

/* the clears of whole targets, by the GPU's own */
static void clear_targets(vkr_renderer *r, dkr_store *color, dkr_store *depth, const float *rgba, float z)
{
   DkCmdBuf cmd = draws(r);
   DkScissor sc;
   copies_wait(r, cmd);
   if (read_since(r, color) || read_since(r, depth))
      fragments_wait(r, cmd);
   note_use(r, color, DKR_WRITTEN);
   note_use(r, depth, DKR_WRITTEN);
   bind_targets(r, cmd, color, depth);
   sc.x = sc.y = 0;
   sc.width = sc.height = 16384;
   dkCmdBufSetScissors(cmd, 0, &sc, 1);
   r->dirty_vp = 1;
   if (color && rgba)
      dkCmdBufClearColor(cmd, 0, DkColorMask_RGBA, rgba);
   if (depth)
      dkCmdBufClearDepthStencil(cmd, true, z, 0, 0);
}

void vkr_clear_color(vkr_renderer *r, float cr, float g, float b, float a)
{
   float c[4];
   dkr_store *color, *depth;
   frame_begin(r);
   if (!targets(r, &color, &depth) || !color)
      return;
   c[0] = cr;
   c[1] = g;
   c[2] = b;
   c[3] = a;
   clear_targets(r, color, NULL, c, 0.f);
}

void vkr_clear_depth(vkr_renderer *r, float z)
{
   dkr_store *color, *depth;
   frame_begin(r);
   if (!r->draw_fbo || !targets(r, &color, &depth) || !depth)
      return;
   clear_targets(r, NULL, depth, NULL, z);
}

/* As glClear: inside the scissor while it is on, and only what the colour
 * mask writes: a rect where it is not the whole target or all of it */
void vkr_clear_masked(vkr_renderer *r, const float *rgba, int depth, float z)
{
   dkr_store *c, *d;
   const dkr_store *t;
   int x0 = 0, y0 = 0, x1, y1;

   frame_begin(r);
   if (!r->draw_fbo || !targets(r, &c, &d))
      return;
   t = c ? c : d;
   if (!rgba || (r->no_rgb && r->no_alpha))
      c = NULL;
   if (!depth)
      d = NULL;
   if (!c && !d)
      return;
   x1 = t->dkr_w;
   y1 = t->dkr_h;
   if (r->enable[VKR_CAP_SCISSOR])
   {
      if (r->sc[0] > x0) x0 = r->sc[0];
      if (r->sc[1] > y0) y0 = r->sc[1];
      if (r->sc[0] + r->sc[2] < x1) x1 = r->sc[0] + r->sc[2];
      if (r->sc[1] + r->sc[3] < y1) y1 = r->sc[1] + r->sc[3];
   }
   if (x1 <= x0 || y1 <= y0)
      return;
   if (x0 == 0 && y0 == 0 && x1 == t->dkr_w && y1 == t->dkr_h && !(c && (r->no_rgb || r->no_alpha)))
      clear_targets(r, c, d, rgba, z);
   else
   {
      static const float none[4] = { 0.f, 0.f, 0.f, 0.f };
      dkr_box box;
      box.x0 = (float)x0;
      box.y0 = (float)y0;
      box.x1 = (float)x1;
      box.y1 = (float)y1;
      quad(r, c, d, &box, z, c ? rgba : none, 0, &r->quad_fs[DXQ_FS_CLEAR], NULL, 0,
            c && !r->no_rgb, c && !r->no_alpha);
   }
}

/* GL clips the source rectangle, scaling the destination with it. */
static void blit_clip_axis(int size, int *s0, int *s1, int *d0, int *d1)
{
   int sa = *s0, sb = *s1, da = *d0, db = *d1;
   int lo = sa < sb ? sa : sb, hi = sa < sb ? sb : sa;
   float scale;

   if (lo >= 0 && hi <= size)
      return;
   scale = hi != lo ? (float)(db - da) / (float)(sb - sa) : 0.f;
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

static void blit_rect(vkr_renderer *r, dkr_store *src, dkr_store *color, dkr_store *depth,
      int sx0, int sy0, int sx1, int sy1, int dx0, int dy0, int dx1, int dy1, int linear)
{
   float a[4];
   dkr_box box;
   blit_clip_axis(src->dkr_w, &sx0, &sx1, &dx0, &dx1);
   blit_clip_axis(src->dkr_h, &sy0, &sy1, &dy0, &dy1);
   if (sx0 == sx1 || sy0 == sy1 || dx0 == dx1 || dy0 == dy1)
      return;
   a[0] = (float)sx0 / (float)src->dkr_w;
   a[1] = (float)sy0 / (float)src->dkr_h;
   a[2] = (float)sx1 / (float)src->dkr_w;
   a[3] = (float)sy1 / (float)src->dkr_h;
   box.x0 = (float)dx0;
   box.y0 = (float)dy0;
   box.x1 = (float)dx1;
   box.y1 = (float)dy1;
   quad(r, color, depth, &box, 0.f, a, 1, &r->quad_fs[depth ? DXQ_FS_DEPTH_COPY : DXQ_FS_COPY], src,
         linear ? r->linear_clamp : r->point_clamp, color != NULL, color != NULL);
}

int vkr_blit(vkr_renderer *r, unsigned read, unsigned draw,
      int sx0, int sy0, int sx1, int sy1, int dx0, int dy0, int dx1, int dy1,
      int color, int depth, int linear)
{
   dkr_store *src, *dst;

   frame_begin(r);
   if (!read || read >= DKR_MAX_FBOS || draw >= DKR_MAX_FBOS)
      return 0;
   if (color)
   {
      src = &r->images[r->fbos[read].dkr_color].dkr_s;
      if (!r->fbos[read].dkr_color || !src->dkr_made)
         return 0;
      if (draw == 0)
      {
         if (!window_image(r))
            return 0;
         dst = r->win;
      }
      else
      {
         dst = &r->images[r->fbos[draw].dkr_color].dkr_s;
         if (!r->fbos[draw].dkr_color || !dst->dkr_made || !color_attachable(dst->dkr_fmt) || dst == src)
            return 0;
      }
      blit_rect(r, src, dst, NULL, sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, linear);
   }
   if (depth)
   {
      src = &r->images[r->fbos[read].dkr_depth].dkr_s;
      dst = &r->images[r->fbos[draw].dkr_depth].dkr_s;
      if (!draw || !r->fbos[read].dkr_depth || !r->fbos[draw].dkr_depth || !src->dkr_made || !dst->dkr_made
            || dst->dkr_fmt != VKR_FMT_DEPTH || src == dst)
         return color;
      blit_rect(r, src, NULL, dst, sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1, 0);
   }
   return 1;
}

/* ---- readback ---- */

vkr_readback *vkr_readback_new(vkr_renderer *r, size_t bytes)
{
   vkr_readback *rb = (vkr_readback*)calloc(1, sizeof(*rb));
   if (!rb)
      return NULL;
   rb->backend = VKR_BACKEND_DEKO3D;
   rb->dkr_bytes = (uint32_t)((bytes ? bytes : 1) + DK_MEMBLOCK_ALIGNMENT - 1) & ~(uint32_t)(DK_MEMBLOCK_ALIGNMENT - 1);
   rb->dkr_mem = make_memory(r, rb->dkr_bytes, DkMemBlockFlags_CpuCached | DkMemBlockFlags_GpuCached);
   if (!rb->dkr_mem)
   {
      free(rb);
      return NULL;
   }
   return rb;
}

/* until the GPU is done with the submission @serial was the number of */
static void wait_serial(vkr_renderer *r, uint32_t serial)
{
   if (serial == r->serial)
      submit(r);
   while (r->done < serial && wait_oldest(r))
      ;
}

void vkr_readback_delete(vkr_renderer *r, vkr_readback *rb)
{
   if (!rb)
      return;
   if (rb->dkr_pending)
      wait_serial(r, rb->dkr_serial);
   drop_memory(r, rb->dkr_mem);
   free(rb);
}

void vkr_readback_tex(vkr_renderer *r, vkr_readback *rb, unsigned tex, int x, int y, unsigned w, unsigned hgt)
{
   dkr_store *s;
   DkCmdBuf cmd;
   DkImageView v;
   DkImageRect from;
   DkCopyBuf to;
   unsigned bpp;
   if (!rb || !tex || tex >= DKR_MAX_IMAGES)
      return;
   s = &r->images[tex].dkr_s;
   if (!s->dkr_made || !w || !hgt || x < 0 || y < 0 || x + (int)w > s->dkr_w || y + (int)hgt > s->dkr_h)
      return;
   bpp = dkr_formats[s->dkr_fmt].dkr_bpp;
   if ((uint64_t)w * hgt * bpp > rb->dkr_bytes)
      return;
   frame_begin(r);
   pieces_room(r);
   cmd = draws(r);
   full_barrier(r, cmd, 0);
   r->epoch++;
   r->full_epoch++;
   view_of(&v, s);
   from.x = (uint32_t)x;
   from.y = (uint32_t)y;
   from.z = 0;
   from.width  = w;
   from.height = hgt;
   from.depth  = 1;
   to.addr = dkMemBlockGetGpuAddr(rb->dkr_mem);
   to.rowLength   = w * bpp;
   to.imageHeight = 0;
   dkCmdBufCopyImageToBuffer(cmd, &v, &from, &to, 0);
   note_use(r, s, DKR_READ);
   r->copied = 1; /* what is drawn next may write over it */
   r->read_by_cpu = 1;
   rb->dkr_serial  = r->serial;
   rb->dkr_pending = 1;
}

void vkr_readback_fbo(vkr_renderer *r, vkr_readback *rb, int x, int y, unsigned w, unsigned hgt, int depth)
{
   const dkr_fbo *o = &r->fbos[r->read_fbo];
   vkr_readback_tex(r, rb, depth ? o->dkr_depth : o->dkr_color, x, y, w, hgt);
}

int vkr_readback_ready(vkr_renderer *r, vkr_readback *rb, int wait)
{
   if (!rb || !rb->dkr_pending)
      return 1;
   if (wait)
      wait_serial(r, rb->dkr_serial); /* a real CPU reader */
   else
   {
      poll_done(r);
      if (r->done < rb->dkr_serial)
         return 0;
   }
   dkMemBlockFlushCpuCache(rb->dkr_mem, 0, rb->dkr_bytes);
   rb->dkr_pending = 0;
   return 1;
}

const void *vkr_readback_data(vkr_readback *rb)
{
   return rb ? dkMemBlockGetCpuAddr(rb->dkr_mem) : NULL;
}

/* ---- programs ---- */

static vkr_program *program_new(vkr_renderer *r)
{
   vkr_program *p;
   int pooled = r->n_programs < DKR_MAX_PROGRAMS;
   if (pooled)
      p = &r->programs[r->n_programs++];
   else
      p = (vkr_program*)malloc(sizeof(*p));
   if (!p)
      return NULL;
   memset(p, 0, sizeof(*p));
   p->r = r;
   p->in_pool = pooled;
   retro_atomic_int_init(&p->status, DKR_FS_EMPTY);
   return p;
}

vkr_program *vkr_combiner_new(vkr_renderer *r, const vkr_combiner_desc *desc, int rect)
{
   vkr_program *p = program_new(r);
   (void)rect; /* said again by each draw */
   if (p)
      p->desc = *desc;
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
   int ok = 1;
   if (desc->layout.count > VKR_CLIENT_ATTRS)
      return NULL;
   p = program_new(r);
   if (!p)
      return NULL;
   p->is_client = 1;
   p->fallback = desc->fallback;
   if (desc->fallback && !desc->vs)
   {
      p->client_vs     = desc->fallback->client_vs;
      p->client_layout = desc->fallback->client_layout;
   }
   else
   {
      unsigned k;
      ok = make_shader(r, r->scratch, desc->vs, desc->vs_words, &p->own_vs);
      layout_begin(&p->own_layout, desc->layout.stride);
      for (k = 0; k < desc->layout.count; k++)
         ok &= attribute(&p->own_layout, desc->layout.attrs[k].location, desc->layout.attrs[k].format,
               desc->layout.attrs[k].offset);
      p->client_vs     = &p->own_vs;
      p->client_layout = &p->own_layout;
   }
   if (desc->fs)
   {
      /* made now: a client's given shader is part of its load */
      int made = make_shader(r, r->scratch, desc->fs, desc->fs_words, &p->fs);
      retro_atomic_store_release_int(&p->status, made ? DKR_FS_READY : DKR_FS_FAILED);
      ok &= made;
   }
   else
   {
      p->write_fs = desc->write_fs;
      memcpy(p->client_key, desc->key, sizeof(p->client_key));
      ok &= p->write_fs != NULL;
   }
   if (!ok || !p->client_vs)
   {
      vkr_program_delete(r, p);
      return NULL;
   }
   return p;
}

/* A shader does not depend on the state here: the program's own is made
 * once, whatever the state is now */
static int client_prewarm(vkr_renderer *r, vkr_program *p, int wait)
{
   if (retro_atomic_load_acquire_int(&p->status) != DKR_FS_EMPTY)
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

/* Its code stays where it is: the memory is one renderer's, and as large
 * as a session's shaders (past it the generic ones draw) */
void vkr_program_delete(vkr_renderer *r, vkr_program *p)
{
   if (!p)
      return;
   if (r->worker)
      rdp_worker_wait(r->worker, jobs_done, r);
   if (r->current == p)
      r->current = NULL;
   if (r->set_vs == &p->own_vs || r->set_fs == &p->fs)
      r->set_vs = r->set_fs = NULL;
   if (r->set_layout == &p->own_layout)
      r->set_layout = NULL;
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
   uint64_t at;
   if (bytes > sizeof(CombinerValues))
      return;
   frame_begin(r);
   /* nothing changed since this submission's: the GPU reads that one */
   if (p->has_slot && p->slot_serial == r->serial && p->last_bytes == bytes && !memcmp(&p->last, v, bytes))
   {
      r->values = p->slot;
      return;
   }
   dst = ring_take(r, DKR_VALUES_BYTES, DK_UNIFORM_BUF_ALIGNMENT, &at);
   if (!dst)
      return;
   memcpy(dst, v, bytes);
   if (v != &p->last)
      memcpy(&p->last, v, bytes);
   p->last_bytes = bytes;
   p->slot = ring_addr(r, at);
   p->slot_serial = r->serial;
   p->has_slot = 1;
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

void vkr_reserve(vkr_renderer *r, uint64_t textures, uint64_t colors, uint64_t depths)
{
   uint64_t plain = textures + colors;
   r->reserving = 1;
   while (plain)
   {
      uint32_t bytes = plain > 4 * (uint64_t)DKR_BLOCK_BYTES ? 4 * DKR_BLOCK_BYTES : (uint32_t)plain;
      if (!block_new(r, bytes, 0))
         break;
      plain -= bytes;
   }
   if (depths)
      block_new(r, (uint32_t)(depths > 8 * (uint64_t)DKR_BLOCK_BYTES ? 8 * DKR_BLOCK_BYTES : depths), 1);
   r->reserving = 0;
}

unsigned vkr_blocks_grown(const vkr_renderer *r) { return r->grown; }

/* deko3d has no temporal upscaler */
int vkr_upscaler_init(vkr_renderer *r) { (void)r; return 0; }

void vkr_present_upscaled(vkr_renderer *r, const vkr_upscaler_frame *u)
{
   (void)u;
   vkr_present(r);
}

void vkr_present(vkr_renderer *r)
{
   struct retro_deko3d_image image;
   frame_begin(r);
   r->geo_pending = r->lend_pending = DKR_NOTHING;
   if (!window_image(r))
      return;
   draws(r); /* a frame of nothing new has its fence too */
   submit(r);
   image.image = &r->win->dkr_dk;
   image.x = image.y = 0;
   image.width  = image.image_width  = r->win->dkr_w;
   image.height = image.image_height = r->win->dkr_h;
   r->dk->set_image(r->dk->handle, &image,
         &r->submissions[(r->first_submission + r->n_submissions - 1) % DKR_MAX_SUBMISSIONS].dkr_fence);
   r->presented_w = r->win->dkr_w;
   r->presented_h = r->win->dkr_h;
   r->window_wait = 1;
}

void vkr_presented_size(const vkr_renderer *r, unsigned *w, unsigned *h)
{
   *w = r->presented_w;
   *h = r->presented_h;
}

const vkr_caps *vkr_get_caps(const vkr_renderer *r) { return &r->caps; }

/* ---- creation ---- */

static unsigned make_dummy(vkr_renderer *r, int fmt)
{
   static const uint32_t zero = 0;
   unsigned h = vkr_texture_new(r);
   vkr_texture_init(r, h, fmt, 1, 1, 1, 0, 1, &zero, dkr_formats[fmt].dkr_bpp);
   return h;
}

static int make_tables(vkr_renderer *r)
{
   const uint32_t images   = DKR_MAX_DESCRIPTORS * sizeof(DkImageDescriptor);
   const uint32_t samplers = (DKR_SAMPLERS * (uint32_t)sizeof(DkSamplerDescriptor) + 255u) & ~255u;
   uint8_t *cpu;
   DkGpuAddr gpu;
   int f, g, m, s, t, l;
   unsigned k;
   r->tables = make_memory(r, images + samplers + DKR_PUSH_BYTES,
         DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_ZeroFillInit);
   if (!r->tables)
      return 0;
   cpu = (uint8_t*)dkMemBlockGetCpuAddr(r->tables);
   gpu = dkMemBlockGetGpuAddr(r->tables);
   r->image_desc       = (DkImageDescriptor*)cpu;
   r->image_desc_gpu   = gpu;
   r->sampler_desc     = (DkSamplerDescriptor*)(cpu + images);
   r->sampler_desc_gpu = gpu + images;
   r->push_gpu         = gpu + images + samplers;
   for (k = DKR_MAX_DESCRIPTORS - 1; k > 0; k--)
      r->desc_free[r->n_desc_free++] = (uint16_t)k;
   /* every sampler a texture can ask for, but for anisotropy */
   for (f = 0; f < 2; f++)
      for (g = 0; g < 2; g++)
         for (m = 0; m < 2; m++)
            for (s = 0; s < 3; s++)
               for (t = 0; t < 3; t++)
                  for (l = 0; l < 2; l++)
                     sampler_write(r, sampler_plain(f, g, m, s, t, l), f, g, m, s, t, l, 0.f);
   r->point_clamp  = sampler_plain(0, 0, 0, VKR_WRAP_CLAMP, VKR_WRAP_CLAMP, 0);
   r->linear_clamp = sampler_plain(1, 1, 0, VKR_WRAP_CLAMP, VKR_WRAP_CLAMP, 0);
   return 1;
}

vkr_renderer *vkr_create_deko3d(const struct retro_hw_render_interface_deko3d *dk, const vkr_shader_config *cfg,
      const void *cache, size_t cache_size)
{
   vkr_renderer *r;
   DkCmdBufMaker cm;
   DkQueueMaker qm;
   uint32_t mask;
   unsigned i;

   if (!dk || !dk->device || dk->interface_version < 1)
      return NULL;
   r = (vkr_renderer*)calloc(1, sizeof(*r));
   if (!r)
      return NULL;
   r->backend = VKR_BACKEND_DEKO3D;
   dkk_open(&r->kept, dkb_version(), cache, cache_size);
   r->dk  = dk;
   r->dev = dk->device;
   r->cfg = *cfg;
   r->cfg.writers     = 0;
   r->cfg.interlock   = 0;
   r->cfg.msaa        = 0;
   r->cfg.ms_resolved = 1;
   r->force_generic = getenv("GLIDEN64_VULKAN") != NULL && strcmp(getenv("GLIDEN64_VULKAN"), "generic") == 0;
   /* tools/ci: a ring small enough to go round many times in a short test */
   r->ring_bytes = DKR_RING_BYTES;
   if (getenv("GLIDEN64_RING_BYTES"))
   {
      size_t want = (size_t)strtoul(getenv("GLIDEN64_RING_BYTES"), NULL, 0) & ~(size_t)(DK_MEMBLOCK_ALIGNMENT - 1);
      if (want >= 64u * 1024 && want < r->ring_bytes)
         r->ring_bytes = want;
   }

   r->caps.max_texture_size  = 16384;
   r->caps.max_anisotropy    = 16.f;
   r->caps.max_samples       = 1;
   r->caps.max_line_width    = 10.f;
   r->caps.storage_images    = 1;
   r->caps.n64_depth_compare = r->cfg.n64_depth_compare;

#ifndef __SWITCH2__
   DKB_BINDINGS(&r->bindings);
   r->scratch        = malloc(mxw_scratch_size());
   r->worker_scratch = malloc(mxw_scratch_size());
   if (!r->scratch || !r->worker_scratch)
      goto fail;
#endif

   r->images     = (dkr_image*)calloc(DKR_MAX_IMAGES, sizeof(dkr_image));
   r->image_free = (uint32_t*)malloc(DKR_MAX_IMAGES * sizeof(uint32_t));
   r->fbos       = (dkr_fbo*)calloc(DKR_MAX_FBOS, sizeof(dkr_fbo));
   r->fbo_free   = (uint32_t*)malloc(DKR_MAX_FBOS * sizeof(uint32_t));
   r->stock      = (dkr_store*)calloc(DKR_MAX_STOCK, sizeof(dkr_store));
   r->extents    = (dkr_extent*)malloc(DKR_MAX_EXTENTS * sizeof(dkr_extent));
   r->desc_free  = (uint16_t*)malloc(DKR_MAX_DESCRIPTORS * sizeof(uint16_t));
   r->retired    = (dkr_retired*)malloc(DKR_MAX_RETIRED * sizeof(dkr_retired));
   r->jobs       = (dkr_job*)calloc(DKR_MAX_JOBS, sizeof(dkr_job));
   r->programs   = (vkr_program*)calloc(DKR_MAX_PROGRAMS, sizeof(vkr_program));
   if (!r->images || !r->image_free || !r->fbos || !r->fbo_free || !r->stock || !r->extents || !r->desc_free
         || !r->retired || !r->jobs || !r->programs)
      goto fail;
   for (i = DKR_MAX_IMAGES - 1; i > 0; i--)
      r->image_free[r->n_image_free++] = i;
   for (i = DKR_MAX_FBOS - 1; i > 0; i--)
      r->fbo_free[r->n_fbo_free++] = i;
   mpsc_stack_init(&r->job_free_returned);
   retro_atomic_int_init(&r->job_count, 0);
   retro_atomic_int_init(&r->code_at, 0);
   for (i = 0; i < DKR_MAX_JOBS; i++)
   {
      r->jobs[i].node.next = r->job_free;
      r->job_free = &r->jobs[i].node;
   }
   if (!spv_init(&r->spv) || !spv_init(&r->worker_spv))
      goto fail;

   r->serial = 1;
   r->epoch = r->full_epoch = 1;
   r->geo_pending = r->lend_pending = DKR_NOTHING;
   mask = dk->get_sync_index_mask(dk->handle);
   for (r->n_frames = 0; r->n_frames < DKR_MAX_FRAMES && (mask >> r->n_frames) != 0; r->n_frames++)
      ;
   if (!r->n_frames)
      r->n_frames = 1;
   r->win = &r->window[0];
   r->window_wait = 1;

   /* GL's defaults, which the plugins rely on until they set their own */
   r->sc[2] = r->sc[3] = 16384;
   r->vp[2] = r->vp[3] = 1.f;
   r->depth_write_on = 1;

   r->code    = make_memory(r, DKR_CODE_BYTES, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code);
   r->ring    = make_memory(r, (uint32_t)r->ring_bytes, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
   r->cmd_mem = make_memory(r, DKR_CMD_CHUNKS * DKR_CMD_CHUNK, DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached);
   if (!r->code || !r->ring || !r->cmd_mem || !make_tables(r))
      goto fail;
   r->code_cpu = (uint8_t*)dkMemBlockGetCpuAddr(r->code);
   r->ring_cpu = (uint8_t*)dkMemBlockGetCpuAddr(r->ring);
   r->ring_gpu = dkMemBlockGetGpuAddr(r->ring);
   r->values   = r->ring_gpu; /* (of a program that has none) */
   dkCmdBufMakerDefaults(&cm, r->dev);
   cm.userData = r;
   cm.cbAddMem = add_commands;
   r->draws.dkr_cmd  = dkCmdBufCreate(&cm);
   r->copies.dkr_cmd = dkCmdBufCreate(&cm);
   if (!r->draws.dkr_cmd || !r->copies.dkr_cmd)
      goto fail;

   /* the shaders before the queue, whose scratch memory is what they need:
    * a plugin's generic combiner has as many inputs as GLideN64's, or
    * fewer than the room made for here */
   r->warp_scratch = DKR_CLIENT_SCRATCH;
   if (!create_shaders(r))
      goto fail;
   dkQueueMakerDefaults(&qm, r->dev);
   qm.flags = DkQueueFlags_Graphics;
   /* (in steps of 2 KB: drako3d rounds what is between down) */
   qm.perWarpScratchMemorySize = (r->warp_scratch + 2047u) & ~2047u;
   r->queue = dkQueueCreate(&qm);
   if (!r->queue)
      goto fail;

   r->reserving     = 1;
   r->dummy_color   = make_dummy(r, VKR_FMT_RGBA8);
   r->dummy_uint    = make_dummy(r, VKR_FMT_R32UI);
   r->dummy_depth   = make_dummy(r, VKR_FMT_R32F);
   r->dummy_storage = make_dummy(r, VKR_FMT_R32F);
   r->reserving     = 0;
   if (!r->images[r->dummy_storage].dkr_s.dkr_made)
      goto fail;

   r->worker = rdp_worker_new(NULL, shader_work, r, 0);
   if (!r->worker)
      goto fail;
   return r;

fail:
   vkr_destroy(r);
   return NULL;
}

void vkr_destroy(vkr_renderer *r)
{
   unsigned i;
   if (!r)
      return;
   if (r->worker)
      rdp_worker_free(r->worker);
   /* the frontend keeps no image of the renderer's, nor does the GPU read
    * one: the frames handed over are waited for, and all that was given to
    * the queue */
   if (r->queue)
   {
      r->dk->set_image(r->dk->handle, NULL, NULL);
      r->dk->wait_sync_index(r->dk->handle);
      dkQueueWaitIdle(r->queue);
      dkQueueDestroy(r->queue);
   }
   if (r->draws.dkr_cmd)
      dkCmdBufDestroy(r->draws.dkr_cmd);
   if (r->copies.dkr_cmd)
      dkCmdBufDestroy(r->copies.dkr_cmd);
   for (i = 0; i < r->n_blocks; i++)
      drop_memory(r, r->blocks[i].dkr_mem);
   drop_memory(r, r->cmd_mem);
   drop_memory(r, r->ring);
   drop_memory(r, r->tables);
   drop_memory(r, r->code);
   spv_free(&r->spv);
   spv_free(&r->worker_spv);
   dkb_free();
   dkk_free(&r->kept);
   free(r->scratch);
   free(r->worker_scratch);
   free(r->images);
   free(r->image_free);
   free(r->fbos);
   free(r->fbo_free);
   free(r->stock);
   free(r->extents);
   free(r->desc_free);
   free(r->retired);
   free(r->jobs);
   free(r->programs);
   free(r);
}

/* What there is of a pipeline cache: the combiners' own shaders */
void *vkr_destroy_taking_cache(vkr_renderer *r, size_t *size, int *changed)
{
   void *kept;
   *size = 0;
   *changed = 0;
   if (!r)
      return NULL;
   /* the worker is through with them when it is gone */
   if (r->worker)
      rdp_worker_free(r->worker);
   r->worker = NULL;
   kept = dkk_take(&r->kept, size, changed);
   vkr_destroy(r);
   return kept;
}

#endif
