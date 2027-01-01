/*
Copyright (C) 2003 Rice1964

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.
*/
/* Rice on Vulkan (RiceVk.h). C89. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "../../libretro/system_folder.h"

#include "RiceRender.h"
#include "RiceVk.h"
#include "../../Graphics/image_target.h"

int rice_vulkan = 0;

static void gl_target(GLuint tex, unsigned w, unsigned h, unsigned made[2])
{
    image_target_gl(tex, (GLsizei)w, (GLsizei)h, made);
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

/* glsm's, until Rice opens on Vulkan */
RICE_HIDDEN rice_gl_calls rice_gl = {
    rglEnable, rglDisable, rglIsEnabled, rglDepthMask, rglDepthFunc, rglPolygonOffset,
    rglClearColor, rglClearDepth, rglClear, rglCullFace, rglScissor, gl_blend_func, rglBlendColor, rglViewport,
    rglActiveTexture, rglBindTexture, rglTexParameteri, rglGetTexParameteriv,
    gl_target, gl_target_delete
};

#ifdef HAVE_GLIDEN64

#include "vk_device.h"
#include "vk_renderer.h"
#include "../../Graphics/image_target.h"
#include "CombinerDefs.h"
#include "RiceVkShaders.h"
#include "../../mupen64plus-video-glide64/src/Glitch64/glitch64_vk_cache.h"

#include <file/file_path.h>
#include <retro_miscellaneous.h>

const char *retro_get_system_directory(void);

/* One file every game shares (glitch64_vk_cache.h's form): the combiners
 * met, each with the blend functions it drew with and the games that drew
 * with it, then the driver's pipeline cache, lent to the renderer at load.
 * Written only where they changed: a session that met nothing new writes
 * nothing. Version 1 had no records. */
#define VK_CACHE_NAME    "rice-vulkan.cache"
#define VK_CACHE_VERSION 3u
#define VK_GAME_PREFIX   "rice-vulkan_"
/* a record: the key, the blend functions, the games */
#define VK_RECORD_WORDS  (RICE_VK_KEY + 2)

/* glsm's, given back as Rice closes on Vulkan */
static const rice_gl_calls gl_calls = {
    rglEnable, rglDisable, rglIsEnabled, rglDepthMask, rglDepthFunc, rglPolygonOffset,
    rglClearColor, rglClearDepth, rglClear, rglCullFace, rglScissor, gl_blend_func, rglBlendColor, rglViewport,
    rglActiveTexture, rglBindTexture, rglTexParameteri, rglGetTexParameteriv,
    gl_target, gl_target_delete
};

#include "m64p_plugin.h"
#include "Config.h"
#include "RenderBase.h"
#include "RSP_Parser.h"
#include "Video.h"

/* RiceCombiner_Ops writes what RiceVkShaders.h reads */
typedef char rice_vk_inputs_check[RICE_VK_INPUTS == MUX_INPUTS && RICE_VK_USED0 == 1 && RICE_VK_SAT0 == 16 ? 1 : -1];

/* the renderer's handles: a texture's GL state is kept by its handle */
#define VK_HANDLES 8192
/* textures deleted, kept to take the next of their size */
#define VK_SPARE   256
#define VK_UNITS   2
/* combiners with a program of their own: a table of fixed size, made at
 * load; past it the shared program draws for the rest */
#define VK_OWN       1024
#define VK_OWN_SLOTS 2048

/* the vertex as RiceVkShaders.h reads it */
typedef struct vk_vertex
{
    float pos[4];
    float col[4];
    float tc0[2];
    float tc1[2];
    float fog;
} vk_vertex;

typedef char rice_vk_vertex_check[sizeof(vk_vertex) == RICE_VK_VERTEX_STRIDE ? 1 : -1];

/* a combiner's own program */
typedef struct vk_own
{
    int key[RICE_VK_KEY];
    vkr_program *p;
    /* the blend functions it drew with (vk_blends' places) */
    uint32_t blends;
    /* the games that drew with it (g64vk_cache_game_bit) */
    uint32_t games;
    /* its record among those kept, plus one; 0 where none */
    unsigned at;
} vk_own;

/* a texture's parameters, as GL has them */
typedef struct vk_tex
{
    uint16_t w, h;
    uint8_t mag, min, wrap_s, wrap_t;
} vk_tex;

static struct
{
    vkr_renderer *r;
    spv_module spv;
    int spv_ready;
    vkr_program *prog;
    unsigned color, zbuf, fbo, none;
    unsigned w, h;

    /* what Rice set, as GL keeps it */
    int blend_on, cull_on, scissor_on, offset_on, depth_on;
    int depth_mask;
    GLenum depth_func, cull_face, blend_src, blend_dst;
    float clear_rgba[4];
    float clear_z;
    unsigned active;
    GLuint bound[VK_UNITS];
    vk_tex tex[VK_HANDLES];
    GLuint spare[VK_SPARE];
    unsigned n_spare;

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
    /* vk_blends' place of the blending set, -1 where none */
    int blend_index;

    /* the program's: its ops, flags and values as the last cycle set them */
    int ops[16];
    int flags;
    rice_vk_values values;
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

/* The blend functions Rice sets (Blender.c, through OGLBlender.c, and
 * GraphicsContext.c's), the first blending off */
#define VK_BLENDS 19
static const GLenum vk_blends[VK_BLENDS][2] = {
    { GL_ONE, GL_ZERO },
    { GL_ONE, GL_ZERO },
    { GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA },
    { GL_SRC_ALPHA, GL_ZERO },
    { GL_ONE_MINUS_SRC_ALPHA, GL_ZERO },
    { GL_ZERO, GL_DST_ALPHA },
    { GL_ZERO, GL_ONE },
    { GL_ONE, GL_ONE },
    { GL_SRC_ALPHA, GL_ONE },
    { GL_ONE_MINUS_SRC_ALPHA, GL_SRC_ALPHA },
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
            vk.scissor_on = on;
            vkr_enable(vk.r, VKR_CAP_SCISSOR, on);
            break;
        case SGL_POLYGON_OFFSET_FILL:
            vk.offset_on = on;
            vkr_enable(vk.r, VKR_CAP_POLY_OFFSET, on);
            break;
        case SGL_DEPTH_TEST:
            vk.depth_on = on;
            vkr_enable(vk.r, VKR_CAP_DEPTH_TEST, on);
            break;
    }
}

static void vk_enable(GLenum cap) { vk_set(cap, 1); }
static void vk_disable(GLenum cap) { vk_set(cap, 0); }

static GLboolean vk_is_enabled(GLenum cap)
{
    switch (cap)
    {
        case SGL_BLEND:               return (GLboolean)vk.blend_on;
        case SGL_CULL_FACE:           return (GLboolean)vk.cull_on;
        case SGL_SCISSOR_TEST:        return (GLboolean)vk.scissor_on;
        case SGL_POLYGON_OFFSET_FILL: return (GLboolean)vk.offset_on;
        case SGL_DEPTH_TEST:          return (GLboolean)vk.depth_on;
    }
    return GL_FALSE;
}

static void vk_depth_mask(GLboolean on)
{
    vk.depth_mask = on != 0;
    if (vk.r)
        vkr_depth_write(vk.r, vk.depth_mask);
}

static void vk_depth_func(GLenum func)
{
    vk.depth_func = func;
    if (vk.r)
        vkr_depth_compare(vk.r, func == GL_ALWAYS ? VKR_CMP_ALWAYS : func == GL_LESS ? VKR_CMP_LESS : VKR_CMP_LEQUAL);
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

static void vk_clear_depth(GLdouble depth)
{
    vk.clear_z = (float)(depth < 0.0 ? 0.0 : depth > 1.0 ? 1.0 : depth);
}

static void vk_clear(GLbitfield mask)
{
    if (!vk.r)
        return;
    /* glClear's: the scissor and the depth mask hold */
    vkr_clear_masked(vk.r, (mask & GL_COLOR_BUFFER_BIT) ? vk.clear_rgba : NULL,
          (mask & GL_DEPTH_BUFFER_BIT) && vk.depth_mask, vk.clear_z);
}

static void vk_cull_face(GLenum face)
{
    vk.cull_face = face;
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
    if (vk.r)
        vkr_viewport(vk.r, x, y, w, h);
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

/* the texture bound to @unit, or the one sampled where none is: GL's
 * (0, 0, 0, 1) */
static void bind_unit(unsigned unit)
{
    GLuint t = vk.bound[unit];
    vkr_bind(vk.r, unit ? VKR_BIND_TEX1 : VKR_BIND_TEX0, t ? t : vk.none);
}

static void tex_apply(GLuint t)
{
    const vk_tex *x = &vk.tex[t];
    vkr_texture_params(vk.r, t, x->mag, x->min, 0, x->wrap_s, x->wrap_t, 0.f, 1.f);
}

static void vk_active_texture(GLenum unit)
{
    unsigned u = (unsigned)(unit - GL_TEXTURE0);
    vk.active = u < VK_UNITS ? u : VK_UNITS;
}

static void vk_bind_texture(GLenum target, GLuint tex)
{
    (void)target;
    if (vk.active >= VK_UNITS || !vk.r || tex >= VK_HANDLES)
        return;
    vk.bound[vk.active] = tex;
    bind_unit(vk.active);
}

static void vk_tex_parameteri(GLenum target, GLenum pname, GLint value)
{
    GLuint t;
    vk_tex *x;
    (void)target;
    if (vk.active >= VK_UNITS || !vk.r || !(t = vk.bound[vk.active]))
        return;
    x = &vk.tex[t];
    switch (pname)
    {
        case GL_TEXTURE_MAG_FILTER: x->mag = (uint8_t)vk_filter(value); break;
        case GL_TEXTURE_MIN_FILTER: x->min = (uint8_t)vk_filter(value); break;
        case GL_TEXTURE_WRAP_S:     x->wrap_s = (uint8_t)vk_wrap(value); break;
        case GL_TEXTURE_WRAP_T:     x->wrap_t = (uint8_t)vk_wrap(value); break;
        default: return;
    }
    tex_apply(t);
}

static void vk_get_tex_parameteriv(GLenum target, GLenum pname, GLint *value)
{
    static const GLint wraps[3] = { GL_CLAMP_TO_EDGE, GL_REPEAT, GL_MIRRORED_REPEAT };
    GLuint t = vk.active < VK_UNITS ? vk.bound[vk.active] : 0;
    const vk_tex *x = &vk.tex[t];
    (void)target;
    switch (pname)
    {
        case GL_TEXTURE_WRAP_S: *value = wraps[x->wrap_s]; break;
        case GL_TEXTURE_WRAP_T: *value = wraps[x->wrap_t]; break;
        case GL_TEXTURE_MAG_FILTER: *value = x->mag ? GL_LINEAR : GL_NEAREST; break;
        case GL_TEXTURE_MIN_FILTER: *value = x->min ? GL_LINEAR : GL_NEAREST; break;
    }
}

GLuint rice_vk_texture_new(unsigned w, unsigned h)
{
    GLuint t = 0;
    unsigned i;
    if (!vk.r || !w || !h)
        return 0;
    /* one of this size deleted before: its image taken as it is */
    for (i = vk.n_spare; i-- > 0;)
        if (vk.tex[vk.spare[i]].w == w && vk.tex[vk.spare[i]].h == h)
        {
            t = vk.spare[i];
            vk.spare[i] = vk.spare[--vk.n_spare];
            break;
        }
    if (!t)
    {
        t = vkr_texture_new(vk.r);
        if (!t || t >= VK_HANDLES)
            return 0;
        /* (its image is made with its first texels: not cleared for them) */
    }
    /* GL's defaults for a new texture */
    vk.tex[t].w = (uint16_t)w;
    vk.tex[t].h = (uint16_t)h;
    vk.tex[t].mag = VKR_FILTER_LINEAR;
    vk.tex[t].min = VKR_FILTER_NEAREST;
    vk.tex[t].wrap_s = vk.tex[t].wrap_t = VKR_WRAP_REPEAT;
    tex_apply(t);
    return t;
}

void rice_vk_texture_upload(GLuint tex, unsigned w, unsigned h, const void *texels)
{
    if (!vk.r || !tex || tex >= VK_HANDLES)
        return;
    /* the texels as Rice converted them: the one copy is into the ring,
     * from where the GPU takes them */
    vkr_texture_init(vk.r, tex, VKR_FMT_BGRA8, 1, w, h, 0, 1, texels, (size_t)w * h * 4);
}

void rice_vk_texture_delete(GLuint tex)
{
    unsigned u;
    if (!vk.r || !tex || tex >= VK_HANDLES)
        return;
    /* GL unbinds a texture deleted */
    for (u = 0; u < VK_UNITS; u++)
        if (vk.bound[u] == tex)
        {
            vk.bound[u] = 0;
            bind_unit(u);
        }
    if (vk.n_spare < VK_SPARE)
        vk.spare[vk.n_spare++] = tex;
    else
        vkr_texture_delete(vk.r, tex);
}

/* ---- the combiner's cycles ---- */

static void take_values(void)
{
    memcpy(vk.values.prim, gRDP.fvPrimitiveColor, sizeof(vk.values.prim));
    memcpy(vk.values.env, gRDP.fvEnvColor, sizeof(vk.values.env));
    memcpy(vk.values.fog_color, rice_render.goes ? rice_render.toward : gRDP.fvFogColor, sizeof(vk.values.fog_color));
    vk.values.env_frac[0] = vk.values.env_frac[1] = vk.values.env_frac[2] = vk.values.env_frac[3]
        = gRDP.LODFrac / 255.0f;
    vk.values.prim_frac[0] = vk.values.prim_frac[1] = vk.values.prim_frac[2] = vk.values.prim_frac[3]
        = gRDP.primLODFrac / 255.0f;
    memcpy(vk.values.key_center, gRDP.fvKeyCenter, sizeof(vk.values.key_center));
    memcpy(vk.values.key_scale, gRDP.fvKeyScale, sizeof(vk.values.key_scale));
}

/* The program of @key: its own, written and built by the renderer's
 * worker while the shared one draws for it; nothing compiles here. NULL
 * where the table is full. */
static vk_own *own_find(const int *key)
{
    uint32_t h = 2166136261u;
    unsigned i;

    if (vk.cur && !memcmp(vk.cur->key, key, sizeof(vk.cur->key)))
        return vk.cur;
    for (i = 0; i < RICE_VK_KEY; i++)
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
            d.write_fs = rice_vk_fragment_own;
            memcpy(d.key, key, RICE_VK_KEY * sizeof(int));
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

void rice_vk_cycle_fill(void)
{
    vk.cur = NULL;
    memset(vk.ops, 0, sizeof(vk.ops));
    vk.flags = RICE_VK_FILL;
    vk.values.fill[0] = ((gRDP.fillColor>>16)&0xFF)/255.0f;
    vk.values.fill[1] = ((gRDP.fillColor>>8)&0xFF)/255.0f;
    vk.values.fill[2] = ((gRDP.fillColor)&0xFF)/255.0f;
    vk.values.fill[3] = ((gRDP.fillColor>>24)&0xFF)/255.0f;
}

void rice_vk_cycle_copy(float alpha_ref)
{
    vk.cur = NULL;
    memset(vk.ops, 0, sizeof(vk.ops));
    vk.flags = RICE_VK_COPY;
    vk.values.test[0] = alpha_ref;
}

void rice_vk_cycle_combine(const int ops[16], int flags, int fog, int alpha_test, float alpha_ref)
{
    int key[RICE_VK_KEY];
    memcpy(vk.ops, ops, sizeof(vk.ops));
    vk.flags = flags | (fog ? RICE_VK_FOG : 0) | (alpha_test ? RICE_VK_ALPHA : 0);
    memcpy(key, ops, sizeof(vk.ops));
    key[16] = vk.flags;
    vk.cur = vk.r ? own_find(key) : NULL;
    take_values();
    vk.values.test[0] = alpha_ref;
    vk.values.test[2] = rice_render.edge[0];
    vk.values.test[3] = rice_render.edge[1];
}

/* ---- drawing ---- */

/* the program, its values and what it is pushed: as the last cycle set them */
static void use_program(void)
{
    static const float none[4] = { 0.f, 0.f, 0.f, 0.f };
    vkr_program *p = vk.prog;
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
    vkr_values_raw(vk.r, p, &vk.values, sizeof(vk.values));
    vkr_client_push(vk.r, p, vk.ops, vk.flags, none);
}

/* a 2D draw's few vertices */
static void draw(const vk_vertex *v, unsigned n)
{
    void *dst;
    if (!vk.r || !vk.prog)
        return;
    use_program();
    dst = vkr_vertex_reserve(vk.r, n, sizeof(vk_vertex));
    if (!dst)
        return;
    memcpy(dst, v, n * sizeof(vk_vertex));
    vkr_draw_tris(vk.r, VKR_TOPO_TRIANGLES, n, 0);
}

/* GL's fan of four: its vertices 0 1 2 and 0 2 3 */
static const unsigned vk_fan[6] = { 0, 1, 2, 0, 2, 3 };

void rice_vk_draw_tris(void)
{
    const unsigned n = gRSP.numVertices;
    vk_vertex *v;
    unsigned i;

    RGL_Viewport(windowSetting.vpLeftW,
          windowSetting.uDisplayHeight - windowSetting.vpTopW - windowSetting.vpHeightW,
          windowSetting.vpWidthW, windowSetting.vpHeightW);
    if (!vk.r || !vk.prog || !n || n > 1000)
        return;
    use_program();
    /* written once, as the shader reads them, where the GPU reads them */
    v = (vk_vertex*)vkr_vertex_reserve(vk.r, n, sizeof(vk_vertex));
    if (!v)
        return;
    for (i = 0; i < n; i++)
    {
        const unsigned k = g_vtxIndex[i];
        const float *p = g_vtxProjected5[k];
        const uint8_t *c = g_oglVtxColors[k];
        vk_vertex *o = &v[i];
        o->pos[0] = p[0]; o->pos[1] = p[1]; o->pos[2] = p[2]; o->pos[3] = p[3];
        o->fog = p[4];
        o->col[0] = c[0] / 255.0f; o->col[1] = c[1] / 255.0f;
        o->col[2] = c[2] / 255.0f; o->col[3] = c[3] / 255.0f;
        o->tc0[0] = g_vtxBuffer[k].tcord[0].u; o->tc0[1] = g_vtxBuffer[k].tcord[0].v;
        o->tc1[0] = g_vtxBuffer[k].tcord[1].u; o->tc1[1] = g_vtxBuffer[k].tcord[1].v;
    }
    vkr_draw_tris(vk.r, VKR_TOPO_TRIANGLES, n, 0);
}

/* the 2D draws: in the whole window, culling off for them */
static void begin_2d(void)
{
    RGL_Viewport(0, 0, windowSetting.uDisplayWidth, windowSetting.uDisplayHeight);
    if (vk.r)
        vkr_enable(vk.r, VKR_CAP_CULL, 0);
}

static void end_2d(void)
{
    if (vk.r)
        vkr_enable(vk.r, VKR_CAP_CULL, vk.cull_on);
}

static void window_xy(vk_vertex *o, float x, float y)
{
    const float w = windowSetting.uDisplayWidth / 2.0f;
    const float h = windowSetting.uDisplayHeight / 2.0f;
    o->pos[0] = -1.0f + x / w;
    o->pos[1] = 1.0f - y / h;
    o->pos[3] = 1.0f;
    o->fog = rice_render.goes ? rice_render.toward[3] : 0.0f;
}

static void rect_tc(vk_vertex *o, const TLITVERTEX *s)
{
    o->tc0[0] = s->tcord[0].u; o->tc0[1] = s->tcord[0].v;
    o->tc1[0] = s->tcord[1].u; o->tc1[1] = s->tcord[1].v;
}

void rice_vk_draw_tex_rect(void)
{
    const TLITVERTEX *v = g_texRectTVtx;
    const float depth = -(v[3].z*2-1);
    vk_vertex q[6];
    unsigned i;

    begin_2d();
    for (i = 0; i < 6; i++)
    {
        /* GL's fan from the last vertex back to the first */
        const TLITVERTEX *s = &v[3 - vk_fan[i]];
        vk_vertex *o = &q[i];
        /* the colour as GL took it: the bytes as floats */
        o->col[0] = (float)s->r; o->col[1] = (float)s->g;
        o->col[2] = (float)s->b; o->col[3] = (float)s->a;
        rect_tc(o, s);
        window_xy(o, s->x, s->y);
        o->pos[2] = depth;
    }
    draw(q, 6);
    end_2d();
}

void rice_vk_draw_fill_rect(float x0, float y0, float x1, float y1, uint32_t color, float depth)
{
    float xs[4], ys[4], rgba[4];
    vk_vertex q[6];
    unsigned i;

    rgba[0] = ((color>>16)&0xFF)/255.0f;
    rgba[1] = ((color>>8)&0xFF)/255.0f;
    rgba[2] = (color&0xFF)/255.0f;
    rgba[3] = (color>>24)/255.0f;
    xs[0] = x0; ys[0] = y1;
    xs[1] = x1; ys[1] = y1;
    xs[2] = x1; ys[2] = y0;
    xs[3] = x0; ys[3] = y0;
    begin_2d();
    for (i = 0; i < 6; i++)
    {
        vk_vertex *o = &q[i];
        memcpy(o->col, rgba, sizeof(rgba));
        /* its texture coordinates' arrays off: GL's (0, 0) */
        o->tc0[0] = o->tc0[1] = o->tc1[0] = o->tc1[1] = 0.f;
        /* (x0,y1) (x1,y1) (x1,y0) (x0,y0), a fan */
        window_xy(o, xs[vk_fan[i]], ys[vk_fan[i]]);
        o->pos[2] = depth;
    }
    draw(q, 6);
    end_2d();
}

/* vertices 0 1 2 and 0 2 3 of g_texRectTVtx, each of the colour given:
 * GL's six */
static void draw_quad_2d(const float rgba[4])
{
    const TLITVERTEX *v = g_texRectTVtx;
    vk_vertex q[6];
    unsigned i;

    begin_2d();
    for (i = 0; i < 6; i++)
    {
        const TLITVERTEX *s = &v[vk_fan[i]];
        vk_vertex *o = &q[i];
        memcpy(o->col, rgba, 4 * sizeof(float));
        rect_tc(o, s);
        window_xy(o, s->x, s->y);
        o->pos[2] = -s->z;
    }
    draw(q, 6);
    end_2d();
}

void rice_vk_draw_simple_2d_texture(void)
{
    const uint32_t c = g_texRectTVtx[0].dcDiffuse;
    float rgba[4];
    rgba[0] = ((c>>16)&0xFF)/255.0f;
    rgba[1] = ((c>>8)&0xFF)/255.0f;
    rgba[2] = (c&0xFF)/255.0f;
    rgba[3] = (c>>24)/255.0f;
    draw_quad_2d(rgba);
}

void rice_vk_draw_sprite_r(const float color[4])
{
    draw_quad_2d(color);
}

/* ---- the window ---- */

static vkr_program *make_program(void)
{
    static const uint32_t formats[5] = {
        VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32_SFLOAT,
        VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32_SFLOAT
    };
    static const uint32_t offsets[5] = {
        RICE_VK_OFF_POS, RICE_VK_OFF_COLOR, RICE_VK_OFF_TC0, RICE_VK_OFF_TC1, RICE_VK_OFF_FOG
    };
    vkr_client_desc d;
    const uint32_t *words;
    uint32_t *vs;
    unsigned n = 0, i;
    vkr_program *p;

    memset(&d, 0, sizeof(d));
    words = rice_vk_vertex(&vk.spv, &n);
    if (!words)
        return NULL;
    /* the module's words last until it is written again */
    vs = (uint32_t*)malloc(n * sizeof(uint32_t));
    if (!vs)
        return NULL;
    memcpy(vs, words, n * sizeof(uint32_t));
    d.vs = vs;
    d.vs_words = n;
    d.fs = rice_vk_fragment(&vk.spv, &d.fs_words);
    d.write_fs = rice_vk_fragment_own;
    d.layout.stride = RICE_VK_VERTEX_STRIDE;
    d.layout.count = 5;
    for (i = 0; i < 5; i++)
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

/* Every pipeline Rice can draw with, at load (AGENTS.md: never one on the
 * draw path): each blend function, depth compare and write, and cull
 * mode. The only wait. */
static void prewarm(void)
{
    static const GLenum cmps[2] = { GL_LEQUAL, GL_ALWAYS };
    static const GLenum faces[3] = { GL_FRONT, GL_BACK, GL_FRONT_AND_BACK };
    unsigned b, d, c;

    vkr_enable(vk.r, VKR_CAP_DEPTH_TEST, 1);
    for (b = 0; b < VK_BLENDS; b++)
    {
        vkr_enable(vk.r, VKR_CAP_BLEND, b != 0);
        set_blend(vk_blends[b][0], vk_blends[b][1]);
        for (d = 0; d < 4; d++)
        {
            vkr_depth_write(vk.r, (int)(d & 1));
            vkr_depth_compare(vk.r, cmps[d >> 1] == GL_ALWAYS ? VKR_CMP_ALWAYS : VKR_CMP_LEQUAL);
            for (c = 0; c < 4; c++)
            {
                vkr_enable(vk.r, VKR_CAP_CULL, c != 0);
                vkr_cull(vk.r, vk_cull(c ? faces[c - 1] : GL_BACK));
                vkr_client_prewarm(vk.r, vk.prog);
            }
        }
    }
    vkr_client_prewarm_wait(vk.r);
}

/* a record of a combiner of its own: its ops in range, no FILL or COPY */
static int own_record(const uint32_t *rec)
{
    const uint32_t known = 0xffu | RICE_VK_FOG | RICE_VK_ALPHA;
    unsigned k;
    if (rec[RICE_VK_KEY - 1] & ~known)
        return 0;
    for (k = 0; k < 16 && rec[k] < 2 * RICE_VK_INPUTS; k++)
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
        int key[RICE_VK_KEY];
        unsigned b, k;
        uint32_t bits;
        vk_own *o;
        /* another game's: kept as it is, made if this one draws with it */
        if (!(rec[RICE_VK_KEY + 1] & vk.game_bit) || !own_record(rec))
            continue;
        for (k = 0; k < RICE_VK_KEY; k++)
            key[k] = (int)rec[k];
        vk.cur = NULL;
        if (!(o = own_find(key)))
            continue;
        o->blends |= rec[RICE_VK_KEY] & ((1u << VK_BLENDS) - 1);
        o->games |= rec[RICE_VK_KEY + 1];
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
    vk.cur = NULL;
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
                if (!memcmp(records + (size_t)k * VK_RECORD_WORDS, o->key, RICE_VK_KEY * 4))
                    rec = records + (size_t)k * VK_RECORD_WORDS;
            if (!rec)
            {
                rec = records + (size_t)n++ * VK_RECORD_WORDS;
                for (k = 0; k < RICE_VK_KEY; k++)
                    rec[k] = (uint32_t)o->key[k];
                rec[RICE_VK_KEY] = rec[RICE_VK_KEY + 1] = 0;
            }
            rec[RICE_VK_KEY] |= o->blends;
            rec[RICE_VK_KEY + 1] |= o->games;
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
    unsigned u;
    vk.blend_on = vk.cull_on = vk.scissor_on = vk.offset_on = vk.depth_on = 0;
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
    vk_clear_depth(1.0);
    vkr_color_mask(vk.r, 1, 1);
    vkr_scissor(vk.r, 0, 0, (int)vk.w, (int)vk.h);
    vkr_viewport(vk.r, 0, 0, (int)vk.w, (int)vk.h);
    vk.active = 0;
    for (u = 0; u < VK_UNITS; u++)
    {
        vk.bound[u] = 0;
        bind_unit(u);
    }
    memset(vk.ops, 0, sizeof(vk.ops));
    vk.flags = 0;
    memset(&vk.values, 0, sizeof(vk.values));
}

static void vk_target(GLuint tex, unsigned w, unsigned h, unsigned made[2])
{
    if (!vk.r)
        return;
    /* (of the frame's own channel order: the pipelines are the same) */
    if (tex && !made[0])
        vkr_texture_init(vk.r, tex, VKR_FMT_RGBA8, 1, w, h, 0, 1, NULL, 0);
    image_target_vk(vk.r, tex, vk.fbo, w, h, made);
}

static void vk_target_delete(unsigned made[2])
{
    if (vk.r)
        image_target_vk_delete(vk.r, made);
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

/* the table on Vulkan */
static const rice_gl_calls vk_calls = {
    vk_enable, vk_disable, vk_is_enabled, vk_depth_mask, vk_depth_func, vk_polygon_offset,
    vk_clear_color, vk_clear_depth, vk_clear, vk_cull_face, vk_scissor, vk_blend_func, vk_blend_color, vk_viewport,
    vk_active_texture, vk_bind_texture, vk_tex_parameteri, vk_get_tex_parameteriv,
    vk_target, vk_target_delete
};

int rice_vk_open(void)
{
    vkr_shader_config cfg;
    const unsigned w = windowSetting.uDisplayWidth ? windowSetting.uDisplayWidth : 320;
    const unsigned h = windowSetting.uDisplayHeight ? windowSetting.uDisplayHeight : 240;

    if (vk.r)
    {
        /* a new size: the frame made again, the pipelines and GL's state
         * as they are (a GL context keeps its own) */
        if (vk.w != w || vk.h != h)
            return make_frame(w, h);
        return 1;
    }
    /* Rice's GL state from here on kept here */
    rice_gl = vk_calls;
    if (!vk.spv_ready)
    {
        if (!spv_init(&vk.spv))
            return 0;
        vk.spv_ready = 1;
    }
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
        return 0;
    }
    memset(vk.tex, 0, sizeof(vk.tex));
    memset(vk.own, 0, sizeof(vk.own));
    vk.n_own = 0;
    vk.cur = NULL;
    vk.own_dirty = 0;
    vk.n_spare = 0;
    vk.color = vk.zbuf = vk.fbo = 0;
    vk.prog = make_program();
    vk.none = vkr_texture_new(vk.r);
    if (!vk.prog || !vk.none || !make_frame(w, h))
    {
        rice_vk_close();
        return 0;
    }
    {
        /* GL's unbound texture: black, opaque */
        static const uint8_t black[4] = { 0, 0, 0, 255 };
        vkr_texture_init(vk.r, vk.none, VKR_FMT_BGRA8, 1, 1, 1, 0, 1, black, sizeof(black));
        vkr_texture_params(vk.r, vk.none, VKR_FILTER_NEAREST, VKR_FILTER_NEAREST, 0,
              VKR_WRAP_CLAMP, VKR_WRAP_CLAMP, 0.f, 1.f);
    }
    prewarm();
    records_load();
    reset_state();
    return 1;
}

void rice_vk_close(void)
{
    unsigned i;
    if (!vk.r)
        return;
    for (i = 0; i < vk.n_spare; i++)
        vkr_texture_delete(vk.r, vk.spare[i]);
    vk.n_spare = 0;
    for (i = 0; i < vk.n_own; i++)
        vkr_program_delete(vk.r, vk.own[vk.own_order[i]].p);
    if (vk.prog)
        vkr_program_delete(vk.r, vk.prog);
    cache_save();
    memset(vk.own, 0, sizeof(vk.own));
    vk.n_own = 0;
    vk.cur = NULL;
    vk.r = NULL;
    vk.prog = NULL;
    vk.color = vk.zbuf = vk.fbo = vk.none = 0;
    vk.w = vk.h = 0;
    rice_gl = gl_calls;
}

void rice_vk_swap(void)
{
    if (!vk.r)
        return;
    /* the window: what is presented, the frame as it is now */
    vkr_blit(vk.r, vk.fbo, 0, 0, 0, (int)vk.w, (int)vk.h, 0, 0, (int)vk.w, (int)vk.h, 1, 0, 0);
}

void rice_vk_present(void)
{
    if (vk.r)
        vkr_present(vk.r);
}

#else

/* without GLideN64's renderer rice_vulkan stays 0: nothing reaches these */
int  rice_vk_open(void) { return 0; }
void rice_vk_close(void) { }
void rice_vk_swap(void) { }
void rice_vk_present(void) { }
GLuint rice_vk_texture_new(unsigned w, unsigned h) { (void)w; (void)h; return 0; }
void rice_vk_texture_upload(GLuint tex, unsigned w, unsigned h, const void *texels)
{
    (void)tex; (void)w; (void)h; (void)texels;
}
void rice_vk_texture_delete(GLuint tex) { (void)tex; }
void rice_vk_cycle_fill(void) { }
void rice_vk_cycle_copy(float alpha_ref) { (void)alpha_ref; }
void rice_vk_cycle_combine(const int ops[16], int flags, int fog, int alpha_test, float alpha_ref)
{
    (void)ops; (void)flags; (void)fog; (void)alpha_test; (void)alpha_ref;
}
void rice_vk_draw_tris(void) { }
void rice_vk_draw_tex_rect(void) { }
void rice_vk_draw_fill_rect(float x0, float y0, float x1, float y1, uint32_t color, float depth)
{
    (void)x0; (void)y0; (void)x1; (void)y1; (void)color; (void)depth;
}
void rice_vk_draw_simple_2d_texture(void) { }
void rice_vk_draw_sprite_r(const float color[4]) { (void)color; }

#endif
