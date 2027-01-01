/* glN64 on Vulkan: what it asks of GL, drawn through GLideN64's Vulkan
 * renderer (vk_renderer.h) on the frontend's device. C89.
 *
 * The GL calls glN64 makes go through a table (gln64_gl): glsm's, or on
 * Vulkan this file's, which keep the state as GL keeps it (its vertex
 * attributes and arrays, the uniforms of the program in use, the
 * textures) and hand each draw to the renderer as GL would have drawn it.
 * Its shaders are compiled nowhere: one program draws every combiner
 * (gln64VkShaders.h), and every pipeline it can draw with is built at
 * load. The frame is drawn into a framebuffer of the window's size with
 * GL's orientation, rows bottom up, and copied to the window at each
 * buffer swap. */
#ifndef GLN64_VK_H
#define GLN64_VK_H

#include <stdint.h>
#include <boolean.h>
#include <glsm/glsmsym.h>

#ifdef __cplusplus
extern "C" {
#endif

/* glN64 runs on Vulkan: set before it starts */
extern int gln64_vulkan;
/* the core option: on GL, one program for every combiner built at load,
 * drawing each combiner whose own is not ready (ShaderCombiner.c). Read
 * before the window opens. */
extern int gln64_shared_shader;
/* the option for the RDP's own texture filter, read at glN64's start */
extern int gln64_three_point;

#ifdef HAVE_GLIDEN64
#define GLN64_ON_VK gln64_vulkan
#else
#define GLN64_ON_VK 0
#endif

#if defined(__GNUC__) && !defined(_WIN32)
#define GLN64_HIDDEN __attribute__((visibility("hidden")))
#else
#define GLN64_HIDDEN
#endif

/* GL's calls glN64 makes, through a table: glsm's, or on Vulkan the state
 * kept here. A call through it is one instruction, as the direct call
 * was. A capability is named without its GL_ (GLN_Enable(BLEND)): glsm's
 * index of it is what is passed. */
typedef struct gln64_gl_calls
{
   void (*enable)(GLenum cap);
   void (*disable)(GLenum cap);
   void (*depth_mask)(GLboolean flag);
   void (*depth_func)(GLenum func);
   void (*depth_range)(GLclampd n, GLclampd f);
   void (*polygon_offset)(GLfloat factor, GLfloat units);
   void (*clear_color)(GLclampf r, GLclampf g, GLclampf b, GLclampf a);
   void (*clear)(GLbitfield mask);
   void (*cull_face)(GLenum mode);
   void (*scissor)(GLint x, GLint y, GLsizei w, GLsizei h);
   void (*blend_func)(GLenum s, GLenum d);
   void (*blend_color)(GLclampf r, GLclampf g, GLclampf b, GLclampf a);
   void (*viewport)(GLint x, GLint y, GLsizei w, GLsizei h);
   void (*line_width)(GLfloat w);
   void (*active_texture)(GLenum unit);
   void (*bind_texture)(GLenum target, GLuint tex);
   void (*tex_parameteri)(GLenum target, GLenum pname, GLint param);
   void (*tex_image_2d)(GLenum target, GLint level, GLint internal, GLsizei w, GLsizei h,
         GLint border, GLenum format, GLenum type, const GLvoid *pixels);
   void (*gen_textures)(GLsizei n, GLuint *tex);
   void (*delete_textures)(GLsizei n, const GLuint *tex);
   void (*pixel_storei)(GLenum pname, GLint param);
   void (*uniform1i)(GLint loc, GLint v);
   void (*uniform1f)(GLint loc, GLfloat v);
   void (*uniform2f)(GLint loc, GLfloat a, GLfloat b);
   void (*uniform4fv)(GLint loc, GLsizei n, const GLfloat *v);
   void (*enable_attrib_array)(GLuint index);
   void (*disable_attrib_array)(GLuint index);
   void (*attrib_pointer)(GLuint index, GLint size, GLenum type, GLboolean norm,
         GLsizei stride, const GLvoid *ptr);
   void (*attrib4f)(GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w);
   void (*attrib4fv)(GLuint index, const GLfloat *v);
   void (*draw_arrays)(GLenum mode, GLint first, GLsizei count);
   void (*draw_elements)(GLenum mode, GLsizei count, GLenum type, const GLvoid *indices);
   /* what follows is drawn to @tex, of @w by @h, and a depth of its own;
    * @made is what that takes, made the first time. @tex 0: the picture */
   void (*target)(GLuint tex, GLsizei w, GLsizei h, unsigned made[2]);
   void (*target_delete)(unsigned made[2]);
} gln64_gl_calls;

extern GLN64_HIDDEN gln64_gl_calls gln64_gl;

#define GLN_Enable(cap)                 gln64_gl.enable(SGL_##cap)
#define GLN_Disable(cap)                gln64_gl.disable(SGL_##cap)
#define GLN_DepthMask(f)                gln64_gl.depth_mask(f)
#define GLN_DepthFunc(f)                gln64_gl.depth_func(f)
#define GLN_DepthRange(n, f)            gln64_gl.depth_range((n), (f))
#define GLN_PolygonOffset(f, u)         gln64_gl.polygon_offset((f), (u))
#define GLN_ClearColor(r, g, b, a)      gln64_gl.clear_color((r), (g), (b), (a))
#define GLN_Clear(mask)                 gln64_gl.clear(mask)
#define GLN_CullFace(f)                 gln64_gl.cull_face(f)
#define GLN_Scissor(x, y, w, h)         gln64_gl.scissor((x), (y), (w), (h))
#define GLN_BlendFunc(s, d)             gln64_gl.blend_func((s), (d))
#define GLN_BlendColor(r, g, b, a)      gln64_gl.blend_color((r), (g), (b), (a))
#define GLN_Viewport(x, y, w, h)        gln64_gl.viewport((x), (y), (w), (h))
#define GLN_LineWidth(w)                gln64_gl.line_width(w)
#define GLN_ActiveTexture(u)            gln64_gl.active_texture(u)
#define GLN_BindTexture(t, tex)         gln64_gl.bind_texture((t), (tex))
#define GLN_TexParameteri(t, p, v)      gln64_gl.tex_parameteri((t), (p), (v))
#define GLN_TexImage2D(t, l, i, w, h, b, f, ty, p) gln64_gl.tex_image_2d((t), (l), (i), (w), (h), (b), (f), (ty), (p))
#define GLN_GenTextures(n, t)           gln64_gl.gen_textures((n), (t))
#define GLN_DeleteTextures(n, t)        gln64_gl.delete_textures((n), (t))
#define GLN_PixelStorei(p, v)           gln64_gl.pixel_storei((p), (v))
#define GLN_Uniform1i(l, v)             gln64_gl.uniform1i((l), (v))
#define GLN_Uniform1f(l, v)             gln64_gl.uniform1f((l), (v))
#define GLN_Uniform2f(l, a, b)          gln64_gl.uniform2f((l), (a), (b))
#define GLN_Uniform4fv(l, n, v)         gln64_gl.uniform4fv((l), (n), (v))
#define GLN_EnableVertexAttribArray(i)  gln64_gl.enable_attrib_array(i)
#define GLN_DisableVertexAttribArray(i) gln64_gl.disable_attrib_array(i)
#define GLN_VertexAttribPointer(i, s, t, n, st, p) gln64_gl.attrib_pointer((i), (s), (t), (n), (st), (p))
#define GLN_VertexAttrib4f(i, x, y, z, w) gln64_gl.attrib4f((i), (x), (y), (z), (w))
#define GLN_VertexAttrib4fv(i, v)       gln64_gl.attrib4fv((i), (v))
#define GLN_DrawArrays(m, f, c)         gln64_gl.draw_arrays((m), (f), (c))
#define GLN_DrawElements(m, c, t, i)    gln64_gl.draw_elements((m), (c), (t), (i))
#define GLN_Target(t, w, h, m)          gln64_gl.target((t), (w), (h), (m))
#define GLN_TargetDelete(m)             gln64_gl.target_delete(m)

/* The window opened (OGL_Start): on Vulkan the table is this file's from
 * here on, the renderer made where the frontend's device is there yet */
void gln64_vk_open(void);
/* ROM close: what was made on the device let go */
void gln64_vk_close(void);
/* the buffer swap: the frame drawn, to the window */
void gln64_vk_swap(void);
/* the frame last swapped, to the frontend */
void gln64_vk_present(void);
/* The program in use: the combiner's ops (4 stages of A, B, C, D, each
 * one of Combiner.h's inputs) and gln64VkValues.h's flags. Its own
 * program, made behind the shared one where it is first used, is kept at
 * @own's place (0 before it is looked for). */
void gln64_vk_use(const int ops[16], int flags, int *own);
/* the levels of the texture whose level 0 is uploaded next */
void gln64_vk_texture_levels(unsigned levels);
/* Room in the ring to decode a texture level into, passed to
 * GLN_TexImage2D as its pixels with no copy; NULL where it does not fit */
void *gln64_vk_texture_lend(size_t bytes);
/* the most the device filters a texture across */
float gln64_vk_max_anisotropy(void);

#ifdef __cplusplus
}
#endif

#endif
