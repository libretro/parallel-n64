/* The vkr_* renderer on the frontend's Direct3D 9 device. C89.
 *
 * The shaders are the Vulkan backend's SPIR-V as shader model 3 tokens
 * (spv_sm3.c): GLideN64, Glide64, Rice and glN64 draw here what they draw
 * there. What this API has another way:
 *
 * - No shader that draws any combiner: each combiner has its own, made
 *   when the program is (at load for those of a session before) or, for a
 *   client's, at its first draw. The device belongs to one thread at a
 *   time, so no worker makes them.
 * - No depth clamp: the vertex shader is there once for each thing that
 *   can become of the position's z, and the draw takes the one for its
 *   state (depth_mode).
 * - A viewport has to be inside its target: one that is not is worked out
 *   in the vertex shader, and the scissor cuts to it.
 * - Uniforms are registers, floats all: the components a shader reads as
 *   integers are converted, and only registers that changed are sent.
 * - Texels go through surfaces in system memory, 565 to 8888 as the
 *   formats of Direct3D 9 are; the bytes of a pixel are B G R A.
 * - A pixel's centre is a whole number: everything is moved by half one.
 * - No multisampled texture: what is drawn multisampled is a surface with
 *   a texture beside it, resolved into where a shader reads it. A depth
 *   buffer is resolved by what the vendors added for it, tried out at
 *   creation (depth_resolve); with none that works, or with the N64's
 *   depth compare, multisampling is not offered.
 * - No storage images: the N64's depth compare has its two images as
 *   colour targets 1 and 2 and as textures, and a depth buffer beside
 *   them (depth_plan).
 *
 * A device of shader model 2 (one whose vertex or pixel shaders are below
 * 3.0: the two are of one model) has all of this with shaders of that
 * model (dx9_shaders.c), which are short: a combiner has one for each
 * state it is drawn in, the integers among its values, with what fits of
 * it (state_ps). What else such a device may lack has another way: vertex
 * buffers set at an offset (offset_first), four bytes as a vertex reads
 * them (r->bytes_bgra), a depth buffer a shader reads (r->fmt_depth), and
 * a texture's level copied to another (r->stretches). It has no N64 depth
 * compare.
 *
 * The device is taken (lock_context) from the first call of a frame until
 * the frame is handed over (vkr_present), and every state and binding is
 * set again when the frontend had it in between. The frame is one texture
 * a sync index, kept until the frontend is done with it. A device about
 * to be reset is told of by context_destroy, where all of this goes.
 *
 * Offscreen targets keep the Vulkan backend's layout (GL's: row 0 is the
 * bottom of the picture); the window is top-down. */

#if defined(HAVE_VKR_D3D) && defined(_WIN32)

#define COBJMACROS
#define CINTERFACE
#include <d3d9.h>

#include <stdlib.h>
#include <string.h>

#include <boolean.h>
#include <libretro.h>
#include <libretro_d3d9.h>

#define VKR_NAME(n) vkr_d3d9_##n
#include "vkr_names.h"
#include "vk_renderer.h"
#include "vkr_backend.h"
#include "dx_shader.h"
#include "dx9_shaders.h"
#include "dx_quads.h"

extern retro_log_printf_t log_cb;

/* ---- capacity: fixed at creation ---- */
#define D9_MAX_IMAGES     8192
#define D9_MAX_FBOS       4096
#define D9_MAX_STOCK      1024
#define D9_MAX_PROGRAMS   4096
#define D9_MAX_VARIANTS   64
#define D9_MAX_FRAMES     16
#define D9_MAX_NULLS      8
#define D9_VB_BYTES       (32u * 1024 * 1024)
#define D9_IB_BYTES       (4u * 1024 * 1024)
#define D9_LEND_BYTES     (32u * 1024 * 1024)
#define D9_KEEP_BYTES     (4u * 1024 * 1024)
/* the triangles of a draw looked through for ones that cover each other */
#define D9_PART_TRIS      128
/* the surfaces texels go through: this many of each format, in turn */
#define D9_PAGE_SIZE      512
#define D9_PAGES          4
#define D9_PAGE_FORMATS   8

/* float constant registers: the push block, the values, a sampler's
 * texture's size each, the position's; the shaders' own after them */
#define D9_UNITS          (VKR_BIND_COUNT - VKR_BIND_TEX0)
#define D9_C_PUSH         0u
#define D9_PUSH_REGS      (((unsigned)sizeof(vkr_push) + 15u) / 16u)
#define D9_C_VALUES       (D9_C_PUSH + D9_PUSH_REGS)
#define D9_VALUES_REGS    (((unsigned)sizeof(CombinerValues) + 15u) / 16u)
#define D9_C_TEXTURE      (D9_C_VALUES + D9_VALUES_REGS)
#define D9_C_POSITION     (D9_C_TEXTURE + D9_UNITS)
#define D9_REGS           (D9_C_POSITION + 1u)
#define D9_MAX_REGS       96     /* D9_REGS, checked at creation */

/* shader model 2: one more for the vertex shader, where the target's
 * pixels are; the shaders for a state, and what is worked out for one */
#define D9_C_SCREEN       D9_REGS
#define D9_MAX_STATES     2048
#define D9_MAX_ASKED      64
#define D9_MAX_SENDS      (D9_MAX_STATES + 512)
#define D9_STATE_OPS      16

#define D9_FOURCC_INTZ ((D3DFORMAT)MAKEFOURCC('I', 'N', 'T', 'Z'))
#define D9_FOURCC_NULL ((D3DFORMAT)MAKEFOURCC('N', 'U', 'L', 'L'))
/* ATI's before INTZ: a depth buffer read as a texture */
#define D9_FOURCC_DF24 ((D3DFORMAT)MAKEFOURCC('D', 'F', '2', '4'))
#define D9_FOURCC_DF16 ((D3DFORMAT)MAKEFOURCC('D', 'F', '1', '6'))

/* AMD's, and Intel's and others' since: this value as the point size has
 * the depth buffer bound resolved into the texture of sampler 0 */
#define D9_RESZ_CODE   0x7fa05000u
/* NVIDIA's: functions of its library, by number */
#define D9_NV_INITIALIZE   0x0150e828u
#define D9_NV_UNLOAD       0xd22bdd7eu
#define D9_NV_REGISTER     0xa064bdfcu
#define D9_NV_UNREGISTER   0xbb2b17aau
#define D9_NV_STRETCH_RECT 0x22de03aau

typedef void *(__cdecl *d9_nv_query_t)(unsigned id);
typedef int (__cdecl *d9_nv_plain_t)(void);
typedef int (__cdecl *d9_nv_resource_t)(IDirect3DResource9 *resource);
typedef int (__cdecl *d9_nv_stretch_t)(IDirect3DDevice9 *dev, IDirect3DResource9 *src, const RECT *src_rect,
      IDirect3DResource9 *dst, const RECT *dst_rect, D3DTEXTUREFILTERTYPE filter);

enum { D9_RESOLVE_NONE = 0, D9_RESOLVE_RESZ, D9_RESOLVE_NV };

typedef struct d9_nv
{
   HMODULE          lib;
   d9_nv_plain_t    unload;
   d9_nv_resource_t reg, unreg;
   d9_nv_stretch_t  stretch;
} d9_nv;

typedef struct d9_image
{
   IDirect3DTexture9 *tex;
   IDirect3DSurface9 *surf;     /* level 0, of what is drawn into */
   IDirect3DSurface9 *tested;   /* an N64 depth image's: the same depths, to test by */
   /* a multisampled image's @surf is no level of @tex: a colour one's @tex
    * is what it resolves to, and a depth one has none */
   IDirect3DSurface9 *resolved; /* that texture's level */
   uint16_t w, h;
   uint8_t  levels, is_depth, live, attached, samples;
   uint8_t  unresolved;         /* @tex has not what was drawn */
   uint8_t  nv_known;           /* NVIDIA's library has been told of it */
   uint8_t  untested;           /* @tested has not what the image has */
   int      fmt;
   int      mag, min, mip, wrap_s, wrap_t;
   float    max_lod, aniso;
} d9_image;

typedef struct d9_fbo
{
   unsigned color, depth;
   uint8_t  live;
} d9_fbo;

typedef struct d9_frame
{
   IDirect3DTexture9 *win;
   IDirect3DSurface9 *win_surf;
   unsigned           win_w, win_h;
} d9_frame;

/* a colour target that is none, for draws into depth alone */
typedef struct d9_null
{
   IDirect3DSurface9 *surf;
   unsigned           w, h, samples;
} d9_null;

/* what the renderer has to give a shader */
typedef struct d9_uses
{
   uint8_t  reads[D9_MAX_REGS];
   uint8_t  ints[D9_MAX_REGS];
   uint16_t samplers, sizes;   /* the units it samples, and whose texture's size it reads */
   uint8_t  writes_depth;
} d9_uses;

/* a pixel shader's constants of shader model 2: which of the renderer's
 * registers each of its own has, or which result of what is worked out of
 * them for it (sm3_info.constant) */
typedef struct d9_send
{
   struct d9_send *next;       /* while it is nobody's */
   sm3_host_op    *op;
   unsigned        ops, room;
   unsigned        count;
   uint16_t        from[32];
   uint8_t         linear;     /* the tiles whose samplers filter for it */
} d9_send;

typedef struct d9_vs
{
   IDirect3DVertexShader9 *of[SM3_DEPTH_COUNT];
   d9_uses  uses;
   uint16_t linear;
} d9_vs;

typedef struct d9_ps
{
   IDirect3DPixelShader9 *ps;
   d9_uses uses;
   d9_send *send;              /* NULL: shader model 3 */
} d9_ps;

enum { D9_PS_EMPTY = 0, D9_PS_READY, D9_PS_FAILED, D9_PS_ANY, D9_PS_STATES };

/* a program's pixel shader for some of its values: what they are, as they
 * lie among them */
typedef struct d9_state
{
   vkr_program     *of;
   struct d9_state *next;
   d9_ps            own;
   unsigned         asked;
   uint16_t         at[D9_MAX_ASKED];
   uint32_t         value[D9_MAX_ASKED];
} d9_state;

/* what a draw does with the N64's depth images (depth_plan) */
typedef struct d9_depth
{
   d9_image *z, *dz;
   uint8_t  on;         /* it has them at all */
   uint8_t  by_buffer;  /* the depth buffer compares, not the shader */
   uint8_t  test, cmp;  /* the depth buffer's state */
   uint8_t  update;     /* the images are written */
   uint8_t  reads;      /* the shader reads them, */
   uint8_t  copy;       /* from copies: it writes them too */
   uint8_t  again;      /* they are written by a second draw */
} d9_depth;

/* a triangle in pixels of the target */
typedef struct d9_tri
{
   double x[3], y[3];
   double x0, y0, x1, y1;
} d9_tri;

struct vkr_program
{
   vkr_renderer *r;
   vkr_combiner_desc desc;
   int  rect;
   int  vs_kind, fs_kind;
   int  is_special;
   int  is_client;
   int  status;               /* D9_PS_*; ANY: drawn by a variant for its ops */
   d9_vs *client_vs;         /* a combiner's: its triangles' */
   int  owns_vs;
   IDirect3DVertexDeclaration9 *client_decl;
   vkr_client_layout layout;
   vkr_client_writer write_fs;
   int  client_key[VKR_CLIENT_KEY];
   vkr_program *fallback;
   float special[4];
   d9_ps own;
   CombinerValues last;
   size_t   last_bytes;
   uint32_t version;          /* of its values: another each time they change */
   int      in_pool;
   /* shader model 2 */
   d9_state *states, *state;  /* its shaders, and the one for its values of */
   uint32_t  state_version;   /* this version */
   const uint8_t *unit, *known; /* the client's (vkr_client_desc) */
   unsigned  described, unit_in;
};

/* a shader of a program that draws any combiner, for one of them */
typedef struct d9_variant
{
   const vkr_program *of;
   int   key[17];
   d9_ps own;
} d9_variant;

struct vkr_readback
{
   uint8_t            backend;   /* first: vkr_dispatch.c reads it */
   IDirect3DSurface9 *target;    /* the part read, as a target */
   IDirect3DSurface9 *memory;
   D3DFORMAT          format;
   int                fmt;
   unsigned           w, h, room_w, room_h, bpp;
   uint8_t           *data;      /* tight rows, as Vulkan's buffer has them */
   size_t             bytes;
   IDirect3DQuery9   *done;
   int                pending;
};

typedef struct d9_ring
{
   IDirect3DVertexBuffer9 *vb;
   IDirect3DIndexBuffer9  *ib;
   uint8_t *map;
   uint8_t *read;             /* what is written here first, where draws are looked into */
   size_t   sent;             /* how far of it is in @map */
   size_t   at, bytes;
   size_t   pending;          /* the first reservation not drawn yet */
   int      discard;
} d9_ring;

typedef struct d9_pages
{
   D3DFORMAT          format;
   IDirect3DSurface9 *page[D9_PAGES];
   unsigned           current, x, y, row;
} d9_pages;

struct vkr_renderer
{
   uint8_t backend;   /* first: vkr_dispatch.c reads it */
   const struct retro_hw_render_interface_d3d9 *d3d;
   IDirect3DDevice9 *dev;
   vkr_shader_config cfg;
   vkr_caps caps;
   D3DFORMAT fmt_uint;
   D3DFORMAT fmt_depth;       /* 0: a depth buffer is no texture */
   int       float_targets;
   unsigned max_slots;

   /* shader model 2 */
   int      two;
   int      offset_first;     /* vertices start at a whole one: no offset in bytes */
   size_t   whole;            /* a multiple of every vertex's size there is */
   int      stretches;        /* from a texture's level too */
   int      bytes_bgra;       /* four bytes as D3DCOLOR alone */
   int      odd_plain;        /* textures not of powers of two: no levels, and not repeated */
   dx9_two  tiers;
   sm3_two  two_vs;
   uint8_t  unit[256], known[256];
   float    known_value[D9_MAX_REGS][4];
   d9_state *states;
   unsigned  n_states, next_state;
   d9_send  *sends, *send_free;
   sm3_host_op *send_ops;
   float    screen[4];
   int      screen_known;
   IDirect3DTexture9 *level;  /* what a shader finds the level of detail by (vkr_level) */
   int      level_set;
   float    host_out[SM3_HOST_OPS][4];

   /* shaders */
   void *scratch;
   spv_module spv;
   sm3_options opts;
   dx_blob blob;
   d9_vs vs[VKR_VS_COUNT];
   d9_vs lit_vs;              /* shader model 2: the triangle's, that lights */
   d9_vs quad_vs;
   d9_ps special_ps[VKR_FS_COUNT];
   d9_ps quad_ps[DXQ_COUNT];
   d9_variant *variants;
   unsigned n_variants, next_variant;
   IDirect3DVertexDeclaration9 *decl_tri, *decl_rect;

   /* objects */
   d9_image *images;
   uint32_t *image_free;
   unsigned  n_image_free;
   d9_fbo   *fbos;
   uint32_t *fbo_free;
   unsigned  n_fbo_free;
   d9_image *stock;           /* made, or let go of, for the next textures of their shapes */
   unsigned  n_stock;
   vkr_shape_made_t shape_made;
   void *shape_made_ctx;
   d9_null nulls[D9_MAX_NULLS];
   unsigned next_null;
   unsigned dummy_color, dummy_uint, dummy_depth;
   unsigned depth_copy[2];    /* of the N64's depth images */
   int      blends_depth;     /* targets of R32F blend */
   d9_depth depth;            /* the draw's */
   int      depth_resolve_by; /* D9_RESOLVE_*: of multisampled ones */
   d9_nv    nv;
   RECT     area;             /* what the draw is cut to */
   d9_tri  *tris;

   /* memory */
   d9_ring  vring, iring;
   uint8_t *keep;
   uint8_t *lend;
   size_t   lend_at;
   d9_pages pages[D9_PAGE_FORMATS];
   unsigned n_pages;

   /* frames */
   d9_frame  frames[D9_MAX_FRAMES];
   unsigned  n_frames;
   d9_frame *f;
   int       locked;         /* the renderer's turn with the device */
   int       window_wait;    /* a frame was handed over: wait for the next index */
   int       in_scene;
   unsigned  window_w, window_h, presented_w, presented_h;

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
   uint32_t versions;
   float jitter[2];

   /* what the device has: set again when it changed or was the frontend's */
   IDirect3DSurface9 *set_rt, *set_ds, *set_images[2];
   int      targets_known;
   int      targets_moved;   /* a unit may have what is a target now */
   int      dirty_vp, nothing;   /* no pixel is inside viewport and scissor */
   IDirect3DBaseTexture9 *set_tex[D9_UNITS];
   DWORD    set_rs[256];
   uint8_t  rs_known[256];
   DWORD    set_ss[D9_UNITS][16];
   uint16_t ss_known[D9_UNITS];
   IDirect3DVertexShader9 *set_vs;
   IDirect3DPixelShader9 *set_ps;
   IDirect3DVertexDeclaration9 *set_decl;
   UINT     set_vb_offset, set_vb_stride;
   UINT     first_vertex;    /* the draw's, where the buffer is not set at it */
   int      set_ib;
   float    consts[2][D9_MAX_REGS][4];     /* vertex, pixel */
   uint8_t  const_known[2][D9_MAX_REGS];

   /* the registers the next draw wants, for both stages */
   float    want[D9_MAX_REGS][4];
   const vkr_program *want_of;             /* whose values, */
   uint32_t want_version;                  /* which of them, */
   const d9_uses *want_uses[2];            /* read as what */
   int      want_by_buffer;
   size_t   vb_offset, ib_offset;
   size_t   open_at, open_end;
   int      open_valid;
};

/* ---- formats ---- */

static D3DFORMAT d3d_format(const vkr_renderer *r, int fmt)
{
   switch (fmt)
   {
      case VKR_FMT_L8:       return D3DFMT_L8;
      case VKR_FMT_I8:
      case VKR_FMT_LA8:      return D3DFMT_A8L8;
      case VKR_FMT_RGBA4:
      case VKR_FMT_ARGB4444: return D3DFMT_A4R4G4B4;
      case VKR_FMT_RGB5A1:
      case VKR_FMT_ARGB1555: return D3DFMT_A1R5G5B5;
      case VKR_FMT_RGB565:   return D3DFMT_R5G6B5;
      case VKR_FMT_R16F:     return D3DFMT_R16F;
      case VKR_FMT_R32F:     return D3DFMT_R32F;
      case VKR_FMT_R32UI:
      case VKR_FMT_R16UI:    return r->fmt_uint;
      case VKR_FMT_DEPTH:    return r->fmt_depth;
      /* RGBA8, RGB8, BGRA8, and R8, which is drawn into */
      default: break;
   }
   return D3DFMT_A8R8G8B8;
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

static unsigned surface_bpp(D3DFORMAT f)
{
   switch (f)
   {
      case D3DFMT_L8: return 1;
      case D3DFMT_A8L8: case D3DFMT_A4R4G4B4: case D3DFMT_A1R5G5B5: case D3DFMT_R5G6B5:
      case D3DFMT_R16F: case D3DFMT_L16: return 2;
      default: break;
   }
   return 4;
}

/* @n texels of @fmt from @src, as the surface has them */
static void store_texels(const vkr_renderer *r, int fmt, const uint8_t *src, uint8_t *dst, unsigned n)
{
   unsigned i;
   switch (fmt)
   {
      case VKR_FMT_RGBA8:
      case VKR_FMT_RGB8:
      {
         const uint8_t a = fmt == VKR_FMT_RGB8 ? 0xff : 0;
         for (i = 0; i < n; i++, src += 4, dst += 4)
         {
            dst[0] = src[2];
            dst[1] = src[1];
            dst[2] = src[0];
            dst[3] = (uint8_t)(src[3] | a);
         }
         return;
      }
      case VKR_FMT_R8:
         for (i = 0; i < n; i++, dst += 4)
         {
            dst[0] = dst[1] = 0;
            dst[2] = src[i];
            dst[3] = 0xff;
         }
         return;
      case VKR_FMT_I8:
         for (i = 0; i < n; i++)
            dst[2 * i] = dst[2 * i + 1] = src[i];
         return;
      case VKR_FMT_RGBA4:
         /* R G B A from the top nibble down, to alpha at the top */
         for (i = 0; i < n; i++)
         {
            uint16_t t;
            memcpy(&t, src + i * 2, 2);
            t = (uint16_t)(((t & 0xfu) << 12) | (t >> 4));
            memcpy(dst + i * 2, &t, 2);
         }
         return;
      case VKR_FMT_RGB5A1:
         for (i = 0; i < n; i++)
         {
            uint16_t t;
            memcpy(&t, src + i * 2, 2);
            t = (uint16_t)(((t & 1u) << 15) | (t >> 1));
            memcpy(dst + i * 2, &t, 2);
         }
         return;
      case VKR_FMT_R32UI:
      case VKR_FMT_R16UI:
      {
         /* sixteen bits of it, which is all there are, in the first channel */
         const unsigned from = fmt == VKR_FMT_R32UI ? 4 : 2, to = surface_bpp(r->fmt_uint);
         for (i = 0; i < n; i++)
         {
            uint32_t v = 0;
            uint16_t s;
            memcpy(&s, src + i * from, 2);
            v = s;
            if (r->fmt_uint == D3DFMT_R32F)
            {
               /* (as the part of one the others are read as) */
               const float part = (float)s / 65535.f;
               memcpy(&v, &part, 4);
            }
            memcpy(dst + i * to, &v, to);
         }
         return;
      }
      default: break;
   }
   memcpy(dst, src, (size_t)n * given_bpp(fmt));
}

/* (the N64's depth images are of R32F) */
static int color_attachable(int fmt)
{
   return fmt == VKR_FMT_R32F || fmt == VKR_FMT_RGBA8 || fmt == VKR_FMT_RGB8 || fmt == VKR_FMT_R8;
}

/* ---- the device ---- */

static void release(void *p)
{
   if (p)
      IUnknown_Release((IUnknown*)p);
}

#define RELEASE(p) do { release(p); (p) = NULL; } while (0)

static void set_rs(vkr_renderer *r, D3DRENDERSTATETYPE s, DWORD v)
{
   if (r->rs_known[s] && r->set_rs[s] == v)
      return;
   IDirect3DDevice9_SetRenderState(r->dev, s, v);
   r->set_rs[s]   = v;
   r->rs_known[s] = 1;
}

static void set_ss(vkr_renderer *r, unsigned unit, D3DSAMPLERSTATETYPE s, DWORD v)
{
   if (((r->ss_known[unit] >> s) & 1) && r->set_ss[unit][s] == v)
      return;
   IDirect3DDevice9_SetSamplerState(r->dev, unit, s, v);
   r->set_ss[unit][s]  = v;
   r->ss_known[unit]  |= (uint16_t)(1u << s);
}

static DWORD float_bits(float f)
{
   DWORD d;
   memcpy(&d, &f, sizeof(d));
   return d;
}

/* The device was the frontend's: nothing it has is known, and what no
 * draw here changes is set to what all of them count on */
static void forget_bindings(vkr_renderer *r)
{
   unsigned u;
   r->targets_known = 0;
   r->set_rt = r->set_ds = r->set_images[0] = r->set_images[1] = NULL;
   r->dirty_vp = 1;
   memset(r->rs_known, 0, sizeof(r->rs_known));
   memset(r->ss_known, 0, sizeof(r->ss_known));
   memset(r->const_known, 0, sizeof(r->const_known));
   r->screen_known = r->level_set = 0;
   r->set_vs = NULL;
   r->set_ps = NULL;
   r->set_decl = NULL;
   r->set_vb_stride = 0;
   r->set_ib = 0;
   for (u = 0; u < 16; u++)
      IDirect3DDevice9_SetTexture(r->dev, u, NULL);
   memset(r->set_tex, 0, sizeof(r->set_tex));
   for (u = 0; u < D9_UNITS; u++)
   {
      set_ss(r, u, D3DSAMP_SRGBTEXTURE, FALSE);
      set_ss(r, u, D3DSAMP_MIPMAPLODBIAS, 0);
      set_ss(r, u, D3DSAMP_MAXMIPLEVEL, 0);
   }
   IDirect3DDevice9_SetStreamSourceFreq(r->dev, 0, 1);
   set_rs(r, D3DRS_FILLMODE, D3DFILL_SOLID);
   set_rs(r, D3DRS_SHADEMODE, D3DSHADE_GOURAUD);
   set_rs(r, D3DRS_ALPHATESTENABLE, FALSE);
   set_rs(r, D3DRS_FOGENABLE, FALSE);
   set_rs(r, D3DRS_STENCILENABLE, FALSE);
   set_rs(r, D3DRS_CLIPPING, TRUE);
   set_rs(r, D3DRS_CLIPPLANEENABLE, 0);
   set_rs(r, D3DRS_LIGHTING, FALSE);
   set_rs(r, D3DRS_SRGBWRITEENABLE, FALSE);
   set_rs(r, D3DRS_DITHERENABLE, FALSE);
   set_rs(r, D3DRS_LASTPIXEL, TRUE);
   set_rs(r, D3DRS_WRAP0, 0);
   set_rs(r, D3DRS_WRAP1, 0);
   set_rs(r, D3DRS_WRAP2, 0);
   set_rs(r, D3DRS_WRAP3, 0);
   set_rs(r, D3DRS_WRAP4, 0);
   set_rs(r, D3DRS_WRAP5, 0);
   set_rs(r, D3DRS_WRAP6, 0);
   set_rs(r, D3DRS_WRAP7, 0);
   set_rs(r, D3DRS_WRAP9, 0);
   set_rs(r, D3DRS_MULTISAMPLEANTIALIAS, TRUE);
   set_rs(r, D3DRS_MULTISAMPLEMASK, 0xffffffffu);
   set_rs(r, D3DRS_BLENDOP, D3DBLENDOP_ADD);
   set_rs(r, D3DRS_BLENDOPALPHA, D3DBLENDOP_ADD);
   set_rs(r, D3DRS_SEPARATEALPHABLENDENABLE, TRUE);
   set_rs(r, D3DRS_SCISSORTESTENABLE, TRUE);
}

static void unmap_ring(d9_ring *g)
{
   if (!g->map)
      return;
   if (g->read && g->at > g->sent)
      memcpy(g->map + g->sent, g->read + g->sent, g->at - g->sent);
   g->sent = g->at;
   if (g->vb)
      IDirect3DVertexBuffer9_Unlock(g->vb);
   else
      IDirect3DIndexBuffer9_Unlock(g->ib);
   g->map = NULL;
}

/* The device taken for the renderer's turn: first, where a frame was
 * handed over since, the frontend done with the window texture of the
 * sync index the next one is drawn into (waited for before the lock,
 * never with it). The turn ends at vkr_present, or at vkr_d3d9_end_turn
 * before the core returns or calls video_refresh. */
static void frame_begin(vkr_renderer *r)
{
   if (r->locked)
      return;
   if (r->window_wait)
   {
      unsigned idx = r->d3d->get_sync_index(r->d3d->handle);
      r->d3d->wait_sync_index(r->d3d->handle);
      if (idx >= r->n_frames)
         idx = 0;
      r->f = &r->frames[idx];
      r->window_wait = 0;
   }
   if (r->d3d->lock_context(r->d3d->handle))
      forget_bindings(r);
   r->locked = 1;
}

static void scene(vkr_renderer *r)
{
   if (!r->in_scene)
      r->in_scene = SUCCEEDED(IDirect3DDevice9_BeginScene(r->dev));
}

/* the device given back */
static void end_turn(vkr_renderer *r)
{
   if (!r->locked)
      return;
   unmap_ring(&r->vring);
   unmap_ring(&r->iring);
   if (r->in_scene)
      IDirect3DDevice9_EndScene(r->dev);
   r->in_scene = 0;
   r->d3d->unlock_context(r->d3d->handle);
   r->locked = 0;
}

static vkr_renderer *d9_current;

void vkr_d3d9_end_turn(void)
{
   if (d9_current)
      end_turn(d9_current);
}

/* ---- the rings ---- */

#define D9_NONE_PENDING ((size_t)-1)

/* An offset of the vertex ring reserved before a wrap, moved with it */
static void ring_moved(size_t *offset, size_t from)
{
   if (*offset >= from && *offset != D9_NONE_PENDING)
      *offset -= from;
}

/* what a vertex of @stride starts at a multiple of */
static size_t vertex_align(const vkr_renderer *r, size_t stride)
{
   return r->offset_first ? stride : sizeof(float);
}

/* @bytes in the ring, at a multiple of @align; NULL if they cannot fit */
static uint8_t *ring_reserve(vkr_renderer *r, d9_ring *g, size_t bytes, size_t align, size_t *offset)
{
   size_t at, kept = 0, base = 0;
   frame_begin(r);
   if (bytes > g->bytes / 2)
      return NULL;
   if (r->offset_first && g->vb && g->pending != D9_NONE_PENDING)
      /* (what comes along to the start stays at a multiple) */
      base = g->pending % r->whole;
   at = (g->at + align - 1) / align * align;
   if (at + bytes > g->bytes)
   {
      /* round: the draws before keep the memory they were given, renamed
       * by the discard; what was reserved since the last draw and is not
       * drawn yet comes along to the start (rare: once a ring) */
      if (g->pending != D9_NONE_PENDING && g->map)
      {
         kept = g->at - g->pending;
         if (kept > D9_KEEP_BYTES)
            kept = 0;
         else
            memcpy(r->keep, (g->read ? g->read : g->map) + g->pending, kept);
      }
      unmap_ring(g);
      g->discard = 1;
   }
   if (!g->map)
   {
      void *m = NULL;
      const DWORD how = g->discard ? D3DLOCK_DISCARD : D3DLOCK_NOOVERWRITE;
      if (g->vb ? FAILED(IDirect3DVertexBuffer9_Lock(g->vb, 0, 0, &m, how))
            : FAILED(IDirect3DIndexBuffer9_Lock(g->ib, 0, 0, &m, how)))
         return NULL;
      if (!m)
         return NULL;
      g->map = (uint8_t*)m;
      if (g->discard)
      {
         if (kept)
         {
            memcpy((g->read ? g->read : g->map) + base, r->keep, kept);
            if (g->vb)
            {
               ring_moved(&r->vb_offset, g->pending - base);
               ring_moved(&r->open_at, g->pending - base);
               ring_moved(&r->open_end, g->pending - base);
            }
            else
               ring_moved(&r->ib_offset, g->pending - base);
            g->pending = base;
         }
         else
         {
            g->pending = D9_NONE_PENDING;
            base = 0;
         }
         g->at = base + kept;
         g->sent = 0;
         at = (base + kept + align - 1) / align * align;
      }
      g->discard = 0;
   }
   if (g->pending == D9_NONE_PENDING)
      g->pending = at;
   g->at = at + bytes;
   *offset = at;
   return (g->read ? g->read : g->map) + at;
}

/* ---- targets ---- */

/* The device's targets. The colour one is never none: Direct3D 9 has to
 * have one. Each call leaves the viewport and scissor the whole of it. */
static void set_targets_images(vkr_renderer *r, IDirect3DSurface9 *rt, IDirect3DSurface9 *ds,
      IDirect3DSurface9 *z, IDirect3DSurface9 *dz)
{
   IDirect3DSurface9 *images[2];
   unsigned k;
   images[0] = z;
   images[1] = dz;
   if (!r->targets_known || rt != r->set_rt || ds != r->set_ds || z != r->set_images[0] || dz != r->set_images[1])
      r->targets_moved = 1;
   /* (all are of one size: none of another's while colour 0 changes) */
   for (k = 0; k < 2 && r->cfg.n64_depth_compare; k++)
      if (!r->targets_known || (r->set_images[k] && (r->set_images[k] != images[k] || rt != r->set_rt)))
      {
         IDirect3DDevice9_SetRenderTarget(r->dev, k + 1, NULL);
         r->set_images[k] = NULL;
      }
   if (!r->targets_known || rt != r->set_rt)
   {
      /* (a depth surface smaller than the next colour one is in the way) */
      if (!r->targets_known || r->set_ds != ds)
      {
         IDirect3DDevice9_SetDepthStencilSurface(r->dev, NULL);
         r->set_ds = NULL;
      }
      IDirect3DDevice9_SetRenderTarget(r->dev, 0, rt);
      r->set_rt = rt;
      r->dirty_vp = 1;
   }
   if (!r->targets_known || ds != r->set_ds)
   {
      IDirect3DDevice9_SetDepthStencilSurface(r->dev, ds);
      r->set_ds = ds;
   }
   for (k = 0; k < 2; k++)
      if (images[k] && images[k] != r->set_images[k])
      {
         IDirect3DDevice9_SetRenderTarget(r->dev, k + 1, images[k]);
         r->set_images[k] = images[k];
         r->dirty_vp = 1;
      }
   r->targets_known = 1;
}

static void set_targets(vkr_renderer *r, IDirect3DSurface9 *rt, IDirect3DSurface9 *ds)
{
   set_targets_images(r, rt, ds, NULL, NULL);
}

static D3DMULTISAMPLE_TYPE sample_type(unsigned samples)
{
   return samples > 1 ? (D3DMULTISAMPLE_TYPE)samples : D3DMULTISAMPLE_NONE;
}

/* A colour target of @w x @h that keeps nothing, for depth alone */
static IDirect3DSurface9 *null_target(vkr_renderer *r, unsigned w, unsigned h, unsigned samples)
{
   d9_null *n;
   unsigned i;
   for (i = 0; i < D9_MAX_NULLS; i++)
      if (r->nulls[i].surf && r->nulls[i].w == w && r->nulls[i].h == h && r->nulls[i].samples == samples)
         return r->nulls[i].surf;
   n = &r->nulls[r->next_null++ % D9_MAX_NULLS];
   if (n->surf && n->surf == r->set_rt)
      r->targets_known = 0;
   RELEASE(n->surf);
   if (FAILED(IDirect3DDevice9_CreateRenderTarget(r->dev, w, h, D9_FOURCC_NULL, sample_type(samples), 0, FALSE,
               &n->surf, NULL))
         && FAILED(IDirect3DDevice9_CreateRenderTarget(r->dev, w, h, D3DFMT_A8R8G8B8, sample_type(samples), 0, FALSE,
               &n->surf, NULL)))
      n->surf = NULL;
   n->w = w;
   n->h = h;
   n->samples = samples;
   return n->surf;
}

/* the whole of the targets set, viewport and scissor */
static void whole_target(vkr_renderer *r, unsigned w, unsigned h)
{
   D3DVIEWPORT9 v;
   RECT s;
   v.X = v.Y = 0;
   v.Width = w;
   v.Height = h;
   v.MinZ = 0.f;
   v.MaxZ = 1.f;
   IDirect3DDevice9_SetViewport(r->dev, &v);
   s.left = s.top = 0;
   s.right = (LONG)w;
   s.bottom = (LONG)h;
   IDirect3DDevice9_SetScissorRect(r->dev, &s);
   r->dirty_vp = 1;
}

static DWORD color_dword(const float *c)
{
   DWORD v[4];
   unsigned k;
   for (k = 0; k < 4; k++)
   {
      const float x = c[k] > 0.f ? (c[k] < 1.f ? c[k] : 1.f) : 0.f;
      v[k] = (DWORD)(x * 255.f + 0.5f);
   }
   return v[3] << 24 | v[0] << 16 | v[1] << 8 | v[2];
}

static void clear_depth_surface(vkr_renderer *r, const d9_image *i, float z)
{
   IDirect3DSurface9 *rt = null_target(r, i->w, i->h, i->samples);
   if (!rt || !i->surf)
      return;
   set_targets(r, rt, i->surf);
   whole_target(r, i->w, i->h);
   IDirect3DDevice9_Clear(r->dev, 0, NULL, D3DCLEAR_ZBUFFER, 0, z, 0);
}

/* a colour image, all of it (a fill is not for multisampled surfaces) */
static void clear_color_surface(vkr_renderer *r, d9_image *i, DWORD color)
{
   if (i->samples <= 1)
   {
      IDirect3DDevice9_ColorFill(r->dev, i->surf, NULL, color);
      return;
   }
   set_targets(r, i->surf, NULL);
   whole_target(r, i->w, i->h);
   IDirect3DDevice9_Clear(r->dev, 0, NULL, D3DCLEAR_TARGET, color, 1.f, 0);
   IDirect3DDevice9_ColorFill(r->dev, i->resolved, NULL, color);
   i->unresolved = 0;
}

/* ---- texels ---- */

static d9_pages *pages_of(vkr_renderer *r, D3DFORMAT format)
{
   d9_pages *p;
   unsigned i;
   for (i = 0; i < r->n_pages; i++)
      if (r->pages[i].format == format)
         return &r->pages[i];
   if (r->n_pages >= D9_PAGE_FORMATS)
      return NULL;
   p = &r->pages[r->n_pages];
   memset(p, 0, sizeof(*p));
   p->format = format;
   for (i = 0; i < D9_PAGES; i++)
      if (FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(r->dev, D9_PAGE_SIZE, D9_PAGE_SIZE, format,
                  D3DPOOL_SYSTEMMEM, &p->page[i], NULL)))
      {
         while (i-- > 0)
            release(p->page[i]);
         return NULL;
      }
   r->n_pages++;
   return p;
}

/* a place of @w x @h, at most a page, in the next surface with room */
static IDirect3DSurface9 *page_place(d9_pages *p, unsigned w, unsigned h, RECT *at)
{
   if (p->x + w > D9_PAGE_SIZE)
   {
      p->x = 0;
      p->y += p->row;
      p->row = 0;
   }
   if (p->y + h > D9_PAGE_SIZE)
   {
      p->current = (p->current + 1) % D9_PAGES;
      p->x = p->y = p->row = 0;
   }
   at->left   = (LONG)p->x;
   at->top    = (LONG)p->y;
   at->right  = (LONG)(p->x + w);
   at->bottom = (LONG)(p->y + h);
   p->x += w;
   if (h > p->row)
      p->row = h;
   return p->page[p->current];
}

/* the caller's texels (NULL: zeros) into level @level, by pages */
static void upload(vkr_renderer *r, d9_image *i, unsigned level, unsigned x, unsigned y,
      unsigned w, unsigned h, const void *data)
{
   const D3DFORMAT format = d3d_format(r, i->fmt);
   const unsigned gb = given_bpp(i->fmt), sb = surface_bpp(format);
   IDirect3DSurface9 *to = NULL;
   d9_pages *pages;
   unsigned tx, ty;

   frame_begin(r);
   if (i->is_depth || !(pages = pages_of(r, format)) || FAILED(IDirect3DTexture9_GetSurfaceLevel(i->tex, level, &to)))
      return;
   for (ty = 0; ty < h; ty += D9_PAGE_SIZE)
      for (tx = 0; tx < w; tx += D9_PAGE_SIZE)
      {
         const unsigned tw = w - tx < D9_PAGE_SIZE ? w - tx : D9_PAGE_SIZE;
         const unsigned th = h - ty < D9_PAGE_SIZE ? h - ty : D9_PAGE_SIZE;
         IDirect3DSurface9 *from;
         D3DLOCKED_RECT l;
         RECT  at;
         POINT p;
         unsigned row;
         from = page_place(pages, tw, th, &at);
         if (FAILED(IDirect3DSurface9_LockRect(from, &l, &at, 0)))
            continue;
         for (row = 0; row < th; row++)
         {
            uint8_t *dst = (uint8_t*)l.pBits + (size_t)row * l.Pitch;
            if (data)
               store_texels(r, i->fmt, (const uint8_t*)data + ((size_t)(ty + row) * w + tx) * gb, dst, tw);
            else
               memset(dst, 0, (size_t)tw * sb);
         }
         IDirect3DSurface9_UnlockRect(from);
         p.x = (LONG)(x + tx);
         p.y = (LONG)(y + ty);
         IDirect3DDevice9_UpdateSurface(r->dev, from, &at, to, &p);
      }
   release(to);
}

/* ---- images ---- */

static int image_there(const d9_image *i)
{
   return i->tex || i->surf;
}

/* what NVIDIA's library knows of an image: the surface drawn into where it
 * is multisampled, else the texture */
static IDirect3DResource9 *nv_resource(const d9_image *i)
{
   return i->samples > 1 ? (IDirect3DResource9*)i->surf : (IDirect3DResource9*)i->tex;
}

static void image_release(vkr_renderer *r, d9_image *i)
{
   if (i->nv_known && r->nv.unreg)
      r->nv.unreg(nv_resource(i));
   i->nv_known = 0;
   RELEASE(i->resolved);
   RELEASE(i->tested);
   RELEASE(i->surf);
   RELEASE(i->tex);
}

/* what the device holds of it goes with it */
static void unbind_image(vkr_renderer *r, const d9_image *i)
{
   unsigned u;
   for (u = 0; u < D9_UNITS; u++)
      if (r->set_tex[u] && r->set_tex[u] == (IDirect3DBaseTexture9*)i->tex)
      {
         if (r->locked)
            IDirect3DDevice9_SetTexture(r->dev, u, NULL);
         r->set_tex[u] = NULL;
      }
   if (i->surf && (r->set_rt == i->surf || r->set_ds == i->surf || r->set_images[0] == i->surf
            || r->set_images[1] == i->surf || (i->tested && r->set_ds == i->tested)))
      r->targets_known = 0;
}

/* A texture is never garbage until written. @written: all of it is by what
 * comes next, and it is not cleared for that */
static void image_clear(vkr_renderer *r, d9_image *i, int written)
{
   frame_begin(r);
   if (!written)
   {
      if (i->is_depth)
         clear_depth_surface(r, i, 0.f);
      else if (i->surf)
         clear_color_surface(r, i, 0);
   }
   i->untested = 1;
}

static int odd_size(unsigned w, unsigned h) { return (w & (w - 1u)) || (h & (h - 1u)); }

static int image_make(vkr_renderer *r, d9_image *i, int fmt, unsigned samples, unsigned w, unsigned h,
      unsigned levels, int written)
{
   const int depth  = fmt == VKR_FMT_DEPTH;
   const int target = !depth && levels == 1 && color_attachable(fmt) && (fmt != VKR_FMT_R32F || r->float_targets);
   IDirect3DSurface9 **level = samples > 1 ? &i->resolved : &i->surf;

   frame_begin(r);
   i->tex = NULL;
   i->surf = i->tested = i->resolved = NULL;
   i->samples = (uint8_t)samples;
   i->unresolved = i->nv_known = 0;
   if ((samples > 1 || (depth && !r->fmt_depth)) && FAILED(depth
            ? IDirect3DDevice9_CreateDepthStencilSurface(r->dev, w, h, D3DFMT_D24X8, sample_type(samples), 0, FALSE,
               &i->surf, NULL)
            : IDirect3DDevice9_CreateRenderTarget(r->dev, w, h, d3d_format(r, fmt), sample_type(samples), 0, FALSE,
               &i->surf, NULL)))
   {
      i->surf = NULL;
      return 0;
   }
   if (!(depth && (samples > 1 || !r->fmt_depth)) && FAILED(IDirect3DDevice9_CreateTexture(r->dev, w, h,
               r->odd_plain && odd_size(w, h) ? 1 : levels,
               depth ? D3DUSAGE_DEPTHSTENCIL : target ? D3DUSAGE_RENDERTARGET : 0,
               d3d_format(r, fmt), D3DPOOL_DEFAULT, &i->tex, NULL)))
   {
      i->tex = NULL;
      image_release(r, i);
      return 0;
   }
   if (i->tex && (depth || target) && FAILED(IDirect3DTexture9_GetSurfaceLevel(i->tex, 0, level)))
   {
      image_release(r, i);
      return 0;
   }
   i->w = (uint16_t)w;
   i->h = (uint16_t)h;
   i->levels = (uint8_t)levels;
   i->is_depth = (uint8_t)depth;
   i->fmt = fmt;
   image_clear(r, i, written);
   return 1;
}

static int small_shape(int fmt, unsigned samples, unsigned w, unsigned h, unsigned levels)
{
   return levels == 1 && samples == 1 && fmt != VKR_FMT_DEPTH && w * h <= 64u * 64u;
}

/* An image let go of: kept for the next texture of its shape where there
 * is room, else released */
static void image_let_go(vkr_renderer *r, d9_image *i)
{
   if (!image_there(i))
      return;
   unbind_image(r, i);
   if (i->levels == 1 && r->n_stock < D9_MAX_STOCK)
   {
      r->stock[r->n_stock++] = *i;
      i->tex = NULL;
      i->surf = i->tested = i->resolved = NULL;
      i->nv_known = 0;
      return;
   }
   image_release(r, i);
}

static int image_create(vkr_renderer *r, d9_image *i, int fmt, unsigned samples, unsigned w, unsigned h,
      unsigned levels, int written)
{
   unsigned k;
   for (k = 0; k < r->n_stock && levels == 1; k++)
   {
      d9_image *s = &r->stock[k];
      if (s->fmt != fmt || s->samples != samples || s->w != w || s->h != h)
         continue;
      i->tex = s->tex;
      i->surf = s->surf;
      i->tested = s->tested;
      i->resolved = s->resolved;
      i->samples = s->samples;
      i->nv_known = s->nv_known;
      i->unresolved = 0;
      i->w = (uint16_t)w;
      i->h = (uint16_t)h;
      i->levels = 1;
      i->is_depth = (uint8_t)(fmt == VKR_FMT_DEPTH);
      i->fmt = fmt;
      *s = r->stock[--r->n_stock];
      image_clear(r, i, written);
      return 1;
   }
   if (r->shape_made && small_shape(fmt, samples, w, h, levels))
      r->shape_made(r->shape_made_ctx, fmt, 1, w, h);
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
   d9_image *i;
   if (!r->n_image_free)
      return 0;
   h = r->image_free[--r->n_image_free];
   i = &r->images[h];
   i->live = 1;
   i->attached = 0;
   i->mag = i->min = i->mip = VKR_FILTER_NEAREST;
   i->wrap_s = i->wrap_t = VKR_WRAP_CLAMP;
   i->max_lod = 1000.f;
   i->aniso = 0.f;
   return h;
}

void vkr_texture_delete(vkr_renderer *r, unsigned h)
{
   d9_image *i;
   unsigned u;
   if (!h || h >= D9_MAX_IMAGES || !r->images[h].live)
      return;
   i = &r->images[h];
   image_let_go(r, i);
   if (i->attached)
   {
      unsigned f;
      for (f = 1; f < D9_MAX_FBOS; f++)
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

/* above one: the multisampling configured */
static unsigned samples_of(const vkr_renderer *r, unsigned samples)
{
   return samples > 1 && r->cfg.msaa > 1 ? (unsigned)r->cfg.msaa : 1;
}

void vkr_texture_init(vkr_renderer *r, unsigned h, int fmt, unsigned samples,
      unsigned w, unsigned hgt, unsigned level, unsigned levels, const void *data, size_t data_bytes)
{
   d9_image *i;
   int made = 0;
   if (!h || h >= D9_MAX_IMAGES)
      return;
   i = &r->images[h];
   if (!levels)
      levels = 1;
   samples = samples_of(r, samples);
   if (level == 0 && (!image_there(i) || i->w != w || i->h != hgt || i->fmt != fmt || i->samples != samples
            || i->levels != levels))
   {
      image_let_go(r, i);
      if (!image_create(r, i, fmt, samples, w, hgt, levels,
               data && data_bytes && samples == 1 && levels == 1 && fmt != VKR_FMT_DEPTH))
         return;
      made = 1;
   }
   if (!i->tex || i->samples > 1)
      return;
   if (data && data_bytes)
      upload(r, i, level, 0, 0, w, hgt, data);
   else if (made && !i->surf)
      upload(r, i, level, 0, 0, w, hgt, NULL);
}

void vkr_texture_stock(vkr_renderer *r, int fmt, unsigned samples, unsigned w, unsigned h, unsigned count)
{
   unsigned k;
   samples = samples_of(r, samples);
   for (k = 0; k < r->n_stock && count != 0; k++)
      if (r->stock[k].fmt == fmt && r->stock[k].samples == samples && r->stock[k].w == w && r->stock[k].h == h)
         count--;
   for (k = 0; k < count && r->n_stock < D9_MAX_STOCK; k++)
   {
      d9_image i;
      memset(&i, 0, sizeof(i));
      if (!image_make(r, &i, fmt, samples, w, h, 1, 0))
         return;
      image_let_go(r, &i);
   }
}

/* the colour target a depth buffer of the size is cleared and copied with */
void vkr_framebuffer_stock(vkr_renderer *r, unsigned w, unsigned h)
{
   frame_begin(r);
   null_target(r, w, h, 1);
   if (r->cfg.msaa > 1)
      null_target(r, w, h, (unsigned)r->cfg.msaa);
}

void *vkr_texture_lend(vkr_renderer *r, size_t bytes)
{
   size_t at;
   frame_begin(r);
   at = (r->lend_at + 15) & ~(size_t)15;
   if (bytes > D9_LEND_BYTES / 4 || at + bytes > D9_LEND_BYTES)
      return NULL;
   r->lend_at = at + bytes;
   return r->lend + at;
}

void vkr_texture_update(vkr_renderer *r, unsigned h, unsigned level,
      unsigned x, unsigned y, unsigned w, unsigned hgt, const void *data, size_t data_bytes)
{
   d9_image *i;
   (void)data_bytes;
   if (!h || h >= D9_MAX_IMAGES)
      return;
   i = &r->images[h];
   if (!i->tex || !data || i->samples > 1 || level >= i->levels)
      return;
   upload(r, i, level, x, y, w, hgt, data);
}

void vkr_texture_params(vkr_renderer *r, unsigned h, int mag, int min, int mip_linear,
      int wrap_s, int wrap_t, float max_lod, float anisotropy)
{
   d9_image *i;
   if (!h || h >= D9_MAX_IMAGES)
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
}

void vkr_bind(vkr_renderer *r, unsigned unit, unsigned h)
{
   if (unit < VKR_BIND_COUNT)
      r->bound[unit] = h;
}

static int tested_surface(vkr_renderer *r, d9_image *i);
static int size_depth_copies(vkr_renderer *r, const d9_image *z);

/* An N64 depth image: what its draws need beside it is made here, with
 * the frame buffer, and not at one of them */
void vkr_bind_image(vkr_renderer *r, unsigned unit, unsigned h)
{
   vkr_bind(r, unit, h);
   if (unit == VKR_BIND_DEPTH_Z && r->cfg.n64_depth_compare && h && h < D9_MAX_IMAGES && r->images[h].surf)
   {
      size_depth_copies(r, &r->images[h]);
      if (!r->images[h].tested)
         tested_surface(r, &r->images[h]);
   }
}

/* ---- framebuffers ---- */

unsigned vkr_fbo_new(vkr_renderer *r)
{
   unsigned h;
   if (!r->n_fbo_free)
      return 0;
   h = r->fbo_free[--r->n_fbo_free];
   memset(&r->fbos[h], 0, sizeof(d9_fbo));
   r->fbos[h].live = 1;
   return h;
}

void vkr_fbo_delete(vkr_renderer *r, unsigned h)
{
   if (!h || h >= D9_MAX_FBOS || !r->fbos[h].live)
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

void vkr_fbo_color(vkr_renderer *r, unsigned fbo, unsigned tex)
{
   if (!fbo || fbo >= D9_MAX_FBOS || r->fbos[fbo].color == tex)
      return;
   r->fbos[fbo].color = tex;
   if (tex && tex < D9_MAX_IMAGES)
      r->images[tex].attached = 1;
   if (fbo == r->draw_fbo)
      r->dirty_vp = 1;
}

void vkr_fbo_depth(vkr_renderer *r, unsigned fbo, unsigned tex)
{
   if (!fbo || fbo >= D9_MAX_FBOS || r->fbos[fbo].depth == tex)
      return;
   r->fbos[fbo].depth = tex;
   if (tex && tex < D9_MAX_IMAGES)
      r->images[tex].attached = 1;
   if (fbo == r->draw_fbo)
      r->dirty_vp = 1;
}

/* The frame's window texture, of the window's size. False when there is
 * no memory for it: the frame keeps the one it had. */
static int window_image(vkr_renderer *r, d9_frame *f)
{
   IDirect3DTexture9 *t = NULL;
   IDirect3DSurface9 *s = NULL;

   if (f->win && f->win_w == r->window_w && f->win_h == r->window_h)
      return 1;
   if (!r->window_w || !r->window_h)
   {
      r->window_w = 320;
      r->window_h = 240;
   }
   if (FAILED(IDirect3DDevice9_CreateTexture(r->dev, r->window_w, r->window_h, 1, D3DUSAGE_RENDERTARGET,
               D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &t, NULL))
         || FAILED(IDirect3DTexture9_GetSurfaceLevel(t, 0, &s)))
   {
      release(t);
      return 0;
   }
   /* never garbage, should a frame be handed over before it is drawn */
   IDirect3DDevice9_ColorFill(r->dev, s, NULL, 0);
   if (r->set_rt && r->set_rt == f->win_surf)
      r->targets_known = 0;
   release(f->win_surf);
   release(f->win);
   f->win = t;
   f->win_surf = s;
   f->win_w = r->window_w;
   f->win_h = r->window_h;
   r->dirty_vp = 1;
   return 1;
}

static void target_size(vkr_renderer *r, unsigned *w, unsigned *h)
{
   const d9_fbo *o = &r->fbos[r->draw_fbo];
   *w = *h = 0;
   if (!r->draw_fbo)
   {
      *w = r->f->win_w;
      *h = r->f->win_h;
   }
   else if (o->color && image_there(&r->images[o->color]))
   {
      *w = r->images[o->color].w;
      *h = r->images[o->color].h;
   }
   else if (o->depth && image_there(&r->images[o->depth]))
   {
      *w = r->images[o->depth].w;
      *h = r->images[o->depth].h;
   }
}

/* The framebuffer drawn into, its targets bound. 0 when there are none. */
static int bind_targets(vkr_renderer *r)
{
   const d9_fbo *o = &r->fbos[r->draw_fbo];
   const d9_image *c, *d;
   IDirect3DSurface9 *rt;

   if (!r->draw_fbo)
   {
      if (!window_image(r, r->f))
         return 0;
      set_targets(r, r->f->win_surf, NULL);
      return 1;
   }
   if (r->depth.on)
   {
      /* the images are left set by a draw that does not read them: the
       * next is likely to write them */
      const d9_depth *p = &r->depth;
      c = &r->images[o->color];
      if (p->update || (!p->reads && r->targets_known && r->set_rt == c->surf && r->set_images[0] == p->z->surf
               && r->set_images[1] == p->dz->surf))
         set_targets_images(r, c->surf, p->z->tested, p->z->surf, p->dz->surf);
      else
         set_targets(r, c->surf, p->z->tested);
      return 1;
   }
   c = o->color && r->images[o->color].surf ? &r->images[o->color] : NULL;
   d = o->depth && r->images[o->depth].surf ? &r->images[o->depth] : NULL;
   if (!c && !d)
      return 0;
   rt = c ? c->surf : null_target(r, d->w, d->h, d->samples);
   if (!rt)
      return 0;
   /* (both are of as many samples) */
   if (c && d && c->samples != d->samples)
      d = NULL;
   set_targets(r, rt, d ? d->surf : NULL);
   return 1;
}

/* The position's register: @x and @y are clip space's by it, half a pixel
 * of the viewport's back, as Direct3D 9 counts pixels */
static void set_position(vkr_renderer *r, float sx, float ox, float sy, float oy, float w, float h)
{
   float *c = r->want[D9_C_POSITION];
   c[0] = ox - 1.f / w;
   c[1] = oy + 1.f / h;
   c[2] = sy;
   c[3] = sx;
}

/* And where a pixel of that viewport is, which shader model 2's vertices
 * say: by clip space's x and y, and w */
static void set_screen(vkr_renderer *r, float x, float y, float w, float h)
{
   float to[4];
   to[0] = 0.5f * w;
   to[1] = -0.5f * h;
   to[2] = x + 0.5f * w + 0.5f;
   to[3] = y + 0.5f * h + 0.5f;
   if (memcmp(r->screen, to, sizeof(to)))
      r->screen_known = 0;
   memcpy(r->screen, to, sizeof(to));
}

/* GL's viewport and scissor, bottom-up, as top-down rectangles of the
 * target: offscreen targets keep GL's rows, the window is flipped. Pixels
 * are drawn inside both. */
static void flush_viewport(vkr_renderer *r)
{
   const int win = r->draw_fbo == 0;
   const float flip = win ? 1.f : -1.f;
   D3DVIEWPORT9 v;
   RECT s;
   unsigned tw, th;
   int x0, y0, x1, y1;

   target_size(r, &tw, &th);
   x0 = (int)r->vp[0];
   y0 = win ? (int)th - (int)r->vp[1] - (int)r->vp[3] : (int)r->vp[1];
   x1 = x0 + (int)r->vp[2];
   y1 = y0 + (int)r->vp[3];
   r->nothing = x1 <= x0 || y1 <= y0;
   r->dirty_vp = 0;
   if (r->nothing || !tw || !th)
      return;
   v.MinZ = 0.f;
   v.MaxZ = 1.f;
   if (x0 >= 0 && y0 >= 0 && x1 <= (int)tw && y1 <= (int)th)
   {
      v.X = (DWORD)x0;
      v.Y = (DWORD)y0;
      v.Width = (DWORD)(x1 - x0);
      v.Height = (DWORD)(y1 - y0);
      set_position(r, 1.f, 0.f, flip, 0.f, (float)v.Width, (float)v.Height);
   }
   else
   {
      /* its rectangle in the clip space of the whole target */
      const float w = (float)tw, h = (float)th, vw = (float)(x1 - x0), vh = (float)(y1 - y0);
      v.X = v.Y = 0;
      v.Width = tw;
      v.Height = th;
      set_position(r, vw / w, (2.f * (float)x0 + vw) / w - 1.f,
            flip * vh / h, 1.f - (2.f * (float)y0 + vh) / h, w, h);
   }
   if (r->enable[VKR_CAP_SCISSOR])
   {
      const int sy = win ? (int)th - r->sc[1] - r->sc[3] : r->sc[1];
      if (r->sc[0] > x0)               x0 = r->sc[0];
      if (sy > y0)                     y0 = sy;
      if (r->sc[0] + r->sc[2] < x1)    x1 = r->sc[0] + r->sc[2];
      if (sy + r->sc[3] < y1)          y1 = sy + r->sc[3];
   }
   s.left   = x0 < 0 ? 0 : x0;
   s.top    = y0 < 0 ? 0 : y0;
   s.right  = x1 > (int)tw ? (int)tw : x1;
   s.bottom = y1 > (int)th ? (int)th : y1;
   if (s.right <= s.left || s.bottom <= s.top)
   {
      r->nothing = 1;
      return;
   }
   IDirect3DDevice9_SetViewport(r->dev, &v);
   IDirect3DDevice9_SetScissorRect(r->dev, &s);
   r->area = s;
   if (r->two)
      set_screen(r, (float)v.X, (float)v.Y, (float)v.Width, (float)v.Height);
}

/* ---- state ---- */

static const DWORD blend_factors[11] = {
   D3DBLEND_ZERO, D3DBLEND_ONE, D3DBLEND_SRCALPHA, D3DBLEND_DESTALPHA,
   D3DBLEND_INVSRCALPHA, D3DBLEND_BLENDFACTOR, D3DBLEND_INVBLENDFACTOR,
   /* (a second colour is not offered: no plugin here blends with one) */
   D3DBLEND_ONE, D3DBLEND_ZERO, D3DBLEND_ONE, D3DBLEND_ZERO
};

static void set_blend(vkr_renderer *r, int on, int rgb, int alpha)
{
   set_rs(r, D3DRS_ALPHABLENDENABLE, on ? TRUE : FALSE);
   set_rs(r, D3DRS_COLORWRITEENABLE, (rgb ? 7u : 0u) | (alpha ? 8u : 0u));
   if (on)
   {
      set_rs(r, D3DRS_SRCBLEND, blend_factors[r->blend_src]);
      set_rs(r, D3DRS_DESTBLEND, blend_factors[r->blend_dst]);
      set_rs(r, D3DRS_SRCBLENDALPHA, blend_factors[r->blend_src_a]);
      set_rs(r, D3DRS_DESTBLENDALPHA, blend_factors[r->blend_dst_a]);
      set_rs(r, D3DRS_BLENDFACTOR, color_dword(r->blend_color));
   }
}

static void set_depth(vkr_renderer *r, int test, int write, int cmp)
{
   static const DWORD cmps[4] = { D3DCMP_LESSEQUAL, D3DCMP_LESS, D3DCMP_ALWAYS, D3DCMP_ALWAYS };
   set_rs(r, D3DRS_ZENABLE, test ? D3DZB_TRUE : D3DZB_FALSE);
   if (test)
   {
      set_rs(r, D3DRS_ZWRITEENABLE, write ? TRUE : FALSE);
      set_rs(r, D3DRS_ZFUNC, cmps[cmp & 3]);
   }
}

/* A draw that samples its own depth attachment does not write it */
static int samples_depth_attachment(const vkr_renderer *r)
{
   const unsigned d = r->draw_fbo ? r->fbos[r->draw_fbo].depth : 0;
   unsigned u;
   if (!d)
      return 0;
   for (u = VKR_BIND_TEX0; u < VKR_BIND_DEPTH_Z; u++)
      if (r->bound[u] == d)
         return 1;
   return 0;
}

static void set_state(vkr_renderer *r)
{
   static const DWORD culls[4] = { D3DCULL_NONE, D3DCULL_CCW, D3DCULL_CW, D3DCULL_NONE };
   const int bias = r->enable[VKR_CAP_POLY_OFFSET];
   set_blend(r, r->enable[VKR_CAP_BLEND], !r->no_rgb, !r->no_alpha);
   set_depth(r, r->enable[VKR_CAP_DEPTH_TEST], r->depth_write_on && !samples_depth_attachment(r), r->depth_cmp);
   /* (a front face is counter-clockwise) */
   set_rs(r, D3DRS_CULLMODE, culls[r->enable[VKR_CAP_CULL] ? r->cull_mode & 3 : 0]);
   /* a unit is the least there is between two depths, of 24 bits */
   set_rs(r, D3DRS_DEPTHBIAS, float_bits(bias ? r->bias_units / 16777216.f : 0.f));
   set_rs(r, D3DRS_SLOPESCALEDEPTHBIAS, float_bits(bias ? r->bias_factor : 0.f));
}

/* ---- shaders ---- */

static int translate(vkr_renderer *r, const uint32_t *words, unsigned count, d9_uses *uses, sm3_info *info)
{
   unsigned k;
   if (!words || sm3_from_spirv(r->scratch, words, count, &r->opts, &r->blob, info))
      return 0;
   for (k = 0; k < D9_REGS; k++)
   {
      uses->reads[k] = info->reads[k];
      uses->ints[k]  = info->ints[k];
   }
   uses->samplers     = info->samplers;
   uses->sizes        = info->sizes;
   uses->writes_depth = info->writes_depth;
   return 1;
}

/* GLideN64's shade colour is interpolated across the screen */
#define D9_SHADE_LINEAR 1u

/* ---- shader model 2 ---- */

static d9_send *send_take(vkr_renderer *r, unsigned ops)
{
   d9_send *s = r->send_free;
   if (s)
      r->send_free = s->next;
   else if (!(s = (d9_send*)calloc(1, sizeof(*s))))
      return NULL;
   s->next = NULL;
   if (ops > s->room)
   {
      /* (few are of more than there is room for beforehand) */
      sm3_host_op *more = (sm3_host_op*)malloc(ops * sizeof(sm3_host_op));
      if (!more)
      {
         s->next = r->send_free;
         r->send_free = s;
         return NULL;
      }
      if (s->room > D9_STATE_OPS)
         free(s->op);
      s->op   = more;
      s->room = ops;
   }
   return s;
}

static void ps_release(vkr_renderer *r, d9_ps *p)
{
   RELEASE(p->ps);
   if (p->send)
   {
      p->send->next = r->send_free;
      r->send_free  = p->send;
   }
   p->send = NULL;
}

/* what @write writes, as much of it as the device takes */
static int make_two(vkr_renderer *r, d9_ps *p, dx9_writer write, void *ctx, unsigned linear, unsigned unit_in,
      const uint8_t *unit, const uint8_t *known, sm3_info *info)
{
   const sm3_host *host;
   unsigned less, k;
   int      x;
   p->ps   = NULL;
   p->send = NULL;
   r->opts.linear        = (uint16_t)linear;
   r->tiers.plain.unit   = r->tiers.more.unit  = unit;
   r->tiers.plain.known  = r->tiers.more.known = known;
   r->tiers.plain.value  = r->tiers.more.value = (const float (*)[4])r->known_value;
   r->tiers.plain.unit_in = r->tiers.more.unit_in = (uint16_t)unit_in;
   if (dx9_fit(r->scratch, &r->spv, &r->opts, &r->tiers, write, ctx, &r->blob, info, &less, &x))
      return 0;
   host = sm3_host_of(r->scratch);
   if (FAILED(IDirect3DDevice9_CreatePixelShader(r->dev, (const DWORD*)r->blob.data, &p->ps)))
   {
      p->ps = NULL;
      return 0;
   }
   if (!(p->send = send_take(r, host->count)))
   {
      RELEASE(p->ps);
      return 0;
   }
   memcpy(p->send->op, host->op, host->count * sizeof(sm3_host_op));
   p->send->ops    = host->count;
   p->send->count  = info->constants;
   p->send->linear = (uint8_t)r->spv.linear;
   memcpy(p->send->from, info->constant, sizeof(p->send->from));
   for (k = 0; k < D9_REGS; k++)
   {
      p->uses.reads[k] = info->reads[k];
      p->uses.ints[k]  = info->ints[k];
   }
   p->uses.samplers     = info->samplers;
   p->uses.sizes        = info->sizes;
   p->uses.writes_depth = info->writes_depth;
   return 1;
}

/* The writer of one whose words are there already. (They are the short
 * way of it only where whoever wrote them was told.) */
typedef struct d9_words { const uint32_t *w; unsigned count; } d9_words;
static const uint32_t *words_written(void *ctx, spv_module *m, unsigned *count)
{
   const d9_words *w = (const d9_words*)ctx;
   (void)m;
   *count = w->count;
   return w->w;
}

static const uint32_t *combiner_written(void *ctx, spv_module *m, unsigned *count)
{
   const vkr_program *p = (const vkr_program*)ctx;
   return vkr_write_combiner(m, &p->r->cfg, &p->desc, 0, count);
}

typedef struct d9_client_words { vkr_client_writer write; const int *key; } d9_client_words;
static const uint32_t *client_written(void *ctx, spv_module *m, unsigned *count)
{
   const d9_client_words *c = (const d9_client_words*)ctx;
   return c->write(m, c->key, count);
}

/* A shader for the values @p has: of the switches among them, for what
 * they are */
static d9_state *make_state(vkr_renderer *r, vkr_program *p)
{
   d9_state *s;
   sm3_info  info;
   uint8_t   unit[D9_MAX_REGS], known[D9_MAX_REGS];
   uint32_t  words[(D9_MAX_REGS - D9_C_VALUES) * 4];
   unsigned  i, k;
   int       made;

   if (r->n_states < D9_MAX_STATES)
      s = &r->states[r->n_states++];
   else
   {
      /* the oldest's place */
      s = &r->states[r->next_state++ % D9_MAX_STATES];
      if (s->of)
      {
         d9_state **at = &s->of->states;
         while (*at && *at != s)
            at = &(*at)->next;
         if (*at)
            *at = s->next;
         if (s->of->state == s)
            s->of->state = NULL;
      }
      if (r->set_ps == s->own.ps)
         r->set_ps = NULL;
      r->want_uses[1] = NULL;
      ps_release(r, &s->own);
   }
   memset(s, 0, sizeof(*s));
   s->of     = p;
   s->next   = p->states;
   p->states = s;

   memset(words, 0, sizeof(words));
   memcpy(words, &p->last, p->last_bytes);
   memset(unit, 0, sizeof(unit));
   memset(known, 0, sizeof(known));
   if (p->is_client)
      for (i = 0; i < p->described; i++)
      {
         unit[D9_C_VALUES + i]  = p->unit ? p->unit[i] : 0;
         known[D9_C_VALUES + i] = p->known ? p->known[i] : 0;
      }
   else
      dx9_combiner_registers(unit, known, D9_C_VALUES);
   for (i = D9_C_VALUES; i < D9_C_TEXTURE; i++)
      for (k = 0; k < 4; k++)
      {
         const uint32_t w = words[4 * (i - D9_C_VALUES) + k];
         if (p->is_client)
            memcpy(&r->known_value[i][k], &w, 4);
         else
            r->known_value[i][k] = (float)(int32_t)w;
      }
   memcpy(r->unit, unit, sizeof(unit));
   memcpy(r->known, known, sizeof(known));
   frame_begin(r);
   if (p->is_client)
   {
      d9_client_words c;
      c.write = p->write_fs;
      c.key   = p->client_key;
      made = make_two(r, &s->own, client_written, &c, p->client_vs->linear, p->unit_in, r->unit, r->known, &info);
   }
   else
      made = make_two(r, &s->own, combiner_written, p, D9_SHADE_LINEAR, D9_SHADE_LINEAR, r->unit, r->known, &info);
   if (!made)
   {
      /* (for these values then, and not asked for again) */
      for (i = 0; i < D9_MAX_REGS; i++)
         info.asked[i] = known[i];
   }
   for (i = D9_C_VALUES; i < D9_C_TEXTURE; i++)
      for (k = 0; k < 4; k++)
         if (((info.asked[i] >> k) & 1) && s->asked < D9_MAX_ASKED)
         {
            s->at[s->asked]      = (uint16_t)(4 * (i - D9_C_VALUES) + k);
            s->value[s->asked++] = words[4 * (i - D9_C_VALUES) + k];
         }
   return s;
}

/* The shader for the values the program was last given: known by the
 * switches each of its shaders was written for */
static const d9_ps *state_ps(vkr_renderer *r, vkr_program *p)
{
   d9_state *s = p->state;
   if (!s || p->state_version != p->version)
   {
      const uint8_t *values = (const uint8_t*)&p->last;
      for (s = p->states; s; s = s->next)
      {
         unsigned i;
         for (i = 0; i < s->asked && !memcmp(values + 4 * s->at[i], &s->value[i], 4); i++)
            ;
         if (i == s->asked)
            break;
      }
      if (!s)
         s = make_state(r, p);
      p->state         = s;
      p->state_version = p->version;
   }
   return s->own.ps ? &s->own : NULL;
}

/* the pixel shader's constants, side by side, that are not what it wants */
static void send_constants(vkr_renderer *r, const d9_send *s)
{
   float   (*have)[4] = r->consts[1];
   uint8_t  *known    = r->const_known[1];
   unsigned  i, first = 0, n = 0;
   if (s->ops)
      sm3_host_run(s->op, s->ops, (const float (*)[4])r->want, r->host_out);
   for (i = 0; i <= s->count; i++)
   {
      const float *want = i == s->count || s->from[i] == 0xffff ? NULL
         : s->from[i] >= SM3_HOST ? r->host_out[s->from[i] - SM3_HOST] : r->want[s->from[i]];
      if (want && !(known[i] && !memcmp(have[i], want, 16)))
      {
         if (!n++)
            first = i;
         memcpy(have[i], want, 16);
         known[i] = 1;
         continue;
      }
      if (n)
         IDirect3DDevice9_SetPixelShaderConstantF(r->dev, first, have[first], n);
      n = 0;
   }
   if (!r->screen_known)
      IDirect3DDevice9_SetVertexShaderConstantF(r->dev, D9_C_SCREEN, r->screen, 1);
   r->screen_known = 1;
}

/* ---- both ---- */

static int make_ps(vkr_renderer *r, d9_ps *p, const uint32_t *words, unsigned count, unsigned linear)
{
   sm3_info info;
   p->ps = NULL;
   p->send = NULL;
   if (r->two)
   {
      d9_words w;
      w.w     = words;
      w.count = count;
      return words && make_two(r, p, words_written, &w, linear, 0, NULL, NULL, &info);
   }
   r->opts.linear = (uint16_t)linear;
   if (!translate(r, words, count, &p->uses, &info) || info.slots > r->max_slots
         || FAILED(IDirect3DDevice9_CreatePixelShader(r->dev, (const DWORD*)r->blob.data, &p->ps)))
      p->ps = NULL;
   return p->ps != NULL;
}

static void release_vs(d9_vs *v)
{
   unsigned k;
   for (k = 0; k < SM3_DEPTH_COUNT; k++)
      RELEASE(v->of[k]);
}

static int make_vs(vkr_renderer *r, d9_vs *v, const uint32_t *words, unsigned count, unsigned linear, unsigned bgra)
{
   sm3_info info;
   unsigned k;
   memset(v, 0, sizeof(*v));
   r->opts.linear = (uint16_t)linear;
   r->two_vs.bgra = (uint16_t)(r->bytes_bgra ? bgra : 0);
   r->opts.two    = r->two ? &r->two_vs : NULL;
   r->opts.c_free = (uint16_t)(D9_REGS + r->two);
   for (k = 0; k < SM3_DEPTH_COUNT; k++)
   {
      r->opts.depth = (uint8_t)k;
      if (!translate(r, words, count, &v->uses, &info)
            || FAILED(IDirect3DDevice9_CreateVertexShader(r->dev, (const DWORD*)r->blob.data, &v->of[k])))
      {
         v->of[k] = NULL;
         release_vs(v);
         return 0;
      }
   }
   r->opts.two = NULL;
   v->linear = info.linear;
   return 1;
}

static void element(D3DVERTEXELEMENT9 *e, unsigned location, unsigned type, unsigned offset)
{
   memset(e, 0, sizeof(*e));
   e->Offset     = (WORD)offset;
   e->Type       = (BYTE)type;
   e->Usage      = D3DDECLUSAGE_TEXCOORD;
   e->UsageIndex = (BYTE)location;
}

static IDirect3DVertexDeclaration9 *make_decl(vkr_renderer *r, D3DVERTEXELEMENT9 *e, unsigned n)
{
   static const D3DVERTEXELEMENT9 last = D3DDECL_END();
   IDirect3DVertexDeclaration9 *d = NULL;
   e[n] = last;
   if (FAILED(IDirect3DDevice9_CreateVertexDeclaration(r->dev, e, &d)))
      return NULL;
   return d;
}

/* the VkFormats clients give their attributes as; -1 for one there is no
 * declaration of */
static int attr_type(uint32_t vk_format)
{
   switch (vk_format)
   {
      case 37:  return D3DDECLTYPE_UBYTE4N;    /* R8G8B8A8_UNORM */
      case 44:  return D3DDECLTYPE_D3DCOLOR;   /* B8G8R8A8_UNORM */
      case 100: return D3DDECLTYPE_FLOAT1;     /* R32_SFLOAT */
      case 103: return D3DDECLTYPE_FLOAT2;     /* R32G32_SFLOAT */
      case 106: return D3DDECLTYPE_FLOAT3;     /* R32G32B32_SFLOAT */
      case 109: return D3DDECLTYPE_FLOAT4;     /* R32G32B32A32_SFLOAT */
      default: break;
   }
   return -1;
}

static unsigned vs_linear(int kind) { return kind == VKR_VS_TRIANGLE || kind == VKR_VS_RECT ? D9_SHADE_LINEAR : 0; }

/* vkr_level's texture: each level its own number */
static int create_level(vkr_renderer *r)
{
   d9_image i;
   unsigned k;
   uint8_t *texels = (uint8_t*)malloc(VKR_LEVEL_SIZE * VKR_LEVEL_SIZE * 4);
   memset(&i, 0, sizeof(i));
   i.fmt = VKR_FMT_BGRA8;
   if (texels && SUCCEEDED(IDirect3DDevice9_CreateTexture(r->dev, VKR_LEVEL_SIZE, VKR_LEVEL_SIZE, VKR_LEVEL_COUNT, 0,
               D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &r->level, NULL)))
   {
      i.tex = r->level;
      for (k = 0; k < VKR_LEVEL_COUNT; k++)
      {
         memset(texels, (int)(k * VKR_LEVEL_STEP), VKR_LEVEL_SIZE * VKR_LEVEL_SIZE * 4);
         upload(r, &i, k, 0, 0, VKR_LEVEL_SIZE >> k, VKR_LEVEL_SIZE >> k, texels);
      }
   }
   free(texels);
   return r->level != NULL;
}

/* A shader every game needs, that did not come: without a word of it the
 * picture stays as it was, and nothing says why */
static int no_shader(const vkr_renderer *r, const char *kind, int k)
{
   if (log_cb)
      log_cb(RETRO_LOG_ERROR, "Direct3D 9 refused the renderer's %s shader %d (shader model %d)\n", kind, k, r->two ? 2 : 3);
   return 0;
}

static int create_shaders(vkr_renderer *r)
{
   spv_module *m = &r->spv;
   D3DVERTEXELEMENT9 e[6];
   const uint32_t *w;
   unsigned count = 0;
   int k;

   if (r->two)
   {
      vkr_shader_config lit = r->cfg;
      lit.vertex_lights = 1;
      w = vkr_write_vertex(m, &lit, VKR_VS_TRIANGLE, &count);
      if (!make_vs(r, &r->lit_vs, w, count, vs_linear(VKR_VS_TRIANGLE), 1u << 3))
         return no_shader(r, "lit vertex", 0);
   }
   for (k = 0; k < VKR_VS_COUNT; k++)
   {
      w = vkr_write_vertex(m, &r->cfg, k, &count);
      if (!make_vs(r, &r->vs[k], w, count, vs_linear(k), k == VKR_VS_TRIANGLE ? 1u << 3 : 0))
         return no_shader(r, "vertex", k);
   }
   for (k = 0; k < VKR_FS_COUNT; k++)
   {
      m->terse = r->two;
      w = vkr_write_special(m, &r->cfg, k, &count);
      if (!make_ps(r, &r->special_ps[k], w, count, 0))
         return no_shader(r, "special", k);
   }
   m->terse = 0;
   w = dxq_write(m, DXQ_VS, 1, &count);
   if (!make_vs(r, &r->quad_vs, w, count, 0, 0))
      return no_shader(r, "quad vertex", 0);
   for (k = DXQ_FS_COPY; k < DXQ_COUNT; k++)
   {
      if (k == DXQ_FS_DEPTH_RESOLVE || k == DXQ_FS_COLOR_RESOLVE)
         continue;
      w = dxq_write(m, k, 1, &count);
      if (!make_ps(r, &r->quad_ps[k], w, count, 0))
         return no_shader(r, "quad", k);
   }

   element(&e[0], 0, D3DDECLTYPE_FLOAT4, offsetof(vkr_tri_vertex, x));
   element(&e[1], 1, D3DDECLTYPE_FLOAT4, offsetof(vkr_tri_vertex, r));
   element(&e[2], 2, D3DDECLTYPE_FLOAT2, offsetof(vkr_tri_vertex, s));
   /* (signed bytes elsewhere: the shader asks whether each is zero) */
   element(&e[3], 3, r->bytes_bgra ? D3DDECLTYPE_D3DCOLOR : D3DDECLTYPE_UBYTE4N, offsetof(vkr_tri_vertex, modify));
   element(&e[4], 4, D3DDECLTYPE_FLOAT1, offsetof(vkr_tri_vertex, num_lights));
   if (!(r->decl_tri = make_decl(r, e, 5)))
      return 0;
   element(&e[0], 0, D3DDECLTYPE_FLOAT4, offsetof(vkr_rect_vertex, x));
   element(&e[1], 1, D3DDECLTYPE_FLOAT2, offsetof(vkr_rect_vertex, s0));
   element(&e[2], 2, D3DDECLTYPE_FLOAT2, offsetof(vkr_rect_vertex, s1));
   return (r->decl_rect = make_decl(r, e, 3)) != NULL;
}

/* A combiner's own shader. One too long for the device is written again
 * without the noise and the level of detail, which are what makes one
 * that long. */
static void make_combiner(vkr_renderer *r, vkr_program *p)
{
   vkr_shader_config cfg = r->cfg;
   unsigned count = 0;
   const uint32_t *w;
   if (r->two)
   {
      p->status = D9_PS_STATES;
      return;
   }
   w = vkr_write_combiner(&r->spv, &cfg, &p->desc, 0, &count);
   frame_begin(r);
   if (!make_ps(r, &p->own, w, count, D9_SHADE_LINEAR))
   {
      cfg.noise = cfg.enable_lod = 0;
      w = vkr_write_combiner(&r->spv, &cfg, &p->desc, 0, &count);
      make_ps(r, &p->own, w, count, D9_SHADE_LINEAR);
   }
   p->status = p->own.ps ? D9_PS_READY : D9_PS_FAILED;
}

static void make_client(vkr_renderer *r, vkr_program *p)
{
   unsigned count = 0;
   const uint32_t *w;
   if (r->two)
   {
      p->status = D9_PS_STATES;
      if (!p->known)
         state_ps(r, p);
      return;
   }
   w = p->write_fs(&r->spv, p->client_key, &count);
   frame_begin(r);
   make_ps(r, &p->own, w, count, p->client_vs->linear);
   p->status = p->own.ps ? D9_PS_READY : D9_PS_FAILED;
}

/* The shader of program @p, which draws any combiner, for the one it was
 * last told of: written as a combiner's own is */
static const d9_ps *variant(vkr_renderer *r, const vkr_program *p)
{
   d9_variant *v;
   int key[VKR_CLIENT_KEY];
   const uint32_t *w;
   unsigned i, count = 0;

   if (!p->write_fs)
      return NULL;
   memset(key, 0, sizeof(key));
   memcpy(key, p->desc.ops, sizeof(p->desc.ops));
   key[16] = p->desc.flags;
   for (i = 0; i < r->n_variants; i++)
      if (r->variants[i].of == p && !memcmp(r->variants[i].key, key, sizeof(r->variants[i].key)))
         return r->variants[i].own.ps ? &r->variants[i].own : NULL;
   if (r->n_variants < D9_MAX_VARIANTS)
      v = &r->variants[r->n_variants++];
   else
   {
      v = &r->variants[r->next_variant++ % D9_MAX_VARIANTS];
      if (r->set_ps == v->own.ps)
         r->set_ps = NULL;
      r->want_uses[1] = NULL;
      ps_release(r, &v->own);
   }
   memset(v, 0, sizeof(*v));
   v->of = p;
   memcpy(v->key, key, sizeof(v->key));
   if (r->two)
   {
      d9_client_words c;
      sm3_info info;
      c.write = p->write_fs;
      c.key   = key;
      memset(r->unit, 0, sizeof(r->unit));
      for (i = 0; i < p->described && p->unit; i++)
         r->unit[D9_C_VALUES + i] = p->unit[i];
      make_two(r, &v->own, client_written, &c, p->client_vs->linear, p->unit_in, r->unit, NULL, &info);
   }
   else
   {
      w = p->write_fs(&r->spv, key, &count);
      make_ps(r, &v->own, w, count, p->client_vs->linear);
   }
   return v->own.ps ? &v->own : NULL;
}

static const d9_ps *program_ps(vkr_renderer *r, vkr_program *p)
{
   if (p->status == D9_PS_EMPTY)
      make_client(r, p);
   if (p->status == D9_PS_ANY)
      return variant(r, p);
   if (p->status == D9_PS_STATES)
      return state_ps(r, p);
   return p->status == D9_PS_READY ? &p->own : NULL;
}

/* ---- drawing ---- */

static void set_texture(vkr_renderer *r, unsigned k, const d9_image *i, int linear_clamp)
{
   static const DWORD modes[3] = { D3DTADDRESS_CLAMP, D3DTADDRESS_WRAP, D3DTADDRESS_MIRROR };
   IDirect3DBaseTexture9 *t = (IDirect3DBaseTexture9*)i->tex;
   if (r->set_tex[k] != t)
   {
      IDirect3DDevice9_SetTexture(r->dev, k, t);
      r->set_tex[k] = t;
   }
   if (linear_clamp >= 0)
   {
      set_ss(r, k, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
      set_ss(r, k, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
      set_ss(r, k, D3DSAMP_MAGFILTER, linear_clamp ? D3DTEXF_LINEAR : D3DTEXF_POINT);
      set_ss(r, k, D3DSAMP_MINFILTER, linear_clamp ? D3DTEXF_LINEAR : D3DTEXF_POINT);
      set_ss(r, k, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
      return;
   }
   set_ss(r, k, D3DSAMP_ADDRESSU, modes[i->wrap_s]);
   set_ss(r, k, D3DSAMP_ADDRESSV, modes[i->wrap_t]);
   if (i->aniso > 1.f)
   {
      set_ss(r, k, D3DSAMP_MAXANISOTROPY, (DWORD)(i->aniso < r->caps.max_anisotropy ? i->aniso : r->caps.max_anisotropy));
      set_ss(r, k, D3DSAMP_MINFILTER, D3DTEXF_ANISOTROPIC);
      set_ss(r, k, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
   }
   else
   {
      set_ss(r, k, D3DSAMP_MINFILTER, i->min ? D3DTEXF_LINEAR : D3DTEXF_POINT);
      set_ss(r, k, D3DSAMP_MAGFILTER, i->mag ? D3DTEXF_LINEAR : D3DTEXF_POINT);
   }
   set_ss(r, k, D3DSAMP_MIPFILTER, i->levels > 1 && i->max_lod > 0.f ? (i->mip ? D3DTEXF_LINEAR : D3DTEXF_POINT)
         : D3DTEXF_NONE);
}

/* No texture that is a target now stays in a unit but the @sampled, which
 * are given theirs: a driver may see to it for every draw. */
static void unbind_targets(vkr_renderer *r, unsigned sampled)
{
   const d9_fbo *o = &r->fbos[r->draw_fbo];
   const IDirect3DTexture9 *t[4];
   unsigned k, j;
   t[0] = r->draw_fbo && o->color ? r->images[o->color].tex : NULL;
   t[1] = r->draw_fbo && o->depth ? r->images[o->depth].tex : NULL;
   t[2] = r->depth.on ? r->depth.z->tex : NULL;
   t[3] = r->depth.on ? r->depth.dz->tex : NULL;
   for (k = 0; k < D9_UNITS; k++)
      for (j = 0; j < 4; j++)
         if (t[j] && r->set_tex[k] == (IDirect3DBaseTexture9*)t[j] && !((sampled >> k) & 1))
         {
            IDirect3DDevice9_SetTexture(r->dev, k, NULL);
            r->set_tex[k] = NULL;
            break;
         }
}

/* what is drawn into a multisampled colour image, in its texture */
static void image_resolve(vkr_renderer *r, d9_image *i)
{
   if (i->unresolved)
      IDirect3DDevice9_StretchRect(r->dev, i->surf, NULL, i->resolved, NULL, D3DTEXF_NONE);
   i->unresolved = 0;
}

/* The units the shaders @vs and @ps read, of program @p. Another keeps
 * what it had, unless that is drawn into now. */
static void set_units(vkr_renderer *r, const vkr_program *p, const d9_uses *vs, const d9_uses *ps)
{
   const unsigned sampled = vs->samplers | ps->samplers, sized = vs->sizes | ps->sizes;
   unsigned u;
   if (r->targets_moved)
      unbind_targets(r, sampled);
   r->targets_moved = 0;
   for (u = VKR_BIND_TEX0; u < VKR_BIND_COUNT; u++)
   {
      const unsigned k = u - VKR_BIND_TEX0;
      unsigned h = r->bound[u];
      const d9_image *im;
      float *size = r->want[D9_C_TEXTURE + k];
      int linear_clamp = -1;
      if (!(((sampled | sized) >> k) & 1))
         continue;
      if (u == VKR_BIND_MS0 || u == VKR_BIND_MS1)
      {
         /* resolved for the draws that read it alone: it stays bound for
          * the others, which may well draw into it */
         if (r->cfg.msaa <= 1 || p->is_special || p->is_client || !p->last.msTexEnabled[u == VKR_BIND_MS1])
            continue;
         if (h && r->images[h].samples > 1 && r->images[h].tex)
            image_resolve(r, &r->images[h]);
         else
            h = r->dummy_color;
         linear_clamp = 0;
      }
      if (u >= VKR_BIND_DEPTH_Z)
      {
         if (!r->cfg.n64_depth_compare)
            break;
         if (r->depth.on && r->depth.copy)
            h = r->depth_copy[u - VKR_BIND_DEPTH_Z];
      }
      /* a target is not read while it is drawn into */
      if (!h || !r->images[h].tex || (r->images[h].samples > 1 && linear_clamp < 0) || (r->images[h].surf && (r->images[h].surf == r->set_rt
                  || r->images[h].surf == r->set_images[0] || r->images[h].surf == r->set_images[1])))
         h = u == VKR_BIND_ZLUT || u == VKR_BIND_TLUT ? r->dummy_uint
            : u == VKR_BIND_DEPTH || u >= VKR_BIND_DEPTH_Z ? r->dummy_depth
            : r->dummy_color;
      im = &r->images[h];
      if ((sampled >> k) & 1)
         set_texture(r, k, im, linear_clamp);
      if (!((sized >> k) & 1))
         continue;
      size[0] = (float)im->w;
      size[1] = (float)im->h;
      size[2] = 1.f / size[0];
      size[3] = 1.f / size[1];
   }
}

/* @bytes of a block to the registers from @first, whole numbers where
 * either shader reads them as such */
static void block_registers(vkr_renderer *r, unsigned first, const void *block, size_t bytes,
      const d9_uses *vs, const d9_uses *ps)
{
   const uint8_t *src = (const uint8_t*)block;
   const unsigned n = (unsigned)((bytes + 15) / 16);
   unsigned i, k;
   memcpy(r->want[first], block, bytes);
   for (i = 0; i < n; i++)
   {
      const unsigned ints = (unsigned)vs->ints[first + i] | ps->ints[first + i];
      for (k = 0; k < 4; k++)
         if (ints & (1u << k))
         {
            int32_t v;
            memcpy(&v, src + 16 * i + 4 * k, 4);
            r->want[first + i][k] = (float)v;
         }
   }
}

/* the registers a shader reads that are not what it wants, in runs */
static void set_constants(vkr_renderer *r, int stage, const d9_uses *uses)
{
   float (*have)[4] = r->consts[stage];
   uint8_t *known = r->const_known[stage];
   unsigned i = 0;
   while (i < D9_REGS)
   {
      unsigned first;
      if (!uses->reads[i] || (known[i] && !memcmp(have[i], r->want[i], 16)))
      {
         i++;
         continue;
      }
      for (first = i; i < D9_REGS && uses->reads[i] && !(known[i] && !memcmp(have[i], r->want[i], 16)); i++)
         known[i] = 1;
      memcpy(have[first], r->want[first], (i - first) * 16);
      if (stage)
         IDirect3DDevice9_SetPixelShaderConstantF(r->dev, first, r->want[first], i - first);
      else
         IDirect3DDevice9_SetVertexShaderConstantF(r->dev, first, r->want[first], i - first);
   }
}

static void set_shaders(vkr_renderer *r, IDirect3DVertexShader9 *vs, IDirect3DPixelShader9 *ps,
      IDirect3DVertexDeclaration9 *decl)
{
   if (vs != r->set_vs)
      IDirect3DDevice9_SetVertexShader(r->dev, vs);
   if (ps != r->set_ps)
      IDirect3DDevice9_SetPixelShader(r->dev, ps);
   if (decl != r->set_decl)
      IDirect3DDevice9_SetVertexDeclaration(r->dev, decl);
   r->set_vs = vs;
   r->set_ps = ps;
   r->set_decl = decl;
}

static void set_vertices(vkr_renderer *r, UINT stride, size_t offset, int indexed)
{
   if (r->offset_first)
   {
      /* (every vertex in the ring is at a multiple of its size) */
      r->first_vertex = (UINT)(offset / stride);
      offset = 0;
   }
   unmap_ring(&r->vring);
   unmap_ring(&r->iring);
   r->vring.pending = r->iring.pending = D9_NONE_PENDING;
   if (r->set_vb_stride != stride || r->set_vb_offset != (UINT)offset)
   {
      IDirect3DDevice9_SetStreamSource(r->dev, 0, r->vring.vb, (UINT)offset, stride);
      r->set_vb_stride = stride;
      r->set_vb_offset = (UINT)offset;
   }
   if (indexed && !r->set_ib)
   {
      IDirect3DDevice9_SetIndices(r->dev, r->iring.ib);
      r->set_ib = 1;
   }
}

/* What becomes of the position's z: the device clips by it unless told
 * otherwise, and there is no telling it */
static int depth_mode(const vkr_renderer *r, const d9_ps *ps)
{
   if (!r->depth_clamp)
      return SM3_DEPTH_AS_IS;
   if (r->clip)
      return SM3_DEPTH_NEAR;
   return ps->uses.writes_depth ? SM3_DEPTH_MIDDLE : SM3_DEPTH_CLAMP;
}

/* The N64's depth compare, a pixel's depth and slope against those of the
 * image, which it then writes: what a pixel shader cannot do here, where
 * it reads no target. But most of it is a depth test. The modes that ask
 * whether a pixel is in front (opaque and translucent) are left to the
 * depth buffer kept beside the image, in the order of the triangles as
 * always, and the images are only written, as colours 1 and 2. The two
 * that allow for the slope (interpenetrating and decal) are the shader's:
 * it reads the images, or, where the draw writes them as well, copies of
 * the part it covers. There a draw is given in parts, no triangle of one
 * covering another of it: each sees what those before it left. */
static void depth_plan(vkr_renderer *r, const vkr_program *p)
{
   d9_depth *d = &r->depth;
   const CombinerValues *v = &p->last;
   const d9_image *c;
   int mode;

   memset(d, 0, sizeof(*d));
   if (!r->cfg.n64_depth_compare || p->is_special || p->is_client || !r->draw_fbo)
      return;
   if (!r->bound[VKR_BIND_DEPTH_Z] || !r->bound[VKR_BIND_DEPTH_DZ] || !r->fbos[r->draw_fbo].color)
      return;
   c     = &r->images[r->fbos[r->draw_fbo].color];
   d->z  = &r->images[r->bound[VKR_BIND_DEPTH_Z]];
   d->dz = &r->images[r->bound[VKR_BIND_DEPTH_DZ]];
   /* (targets are all of one size here) */
   if (!c->surf || !d->z->surf || !d->dz->surf || d->z == c || d->dz == c || d->z->w != c->w || d->z->h != c->h
         || d->dz->w != c->w || d->dz->h != c->h || !tested_surface(r, d->z))
      return;
   d->on  = 1;
   d->cmp = VKR_CMP_ALWAYS;
   if (v->renderTarget)
   {
      /* the colour drawn is a depth, and the image's */
      d->update = 1;
      d->reads  = v->enableDepthCompare != 0;
   }
   else if (v->enableDepth)
   {
      mode      = v->depthMode;
      d->update = v->enableDepthUpdate != 0;
      if (v->enableDepthCompare && (mode == 0 || mode == 2))
      {
         d->by_buffer = 1;
         d->cmp       = VKR_CMP_LESS;
      }
      else
         d->reads = v->enableDepthCompare != 0;
   }
   d->test = d->update || d->by_buffer;
   d->copy = d->reads && d->update;
   /* the images blend as colour 0 does: to what is written where that is
    * by its alpha, which theirs has as one, and by a draw of their own
    * elsewhere */
   d->again = d->update && r->enable[VKR_CAP_BLEND]
      && !(r->blends_depth && r->blend_src == VKR_BLEND_SRC_ALPHA && r->blend_dst == VKR_BLEND_INV_SRC_ALPHA)
      && !(r->blend_src == VKR_BLEND_ONE && r->blend_dst == VKR_BLEND_ZERO);
}

/* What the shader reads of images it writes: copies, of @part */
static void copy_depth_images(vkr_renderer *r, const RECT *part)
{
   unsigned k;
   for (k = 0; k < 2; k++)
      IDirect3DDevice9_StretchRect(r->dev, (k ? r->depth.dz : r->depth.z)->surf, part,
            r->images[r->depth_copy[k]].surf, part, D3DTEXF_NONE);
}

/* the copies as large as the images */
static int size_depth_copies(vkr_renderer *r, const d9_image *z)
{
   unsigned k;
   for (k = 0; k < 2; k++)
   {
      vkr_texture_init(r, r->depth_copy[k], VKR_FMT_R32F, 1, z->w, z->h, 0, 1, NULL, 0);
      if (!r->images[r->depth_copy[k]].surf)
         return 0;
   }
   return 1;
}

static void depth_state(vkr_renderer *r, int write)
{
   const DWORD mask = write ? 0xfu : 0u;
   set_depth(r, r->depth.test, write, r->depth.cmp);
   set_rs(r, D3DRS_COLORWRITEENABLE1, mask);
   set_rs(r, D3DRS_COLORWRITEENABLE2, mask);
}

/* What shader model 2's tiles are sampled as beside what they are given:
 * linear where there was no room for the filter in the shader, and not
 * repeated where the device cannot (what the N64 repeats is of a power of
 * two) */
static void two_samplers(vkr_renderer *r, const vkr_program *p, const d9_ps *ps)
{
   /* (a tile's levels are filtered whatever the state says) */
   const unsigned levels = ps->uses.samplers >> D9_UNITS;
   const unsigned linear = p->is_client || p->last.textureFilterMode || levels ? ps->send->linear : 0;
   unsigned k;
   if (levels && !r->level_set)
   {
      for (k = D9_UNITS; k < D9_UNITS + 2; k++)
      {
         IDirect3DDevice9_SetTexture(r->dev, k, (IDirect3DBaseTexture9*)r->level);
         IDirect3DDevice9_SetSamplerState(r->dev, k, D3DSAMP_ADDRESSU, D3DTADDRESS_WRAP);
         IDirect3DDevice9_SetSamplerState(r->dev, k, D3DSAMP_ADDRESSV, D3DTADDRESS_WRAP);
         IDirect3DDevice9_SetSamplerState(r->dev, k, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
         IDirect3DDevice9_SetSamplerState(r->dev, k, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
         IDirect3DDevice9_SetSamplerState(r->dev, k, D3DSAMP_MIPFILTER, k == D9_UNITS ? D3DTEXF_LINEAR : D3DTEXF_POINT);
         IDirect3DDevice9_SetSamplerState(r->dev, k, D3DSAMP_SRGBTEXTURE, FALSE);
         IDirect3DDevice9_SetSamplerState(r->dev, k, D3DSAMP_MIPMAPLODBIAS, 0);
         IDirect3DDevice9_SetSamplerState(r->dev, k, D3DSAMP_MAXMIPLEVEL, 0);
      }
      r->level_set = 1;
   }
   if (!linear && !r->odd_plain)
      return;
   for (k = 0; k < 2; k++)
   {
      const unsigned h = r->bound[VKR_BIND_TEX0 + k];
      if (!((ps->uses.samplers >> k) & 1))
         continue;
      if ((linear >> k) & 1)
      {
         set_ss(r, k, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
         set_ss(r, k, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
      }
      if (r->odd_plain && h && odd_size(r->images[h].w, r->images[h].h))
      {
         set_ss(r, k, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
         set_ss(r, k, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
      }
   }
}

static int draw_begin(vkr_renderer *r, int rect, int topology, int indexed)
{
   vkr_program *p = r->current;
   const d9_vs *vs;
   const d9_ps *ps;
   IDirect3DVertexDeclaration9 *decl;
   vkr_push push;
   UINT stride;

   frame_begin(r);
   if (!p)
      return 0;
   if (topology != VKR_TOPO_LINES && r->enable[VKR_CAP_CULL] && r->cull_mode == VKR_CULL_BOTH)
      return 0;
   if (p->is_special)
   {
      vs = &r->vs[p->vs_kind];
      ps = &r->special_ps[p->fs_kind];
      decl = r->decl_rect;
      stride = sizeof(vkr_rect_vertex);
   }
   else if (p->is_client)
   {
      vs = p->client_vs;
      ps = program_ps(r, p);
      decl = p->client_decl;
      stride = p->layout.stride;
   }
   else
   {
      vs = rect ? &r->vs[VKR_VS_RECT] : p->client_vs;
      ps = program_ps(r, p);
      decl = rect ? r->decl_rect : r->decl_tri;
      stride = rect ? sizeof(vkr_rect_vertex) : sizeof(vkr_tri_vertex);
   }
   if (!ps)
      return 0;
   depth_plan(r, p);
   if (!bind_targets(r))
      return 0;
   if (r->dirty_vp)
      flush_viewport(r);
   if (r->nothing)
   {
      /* (what was reserved for it is not kept for later) */
      r->vring.pending = r->iring.pending = D9_NONE_PENDING;
      return 0;
   }
   if (r->depth.copy && !size_depth_copies(r, r->depth.z))
      return 0;
   scene(r);
   set_state(r);
   if (r->depth.on)
      depth_state(r, r->depth.update && !r->depth.again);
   set_shaders(r, vs->of[depth_mode(r, ps)], ps->ps, decl);
   set_units(r, p, &vs->uses, &ps->uses);
   if (ps->send)
      two_samplers(r, p, ps);
   /* (after a shader that reads it had it resolved) */
   if (r->draw_fbo && r->fbos[r->draw_fbo].color && r->images[r->fbos[r->draw_fbo].color].samples > 1)
      r->images[r->fbos[r->draw_fbo].color].unresolved = 1;

   memset(&push, 0, sizeof(push));
   if (p->is_client)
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
   block_registers(r, D9_C_PUSH, &push, sizeof(push), &vs->uses, &ps->uses);
   if (p->last_bytes && (r->want_of != p || r->want_version != p->version
            || r->want_uses[0] != &vs->uses || r->want_uses[1] != &ps->uses
            || r->want_by_buffer != r->depth.by_buffer))
   {
      block_registers(r, D9_C_VALUES, &p->last, p->last_bytes, &vs->uses, &ps->uses);
      /* compared by the depth buffer: not by the shader */
      if (r->depth.by_buffer)
         r->want[D9_C_VALUES + offsetof(CombinerValues, enableDepthCompare) / 16]
            [offsetof(CombinerValues, enableDepthCompare) / 4 % 4] = 0.f;
      r->want_by_buffer = r->depth.by_buffer;
      r->want_of = p;
      r->want_version = p->version;
      r->want_uses[0] = &vs->uses;
      r->want_uses[1] = &ps->uses;
   }
   set_constants(r, 0, &vs->uses);
   if (ps->send)
      send_constants(r, ps->send);
   else
      set_constants(r, 1, &ps->uses);
   set_vertices(r, stride, r->vb_offset, indexed);
   return 1;
}

vkr_tri_vertex *vkr_tri_reserve(vkr_renderer *r, unsigned count)
{
   return (vkr_tri_vertex*)ring_reserve(r, &r->vring, count * sizeof(vkr_tri_vertex), vertex_align(r, sizeof(vkr_tri_vertex)),
         &r->vb_offset);
}

vkr_rect_vertex *vkr_rect_reserve(vkr_renderer *r, unsigned count)
{
   return (vkr_rect_vertex*)ring_reserve(r, &r->vring, count * sizeof(vkr_rect_vertex), vertex_align(r, sizeof(vkr_rect_vertex)),
         &r->vb_offset);
}

uint16_t *vkr_index_reserve(vkr_renderer *r, unsigned count)
{
   return (uint16_t*)ring_reserve(r, &r->iring, count * sizeof(uint16_t), 2, &r->ib_offset);
}

void *vkr_vertex_reserve(vkr_renderer *r, unsigned count, size_t stride)
{
   return ring_reserve(r, &r->vring, (size_t)count * stride, vertex_align(r, stride), &r->vb_offset);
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
   if (r->open_valid && r->vring.at == r->open_end && used <= r->open_end - r->open_at)
      r->vring.at = r->open_at + used;
   r->open_valid = 0;
}

static UINT primitives(int topology, unsigned n)
{
   if (topology == VKR_TOPO_LINES)
      return n / 2;
   return topology == VKR_TOPO_STRIP ? (n > 2 ? n - 2 : 0) : n / 3;
}

static const D3DPRIMITIVETYPE topologies[3] = { D3DPT_TRIANGLELIST, D3DPT_TRIANGLESTRIP, D3DPT_LINELIST };

/* Vertex @v's place in pixels of the target, as the vertex shader and
 * the viewport have it: 0 where it is behind the eye. A triangle's shader
 * (@turned) has y the other way up, a rect's as it is given. */
static int pixel_of(const vkr_renderer *r, const float *v, int turned, int moved, double *x, double *y)
{
   const CombinerValues *c = &r->current->last;
   double px = v[0], py = v[1];
   if (moved)
   {
      px = px * c->screenCoordsScale[0] - 1.0;
      py = py * c->screenCoordsScale[1] + 1.0;
   }
   else
   {
      if (!(v[3] > 0.f))
         return 0;
      px /= v[3];
      py /= v[3];
   }
   *x = r->vp[0] + (px + 1.0) * 0.5 * r->vp[2];
   *y = r->vp[1] + ((turned ? -py : py) + 1.0) * 0.5 * r->vp[3];
   return 1;
}

/* whether an edge of @a has all of @b on its other side, or on it */
static int apart(const d9_tri *a, const d9_tri *b)
{
   unsigned i, k;
   for (i = 0; i < 3; i++)
   {
      const unsigned j = (i + 1) % 3, l = (i + 2) % 3;
      const double nx = a->y[j] - a->y[i], ny = a->x[i] - a->x[j];
      const double in = (a->x[l] - a->x[i]) * nx + (a->y[l] - a->y[i]) * ny;
      /* (they share edges, whose ends are the same numbers) */
      const double near_ = 1e-6 * (in < 0.0 ? -in : in);
      for (k = 0; k < 3; k++)
      {
         const double d = (b->x[k] - a->x[i]) * nx + (b->y[k] - a->y[i]) * ny;
         if (in > 0.0 ? d > near_ : d < -near_)
            break;
      }
      if (k == 3)
         return 1;
   }
   return 0;
}

/* The next part of a draw of @n primitives from @first on: up to the
 * first triangle that covers one of it. Returns where it ends, and in
 * @part the pixels it is within; none is drawn where that is empty. */
static UINT draw_part(vkr_renderer *r, int topology, UINT stride, const uint16_t *indices, UINT first, UINT n, RECT *part)
{
   const uint8_t *verts = r->vring.read + r->vb_offset;
   const int tris = topology == VKR_TOPO_TRIANGLES;
   const int turned = stride == sizeof(vkr_tri_vertex);
   const int cull = r->enable[VKR_CAP_CULL] && topology != VKR_TOPO_LINES ? r->cull_mode : 0;
   const UINT each = topology == VKR_TOPO_LINES ? 2 : 3;
   double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;
   UINT p, count = 0;
   int all = 0;

   for (p = first; p < n; p++)
   {
      d9_tri *t = &r->tris[count];
      double area;
      UINT k, i;
      int known = 1;
      for (k = 0; k < each; k++)
      {
         const uint8_t *v;
         UINT at = topology == VKR_TOPO_STRIP ? p + k : p * each + k;
         if (indices)
            at = indices[at];
         v = verts + (size_t)at * stride;
         if (!pixel_of(r, (const float*)v, turned, turned && (((const vkr_tri_vertex*)v)->modify & 0xffu) != 0,
                  &t->x[k], &t->y[k]))
            known = 0;
      }
      if (!known)
      {
         /* (cut by the eye's plane: it may be anywhere, and is by itself) */
         if (tris && p != first)
            break;
         all = 1;
         if (tris)
         {
            p++;
            break;
         }
         continue;
      }
      if (each == 2)
      {
         t->x[2] = t->x[1];
         t->y[2] = t->y[1];
      }
      area = (t->x[1] - t->x[0]) * (t->y[2] - t->y[0]) - (t->x[2] - t->x[0]) * (t->y[1] - t->y[0]);
      /* (a front face is counter-clockwise on a screen whose rows go down) */
      if (tris && (area == 0.0 || (cull == VKR_CULL_FRONT && area < 0.0) || (cull == VKR_CULL_BACK && area > 0.0)))
         continue;
      t->x0 = t->x1 = t->x[0];
      t->y0 = t->y1 = t->y[0];
      for (k = 1; k < 3; k++)
      {
         if (t->x[k] < t->x0) t->x0 = t->x[k];
         if (t->x[k] > t->x1) t->x1 = t->x[k];
         if (t->y[k] < t->y0) t->y0 = t->y[k];
         if (t->y[k] > t->y1) t->y1 = t->y[k];
      }
      if (tris)
      {
         for (i = 0; i < count; i++)
         {
            const d9_tri *o = &r->tris[i];
            if (o->x0 < t->x1 && t->x0 < o->x1 && o->y0 < t->y1 && t->y0 < o->y1 && !apart(o, t) && !apart(t, o))
               break;
         }
         if (i < count || count == D9_PART_TRIS - 1)
            break;
         count++;
      }
      if (t->x0 < x0) x0 = t->x0;
      if (t->y0 < y0) y0 = t->y0;
      if (t->x1 > x1) x1 = t->x1;
      if (t->y1 > y1) y1 = t->y1;
   }
   *part = r->area;
   if (!all)
   {
      /* (a pixel more all round: for the jitter, and a line's width) */
      if (x0 - 1.0 > part->left)   part->left   = x0 - 1.0 < part->right ? (LONG)(x0 - 1.0) : part->right;
      if (y0 - 1.0 > part->top)    part->top    = y0 - 1.0 < part->bottom ? (LONG)(y0 - 1.0) : part->bottom;
      if (x1 + 2.0 < part->right)  part->right  = x1 + 2.0 > part->left ? (LONG)(x1 + 2.0) : part->left;
      if (y1 + 2.0 < part->bottom) part->bottom = y1 + 2.0 > part->top ? (LONG)(y1 + 2.0) : part->top;
   }
   return p;
}

static void primitive(vkr_renderer *r, int topology, UINT vertices, int indexed, UINT first, UINT n)
{
   const UINT each = topology == VKR_TOPO_TRIANGLES ? 3 : 1;
   if (indexed)
      IDirect3DDevice9_DrawIndexedPrimitive(r->dev, topologies[topology], (INT)r->first_vertex, 0, vertices,
            (UINT)(r->ib_offset / sizeof(uint16_t)) + first * each, n);
   else
      IDirect3DDevice9_DrawPrimitive(r->dev, topologies[topology], r->first_vertex + first * each, n);
}

/* What draw_begin set up. In parts where the shader reads what it writes,
 * and where the images take a second draw: the colours of the triangles
 * that cover each other are then in their order too. */
static void draw_primitives(vkr_renderer *r, int topology, UINT stride, UINT vertices, int indexed, UINT n)
{
   const uint16_t *indices = indexed && r->iring.read ? (const uint16_t*)(r->iring.read + r->ib_offset) : NULL;
   UINT at = 0;

   if (!r->depth.copy && !r->depth.again)
   {
      primitive(r, topology, vertices, indexed, 0, n);
      return;
   }
   while (at < n)
   {
      RECT part;
      const UINT end = draw_part(r, topology, stride, indices, at, n, &part);
      if (part.left < part.right && part.top < part.bottom)
      {
         if (r->depth.copy)
            copy_depth_images(r, &part);
         primitive(r, topology, vertices, indexed, at, end - at);
         if (r->depth.again)
         {
            set_blend(r, 0, 0, 0);
            depth_state(r, 1);
            primitive(r, topology, vertices, indexed, at, end - at);
            if (end < n)
            {
               set_blend(r, 1, !r->no_rgb, !r->no_alpha);
               depth_state(r, 0);
            }
         }
      }
      at = end;
   }
}

void vkr_draw_tris(vkr_renderer *r, int topology, unsigned vertices, unsigned indices)
{
   const UINT n = primitives(topology, indices ? indices : vertices);
   if (n && draw_begin(r, 0, topology, indices != 0))
      draw_primitives(r, topology, sizeof(vkr_tri_vertex), vertices, indices != 0, n);
}

void vkr_draw_rects(vkr_renderer *r, int topology, unsigned vertices)
{
   const int t = topology == VKR_TOPO_STRIP ? VKR_TOPO_STRIP : VKR_TOPO_TRIANGLES;
   const UINT n = primitives(t, vertices);
   if (n && draw_begin(r, 1, t, 0))
      draw_primitives(r, t, sizeof(vkr_rect_vertex), vertices, 0, n);
}

/* Direct3D 9 lines are one pixel wide */
void vkr_draw_line(vkr_renderer *r, unsigned vertices, float width)
{
   (void)width;
   if (vertices > 1 && draw_begin(r, 0, VKR_TOPO_LINES, 0))
      draw_primitives(r, VKR_TOPO_LINES, sizeof(vkr_tri_vertex), vertices, 0, vertices / 2);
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
 * the top of its memory, giving the pixel shader @a, through @ps. The
 * target, its state and its units are set by the caller; what the draw
 * changes is set again by the next one. */
static void quad(vkr_renderer *r, unsigned tw, unsigned th, float x0, float y0, float x1, float y1,
      float z, const float *a, const d9_ps *ps)
{
   vkr_rect_vertex *v;
   size_t offset;
   unsigned k;
   float xs[4], ys[4];

   v = (vkr_rect_vertex*)ring_reserve(r, &r->vring, 4 * sizeof(vkr_rect_vertex), vertex_align(r, sizeof(vkr_rect_vertex)), &offset);
   if (!v || !ps->ps)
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
   scene(r);
   whole_target(r, tw, th);
   set_position(r, 1.f, 0.f, -1.f, 0.f, (float)tw, (float)th);
   if (r->two)
      set_screen(r, 0.f, 0.f, (float)tw, (float)th);
   set_shaders(r, r->quad_vs.of[SM3_DEPTH_AS_IS], ps->ps, r->decl_rect);
   set_constants(r, 0, &r->quad_vs.uses);
   if (ps->send)
      send_constants(r, ps->send);
   else
      set_constants(r, 1, &ps->uses);
   set_vertices(r, sizeof(vkr_rect_vertex), offset, 0);
   IDirect3DDevice9_DrawPrimitive(r->dev, D3DPT_TRIANGLESTRIP, r->first_vertex, 2);
}

static void quad_state(vkr_renderer *r, int rgb, int alpha, int depth_write)
{
   set_blend(r, 0, rgb, alpha);
   set_depth(r, depth_write, depth_write, VKR_CMP_ALWAYS);
   set_rs(r, D3DRS_CULLMODE, D3DCULL_NONE);
   set_rs(r, D3DRS_DEPTHBIAS, 0);
   set_rs(r, D3DRS_SLOPESCALEDEPTHBIAS, 0);
}

/* the depth image's own depth buffer, with the image */
static void image_filled(vkr_renderer *r, d9_image *i, float z)
{
   IDirect3DSurface9 *rt;
   i->untested = 1;
   if (!i->tested || !(rt = null_target(r, i->w, i->h, 1)))
      return;
   set_targets(r, rt, i->tested);
   whole_target(r, i->w, i->h);
   IDirect3DDevice9_Clear(r->dev, 0, NULL, D3DCLEAR_ZBUFFER, 0, z > 0.f ? (z < 1.f ? z : 1.f) : 0.f, 0);
   i->untested = 0;
}

/* The depth buffer that has what N64 depth image @i has: made at its
 * first use, and drawn from it where something else wrote the image */
static int tested_surface(vkr_renderer *r, d9_image *i)
{
   static const float whole[5] = { 0.f, 0.f, 1.f, 1.f, 1.f };
   IDirect3DSurface9 *rt;
   if (!i->tested)
   {
      if (FAILED(IDirect3DDevice9_CreateDepthStencilSurface(r->dev, i->w, i->h, D3DFMT_D24X8, D3DMULTISAMPLE_NONE, 0,
                  FALSE, &i->tested, NULL)))
      {
         i->tested = NULL;
         return 0;
      }
      i->untested = 1;
   }
   if (!i->untested)
      return 1;
   if (!(rt = null_target(r, i->w, i->h, 1)))
      return 0;
   set_targets(r, rt, i->tested);
   quad_state(r, 0, 0, 1);
   set_texture(r, 0, i, 0);
   quad(r, i->w, i->h, 0.f, 0.f, (float)i->w, (float)i->h, 0.f, whole, &r->quad_ps[DXQ_FS_DEPTH_COPY]);
   i->untested = 0;
   return 1;
}

void vkr_clear_color(vkr_renderer *r, float cr, float g, float b, float a)
{
   IDirect3DSurface9 *s = NULL;
   float c[4];
   frame_begin(r);
   c[0] = cr; c[1] = g; c[2] = b; c[3] = a;
   if (!r->draw_fbo)
      s = window_image(r, r->f) ? r->f->win_surf : NULL;
   else if (r->fbos[r->draw_fbo].color)
      s = r->images[r->fbos[r->draw_fbo].color].surf;
   if (r->draw_fbo && s)
   {
      clear_color_surface(r, &r->images[r->fbos[r->draw_fbo].color], color_dword(c));
      image_filled(r, &r->images[r->fbos[r->draw_fbo].color], cr);
   }
   else if (s)
      IDirect3DDevice9_ColorFill(r->dev, s, NULL, color_dword(c));
}

void vkr_clear_depth(vkr_renderer *r, float depth)
{
   frame_begin(r);
   if (r->draw_fbo && r->fbos[r->draw_fbo].depth)
      clear_depth_surface(r, &r->images[r->fbos[r->draw_fbo].depth], depth);
}

/* As glClear: inside the scissor while it is on, and only what the colour
 * mask writes: a rect where it is not the whole target or all of it */
void vkr_clear_masked(vkr_renderer *r, const float *rgba, int depth, float z)
{
   const d9_fbo *o;
   d9_image *c = NULL, *d = NULL;
   unsigned w, h;
   int x0 = 0, y0 = 0, x1, y1;

   frame_begin(r);
   if (!r->draw_fbo)
      return;
   o = &r->fbos[r->draw_fbo];
   if (rgba && !(r->no_rgb && r->no_alpha) && o->color && r->images[o->color].surf)
      c = &r->images[o->color];
   if (depth && o->depth && r->images[o->depth].surf)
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
      {
         clear_color_surface(r, c, color_dword(rgba));
         image_filled(r, c, rgba[0]);
      }
      if (d)
         clear_depth_surface(r, d, z);
      return;
   }
   {
      /* offscreen rows are GL's: the scissor's y is the row */
      IDirect3DSurface9 *rt = c ? c->surf : null_target(r, w, h, d->samples);
      float a[5];
      a[0] = c ? rgba[0] : 0.f;
      a[1] = c ? rgba[1] : 0.f;
      a[2] = c ? rgba[2] : 0.f;
      a[3] = c ? rgba[3] : 0.f;
      a[4] = 0.f;
      if (!rt)
         return;
      if (c)
      {
         c->untested = 1;
         c->unresolved = c->samples > 1;
         if (d && d->samples != c->samples)
            d = NULL;
      }
      set_targets(r, rt, d ? d->surf : NULL);
      quad_state(r, c && !r->no_rgb, c && !r->no_alpha, d != NULL);
      quad(r, w, h, (float)x0, (float)y0, (float)x1, (float)y1, z, a, &r->quad_ps[DXQ_FS_CLEAR]);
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

/* Multisampled depth buffer @src into depth texture @dst, of one size: no
 * call of the API's does it, but the vendors have theirs */
static int depth_resolve(vkr_renderer *r, d9_image *src, d9_image *dst)
{
   static const float none[5] = { 0.f, 0.f, 0.f, 0.f, 1.f };
   IDirect3DSurface9 *rt;
   if (src->w != dst->w || src->h != dst->h || !dst->tex)
      return 0;
   if (r->depth_resolve_by == D9_RESOLVE_NV)
   {
      d9_image *both[2];
      unsigned k;
      both[0] = src;
      both[1] = dst;
      for (k = 0; k < 2; k++)
         if (!both[k]->nv_known)
            both[k]->nv_known = r->nv.reg(nv_resource(both[k])) == 0;
      if (r->in_scene)
         IDirect3DDevice9_EndScene(r->dev);
      r->in_scene = 0;
      return r->nv.stretch(r->dev, nv_resource(src), NULL, nv_resource(dst), NULL, D3DTEXF_NONE) == 0;
   }
   if (r->depth_resolve_by != D9_RESOLVE_RESZ || !(rt = null_target(r, src->w, src->h, src->samples)))
      return 0;
   /* a draw of nothing, for the driver to have the texture and the depth
    * buffer; then the resolve, asked for by the value alone. The value is
    * another after it: one set already asks for nothing. */
   set_targets(r, rt, src->surf);
   quad_state(r, 0, 0, 0);
   set_texture(r, 0, dst, 0);
   quad(r, src->w, src->h, 0.f, 0.f, 1.f, 1.f, 0.f, none, &r->quad_ps[DXQ_FS_COPY]);
   set_rs(r, D3DRS_ZENABLE, D3DZB_TRUE);
   set_rs(r, D3DRS_ZWRITEENABLE, TRUE);
   set_rs(r, D3DRS_COLORWRITEENABLE, 0xfu);
   IDirect3DDevice9_SetRenderState(r->dev, D3DRS_POINTSIZE, D9_RESZ_CODE);
   IDirect3DDevice9_SetRenderState(r->dev, D3DRS_POINTSIZE, float_bits(1.f));
   return 1;
}

static int whole_of(const d9_image *i, int x0, int y0, int x1, int y1)
{
   return x0 == 0 && y0 == 0 && x1 == (int)i->w && y1 == (int)i->h;
}

int vkr_blit(vkr_renderer *r, unsigned read, unsigned draw,
      int sx0, int sy0, int sx1, int sy1, int dx0, int dy0, int dx1, int dy1,
      int color, int depth, int linear)
{
   d9_image *src, *dst;
   IDirect3DSurface9 *rt;
   int filled = 0;
   float a[5];

   frame_begin(r);
   a[4] = 1.f;
   if (color)
   {
      int cx0 = sx0, cy0 = sy0, cx1 = sx1, cy1 = sy1, x0 = dx0, y0 = dy0, x1 = dx1, y1 = dy1;
      unsigned tw, th;
      if (!read || !r->fbos[read].color)
         return 0;
      src = &r->images[r->fbos[read].color];
      if (!src->tex)
         return 0;
      blit_clip_axis(src->w, &cx0, &cx1, &x0, &x1);
      blit_clip_axis(src->h, &cy0, &cy1, &y0, &y1);
      if (draw == 0)
      {
         if (!window_image(r, r->f))
            return 0;
         rt = r->f->win_surf;
         tw = r->f->win_w;
         th = r->f->win_h;
         /* GL's window is bottom-up, this one is top-down */
         y0 = (int)th - y0;
         y1 = (int)th - y1;
      }
      else
      {
         if (!r->fbos[draw].color)
            return 0;
         dst = &r->images[r->fbos[draw].color];
         if (!(rt = dst->surf))
            return 0;
         dst->untested = 1;
         dst->unresolved = dst->samples > 1;
         tw = dst->w;
         th = dst->h;
         /* a whole one resolved: into the texture asked for, not by way of
          * the image's own */
         filled = src->unresolved && dst->samples == 1 && d3d_format(r, src->fmt) == d3d_format(r, dst->fmt)
            && src->w == dst->w && src->h == dst->h && whole_of(src, cx0, cy0, cx1, cy1)
            && whole_of(dst, x0, y0, x1, y1)
            && SUCCEEDED(IDirect3DDevice9_StretchRect(r->dev, src->surf, NULL, rt, NULL, D3DTEXF_NONE));
      }
      if (!filled)
      {
         image_resolve(r, src);
         set_targets(r, rt, NULL);
         quad_state(r, 1, 1, 0);
         set_texture(r, 0, src, linear ? 1 : 0);
         a[0] = (float)cx0 / (float)src->w;
         a[1] = (float)cy0 / (float)src->h;
         a[2] = (float)cx1 / (float)src->w;
         a[3] = (float)cy1 / (float)src->h;
         quad(r, tw, th, (float)x0, (float)y0, (float)x1, (float)y1, 0.f, a, &r->quad_ps[DXQ_FS_COPY]);
      }
   }

   if (depth)
   {
      if (!read || !draw || !r->fbos[read].depth || !r->fbos[draw].depth)
         return color;
      src = &r->images[r->fbos[read].depth];
      dst = &r->images[r->fbos[draw].depth];
      if (src->samples > 1 && dst->samples == 1)
         return depth_resolve(r, src, dst) || color;
      if (!r->fmt_depth)
      {
         /* no texture to draw it from: the whole of it, as it is */
         if (!src->surf || !dst->surf || src == dst || src->w != dst->w || src->h != dst->h
               || !whole_of(src, sx0, sy0, sx1, sy1) || !whole_of(dst, dx0, dy0, dx1, dy1))
            return color;
         if (r->in_scene)
            IDirect3DDevice9_EndScene(r->dev);
         r->in_scene = 0;
         return SUCCEEDED(IDirect3DDevice9_StretchRect(r->dev, src->surf, NULL, dst->surf, NULL, D3DTEXF_NONE)) || color;
      }
      if (!src->tex || !dst->surf || src == dst || !(rt = null_target(r, dst->w, dst->h, dst->samples)))
         return color;
      blit_clip_axis(src->w, &sx0, &sx1, &dx0, &dx1);
      blit_clip_axis(src->h, &sy0, &sy1, &dy0, &dy1);
      set_targets(r, rt, dst->surf);
      quad_state(r, 0, 0, 1);
      set_texture(r, 0, src, 0);
      a[0] = (float)sx0 / (float)src->w;
      a[1] = (float)sy0 / (float)src->h;
      a[2] = (float)sx1 / (float)src->w;
      a[3] = (float)sy1 / (float)src->h;
      quad(r, dst->w, dst->h, (float)dx0, (float)dy0, (float)dx1, (float)dy1, 0.f, a, &r->quad_ps[DXQ_FS_DEPTH_COPY]);
   }
   return 1;
}

/* ---- readback ---- */

vkr_readback *vkr_readback_new(vkr_renderer *r, size_t bytes)
{
   vkr_readback *rb = (vkr_readback*)calloc(1, sizeof(*rb));
   if (!rb)
      return NULL;
   rb->backend = VKR_BACKEND_D3D9;
   rb->data = (uint8_t*)malloc(bytes ? bytes : 1);
   frame_begin(r);
   if (!rb->data || FAILED(IDirect3DDevice9_CreateQuery(r->dev, D3DQUERYTYPE_EVENT, &rb->done)))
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
   if (!rb)
      return;
   if (r)
      frame_begin(r);
   if (r && rb->target && r->set_rt == rb->target)
      r->targets_known = 0;
   release(rb->target);
   release(rb->memory);
   release(rb->done);
   free(rb->data);
   free(rb);
}

/* The part asked for goes to a target of its own size, and that to system
 * memory: the device copies whole targets, and no depth buffer at all,
 * which is drawn to a target of floats */
void vkr_readback_tex(vkr_renderer *r, vkr_readback *rb, unsigned tex, int x, int y, unsigned w, unsigned hgt)
{
   const d9_image *i;
   D3DFORMAT format;
   RECT from, to;
   if (!rb || !tex || tex >= D9_MAX_IMAGES)
      return;
   i = &r->images[tex];
   if (!i->surf || i->samples > 1 || x < 0 || y < 0 || !w || !hgt || x + (int)w > i->w || y + (int)hgt > i->h)
      return;
   frame_begin(r);
   if (i->is_depth && (!i->tex || !r->float_targets))
   {
      /* a depth buffer nothing reads: as if nothing were in front */
      const float farthest = 1.f;
      size_t k;
      for (k = 0; k < (size_t)w * hgt && (k + 1) * 4 <= rb->bytes; k++)
         memcpy(rb->data + 4 * k, &farthest, 4);
      return;
   }
   format = i->is_depth || i->fmt == VKR_FMT_R32F ? D3DFMT_R32F : D3DFMT_A8R8G8B8;
   if (!rb->memory || rb->format != format || rb->room_w != w || rb->room_h != hgt)
   {
      if (rb->target && r->set_rt == rb->target)
         r->targets_known = 0;
      RELEASE(rb->target);
      RELEASE(rb->memory);
      if (FAILED(IDirect3DDevice9_CreateRenderTarget(r->dev, w, hgt, format, D3DMULTISAMPLE_NONE, 0, FALSE,
                  &rb->target, NULL))
            || FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(r->dev, w, hgt, format, D3DPOOL_SYSTEMMEM,
                  &rb->memory, NULL)))
      {
         RELEASE(rb->target);
         rb->memory = NULL;
         return;
      }
      rb->format = format;
      rb->room_w = w;
      rb->room_h = hgt;
   }
   if (i->is_depth || !r->stretches)
   {
      float a[5];
      a[0] = (float)x / (float)i->w;
      a[1] = (float)y / (float)i->h;
      a[2] = (float)(x + (int)w) / (float)i->w;
      a[3] = (float)(y + (int)hgt) / (float)i->h;
      a[4] = 1.f;
      set_targets(r, rb->target, NULL);
      quad_state(r, 1, 1, 0);
      set_texture(r, 0, i, 0);
      quad(r, w, hgt, 0.f, 0.f, (float)w, (float)hgt, 0.f, a, &r->quad_ps[DXQ_FS_COPY]);
   }
   else
   {
      from.left = x;
      from.top = y;
      from.right = x + (LONG)w;
      from.bottom = y + (LONG)hgt;
      to.left = to.top = 0;
      to.right = (LONG)w;
      to.bottom = (LONG)hgt;
      if (FAILED(IDirect3DDevice9_StretchRect(r->dev, i->surf, &from, rb->target, &to, D3DTEXF_NONE)))
         return;
   }
   if (FAILED(IDirect3DDevice9_GetRenderTargetData(r->dev, rb->target, rb->memory)))
      return;
   IDirect3DQuery9_Issue(rb->done, D3DISSUE_END);
   rb->fmt = i->fmt;
   rb->w = w;
   rb->h = hgt;
   rb->bpp = i->fmt == VKR_FMT_R8 ? 1 : 4;
   rb->pending = 1;
}

void vkr_readback_fbo(vkr_renderer *r, vkr_readback *rb, int x, int y, unsigned w, unsigned hgt, int depth)
{
   const d9_fbo *o = &r->fbos[r->read_fbo];
   vkr_readback_tex(r, rb, depth ? o->depth : o->color, x, y, w, hgt);
}

int vkr_readback_ready(vkr_renderer *r, vkr_readback *rb, int wait)
{
   D3DLOCKED_RECT l;
   unsigned row, i;
   size_t tight;
   if (!rb || !rb->pending)
      return 1;
   frame_begin(r);
   if (!wait && IDirect3DQuery9_GetData(rb->done, NULL, 0, D3DGETDATA_FLUSH) == S_FALSE)
      return 0;
   /* a real CPU reader: the lock waits for the copy */
   if (FAILED(IDirect3DSurface9_LockRect(rb->memory, &l, NULL, D3DLOCK_READONLY)))
      return 1;
   tight = (size_t)rb->w * rb->bpp;
   for (row = 0; row < rb->h && (size_t)(row + 1) * tight <= rb->bytes; row++)
   {
      const uint8_t *src = (const uint8_t*)l.pBits + (size_t)row * l.Pitch;
      uint8_t *dst = rb->data + row * tight;
      if (rb->fmt == VKR_FMT_DEPTH || rb->fmt == VKR_FMT_R32F)
         memcpy(dst, src, tight);
      else if (rb->fmt == VKR_FMT_R8)
         for (i = 0; i < rb->w; i++)
            dst[i] = src[4 * i + 2];
      else
         for (i = 0; i < rb->w; i++, src += 4, dst += 4)
         {
            dst[0] = src[2];
            dst[1] = src[1];
            dst[2] = src[0];
            dst[3] = src[3];
         }
   }
   IDirect3DSurface9_UnlockRect(rb->memory);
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
   int pooled = r->n_programs < D9_MAX_PROGRAMS;
   if (pooled)
      p = &r->programs[r->n_programs++];
   else
      p = (vkr_program*)malloc(sizeof(*p));
   if (!p)
      return NULL;
   memset(p, 0, sizeof(*p));
   p->r = r;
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
   p->client_vs = r->two && (desc->flags & VKR_CF_HWLIGHT) ? &r->lit_vs : &r->vs[VKR_VS_TRIANGLE];
   make_combiner(r, p);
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
   p->status = D9_PS_READY;
   return p;
}

static size_t common_multiple(size_t a, size_t b)
{
   size_t x = a, y = b;
   while (y)
   {
      const size_t t = x % y;
      x = y;
      y = t;
   }
   return x ? a / x * b : a;
}

vkr_program *vkr_client_new(vkr_renderer *r, const vkr_client_desc *desc)
{
   vkr_program *p;
   if (desc->layout.count > VKR_CLIENT_ATTRS)
      return NULL;
   p = program_new(r);
   if (!p)
      return NULL;
   frame_begin(r);
   p->is_client = 1;
   p->layout = desc->layout;
   p->fallback = desc->fallback;
   p->unit = desc->unit;
   p->known = desc->known;
   p->described = desc->described < D9_C_TEXTURE - D9_C_VALUES ? desc->described : D9_C_TEXTURE - D9_C_VALUES;
   p->unit_in = desc->unit_in;
   if (r->offset_first)
      r->whole = common_multiple(r->whole, desc->layout.stride);
   if (desc->fallback && !desc->vs)
   {
      p->client_vs = desc->fallback->client_vs;
      p->client_decl = desc->fallback->client_decl;
   }
   else
   {
      D3DVERTEXELEMENT9 e[VKR_CLIENT_ATTRS + 1];
      unsigned k, bgra = 0;
      p->owns_vs = 1;
      p->client_vs = (d9_vs*)calloc(1, sizeof(d9_vs));
      for (k = 0; k < desc->layout.count; k++)
         if (desc->layout.attrs[k].format == 37 && desc->layout.attrs[k].location < 16)
            bgra |= 1u << desc->layout.attrs[k].location;
      if (p->client_vs && !make_vs(r, p->client_vs, desc->vs, desc->vs_words, 0, bgra))
      {
         free(p->client_vs);
         p->client_vs = NULL;
      }
      for (k = 0; k < desc->layout.count; k++)
      {
         const int type = r->bytes_bgra && desc->layout.attrs[k].format == 37 ? D3DDECLTYPE_D3DCOLOR
            : attr_type(desc->layout.attrs[k].format);
         if (type < 0)
            break;
         element(&e[k], desc->layout.attrs[k].location, (unsigned)type, desc->layout.attrs[k].offset);
      }
      if (p->client_vs && k == desc->layout.count)
         p->client_decl = make_decl(r, e, k);
   }
   if (!p->client_vs || !p->client_decl || (!desc->fs && !desc->write_fs))
   {
      vkr_program_delete(r, p);
      return NULL;
   }
   if (desc->fs)
      /* refused: one that draws any combiner, by an index */
      p->status = make_ps(r, &p->own, desc->fs, desc->fs_words, p->client_vs->linear) ? D9_PS_READY : D9_PS_ANY;
   else
      memcpy(p->client_key, desc->key, sizeof(p->client_key));
   p->write_fs = desc->write_fs;
   return p;
}

/* A program's shader does not depend on the state, and is made now */
int vkr_client_prewarm_ahead(vkr_renderer *r, vkr_program *p)
{
   if (p->status == D9_PS_EMPTY)
      make_client(r, p);
   return 1;
}

void vkr_client_prewarm(vkr_renderer *r, vkr_program *p) { vkr_client_prewarm_ahead(r, p); }
void vkr_client_prewarm_wait(vkr_renderer *r) { (void)r; }
void vkr_client_prewarm_ahead_wait_for_test(vkr_renderer *r) { (void)r; }

void vkr_client_push(vkr_renderer *r, vkr_program *p, const int ops[16], int flags, const float special[4])
{
   (void)r;
   memcpy(p->desc.ops, ops, sizeof(p->desc.ops));
   p->desc.flags = flags;
   memcpy(p->special, special, sizeof(p->special));
}

static void program_release(vkr_program *p)
{
   d9_state *s;
   if (!p->is_special)
      ps_release(p->r, &p->own);
   for (s = p->states; s; s = s->next)
   {
      ps_release(p->r, &s->own);
      s->of = NULL;
   }
   p->states = p->state = NULL;
   if (p->owns_vs)
   {
      if (p->client_vs)
         release_vs(p->client_vs);
      free(p->client_vs);
      p->client_vs = NULL;
      RELEASE(p->client_decl);
      p->owns_vs = 0;
   }
}

void vkr_program_delete(vkr_renderer *r, vkr_program *p)
{
   unsigned i;
   if (!p)
      return;
   frame_begin(r);
   if (r->current == p)
      r->current = NULL;
   r->want_of = NULL;
   /* (a shader the device has set stays until another is) */
   r->set_vs = NULL;
   r->set_ps = NULL;
   r->set_decl = NULL;
   for (i = 0; i < r->n_variants;)
      if (r->variants[i].of == p)
      {
         ps_release(r, &r->variants[i].own);
         r->variants[i] = r->variants[--r->n_variants];
      }
      else
         i++;
   program_release(p);
   if (!p->in_pool)
      free(p);
}

void vkr_use(vkr_renderer *r, vkr_program *p) { r->current = p; }

void vkr_values_raw(vkr_renderer *r, vkr_program *p, const void *v, size_t bytes)
{
   if (bytes > sizeof(CombinerValues) || (p->last_bytes == bytes && !memcmp(&p->last, v, bytes)))
      return;
   memcpy(&p->last, v, bytes);
   p->last_bytes = bytes;
   p->version = ++r->versions;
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
   d9_frame *f;
   frame_begin(r);
   f = r->f;
   if (window_image(r, f))
   {
      r->d3d->set_texture(r->d3d->handle, f->win);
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

static unsigned make_dummy(vkr_renderer *r, int fmt)
{
   unsigned h = vkr_texture_new(r);
   vkr_texture_init(r, h, fmt, 1, 1, 1, 0, 1, NULL, 0);
   return h;
}

/* The device's formats: 0 where one the renderer cannot do without is
 * not there */
static int check_formats(vkr_renderer *r, const D3DCAPS9 *caps)
{
   static const struct { D3DFORMAT f; DWORD usage; } needed[] = {
      { D3DFMT_A8R8G8B8, D3DUSAGE_RENDERTARGET }, { D3DFMT_A4R4G4B4, 0 }, { D3DFMT_A1R5G5B5, 0 },
      { D3DFMT_R5G6B5, 0 }, { D3DFMT_R32F, 0 },
      /* (what a device of shader model 2 may be without) */
      { D3DFMT_R32F, D3DUSAGE_RENDERTARGET }, { D9_FOURCC_INTZ, D3DUSAGE_DEPTHSTENCIL }
   };
   static const D3DFORMAT depths[3] = { D9_FOURCC_INTZ, D9_FOURCC_DF24, D9_FOURCC_DF16 };
   const unsigned n = sizeof(needed) / sizeof(needed[0]) - (r->two ? 2 : 0);
   D3DDEVICE_CREATION_PARAMETERS cp;
   D3DDISPLAYMODE mode;
   IDirect3D9 *d3d = NULL;
   unsigned i;
   int ok = 0;

   if (FAILED(IDirect3DDevice9_GetDirect3D(r->dev, &d3d)))
      return 0;
   if (SUCCEEDED(IDirect3DDevice9_GetCreationParameters(r->dev, &cp))
         && SUCCEEDED(IDirect3D9_GetAdapterDisplayMode(d3d, cp.AdapterOrdinal, &mode)))
   {
      r->fmt_depth     = D9_FOURCC_INTZ;
      r->float_targets = 1;
      if (r->two)
      {
         for (i = 0; i < 3 && FAILED(IDirect3D9_CheckDeviceFormat(d3d, cp.AdapterOrdinal, cp.DeviceType, mode.Format,
                     D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_TEXTURE, depths[i])); i++)
            ;
         r->fmt_depth     = i < 3 ? depths[i] : (D3DFORMAT)0;
         r->float_targets = SUCCEEDED(IDirect3D9_CheckDeviceFormat(d3d, cp.AdapterOrdinal, cp.DeviceType, mode.Format,
                  D3DUSAGE_RENDERTARGET, D3DRTYPE_TEXTURE, D3DFMT_R32F));
      }
      for (ok = 1, i = 0; i < n; i++)
         if (FAILED(IDirect3D9_CheckDeviceFormat(d3d, cp.AdapterOrdinal, cp.DeviceType, mode.Format,
                     needed[i].usage, D3DRTYPE_TEXTURE, needed[i].f)))
            ok = 0;
      r->fmt_uint = SUCCEEDED(IDirect3D9_CheckDeviceFormat(d3d, cp.AdapterOrdinal, cp.DeviceType, mode.Format,
               0, D3DRTYPE_TEXTURE, D3DFMT_L16)) ? D3DFMT_L16 : D3DFMT_G16R16;
      if (r->two && r->fmt_uint == D3DFMT_G16R16 && FAILED(IDirect3D9_CheckDeviceFormat(d3d, cp.AdapterOrdinal,
                  cp.DeviceType, mode.Format, 0, D3DRTYPE_TEXTURE, D3DFMT_G16R16)))
         r->fmt_uint = D3DFMT_R32F;
      r->blends_depth = SUCCEEDED(IDirect3D9_CheckDeviceFormat(d3d, cp.AdapterOrdinal, cp.DeviceType, mode.Format,
               D3DUSAGE_RENDERTARGET | D3DUSAGE_QUERY_POSTPIXELSHADER_BLENDING, D3DRTYPE_TEXTURE, D3DFMT_R32F))
         && (caps->PrimitiveMiscCaps & D3DPMISCCAPS_MRTPOSTPIXELSHADERBLENDING);
   }
   release(d3d);
   return ok;
}

/* the most samples, up to @want, that colour and depth can both have */
static unsigned most_samples(vkr_renderer *r, unsigned want)
{
   D3DDEVICE_CREATION_PARAMETERS cp;
   IDirect3D9 *d3d = NULL;
   unsigned n = 1, s;
   if (FAILED(IDirect3DDevice9_GetDirect3D(r->dev, &d3d)))
      return 1;
   if (SUCCEEDED(IDirect3DDevice9_GetCreationParameters(r->dev, &cp)))
      for (s = 2; s <= want && s <= 16; s *= 2)
         if (SUCCEEDED(IDirect3D9_CheckDeviceMultiSampleType(d3d, cp.AdapterOrdinal, cp.DeviceType, D3DFMT_A8R8G8B8,
                     TRUE, sample_type(s), NULL))
               && SUCCEEDED(IDirect3D9_CheckDeviceMultiSampleType(d3d, cp.AdapterOrdinal, cp.DeviceType, D3DFMT_D24X8,
                     TRUE, sample_type(s), NULL)))
            n = s;
   release(d3d);
   return n;
}

static int nv_open(d9_nv *nv)
{
   d9_nv_query_t query;
   d9_nv_plain_t init;
#ifdef _WIN64
   nv->lib = LoadLibraryA("nvapi64.dll");
#else
   nv->lib = LoadLibraryA("nvapi.dll");
#endif
   if (!nv->lib || !(query = (d9_nv_query_t)GetProcAddress(nv->lib, "nvapi_QueryInterface")))
      return 0;
   init        = (d9_nv_plain_t)query(D9_NV_INITIALIZE);
   nv->reg     = (d9_nv_resource_t)query(D9_NV_REGISTER);
   nv->unreg   = (d9_nv_resource_t)query(D9_NV_UNREGISTER);
   nv->stretch = (d9_nv_stretch_t)query(D9_NV_STRETCH_RECT);
   if (!init || !nv->reg || !nv->unreg || !nv->stretch || init() != 0)
      return 0;
   nv->unload  = (d9_nv_plain_t)query(D9_NV_UNLOAD);
   return 1;
}

/* once no image is left that it knows of */
static void nv_close(d9_nv *nv)
{
   if (nv->unload)
      nv->unload();
   if (nv->lib)
      FreeLibrary(nv->lib);
   memset(nv, 0, sizeof(*nv));
}

/* Whether a depth buffer of the samples configured is resolved: the two
 * halves of one, one cleared and one drawn, read back. Twice: there are
 * drivers that did it once. */
static int depth_resolves(vkr_renderer *r)
{
   static const float depths[2][2] = { { 0.75f, 0.25f }, { 0.5f, 1.f } };
   const unsigned ms = vkr_texture_new(r), one = vkr_texture_new(r);
   const unsigned from = vkr_fbo_new(r), to = vkr_fbo_new(r);
   vkr_readback *rb = vkr_readback_new(r, 16 * 16 * sizeof(float));
   const int scissor = r->enable[VKR_CAP_SCISSOR];
   int saved[4], k, ok = 0;

   memcpy(saved, r->sc, sizeof(saved));
   vkr_texture_init(r, ms, VKR_FMT_DEPTH, 2, 16, 16, 0, 1, NULL, 0);
   vkr_texture_init(r, one, VKR_FMT_DEPTH, 1, 16, 16, 0, 1, NULL, 0);
   if (rb && r->images[ms].surf && r->images[one].surf)
   {
      vkr_fbo_depth(r, from, ms);
      vkr_fbo_depth(r, to, one);
      r->draw_fbo = from;
      r->sc[0] = r->sc[1] = 0;
      r->sc[2] = 8;
      r->sc[3] = 16;
      for (k = 0, ok = 1; k < 2 && ok; k++)
      {
         const float *got;
         r->enable[VKR_CAP_SCISSOR] = 0;
         vkr_clear_depth(r, depths[k][0]);
         r->enable[VKR_CAP_SCISSOR] = 1;
         vkr_clear_masked(r, NULL, 1, depths[k][1]);
         ok = vkr_blit(r, from, to, 0, 0, 16, 16, 0, 0, 16, 16, 0, 1, 0);
         memset(rb->data, 0, rb->bytes);
         vkr_readback_tex(r, rb, one, 0, 0, 16, 16);
         vkr_readback_ready(r, rb, 1);
         got = (const float*)(const void*)rb->data;
         ok = ok && got[8 * 16 + 4] > depths[k][1] - 0.001f && got[8 * 16 + 4] < depths[k][1] + 0.001f
            && got[8 * 16 + 12] > depths[k][0] - 0.001f && got[8 * 16 + 12] < depths[k][0] + 0.001f;
      }
   }
   r->draw_fbo = 0;
   r->enable[VKR_CAP_SCISSOR] = scissor;
   memcpy(r->sc, saved, sizeof(saved));
   vkr_readback_delete(r, rb);
   vkr_fbo_delete(r, from);
   vkr_fbo_delete(r, to);
   vkr_texture_delete(r, ms);
   vkr_texture_delete(r, one);
   return ok;
}

/* The way depth is resolved here; with none, no multisampling */
static void find_depth_resolve(vkr_renderer *r)
{
   r->depth_resolve_by = D9_RESOLVE_RESZ;
   if (depth_resolves(r))
      return;
   r->depth_resolve_by = D9_RESOLVE_NV;
   if (nv_open(&r->nv) && depth_resolves(r))
      return;
   r->depth_resolve_by = D9_RESOLVE_NONE;
   r->caps.max_samples = 1;
   r->cfg.msaa = 0;
}

/* what a device of shader model 2 must have all the same: NULL, all of it */
static const char *two_lacks(const D3DCAPS9 *caps)
{
   if (caps->PixelShaderVersion < D3DPS_VERSION(2, 0) || caps->VertexShaderVersion < D3DVS_VERSION(2, 0))
      return "shader model 2";
   if (!(caps->RasterCaps & D3DPRASTERCAPS_SCISSORTEST))
      return "a scissor";
   /* (frame buffers and the window are of any size, and never repeated) */
   if ((caps->TextureCaps & D3DPTEXTURECAPS_POW2) && !(caps->TextureCaps & D3DPTEXTURECAPS_NONPOW2CONDITIONAL))
      return "textures of any size";
   if (caps->TextureCaps & D3DPTEXTURECAPS_SQUAREONLY)
      return "textures that are not square";
   return NULL;
}

/* Shader model 2: what the device has of it, and room for the shaders */
static int two_init(vkr_renderer *r, const D3DCAPS9 *caps)
{
   unsigned i;
   /* (2.0 says nothing of the rest) */
   if (caps->PixelShaderVersion > D3DPS_VERSION(2, 0) || caps->PS20Caps.NumInstructionSlots > 96)
      dx9_two_for(&r->tiers, caps->PS20Caps.Caps, (unsigned)caps->PS20Caps.NumTemps,
            (unsigned)caps->PS20Caps.NumInstructionSlots);
   else
      dx9_two_for(&r->tiers, 0, 12, 96);
   memset(&r->two_vs, 0, sizeof(r->two_vs));
   r->two_vs.temps    = 12;
   r->two_vs.slots    = 256;
   r->two_vs.order    = 0xff;
   r->two_vs.swizzles = 1;
   r->two_vs.screen   = D9_C_SCREEN;
   r->offset_first = !(caps->DevCaps2 & D3DDEVCAPS2_STREAMOFFSET);
   r->stretches    = (caps->DevCaps2 & D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES) != 0;
   r->odd_plain    = (caps->TextureCaps & D3DPTEXTURECAPS_NONPOW2CONDITIONAL) != 0
      && (caps->TextureCaps & D3DPTEXTURECAPS_POW2) != 0;
   r->bytes_bgra   = !(caps->DeclTypes & D3DDTCAPS_UBYTE4N);
   r->whole        = common_multiple(sizeof(vkr_tri_vertex), sizeof(vkr_rect_vertex));
   r->states   = (d9_state*)calloc(D9_MAX_STATES, sizeof(d9_state));
   r->sends    = (d9_send*)calloc(D9_MAX_SENDS, sizeof(d9_send));
   r->send_ops = (sm3_host_op*)malloc(D9_MAX_SENDS * D9_STATE_OPS * sizeof(sm3_host_op));
   if (!r->states || !r->sends || !r->send_ops)
      return 0;
   for (i = D9_MAX_SENDS; i-- > 0; )
   {
      r->sends[i].op   = r->send_ops + i * D9_STATE_OPS;
      r->sends[i].room = D9_STATE_OPS;
      r->sends[i].next = r->send_free;
      r->send_free     = &r->sends[i];
   }
   return 1;
}

vkr_renderer *vkr_create_d3d9(const struct retro_hw_render_interface_d3d9 *d3d, const vkr_shader_config *cfg)
{
   vkr_renderer *r;
   const char *why = NULL;
   D3DCAPS9 caps;
   unsigned i;
   int k;

   if (!d3d || !d3d->device || D9_REGS > D9_MAX_REGS)
      return NULL;
   r = (vkr_renderer*)calloc(1, sizeof(*r));
   if (!r)
      return NULL;
   r->backend = VKR_BACKEND_D3D9;
   r->d3d = d3d;
   r->dev = d3d->device;
   r->window_wait = 1;
   r->n_frames = 1;
   for (i = 0; i < D9_MAX_FRAMES; i++)
      if (d3d->get_sync_index_mask(d3d->handle) & (1u << i))
         r->n_frames = i + 1;
   /* the renderer's from here: the device answers nobody else meanwhile */
   frame_begin(r);
   if (FAILED(IDirect3DDevice9_GetDeviceCaps(r->dev, &caps)))
      goto fail;
   r->stretches = 1;
   r->two = caps.PixelShaderVersion < D3DPS_VERSION(3, 0) || caps.VertexShaderVersion < D3DVS_VERSION(3, 0);
   if ((r->two ? (why = two_lacks(&caps)) != NULL : !(caps.DevCaps2 & D3DDEVCAPS2_STREAMOFFSET))
         || !check_formats(r, &caps))
   {
      if (log_cb)
         log_cb(RETRO_LOG_ERROR, "The renderer cannot draw on this Direct3D 9 device (vertex shaders %u.%u, pixel shaders"
               " %u.%u): it lacks %s\n", (unsigned)(caps.VertexShaderVersion >> 8) & 255u,
               (unsigned)caps.VertexShaderVersion & 255u, (unsigned)(caps.PixelShaderVersion >> 8) & 255u,
               (unsigned)caps.PixelShaderVersion & 255u, why ? why : r->two || (caps.DevCaps2 & D3DDEVCAPS2_STREAMOFFSET)
               ? "a texture format" : "vertex buffers set at an offset");
      goto fail;
   }
   if (r->two && !two_init(r, &caps))
      goto fail;
   r->max_slots = caps.MaxPixelShader30InstructionSlots < 512 ? 512 : caps.MaxPixelShader30InstructionSlots;

   r->cfg = *cfg;
   r->cfg.writers = 0;
   r->cfg.interlock = 0;
   r->cfg.ms_resolved = 1;
   /* its two images as targets beside the colour's, and written or not */
   r->cfg.depth_targets = 1;
   if (r->two || caps.NumSimultaneousRTs < 3 || !(caps.PrimitiveMiscCaps & D3DPMISCCAPS_INDEPENDENTWRITEMASKS))
      r->cfg.n64_depth_compare = 0;
   r->caps.n64_depth_compare = r->cfg.n64_depth_compare;
   r->caps.max_texture_size = (int)(caps.MaxTextureWidth < caps.MaxTextureHeight ? caps.MaxTextureWidth
         : caps.MaxTextureHeight);
   r->caps.max_anisotropy = caps.MaxAnisotropy ? (float)caps.MaxAnisotropy : 1.f;
   r->caps.max_line_width = 0.f; /* (every line a quad: they are one pixel wide) */
   r->caps.max_samples = r->cfg.n64_depth_compare ? 1 : (int)most_samples(r, 16);
   r->cfg.msaa = r->caps.max_samples > 1 && cfg->msaa > 1 ? (int)most_samples(r, (unsigned)cfg->msaa) : 0;
   if (r->cfg.msaa <= 1)
      r->cfg.msaa = 0;
   r->caps.memory_budget = IDirect3DDevice9_GetAvailableTextureMem(r->dev);

   memset(r->opts.sampler, DX_NONE, sizeof(r->opts.sampler));
   for (k = VKR_BIND_TEX0; k < VKR_BIND_COUNT; k++)
      r->opts.sampler[k] = (uint8_t)(k - VKR_BIND_TEX0);
   if (r->two)
   {
      r->opts.sampler[VKR_BIND_LEVEL]       = D9_UNITS;
      r->opts.sampler[VKR_BIND_LEVEL_WHOLE] = D9_UNITS + 1;
   }
   r->opts.c_push     = D9_C_PUSH;
   r->opts.c_values   = D9_C_VALUES;
   r->opts.c_texture  = D9_C_TEXTURE;
   r->opts.c_position = D9_C_POSITION;
   r->opts.c_free     = D9_REGS;

   r->images = (d9_image*)calloc(D9_MAX_IMAGES, sizeof(d9_image));
   r->image_free = (uint32_t*)malloc(D9_MAX_IMAGES * sizeof(uint32_t));
   r->fbos = (d9_fbo*)calloc(D9_MAX_FBOS, sizeof(d9_fbo));
   r->fbo_free = (uint32_t*)malloc(D9_MAX_FBOS * sizeof(uint32_t));
   r->stock = (d9_image*)calloc(D9_MAX_STOCK, sizeof(d9_image));
   r->programs = (vkr_program*)calloc(D9_MAX_PROGRAMS, sizeof(vkr_program));
   r->variants = (d9_variant*)calloc(D9_MAX_VARIANTS, sizeof(d9_variant));
   r->lend = (uint8_t*)malloc(D9_LEND_BYTES);
   r->keep = (uint8_t*)malloc(D9_KEEP_BYTES);
   r->scratch = malloc(sm3_scratch_size());
   if (!r->images || !r->image_free || !r->fbos || !r->fbo_free || !r->stock || !r->programs || !r->variants
         || !r->lend || !r->keep || !r->scratch || !spv_init(&r->spv))
      goto fail;
   for (i = D9_MAX_IMAGES - 1; i > 0; i--)
      r->image_free[r->n_image_free++] = i;
   for (i = D9_MAX_FBOS - 1; i > 0; i--)
      r->fbo_free[r->n_fbo_free++] = i;

   /* GL's defaults, which the plugins rely on until they set their own */
   r->sc[2] = r->sc[3] = 32767;
   r->vp[2] = r->vp[3] = 1.f;
   r->depth_write_on = 1;

   r->vring.bytes = D9_VB_BYTES;
   r->iring.bytes = D9_IB_BYTES;
   /* tools/ci: rings small enough to go round many times in a short test */
   if (getenv("GLIDEN64_RING_BYTES"))
   {
      size_t want = (size_t)strtoul(getenv("GLIDEN64_RING_BYTES"), NULL, 0) & ~(size_t)255;
      if (want >= 64u * 1024 && want < r->iring.bytes)
         r->vring.bytes = r->iring.bytes = want;
   }
   r->vring.pending = r->iring.pending = D9_NONE_PENDING;
   if (r->cfg.n64_depth_compare)
   {
      /* (the device's memory is slow to read) */
      r->vring.read = (uint8_t*)malloc(r->vring.bytes);
      r->iring.read = (uint8_t*)malloc(r->iring.bytes);
      r->tris = (d9_tri*)malloc(D9_PART_TRIS * sizeof(d9_tri));
      if (!r->vring.read || !r->iring.read || !r->tris)
         goto fail;
   }
   if (FAILED(IDirect3DDevice9_CreateVertexBuffer(r->dev, (UINT)r->vring.bytes, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, 0,
               D3DPOOL_DEFAULT, &r->vring.vb, NULL))
         || FAILED(IDirect3DDevice9_CreateIndexBuffer(r->dev, (UINT)r->iring.bytes, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY,
               D3DFMT_INDEX16, D3DPOOL_DEFAULT, &r->iring.ib, NULL)))
      goto fail;
   {
      static const D3DFORMAT texels[6] = { D3DFMT_A8R8G8B8, D3DFMT_A4R4G4B4, D3DFMT_A1R5G5B5, D3DFMT_R5G6B5,
         D3DFMT_A8L8, D3DFMT_L8 };
      for (i = 0; i < 6; i++)
         if (!pages_of(r, texels[i]) && i < 4)
            goto fail;
   }
   if (!create_shaders(r) || (r->two && !create_level(r)))
      goto fail;
   r->dummy_color = make_dummy(r, VKR_FMT_RGBA8);
   r->dummy_uint  = make_dummy(r, VKR_FMT_R16UI);
   r->dummy_depth = make_dummy(r, VKR_FMT_R32F);
   if (r->cfg.msaa)
      find_depth_resolve(r);
   if (r->cfg.n64_depth_compare)
   {
      r->depth_copy[0] = make_dummy(r, VKR_FMT_R32F);
      r->depth_copy[1] = make_dummy(r, VKR_FMT_R32F);
   }
   end_turn(r);
   d9_current = r;
   return r;

fail:
   if (log_cb)
      log_cb(RETRO_LOG_ERROR, "The renderer did not start on this Direct3D 9 device: there will be no picture\n");
   vkr_destroy(r);
   return NULL;
}

void vkr_destroy(vkr_renderer *r)
{
   IDirect3DSurface9 *back = NULL;
   unsigned i, k;
   if (!r)
      return;
   if (d9_current == r)
      d9_current = NULL;
   /* nothing of the renderer's stays set in the frontend's device, which
    * cannot be reset while it does, nor handed over; no frame is waited for */
   r->window_wait = 0;
   if (!r->f)
      r->f = &r->frames[0];
   frame_begin(r);
   unmap_ring(&r->vring);
   unmap_ring(&r->iring);
   for (i = 0; i < 16; i++)
      IDirect3DDevice9_SetTexture(r->dev, i, NULL);
   IDirect3DDevice9_SetVertexShader(r->dev, NULL);
   IDirect3DDevice9_SetPixelShader(r->dev, NULL);
   IDirect3DDevice9_SetVertexDeclaration(r->dev, NULL);
   IDirect3DDevice9_SetStreamSource(r->dev, 0, NULL, 0, 0);
   IDirect3DDevice9_SetIndices(r->dev, NULL);
   IDirect3DDevice9_SetDepthStencilSurface(r->dev, NULL);
   if (SUCCEEDED(IDirect3DDevice9_GetBackBuffer(r->dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &back)))
      IDirect3DDevice9_SetRenderTarget(r->dev, 0, back);
   release(back);
   r->d3d->set_texture(r->d3d->handle, NULL);

   for (i = 0; i < r->n_variants; i++)
      ps_release(r, &r->variants[i].own);
   for (i = 0; r->programs && i < r->n_programs; i++)
      program_release(&r->programs[i]);
   for (i = 0; r->images && i < D9_MAX_IMAGES; i++)
      image_release(r, &r->images[i]);
   for (i = 0; r->stock && i < r->n_stock; i++)
      image_release(r, &r->stock[i]);
   nv_close(&r->nv);
   for (i = 0; i < D9_MAX_FRAMES; i++)
   {
      release(r->frames[i].win_surf);
      release(r->frames[i].win);
   }
   for (i = 0; i < D9_MAX_NULLS; i++)
      release(r->nulls[i].surf);
   for (i = 0; i < r->n_pages; i++)
      for (k = 0; k < D9_PAGES; k++)
         release(r->pages[i].page[k]);
   for (i = 0; i < VKR_VS_COUNT; i++)
      release_vs(&r->vs[i]);
   for (i = 0; i < VKR_FS_COUNT; i++)
      ps_release(r, &r->special_ps[i]);
   for (i = 0; i < DXQ_COUNT; i++)
      ps_release(r, &r->quad_ps[i]);
   release_vs(&r->quad_vs);
   release_vs(&r->lit_vs);
   release(r->level);
   release(r->decl_tri);
   release(r->decl_rect);
   release(r->vring.vb);
   release(r->iring.ib);
   end_turn(r);
   spv_free(&r->spv);
   dx_blob_free(&r->blob);
   free(r->scratch);
   free(r->images);
   free(r->image_free);
   free(r->fbos);
   free(r->fbo_free);
   free(r->stock);
   free(r->programs);
   free(r->variants);
   free(r->lend);
   free(r->keep);
   free(r->vring.read);
   free(r->iring.read);
   free(r->tris);
   while (r->send_free)
   {
      d9_send *s = r->send_free;
      r->send_free = s->next;
      if (s->room > D9_STATE_OPS)
         free(s->op);
      if (s < r->sends || s >= r->sends + D9_MAX_SENDS)
         free(s);
   }
   free(r->sends);
   free(r->send_ops);
   free(r->states);
   free(r);
}

/* Direct3D 9 has no pipeline cache to hand back: the driver keeps its own */
void *vkr_destroy_taking_cache(vkr_renderer *r, size_t *size, int *changed)
{
   *size = 0;
   *changed = 0;
   vkr_destroy(r);
   return NULL;
}

#endif
