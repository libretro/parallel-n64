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
/* Rice on Vulkan: what it asks of GL, drawn through GLideN64's Vulkan
 * renderer (vk_renderer.h) on the frontend's device. C89.
 *
 * The GL calls Rice makes for its state go through a table (rice_gl):
 * on Vulkan the state is kept here as GL keeps it and handed to the
 * renderer; the draws, textures and combiner come here where rice_vulkan
 * is set. The frame is drawn into a framebuffer of the window's size with
 * GL's orientation, rows bottom up, and copied to the window at each
 * buffer swap. */
#ifndef RICE_VK_H
#define RICE_VK_H

#include <stdint.h>
#include <boolean.h>

#include "osal_opengl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Rice runs on Vulkan: set before its window opens */
extern int rice_vulkan;
/* the core option: on GL, one program for every combiner built with the
 * renderer, drawing each combiner whose own is not ready (RiceCombiner.c).
 * Read before the window opens. */
extern int rice_shared_shader;

#ifdef HAVE_GLIDEN64
#define RICE_VK(call) do { if (rice_vulkan) { call; return; } } while (0)
#define RICE_ON_VK rice_vulkan
#else
#define RICE_VK(call) do { } while (0)
#define RICE_ON_VK 0
#endif

/* GL's calls Rice makes for its state, through a table: glsm's, or on
 * Vulkan the state kept here. A call through it is one instruction, as
 * the direct call was. A capability is named without its GL_
 * (RGL_Enable(BLEND)): glsm's index of it is what is passed. */
#if defined(__GNUC__) && !defined(_WIN32)
#define RICE_HIDDEN __attribute__((visibility("hidden")))
#else
#define RICE_HIDDEN
#endif

typedef struct rice_gl_calls
{
    void (*enable)(GLenum cap);
    void (*disable)(GLenum cap);
    GLboolean (*is_enabled)(GLenum cap);
    void (*depth_mask)(GLboolean flag);
    void (*depth_func)(GLenum func);
    void (*polygon_offset)(GLfloat factor, GLfloat units);
    void (*clear_color)(GLclampf r, GLclampf g, GLclampf b, GLclampf a);
    void (*clear_depth)(GLdouble depth);
    void (*clear)(GLbitfield mask);
    void (*cull_face)(GLenum mode);
    void (*scissor)(GLint x, GLint y, GLsizei w, GLsizei h);
    void (*blend_func)(GLenum s, GLenum d);
    void (*blend_color)(GLclampf r, GLclampf g, GLclampf b, GLclampf a);
    void (*viewport)(GLint x, GLint y, GLsizei w, GLsizei h);
    void (*active_texture)(GLenum unit);
    void (*bind_texture)(GLenum target, GLuint tex);
    void (*tex_parameteri)(GLenum target, GLenum pname, GLint param);
    void (*get_tex_parameteriv)(GLenum target, GLenum pname, GLint *params);
    /* what follows is drawn to @tex, of @w by @h, and a depth of its own;
     * @made is what that takes, made the first time. @tex 0: the frame */
    void (*target)(GLuint tex, unsigned w, unsigned h, unsigned made[2]);
    void (*target_delete)(unsigned made[2]);
} rice_gl_calls;

extern RICE_HIDDEN rice_gl_calls rice_gl;

#define RGL_Enable(cap)            rice_gl.enable(SGL_##cap)
#define RGL_Disable(cap)           rice_gl.disable(SGL_##cap)
#define RGL_IsEnabled(cap)         rice_gl.is_enabled(SGL_##cap)
#define RGL_DepthMask(f)           rice_gl.depth_mask(f)
#define RGL_DepthFunc(f)           rice_gl.depth_func(f)
#define RGL_PolygonOffset(f, u)    rice_gl.polygon_offset((f), (u))
#define RGL_ClearColor(r, g, b, a) rice_gl.clear_color((r), (g), (b), (a))
#define RGL_ClearDepth(d)          rice_gl.clear_depth(d)
#define RGL_Clear(mask)            rice_gl.clear(mask)
#define RGL_CullFace(f)            rice_gl.cull_face(f)
#define RGL_Scissor(x, y, w, h)    rice_gl.scissor((x), (y), (w), (h))
#define RGL_BlendFunc(s, d)        rice_gl.blend_func((s), (d))
#define RGL_BlendColor(r, g, b, a) rice_gl.blend_color((r), (g), (b), (a))
#define RGL_Viewport(x, y, w, h)   rice_gl.viewport((x), (y), (w), (h))
#define RGL_ActiveTexture(u)       rice_gl.active_texture(u)
#define RGL_BindTexture(t, tex)    rice_gl.bind_texture((t), (tex))
#define RGL_TexParameteri(t, p, v) rice_gl.tex_parameteri((t), (p), (v))
#define RGL_GetTexParameteriv(t, p, v) rice_gl.get_tex_parameteriv((t), (p), (v))
#define RGL_Target(t, w, h, m)     rice_gl.target((t), (w), (h), (m))
#define RGL_TargetDelete(m)        rice_gl.target_delete(m)

/* the window opened (RiceGC_Initialize), or closed */
int  rice_vk_open(void);
void rice_vk_close(void);
/* the buffer swap: the frame drawn, to the window */
void rice_vk_swap(void);
/* the frame last swapped, to the frontend */
void rice_vk_present(void);

/* a texture of @w by @h (Rice's, BGRA in memory), its texels, gone */
GLuint rice_vk_texture_new(unsigned w, unsigned h);
void rice_vk_texture_upload(GLuint tex, unsigned w, unsigned h, const void *texels);
void rice_vk_texture_delete(GLuint tex);

/* the combiner's cycle (RiceCombiner_InitMode), its values taken now */
void rice_vk_cycle_fill(void);
void rice_vk_cycle_copy(float alpha_ref);
void rice_vk_cycle_combine(const int ops[16], int flags, int fog, int alpha_test, float alpha_ref);

/* RiceGLDraw.h's draws */
void rice_vk_draw_tris(void);
void rice_vk_draw_tex_rect(void);
void rice_vk_draw_fill_rect(float x0, float y0, float x1, float y1, uint32_t color, float depth);
void rice_vk_draw_simple_2d_texture(void);
void rice_vk_draw_sprite_r(const float color[4]);

#ifdef __cplusplus
}
#endif

#endif
