/* glN64 on Vulkan (gln64Vk.h). C89. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "../../libretro/system_folder.h"

#include "gln64Vk.h"
#include "../../Graphics/image_target.h"

int gln64_vulkan = 0;

static void gl_target(GLuint tex, GLsizei w, GLsizei h, unsigned made[2])
{
   image_target_gl(tex, w, h, made);
}

static void gl_target_delete(unsigned made[2])
{
   image_target_gl_delete(made);
}

static void gl_blend_func(GLenum src, GLenum dst)
{
   GLenum src_alpha, dst_alpha;
   image_target_alpha(src, dst, &src_alpha, &dst_alpha);
   glBlendFuncSeparate(src, dst, src_alpha, dst_alpha);
}

/* glsm's, until glN64 starts on Vulkan */
#define GLSM_CALLS { \
   rglEnable, rglDisable, rglDepthMask, rglDepthFunc, rglDepthRange, rglPolygonOffset, \
   rglClearColor, rglClear, rglCullFace, rglScissor, gl_blend_func, rglBlendColor, rglViewport, rglLineWidth, \
   rglActiveTexture, rglBindTexture, rglTexParameteri, rglTexImage2D, rglGenTextures, \
   rglDeleteTextures, rglPixelStorei, rglUniform1i, rglUniform1f, rglUniform2f, rglUniform4fv, \
   rglEnableVertexAttribArray, rglDisableVertexAttribArray, rglVertexAttribPointer, \
   rglVertexAttrib4f, rglVertexAttrib4fv, rglDrawArrays, rglDrawElements, \
   gl_target, gl_target_delete }

GLN64_HIDDEN gln64_gl_calls gln64_gl = GLSM_CALLS;

#ifdef HAVE_GLIDEN64

#include "vk_device.h"
#include "vk_renderer.h"
#include "../../Graphics/image_target.h"
#include "gln64VkShaders.h"
#include "Config.h"
#include "ShaderCombiner.h"
#include "N64.h"
#include "../../mupen64plus-video-glide64/src/Glitch64/glitch64_vk_cache.h"

#include <file/file_path.h>
#include <retro_miscellaneous.h>

/* (GLES 2 has none: gln64 sets it on this renderer all the same) */
#ifndef GL_TEXTURE_MAX_LEVEL
#define GL_TEXTURE_MAX_LEVEL 0x813D
#endif

const char *retro_get_system_directory(void);

/* glsm's, given back as glN64 closes on Vulkan */
static const gln64_gl_calls gl_calls = GLSM_CALLS;

/* One file every game shares (glitch64_vk_cache.h's form): the combiners
 * met, each with the blend functions it drew with and the games that drew
 * with it, then the driver's pipeline cache, lent to the renderer at load.
 * Written only where they changed: a session that met nothing new writes
 * nothing. */
#define VK_CACHE_NAME    "gln64-vulkan.cache"
#define VK_CACHE_VERSION 1u
#define VK_GAME_PREFIX   "gln64-vulkan_"
/* a record: the key, the blend functions, the games */
#define VK_RECORD_WORDS  (GLN64_VK_KEY + 2)
/* combiners with a program of their own: a table of fixed size, made at
 * load; past it the shared program draws for the rest */
#define VK_OWN       1024
#define VK_OWN_SLOTS 2048

/* a combiner's own program */
typedef struct vk_own
{
   int key[GLN64_VK_KEY];
   vkr_program *p;
   /* the blend functions it drew with (vk_blends' places) */
   uint32_t blends;
   /* the games that drew with it (g64vk_cache_game_bit) */
   uint32_t games;
   /* its record among those kept, plus one; 0 where none */
   unsigned at;
} vk_own;

/* GL's names for textures: the renderer's handle each has, made at its
 * first level 0 */
#define VK_NAMES  8192
/* images of textures deleted, kept to take the next of their shape */
#define VK_SPARE  256
#define VK_UNITS  2
#define VK_ATTRS  4

/* the vertex as gln64VkShaders.h reads it */
typedef struct vk_vertex
{
   float pos[4];
   float col[4];
   float tc0[2];
   float tc1[2];
} vk_vertex;

typedef char gln64_vk_vertex_check[sizeof(vk_vertex) == GLN64_VK_VERTEX_STRIDE ? 1 : -1];

/* a texture's image and its parameters, as GL has them */
typedef struct vk_tex
{
   unsigned h;                    /* the renderer's; 0 before its level 0 */
   uint16_t w, hgt;
   uint8_t fmt, levels, live;
   uint8_t mag, min, mip;         /* mip: its min filter one of the mipmaps' */
   uint8_t wrap_s, wrap_t;
   int max_level;
   float aniso;
} vk_tex;

typedef struct vk_spare
{
   unsigned h;
   uint16_t w, hgt;
   uint8_t fmt, levels;
} vk_spare;

/* a vertex attribute: its array, or its current value */
typedef struct vk_attr
{
   int on, size;
   GLsizei stride;
   const char *ptr;
   float cur[4];
} vk_attr;

static struct
{
   vkr_renderer *r;
   spv_module spv;
   int spv_ready;
   vkr_program *prog;
   unsigned color, zbuf, fbo, none;
   unsigned w, h;

   /* what glN64 set, as GL keeps it */
   int blend_on, cull_on, offset_on;
   int depth_mask;
   float clear_rgba[4];
   float line_width;
   int viewport[4];
   unsigned active;
   GLuint bound[VK_UNITS];
   vk_tex tex[VK_NAMES];
   GLuint free_names[VK_NAMES];
   unsigned n_free;
   vk_spare spare[VK_SPARE];
   unsigned n_spare;
   unsigned next_levels;
   vk_attr attr[VK_ATTRS];

   /* the program in use, and its uniforms as the last set them */
   int ops[16];
   int flags;
   float values[GLN64_VK_FLOATS];

   char cache_path[PATH_MAX_LENGTH];
   g64vk_cache cache;
   vkr_client_layout layout;
   vk_own own[VK_OWN_SLOTS];
   unsigned short own_order[VK_OWN];
   unsigned n_own;
   /* the combiner drawn with: its own program, or NULL for the shared */
   vk_own *cur;
   /* a combiner or a blend function met, not in the file */
   int own_dirty;
   uint32_t game_bit;
   /* the blending set, as GL has it, and vk_blends' place of it, -1
    * where none */
   GLenum blend_src, blend_dst;
   int blend_index;
} vk;

/* ---- GL's state ---- */

static int vk_blend(GLenum f)
{
   switch (f)
   {
      case GL_ZERO:                return VKR_BLEND_ZERO;
      case GL_SRC_ALPHA:           return VKR_BLEND_SRC_ALPHA;
      case GL_ONE_MINUS_SRC_ALPHA: return VKR_BLEND_INV_SRC_ALPHA;
      case GL_DST_ALPHA:           return VKR_BLEND_DST_ALPHA;
      case GL_CONSTANT_ALPHA:      return VKR_BLEND_CONST_ALPHA;
      case GL_ONE_MINUS_CONSTANT_ALPHA: return VKR_BLEND_INV_CONST_ALPHA;
   }
   return VKR_BLEND_ONE;
}

/* the frame is kept as GL has it, rows bottom up: Vulkan sees each
 * triangle the other way round */
static int vk_cull(GLenum face)
{
   switch (face)
   {
      case GL_FRONT:          return VKR_CULL_BACK;
      case GL_FRONT_AND_BACK: return VKR_CULL_BOTH;
   }
   return VKR_CULL_FRONT;
}

static int vk_cmp(GLenum func)
{
   return func == GL_ALWAYS ? VKR_CMP_ALWAYS : func == GL_LESS ? VKR_CMP_LESS : VKR_CMP_LEQUAL;
}

/* The blend functions glN64 sets (OpenGL.c's _setBlendMode), the first
 * blending off */
#define VK_BLENDS 18
static const GLenum vk_blends[VK_BLENDS][2] = {
   { GL_ONE, GL_ZERO },
   { GL_ONE, GL_ZERO },
   { GL_ZERO, GL_ONE },
   { GL_ONE, GL_ONE },
   { GL_ZERO, GL_ONE_MINUS_SRC_ALPHA },
   { GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA },
   { GL_SRC_ALPHA, GL_ONE },
   { GL_ONE_MINUS_SRC_ALPHA, GL_SRC_ALPHA },
   { GL_SRC_ALPHA, GL_ZERO },
   { GL_ONE, GL_SRC_ALPHA },
   { GL_ZERO, GL_SRC_ALPHA },
   { GL_ZERO, GL_ZERO },
   /* by the fog's alpha */
   { GL_CONSTANT_ALPHA, GL_ONE },
   { GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA },
   { GL_ONE_MINUS_CONSTANT_ALPHA, GL_CONSTANT_ALPHA },
   { GL_CONSTANT_ALPHA, GL_ZERO },
   { GL_ZERO, GL_CONSTANT_ALPHA },
   { GL_ONE, GL_CONSTANT_ALPHA }
};

static void blend_changed(void)
{
   int b;
   vk.blend_index = vk.blend_on ? -1 : 0;
   for (b = 1; vk.blend_on && b < VK_BLENDS; b++)
      if (vk_blends[b][0] == vk.blend_src && vk_blends[b][1] == vk.blend_dst)
         vk.blend_index = b;
}

/* @cap glsm's index of it, as the table passes it */
static void vk_set(GLenum cap, int on)
{
   if (!vk.r)
      return;
   switch (cap)
   {
      case SGL_BLEND:
         vk.blend_on = on;
         vkr_enable(vk.r, VKR_CAP_BLEND, on);
         blend_changed();
         break;
      case SGL_CULL_FACE:
         vk.cull_on = on;
         vkr_enable(vk.r, VKR_CAP_CULL, on);
         break;
      case SGL_SCISSOR_TEST:
         vkr_enable(vk.r, VKR_CAP_SCISSOR, on);
         break;
      case SGL_POLYGON_OFFSET_FILL:
         vk.offset_on = on;
         vkr_enable(vk.r, VKR_CAP_POLY_OFFSET, on);
         break;
      case SGL_DEPTH_TEST:
         vkr_enable(vk.r, VKR_CAP_DEPTH_TEST, on);
         break;
   }
}

static void vk_enable(GLenum cap) { vk_set(cap, 1); }
static void vk_disable(GLenum cap) { vk_set(cap, 0); }

static void vk_depth_mask(GLboolean on)
{
   vk.depth_mask = on != 0;
   if (vk.r)
      vkr_depth_write(vk.r, vk.depth_mask);
}

static void vk_depth_func(GLenum func)
{
   if (vk.r)
      vkr_depth_compare(vk.r, vk_cmp(func));
}

/* glN64 asks for 0..1 alone: Vulkan's */
static void vk_depth_range(GLclampd n, GLclampd f)
{
   (void)n;
   (void)f;
}

static void vk_polygon_offset(GLfloat factor, GLfloat units)
{
   if (vk.r)
      vkr_polygon_offset(vk.r, factor, units);
}

static void vk_clear_color(GLclampf r, GLclampf g, GLclampf b, GLclampf a)
{
   vk.clear_rgba[0] = r;
   vk.clear_rgba[1] = g;
   vk.clear_rgba[2] = b;
   vk.clear_rgba[3] = a;
}

static void vk_clear(GLbitfield mask)
{
   if (!vk.r)
      return;
   /* glClear's: the scissor and the depth mask hold; glN64 never sets the
    * depth cleared to, GL's 1 */
   vkr_clear_masked(vk.r, (mask & GL_COLOR_BUFFER_BIT) ? vk.clear_rgba : NULL,
         (mask & GL_DEPTH_BUFFER_BIT) && vk.depth_mask, 1.0f);
}

static void vk_cull_face(GLenum face)
{
   if (vk.r)
      vkr_cull(vk.r, vk_cull(face));
}

static void vk_scissor(GLint x, GLint y, GLsizei w, GLsizei h)
{
   if (vk.r)
      vkr_scissor(vk.r, x, y, w, h);
}

static void set_blend(GLenum src, GLenum dst)
{
   GLenum src_alpha, dst_alpha;
   image_target_alpha(src, dst, &src_alpha, &dst_alpha);
   vkr_blend(vk.r, vk_blend(src), vk_blend(dst), vk_blend(src_alpha), vk_blend(dst_alpha));
}

static void vk_blend_func(GLenum src, GLenum dst)
{
   vk.blend_src = src;
   vk.blend_dst = dst;
   blend_changed();
   if (vk.r)
      set_blend(src, dst);
}

static void vk_blend_color(GLclampf r, GLclampf g, GLclampf b, GLclampf a)
{
   if (vk.r)
      vkr_blend_color(vk.r, r, g, b, a);
}

static void vk_viewport(GLint x, GLint y, GLsizei w, GLsizei h)
{
   vk.viewport[0] = x;
   vk.viewport[1] = y;
   vk.viewport[2] = w;
   vk.viewport[3] = h;
   if (vk.r)
      vkr_viewport(vk.r, x, y, w, h);
}

static void vk_line_width(GLfloat w)
{
   vk.line_width = w;
}

/* ---- textures ---- */

static int vk_filter(GLint f)
{
   return f == GL_NEAREST || f == GL_NEAREST_MIPMAP_NEAREST || f == GL_NEAREST_MIPMAP_LINEAR
      ? VKR_FILTER_NEAREST : VKR_FILTER_LINEAR;
}

static int vk_wrap(GLint w)
{
   if (w == GL_REPEAT)
      return VKR_WRAP_REPEAT;
   if (w == GL_MIRRORED_REPEAT)
      return VKR_WRAP_MIRROR;
   return VKR_WRAP_CLAMP;
}

static vk_tex *tex_of(GLuint name)
{
   return name && name < VK_NAMES && vk.tex[name].live ? &vk.tex[name] : NULL;
}

/* the texture bound to @unit, or the one sampled where none is: GL's
 * (0, 0, 0, 1) */
static void bind_unit(unsigned unit)
{
   const vk_tex *t = tex_of(vk.bound[unit]);
   vkr_bind(vk.r, unit ? VKR_BIND_TEX1 : VKR_BIND_TEX0, t && t->h ? t->h : vk.none);
}

/* its sampler as GL samples it: the mipmaps up to its highest level where
 * its min filter is one of theirs, else level 0 alone */
static void tex_apply(const vk_tex *t)
{
   float lod = 0.f;
   if (!t->h)
      return;
   if (t->mip)
      lod = (float)(t->max_level < t->levels - 1 ? t->max_level : t->levels - 1);
   vkr_texture_params(vk.r, t->h, t->mag, t->min, 0, t->wrap_s, t->wrap_t, lod, t->aniso);
}

static void vk_active_texture(GLenum unit)
{
   unsigned u = (unsigned)(unit - GL_TEXTURE0);
   vk.active = u < VK_UNITS ? u : VK_UNITS;
}

static void vk_bind_texture(GLenum target, GLuint name)
{
   (void)target;
   if (vk.active >= VK_UNITS || !vk.r)
      return;
   vk.bound[vk.active] = name;
   bind_unit(vk.active);
}

static void vk_tex_parameteri(GLenum target, GLenum pname, GLint value)
{
   vk_tex *t;
   (void)target;
   if (vk.active >= VK_UNITS || !vk.r || !(t = tex_of(vk.bound[vk.active])))
      return;
   switch (pname)
   {
      case GL_TEXTURE_MAG_FILTER:
         t->mag = (uint8_t)vk_filter(value);
         break;
      case GL_TEXTURE_MIN_FILTER:
         t->min = (uint8_t)vk_filter(value);
         t->mip = value != GL_NEAREST && value != GL_LINEAR;
         break;
      case GL_TEXTURE_WRAP_S:     t->wrap_s = (uint8_t)vk_wrap(value); break;
      case GL_TEXTURE_WRAP_T:     t->wrap_t = (uint8_t)vk_wrap(value); break;
      case GL_TEXTURE_MAX_LEVEL:  t->max_level = value; break;
#ifdef GL_TEXTURE_MAX_ANISOTROPY_EXT
      case GL_TEXTURE_MAX_ANISOTROPY_EXT: t->aniso = (float)value; break;
#endif
      default: return;
   }
   tex_apply(t);
}

static void vk_gen_textures(GLsizei n, GLuint *names)
{
   GLsizei i;
   for (i = 0; i < n; i++)
   {
      vk_tex *t;
      if (!vk.n_free)
      {
         names[i] = 0;
         continue;
      }
      names[i] = vk.free_names[--vk.n_free];
      t = &vk.tex[names[i]];
      memset(t, 0, sizeof(*t));
      t->live = 1;
      /* GL's defaults for a new texture */
      t->mag = VKR_FILTER_LINEAR;
      t->min = VKR_FILTER_NEAREST;
      t->mip = 1;
      t->wrap_s = t->wrap_t = VKR_WRAP_REPEAT;
      t->max_level = 1000;
   }
}

/* an image let go: kept for the next of its shape where there is room */
static void image_drop(vk_tex *t)
{
   if (!t->h)
      return;
   if (vk.n_spare < VK_SPARE)
   {
      vk_spare *s = &vk.spare[vk.n_spare++];
      s->h = t->h;
      s->w = t->w;
      s->hgt = t->hgt;
      s->fmt = t->fmt;
      s->levels = t->levels;
   }
   else
      vkr_texture_delete(vk.r, t->h);
   t->h = 0;
}

static void vk_delete_textures(GLsizei n, const GLuint *names)
{
   GLsizei i;
   for (i = 0; i < n; i++)
   {
      vk_tex *t = tex_of(names[i]);
      unsigned u;
      if (!t)
         continue;
      /* GL unbinds a texture deleted */
      for (u = 0; u < VK_UNITS; u++)
         if (vk.bound[u] == names[i])
         {
            vk.bound[u] = 0;
            if (vk.r)
               bind_unit(u);
         }
      if (vk.r)
         image_drop(t);
      t->live = 0;
      vk.free_names[vk.n_free++] = names[i];
   }
}

static void vk_pixel_storei(GLenum pname, GLint param)
{
   /* glN64's rows are packed: GL's alignments change nothing */
   (void)pname;
   (void)param;
}

static int vk_format(GLint internal, GLenum format)
{
   if (format == GL_LUMINANCE_ALPHA)
      return VKR_FMT_LA8;
   if (internal == GL_RGBA4)
      return VKR_FMT_RGBA4;
   if (internal == GL_RGB5_A1)
      return VKR_FMT_RGB5A1;
   return VKR_FMT_RGBA8;
}

static size_t texel_bytes(int fmt)
{
   return fmt == VKR_FMT_RGBA8 ? 4 : 2;
}

static unsigned full_levels(unsigned w, unsigned h)
{
   unsigned n = 1;
   while ((w | h) > 1)
   {
      w >>= 1;
      h >>= 1;
      n++;
   }
   return n;
}

/* Level 0 makes the image (one of its shape deleted before is taken as it
 * is): its levels those gln64_vk_texture_levels said, else its own one */
static void vk_tex_image_2d(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h,
      GLint border, GLenum format, GLenum type, const GLvoid *pixels)
{
   vk_tex *t;
   int fmt = vk_format(internal, format);
   int written = 0;
   (void)target;
   (void)border;
   (void)type;
   if (vk.active >= VK_UNITS || !vk.r || !(t = tex_of(vk.bound[vk.active])) || w <= 0 || h <= 0)
      return;
   if (level == 0)
   {
      unsigned levels = vk.next_levels ? vk.next_levels : 1;
      unsigned most = full_levels((unsigned)w, (unsigned)h);
      vk.next_levels = 0;
      if (levels > most)
         levels = most;
      if (!t->h || t->w != w || t->hgt != h || t->fmt != fmt || t->levels != levels)
      {
         unsigned i;
         image_drop(t);
         for (i = vk.n_spare; i-- > 0;)
         {
            const vk_spare *s = &vk.spare[i];
            if (s->w == w && s->hgt == h && s->fmt == fmt && s->levels == levels)
            {
               t->h = s->h;
               vk.spare[i] = vk.spare[--vk.n_spare];
               break;
            }
         }
         if (!t->h)
         {
            t->h = vkr_texture_new(vk.r);
            if (!t->h)
               return;
            /* its texels with it, where they are all of it: not cleared first */
            if (levels == 1 && pixels)
               vkr_texture_init(vk.r, t->h, fmt, 1, (unsigned)w, (unsigned)h, 0, 1, pixels,
                     (size_t)w * h * texel_bytes(fmt));
            else
               vkr_texture_init(vk.r, t->h, fmt, 1, (unsigned)w, (unsigned)h, 0, levels, NULL, 0);
            written = levels == 1;
         }
         t->w = (uint16_t)w;
         t->hgt = (uint16_t)h;
         t->fmt = (uint8_t)fmt;
         t->levels = (uint8_t)levels;
         tex_apply(t);
         bind_unit(vk.active);
      }
   }
   else if (!t->h || level >= t->levels)
      return;
   /* the texels as glN64 decoded them: into the ring, or decoded there
    * already (gln64_vk_texture_lend), from where the GPU takes them */
   if (pixels && !written)
      vkr_texture_update(vk.r, t->h, (unsigned)level, 0, 0, (unsigned)w, (unsigned)h, pixels,
            (size_t)w * h * texel_bytes(fmt));
}

void gln64_vk_texture_levels(unsigned levels)
{
   vk.next_levels = levels;
}

void *gln64_vk_texture_lend(size_t bytes)
{
   return vk.r ? vkr_texture_lend(vk.r, bytes) : NULL;
}

float gln64_vk_max_anisotropy(void)
{
   return vk.r ? vkr_get_caps(vk.r)->max_anisotropy : 0.f;
}

/* ---- the program's uniforms, at their places in the block ---- */

static void vk_uniform1i(GLint loc, GLint v)
{
   if (loc >= 0 && loc < GLN64_VK_FLOATS)
      vk.values[loc] = (float)v;
}

static void vk_uniform1f(GLint loc, GLfloat v)
{
   if (loc >= 0 && loc < GLN64_VK_FLOATS)
      vk.values[loc] = v;
}

static void vk_uniform2f(GLint loc, GLfloat a, GLfloat b)
{
   if (loc >= 0 && loc + 2 <= GLN64_VK_FLOATS)
   {
      vk.values[loc] = a;
      vk.values[loc + 1] = b;
   }
}

static void vk_uniform4fv(GLint loc, GLsizei n, const GLfloat *v)
{
   if (loc >= 0 && n == 1 && loc + 4 <= GLN64_VK_FLOATS)
      memcpy(&vk.values[loc], v, 4 * sizeof(float));
}

/* The program of @key: its own, written and built by the renderer's
 * worker while the shared one draws for it; nothing compiles here. NULL
 * where the table is full. */
static vk_own *own_find(const int *key)
{
   uint32_t h = 2166136261u;
   unsigned i;

   for (i = 0; i < GLN64_VK_KEY; i++)
      h = (h ^ (uint32_t)key[i]) * 16777619u;
   for (i = 0; i < VK_OWN_SLOTS; i++)
   {
      vk_own *o = &vk.own[(h + i) & (VK_OWN_SLOTS - 1)];
      if (!o->p)
      {
         vkr_client_desc d;
         if (vk.n_own >= VK_OWN || !vk.prog)
            return NULL;
         memset(&d, 0, sizeof(d));
         d.layout = vk.layout;
         d.fallback = vk.prog;
         d.write_fs = gln64_vk_fragment_own;
         d.known = gln64_vk_known;
         d.described = GLN64_VK_FLOATS / 4;
         memcpy(d.key, key, GLN64_VK_KEY * sizeof(int));
         if (!(o->p = vkr_client_new(vk.r, &d)))
            return NULL;
         memcpy(o->key, key, sizeof(o->key));
         o->blends = 0;
         o->games = vk.game_bit;
         o->at = 0;
         vk.own_order[vk.n_own++] = (unsigned short)(o - vk.own);
         vk.own_dirty = 1;
         return o;
      }
      if (!memcmp(o->key, key, sizeof(o->key)))
         return o;
   }
   return NULL;
}

void gln64_vk_use(const int ops[16], int flags, int *own)
{
   int key[GLN64_VK_KEY];
   memcpy(vk.ops, ops, sizeof(vk.ops));
   vk.flags = flags;
   memcpy(key, ops, sizeof(vk.ops));
   key[GLN64_VK_KEY - 1] = flags;
   vk.cur = NULL;
   if (!vk.r)
      return;
   /* the place the combiner's program found before, where it holds it */
   if (*own > 0 && vk.own[*own - 1].p && !memcmp(vk.own[*own - 1].key, key, sizeof(key)))
      vk.cur = &vk.own[*own - 1];
   else if ((vk.cur = own_find(key)) != NULL)
      *own = (int)(vk.cur - vk.own) + 1;
}

/* ---- the vertex attributes ---- */

static void vk_enable_attrib_array(GLuint i)
{
   if (i < VK_ATTRS)
      vk.attr[i].on = 1;
}

static void vk_disable_attrib_array(GLuint i)
{
   if (i < VK_ATTRS)
      vk.attr[i].on = 0;
}

static void vk_attrib_pointer(GLuint i, GLint size, GLenum type, GLboolean norm, GLsizei stride,
      const GLvoid *ptr)
{
   (void)type; /* glN64's are floats */
   (void)norm;
   if (i >= VK_ATTRS)
      return;
   vk.attr[i].size = size;
   vk.attr[i].stride = stride ? stride : (GLsizei)(size * sizeof(float));
   vk.attr[i].ptr = (const char*)ptr;
}

static void vk_attrib4f(GLuint i, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
{
   if (i >= VK_ATTRS)
      return;
   vk.attr[i].cur[0] = x;
   vk.attr[i].cur[1] = y;
   vk.attr[i].cur[2] = z;
   vk.attr[i].cur[3] = w;
}

static void vk_attrib4fv(GLuint i, const GLfloat *v)
{
   vk_attrib4f(i, v[0], v[1], v[2], v[3]);
}

/* attribute @a of vertex @i as GL reads it: from its array, the
 * components it leaves out (0, 0, 0, 1)'s, or its current value */
static void fetch_attr(const vk_attr *a, unsigned i, float *out, unsigned n)
{
   static const float defaults[4] = { 0.f, 0.f, 0.f, 1.f };
   unsigned c;
   if (!a->on || !a->ptr)
   {
      memcpy(out, a->cur, n * sizeof(float));
      return;
   }
   {
      const float *p = (const float*)(a->ptr + (size_t)a->stride * i);
      for (c = 0; c < n; c++)
         out[c] = (int)c < a->size ? p[c] : defaults[c];
   }
}

static void fetch(unsigned i, vk_vertex *o)
{
   fetch_attr(&vk.attr[SC_POSITION], i, o->pos, 4);
   fetch_attr(&vk.attr[SC_COLOR], i, o->col, 4);
   fetch_attr(&vk.attr[SC_TEXCOORD0], i, o->tc0, 2);
   fetch_attr(&vk.attr[SC_TEXCOORD1], i, o->tc1, 2);
}

/* ---- drawing ---- */

/* the program, its uniforms and what it is pushed: as glN64 last set them */
static int use_program(void)
{
   static const float none[4] = { 0.f, 0.f, 0.f, 0.f };
   vkr_program *p = vk.prog;
   if (!vk.r || !vk.prog)
      return 0;
   if (vk.cur)
   {
      p = vk.cur->p;
      /* the blend functions it is built with at the next load */
      if (vk.blend_index >= 0 && !(vk.cur->blends & (1u << vk.blend_index)))
      {
         vk.cur->blends |= 1u << vk.blend_index;
         vk.own_dirty = 1;
      }
   }
   vkr_use(vk.r, p);
   vkr_values_raw(vk.r, p, vk.values, sizeof(vk.values));
   vkr_client_push(vk.r, p, vk.ops, vk.flags, none);
   return 1;
}

static unsigned index_of(GLenum type, const GLvoid *indices, unsigned k)
{
   if (type == GL_UNSIGNED_BYTE)
      return ((const GLubyte*)indices)[k];
   if (type == GL_UNSIGNED_SHORT)
      return ((const GLushort*)indices)[k];
   return ((const GLuint*)indices)[k];
}

/* the vertex @k of the draw: of the indices, or counted from @first */
#define VERTEX_OF(k) (indices ? index_of(type, indices, (k)) : (unsigned)first + (k))

/* A GL line @width pixels wide as GL draws one: a quad on the window,
 * across the line by half the width each way along whichever axis it
 * crosses less, each end keeping its depth and attributes */
static void line_quad(const vk_vertex *a, const vk_vertex *b, vk_vertex *o)
{
   const float hw = vk.line_width * 0.5f;
   const float vw = vk.viewport[2] > 0 ? (float)vk.viewport[2] : 1.f;
   const float vh = vk.viewport[3] > 0 ? (float)vk.viewport[3] : 1.f;
   const float dx = (b->pos[0] / b->pos[3] - a->pos[0] / a->pos[3]) * vw;
   const float dy = (b->pos[1] / b->pos[3] - a->pos[1] / a->pos[3]) * vh;
   const int across = (dx < 0 ? -dx : dx) >= (dy < 0 ? -dy : dy) ? 1 : 0;
   const float off = hw * 2.0f / (across ? vh : vw);
   static const unsigned ends[6] = { 0, 0, 1, 0, 1, 1 };
   static const float sides[6] = { -1.f, 1.f, 1.f, -1.f, 1.f, -1.f };
   unsigned i;
   for (i = 0; i < 6; i++)
   {
      const vk_vertex *e = ends[i] ? b : a;
      o[i] = *e;
      o[i].pos[across] += sides[i] * off * e->pos[3];
   }
}

static void draw(GLenum mode, GLint first, GLsizei count, GLenum type, const GLvoid *indices)
{
   unsigned n, k;
   vk_vertex *v;

   if (count <= 0)
      return;
   switch (mode)
   {
      case GL_TRIANGLES:      n = (unsigned)count - (unsigned)count % 3; break;
      case GL_TRIANGLE_STRIP: n = count >= 3 ? 3 * ((unsigned)count - 2) : 0; break;
      case GL_LINES:          n = 6 * ((unsigned)count / 2); break;
      default:                n = 0; break;
   }
   if (!n || !use_program())
      return;
   v = (vk_vertex*)vkr_vertex_reserve(vk.r, n, sizeof(vk_vertex));
   if (!v)
      return;
   switch (mode)
   {
      case GL_TRIANGLES:
         /* written once, as the shader reads them, where the GPU reads them */
         for (k = 0; k < n; k++)
            fetch(VERTEX_OF(k), &v[k]);
         break;
      case GL_TRIANGLE_STRIP:
         /* each triangle wound as GL winds the strip's */
         for (k = 0; k + 2 < (unsigned)count; k++)
         {
            fetch(VERTEX_OF(k + (k & 1)), &v[3 * k]);
            fetch(VERTEX_OF(k + 1 - (k & 1)), &v[3 * k + 1]);
            fetch(VERTEX_OF(k + 2), &v[3 * k + 2]);
         }
         break;
      case GL_LINES:
         for (k = 0; k + 1 < (unsigned)count; k += 2)
         {
            vk_vertex ends[2];
            fetch(VERTEX_OF(k), &ends[0]);
            fetch(VERTEX_OF(k + 1), &ends[1]);
            line_quad(&ends[0], &ends[1], &v[3 * k]);
         }
         /* GL culls no line, nor offsets its depth */
         vkr_enable(vk.r, VKR_CAP_CULL, 0);
         vkr_enable(vk.r, VKR_CAP_POLY_OFFSET, 0);
         vkr_draw_tris(vk.r, VKR_TOPO_TRIANGLES, n, 0);
         vkr_enable(vk.r, VKR_CAP_CULL, vk.cull_on);
         vkr_enable(vk.r, VKR_CAP_POLY_OFFSET, vk.offset_on);
         return;
   }
   vkr_draw_tris(vk.r, VKR_TOPO_TRIANGLES, n, 0);
}

static void vk_draw_arrays(GLenum mode, GLint first, GLsizei count)
{
   draw(mode, first, count, 0, NULL);
}

static void vk_draw_elements(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices)
{
   draw(mode, 0, count, type, indices);
}

/* ---- the window ---- */

static vkr_program *make_program(void)
{
   static const uint32_t formats[4] = {
      VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32_SFLOAT,
      VK_FORMAT_R32G32_SFLOAT
   };
   static const uint32_t offsets[4] = {
      GLN64_VK_OFF_POS, GLN64_VK_OFF_COLOR, GLN64_VK_OFF_TC0, GLN64_VK_OFF_TC1
   };
   vkr_client_desc d;
   const uint32_t *words;
   uint32_t *vs;
   unsigned n = 0, i;
   vkr_program *p;

   memset(&d, 0, sizeof(d));
   words = gln64_vk_vertex(&vk.spv, config.zHack != 0, &n);
   if (!words)
      return NULL;
   /* the module's words last until it is written again */
   vs = (uint32_t*)malloc(n * sizeof(uint32_t));
   if (!vs)
      return NULL;
   memcpy(vs, words, n * sizeof(uint32_t));
   d.vs = vs;
   d.vs_words = n;
   d.fs = gln64_vk_fragment(&vk.spv, config.texture.bilinearMode == BILINEAR_3POINT, &d.fs_words);
   d.write_fs = gln64_vk_fragment_own;
   d.known = gln64_vk_known;
   d.described = GLN64_VK_FLOATS / 4;
   d.layout.stride = GLN64_VK_VERTEX_STRIDE;
   d.layout.count = 4;
   for (i = 0; i < 4; i++)
   {
      d.layout.attrs[i].location = i;
      d.layout.attrs[i].format = formats[i];
      d.layout.attrs[i].offset = offsets[i];
   }
   vk.layout = d.layout;
   p = d.fs ? vkr_client_new(vk.r, &d) : NULL;
   free(vs);
   return p;
}

/* Every pipeline glN64 can draw with, at load (AGENTS.md: never one on the
 * draw path): each blend function, depth test, compare and write, and
 * cull mode. The only wait. */
static void prewarm(void)
{
   static const GLenum cmps[3] = { GL_LEQUAL, GL_LESS, GL_ALWAYS };
   static const GLenum faces[2] = { GL_FRONT, GL_BACK };
   unsigned b, d, c;

   for (b = 0; b < VK_BLENDS; b++)
   {
      vkr_enable(vk.r, VKR_CAP_BLEND, b != 0);
      vk_blend_func(vk_blends[b][0], vk_blends[b][1]);
      /* the test off, or on with each compare and write */
      for (d = 0; d < 7; d++)
      {
         vkr_enable(vk.r, VKR_CAP_DEPTH_TEST, d != 0);
         vkr_depth_write(vk.r, d ? (int)((d - 1) & 1) : 0);
         vkr_depth_compare(vk.r, vk_cmp(cmps[d ? (d - 1) >> 1 : 0]));
         for (c = 0; c < 3; c++)
         {
            vkr_enable(vk.r, VKR_CAP_CULL, c != 0);
            vkr_cull(vk.r, vk_cull(c ? faces[c - 1] : GL_BACK));
            vkr_client_prewarm(vk.r, vk.prog);
         }
      }
   }
   vkr_client_prewarm_wait(vk.r);
}

/* a record of a combiner of its own: its ops in range, flags known */
static int own_record(const uint32_t *rec)
{
   const uint32_t known = 0xfu | GLN64_VK_FOG | GLN64_VK_ALPHA | GLN64_VK_GREATER | GLN64_VK_HACK
      | GLN64_VK_BLENDCOLOR | GLN64_VK_BLENDFROM | GLN64_VK_BLENDTO | GLN64_VK_3POINT;
   const uint32_t three_point = config.texture.bilinearMode == BILINEAR_3POINT ? GLN64_VK_3POINT : 0;
   unsigned k;
   /* (one filtered otherwise than this session does is not drawn with) */
   if ((rec[GLN64_VK_KEY - 1] & ~known) || (rec[GLN64_VK_KEY - 1] & GLN64_VK_3POINT) != three_point)
      return 0;
   for (k = 0; k < 16 && rec[k] < GLN64_VK_INPUTS; k++)
      ;
   return k == 16;
}

/* The combiners an earlier session of this game met, their own pipelines
 * asked for at load with the blend functions they drew with (depth and
 * cull are dynamic where the device has them, the shared program stands
 * in where not), waited for by nothing: until each is built the shared
 * program draws in its place, the same. */
static void records_load(void)
{
   const uint32_t *w = vk.cache.records;
   unsigned i;
   int ahead = 1;

   vkr_enable(vk.r, VKR_CAP_DEPTH_TEST, 1);
   vkr_depth_write(vk.r, 1);
   vkr_depth_compare(vk.r, VKR_CMP_LEQUAL);
   vkr_enable(vk.r, VKR_CAP_CULL, 0);
   for (i = 0; w && i < vk.cache.count; i++)
   {
      const uint32_t *rec = w + (size_t)i * VK_RECORD_WORDS;
      int key[GLN64_VK_KEY];
      unsigned b, k;
      uint32_t bits;
      vk_own *o;
      /* another game's: kept as it is, made if this one draws with it */
      if (!(rec[GLN64_VK_KEY + 1] & vk.game_bit) || !own_record(rec))
         continue;
      for (k = 0; k < GLN64_VK_KEY; k++)
         key[k] = (int)rec[k];
      if (!(o = own_find(key)))
         continue;
      o->blends |= rec[GLN64_VK_KEY] & ((1u << VK_BLENDS) - 1);
      o->games |= rec[GLN64_VK_KEY + 1];
      if (!o->at)
         o->at = i + 1;
      /* a full queue leaves the rest to their first draws */
      for (b = 0, bits = o->blends; bits && ahead; b++, bits >>= 1)
         if (bits & 1)
         {
            vkr_enable(vk.r, VKR_CAP_BLEND, b != 0);
            set_blend(vk_blends[b][0], vk_blends[b][1]);
            ahead = vkr_client_prewarm_ahead(vk.r, o->p);
         }
   }
   vk.own_dirty = 0;
   /* test hosts wait for those built ahead too, to count them */
   vkr_client_prewarm_ahead_wait_for_test(vk.r);
}

/* The renderer gone, the file written where the combiners met, their
 * blend functions or the driver's pipeline cache changed. The records
 * kept as they are, every game's; this one's merged in where they are,
 * those it met first appended. */
static void cache_save(void)
{
   size_t size = 0;
   int changed = 0;
   void *pipelines = vkr_destroy_taking_cache(vk.r, &size, &changed);
   const unsigned kept = vk.cache.records ? vk.cache.count : 0;
   uint32_t *records;

   if (vk.cache_path[0] && (vk.own_dirty || changed)
         && (records = (uint32_t*)malloc(((size_t)kept + vk.n_own + 1) * VK_RECORD_WORDS * 4)))
   {
      unsigned i, k, n = kept;
      if (n)
         memcpy(records, vk.cache.records, (size_t)n * VK_RECORD_WORDS * 4);
      for (i = 0; i < vk.n_own; i++)
      {
         const vk_own *o = &vk.own[vk.own_order[i]];
         uint32_t *rec = o->at ? records + (size_t)(o->at - 1) * VK_RECORD_WORDS : NULL;
         for (k = 0; !rec && k < kept; k++)
            if (!memcmp(records + (size_t)k * VK_RECORD_WORDS, o->key, GLN64_VK_KEY * 4))
               rec = records + (size_t)k * VK_RECORD_WORDS;
         if (!rec)
         {
            rec = records + (size_t)n++ * VK_RECORD_WORDS;
            for (k = 0; k < GLN64_VK_KEY; k++)
               rec[k] = (uint32_t)o->key[k];
            rec[GLN64_VK_KEY] = rec[GLN64_VK_KEY + 1] = 0;
         }
         rec[GLN64_VK_KEY] |= o->blends;
         rec[GLN64_VK_KEY + 1] |= o->games;
      }
      /* the file let go before it is written over */
      g64vk_cache_close(&vk.cache);
      g64vk_cache_write(vk.cache_path, NULL, VK_CACHE_VERSION, records, n, VK_RECORD_WORDS, pipelines, size);
      free(records);
   }
   free(pipelines);
   g64vk_cache_close(&vk.cache);
}

/* GL's state at a new context, as the renderer is to have it */
static void reset_state(void)
{
   unsigned u, a;
   vk.blend_on = vk.cull_on = vk.offset_on = 0;
   vkr_enable(vk.r, VKR_CAP_BLEND, 0);
   vkr_enable(vk.r, VKR_CAP_CULL, 0);
   vkr_enable(vk.r, VKR_CAP_SCISSOR, 0);
   vkr_enable(vk.r, VKR_CAP_POLY_OFFSET, 0);
   vkr_enable(vk.r, VKR_CAP_DEPTH_TEST, 0);
   vk_depth_mask(GL_TRUE);
   vk_depth_func(GL_LESS);
   vk_cull_face(GL_BACK);
   vk_blend_func(GL_ONE, GL_ZERO);
   vk_polygon_offset(0.f, 0.f);
   vk_clear_color(0.f, 0.f, 0.f, 0.f);
   vk.line_width = 1.f;
   vkr_color_mask(vk.r, 1, 1);
   vkr_scissor(vk.r, 0, 0, (int)vk.w, (int)vk.h);
   vk_viewport(0, 0, (int)vk.w, (int)vk.h);
   vk.active = 0;
   for (u = 0; u < VK_UNITS; u++)
   {
      vk.bound[u] = 0;
      bind_unit(u);
   }
   for (a = 0; a < VK_ATTRS; a++)
   {
      memset(&vk.attr[a], 0, sizeof(vk.attr[a]));
      vk.attr[a].cur[3] = 1.f;
   }
   memset(vk.ops, 0, sizeof(vk.ops));
   vk.flags = 0;
   vk.cur = NULL;
   memset(vk.values, 0, sizeof(vk.values));
}

/* the frame and its depth, of the window's size */
static int make_frame(unsigned w, unsigned h)
{
   if (!vk.color)
      vk.color = vkr_texture_new(vk.r);
   if (!vk.zbuf)
      vk.zbuf = vkr_texture_new(vk.r);
   if (!vk.fbo)
      vk.fbo = vkr_fbo_new(vk.r);
   if (!vk.color || !vk.zbuf || !vk.fbo)
      return 0;
   vk.w = w;
   vk.h = h;
   vkr_set_window(vk.r, w, h);
   vkr_texture_init(vk.r, vk.color, VKR_FMT_RGBA8, 1, w, h, 0, 1, NULL, 0);
   vkr_texture_init(vk.r, vk.zbuf, VKR_FMT_DEPTH, 1, w, h, 0, 1, NULL, 0);
   vkr_fbo_color(vk.r, vk.fbo, vk.color);
   vkr_fbo_depth(vk.r, vk.fbo, vk.zbuf);
   vkr_fbo_bind(vk.r, 1, 1, vk.fbo);
   return 1;
}

static void vk_target(GLuint name, GLsizei w, GLsizei h, unsigned made[2])
{
   const vk_tex *t = tex_of(name);

   if (vk.r)
      image_target_vk(vk.r, t ? t->h : 0, vk.fbo, (unsigned)w, (unsigned)h, made);
}

static void vk_target_delete(unsigned made[2])
{
   if (vk.r)
      image_target_vk_delete(vk.r, made);
}

static void names_reset(void)
{
   unsigned i;
   memset(vk.tex, 0, sizeof(vk.tex));
   /* handed out from 1 up */
   vk.n_free = 0;
   for (i = VK_NAMES - 1; i > 0; i--)
      vk.free_names[vk.n_free++] = i;
   vk.n_spare = 0;
   vk.next_levels = 0;
}

/* the table on Vulkan */
static const gln64_gl_calls vk_calls = {
   vk_enable, vk_disable, vk_depth_mask, vk_depth_func, vk_depth_range, vk_polygon_offset,
   vk_clear_color, vk_clear, vk_cull_face, vk_scissor, vk_blend_func, vk_blend_color, vk_viewport, vk_line_width,
   vk_active_texture, vk_bind_texture, vk_tex_parameteri, vk_tex_image_2d, vk_gen_textures,
   vk_delete_textures, vk_pixel_storei, vk_uniform1i, vk_uniform1f, vk_uniform2f, vk_uniform4fv,
   vk_enable_attrib_array, vk_disable_attrib_array, vk_attrib_pointer,
   vk_attrib4f, vk_attrib4fv, vk_draw_arrays, vk_draw_elements,
   vk_target, vk_target_delete
};

void gln64_vk_open(void)
{
   vkr_shader_config cfg;
   const unsigned w = config.screen.width ? config.screen.width : 320;
   const unsigned h = config.screen.height ? config.screen.height : 240;

   if (!gln64_vulkan)
   {
      /* a session on GL after one on Vulkan */
      gln64_gl = gl_calls;
      return;
   }
   /* glN64's GL state from here on kept here, the renderer there or not */
   gln64_gl = vk_calls;
   if (vk.r)
   {
      /* a new size: the frame made again, the pipelines as they are */
      if (vk.w != w || vk.h != h)
         make_frame(w, h);
      reset_state();
      return;
   }
   names_reset();
   if (!vk.spv_ready)
   {
      if (!spv_init(&vk.spv))
         return;
      vk.spv_ready = 1;
   }
   if (!gliden64_renderer_has_device())
      return;
   memset(&cfg, 0, sizeof(cfg));
   {
      char folder[PATH_MAX_LENGTH];
      const char *system = retro_get_system_directory();
      fill_pathname_join(folder, system ? system : "", PARALLEL_N64_SYSTEM_FOLDER, sizeof(folder));
      fill_pathname_join(folder, folder, "shaders", sizeof(folder));
      path_mkdir(folder);
      fill_pathname_join(vk.cache_path, folder, VK_CACHE_NAME, sizeof(vk.cache_path));
   }
   {
      /* this game's place among those a record tells apart: of its CRCs */
      static const char hex[] = "0123456789abcdef";
      char stem[sizeof(VK_GAME_PREFIX) + 16];
      uint32_t crc[2];
      unsigned d;
      memcpy(crc, gfx_info.HEADER + 0x10, sizeof(crc));
      memcpy(stem, VK_GAME_PREFIX, sizeof(VK_GAME_PREFIX) - 1);
      for (d = 0; d < 16; d++)
         stem[sizeof(VK_GAME_PREFIX) - 1 + d] = hex[(crc[d >> 3] >> (28 - 4 * (d & 7))) & 15];
      vk.game_bit = g64vk_cache_game_bit(stem, sizeof(VK_GAME_PREFIX) - 1 + 16);
   }
   g64vk_cache_open(&vk.cache, vk.cache_path, NULL, 0, VK_CACHE_VERSION, VK_RECORD_WORDS);
   vk.r = gliden64_renderer_create(&cfg, vk.cache.pipelines, vk.cache.pipelines_size);
   if (!vk.r)
   {
      g64vk_cache_close(&vk.cache);
      return;
   }
   memset(vk.own, 0, sizeof(vk.own));
   vk.n_own = 0;
   vk.cur = NULL;
   vk.own_dirty = 0;
   vk.color = vk.zbuf = vk.fbo = 0;
   vk.prog = make_program();
   vk.none = vkr_texture_new(vk.r);
   if (!vk.prog || !vk.none || !make_frame(w, h))
   {
      gln64_vk_close();
      return;
   }
   {
      /* GL's unbound texture: black, opaque */
      static const uint8_t black[4] = { 0, 0, 0, 255 };
      vkr_texture_init(vk.r, vk.none, VKR_FMT_RGBA8, 1, 1, 1, 0, 1, black, sizeof(black));
      vkr_texture_params(vk.r, vk.none, VKR_FILTER_NEAREST, VKR_FILTER_NEAREST, 0,
            VKR_WRAP_CLAMP, VKR_WRAP_CLAMP, 0.f, 1.f);
   }
   prewarm();
   records_load();
   reset_state();
}

void gln64_vk_close(void)
{
   unsigned i;
   if (!vk.r)
      return;
   for (i = 1; i < VK_NAMES; i++)
      if (vk.tex[i].live && vk.tex[i].h)
         vkr_texture_delete(vk.r, vk.tex[i].h);
   for (i = 0; i < vk.n_spare; i++)
      vkr_texture_delete(vk.r, vk.spare[i].h);
   for (i = 0; i < vk.n_own; i++)
      vkr_program_delete(vk.r, vk.own[vk.own_order[i]].p);
   if (vk.prog)
      vkr_program_delete(vk.r, vk.prog);
   cache_save();
   memset(vk.own, 0, sizeof(vk.own));
   vk.n_own = 0;
   vk.cur = NULL;
   names_reset();
   vk.r = NULL;
   vk.prog = NULL;
   vk.color = vk.zbuf = vk.fbo = vk.none = 0;
   vk.w = vk.h = 0;
}

void gln64_vk_swap(void)
{
   if (!vk.r)
      return;
   /* the window: what is presented, the frame as it is now */
   vkr_blit(vk.r, vk.fbo, 0, 0, 0, (int)vk.w, (int)vk.h, 0, 0, (int)vk.w, (int)vk.h, 1, 0, 0);
}

void gln64_vk_present(void)
{
   if (vk.r)
      vkr_present(vk.r);
}

#else

/* without GLideN64's renderer gln64_vulkan stays 0: nothing reaches these */
void gln64_vk_open(void) { }
void gln64_vk_close(void) { }
void gln64_vk_swap(void) { }
void gln64_vk_present(void) { }
void gln64_vk_use(const int ops[16], int flags, int *own) { (void)ops; (void)flags; (void)own; }
void gln64_vk_texture_levels(unsigned levels) { (void)levels; }
void *gln64_vk_texture_lend(size_t bytes) { (void)bytes; return NULL; }
float gln64_vk_max_anisotropy(void) { return 0.f; }

#endif
