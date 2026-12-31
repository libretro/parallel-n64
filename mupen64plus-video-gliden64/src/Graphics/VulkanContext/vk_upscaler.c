#include <string.h>
#include <math.h>

#include <libretro.h>
#include <temporal_upscaler.h>

#include "vk_upscaler.h"
#include "../D3DContext/dx_quads.h"
#include "../../Types.h"
#include "../../Config.h"
#include "../../VI.h"
#include "../../gSP.h"
#include "../../DisplayWindow.h"

extern u32 screen_width;
extern u32 screen_height;

/* The triangles of a frame there is room for from load on: a frame of
 * more grows it, once */
#define UP_FRAME_TRIANGLES 4096

/* Behind this w a vertex has no place on screen */
#define UP_NEAR_W 0.0625f

/* and as many screens to a side of its middle nothing is seen of what is there */
#define UP_ASIDE 2.0f

static const struct retro_hw_render_upscaler_interface *up_iface;
static struct retro_hw_upscaler_request up_request;
static rdp_upscaler_t *up_geometry;
static bool up_on;
static bool up_reset_pending = true;
/* nothing is shown of the frame being run */
static bool up_hidden;
/* frames are drawn that were before (a state was loaded), and what was drawn
 * of the last shown */
static bool up_drawn_again;
static uint64_t up_drawn_shown;
static unsigned up_factor;
/* the frames the factor was chosen for */
static unsigned up_native_width;
static unsigned up_native_height;

/* the options it overrides while it draws, as the user has them */
static struct
{
   u32 native_res_factor;
   u32 multisampling;
   u32 fxaa;
   u32 overscan;
} up_saved;

static struct
{
   uint32_t address;
   uint32_t stride;
   int size_log2;
   bool valid;
} up_color;

static struct
{
   uint32_t address;
   uint32_t stride;
   int size_log2;
   unsigned width, height;
   float scale;
   float map[4];
   unsigned texture;
   bool valid;
} up_shown;

void gliden64_upscaler_set_interface(const struct retro_hw_render_upscaler_interface *iface)
{
   up_iface         = iface;
   up_reset_pending = true;
   /* at load, not at the first frame drawn for it; with room for the
    * triangles of a frame, so that drawing one allocates nothing */
   if (iface && !up_geometry)
   {
      up_geometry = rdp_upscaler_new();
      if (up_geometry)
         rdp_upscaler_reserve(up_geometry, UP_FRAME_TRIANGLES);
   }
}

bool gliden64_upscaler_active(void)
{
   return up_on;
}

bool gliden64_upscaler_offered(void)
{
   return up_iface != NULL;
}

void gliden64_upscaler_reset(void)
{
   up_reset_pending = true;
}

void gliden64_upscaler_hide(bool hidden)
{
   up_hidden = hidden;
}

void gliden64_upscaler_state_saved(const void *state)
{
   if (up_on)
      rdp_upscaler_state_saved(up_geometry, state, 0);
}

void gliden64_upscaler_state_loaded(const void *state)
{
   if (!up_on)
      return;
   rdp_upscaler_state_loaded(up_geometry, state, NULL);
   up_drawn_again = true;
   /* (it says which image is drawn into with the next draw) */
   up_color.valid = false;
}

void gliden64_upscaler_from_memory(bool from)
{
   if (up_on)
      rdp_upscaler_ignore(up_geometry, from && up_hidden);
}

bool gliden64_upscaler_passes(unsigned address, unsigned stride, int size_log2,
      unsigned width, unsigned height, bool *same)
{
   rdp_upscaler_framebuffer_t fb;
   uint64_t drawn;
   *same = false;
   if (!up_on || size_log2 < 1)
      return false;
   memset(&fb, 0, sizeof(fb));
   fb.origin    = address;
   fb.stride    = stride;
   fb.size_log2 = (unsigned)size_log2;
   fb.width     = width;
   fb.height    = height;
   if (up_hidden)
   {
      rdp_upscaler_pass_over(up_geometry, &fb);
      return true;
   }
   /* (of no use before a state is loaded: then each frame is drawn once) */
   if (!up_drawn_again)
      return false;
   drawn = rdp_upscaler_drawn(up_geometry, &fb);
   *same = !up_reset_pending && drawn == up_drawn_shown && (drawn >> 32) != 0;
   up_drawn_shown = drawn;
   return false;
}

/* It takes the frame as drawn: at the size chosen for it, without
 * anti-aliasing or a border of the core's own */
static bool upscaler_override(void)
{
   bool changed = false;
   if (config.frameBufferEmulation.nativeResFactor != 0)
   {
      up_saved.native_res_factor                = config.frameBufferEmulation.nativeResFactor;
      config.frameBufferEmulation.nativeResFactor = 0;
      changed                                   = true;
   }
   if (config.video.multisampling != 0)
   {
      up_saved.multisampling     = config.video.multisampling;
      config.video.multisampling = 0;
      changed                    = true;
   }
   if (config.video.fxaa != 0)
   {
      up_saved.fxaa     = config.video.fxaa;
      config.video.fxaa = 0;
      changed           = true;
   }
   if (config.frameBufferEmulation.enableOverscan != 0)
   {
      up_saved.overscan                          = config.frameBufferEmulation.enableOverscan;
      config.frameBufferEmulation.enableOverscan = 0;
      changed                                    = true;
   }
   return changed;
}

/* Whether that changed what is drawn */
static bool upscaler_restore(void)
{
   const bool changed = up_saved.native_res_factor != 0 || up_saved.multisampling != 0
         || up_saved.fxaa != 0 || up_saved.overscan != 0;
   config.frameBufferEmulation.nativeResFactor = up_saved.native_res_factor;
   config.video.multisampling                  = up_saved.multisampling;
   config.video.fxaa                           = up_saved.fxaa;
   config.frameBufferEmulation.enableOverscan  = up_saved.overscan;
   memset(&up_saved, 0, sizeof(up_saved));
   return changed;
}

/* Whether the window has that size, and is not about to have another */
static bool upscaler_window_is(unsigned width, unsigned height)
{
   return !g_window.resizeWindow && g_window.width == width && g_window.height == height
         && g_window.screenWidth == width && g_window.screenHeight == height;
}

/* Halton (2, 3) over the frames the ratio of the sizes wants: at least
 * 8, at most 64 */
static unsigned upscaler_jitter_phase(void)
{
   float ratio;
   unsigned phase;
   if (!up_native_width || !up_factor)
      return 8;
   ratio = (float)up_request.output_width / (float)(up_native_width * up_factor);
   phase = (unsigned)ceil(8.0f * ratio * ratio);
   return phase < 8 ? 8 : phase > 64 ? 64 : phase;
}

bool gliden64_upscaler_poll(void)
{
   bool on         = false;
   unsigned factor = 0;
   bool resize     = false;

   /* (one picture a frame: not the two of stereoscopic 3D) */
   if (     up_iface && up_geometry
         && config.stereo.mode == stereoOff
         && VI.width != 0 && VI.height != 0
         && up_iface->get_request(up_iface->handle, &up_request))
   {
      rdp_upscaler_range_t range;
      range.want_width = up_request.render_width;
      range.min_width  = up_request.min_render_width;
      range.min_height = up_request.min_render_height;
      range.max_width  = up_request.max_render_width;
      range.max_height = up_request.max_render_height;
      factor = rdp_upscaler_factor(&range, VI.width, VI.height,
            up_on ? up_factor : 0, up_native_width, up_native_height);
      on     = factor != 0;
   }

   if (on)
   {
      unsigned width, height;
      if (     !up_on || factor != up_factor
            || VI.width != up_native_width || VI.height != up_native_height)
         up_reset_pending = true;
      up_factor        = factor;
      up_native_width  = VI.width;
      up_native_height = VI.height;
      width            = up_native_width * up_factor;
      height           = up_native_height * up_factor;
      if (upscaler_override())
         resize = true;
      /* The window is made again for another size only. The size it has,
       * through another factor (320x240 by 8, then 640x480 by 4), is the
       * VI's own change: what is drawn is scaled to it, nothing made again. */
      if (!upscaler_window_is(width, height))
         resize = true;
      if (!up_on)
         up_reset_pending = true;
      if (resize)
      {
         gli_window_set_size_now(width, height);
         up_reset_pending = true;
      }
   }
   else if (up_on)
   {
      if (upscaler_restore() || !upscaler_window_is(screen_width, screen_height))
         gli_window_set_size_now(screen_width, screen_height);
      up_shown.valid   = false;
   }
   up_on = on;

   if (up_geometry)
   {
      /* (it says so itself with the next frame it resolves) */
      rdp_upscaler_configure(up_geometry, on, upscaler_jitter_phase(), on && up_reset_pending);
      if (on && up_reset_pending)
      {
         up_drawn_again   = false;
         up_drawn_shown   = 0;
         up_color.valid   = false;
         up_reset_pending = false;
      }
   }
   return on;
}

void gliden64_upscaler_close(void)
{
   if (up_on)
      upscaler_restore();
   if (up_geometry)
      rdp_upscaler_free(up_geometry);
   up_geometry      = NULL;
   up_iface         = NULL;
   up_on            = false;
   up_factor        = 0;
   up_native_width  = 0;
   up_native_height = 0;
   up_reset_pending = true;
   up_color.valid   = false;
   up_shown.valid   = false;
}

void gliden64_upscaler_color_image(uint32_t address, uint32_t stride, int size_log2)
{
   if (!up_on)
      return;
   if (     up_color.valid && up_color.address == address
         && up_color.stride == stride && up_color.size_log2 == size_log2)
      return;
   up_color.address   = address;
   up_color.stride    = stride;
   up_color.size_log2 = size_log2;
   up_color.valid     = true;
   rdp_upscaler_set_color_image(up_geometry, address, stride, size_log2);
}

/* A vertex, where the shader puts it: x, y in native pixels of the color
 * image, z 0 near to 1, and its w */
typedef struct up_vertex
{
   float x, y, z, w;
} up_vertex;

static void upscaler_vertex(const SPVertex *v, up_vertex *out)
{
   /* (as the vertex shader: screen coordinates, when given those) */
   if (v->modify & 0xff)
   {
      out->x = v->x * v->w;
      out->y = v->y * v->w;
   }
   else
   {
      out->x = v->x;
      out->y = v->y;
   }
   out->z = (v->modify & 0xff00) ? v->z * v->w : v->z;
   out->w = v->w;
}

/* Clip space to native pixels; @v->w at least UP_NEAR_W */
static void upscaler_project(const up_vertex *v, bool screen, const gliden64_upscaler_view *view,
      float *xyz)
{
   float nx, ny, z;
   if (screen)
   {
      nx = v->x / v->w * view->screen_scale[0] - 1.0f;
      ny = v->y / v->w * view->screen_scale[1] + 1.0f;
   }
   else
   {
      nx = v->x / v->w;
      ny = v->y / v->w;
   }
   /* (GL's -1 to 1) */
   z = (v->z / v->w) * 0.5f + 0.5f;
   xyz[0] = (view->viewport[0] + (nx + 1.0f) * 0.5f * view->viewport[2]) / view->scale;
   xyz[1] = (view->viewport[1] + (1.0f - ny) * 0.5f * view->viewport[3]) / view->scale;
   /* (past 0 or 1 as it may be: a floor that goes on under the eye is cut far
    * nearer than the near plane, and held to 0 there all of it would be at
    * another depth. Its pixels are held to what there is.) */
   xyz[2] = z;
}

/* The weights of the second and third vertex over w, and 1 over w, as
 * planes over the native pixels: the triangle whole, in homogeneous
 * coordinates, where a vertex behind the eye is as good as any. A pixel
 * (x, y) with weights b has (x w, y w, w) = b N, the rows of N the
 * vertices': b / w = (x, y, 1) inverse(N). */
static bool upscaler_planes(const up_vertex *v, bool screen, const gliden64_upscaler_view *view,
      double *planes)
{
   double n[3][3], inv[3][3], det, m;
   unsigned i, k;

   for (i = 0; i < 3; i++)
   {
      double x = v[i].x, y = v[i].y, w = v[i].w;
      if (screen)
      {
         x = x * view->screen_scale[0] - w;
         y = y * view->screen_scale[1] + w;
      }
      /* native x = (viewport x + (x / w + 1) / 2 * width) / scale, times w */
      n[i][0] = (view->viewport[0] * w + (x + w) * 0.5 * view->viewport[2]) / view->scale;
      n[i][1] = (view->viewport[1] * w + (w - y) * 0.5 * view->viewport[3]) / view->scale;
      n[i][2] = w;
   }
   /* (of order one, whatever the game's units) */
   m = 0.0;
   for (i = 0; i < 3; i++)
      if (fabs(n[i][2]) > m)
         m = fabs(n[i][2]);
   if (m == 0.0)
      return false;
   for (i = 0; i < 3; i++)
      for (k = 0; k < 3; k++)
         n[i][k] /= m;

   inv[0][0] = n[1][1] * n[2][2] - n[1][2] * n[2][1];
   inv[0][1] = n[0][2] * n[2][1] - n[0][1] * n[2][2];
   inv[0][2] = n[0][1] * n[1][2] - n[0][2] * n[1][1];
   inv[1][0] = n[1][2] * n[2][0] - n[1][0] * n[2][2];
   inv[1][1] = n[0][0] * n[2][2] - n[0][2] * n[2][0];
   inv[1][2] = n[0][2] * n[1][0] - n[0][0] * n[1][2];
   inv[2][0] = n[1][0] * n[2][1] - n[1][1] * n[2][0];
   inv[2][1] = n[0][1] * n[2][0] - n[0][0] * n[2][1];
   inv[2][2] = n[0][0] * n[1][1] - n[0][1] * n[1][0];
   det = n[0][0] * inv[0][0] + n[0][1] * inv[1][0] + n[0][2] * inv[2][0];
   if (fabs(det) < 1e-12)
      return false;

   /* c, cx, cy of each: column i of the inverse is vertex i's weight */
   for (i = 0; i < 2; i++)
   {
      planes[3 * i]     = inv[2][i + 1] / det;
      planes[3 * i + 1] = inv[0][i + 1] / det;
      planes[3 * i + 2] = inv[1][i + 1] / det;
   }
   planes[6] = (inv[2][0] + inv[2][1] + inv[2][2]) / det;
   planes[7] = (inv[0][0] + inv[0][1] + inv[0][2]) / det;
   planes[8] = (inv[1][0] + inv[1][1] + inv[1][2]) / det;
   return true;
}

static void upscaler_keep(const float *xyz, const double *planes, const gliden64_upscaler_view *view,
      uint64_t signature, uint32_t texels, const rdp_upscaler_texture_t *texture, const uint32_t *shade,
      unsigned flags)
{
   if (view->cull)
   {
      /* as the rasterizer: counter-clockwise is the front, y down */
      float area = (xyz[3] - xyz[0]) * (xyz[7] - xyz[1]) - (xyz[6] - xyz[0]) * (xyz[4] - xyz[1]);
      bool front = area < 0.0f;
      if (view->cull == 3 || (view->cull == 1) == front)
      {
         if (!(flags & RDP_UPSCALER_SECOND_HALF))
            rdp_upscaler_triangle_culled(up_geometry, (flags & RDP_UPSCALER_NEAR_CUT) ? NULL : xyz,
                  signature, texels);
         return;
      }
   }
   rdp_upscaler_set_kind(up_geometry, view->kind);
   if (shade)
      rdp_upscaler_set_shade(up_geometry, shade);
   rdp_upscaler_triangle_vertices(up_geometry, xyz, planes, signature, texels, flags);
   if (texture)
      rdp_upscaler_set_texture(up_geometry, texture);
}

static uint32_t upscaler_texels(const SPVertex *a, const SPVertex *b, const SPVertex *c)
{
   const SPVertex *v[3];
   uint64_t h = rdp_upscaler_hash_init();
   unsigned i;
   v[0] = a;
   v[1] = b;
   v[2] = c;
   for (i = 0; i < 3; i++)
   {
      uint32_t st[2];
      memcpy(&st[0], &v[i]->s, sizeof(uint32_t));
      memcpy(&st[1], &v[i]->t, sizeof(uint32_t));
      h = rdp_upscaler_hash(h, st[0]);
      h = rdp_upscaler_hash(h, st[1]);
   }
   return (uint32_t)(h ^ (h >> 32));
}

static uint32_t upscaler_rgba(const float *c)
{
   uint32_t v = 0;
   unsigned i;
   for (i = 0; i < 4; i++)
      v = (v << 8) | (uint32_t)(c[i] <= 0.0f ? 0.0f : c[i] >= 1.0f ? 255.0f : c[i] * 255.0f + 0.5f);
   return v;
}

/* Where to cut @in, a part of which is behind the eye: as far from it as what
 * goes is still all beyond one side of the screen, a floor's under it. Cut at
 * UP_NEAR_W a corner is a million pixels away and far nearer than can be, and
 * no rasterizer has the depth of such a triangle right on what is seen. */
static float upscaler_cut_at(const up_vertex *in, bool screen, const gliden64_upscaler_view *view)
{
   float side[3][2];
   float most = 0.0f, at = UP_NEAR_W;
   unsigned i, k;
   for (i = 0; i < 3; i++)
   {
      side[i][0] = screen ? in[i].x * view->screen_scale[0] - in[i].w : in[i].x;
      side[i][1] = screen ? in[i].y * view->screen_scale[1] + in[i].w : in[i].y;
      if (in[i].w > most)
         most = in[i].w;
   }
   /* (some of it is to be left) */
   while (at * 4.0f <= most)
   {
      const float next = at * 2.0f;
      bool aside       = false;
      for (k = 0; k < 4 && !aside; k++)
      {
         const float sign = (k & 1) ? -1.0f : 1.0f;
         aside = true;
         for (i = 0; i < 3 && aside; i++)
         {
            const up_vertex *p = &in[i];
            const up_vertex *q = &in[(i + 1) % 3];
            const float from   = sign * side[i][k >> 1];
            const float to     = sign * side[(i + 1) % 3][k >> 1];
            if (p->w < next && from <= UP_ASIDE * p->w)
               aside = false;
            else if ((p->w < next) != (q->w < next)
                  && from + (to - from) * ((next - p->w) / (q->w - p->w)) <= UP_ASIDE * next)
               aside = false;
         }
      }
      if (!aside)
         break;
      at = next;
   }
   return at;
}

static void upscaler_triangle(const SPVertex *a, const SPVertex *b, const SPVertex *c,
      const gliden64_upscaler_view *view, uint64_t signature, unsigned flags)
{
   up_vertex in[3], out[4];
   float xyz[12];
   double planes[9];
   unsigned i, n = 0;
   bool screen = (a->modify & 0xff) != 0;
   bool have_planes;
   bool behind = false;
   float near_w;
   uint32_t texels;
   rdp_upscaler_texture_t texture;
   float st[6];
   uint32_t shade[3];

   upscaler_vertex(a, &in[0]);
   upscaler_vertex(b, &in[1]);
   upscaler_vertex(c, &in[2]);
   have_planes = upscaler_planes(in, screen, view, planes);
   shade[0] = upscaler_rgba(view->flat ? &a->flat_r : &a->r);
   shade[1] = upscaler_rgba(view->flat ? &b->flat_r : &b->r);
   shade[2] = upscaler_rgba(view->flat ? &c->flat_r : &c->r);

   /* (as the game gives them: they are its vertices' own) */
   texels = upscaler_texels(a, b, c);
   if (view->textured)
   {
      st[0]      = a->s * view->texel_scale[0];
      st[1]      = a->t * view->texel_scale[1];
      st[2]      = b->s * view->texel_scale[0];
      st[3]      = b->t * view->texel_scale[1];
      st[4]      = c->s * view->texel_scale[0];
      st[5]      = c->t * view->texel_scale[1];
      texture.st = st;
      for (i = 0; i < 2; i++)
      {
         texture.start[i]  = view->texel_start[i];
         texture.period[i] = view->texel_period[i];
         texture.other_start[i]  = view->texel_mixed ? view->other_start[i] : 0.0;
         texture.other_period[i] = view->texel_mixed ? view->other_period[i] : 0.0;
         texture.mixed           = view->texel_mixed;
      }
   }

   /* cut before the eye: a vertex behind it is nowhere on screen */
   for (i = 0; i < 3; i++)
      if (in[i].w < UP_NEAR_W)
         behind = true;
   near_w = behind ? upscaler_cut_at(in, screen, view) : UP_NEAR_W;
   for (i = 0; i < 3; i++)
   {
      const up_vertex *p = &in[i];
      const up_vertex *q = &in[(i + 1) % 3];
      bool p_in = p->w >= near_w;
      bool q_in = q->w >= near_w;
      if (p_in)
         out[n++] = *p;
      if (p_in != q_in)
      {
         float t   = (near_w - p->w) / (q->w - p->w);
         out[n].x  = p->x + (q->x - p->x) * t;
         out[n].y  = p->y + (q->y - p->y) * t;
         out[n].z  = p->z + (q->z - p->z) * t;
         out[n].w  = near_w;
         n++;
      }
   }
   if (n < 3)
   {
      rdp_upscaler_triangle_culled(up_geometry, NULL, signature, texels);
      return;
   }
   for (i = 0; i < n; i++)
      upscaler_project(&out[i], screen, view, &xyz[3 * i]);
   if (behind)
      flags |= RDP_UPSCALER_NEAR_CUT;
   upscaler_keep(xyz, have_planes ? planes : NULL, view, signature, texels,
         view->textured ? &texture : NULL, view->lit ? NULL : shade, flags);
   if (n == 4)
   {
      float second[9];
      memcpy(&second[0], &xyz[0], 3 * sizeof(float));
      memcpy(&second[3], &xyz[6], 6 * sizeof(float));
      upscaler_keep(second, have_planes ? planes : NULL, view, signature, texels,
            view->textured ? &texture : NULL, view->lit ? NULL : shade, flags | RDP_UPSCALER_SECOND_HALF);
   }
}

void gliden64_upscaler_triangles(const SPVertex *vertices, unsigned num_vertices,
      const uint16_t *indices, unsigned num_indices, bool strip,
      const gliden64_upscaler_view *view, uint64_t signature, unsigned flags,
      float *jitter)
{
   unsigned i;
   unsigned count = indices ? num_indices : num_vertices;

   jitter[0] = 0.0f;
   jitter[1] = 0.0f;
   if (!up_on || !up_color.valid || view->scale <= 0.0f)
      return;
   if (!rdp_upscaler_draw_jitter(up_geometry, &jitter[0], &jitter[1]))
      return;
   rdp_upscaler_set_scissor(up_geometry, view->scissor[0], view->scissor[1], view->scissor[2], view->scissor[3]);
   if (strip)
   {
      for (i = 0; i + 2 < count; i++)
      {
         /* every other one is wound the other way */
         unsigned a = i, b = (i & 1) ? i + 2 : i + 1, c = (i & 1) ? i + 1 : i + 2;
         if (indices)
         {
            a = indices[a];
            b = indices[b];
            c = indices[c];
         }
         if (a < num_vertices && b < num_vertices && c < num_vertices)
            upscaler_triangle(&vertices[a], &vertices[b], &vertices[c], view, signature, flags);
      }
      return;
   }
   for (i = 0; i + 2 < count; i += 3)
   {
      unsigned a = i, b = i + 1, c = i + 2;
      if (indices)
      {
         a = indices[a];
         b = indices[b];
         c = indices[c];
      }
      if (a < num_vertices && b < num_vertices && c < num_vertices)
         upscaler_triangle(&vertices[a], &vertices[b], &vertices[c], view, signature, flags);
   }
}

/* (as whole parts, so that rounding does not tell two alike apart) */
static uint32_t upscaler_part(float v, float parts)
{
   v = v * parts + 0.5f;
   return v > -2147483000.0f && v < 2147483000.0f ? (uint32_t)(int32_t)floor(v) : 0;
}

void gliden64_upscaler_rect_jitter(vkr_rect_vertex *vertices, unsigned num_vertices,
      const gliden64_upscaler_view *view)
{
   unsigned i;
   float jitter_x, jitter_y;
   if (     !up_on || view->viewport[2] <= 0.0f || view->viewport[3] <= 0.0f
         || !rdp_upscaler_draw_jitter(up_geometry, &jitter_x, &jitter_y))
      return;
   for (i = 0; i < num_vertices; i++)
   {
      float w = vertices[i].w != 0.0f ? vertices[i].w : 1.0f;
      vertices[i].x += 2.0f * jitter_x / view->viewport[2] * w;
      vertices[i].y += 2.0f * jitter_y / view->viewport[3] * w;
   }
}

void gliden64_upscaler_rect(vkr_rect_vertex *vertices, unsigned num_vertices,
      const vkr_rect_vertex *corners,
      const gliden64_upscaler_view *view, uint64_t signature, bool textured, bool jittered)
{
   const vkr_rect_vertex *whole = corners ? corners : vertices;
   const unsigned num_whole     = corners ? 4 : num_vertices;
   unsigned i;
   float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
   float window[4];
   uint64_t image = signature;

   if (!up_on || !up_color.valid || view->scale <= 0.0f || !num_vertices)
      return;
   for (i = 0; i < num_whole; i++)
   {
      float w = whole[i].w != 0.0f ? whole[i].w : 1.0f;
      /* (the rectangle's shader does not turn y over) */
      float x = (view->viewport[0] + (whole[i].x / w + 1.0f) * 0.5f * view->viewport[2]) / view->scale;
      float y = (view->viewport[1] + (whole[i].y / w + 1.0f) * 0.5f * view->viewport[3]) / view->scale;
      if (i == 0 || x < x0) x0 = x;
      if (i == 0 || x > x1) x1 = x;
      if (i == 0 || y < y0) y0 = y;
      if (i == 0 || y > y1) y1 = y;
   }
   signature = rdp_upscaler_hash(signature, upscaler_part(x1 - x0, 8.0f));
   signature = rdp_upscaler_hash(signature, upscaler_part(y1 - y0, 8.0f));
   for (i = 0; i < num_whole; i += num_whole > 1 ? num_whole - 1 : 1)
   {
      signature = rdp_upscaler_hash(signature, upscaler_part(whole[i].s0, 4096.0f));
      signature = rdp_upscaler_hash(signature, upscaler_part(whole[i].t0, 4096.0f));
      signature = rdp_upscaler_hash(signature, upscaler_part(whole[i].s1, 4096.0f));
      signature = rdp_upscaler_hash(signature, upscaler_part(whole[i].t1, 4096.0f));
   }
   if (textured && num_whole == 4)
   {
      /* the corners come left to right, then the next line; flipped, t is
       * along the lines */
      const vkr_rect_vertex *a = &whole[0];
      const vkr_rect_vertex *b = &whole[3];
      const bool flip          = whole[1].s0 == a->s0 && whole[1].t0 != a->t0;
      const bool left          = whole[1].x >= a->x;
      const bool top           = whole[2].y >= a->y;
      image     = rdp_upscaler_hash(image, flip);
      window[left ? 0 : 2] = flip ? a->t0 : a->s0;
      window[left ? 2 : 0] = flip ? b->t0 : b->s0;
      window[top ? 1 : 3]  = flip ? a->s0 : a->t0;
      window[top ? 3 : 1]  = flip ? b->s0 : b->t0;
   }
   else
      textured = false;
   rdp_upscaler_set_kind(up_geometry, view->kind);
   rdp_upscaler_rectangle_image(up_geometry, x0, y0, x1, y1, signature ? signature : 1,
         textured ? image : 0, textured ? window : NULL);

   if (jittered)
      gliden64_upscaler_rect_jitter(vertices, num_vertices, view);
}

void gliden64_upscaler_colors(const uint32_t *combine, bool two_cycles, const float *prim, const float *env)
{
   if (up_on)
      rdp_upscaler_set_colors(up_geometry, combine, two_cycles, upscaler_rgba(prim), upscaler_rgba(env));
}

void gliden64_upscaler_rect_blended(bool flat)
{
   if (up_on)
      rdp_upscaler_set_blended(up_geometry, flat);
}

unsigned gliden64_upscaler_name(bool cut_out)
{
   /* (16 bits of it are kept a pixel: a frame has far fewer draws) */
   static unsigned name;
   if (!up_on)
      return 0;
   name = (name + 1) & 0xffff;
   if (!name)
      name = 1;
   rdp_upscaler_set_writer(up_geometry, name | (cut_out ? DXQ_CUT_OUT : 0));
   return name;
}

void gliden64_upscaler_shown(uint32_t address, uint32_t stride, int size_log2,
      unsigned width, unsigned height, float scale, const float *map, unsigned texture)
{
   if (!up_on)
      return;
   up_shown.address   = address;
   up_shown.stride    = stride;
   up_shown.size_log2 = size_log2;
   up_shown.width     = width;
   up_shown.height    = height;
   up_shown.scale     = scale;
   memcpy(up_shown.map, map, sizeof(up_shown.map));
   up_shown.texture   = texture;
   up_shown.valid     = true;
}

bool gliden64_upscaler_frame(vkr_upscaler_frame *frame)
{
   rdp_upscaler_framebuffer_t fb;
   rdp_upscaler_geometry_t geometry;
   unsigned scale, i;

   memset(frame, 0, sizeof(*frame));
   if (!up_on || !up_shown.valid || up_shown.size_log2 < 1)
      return false;
   up_shown.valid = false;
   scale          = (unsigned)(up_shown.scale + 0.5f);
   if (!scale)
      return false;

   memset(&fb, 0, sizeof(fb));
   fb.origin    = up_shown.address;
   fb.stride    = up_shown.stride;
   fb.size_log2 = (unsigned)up_shown.size_log2;
   fb.width     = up_shown.width;
   fb.height    = up_shown.height;
   rdp_upscaler_resolve(up_geometry, &fb, scale, &geometry);
   /* (resolve ends the frame drawn: the next draw asks for its record) */

   frame->iface        = up_iface;
   frame->vertices     = geometry.vertices;
   frame->draws        = geometry.draws;
   frame->num_vertices = geometry.num_vertices;
   frame->num_draws    = geometry.num_draws;
   /* resolve's pixels are @scale a native one where the framebuffer's
    * are up_shown.scale: the same, the factor being whole */
   frame->scale[0]     = up_shown.map[0];
   frame->scale[1]     = up_shown.map[1];
   frame->offset[0]    = up_shown.map[2];
   frame->offset[1]    = up_shown.map[3];
   frame->jitter[0]    = geometry.jitter_x * up_shown.map[0];
   frame->jitter[1]    = geometry.jitter_y * up_shown.map[1];
   /* (the planes are from the middle of the framebuffer, jittered) */
   frame->origin[0]    = ((float)(fb.width * scale) * 0.5f + geometry.jitter_x) * up_shown.map[0] + up_shown.map[2];
   frame->origin[1]    = ((float)(fb.height * scale) * 0.5f + geometry.jitter_y) * up_shown.map[1] + up_shown.map[3];
   frame->farthest     = geometry.farthest;
   frame->reset        = geometry.reset;
   frame->still        = geometry.still;
   for (i = 0; i < 4; i++)
   {
      frame->view[i]   = geometry.view[i] * up_shown.map[i & 1] + up_shown.map[2 + (i & 1)];
      frame->scene[i]  = geometry.scene[i] * up_shown.map[i & 1] + up_shown.map[2 + (i & 1)];
   }
   /* (its pixels are the window's: nothing scaled or moved) */
   if (     up_shown.map[0] == 1.0f && up_shown.map[1] == 1.0f
         && up_shown.map[2] == 0.0f && up_shown.map[3] == 0.0f)
      frame->shown     = up_shown.texture;
   return true;
}
