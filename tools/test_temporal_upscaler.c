/* test_temporal_upscaler -- parallel-RDP's temporal upscaler geometry.
 *
 * Drives rdp_upscaler (parallel-rdp/temporal_upscaler.c) the way the
 * command processor does: color images, triangles as triangle setup
 * decodes them, rectangles and scanouts, and checks what it does to the
 * triangles (the jitter) and the motion vector pass it builds from them:
 *
 * - only framebuffers the VI shows are jittered and kept, and an image
 *   laid out like one (a z-buffer written as a color image) is jittered
 *   with the frame;
 * - the jitter moves the edges and the attributes anchored on them;
 * - a triangle that moved gets the motion back to where it was, whichever
 *   order its vertices come in and when the command cut it short;
 * - depth comes from the z plane, or the primitive depth, and the depth
 *   state splits the draws;
 * - a frame shown twice stands still, a jump too far stands still, and
 *   turning the upscaler on or a reset start the history over;
 * - a rectangle slides with what it shows, and is in front of the scene
 *   when it was drawn over it;
 * - the triangles of a mesh that went further than they are large are found
 *   again, not their neighbours, those that face away missing or not;
 * - a triangle the edge of the screen cuts, whose corners say nothing, is
 *   found again by its texels, where they were in it;
 * - where each pixel of a triangle on the screen was is told through
 *   perspective, and a slow pan is one where the screen cuts it too;
 * - what is drawn after a part of the scene that comes or goes is found
 *   again far from its place in the order;
 * - and run ahead, or gone back some frames and on, the frames shown are to
 *   the bit what they are without.
 *
 * Built by `make check-core` (top-level Makefile). Exit status 0 on pass.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "temporal_upscaler.h"

static int s_failures;

#define CHECK(cond, what) \
   do { if (!(cond)) { printf("FAIL: %s\n", what); s_failures++; } } while (0)

#define FB      0x100000u
#define FB2     0x180000u
#define OFFSCR  0x200000u
#define STRIDE  320u
#define SCALE   2u

static int near(double a, double b, double eps)
{
   return fabs(a - b) <= eps;
}

/* A triangle with corners (x0,y0) top, (x1,y1) mid, (x2,y2) bottom (y in
 * pixels, y0 <= y1 <= y2), as the RDP gets it: the major edge from top
 * to bottom, the mid edge top to mid, the low edge mid to bottom */
static void make_triangle(rdp_upscaler_triangle_t *t,
      double x0, double y0, double x1, double y1, double x2, double y2)
{
   memset(t, 0, sizeof(*t));
   t->yh    = (int32_t)(y0 * 4.0);
   t->ym    = (int32_t)(y1 * 4.0);
   t->yl    = (int32_t)(y2 * 4.0);
   t->dxhdy = (int32_t)floor((x2 - x0) / ((y2 - y0) * 4.0) * 32768.0 + 0.5);
   t->dxmdy = y1 > y0 ? (int32_t)floor((x1 - x0) / ((y1 - y0) * 4.0) * 32768.0 + 0.5) : 0;
   t->dxldy = y2 > y1 ? (int32_t)floor((x2 - x1) / ((y2 - y1) * 4.0) * 32768.0 + 0.5) : 0;
   /* x at the top, from y = yh & ~3 */
   t->xh    = (int32_t)floor(x0 * 32768.0 + 0.5) - (t->yh - (t->yh & ~3)) * t->dxhdy;
   t->xm    = (int32_t)floor(x0 * 32768.0 + 0.5) - (t->yh - (t->yh & ~3)) * t->dxmdy;
   t->xl    = (int32_t)floor(x1 * 32768.0 + 0.5);
}

/* The frames of the tests as outlines, their vertices made as
 * upscaler_outline.vert makes them */
static bool as_outlines;
static rdp_upscaler_outline_t *outlines;
static rdp_upscaler_vertex_t *outline_vertices;
static rdp_upscaler_draw_t *outline_draws;

static rdp_upscaler_outline_t *outlines_of(void *ctx, unsigned count)
{
   (void)ctx;
   free(outlines);
   outlines = (rdp_upscaler_outline_t*)malloc(count * sizeof(*outlines));
   return outlines;
}

static void outline_vertex(const rdp_upscaler_outline_t *o, unsigned index, rdp_upscaler_vertex_t *v)
{
   const unsigned point = index % 3 ? index / 3 + index % 3 : 0;
   v->x           = point < 4 ? o->x[point] : o->last_x[point - 4];
   v->y           = point < 4 ? o->y[point] : o->last_y[point - 4];
   v->z           = point < 4 ? o->z[point] : o->last_z[point - 4];
   v->motion_x    = o->motion[0] * v->x + o->motion[1] * v->y + o->motion[2];
   v->motion_y    = o->motion[3] * v->x + o->motion[4] * v->y + o->motion[5];
   v->writer_low  = o->writer_low;
   v->writer_high = o->writer_high;
   memcpy(v->plane, o->plane, sizeof(v->plane));
}

static void make_vertices(rdp_upscaler_geometry_t *g)
{
   unsigned i, j, k, n = 0;
   free(outline_vertices);
   free(outline_draws);
   outline_vertices = (rdp_upscaler_vertex_t*)malloc((g->num_outlines * RDP_UPSCALER_OUTLINE_VERTICES + 1)
         * sizeof(*outline_vertices));
   outline_draws    = (rdp_upscaler_draw_t*)malloc((g->num_draws + 1) * sizeof(*outline_draws));
   for (i = 0; i < g->num_draws; i++)
   {
      outline_draws[i]       = g->draws[i];
      outline_draws[i].first = n;
      for (j = 0; j < g->draws[i].count; j++)
         for (k = 0; k < RDP_UPSCALER_OUTLINE_VERTICES; k += 3)
         {
            rdp_upscaler_vertex_t *v = &outline_vertices[n];
            outline_vertex(&g->outlines[g->draws[i].first + j], k, v);
            outline_vertex(&g->outlines[g->draws[i].first + j], k + 1, v + 1);
            outline_vertex(&g->outlines[g->draws[i].first + j], k + 2, v + 2);
            /* (points given again at the end of the outline) */
            if (!k || v[1].x != v[2].x || v[1].y != v[2].y)
               n += 3;
         }
      outline_draws[i].count = n - outline_draws[i].first;
   }
   g->vertices     = outline_vertices;
   g->num_vertices = n;
   g->draws        = outline_draws;
}

static void scanout(rdp_upscaler_t *u, uint32_t origin, rdp_upscaler_geometry_t *g)
{
   rdp_upscaler_framebuffer_t fb;
   memset(&fb, 0, sizeof(fb));
   fb.origin    = origin;
   fb.stride    = STRIDE;
   fb.size_log2 = 1;
   fb.width     = 320;
   fb.height    = 240;
   if (as_outlines)
   {
      rdp_upscaler_resolve_into(u, &fb, SCALE, outlines_of, NULL, g);
      make_vertices(g);
   }
   else
      rdp_upscaler_resolve(u, &fb, SCALE, g);
}

/* The motion at render pixel (x, y), from the triangle of @g covering it */
static int motion_at(const rdp_upscaler_geometry_t *g, double x, double y,
      double *mx, double *my, double *z)
{
   unsigned i;
   int found = 0;
   for (i = 0; i + 2 < g->num_vertices; i += 3)
   {
      const rdp_upscaler_vertex_t *a = &g->vertices[i];
      const rdp_upscaler_vertex_t *b = &g->vertices[i + 1];
      const rdp_upscaler_vertex_t *c = &g->vertices[i + 2];
      double det = (b->x - a->x) * (c->y - a->y) - (c->x - a->x) * (b->y - a->y);
      double l1, l2, l0;
      if (fabs(det) < 1e-9)
         continue;
      l1 = ((x - a->x) * (c->y - a->y) - (c->x - a->x) * (y - a->y)) / det;
      l2 = ((b->x - a->x) * (y - a->y) - (x - a->x) * (b->y - a->y)) / det;
      l0 = 1.0 - l1 - l2;
      if (l0 < -1e-6 || l1 < -1e-6 || l2 < -1e-6)
         continue;
      /* (later triangles are drawn over earlier ones) */
      *mx   = l0 * a->motion_x + l1 * b->motion_x + l2 * c->motion_x;
      *my   = l0 * a->motion_y + l1 * b->motion_y + l2 * c->motion_y;
      *z    = l0 * a->z + l1 * b->z + l2 * c->z;
      found = 1;
   }
   return found;
}

static uint64_t sig(uint32_t a)
{
   return rdp_upscaler_hash(rdp_upscaler_hash_init(), a);
}

static void test_inactive_and_offscreen(void)
{
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_triangle_t t, before;
   rdp_upscaler_geometry_t g;

   make_triangle(&t, 100, 50, 60, 100, 150, 150);
   before = t;
   rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
   rdp_upscaler_triangle(u, &t, sig(1), 0, 0, SCALE);
   CHECK(!memcmp(&t, &before, sizeof(t)), "nothing changes while the upscaler is off");

   rdp_upscaler_configure(u, true, 8, false);
   rdp_upscaler_triangle(u, &t, sig(1), 0, 0, SCALE);
   CHECK(!memcmp(&t, &before, sizeof(t)), "nothing before the VI showed the framebuffer");

   scanout(u, FB, &g);
   CHECK(g.reset, "the first frame resets the history");
   CHECK(g.num_vertices == 0, "nothing kept before the VI showed the framebuffer");

   rdp_upscaler_set_color_image(u, OFFSCR, 64, 1);
   rdp_upscaler_triangle(u, &t, sig(1), 0, 0, SCALE);
   CHECK(!memcmp(&t, &before, sizeof(t)), "a texture rendered to is not jittered");
   rdp_upscaler_set_color_image(u, FB, STRIDE, -1);
   rdp_upscaler_triangle(u, &t, sig(1), 0, 0, SCALE);
   CHECK(!memcmp(&t, &before, sizeof(t)), "an 8-bit image is not jittered");

   rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
   rdp_upscaler_triangle(u, &t, sig(1), 0, 0, SCALE);
   CHECK(memcmp(&t, &before, sizeof(t)) != 0, "the shown framebuffer is jittered");
   scanout(u, FB, &g);
   CHECK(g.reset, "a frame after one nothing was drawn in does not follow it");
   CHECK(g.num_vertices == 12, "the triangle is drawn as its outline's fan");
   rdp_upscaler_free(u);
}

/* An image laid out like the framebuffer (a z-buffer the game writes as
 * a color image to mask its shadows, as Pilotwings 64 does) is drawn in
 * the frame's screen space: its triangles move by the frame's jitter,
 * before the frame's first triangle and after, so that the frame's
 * triangles meet them through the depth test where they were drawn. */
static void test_screen_image(void)
{
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_triangle_t t, before, frame, side;
   rdp_upscaler_geometry_t g;

   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   make_triangle(&t, 100, 50, 60, 100, 150, 150);
   before = t;

   /* a side image drawn before the frame's first triangle */
   rdp_upscaler_set_color_image(u, OFFSCR, STRIDE, 1);
   rdp_upscaler_triangle(u, &t, sig(1), 0, 0, SCALE);
   CHECK(memcmp(&t, &before, sizeof(t)) != 0, "a side image laid out like the frame is jittered");
   frame = before;
   rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
   rdp_upscaler_triangle(u, &frame, sig(1), 0, 0, SCALE);
   CHECK(!memcmp(&t, &frame, sizeof(t)), "the side image moves by the jitter the frame then takes");

   /* and during the frame */
   side = before;
   rdp_upscaler_set_color_image(u, OFFSCR, STRIDE, 1);
   rdp_upscaler_triangle(u, &side, sig(1), 0, 0, SCALE);
   CHECK(!memcmp(&side, &frame, sizeof(side)), "the side image moves by the frame's jitter");
   scanout(u, FB, &g);
   CHECK(g.num_vertices == 12, "the side image's triangles are not kept");

   /* the next frame's jitter differs, and the side image follows it */
   t = before;
   rdp_upscaler_set_color_image(u, OFFSCR, STRIDE, 1);
   rdp_upscaler_triangle(u, &t, sig(1), 0, 0, SCALE);
   CHECK(memcmp(&t, &frame, sizeof(t)) != 0, "the side image moves on with the frames");
   frame = before;
   rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
   rdp_upscaler_triangle(u, &frame, sig(1), 0, 0, SCALE);
   CHECK(!memcmp(&t, &frame, sizeof(t)), "the side image moves by the next frame's jitter");

   /* a texture, laid out otherwise, is not */
   t = before;
   rdp_upscaler_set_color_image(u, OFFSCR, 64, 1);
   rdp_upscaler_triangle(u, &t, sig(1), 0, 0, SCALE);
   CHECK(!memcmp(&t, &before, sizeof(t)), "a texture rendered to is not jittered");
   rdp_upscaler_free(u);
}

static void test_jitter(void)
{
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_triangle_t t, before;
   rdp_upscaler_geometry_t g;
   double dx, dy;
   int32_t down;
   unsigned i;

   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   rdp_upscaler_set_color_image(u, FB, STRIDE, 1);

   make_triangle(&t, 100, 50, 60, 100, 150, 150);
   for (i = 0; i < 8; i++)
   {
      t.attr[i]    = 0x10000 * (int32_t)(i + 1);
      t.attr_de[i] = 0x8000 * (int32_t)(i + 1);
   }
   before = t;
   rdp_upscaler_triangle(u, &t, sig(1), 0, 0, SCALE);
   scanout(u, FB, &g);
   CHECK(g.jitter_x != 0.0f || g.jitter_y != 0.0f, "a frame is jittered");
   CHECK(g.jitter_x >= -0.5f && g.jitter_x <= 0.5f && g.jitter_y >= -0.5f && g.jitter_y <= 0.5f,
         "the jitter is within half a pixel");
   /* Halton (2, 3), the first point after the origin */
   CHECK(near(g.jitter_x, 0.0, 1e-6) && near(g.jitter_y, 1.0 / 3.0 - 0.5, 1e-6),
         "the jitter starts the Halton (2, 3) sequence");

   dx = g.jitter_x / SCALE;
   dy = g.jitter_y / SCALE;
   /* (its edges and attributes are those of the line it now starts in) */
   down = (t.yh >> 2) - (before.yh >> 2);
   CHECK(near(t.xh - before.xh, dx * 32768.0 + 4.0 * (down - dy) * before.dxhdy, 2.0), "the major edge moves");
   CHECK(near(t.xm - before.xm, dx * 32768.0 + 4.0 * (down - dy) * before.dxmdy, 2.0), "the mid edge moves");
   CHECK(near(t.xl - before.xl, dx * 32768.0 + (t.ym - before.ym - 4.0 * dy) * before.dxldy, 1.0), "the low edge moves");
   CHECK(t.yh == before.yh + (int32_t)floor(4.0 * dy) && abs(t.ym - before.ym) <= 1 && t.yl == before.yl,
         "it starts where it went up to, and ends where it did");
   for (i = 0; i < 8; i++)
      CHECK(near(t.attr[i] - before.attr[i], (down - dy) * before.attr_de[i], 2.0),
            "the attributes follow the major edge");

   /* the vertices drawn are where the jittered triangle is */
   CHECK(near(g.vertices[0].x, (double)100 * SCALE + g.jitter_x, 1.0)
         && near(g.vertices[0].y, (double)50 * SCALE + g.jitter_y, 1.0),
         "the motion vector pass draws the triangle where it was drawn");
   rdp_upscaler_free(u);
}

/* Two frames of one triangle, the second moved; the motion where the
 * second has (px, py) */
static void moved(rdp_upscaler_t *u, const double *a, const double *b, double px, double py,
      double *mx, double *my, rdp_upscaler_geometry_t *g)
{
   rdp_upscaler_triangle_t t;
   double z;
   make_triangle(&t, a[0], a[1], a[2], a[3], a[4], a[5]);
   rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
   rdp_upscaler_triangle(u, &t, sig(7), 0, 0, SCALE);
   scanout(u, FB, g);
   make_triangle(&t, b[0], b[1], b[2], b[3], b[4], b[5]);
   rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
   rdp_upscaler_triangle(u, &t, sig(7), 0, 0, SCALE);
   scanout(u, FB, g);
   *mx = *my = 1e9;
   motion_at(g, px * SCALE + g->jitter_x, py * SCALE + g->jitter_y, mx, my, &z);
}

/* @rel about (100, 100), turned by (cos, sin), sorted by y */
static void turned(const double rel[3][2], double c, double sn, double *out)
{
   double v[3][2], t;
   unsigned i, j;
   for (i = 0; i < 3; i++)
   {
      v[i][0] = 100.0 + rel[i][0] * c - rel[i][1] * sn;
      v[i][1] = 100.0 + rel[i][0] * sn + rel[i][1] * c;
   }
   for (i = 0; i < 3; i++)
      for (j = i + 1; j < 3; j++)
         if (v[j][1] < v[i][1])
         {
            t = v[i][0]; v[i][0] = v[j][0]; v[j][0] = t;
            t = v[i][1]; v[i][1] = v[j][1]; v[j][1] = t;
         }
   for (i = 0; i < 3; i++)
   {
      out[i * 2]     = v[i][0];
      out[i * 2 + 1] = v[i][1];
   }
}

static void test_motion(void)
{
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   double mx, my;
   static const double a[6] = { 100, 50, 60, 100, 150, 150 };
   static const double b[6] = { 110, 54, 70, 104, 160, 154 };
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);

   moved(u, a, b, 110, 100, &mx, &my, &g);
   CHECK(near(mx, -10.0 * SCALE, 0.05) && near(my, -4.0 * SCALE, 0.05),
         "a triangle that moved points back to where it was");

   moved(u, b, b, 110, 100, &mx, &my, &g);
   CHECK(near(mx, 0.0, 0.05) && near(my, 0.0, 0.05), "a triangle that stayed stands still");

   /* turned 15 degrees about (100, 100), which reorders two of its
    * vertices by y */
   {
      static const double rel[3][2] = { { 0, -40 }, { -40, 0 }, { 40, 2 } };
      double r0[6], r1[6], c = cos(-0.2617993878), sn = sin(-0.2617993878);
      double px, py;
      turned(rel, 1.0, 0.0, r0);
      turned(rel, c, sn, r1);
      CHECK(r0[3] < r1[3] - 5.0 || r0[3] > r1[3] + 5.0, "(the turn reorders the vertices)");
      /* where (100, 85) of the turned frame was */
      px = 100.0 - 15.0 * sn;
      py = 100.0 - 15.0 * c;
      moved(u, r0, r1, 100, 85, &mx, &my, &g);
      /* (the corners' y are cut to quarter lines) */
      CHECK(near(mx, (px - 100.0) * SCALE, 0.4) && near(my, (py - 85.0) * SCALE, 0.4),
            "a turned triangle's vertices are paired up whatever their order");
   }

   /* a jump further than anything moves in a frame */
   {
      static const double far_[6] = { 300, 50, 260, 100, 350, 150 };
      static const double a2[6]   = { 10, 50, -30, 100, 60, 150 };
      moved(u, a2, far_, 300, 100, &mx, &my, &g);
      CHECK(near(mx, 0.0, 0.05) && near(my, 0.0, 0.05), "a jump too far stands still");
   }
   rdp_upscaler_free(u);
}

/* A triangle whose top is above the scissor: the command starts at the
 * cut, the mid edge's x there differs from the major edge's */
static void test_cut_short(void)
{
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   rdp_upscaler_triangle_t t, full;
   double mx, my, z;
   int k;

   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);

   for (k = 0; k < 2; k++)
   {
      double sh = k * 6.0, sv = k * 4.0;
      /* corners (100, -40), (40, 60), (160, 140), cut at y = 0, then
       * moved by (6, 4) */
      make_triangle(&full, 100 + sh, -40 + sv, 40 + sh, 60 + sv, 160 + sh, 140 + sv);
      t       = full;
      t.yh    = 0;
      t.xh    = full.xh + (0 - (full.yh & ~3)) * full.dxhdy;
      t.xm    = full.xm + (0 - (full.yh & ~3)) * full.dxmdy;
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      rdp_upscaler_triangle(u, &t, sig(9), 0, 0, SCALE);
      scanout(u, FB, &g);
   }
   CHECK(motion_at(&g, 106.0 * SCALE + g.jitter_x, 1.0 * SCALE + g.jitter_y, &mx, &my, &z),
         "the outline reaches the cut");
   CHECK(near(mx, -6.0 * SCALE, 0.05) && near(my, -4.0 * SCALE, 0.05),
         "a triangle cut short moves as the whole triangle does");
   rdp_upscaler_free(u);
}

static void test_depth_and_draws(void)
{
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   rdp_upscaler_triangle_t t;
   double mx, my, z;

   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   rdp_upscaler_set_color_image(u, FB, STRIDE, 1);

   rdp_upscaler_rectangle(u, 0, 0, 319 * 4, 239 * 4, 0);
   make_triangle(&t, 100, 50, 60, 100, 150, 150);
   /* z 0.25 at the top, half more per line down */
   t.attr[7]    = 0x20000000;
   t.attr_de[7] = 0x100000;
   rdp_upscaler_triangle(u, &t, sig(1), RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE, 0, SCALE);
   make_triangle(&t, 200, 50, 160, 100, 250, 150);
   rdp_upscaler_triangle(u, &t, sig(2), RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_CONSTANT,
         0x40000000, SCALE);
   rdp_upscaler_triangle(u, &t, sig(3), RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_CONSTANT,
         0x40000000, SCALE);
   scanout(u, FB, &g);

   CHECK(g.num_draws == 3, "the depth state splits the draws, alike ones run together");
   CHECK(g.num_draws == 3 && g.draws[0].flags == 0 && g.draws[0].count == 6,
         "a rectangle is two triangles without depth");
   {
      /* (with nothing in its planes: they are not left as the vertex
       * memory was) */
      static const float none[18];
      unsigned i;
      int clean = 1;
      for (i = 0; i < 6; i++)
         clean &= !memcmp(g.vertices[i].plane, none, sizeof(none));
      CHECK(clean, "a rectangle's planes say nothing");
   }
   CHECK(g.num_draws == 3 && g.draws[1].flags == (RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE),
         "a z-buffered triangle tests and writes depth");
   CHECK(g.num_draws == 3 && g.draws[2].flags == RDP_UPSCALER_DEPTH_TEST && g.draws[2].count == 24,
         "a decal tests depth only");

   CHECK(motion_at(&g, 100.0 * SCALE + g.jitter_x + 0.5, 50.0 * SCALE + g.jitter_y + 1.0, &mx, &my, &z)
         && near(z, 0.25, 0.01), "the depth is the z plane's");
   CHECK(motion_at(&g, 100.0 * SCALE + g.jitter_x, 100.0 * SCALE + g.jitter_y, &mx, &my, &z)
         && near(z, 0.25 + 50.0 * 0x100000 / 2147483648.0, 0.01), "the depth follows the z plane down");
   CHECK(motion_at(&g, 200.0 * SCALE + g.jitter_x, 100.0 * SCALE + g.jitter_y, &mx, &my, &z)
         && near(z, 0.5 * 1024.0 / 1022.0, 0.0001), "the primitive depth is every pixel's");
   rdp_upscaler_free(u);
}

/* A triangle blended over what is behind it without writing depth runs
 * apart, marked translucent, alike ones together */
static void test_translucent(void)
{
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   rdp_upscaler_triangle_t t;
   const unsigned zbuf  = RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE;
   const unsigned glow  = RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_TRANSLUCENT;

   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   rdp_upscaler_set_color_image(u, FB, STRIDE, 1);

   make_triangle(&t, 100, 50, 60, 100, 150, 150);
   rdp_upscaler_triangle(u, &t, sig(1), zbuf, 0, SCALE);
   make_triangle(&t, 200, 50, 160, 100, 250, 150);
   rdp_upscaler_triangle(u, &t, sig(2), glow, 0, SCALE);
   make_triangle(&t, 210, 60, 170, 110, 260, 160);
   rdp_upscaler_triangle(u, &t, sig(2), glow, 0, SCALE);
   make_triangle(&t, 100, 150, 60, 200, 150, 230);
   rdp_upscaler_triangle(u, &t, sig(3), zbuf, 0, SCALE);
   scanout(u, FB, &g);

   CHECK(g.num_draws == 3, "the translucent triangles run apart, together");
   CHECK(g.num_draws == 3 && g.draws[0].flags == zbuf && g.draws[2].flags == zbuf,
         "the z-buffered triangles are not translucent");
   CHECK(g.num_draws == 3 && g.draws[1].flags == (glow | RDP_UPSCALER_BLENDED | RDP_UPSCALER_OVER_PLAIN)
         && g.draws[1].count == g.draws[0].count * 2,
         "the translucent ones are marked so, both in the one run");
   rdp_upscaler_free(u);
}

/* The level of fading of the first triangle drawn of @g */
static unsigned fade_of(const rdp_upscaler_geometry_t *g)
{
   return g->num_vertices ? (unsigned)g->vertices[0].writer_high >> RDP_UPSCALER_FADE_SHIFT : 99;
}

/* A thing that fades is told to be another colour than it was, by as much
 * as the constant colours it takes changed */
static void test_fades(void)
{
   /* (cycle 1's, then what cycle 2 has: the texel by the shade and the
    * environment's alpha; the texel alone; the texel by the primitive's
    * colour in the first of two cycles) */
   static const struct { uint32_t combine[2]; bool two; uint32_t prim[2], env[2]; unsigned level; const char *what; } c[] = {
      { { 0x00121824u, 0xff33ffffu }, false, { 0, 0 }, { 0xffffffffu, 0xffffffffu }, 0, "nothing changed" },
      { { 0x00000000u, 0x00000005u }, false, { 0, 0 }, { 0xffffff80u, 0xffffff78u }, 13, "the environment's alpha by 8: all of it" },
      { { 0x00000000u, 0x00000005u }, false, { 0, 0 }, { 0xffffff80u, 0xffffff7eu }, 4, "by 2: a part" },
      { { 0x00000000u, 0x00000005u }, false, { 0, 0 }, { 0x00ffff80u, 0xffffff80u }, 0, "its colour, which is not taken" },
      { { 0x00000000u, 0x00000007u }, false, { 0, 0xffffffffu }, { 0, 0xffffffffu }, 0, "neither is taken" },
      { { 0x00018000u, 0x00000007u }, true, { 0x10000000u, 0x40000000u }, { 0, 0 }, 13, "the primitive's, in the first of two cycles" },
      { { 0x00018000u, 0x00000007u }, false, { 0x10000000u, 0x40000000u }, { 0, 0 }, 0, "which does not run" },
      { { 0x0000000cu, 0x00000007u }, false, { 0, 0 }, { 0x000000ffu, 0x0000003fu }, 13, "the environment's alpha by which another is multiplied" }
   };
   unsigned i;
   for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
   {
      rdp_upscaler_t *u = rdp_upscaler_new();
      rdp_upscaler_geometry_t g;
      rdp_upscaler_triangle_t t;
      int frame;
      rdp_upscaler_configure(u, true, 8, false);
      scanout(u, FB, &g);
      for (frame = 0; frame < 2; frame++)
      {
         rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
         rdp_upscaler_set_colors(u, c[i].combine, c[i].two, c[i].prim[frame], c[i].env[frame]);
         make_triangle(&t, 100, 50, 60, 100, 150, 150);
         rdp_upscaler_triangle(u, &t, sig(1), RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE, 0, SCALE);
         scanout(u, FB, &g);
         if (!frame)
            CHECK(fade_of(&g) == 0, "what was not there before does not fade");
      }
      CHECK(fade_of(&g) == c[i].level, c[i].what);
      rdp_upscaler_free(u);
   }
}

/* So does one that light falls on: its shade is another, where it takes that */
static void test_shade_fades(void)
{
   static const uint32_t shaded[2] = { 0x00000000u, 0x00000107u }, texel[2] = { 0x00000000u, 0x00000047u };
   static const struct { bool taken; int by, move; unsigned level; const char *what; } c[] = {
      { true, 0, 0, 0, "the shade it had" },
      { true, 40, 0, 13, "a brighter one: all of it" },
      { true, -2, 0, 4, "a little darker: a part" },
      { false, 40, 0, 0, "a brighter one that is not taken" },
      { true, 0, 12, 0, "the shade it had, elsewhere" }
   };
   unsigned i, given;
   for (given = 0; given < 2; given++)
      for (i = 0; i < sizeof(c) / sizeof(c[0]); i++)
      {
         rdp_upscaler_t *u = rdp_upscaler_new();
         rdp_upscaler_geometry_t g;
         int frame;
         rdp_upscaler_configure(u, true, 8, false);
         scanout(u, FB, &g);
         for (frame = 0; frame < 2; frame++)
         {
            const int by = frame ? c[i].by : 0, move = frame ? c[i].move : 0;
            const unsigned flags = RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE | RDP_UPSCALER_SHADED;
            rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
            rdp_upscaler_set_colors(u, c[i].taken ? shaded : texel, false, 0, 0);
            if (given)
            {
               float xyz[9] = { 100.0f, 50.0f, 0.5f, 60.0f, 100.0f, 0.5f, 150.0f, 150.0f, 0.5f };
               uint32_t shade[3];
               unsigned k;
               for (k = 0; k < 3; k++)
               {
                  xyz[3 * k] += (float)move;
                  shade[k] = (uint32_t)(100 + 20 * (int)k + by) * 0x01010100u | 0xffu;
               }
               rdp_upscaler_set_shade(u, shade);
               rdp_upscaler_triangle_vertices(u, xyz, NULL, sig(1), 1, flags);
            }
            else
            {
               rdp_upscaler_triangle_t t;
               unsigned k;
               make_triangle(&t, 100 + move, 50, 60 + move, 100, 150 + move, 150);
               for (k = 0; k < 3; k++)
               {
                  /* (half a level a pixel across) */
                  t.attr[k]    = (100 + by) * 65536;
                  t.attr_dx[k] = 32768;
                  t.attr_de[k] = 0;
               }
               rdp_upscaler_triangle(u, &t, sig(1), flags, 0, SCALE);
            }
            scanout(u, FB, &g);
         }
         CHECK(fade_of(&g) == c[i].level, c[i].what);
         rdp_upscaler_free(u);
      }
}

/* A window's motion is that of what is seen in it where one colour is all
 * there is behind the scene, not where a picture is, which has its own */
static void test_over_plain(void)
{
   static const char *what[4] = {
      "nothing behind the scene: a window's motion is all there is",
      "one colour behind it: so too",
      "a picture behind it: that has its own motion",
      "a sky's triangles behind it: they too" };
   const unsigned zbuf = RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE;
   const unsigned pane = RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_TRANSLUCENT;
   int behind;
   for (behind = 0; behind < 4; behind++)
   {
      rdp_upscaler_t *u = rdp_upscaler_new();
      rdp_upscaler_geometry_t g;
      rdp_upscaler_triangle_t t;
      unsigned i, over = 0, solid = 0;

      rdp_upscaler_configure(u, true, 8, false);
      scanout(u, FB, &g);
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      if (behind == 1)
         rdp_upscaler_rectangle(u, 0, 0, 319 * 4, 239 * 4, sig(9));
      else if (behind == 2)
      {
         static const float window[4] = { 0.0f, 0.0f, 32.0f, 32.0f };
         rdp_upscaler_rectangle_image(u, 0.0f, 0.0f, 320.0f, 240.0f, sig(9), sig(10), window);
      }
      else if (behind == 3)
      {
         make_triangle(&t, 160, 0, 0, 120, 320, 240);
         rdp_upscaler_triangle(u, &t, sig(9), 0, 0, SCALE);
      }
      make_triangle(&t, 100, 50, 60, 100, 150, 150);
      rdp_upscaler_triangle(u, &t, sig(1), zbuf, 0, SCALE);
      make_triangle(&t, 200, 50, 160, 100, 250, 150);
      rdp_upscaler_triangle(u, &t, sig(2), pane, 0, SCALE);
      scanout(u, FB, &g);
      for (i = 0; i < g.num_draws; i++)
         if (g.draws[i].flags & RDP_UPSCALER_OVER_PLAIN)
         {
            over += g.draws[i].count;
            solid |= !(g.draws[i].flags & RDP_UPSCALER_BLENDED);
         }
      CHECK((over != 0) == (behind < 2) && !solid, what[behind]);
      rdp_upscaler_free(u);
   }
}

/* What may be seen through: a room gone dim under one flat rectangle moves
 * as the room does, a picture blended over it is marked so, and a spark
 * that is not one of before has no history, nor has a wall: @kind */
static void test_seen_through(unsigned kind)
{
   const unsigned spark = RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_TEXTURED | kind;
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   rdp_upscaler_triangle_t t;
   double mx, my, z;
   unsigned i, sparks = 0, fresh = 0;
   int frame;

   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 2; frame++)
   {
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      make_triangle(&t, 200 + 4 * frame, 50, 160 + 4 * frame, 100, 250 + 4 * frame, 150);
      rdp_upscaler_triangle(u, &t, sig(1), RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE, 0, SCALE);
      rdp_upscaler_set_writer(u, 1);
      make_triangle(&t, 40, 150, 20, 180, 60, 200);
      rdp_upscaler_triangle(u, &t, sig(2), spark, 0, SCALE);
      rdp_upscaler_set_writer(u, 2);
      if (frame)
      {
         make_triangle(&t, 280, 20, 260, 50, 300, 70);
         rdp_upscaler_triangle(u, &t, sig(2), spark, 0, SCALE);
         rdp_upscaler_set_writer(u, 3);
      }
      rdp_upscaler_rectangle_corners(u, 0.0f, 0.0f, 320.0f, 240.0f, sig(70));
      rdp_upscaler_set_blended(u, true);
      rdp_upscaler_set_writer(u, 4);
      rdp_upscaler_rectangle_corners(u, 10.0f, 10.0f, 30.0f, 30.0f, sig(71));
      rdp_upscaler_set_blended(u, false);
      rdp_upscaler_set_writer(u, 5);
      scanout(u, FB, &g);
   }
   CHECK(motion_at(&g, 206.0 * SCALE, 100.0 * SCALE, &mx, &my, &z) && near(mx, -4.0 * SCALE, 0.01) && near(my, 0.0, 0.01),
         "what a flat rectangle dims keeps its motion");
   for (i = 0; i < g.num_vertices; i++)
   {
      CHECK(g.vertices[i].writer_low != 4.0f, "of which nothing is drawn");
      if (g.vertices[i].writer_low == 3.0f)
         sparks++, fresh += g.vertices[i].writer_high >= 256.0f;
      if (g.vertices[i].writer_low == 2.0f)
         CHECK(g.vertices[i].writer_high < 256.0f, "a spark still there has its history");
   }
   CHECK(sparks && fresh == sparks, "one more of them has none");
   CHECK(g.num_draws && (g.draws[g.num_draws - 1].flags & RDP_UPSCALER_BLENDED)
         && (g.draws[g.num_draws - 1].flags & RDP_UPSCALER_CUT_OUT), "a blended picture is marked so");
   rdp_upscaler_free(u);
}

/* A sky of two pieces blended over the cleared screen has nothing behind it;
 * the clouds over it have it, and so has a glow over the scene */
static void test_first_layer(void)
{
   static const struct { uint32_t how; unsigned flags; bool blended; } layers[5] = {
      { 1, RDP_UPSCALER_TRANSLUCENT, false }, { 1, RDP_UPSCALER_TRANSLUCENT, false },
      { 2, RDP_UPSCALER_TRANSLUCENT, true },
      { 3, RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE, false },
      { 1, RDP_UPSCALER_TRANSLUCENT, true } };
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   unsigned i, k, seen = 0;

   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
   rdp_upscaler_rectangle_corners(u, 0.0f, 0.0f, 320.0f, 240.0f, sig(72));
   rdp_upscaler_set_writer(u, 9);
   for (i = 0; i < 5; i++)
   {
      rdp_upscaler_triangle_t t;
      rdp_upscaler_set_kind(u, layers[i].how);
      make_triangle(&t, 60 + 40 * (int)i, 50, 40 + 40 * (int)i, 100, 80 + 40 * (int)i, 150);
      rdp_upscaler_triangle(u, &t, sig(20 + i), layers[i].flags | RDP_UPSCALER_TEXTURED, 0, SCALE);
      rdp_upscaler_set_writer(u, i + 1);
   }
   rdp_upscaler_set_kind(u, 0);
   scanout(u, FB, &g);
   for (i = 0; i < g.num_draws; i++)
      for (k = 0; k < g.draws[i].count; k++)
      {
         const unsigned name = (unsigned)g.vertices[g.draws[i].first + k].writer_low;
         if (name < 1 || name > 5)
            continue;
         seen |= 1u << name;
         CHECK(((g.draws[i].flags & RDP_UPSCALER_BLENDED) != 0) == layers[name - 1].blended,
               "only what has something behind it shows it");
         CHECK(name == 4 || layers[name - 1].blended || (g.draws[i].flags & RDP_UPSCALER_CUT_OUT),
               "and a sky is not solid by its outline");
      }
   CHECK(seen == 0x3e, "each of them is there");
   rdp_upscaler_free(u);
}

/* The pass covers the pixels the RDP fills: with coverage antialiasing
 * every pixel an edge touches, without only those whose top left corner
 * is inside (sampled at their centres, half a pixel on) */
static void test_sample_rule(void)
{
   unsigned pass;
   for (pass = 0; pass < 2; pass++)
   {
      rdp_upscaler_t *u = rdp_upscaler_new();
      rdp_upscaler_geometry_t g;
      rdp_upscaler_triangle_t t;
      double mx, my, z, e;
      unsigned flags = RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE
         | (pass ? RDP_UPSCALER_ANY_COVERAGE : 0);

      rdp_upscaler_configure(u, true, 8, false);
      scanout(u, FB, &g);
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      /* its major edge upright at x = 100, on the left */
      make_triangle(&t, 100, 50, 180, 100, 100, 150);
      rdp_upscaler_triangle(u, &t, sig(1), flags, 0, SCALE);
      scanout(u, FB, &g);
      e = 100.0 * SCALE + g.jitter_x;

      if (pass)
         CHECK(motion_at(&g, e - 0.4, 100.0 * SCALE + g.jitter_y, &mx, &my, &z),
               "with coverage antialiasing, the pixel the edge grazes is covered");
      else
      {
         CHECK(!motion_at(&g, e + 0.4, 100.0 * SCALE + g.jitter_y + 0.5, &mx, &my, &z),
               "without, a pixel whose corner is left of the edge is not covered");
         CHECK(motion_at(&g, e + 0.6, 100.0 * SCALE + g.jitter_y + 0.5, &mx, &my, &z),
               "without, a pixel whose corner is right of the edge is covered");
      }
      rdp_upscaler_free(u);
   }
}

/* What the motion pass's fragment shader makes of a vertex's planes at
 * render pixel (x, y): where the pixel was, from it; 0 when the planes
 * say nothing */
static int plane_motion_at(const rdp_upscaler_vertex_t *v, double x, double y,
      double *mx, double *my)
{
   const float *a0 = v->plane, *a1 = v->plane + 3, *aw = v->plane + 6;
   const float *d0 = v->plane + 9, *d1 = v->plane + 12, *dw = v->plane + 15;
   double px = x - 160.0 * SCALE, py = y - 120.0 * SCALE;
   double w, u, vv, l0x, l0y, l1x, l1y, r0, r1, det;
   if (!aw[0] && !aw[1] && !aw[2])
      return 0;
   w   = aw[0] * px + aw[1] * py + aw[2];
   u   = (a0[0] * px + a0[1] * py + a0[2]) / w;
   vv  = (a1[0] * px + a1[1] * py + a1[2]) / w;
   l0x = a0[0] + d0[0] - u * (aw[0] + dw[0]);
   l0y = a0[1] + d0[1] - u * (aw[1] + dw[1]);
   l1x = a1[0] + d1[0] - vv * (aw[0] + dw[0]);
   l1y = a1[1] + d1[1] - vv * (aw[1] + dw[1]);
   r0  = (d0[0] - u * dw[0]) * px + (d0[1] - u * dw[1]) * py + (d0[2] - u * dw[2]);
   r1  = (d1[0] - vv * dw[0]) * px + (d1[1] - vv * dw[1]) * py + (d1[2] - vv * dw[2]);
   det = l0x * l1y - l0y * l1x;
   *mx = (r1 * l0y - r0 * l1y) / det;
   *my = (r0 * l1x - r1 * l0x) / det;
   return 1;
}

/* The vertex of @g drawn over render pixel (x, y) */
static const rdp_upscaler_vertex_t *vertex_at(const rdp_upscaler_geometry_t *g,
      double x, double y)
{
   unsigned i;
   const rdp_upscaler_vertex_t *found = NULL;
   for (i = 0; i + 2 < g->num_vertices; i += 3)
   {
      const rdp_upscaler_vertex_t *a = &g->vertices[i];
      const rdp_upscaler_vertex_t *b = &g->vertices[i + 1];
      const rdp_upscaler_vertex_t *c = &g->vertices[i + 2];
      double det = (b->x - a->x) * (c->y - a->y) - (c->x - a->x) * (b->y - a->y);
      double l1, l2;
      if (fabs(det) < 1e-9)
         continue;
      l1 = ((x - a->x) * (c->y - a->y) - (c->x - a->x) * (y - a->y)) / det;
      l2 = ((b->x - a->x) * (y - a->y) - (x - a->x) * (b->y - a->y)) / det;
      if (l1 < -1e-6 || l2 < -1e-6 || 1.0 - l1 - l2 < -1e-6)
         continue;
      found = a;
   }
   return found;
}

/* The attributes s, t, w (and r, g with @shade) as planes over the
 * screen, anchored where the triangle's major edge starts: s = s0 + sx x
 * + sy y, the texels of a surface the screen shows moved by (dx, dy) */
static void set_planes(rdp_upscaler_triangle_t *t, double dx, double dy, int shade)
{
   static const double c[5][3] = {
      { 2000.0, 50.0, 20.0 }, { 3000.0, -10.0, 60.0 }, { 8000.0, 1.0, 2.0 },
      { 1500.0, 30.0, 5.0 }, { 2500.0, -5.0, 40.0 } };
   /* where the attributes are anchored: x at the top of the major edge */
   double line = floor(t->yh / 4.0);
   double x0   = (t->xh + (line * 4.0 - (t->yh & ~3)) * t->dxhdy) / 32768.0;
   double kh   = t->dxhdy * 4.0 / 32768.0;
   unsigned i;
   for (i = 0; i < 5; i++)
   {
      unsigned a = i < 3 ? 4 + i : i - 3;
      double s0  = c[i][0] + c[i][1] * (x0 - dx) + c[i][2] * (line - dy);
      if (!shade && i >= 3)
         break;
      t->attr[a]    = (int32_t)floor(s0 * 65536.0 + 0.5);
      t->attr_dx[a] = (int32_t)floor(c[i][1] * 65536.0 + 0.5);
      /* (per line down the major edge, which slants by kh a line) */
      t->attr_de[a] = (int32_t)floor((c[i][2] + c[i][1] * kh) * 65536.0 + 0.5);
   }
}

/* A triangle cut off far beyond the screen: its corner there jumps
 * about as the RSP clips it, while what is on screen stands still or
 * moves as its texture (or its shade) says, pixel by pixel */
static void test_planes(void)
{
   static const double a[6] = { 100, 20, -500, 300, 300, 200 };
   static const double b[6] = { 100, 20, -470, 300, 300, 200 };
   static const double on[6] = { 100, 20, 40, 200, 300, 200 };
   static const double on2[6] = { 104, 20, 44, 200, 304, 200 };
   const unsigned tex = RDP_UPSCALER_TEXTURED | RDP_UPSCALER_PERSPECTIVE;
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   rdp_upscaler_triangle_t t;
   const rdp_upscaler_vertex_t *v;
   double mx, my, px, py;
   int k;

   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);

   for (k = 0; k < 6; k++)
   {
      /* 0: the texture stood still; 1: it moved by (3, -2); 2: the
       * shade did, untextured; 3: the texture tells nothing (t does
       * not vary, and without perspective neither does t / w), the
       * corners do; 4: the texture moved under a triangle drawn again
       * exactly where it was; 5: all three corners on screen, the
       * triangle moved by (4, 0) and its texture by (3, -2): the
       * corners tell */
      unsigned flags = k == 2 ? RDP_UPSCALER_SHADED : k == 3 ? RDP_UPSCALER_TEXTURED : tex;
      double dx = k == 1 || k == 2 || k >= 4 ? 3.0 : 0.0, dy = dx ? -2.0 : 0.0;
      const double *first = k == 5 ? on : a;
      const double *second = k == 4 ? a : k == 5 ? on2 : b;
      make_triangle(&t, first[0], first[1], first[2], first[3], first[4], first[5]);
      set_planes(&t, 0.0, 0.0, k == 2);
      if (k == 3)
         t.attr_dx[5] = t.attr_de[5] = 0;
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      rdp_upscaler_triangle(u, &t, sig(11 + k), flags, 0, SCALE);
      scanout(u, FB, &g);
      make_triangle(&t, second[0], second[1], second[2], second[3], second[4], second[5]);
      set_planes(&t, dx, dy, k == 2);
      if (k == 3)
         t.attr_dx[5] = t.attr_de[5] = 0;
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      rdp_upscaler_triangle(u, &t, sig(11 + k), flags, 0, SCALE);
      scanout(u, FB, &g);

      px = 120.0 * SCALE + g.jitter_x;
      py = 150.0 * SCALE + g.jitter_y;
      v  = vertex_at(&g, px, py);
      CHECK(v != NULL, "the triangle covers the pixel");
      if (!v)
         continue;
      switch (k)
      {
         case 0:
            CHECK(!plane_motion_at(v, px, py, &mx, &my) && v->motion_x == 0.0f && v->motion_y == 0.0f,
                  "a clipped triangle whose texture stood still stands still, however its far corner jumped");
            break;
         case 1:
         case 2:
            CHECK(plane_motion_at(v, px, py, &mx, &my)
                  && near(mx, -dx * SCALE, 0.05) && near(my, -dy * SCALE, 0.05),
                  k == 1 ? "the pixel points back to where its texel was"
                         : "the pixel points back to where its shade was");
            CHECK(plane_motion_at(v, px + 50.0, py - 30.0, &mx, &my)
                  && near(mx, -dx * SCALE, 0.05) && near(my, -dy * SCALE, 0.05),
                  "so does every other pixel of the triangle");
            break;
         case 3:
            CHECK(!plane_motion_at(v, px, py, &mx, &my) && (v->motion_x != 0.0f || v->motion_y != 0.0f),
                  "with nothing in the attributes to go by, the corners tell");
            break;
         case 4:
            CHECK(!plane_motion_at(v, px, py, &mx, &my) && v->motion_x == 0.0f && v->motion_y == 0.0f,
                  "drawn again where it was, it stands still whatever its attributes did");
            break;
         case 5:
            /* (the test has its w move with the texels: that is seen) */
            CHECK(plane_motion_at(v, px, py, &mx, &my)
                  && near(mx, -4.0 * SCALE, 0.1) && near(my, 0.0, 0.1)
                  && near(v->motion_x, -4.0 * SCALE, 0.05) && near(v->motion_y, 0.0, 0.05),
                  "with its corners on screen, they tell, whatever its texture did");
            break;
      }
   }
   rdp_upscaler_free(u);
}

static void test_history(void)
{
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   rdp_upscaler_triangle_t t;
   double mx, my, z;

   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);

   /* double buffered: drawn into FB2 while FB is shown, and back */
   make_triangle(&t, 100, 50, 60, 100, 150, 150);
   rdp_upscaler_set_color_image(u, FB2, STRIDE, 1);
   rdp_upscaler_triangle(u, &t, sig(1), 0, 0, SCALE);
   scanout(u, FB, &g);
   CHECK(g.num_vertices == 0, "a framebuffer the VI never showed is not jittered");
   scanout(u, FB2, &g);
   make_triangle(&t, 104, 50, 64, 100, 154, 150);
   rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
   rdp_upscaler_triangle(u, &t, sig(1), 0, 0, SCALE);
   make_triangle(&t, 108, 50, 68, 100, 158, 150);
   rdp_upscaler_set_color_image(u, FB2, STRIDE, 1);
   rdp_upscaler_triangle(u, &t, sig(1), 0, 0, SCALE);
   scanout(u, FB, &g);
   CHECK(motion_at(&g, 104.0 * SCALE + g.jitter_x, 100.0 * SCALE + g.jitter_y, &mx, &my, &z)
         && near(mx, 0.0, 0.05), "the first frame shown has nothing to come from");
   scanout(u, FB2, &g);
   CHECK(motion_at(&g, 108.0 * SCALE + g.jitter_x, 100.0 * SCALE + g.jitter_y, &mx, &my, &z)
         && near(mx, -4.0 * SCALE, 0.05), "double buffered frames move from the frame shown before");
   scanout(u, FB2, &g);
   CHECK(motion_at(&g, 108.0 * SCALE + g.jitter_x, 100.0 * SCALE + g.jitter_y, &mx, &my, &z)
         && near(mx, 0.0, 0.05), "a frame shown again stands still");

   rdp_upscaler_configure(u, true, 8, true);
   scanout(u, FB2, &g);
   CHECK(g.reset && g.num_vertices == 0, "a reset forgets the frames before");
   rdp_upscaler_configure(u, false, 8, false);
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB2, &g);
   CHECK(g.reset, "turning the upscaler on starts over");
   rdp_upscaler_free(u);
}

/* A game's frame @n, of @runs to a picture: a part of it is drawn, and the
 * last that is whole shown, or passed over; true where there is one */
static bool ahead_run(rdp_upscaler_t *u, unsigned n, unsigned runs, bool show, rdp_upscaler_geometry_t *g,
      uint64_t *drawn)
{
   static const uint32_t buffers[3] = { FB, FB2, OFFSCR };
   const unsigned picture = n / runs;
   const unsigned shown   = (n + 1) / runs;
   rdp_upscaler_framebuffer_t fb;
   unsigned i;
   for (i = n % runs; i < 6; i += runs)
   {
      /* (the same mesh twice, so that one counted twice is found out) */
      const double x = 40.0 + 30.0 * i + 1.5 * picture;
      rdp_upscaler_triangle_t t;
      make_triangle(&t, x + 20, 50 + 5 * i, x, 80 + 5 * i, x + 25, 110 + 5 * i);
      rdp_upscaler_set_color_image(u, buffers[picture % 3], STRIDE, 1);
      rdp_upscaler_triangle(u, &t, sig(1 + i / 4), 0, 0, SCALE);
   }
   if (!shown)
      return false;
   memset(&fb, 0, sizeof(fb));
   fb.origin    = buffers[(shown - 1) % 3];
   fb.stride    = STRIDE;
   fb.size_log2 = 1;
   fb.width     = 320;
   fb.height    = 240;
   if (!show)
   {
      rdp_upscaler_pass_over(u, &fb);
      return false;
   }
   *drawn = rdp_upscaler_drawn(u, &fb);
   scanout(u, fb.origin, g);
   return true;
}

#define AHEAD_FRAMES 40
/* @ahead frames ahead in every one of them, or, with @back, that many back
 * and on again in every fifth */
static void test_ahead(unsigned runs, unsigned ahead, unsigned back)
{
   rdp_upscaler_t *plain = rdp_upscaler_new();
   rdp_upscaler_t *u     = rdp_upscaler_new();
   static rdp_upscaler_vertex_t kept[AHEAD_FRAMES + 8][256];
   static rdp_upscaler_geometry_t frames[AHEAD_FRAMES + 8];
   static bool again[AHEAD_FRAMES + 8];
   /* (what names the states saved) */
   static const char states[8] = { 0 };
   rdp_upscaler_geometry_t g;
   uint64_t drawn = 0, before = 0;
   unsigned n, k;
   bool same = true, repeats = true, moves = false;

   rdp_upscaler_configure(plain, true, 8, false);
   rdp_upscaler_configure(u, true, 8, false);
   memset(frames, 0, sizeof(frames));
   for (n = 0; n < AHEAD_FRAMES + 8; n++)
   {
      if (!ahead_run(plain, n, runs, true, &g, &drawn))
         continue;
      again[n]  = drawn == before;
      before    = drawn;
      frames[n] = g;
      CHECK(g.num_vertices <= 256, "room for the frame");
      if (g.num_vertices)
         memcpy(kept[n], g.vertices, g.num_vertices * sizeof(*g.vertices));
   }
   before = 0;
   for (n = 0; n < AHEAD_FRAMES; n++)
   {
      bool shown;
      unsigned at = n;
      if (n < 8)
         shown = ahead_run(u, n, runs, true, &g, &drawn);
      else if (back)
      {
         if (n % 5 == 0 && n >= 16)
         {
            rdp_upscaler_state_loaded(u, &states[(n - back) & 7], NULL);
            for (k = back; k; k--)
            {
               rdp_upscaler_state_saved(u, &states[(n - k) & 7], 0);
               ahead_run(u, n - k, runs, false, &g, &drawn);
            }
         }
         rdp_upscaler_state_saved(u, &states[n & 7], 0);
         shown = ahead_run(u, n, runs, true, &g, &drawn);
      }
      else
      {
         ahead_run(u, n, runs, false, &g, &drawn);
         rdp_upscaler_state_saved(u, &states[0], 0);
         for (k = 1; k < ahead; k++)
            ahead_run(u, n + k, runs, false, &g, &drawn);
         at    = n + ahead;
         shown = ahead_run(u, at, runs, true, &g, &drawn);
         rdp_upscaler_state_loaded(u, &states[0], NULL);
      }
      if (!shown)
         continue;
      /* (the first goes from an earlier one, and the next may be it again) */
      if (n >= 8 + 2 * runs)
      {
         const rdp_upscaler_geometry_t *f = &frames[at];
         same    = same && g.num_vertices == f->num_vertices && g.jitter_x == f->jitter_x && g.jitter_y == f->jitter_y
               && g.still == f->still && !g.reset
               && (!g.num_vertices || memcmp(g.vertices, kept[at], g.num_vertices * sizeof(*g.vertices)) == 0);
         /* (not of one shown before the first was loaded) */
         repeats = repeats && ((back && n <= 20) || (drawn == before) == again[at]);
         moves   = moves || (g.num_vertices && !g.still);
      }
      before = drawn;
   }
   CHECK(moves, "there are frames to tell apart");
   CHECK(same, back ? "gone back and on: the frames there would have been" : "run ahead: the frames there would have been");
   CHECK(repeats, "and those shown again are known to be");
   rdp_upscaler_free(plain);
   rdp_upscaler_free(u);
}

/* The factor for a frame: nearest the wanted width within the range, kept
 * while it fits, unless a frame of another size has a larger one nearer
 * (a menu drawn wide must not leave the game at the factor the menu
 * needed); a smaller one, though nearer, is not taken over a factor
 * that still fits, and nor is a processor remade for it */
static void test_factor(void)
{
   rdp_upscaler_range_t r;
   r.want_width = 2880;
   r.min_width  = 960;
   r.min_height = 720;
   r.max_width  = 2880;
   r.max_height = 2160;
   CHECK(rdp_upscaler_factor(&r, 320, 240, 0, 0, 0) == 8, "320x240: 8x, nearest 2880 wide");
   CHECK(rdp_upscaler_factor(&r, 440, 325, 0, 0, 0) == 4, "440x325: 8x is too wide, 4x");
   CHECK(rdp_upscaler_factor(&r, 440, 325, 4, 440, 325) == 4, "the same frames keep their factor");
   CHECK(rdp_upscaler_factor(&r, 320, 237, 4, 440, 325) == 8, "frames of another size take the larger factor nearer");
   CHECK(rdp_upscaler_factor(&r, 320, 237, 8, 320, 237) == 8, "and keep it");
   CHECK(rdp_upscaler_factor(&r, 440, 325, 8, 320, 237) == 4, "the wide menu again: 8x no longer fits, 4x");
   CHECK(rdp_upscaler_factor(&r, 100, 75, 0, 0, 0) == 0, "nothing fits: 0");
   CHECK(rdp_upscaler_factor(&r, 100, 75, 8, 320, 240) == 0, "a kept factor that no longer fits is not kept");
   r.want_width = 1600;
   CHECK(rdp_upscaler_factor(&r, 320, 240, 0, 0, 0) == 4, "the nearer of 1280 and 2560 to 1600");
   r.want_width = 1920;
   CHECK(rdp_upscaler_factor(&r, 320, 240, 0, 0, 0) == 8, "the larger on a tie");
   r.want_width = 640;
   r.min_width  = 160;
   r.min_height = 120;
   r.max_width  = 1280;
   r.max_height = 960;
   CHECK(rdp_upscaler_factor(&r, 320, 240, 0, 0, 0) == 2, "320x240 for 640 wide: 2x is 640 exactly");
   CHECK(rdp_upscaler_factor(&r, 640, 474, 2, 320, 240) == 2,
         "frames twice the size: 1x would be nearer, 2x still fits and stands");
   CHECK(rdp_upscaler_factor(&r, 640, 474, 2, 640, 474) == 2, "and stands");
}

/* ---- triangles given by their vertices: a renderer that transforms
 * them itself (GLideN64) ---- */

/* (the line on the screen that is level with the eye) */
static double horizon = 120.0;

/* A vertex of the world through a camera at (@cx, 0, 0) looking down -z:
 * x, y in native pixels (y down), z 0 near to 1, and w */
static void project(const double *world, double cx, double *out)
{
   const double f = 160.0;
   double w = -world[2];
   out[0] = 160.0 + f * (world[0] - cx) / w;
   out[1] = horizon - f * world[1] / w;
   out[2] = 1.0 - 1.0 / (w > 1.0 ? w : 1.0);
   out[3] = w;
}

/* The planes of b1 / w, b2 / w and 1 / w over the native pixels, from the
 * three vertices as (x w, y w, w) each: b / w = (x, y, 1) inverse(N) */
static void vertex_planes(const double v[3][4], double *planes)
{
   double n[3][3], inv[3][3], det;
   unsigned i;
   for (i = 0; i < 3; i++)
   {
      n[i][0] = v[i][0] * v[i][3];
      n[i][1] = v[i][1] * v[i][3];
      n[i][2] = v[i][3];
   }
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
   for (i = 0; i < 2; i++)
   {
      planes[3 * i]     = inv[2][i + 1] / det;
      planes[3 * i + 1] = inv[0][i + 1] / det;
      planes[3 * i + 2] = inv[1][i + 1] / det;
   }
   planes[6] = (inv[2][0] + inv[2][1] + inv[2][2]) / det;
   planes[7] = (inv[0][0] + inv[0][1] + inv[0][2]) / det;
   planes[8] = (inv[1][0] + inv[1][1] + inv[1][2]) / det;
}

/* Hands over the world triangle @tri as the camera at @cx sees it, with
 * its planes or without */
static uint32_t texels;

static void draw_world(rdp_upscaler_t *u, const double tri[3][3], double cx,
      int with_planes, uint64_t signature, unsigned flags)
{
   double v[3][4], planes[9];
   float xyz[9];
   unsigned i;
   for (i = 0; i < 3; i++)
   {
      project(tri[i], cx, v[i]);
      xyz[3 * i]     = (float)v[i][0];
      xyz[3 * i + 1] = (float)v[i][1];
      xyz[3 * i + 2] = (float)v[i][2];
   }
   vertex_planes(v, planes);
   rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
   rdp_upscaler_triangle_vertices(u, xyz, with_planes ? planes : NULL, signature, texels, flags);
}

/* How much nearer pixel (@x, @y) was in the frame before, by @v's planes:
 * their w then, where it was, to their w now (upscaler_motion.h) */
static double nearer_by(const rdp_upscaler_vertex_t *v, double x, double y)
{
   const float *aw = v->plane + 6, *dw = v->plane + 15;
   const double px = x - 160.0 * SCALE, py = y - 120.0 * SCALE;
   double mx, my;
   if (!plane_motion_at(v, x, y, &mx, &my))
      return 1.0;
   if (mx != mx || my != my)
   {
      /* (the planes say no more than this) */
      mx = v->motion_x;
      my = v->motion_y;
   }
   return ((aw[0] + dw[0]) * (px + mx) + (aw[1] + dw[1]) * (py + my) + aw[2] + dw[2])
      / (aw[0] * px + aw[1] * py + aw[2]);
}

/* A floor from its two nearer corners to the farther third, those behind the
 * eye cut off as vk_upscaler.c does */
static void draw_ground(rdp_upscaler_t *u, const double (*at)[3], uint64_t signature)
{
   double v4[3][4], planes[9], cut[3][3];
   float xyz[9];
   unsigned i, k, flags = RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE;
   for (i = 0; i < 3; i++)
   {
      const double w = -at[i][2];
      v4[i][3] = w;
      v4[i][0] = 160.0 + 160.0 * at[i][0] / w;
      v4[i][1] = 120.0 - 160.0 * at[i][1] / w;
   }
   vertex_planes((const double (*)[4])v4, planes);
   memcpy(cut, at, sizeof(cut));
   for (i = 0; i < 2; i++)
      if (at[i][2] > -0.0625)
      {
         const double t = (-0.0625 - at[2][2]) / (at[i][2] - at[2][2]);
         for (k = 0; k < 3; k++)
            cut[i][k] = at[2][k] + t * (at[i][k] - at[2][k]);
         flags |= RDP_UPSCALER_NEAR_CUT;
      }
   for (i = 0; i < 3; i++)
   {
      const double w = -cut[i][2];
      xyz[3 * i]     = (float)(160.0 + 160.0 * cut[i][0] / w);
      xyz[3 * i + 1] = (float)(120.0 - 160.0 * cut[i][1] / w);
      xyz[3 * i + 2] = (float)(1.0 - 1.0 / w);
   }
   rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
   rdp_upscaler_triangle_vertices(u, xyz, planes, signature, 0, flags);
}

/* A picture of a room, whole or in strips, drawn before what it is behind or
 * over walls that are for their depth alone: it is behind all of it, or it is
 * not. A part of the scenery without a depth is: who goes past it hid it. */
static void test_room_picture(void)
{
   static const double picture[2][3][3] = {
      { { -900.0, 900.0, -200.0 }, { 900.0, 900.0, -200.0 }, { 0.0, -1800.0, -200.0 } },
      { { -50.0, 50.0, -200.0 }, { 50.0, 50.0, -200.0 }, { 0.0, -50.0, -200.0 } } };
   static const double wall[3][3] = {
      { -100.0, 20.0, -400.0 }, { 100.0, 20.0, -400.0 }, { 0.0, 60.0, -400.0 } };
   static const uint32_t wide[2] = { 320 * 4 - 1, 200 * 4 };
   unsigned after, what, frame, i;
   for (after = 0; after < 2; after++)
      for (what = 0; what < 4; what++)
      {
         const bool all = !(what & 1);
         rdp_upscaler_t *u = rdp_upscaler_new();
         rdp_upscaler_geometry_t g;
         rdp_upscaler_configure(u, true, 8, false);
         scanout(u, FB, &g);
         for (frame = 0; frame < 2; frame++)
         {
            for (i = 0; i < 4; i++)
            {
               if (!i)
                  rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
               if (i == 1 || i == 3)
                  draw_world(u, wall, 0.0, 0, sig(80 + i), RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE);
               else if (i == 2 * after && what < 2)
                  draw_world(u, picture[what], 0.0, 0, sig(80), 0);
               else if (i == 2 * after)
                  rdp_upscaler_rectangle(u, 0, 60 * 4, wide[what & 1], 66 * 4, sig(84));
            }
            scanout(u, FB, &g);
         }
         i = after ? 3 : 0;
         CHECK(g.num_vertices >= 9 && g.vertices[i].z == (after && all ? 0.0f : 1.0f), "how far a room's picture is");
         rdp_upscaler_free(u);
      }
}

/* A corridor's floor, whose sections are all alike, and a camera that goes
 * back: the nearest is no longer behind the eye, and was itself. The next
 * one was much more like it, by its corners. */
static void test_comes_from_behind(void)
{
   static const double floor_[3][3] = {
      { -400.0, -50.0, 0.0 }, { 400.0, -50.0, 0.0 }, { 0.0, -50.0, -600.0 } };
   static const double starts[2] = { 10.0, -10.0 };
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   const rdp_upscaler_vertex_t *v;
   double mx, my;
   unsigned frame, part, i;
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 2; frame++)
   {
      for (part = 0; part < 2; part++)
      {
         double at[3][3];
         memcpy(at, floor_, sizeof(at));
         for (i = 0; i < 3; i++)
            at[i][2] += starts[frame] - 600.0 * part;
         draw_ground(u, (const double (*)[3])at, sig(72));
      }
      scanout(u, FB, &g);
   }
   /* (100 away, and 80 before: 80 pixels under the middle, and 100) */
   v = vertex_at(&g, 160 * SCALE, 200 * SCALE);
   CHECK(v && plane_motion_at(v, 160.0 * SCALE + g.jitter_x, 200.0 * SCALE + g.jitter_y, &mx, &my)
         && near(mx, 0.0, 0.1) && near(my, 20.0 * SCALE, 0.1), "what was cut behind the eye is found");
   rdp_upscaler_free(u);
}

/* A camera that goes ahead: what is said of how far each pixel was, on a
 * floor that goes on under the eye and on a wall without planes */
static void test_goes_ahead(double ahead)
{
   static const double ground[3][3] = {
      { -400.0, -50.0, 60.0 }, { 400.0, -50.0, 60.0 }, { 0.0, -50.0, -2000.0 } };
   static const double wall[3][3] = {
      { -40.0, 20.0, -200.0 }, { 40.0, 20.0, -200.0 }, { 0.0, 60.0, -200.0 } };
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   const rdp_upscaler_vertex_t *v;
   int frame, y;
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 2; frame++)
   {
      double near_ground[3][3], near_wall[3][3];
      memcpy(near_ground, ground, sizeof(ground));
      memcpy(near_wall, wall, sizeof(wall));
      if (frame)
      {
         unsigned i;
         for (i = 0; i < 3; i++)
         {
            near_ground[i][2] += ahead;
            near_wall[i][2]   += ahead;
         }
      }
      draw_ground(u, (const double (*)[3])near_ground, sig(70));
      draw_world(u, (const double (*)[3])near_wall, 0.0, 0, sig(71), RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE);
      scanout(u, FB, &g);
   }
   for (y = 150; y < 240; y += 20)
   {
      const double w = 8000.0 / (y - 120.0);
      v = vertex_at(&g, 160 * SCALE, y * SCALE);
      CHECK(v && near(nearer_by(v, 160.0 * SCALE + g.jitter_x, y * SCALE + g.jitter_y), w / (w + ahead), 0.01),
            "how far a pixel of the floor was");
   }
   /* (the middle of it: 200 away before) */
   v = vertex_at(&g, 160 * SCALE, 92 * SCALE);
   CHECK(v && near(nearer_by(v, 160.0 * SCALE, 92.0 * SCALE), (200.0 - ahead) / 200.0, 0.01),
         "and of a wall without planes");
   rdp_upscaler_free(u);
}

/* The ground under a race, whose triangle the screen cuts at every corner:
 * its texels say where it was, stretched by more than half as it goes by.
 * What is more than twice as far from the horizon, or less than half, is the
 * next tile of it. @part: how far from it what is at @y was, of how far it
 * is. */
static void test_ground_goes_by(double part, bool follows)
{
   const double horizon = 130.0, x = 107.0, y = 205.0;
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   const rdp_upscaler_vertex_t *v;
   double mx = 0.0, my = 0.0;
   int frame;
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 2; frame++)
   {
      /* w is 100 a line from the horizon, t over w what is ahead of the eye */
      const double run  = frame ? 2000.0 * (1.0 / part - 1.0) / (y - horizon) : 0.0;
      const double c[3][3] = {
         { -160.0 * 20.0, 20.0, 0.0 }, { 2000.0 - run * horizon, 0.0, run }, { -100.0 * horizon, 0.0, 100.0 } };
      rdp_upscaler_triangle_t t;
      unsigned i;
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      make_triangle(&t, 0, 135, 0, 240, 320, 240);
      for (i = 0; i < 3; i++)
      {
         const double slope = t.dxhdy * 4.0 / 32768.0;
         t.attr[4 + i]    = (int32_t)floor((c[i][0] + c[i][2] * 135.0) * 65536.0 + 0.5);
         t.attr_dx[4 + i] = (int32_t)floor(c[i][1] * 65536.0 + 0.5);
         t.attr_de[4 + i] = (int32_t)floor((c[i][2] + c[i][1] * slope) * 65536.0 + 0.5);
      }
      rdp_upscaler_triangle(u, &t, sig(45), RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE
            | RDP_UPSCALER_TEXTURED | RDP_UPSCALER_PERSPECTIVE, 0, SCALE);
      scanout(u, FB, &g);
   }
   v = vertex_at(&g, x * SCALE, y * SCALE);
   CHECK(v != NULL, "the ground covers the pixel");
   if (v && follows)
      CHECK(plane_motion_at(v, x * SCALE + g.jitter_x, y * SCALE + g.jitter_y, &mx, &my)
            && near(my, (part - 1.0) * (y - horizon) * SCALE, 0.5) && near(mx, (part - 1.0) * (x - 160.0) * SCALE, 0.5),
            "ground that goes by is where its texels were");
   else if (v)
      CHECK(!plane_motion_at(v, x * SCALE + g.jitter_x, y * SCALE + g.jitter_y, &mx, &my),
            "and is not the next tile of it");
   rdp_upscaler_free(u);
}

/* Where the world point seen at native pixel (@x, @y) on the plane
 * y = -50 by the camera at @cx is seen by the camera at @px */
static void floor_was(double x, double y, double cx, double px, double *ox, double *oy)
{
   const double f = 160.0;
   double w  = -50.0 * f / (120.0 - y);      /* y = 120 - f * -50 / w */
   double wx = cx + (x - 160.0) * w / f;
   *ox = 160.0 + f * (wx - px) / w;
   *oy = y;
}

static void test_vertices(void)
{
   /* the floor under the camera, running from before the eye to far
    * off: its near vertices are off the screen by many of them */
   static const double ground[3][3] = {
      { -400.0, -50.0, -20.0 }, { 400.0, -50.0, -20.0 }, { 0.0, -50.0, -2000.0 } };
   /* a small one facing the camera, all of it on screen */
   static const double wall[3][3] = {
      { -40.0, -20.0, -200.0 }, { 40.0, -20.0, -200.0 }, { 0.0, 40.0, -200.0 } };
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   const rdp_upscaler_vertex_t *v;
   float jx, jy;
   double mx, my, wx, wy, z;
   unsigned i;
   int k;

   rdp_upscaler_configure(u, true, 8, false);
   rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
   CHECK(!rdp_upscaler_draw_jitter(u, &jx, &jy) && jx == 0.0f && jy == 0.0f,
         "no jitter before the VI showed the framebuffer");
   scanout(u, FB, &g);
   rdp_upscaler_set_color_image(u, OFFSCR, 64, 1);
   CHECK(!rdp_upscaler_draw_jitter(u, &jx, &jy) && jx == 0.0f && jy == 0.0f,
         "nor for a texture rendered to");

   rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
   CHECK(rdp_upscaler_draw_jitter(u, &jx, &jy) && (jx != 0.0f || jy != 0.0f)
         && jx >= -0.5f && jx <= 0.5f && jy >= -0.5f && jy <= 0.5f,
         "the shown framebuffer's triangles are jittered");
   draw_world(u, wall, 0.0, 1, sig(40), RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE);
   rdp_upscaler_rectangle_corners(u, 10.0f, 20.0f, 30.0f, 40.0f, sig(43));
   scanout(u, FB, &g);
   CHECK(g.jitter_x == jx && g.jitter_y == jy, "the frame shown has the jitter its triangles were given");
   CHECK(g.num_vertices == 9 && g.num_draws == 2, "three vertices a triangle, six a rectangle");
   if (g.num_vertices == 9)
   {
      double p[4];
      for (i = 0; i < 3; i++)
      {
         project(wall[i], 0.0, p);
         CHECK(near(g.vertices[i].x, p[0] * SCALE + g.jitter_x, 1e-3)
               && near(g.vertices[i].y, p[1] * SCALE + g.jitter_y, 1e-3)
               && near(g.vertices[i].z, p[2], 1e-6),
               "a vertex is drawn where it was given, jittered, at its depth");
      }
      CHECK(g.draws[0].flags == (RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE) && g.draws[0].count == 3,
            "under its depth state");
      CHECK(near(g.vertices[3].x, 10.0 * SCALE + g.jitter_x, 1e-3) && near(g.vertices[8].y, 40.0 * SCALE + g.jitter_y, 1e-3)
            && g.draws[1].flags == 0 && g.draws[1].count == 6,
            "the rectangle at its corners, over everything");
   }
   rdp_upscaler_free(u);

   /* k 0: the planes; 1: without them, the corners alone */
   for (k = 0; k < 2; k++)
   {
      u = rdp_upscaler_new();
      /* (with room made at load, and without: the same) */
      if (k == 0)
         CHECK(rdp_upscaler_reserve(u, 1000), "room for a frame's triangles");
      rdp_upscaler_configure(u, true, 8, false);
      scanout(u, FB, &g);
      draw_world(u, ground, 0.0, k == 0, sig(41), 0);
      draw_world(u, wall, 0.0, k == 0, sig(42), 0);
      scanout(u, FB, &g);
      /* the camera a step to the right: the floor's near vertices, 20
       * before the eye, go 240 pixels, far further than anything on
       * screen does */
      draw_world(u, ground, 30.0, k == 0, sig(41), 0);
      draw_world(u, wall, 30.0, k == 0, sig(42), 0);
      scanout(u, FB, &g);
      CHECK(g.num_vertices == 6, "both triangles drawn");

      /* on the floor near the camera, and far up it */
      for (i = 0; i < 2; i++)
      {
         double x = i ? 170.0 : 120.0, y = i ? 150.0 : 220.0;
         double px = x * SCALE + g.jitter_x, py = y * SCALE + g.jitter_y;
         floor_was(x, y, 30.0, 0.0, &wx, &wy);
         v = vertex_at(&g, px, py);
         CHECK(v != NULL, "the floor covers the pixel");
         if (!v)
            continue;
         if (k == 0)
         {
            /* (the planes are over the pixels before the jitter: the
             * shader takes it off) */
            CHECK(plane_motion_at(v, x * SCALE, y * SCALE, &mx, &my)
                  && near(mx, (wx - x) * SCALE, 0.05) && near(my, (wy - y) * SCALE, 0.05),
                  i ? "far up the floor a pixel was where the floor there was"
                    : "near the camera a floor pixel was where the floor there was, through perspective");
         }
         else
         {
            CHECK(!plane_motion_at(v, x * SCALE, y * SCALE, &mx, &my), "without planes there are none");
            CHECK(motion_at(&g, px, py, &mx, &my, &z) && (mx != 0.0 || my != 0.0),
                  "and the corners tell: the vertex far off the screen is matched, having gone as far as it is out");
         }
      }
      /* the wall, 200 away: 24 pixels */
      {
         double px = 136.0 * SCALE + g.jitter_x, py = 110.0 * SCALE + g.jitter_y;
         CHECK(motion_at(&g, px, py, &mx, &my, &z) && near(mx, 24.0 * SCALE, 0.05) && near(my, 0.0, 0.05),
               "the wall's corners say how far it went");
         v = vertex_at(&g, px, py);
         if (k == 0)
            CHECK(v && plane_motion_at(v, 136.0 * SCALE, 110.0 * SCALE, &mx, &my)
                  && near(mx, 24.0 * SCALE, 0.05) && near(my, 0.0, 0.05),
                  "and so do its planes");
      }

      /* a jump further than anything on screen goes in a frame */
      draw_world(u, ground, 30.0, k == 0, sig(41), 0);
      draw_world(u, wall, 230.0, k == 0, sig(42), 0);
      scanout(u, FB, &g);
      {
         double p[4];
         project(wall[2], 230.0, p);
         v = vertex_at(&g, p[0] * SCALE + g.jitter_x, (p[1] + 10.0) * SCALE + g.jitter_y);
         CHECK(v && v->motion_x == 0.0f && v->motion_y == 0.0f
               && !plane_motion_at(v, p[0] * SCALE, (p[1] + 10.0) * SCALE, &mx, &my),
               "a triangle on screen that jumped too far stands still");
      }
      rdp_upscaler_free(u);
   }
}

/* The tiles of a wall, the first cut by the edge of the screen: it is found
 * again by its texels where they were in it, though those of the next tile
 * are nearer, and so is one that comes to be whole */
static void test_cut_tiles(void)
{
   static const double cut[6]    = { 0, 60, 100, 70, 10, 160 };
   static const double next[6]   = { 110, 60, 200, 70, 110, 160 };
   static const double slid[6]   = { 0, 62, 75, 70, 0, 150 };
   static const double whole[6]  = { 20, 55, 130, 70, 40, 160 };
   static const double screen[6] = { 0, 0, 320, 0, 0, 240 };
   const unsigned tex = RDP_UPSCALER_TEXTURED | RDP_UPSCALER_PERSPECTIVE;
   int k;
   for (k = 0; k < 3; k++)
   {
      const double *first  = k == 2 ? screen : cut;
      const double *second = k == 0 ? slid : k == 1 ? whole : screen;
      double dx            = k == 1 ? 30.0 : -25.0;
      rdp_upscaler_t *u    = rdp_upscaler_new();
      rdp_upscaler_geometry_t g;
      rdp_upscaler_triangle_t t;
      const rdp_upscaler_vertex_t *v;
      double mx = 0.0, my = 0.0, px, py;

      rdp_upscaler_configure(u, true, 8, false);
      scanout(u, FB, &g);
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      make_triangle(&t, first[0], first[1], first[2], first[3], first[4], first[5]);
      set_planes(&t, 0.0, 0.0, 0);
      rdp_upscaler_triangle(u, &t, sig(80), tex, 0, SCALE);
      if (k < 2)
      {
         make_triangle(&t, next[0], next[1], next[2], next[3], next[4], next[5]);
         set_planes(&t, dx * 0.6, 0.0, 0);
         rdp_upscaler_triangle(u, &t, sig(80), tex, 0, SCALE);
      }
      scanout(u, FB, &g);

      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      make_triangle(&t, second[0], second[1], second[2], second[3], second[4], second[5]);
      set_planes(&t, dx, 0.0, 0);
      rdp_upscaler_triangle(u, &t, sig(80), tex, 0, SCALE);
      scanout(u, FB, &g);

      px = 45.0 * SCALE + g.jitter_x;
      py = 90.0 * SCALE + g.jitter_y;
      v  = vertex_at(&g, px, py);
      CHECK(v && plane_motion_at(v, px, py, &mx, &my)
            && near(mx, -dx * SCALE, 0.1) && near(my, 0.0, 0.1),
            k == 0 ? "a tile the screen cuts is found again, not the next one"
            : k == 1 ? "and one the screen cut, whole"
            : "a floor that fills the screen slides, its corners where they were");
      rdp_upscaler_free(u);
   }
}

/* The land triangle @tri from @cx, @cz, turned by @yaw: its texels are where on
 * the land it is from @tile, however it is cut; a depth says no farther than
 * 200 */
static void draw_land(rdp_upscaler_t *u, const double tri[3][3], const double *from,
      double tile_x, double tile_z, uint64_t signature, unsigned id)
{
   double at[3][2], of[3][3], planes[9], det;
   float xyz[9];
   unsigned i, k;
   for (i = 0; i < 3; i++)
   {
      const double x = tri[i][0] - from[0], z = tri[i][2] - from[1];
      const double w = -(z * cos(from[2]) + x * sin(from[2]));
      at[i][0] = 160.0 + 160.0 * (x * cos(from[2]) - z * sin(from[2])) / w;
      at[i][1] = 60.0 - 160.0 * tri[i][1] / w;
      of[i][0] = (tri[i][0] - tile_x) / w;
      of[i][1] = (tri[i][2] - tile_z) / w;
      of[i][2] = 1.0 / w;
      xyz[3 * i]     = (float)at[i][0];
      xyz[3 * i + 1] = (float)at[i][1];
      xyz[3 * i + 2] = (float)(1.0 - (1.0 / w - 1.0 / 200.0));
   }
   det = (at[1][0] - at[0][0]) * (at[2][1] - at[0][1]) - (at[2][0] - at[0][0]) * (at[1][1] - at[0][1]);
   for (k = 0; k < 3; k++)
   {
      const double a = of[1][k] - of[0][k], b = of[2][k] - of[0][k];
      planes[3 * k + 1] = (a * (at[2][1] - at[0][1]) - b * (at[1][1] - at[0][1])) / det;
      planes[3 * k + 2] = (b * (at[1][0] - at[0][0]) - a * (at[2][0] - at[0][0])) / det;
      planes[3 * k]     = of[0][k] - planes[3 * k + 1] * at[0][0] - planes[3 * k + 2] * at[0][1];
   }
   rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
   rdp_upscaler_triangle_vertices(u, xyz, planes, signature, id, RDP_UPSCALER_DEPTH_TEST
         | RDP_UPSCALER_DEPTH_WRITE | RDP_UPSCALER_TEXTURED | RDP_UPSCALER_PERSPECTIVE);
}

/* Where the place @at of the land is on the screen, seen as draw_land does */
static void land_at(const double *at, const double *from, double *out)
{
   const double x = at[0] - from[0], z = at[2] - from[1];
   const double w = -(z * cos(from[2]) + x * sin(from[2]));
   out[0] = (160.0 + 160.0 * (x * cos(from[2]) - z * sin(from[2])) / w) * SCALE;
   out[1] = (60.0 - 160.0 * at[1] / w) * SCALE;
}

/* A landscape the view goes over, by the most of a tile, and turns from: a
 * third of it is one tile over and over, of which the next is where the one
 * before was. All of it went as the view did, as did a piece that is cut
 * anew. What is new above it has no history, and what goes by itself went
 * its own way. And two players go over it, each by a part of the screen, each
 * another way. */
static void test_land(unsigned players)
{
   static const double seen_from[2][2][3] = {
      { { 0.0, 0.0, 0.0 }, { 0.4, -2.2, 0.08 } },
      { { 0.5, 0.0, 0.05 }, { 0.3, -0.4, -0.02 } } };
   double middle[102][3];
   unsigned from[102];
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   unsigned n, i, j, k, count = 0, wrong = 0, seen = 0;
   rdp_upscaler_configure(u, true, 8, false);
   for (n = 0; n < 2; n++)
   {
      double tri[3][3];
      scanout(u, FB, &g);
      count = 0;
      for (j = 0; j < 51 * players; j++)
      {
         /* in another order, seen from elsewhere */
         const double (*views)[3] = seen_from[j / 51];
         const unsigned l         = j % 51;
         const double x0 = -9.0 + 3.0 * ((n ? 23 - l / 2 : l / 2) % 6);
         const double z0 = -4.0 - 3.0 * ((n ? 23 - l / 2 : l / 2) / 6);
         double tile_x   = x0, tile_z = z0;
         uint64_t signature;
         unsigned id;
         i = n ? 23 - l / 2 : l / 2;
         k = l & 1;
         if (l < 48)
         {
            const double far_x = k ? 3.0 : 0.0;
            tri[0][0] = x0 + far_x; tri[0][1] = -2.0;                 tri[0][2] = z0 - far_x;
            tri[1][0] = x0 + 3.0;   tri[1][1] = -2.0 + 0.1 * (i % 3); tri[1][2] = z0;
            tri[2][0] = x0;         tri[2][1] = -2.0;                 tri[2][2] = z0 - 3.0;
            signature = sig(i % 3 ? 200 + i : 300);
            id        = i % 3 ? l + 1 : 101;
            if (n && i % 3)
               id = 2 * i + k + 1;
            /* a half of it */
            if (n && i == 9 && !k)
            {
               tri[2][0] = 1.5;
               tri[2][2] = -8.5;
               id        = 102;
            }
         }
         else
         {
            /* one that is not there before, one that goes to the side, and
             * one that stands */
            const double side = l == 49 && n ? 0.5 : 0.0;
            if (l == 48 && !n)
               continue;
            tile_x    = side;
            tile_z    = -8.0;
            tri[0][0] = -2.0 + 2.0 * (l - 48) + side; tri[0][1] = -1.0; tri[0][2] = -8.0;
            tri[1][0] = tri[0][0] + 1.0;              tri[1][1] = -1.0; tri[1][2] = -8.0;
            tri[2][0] = tri[0][0];                    tri[2][1] = -1.5; tri[2][2] = -9.0;
            signature = sig(400 + l);
            id        = l + 100;
         }
         if (players > 1)
            rdp_upscaler_set_scissor(u, 0.0f, j < 51 ? 0.0f : 120.0f, 320.0f, j < 51 ? 120.0f : 240.0f);
         from[count] = j;
         draw_land(u, (const double (*)[3])tri, views[n], tile_x, tile_z, signature, id);
         for (k = 0; k < 3; k++)
            middle[count][k] = (tri[0][k] + tri[1][k] + tri[2][k]) / 3.0;
         count++;
      }
   }
   scanout(u, FB, &g);
   CHECK(g.num_vertices == 3 * count, "all of the land is there");
   for (i = 0; i < count && g.num_vertices == 3 * count; i++)
   {
      const rdp_upscaler_vertex_t *v = &g.vertices[3 * i];
      const bool fresh = ((unsigned)v->writer_high & 256u) != 0;
      double now[2], was[2], mx = 0.0, my = 0.0;
      const double (*views)[3] = seen_from[from[i] / 51];
      const unsigned l         = from[i] % 51;
      bool right;
      land_at(middle[i], views[1], now);
      if (l == 49)
         middle[i][0] -= 0.5;
      land_at(middle[i], views[0], was);
      if (     now[0] < 0.0 || now[0] > 320.0 * SCALE || now[1] > 240.0 * SCALE
            || was[0] < 0.0 || was[0] > 320.0 * SCALE || was[1] > 240.0 * SCALE)
         continue;
      /* (nor what is off its player's part) */
      if (     players > 1 && (from[i] < 51 ? now[1] > 118.0 * SCALE || was[1] > 118.0 * SCALE
               : now[1] < 122.0 * SCALE || was[1] < 122.0 * SCALE))
         continue;
      seen++;
      if (l == 48)
      {
         CHECK(fresh, "what is new over the land has no history");
         continue;
      }
      right = !fresh && plane_motion_at(v, now[0] + g.jitter_x, now[1] + g.jitter_y, &mx, &my)
         && near(mx, was[0] - now[0], 0.3) && near(my, was[1] - now[1], 0.3);
      if (l == 49)
         CHECK(right, "what goes by itself over it went its own way");
      else
         wrong += !right;
   }
   CHECK(seen > 24 && !wrong, "all of a land went as the view did");
   if (getenv("LAND"))
      printf("land of %u: %u of %u wrong\n", players, wrong, seen);
   rdp_upscaler_free(u);
}

/* Where the last texture came from is what it was when the state loaded was
 * saved; one that is not known leaves it */
static void test_loaded(void)
{
   static const int states[3] = { 0, 0, 0 };
   rdp_upscaler_t *u = rdp_upscaler_new();
   uint32_t loaded   = 7;
   rdp_upscaler_configure(u, true, 8, false);
   rdp_upscaler_state_saved(u, &states[0], 100);
   rdp_upscaler_state_saved(u, &states[1], 200);
   rdp_upscaler_state_loaded(u, &states[1], &loaded);
   CHECK(loaded == 200, "the texture of the state loaded");
   rdp_upscaler_state_loaded(u, &states[0], &loaded);
   CHECK(loaded == 100, "and of one before it");
   loaded = 7;
   rdp_upscaler_state_loaded(u, &states[2], &loaded);
   CHECK(loaded == 7, "none of a state that was not saved here");
   rdp_upscaler_state_saved(u, &states[0], 300);
   rdp_upscaler_state_loaded(u, &states[0], NULL);
   rdp_upscaler_free(u);
}

/* Something of the place (@x, @z) of the land, 0 to 255 */
static unsigned land_light(double x, double z, unsigned which)
{
   const double v = sin(x * 12.9898 + z * 78.233 + which * 37.719) * 43758.5453;
   return (unsigned)((v - floor(v)) * 255.0);
}

/* A landscape that is one tile over and over, and how light falls on it, that
 * goes by under the view by a whole tile in a frame: the next is all but where
 * the one before was. Each piece is found by how it is lit, and one that is
 * cut anew by where that has the view. Given by its vertices, as a plugin that
 * draws has it: its planes say how much of each a pixel is. */
static void test_lit_land(void)
{
   static const double views[2][3] = { { 0.0, 0.0, 0.0 }, { 0.3, -2.9, 0.2 } };
   static const uint32_t shaded[2] = { 0x00000000u, 0x00000107u }, texel[2] = { 0x00000000u, 0x00000047u };
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   double middle[200][3];
   unsigned n, i, k, m, count = 0, wrong = 0, seen = 0;
   rdp_upscaler_configure(u, true, 8, false);
   for (n = 0; n < 2; n++)
   {
      scanout(u, FB, &g);
      count = 0;
      for (i = 0; i < 80; i++)
         for (k = 0; k < 2; k++)
         {
            const unsigned at = n ? 79 - i : i;
            const double x0   = -15.0 + 3.0 * (at % 10), z0 = -4.0 - 3.0 * (at / 10);
            const bool half   = n && at == 25 && !k;
            const double *from = views[n];
            double of[3][3], on[3][2], planes[9], tri[3][2], det;
            rdp_upscaler_texture_t texture;
            uint32_t shade[3];
            float xyz[9], st[6];
            tri[0][0] = x0 + (k ? 3.0 : 0.0); tri[0][1] = z0 - (k ? 3.0 : 0.0);
            tri[1][0] = x0 + 3.0;             tri[1][1] = z0;
            tri[2][0] = x0;                   tri[2][1] = z0 - 3.0;
            if (half)
            {
               tri[2][0] = x0 + 1.5;
               tri[2][1] = z0 - 1.5;
            }
            for (m = 0; m < 3; m++)
            {
               const double y = half && m == 2 ? -2.0 + (land_light(x0 + 3.0, z0, 9) + land_light(x0, z0 - 3.0, 9)) / 2.0 / 400.0
                  : -2.0 + land_light(tri[m][0], tri[m][1], 9) / 400.0;
               const double x = tri[m][0] - from[0], z = tri[m][1] - from[1];
               const double w = -(z * cos(from[2]) + x * sin(from[2]));
               on[m][0] = 160.0 + 160.0 * (x * cos(from[2]) - z * sin(from[2])) / w;
               on[m][1] = 60.0 - 160.0 * y / w;
               xyz[3 * m]     = (float)on[m][0];
               xyz[3 * m + 1] = (float)on[m][1];
               xyz[3 * m + 2] = (float)(1.0 - (1.0 / w - 1.0 / 200.0));
               of[m][0] = m == 1 ? 1.0 / w : 0.0;
               of[m][1] = m == 2 ? 1.0 / w : 0.0;
               of[m][2] = 1.0 / w;
               st[2 * m]     = (float)((tri[m][0] - x0) * 10.0);
               st[2 * m + 1] = (float)((tri[m][1] - z0) * 10.0);
               shade[m] = (land_light(tri[m][0], tri[m][1], 0) << 24) | (land_light(tri[m][0], tri[m][1], 1) << 16)
                  | (land_light(tri[m][0], tri[m][1], 2) << 8) | (unsigned)(w * 4.0);
               middle[count][m] = 0.0;
            }
            for (m = 0; m < 3; m++)
            {
               middle[count][0] += tri[m][0] / 3.0;
               middle[count][2] += tri[m][1] / 3.0;
               middle[count][1] += (half && m == 2
                     ? -2.0 + (land_light(x0 + 3.0, z0, 9) + land_light(x0, z0 - 3.0, 9)) / 2.0 / 400.0
                     : -2.0 + land_light(tri[m][0], tri[m][1], 9) / 400.0) / 3.0;
            }
            det = (on[1][0] - on[0][0]) * (on[2][1] - on[0][1]) - (on[2][0] - on[0][0]) * (on[1][1] - on[0][1]);
            for (m = 0; m < 3; m++)
            {
               const double a = of[1][m] - of[0][m], b = of[2][m] - of[0][m];
               planes[3 * m + 1] = (a * (on[2][1] - on[0][1]) - b * (on[1][1] - on[0][1])) / det;
               planes[3 * m + 2] = (b * (on[1][0] - on[0][0]) - a * (on[2][0] - on[0][0])) / det;
               planes[3 * m]     = of[0][m] - planes[3 * m + 1] * on[0][0] - planes[3 * m + 2] * on[0][1];
            }
            memset(&texture, 0, sizeof(texture));
            texture.st = st;
            rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
            rdp_upscaler_set_colors(u, shaded, false, 0, 0);
            rdp_upscaler_set_shade(u, shade);
            rdp_upscaler_triangle_vertices(u, xyz, planes, sig(700), half ? 9 : 7 + k, RDP_UPSCALER_DEPTH_TEST
                  | RDP_UPSCALER_DEPTH_WRITE | RDP_UPSCALER_TEXTURED | RDP_UPSCALER_PERSPECTIVE);
            rdp_upscaler_set_texture(u, &texture);
            count++;
         }
   }
   scanout(u, FB, &g);
   CHECK(g.num_vertices == 3 * count, "all of the lit land is there");
   for (i = 0; i < count && g.num_vertices == 3 * count; i++)
   {
      const rdp_upscaler_vertex_t *v = &g.vertices[3 * i];
      double now[2], was[2], mx = 0.0, my = 0.0;
      land_at(middle[i], views[1], now);
      land_at(middle[i], views[0], was);
      if (     now[0] < 0.0 || now[0] > 320.0 * SCALE || now[1] > 240.0 * SCALE
            || was[0] < 0.0 || was[0] > 320.0 * SCALE || was[1] > 240.0 * SCALE)
         continue;
      /* (the ones far off are thinner than what tells them apart) */
      if (middle[i][2] < -13.0)
         continue;
      seen++;
      wrong += ((unsigned)v->writer_high & 256u)
         || !plane_motion_at(v, now[0] + g.jitter_x, now[1] + g.jitter_y, &mx, &my)
         || !near(mx, was[0] - now[0], 2.0) || !near(my, was[1] - now[1], 2.0);
   }
   CHECK(seen > 20 && !wrong, "each of a land of one tile is found by its light");
   if (getenv("LAND"))
      printf("lit land: %u of %u wrong\n", wrong, seen);
   rdp_upscaler_free(u);
}

/* The view turned down by 70 pixels at once and went to the side. Where the
 * floor's middle is there was only sky, and it is still known where each of
 * its pixels was: not only where its corners were, which is nowhere near
 * for what is between them. */
static void test_look_down(void)
{
   static const double floor_[3][3] = {
      { 0.0, -50.0, -60.0 }, { 700.0, -50.0, -1200.0 }, { -700.0, -50.0, -1200.0 } };
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   int frame, y, seen = 0;
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   texels = 7;
   for (frame = 0; frame < 2; frame++)
   {
      horizon = frame ? 50.0 : 120.0;
      draw_world(u, floor_, frame * 20.0, 1, sig(44), RDP_UPSCALER_TEXTURED | RDP_UPSCALER_PERSPECTIVE);
      scanout(u, FB, &g);
   }
   for (y = 70; y < 160; y += 15)
   {
      const double px = 150.0 * SCALE + g.jitter_x, py = y * SCALE + g.jitter_y;
      const rdp_upscaler_vertex_t *v = vertex_at(&g, px, py);
      double mx = 0.0, my = 0.0, wx, wy;
      if (!v)
         continue;
      seen++;
      floor_was(150.0, y + 70.0, 20.0, 0.0, &wx, &wy);
      CHECK(plane_motion_at(v, px, py, &mx, &my) && near(mx, (wx - 150.0) * SCALE, 0.1)
            && near(my, 70.0 * SCALE, 0.1), "a floor looked down at is where it was, all of it");
   }
   CHECK(seen > 3, "it is in the pass");
   horizon = 120.0;
   texels  = 0;
   rdp_upscaler_free(u);
}

/* A part of the scene that was drawn first is not any more: what came after
 * it is found again, thirty places from where it was. @kind 0: a floor under
 * the camera, reaching behind it, by the texels of its vertices; 1: a tile
 * the screen cuts, 2: one it does not, as the RDP gets them; 3: where the
 * one there is another wall with its texture, which would have stretched,
 * it stands still */
static void test_scene_part(void)
{
   static const double floor_[3][3] = {
      { -900.0, -50.0, -2.0 }, { 900.0, -50.0, -2.0 }, { 0.0, -50.0, -2000.0 } };
   static const double bit[3][3] = {
      { -10.0, 20.0, -200.0 }, { 10.0, 20.0, -200.0 }, { 0.0, 40.0, -200.0 } };
   static const double cut[6]  = { 0, 60, 100, 70, 10, 160 };
   static const double slid[6] = { 0, 62, 75, 70, 0, 150 };
   static const double in[6]   = { 60, 60, 160, 70, 70, 160 };
   static const double in2[6]  = { 35, 60, 135, 70, 45, 160 };
   const unsigned tex = RDP_UPSCALER_TEXTURED | RDP_UPSCALER_PERSPECTIVE;
   int kind, frame, i;
   for (kind = 0; kind < 4; kind++)
   {
      rdp_upscaler_t *u = rdp_upscaler_new();
      rdp_upscaler_geometry_t g;
      const rdp_upscaler_vertex_t *v;
      double mx = 0.0, my = 0.0, px, py;
      bool moves;
      rdp_upscaler_configure(u, true, 8, false);
      scanout(u, FB, &g);
      for (frame = 0; frame < 2; frame++)
      {
         rdp_upscaler_triangle_t t;
         const double *c = kind == 2 ? (frame ? in2 : in) : (frame ? slid : cut);
         for (i = 0; i < 30 && !frame; i++)
         {
            if (kind == 0)
            {
               texels = 100 + (uint32_t)i;
               draw_world(u, bit, (double)i, 1, sig(90), 0);
            }
            else
            {
               rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
               make_triangle(&t, 200 + i, 20, 195 + i, 24 + i % 3, 210 + i, 30);
               set_planes(&t, 500.0 + 40.0 * i, 0.0, 0);
               rdp_upscaler_triangle(u, &t, sig(90), tex, 0, SCALE);
            }
         }
         if (kind == 0)
         {
            texels = 7;
            draw_world(u, floor_, frame * 4.0, 1, sig(90), RDP_UPSCALER_NEAR_CUT);
            texels = 0;
         }
         else
         {
            rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
            make_triangle(&t, c[0], c[1], c[2], c[3], c[4], c[5]);
            set_planes(&t, frame * -25.0, 0.0, 0);
            if (kind == 3 && frame)
            {
               /* half as many texels a pixel, those of the middle the same */
               t.attr_dx[4] /= 2;
               t.attr[4]    += t.attr_dx[4] * 25;
            }
            rdp_upscaler_triangle(u, &t, sig(90), tex, 0, SCALE);
         }
         scanout(u, FB, &g);
      }
      px    = (kind == 0 ? 160.0 : kind == 2 ? 70.0 : 25.0) * SCALE + g.jitter_x;
      py    = (kind == 0 ? 200.0 : 90.0) * SCALE + g.jitter_y;
      v     = vertex_at(&g, px, py);
      moves = v && plane_motion_at(v, px, py, &mx, &my);
      if (v && !moves)
      {
         mx = v->motion_x;
         my = v->motion_y;
      }
      if (kind == 0)
      {
         double wx, wy;
         floor_was(160.0, 200.0, 4.0, 0.0, &wx, &wy);
         CHECK(moves && near(mx, (wx - 160.0) * SCALE, 0.1) && near(my, 0.0, 0.1),
               "a floor that reaches behind the eye is found again by its texels, wherever it is drawn");
      }
      else if (kind < 3)
         CHECK(v && near(mx, 25.0 * SCALE, 0.1) && near(my, 0.0, 0.1),
               kind == 1 ? "a tile the screen cuts is found again without what was drawn before it"
               : "and so is one it does not cut");
      else
         CHECK(v && fabs(mx) < 1.0, "a surface that would have stretched is another");
      rdp_upscaler_free(u);
   }
}

/* What the screen cuts and whose texels are an eighth of a pixel on: the
 * RSP's rounding where the view stands still, a move where it pans */
static void test_slow_cut(void)
{
   const unsigned zbuf = RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE;
   const unsigned tex  = RDP_UPSCALER_TEXTURED | RDP_UPSCALER_PERSPECTIVE;
   int pans, frame;
   for (pans = 0; pans < 2; pans++)
   {
      rdp_upscaler_t *u = rdp_upscaler_new();
      rdp_upscaler_geometry_t g;
      const rdp_upscaler_vertex_t *v;
      double mx = 0.0, my = 0.0;
      bool moves;
      rdp_upscaler_configure(u, true, 8, false);
      scanout(u, FB, &g);
      for (frame = 0; frame < 3; frame++)
      {
         rdp_upscaler_triangle_t t;
         rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
         make_triangle(&t, 200 + pans * frame, 50, 160 + pans * frame, 100, 250 + pans * frame, 150);
         rdp_upscaler_triangle(u, &t, sig(1), zbuf, 0, SCALE);
         make_triangle(&t, 0, 60, 100, 70, 10, 160 + frame);
         set_planes(&t, frame * 0.125, 0.0, 0);
         rdp_upscaler_triangle(u, &t, sig(2), tex, 0, SCALE);
         scanout(u, FB, &g);
      }
      v     = vertex_at(&g, 30.0 * SCALE, 90.0 * SCALE);
      moves = v && plane_motion_at(v, 30.0 * SCALE, 90.0 * SCALE, &mx, &my);
      if (pans)
         CHECK(moves && near(mx, -0.125 * SCALE, 0.02) && near(my, 0.0, 0.02), "a slow pan is one at the screen's edge");
      else
         CHECK(v && !moves && v->motion_x == 0.0f && v->motion_y == 0.0f, "what is rounded stands still");
      rdp_upscaler_free(u);
   }
}

/* The same where the view stands still, on and on: what goes to and fro does
 * not move, and what creeps the same way is given all it moved by, if not in
 * every frame, or its history is left behind */
static void test_creep(bool to_and_fro)
{
   const unsigned zbuf = RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE;
   const unsigned tex  = RDP_UPSCALER_TEXTURED | RDP_UPSCALER_PERSPECTIVE;
   rdp_upscaler_t *u   = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   double went = 0.0;
   int frame;
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 24; frame++)
   {
      rdp_upscaler_triangle_t t;
      const rdp_upscaler_vertex_t *v;
      const double at = (to_and_fro ? frame & 1 : frame) * 0.1;
      double mx = 0.0, my = 0.0;
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      make_triangle(&t, 200, 50, 160, 100, 250, 150);
      rdp_upscaler_triangle(u, &t, sig(1), zbuf, 0, SCALE);
      make_triangle(&t, 0, 60, 100, 70, 10, 160 + (frame & 1));
      set_planes(&t, at, 0.0, 0);
      rdp_upscaler_triangle(u, &t, sig(2), tex, 0, SCALE);
      scanout(u, FB, &g);
      v = vertex_at(&g, 30.0 * SCALE, 90.0 * SCALE);
      CHECK(v != NULL, "it is in the pass");
      if (!v || !frame)
         continue;
      if (!plane_motion_at(v, 30.0 * SCALE, 90.0 * SCALE, &mx, &my))
         mx = v->motion_x;
      went -= mx / SCALE;
      CHECK(fabs(went - (to_and_fro ? 0.0 : at)) < 0.25, "never as much as a quarter of a pixel behind");
      if (to_and_fro)
         CHECK(mx == 0.0, "to and fro is to stand still");
   }
   rdp_upscaler_free(u);
}

/* A wall that goes into the distance, all of it on the screen, seen from a
 * step to the side: its middle went where perspective has it go, not half
 * way between its corners, and running water on it is not a move */
static void test_wall(void)
{
   /* x, y, distance, for a screen 160 pixels off */
   static const double wall[3][3] = {
      { -60.0, -40.0, 100.0 }, { -20.0, 60.0, 400.0 }, { -20.0, -50.0, 400.0 } };
   const unsigned tex = RDP_UPSCALER_TEXTURED | RDP_UPSCALER_PERSPECTIVE;
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   const rdp_upscaler_vertex_t *v;
   double mx = 0.0, my = 0.0, px, py, linear;
   double at[2][2];
   int frame;

   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 2; frame++)
   {
      rdp_upscaler_triangle_t t;
      const double eye = frame * 10.0;
      double c[6], w[3], p[3], det, line, x0, kh;
      double middle[3];
      int i;
      for (i = 0; i < 3; i++)
      {
         w[i]         = 1.0 / wall[i][2];
         c[i * 2]     = 160.0 + 160.0 * (wall[i][0] - eye) * w[i];
         c[i * 2 + 1] = 120.0 + 160.0 * wall[i][1] * w[i];
         middle[i]    = (wall[0][i] + wall[1][i] + wall[2][i]) / 3.0;
      }
      at[frame][0] = 160.0 + 160.0 * (middle[0] - eye) / middle[2];
      at[frame][1] = 120.0 + 160.0 * middle[1] / middle[2];
      make_triangle(&t, c[0], c[1], c[2], c[3], c[4], c[5]);
      /* texels that run, and the w of the wall */
      set_planes(&t, frame * 37.0, frame * 21.0, 0);
      det  = (c[2] - c[0]) * (c[5] - c[1]) - (c[4] - c[0]) * (c[3] - c[1]);
      p[1] = ((w[1] - w[0]) * (c[5] - c[1]) - (w[2] - w[0]) * (c[3] - c[1])) / det;
      p[2] = ((w[2] - w[0]) * (c[2] - c[0]) - (w[1] - w[0]) * (c[4] - c[0])) / det;
      p[0] = w[0] - p[1] * c[0] - p[2] * c[1];
      line = floor(t.yh / 4.0);
      x0   = (t.xh + (line * 4.0 - (t.yh & ~3)) * t.dxhdy) / 32768.0;
      kh   = t.dxhdy * 4.0 / 32768.0;
      /* (the RSP scales them as it likes, a triangle) */
      t.attr[6]    = (int32_t)((p[0] + p[1] * x0 + p[2] * line) * (frame ? 1.5e11 : 9e10));
      t.attr_dx[6] = (int32_t)(p[1] * (frame ? 1.5e11 : 9e10));
      t.attr_de[6] = (int32_t)((p[2] + p[1] * kh) * (frame ? 1.5e11 : 9e10));
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      rdp_upscaler_triangle(u, &t, sig(95), tex, 0, SCALE);
      scanout(u, FB, &g);
   }
   px = at[1][0] * SCALE + g.jitter_x;
   py = at[1][1] * SCALE + g.jitter_y;
   v  = vertex_at(&g, px, py);
   CHECK(v && plane_motion_at(v, px, py, &mx, &my)
         && near(mx, (at[0][0] - at[1][0]) * SCALE, 0.15) && near(my, 0.0, 0.15),
         "the middle of a wall went where perspective has it go");
   linear = v ? v->motion_x : 0.0;
   CHECK(fabs(linear - mx) > 1.0, "which is not half way between its corners");
   rdp_upscaler_free(u);
}

/* A rectangle showing the same thing elsewhere slid there; its depth is the
 * nearest where it was laid over the scene, and it has a writer's name */
static void test_rectangles(void)
{
   const unsigned zbuf = RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE;
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   rdp_upscaler_triangle_t t;
   double mx, my, z;
   int frame;

   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 2; frame++)
   {
      float x = (float)frame * 12.0f;
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      /* a background, the scene, then what is over it: two alike next to
       * each other, one that slid, one that grew, one without a name */
      rdp_upscaler_rectangle_corners(u, 0.0f, 0.0f, 320.0f, 240.0f, sig(50));
      rdp_upscaler_set_writer(u, 1);
      make_triangle(&t, 100, 50, 60, 100, 150, 150);
      rdp_upscaler_triangle(u, &t, sig(1), zbuf, 0, SCALE);
      rdp_upscaler_set_writer(u, 2);
      rdp_upscaler_rectangle_corners(u, 20.0f + x, 180.0f, 36.0f + x, 196.0f, sig(51));
      rdp_upscaler_rectangle_corners(u, 60.0f + x, 180.0f, 76.0f + x, 196.0f, sig(51));
      rdp_upscaler_rectangle_corners(u, 200.0f, 180.0f, 220.0f + x, 196.0f, sig(52 + (uint32_t)frame));
      rdp_upscaler_set_writer(u, 3);
      rdp_upscaler_rectangle_corners(u, 260.0f + x, 180.0f, 276.0f + x, 196.0f, sig(60));
      scanout(u, FB, &g);
   }
   CHECK(motion_at(&g, 40.0 * SCALE, 188.0 * SCALE, &mx, &my, &z)
         && near(mx, -12.0 * SCALE, 1e-3) && near(my, 0.0, 1e-3), "a rectangle slides with what it shows");
   CHECK(motion_at(&g, 80.0 * SCALE, 188.0 * SCALE, &mx, &my, &z)
         && near(mx, -12.0 * SCALE, 1e-3), "and so does the one like it");
   CHECK(motion_at(&g, 210.0 * SCALE, 188.0 * SCALE, &mx, &my, &z) && mx == 0.0 && my == 0.0,
         "one that shows something else stands still");
   CHECK(motion_at(&g, 10.0 * SCALE, 10.0 * SCALE, &mx, &my, &z) && mx == 0.0 && my == 0.0,
         "the background stands still");
   CHECK(g.num_draws == 4 && g.draws[0].flags == 0 && g.draws[1].flags == zbuf
         && g.draws[2].flags == (RDP_UPSCALER_DEPTH_WRITE | RDP_UPSCALER_CUT_OUT) && g.draws[2].count == 18,
         "those drawn over the scene are in front of it, the background is not");
   CHECK(g.num_draws == 4 && g.draws[3].flags == 0 && g.draws[3].count == 6,
         "nor is one whose pixels are not known");
   rdp_upscaler_free(u);
}

/* A score of 16"93 that comes to be 16"96: the new six is not the other,
 * which is where it was. And what is seen has a depth: its own, where the
 * game tested it and did not write it; the nearest, where it was drawn over
 * the scene untested */
static void test_overlay(void)
{
   const unsigned zbuf = RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE;
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   rdp_upscaler_triangle_t t;
   double mx, my, z;
   int frame;

   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 2; frame++)
   {
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      /* a backdrop, the scene, a glow, and a map that is triangles */
      make_triangle(&t, 200, 50, 160, 100, 250, 150);
      rdp_upscaler_triangle(u, &t, sig(4), 0, 0, SCALE);
      rdp_upscaler_set_writer(u, 1);
      make_triangle(&t, 100, 50, 60, 100, 150, 150);
      rdp_upscaler_triangle(u, &t, sig(1), zbuf | RDP_UPSCALER_DEPTH_CONSTANT, 0x60000000, SCALE);
      rdp_upscaler_set_writer(u, 2);
      make_triangle(&t, 100, 150, 60, 170, 150, 220);
      rdp_upscaler_triangle(u, &t, sig(2), RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_TRANSLUCENT
            | RDP_UPSCALER_DEPTH_CONSTANT, 0x40000000, SCALE);
      rdp_upscaler_set_writer(u, 3);
      make_triangle(&t, 300, 150, 260, 170, 310, 220);
      rdp_upscaler_triangle(u, &t, sig(3), RDP_UPSCALER_DEPTH_CONSTANT, 0x40000000, SCALE);
      rdp_upscaler_set_writer(u, 4);
      rdp_upscaler_rectangle_corners(u, 20.0f, 10.0f, 28.0f, 26.0f, sig(66));
      rdp_upscaler_rectangle_corners(u, 50.0f, 10.0f, 58.0f, 26.0f, sig(frame ? 66 : 63));
      rdp_upscaler_set_writer(u, 5);
      scanout(u, FB, &g);
   }
   CHECK(motion_at(&g, 54.0 * SCALE, 18.0 * SCALE, &mx, &my, &z) && mx == 0.0 && my == 0.0,
         "a digit is not one that is still elsewhere");
   CHECK(g.num_draws == 4 && g.draws[0].flags == 0, "the backdrop is not in front");
   CHECK(g.num_draws == 4 && g.draws[1].flags == zbuf, "the scene has its depth");
   CHECK(g.num_draws == 4 && g.draws[2].flags == (zbuf | RDP_UPSCALER_TRANSLUCENT | RDP_UPSCALER_BLENDED
            | RDP_UPSCALER_CUT_OUT),
         "a glow has its own where it is what is seen");
   CHECK(motion_at(&g, 100.0 * SCALE, 175.0 * SCALE, &mx, &my, &z) && near(z, 0.5, 0.01), "as it was given");
   CHECK(motion_at(&g, 290.0 * SCALE, 175.0 * SCALE, &mx, &my, &z) && z == 0.0,
         "a map drawn over the scene is in front of it");
   CHECK(g.num_draws == 4 && g.draws[3].flags == (RDP_UPSCALER_DEPTH_WRITE | RDP_UPSCALER_CUT_OUT)
         && (as_outlines ? g.draws[3].count >= 15 : g.draws[3].count == 24), "with the score");
   {
      unsigned d, i, wrong = 0;
      for (d = 0; d < g.num_draws && !as_outlines; d++)
         for (i = 0; i < g.draws[d].count; i++)
            wrong += (g.vertices[g.draws[d].first + i].writer_high >= 512.0f) != (d == 3);
      CHECK(!wrong, "the map and the score alone are told to be in front");
   }
   rdp_upscaler_free(u);
}

/* The writer and what it is told of at a pixel, the last drawn there */
static float written_at(const rdp_upscaler_geometry_t *g, float x, float y)
{
   unsigned i;
   float high = -1.0f;
   for (i = 0; i + 6 <= g->num_vertices; i += 6)
   {
      const rdp_upscaler_vertex_t *v = &g->vertices[i];
      if (x > v[0].x && x < v[4].x && y > v[0].y && y < v[4].y)
         high = v[0].writer_high;
   }
   return high;
}

/* A map of 100 by 60 over the scene and a mark on it: @away: 0 it stays, 1
 * it is gone, 2 it went on by 20, 3 the map slides by 10 as it goes, 4 it was
 * under the map */
static void test_mark(int away)
{
   const unsigned zbuf = RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE;
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   int frame;
   unsigned i;

   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 3; frame++)
   {
      const float slid = frame && away == 3 ? 10.0f : 0.0f;
      rdp_upscaler_triangle_t t;
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      make_triangle(&t, 100, 50, 60, 100, 150, 150);
      rdp_upscaler_triangle(u, &t, sig(1), zbuf | RDP_UPSCALER_DEPTH_CONSTANT, 0x60000000, SCALE);
      rdp_upscaler_set_writer(u, 1);
      for (i = 0; i < 2; i++)
      {
         if ((i == 0) != (away == 4))
         {
            rdp_upscaler_rectangle_corners(u, 200.0f + slid, 100.0f, 300.0f + slid, 160.0f, sig(70));
            rdp_upscaler_set_writer(u, 2);
         }
         else if (!frame || away == 0 || away == 2)
         {
            const float x = frame && away == 2 ? 260.0f : 240.0f;
            rdp_upscaler_rectangle_corners(u, x, 120.0f, x + 3.0f, 123.0f, sig(71));
            rdp_upscaler_set_writer(u, 3);
         }
      }
      scanout(u, FB, &g);
      if (frame && !as_outlines)
      {
         const bool bare = frame == 1 && away >= 1 && away <= 3;
         CHECK(written_at(&g, (241.5f + slid) * SCALE, 121.5f * SCALE) == (bare ? 768.0f : 512.0f),
               "what a mark was on has no history there, for a frame");
         CHECK(written_at(&g, (237.0f + slid) * SCALE, 121.5f * SCALE) == 512.0f
               && written_at(&g, (246.0f + slid) * SCALE, 121.5f * SCALE) == 512.0f
               && written_at(&g, (241.5f + slid) * SCALE, 117.0f * SCALE) == 512.0f, "and all about it has");
      }
      CHECK(frame == 0 || as_outlines || g.num_draws == 2, "as part of the same draw");
   }
   rdp_upscaler_free(u);
}

/* Off and on again, with a mark of before that is not there after it */
static void test_mark_forgotten(void)
{
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   int frame;
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 4; frame++)
   {
      rdp_upscaler_triangle_t t;
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      make_triangle(&t, 100, 50, 60, 100, 150, 150);
      rdp_upscaler_triangle(u, &t, sig(1), RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE, 0, SCALE);
      rdp_upscaler_set_writer(u, 1);
      rdp_upscaler_rectangle_corners(u, 200.0f, 100.0f, 300.0f, 160.0f, sig(70));
      rdp_upscaler_set_writer(u, 2);
      if (frame < 2)
      {
         rdp_upscaler_rectangle_corners(u, 240.0f, 120.0f, 243.0f, 123.0f, sig(71));
         rdp_upscaler_set_writer(u, 3);
      }
      scanout(u, FB, &g);
      if (frame == 1)
      {
         rdp_upscaler_configure(u, false, 1, false);
         rdp_upscaler_configure(u, true, 8, false);
         scanout(u, FB, &g);
      }
   }
   CHECK(as_outlines || written_at(&g, 241.5f * SCALE, 121.5f * SCALE) == 512.0f, "what was before it was off is forgotten");
   rdp_upscaler_free(u);
}

/* A strip of triangles, uneven as a mesh's are, further on than they are
 * large. @kind 0: by their vertices, all told of; 1: as the RDP gets them,
 * and those that came to face away are not among them */
static void test_mesh(void)
{
   enum { COUNT = 40 };
   int kind, frame, i;
   for (kind = 0; kind < 2; kind++)
   {
      rdp_upscaler_t *u = rdp_upscaler_new();
      rdp_upscaler_geometry_t g;
      int wrong = 0, seen = 0;
      rdp_upscaler_configure(u, true, 8, false);
      scanout(u, FB, &g);
      for (frame = 0; frame < 2; frame++)
      {
         double dx = frame * 11.0, dy = frame * 5.0;
         rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
         for (i = 0; i < COUNT; i++)
         {
            double x  = 20.0 + (i % 20) * 9.0 + dx, y = 40.0 + (i / 20) * 9.0 + dy;
            double ax = x + ((i * 7) % 5) * 0.5, bx = x - 4.0 - ((i * 3) % 4) * 0.5;
            double cx = x + 5.0 + ((i * 5) % 7) * 0.5;
            double ym = y + 3.0 + ((i * 11) % 3), yl = y + 7.0 + ((i * 13) % 4) * 0.5;
            if (kind)
            {
               rdp_upscaler_triangle_t t;
               /* (more of them than are looked through at once) */
               if (frame && i % 3 == 0)
                  continue;
               make_triangle(&t, ax, y, bx, ym, cx, yl);
               rdp_upscaler_triangle(u, &t, sig(70), 0, 0, SCALE);
            }
            else
            {
               float xyz[9];
               memset(xyz, 0, sizeof(xyz));
               xyz[0] = (float)ax; xyz[1] = (float)y;
               xyz[3] = (float)bx; xyz[4] = (float)ym;
               xyz[6] = (float)cx; xyz[7] = (float)yl;
               if (frame && i % 3 == 0)
                  rdp_upscaler_triangle_culled(u, NULL, sig(70), 0);
               else
                  rdp_upscaler_triangle_vertices(u, xyz, NULL, sig(70), 0, 0);
            }
         }
         scanout(u, FB, &g);
      }
      for (i = 0; i < (int)g.num_vertices; i++, seen++)
         if (     !near(g.vertices[i].motion_x, -11.0 * SCALE, 0.6)
               || !near(g.vertices[i].motion_y, -5.0 * SCALE, 0.6))
            wrong++;
      CHECK(seen > 50, "the mesh is drawn");
      if (wrong)
         printf("%d of %d vertices went elsewhere\n", wrong, seen);
      CHECK(!wrong, kind ? "a mesh turning is found again as the RDP gets it"
            : "a mesh turning is found again by its vertices");
      rdp_upscaler_free(u);
   }
}

/* By its vertices, a pan of a tenth of a native pixel is one */
static void test_slow(void)
{
   static const double wall[3][3] = {
      { -40.0, -20.0, -200.0 }, { 40.0, -20.0, -200.0 }, { 0.0, 40.0, -200.0 } };
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   double mx, my;
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   draw_world(u, wall, 0.0, 1, sig(42), 0);
   scanout(u, FB, &g);
   /* 160 / 200 of a native pixel a unit */
   draw_world(u, wall, 0.125, 1, sig(42), 0);
   scanout(u, FB, &g);
   CHECK(g.num_vertices == 3 && plane_motion_at(&g.vertices[0], 160.0 * SCALE, 120.0 * SCALE, &mx, &my)
         && near(mx, 0.1 * SCALE, 0.01) && near(my, 0.0, 0.01), "a slow pan is not standing still");
   rdp_upscaler_free(u);
}

/* A belt that goes 5 pixels right a frame, a texel of it 2 pixels, whose
 * picture slides on it: by 4 texels at each corner, or by where it starts;
 * not by a whole period, nor where its corners do not agree. Another picture
 * mixed with it goes along with its coordinates, and as it starts elsewhere
 * too; where that starts 4 texels the other way neither is followed, and what
 * they are together is another picture than it was, or some of one where they
 * went a 16th of that. */
static void test_belt(void)
{
   enum { BELT_CORNERS = 0, BELT_START, BELT_PERIOD, BELT_UNEVEN, BELT_MIXED, BELT_MIXED_START,
      BELT_APART, BELT_APART_SLOW, BELT_CASES };
   static const char *const what[BELT_CASES] = {
      "a belt's picture slides by its coordinates", "a belt's picture slides by where it starts",
      "a whole period is no slide", "a picture that stretches does not slide",
      "two pictures slide by their coordinates", "two pictures slide as one",
      "of two pictures that slide apart neither is followed", "nor slowly" };
   int c, frame;
   for (c = 0; c < BELT_CASES; c++)
   {
      rdp_upscaler_t *u = rdp_upscaler_new();
      rdp_upscaler_geometry_t g;
      double mx = 0.0, my = 0.0, z;
      const bool slides = c == BELT_CORNERS || c == BELT_START || c == BELT_MIXED || c == BELT_MIXED_START;
      rdp_upscaler_configure(u, true, 8, false);
      scanout(u, FB, &g);
      for (frame = 0; frame < 2; frame++)
      {
         const float x = 100.0f + 5.0f * (float)frame;
         const float off = (c == BELT_APART_SLOW ? 1.0f / 16.0f : 4.0f) * (float)frame;
         float xyz[9]  = { 0.0f, 60.0f, 1.0f, 0.0f, 60.0f, 1.0f, 0.0f, 120.0f, 1.0f };
         float st[6]   = { 0.0f, 0.0f, 40.0f, 0.0f, 0.0f, 30.0f };
         double planes[9] = { 0.0, 1.0 / 80.0, 0.0, -1.0, 0.0, 1.0 / 60.0, 1.0, 0.0, 0.0 };
         rdp_upscaler_texture_t texture;
         memset(&texture, 0, sizeof(texture));
         texture.period[0] = texture.period[1] = 32.0;
         texture.st        = st;
         texture.mixed     = c >= BELT_MIXED;
         texture.other_period[0] = texture.other_period[1] = 16.0;
         xyz[0]    = xyz[6] = x;
         xyz[3]    = x + 80.0f;
         planes[0] = -x / 80.0;
         if (c == BELT_CORNERS || c == BELT_MIXED)
            st[0] += off, st[2] += off, st[4] += off;
         else if (c == BELT_START)
            texture.start[0] = -off;
         else if (c > BELT_MIXED)
         {
            /* (12 further on is 4 back, over 16) */
            texture.start[0]       = -off;
            texture.other_start[0] = c == BELT_MIXED_START ? 16.0 - off : off;
         }
         else if (c == BELT_PERIOD)
            st[0] += 8.0f * off, st[2] += 8.0f * off, st[4] += 8.0f * off;
         else
            st[2] += off;
         rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
         rdp_upscaler_triangle_vertices(u, xyz, planes, sig(81), (uint32_t)frame + 1,
               RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE | RDP_UPSCALER_TEXTURED);
         rdp_upscaler_set_texture(u, &texture);
         rdp_upscaler_set_writer(u, 1);
         scanout(u, FB, &g);
      }
      /* (as planes, or, without, by its corners) */
      CHECK(g.num_vertices == 3
            && (plane_motion_at(&g.vertices[0], 120.0 * SCALE, 75.0 * SCALE, &mx, &my)
               || (!slides && motion_at(&g, 120.0 * SCALE, 75.0 * SCALE, &mx, &my, &z)))
            && near(mx, (slides ? 3.0 : -5.0) * SCALE, 0.01) && near(my, 0.0, 0.01), what[c]);
      if (g.num_vertices == 3)
      {
         const unsigned level = (unsigned)g.vertices[0].writer_high >> RDP_UPSCALER_FADE_SHIFT;
         CHECK(c == BELT_APART ? level == RDP_UPSCALER_FADE_LEVELS : c == BELT_APART_SLOW
               ? level > 0 && level < RDP_UPSCALER_FADE_LEVELS : level == 0, "two that slide apart are another picture");
      }
      rdp_upscaler_free(u);
   }
}

/* Two triangles side by side that stay, whose picture starts 4 texels on:
 * water, where those are as large on both; or what shines on two sides of a
 * thing, three times as large on one as on the other. That goes no way that
 * both do, and they stay where they are. */
static void test_shine(bool shines)
{
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   unsigned side;
   int frame;
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 2; frame++)
   {
      for (side = 0; side < 2; side++)
      {
         const float x        = 60.0f + 100.0f * (float)side;
         const float wide     = shines && side ? 120.0f : 40.0f;
         const float xyz[9]   = { x, 60.0f, 1.0f, x + 80.0f, 60.0f, 1.0f, x, 120.0f, 1.0f };
         const float st[6]    = { 0.0f, 0.0f, wide, 0.0f, 0.0f, 30.0f };
         double planes[9]     = { 0.0, 1.0 / 80.0, 0.0, -1.0, 0.0, 1.0 / 60.0, 1.0, 0.0, 0.0 };
         rdp_upscaler_texture_t texture;
         memset(&texture, 0, sizeof(texture));
         texture.st        = st;
         texture.start[0]  = -4.0 * frame;
         planes[0]         = -x / 80.0;
         rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
         rdp_upscaler_triangle_vertices(u, xyz, planes, sig(82), side + 1,
               RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE | RDP_UPSCALER_TEXTURED);
         rdp_upscaler_set_texture(u, &texture);
      }
      scanout(u, FB, &g);
   }
   for (side = 0; side < 2; side++)
   {
      const double px = (80.0 + 100.0 * side) * SCALE, py = 75.0 * SCALE;
      const rdp_upscaler_vertex_t *v = vertex_at(&g, px, py);
      double mx = 0.0, my = 0.0;
      if (v && !plane_motion_at(v, px, py, &mx, &my))
         mx = v->motion_x;
      CHECK(v && near(fabs(mx), shines ? 0.0 : 8.0 * SCALE, 0.01) && near(my, 0.0, 0.01),
            shines ? "what shines does not take the thing along" : "water on two triangles slides on both");
   }
   rdp_upscaler_free(u);
}

/* A sky in perspective over the screen, on corners that stay (as the RDP
 * gets it, or @given: by its vertices), its picture starting 3 texels less
 * on each frame, over the 32 it repeats after. A texel is 4 pixels at the
 * top of the screen. */
static void test_sky(bool given)
{
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   double mx, my;
   int frame;
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 3; frame++)
   {
      rdp_upscaler_texture_t texture;
      static const float st[6] = { 0.0f, 0.0f, 160.0f, 0.0f, 0.0f, 120.0f };
      memset(&texture, 0, sizeof(texture));
      texture.start[0]  = (double)((38 - frame * 3) % 32);
      texture.period[0] = texture.period[1] = 32.0;
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      if (given)
      {
         /* w is 1 at the top corners and 2 at the lower: half as large */
         static const float xyz[9] = { 0.0f, 0.0f, 1.0f, 640.0f, 0.0f, 1.0f, 0.0f, 480.0f, 1.0f };
         static const double planes[9] = {
            0.0, 1.0 / 640.0, 0.0, 0.0, 0.0, 0.5 / 480.0, 1.0, 0.0, -0.5 / 480.0 };
         texture.st = st;
         rdp_upscaler_triangle_vertices(u, xyz, planes, sig(80), (uint32_t)frame + 1, 0);
      }
      else
      {
         rdp_upscaler_triangle_t t;
         make_triangle(&t, 0, 0, 640, 0, 0, 480);
         t.xm         = 640 * 32768;
         t.attr[4]    = 0;
         t.attr_dx[4] = 1 << 14;
         t.attr[6]    = 1 << 16;
         t.attr_de[6] = -(1 << 16) / 960;
         t.attr_de[5] = 1 << 14;
         rdp_upscaler_triangle(u, &t, sig(80), RDP_UPSCALER_TEXTURED | RDP_UPSCALER_PERSPECTIVE, 0, SCALE);
      }
      rdp_upscaler_set_texture(u, &texture);
      rdp_upscaler_set_writer(u, 0);
      scanout(u, FB, &g);
   }
   CHECK(g.num_vertices && plane_motion_at(&g.vertices[0], 160.0 * SCALE, 1.0 * SCALE, &mx, &my)
         && near(mx, 12.0 * SCALE, 0.1) && near(my, 0.0, 0.1), given
         ? "a sky slides within its corners, by its vertices" : "a sky slides within its corners");
   rdp_upscaler_free(u);
}

/* Another scene, of whose 40 triangles only @stay were in the frame before */
static void test_scene(int stay)
{
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   int frame, i;
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 4; frame++)
   {
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      for (i = 0; i < 40; i++)
      {
         rdp_upscaler_triangle_t t;
         make_triangle(&t, 20 + i * 5, 20 + frame, 15 + i * 5, 40 + frame, 25 + i * 5, 60 + frame);
         rdp_upscaler_triangle(u, &t, sig(90 + (i < stay ? 0u : (uint32_t)(frame / 2))), 0, 0, SCALE);
      }
      scanout(u, FB, &g);
      if (frame)
         CHECK(g.reset == (frame == 2 && stay < 10), "a cut to another scene is told, and nothing else is one");
   }
   rdp_upscaler_free(u);
}

/* A sprite with a picture the frame before had not, to the right of where
 * one of its kind was: that one, where it is as large; and where it is not,
 * or its kind is not known, new. A wall that stays is neither. */
static void test_new_picture(bool rect, bool known, bool other_size, bool digit)
{
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   unsigned i, sprite = 0;
   int frame;
   /* (no further than half of it) */
   const int by     = digit ? 3 : 7;
   const bool found = known && !other_size;
   /* (a rectangle that is not small is a sprite in its next pose) */
   const bool fresh = !found || !rect || digit;
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 2; frame++)
   {
      const int x = 100 + frame * by, wide = frame && other_size ? 60 : digit ? 8 : 24;
      rdp_upscaler_triangle_t t;
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      rdp_upscaler_set_kind(u, 5);
      make_triangle(&t, 20, 20, 15, 40, 25, 60);
      rdp_upscaler_triangle(u, &t, sig(100), RDP_UPSCALER_TEXTURED, 0, SCALE);
      rdp_upscaler_set_writer(u, 0x20001u);
      rdp_upscaler_set_kind(u, known ? 5 : 0);
      if (rect)
      {
         float window[4];
         window[0] = window[1] = 0.0f;
         window[2] = (float)wide;
         window[3] = 32.0f;
         rdp_upscaler_rectangle_image(u, (float)x, 80.0f, (float)(x + wide), 112.0f,
               sig(110 + (uint32_t)frame), sig(120 + (uint32_t)frame), window);
      }
      else
      {
         make_triangle(&t, x, 80, x, 112, x + (frame && other_size ? 200 : wide), 112);
         rdp_upscaler_triangle(u, &t, sig(110 + (uint32_t)frame), RDP_UPSCALER_TEXTURED, 0, SCALE);
      }
      rdp_upscaler_set_writer(u, 0x20002u);
      scanout(u, FB, &g);
   }
   for (i = 0; i < g.num_vertices; i++)
   {
      if (g.vertices[i].writer_low == 1.0f)
         CHECK(g.vertices[i].writer_high == 2.0f, "what was there is not new");
      else
      {
         sprite++;
         CHECK(g.vertices[i].writer_high == (fresh ? 258.0f : 2.0f), fresh
               ? "another picture is new" : "a sprite's next pose is much as the one before");
         CHECK(near(g.vertices[i].motion_x, found ? -(double)by * SCALE : 0.0, 0.01)
               && near(g.vertices[i].motion_y, 0.0, 0.01), "and went from where that was");
      }
   }
   CHECK(sprite >= 6, "it is in the pass");
   rdp_upscaler_free(u);
}

/* Sparks that fall, each with the next of four pictures in every frame,
 * which another one showed: each was where it was itself, also after the
 * first of them has gone out */
static void test_crowd(void)
{
   static const int at[10][2] = {
      { 40, 40 }, { 150, 60 }, { 90, 120 }, { 220, 50 }, { 60, 180 },
      { 180, 150 }, { 130, 30 }, { 250, 130 }, { 100, 70 }, { 200, 190 } };
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   unsigned i, seen = 0;
   int frame;
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 4; frame++)
   {
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      rdp_upscaler_set_kind(u, 5);
      for (i = frame == 3 ? 1 : 0; i < 10; i++)
      {
         const int x = at[i][0], y = at[i][1] + 3 * frame;
         rdp_upscaler_triangle_t t;
         make_triangle(&t, x, y, x, y + 16, x + 16, y + 16);
         rdp_upscaler_triangle(u, &t, sig(300 + (i * 3 + (unsigned)frame) % 4),
               RDP_UPSCALER_TEXTURED | RDP_UPSCALER_DEPTH_TEST, 0, SCALE);
         rdp_upscaler_set_writer(u, 0x20001u + i);
      }
      scanout(u, FB, &g);
   }
   for (i = 0; i < g.num_vertices; i++)
   {
      seen++;
      CHECK(near(g.vertices[i].motion_x, 0.0, 0.01)
            && near(g.vertices[i].motion_y, -3.0 * SCALE, 0.01), "a spark was itself, not its like");
   }
   CHECK(seen >= 27, "the sparks are in the pass");
   CHECK(!g.still, "a frame drawn is no frame shown again");
   scanout(u, FB, &g);
   CHECK(g.still, "and the next is, with nothing drawn since");
   rdp_upscaler_free(u);
}

/* A frame says where the one before had its scene: what the scissor left of
 * it for the triangles depth has a say in, a whole number of times the size;
 * no edge where that is the picture's */
static void test_view(void)
{
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   rdp_upscaler_bar_t bars[4];
   const unsigned wide = 320 * SCALE, high = 240 * SCALE;
   int frame;
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   CHECK(rdp_upscaler_bars(g.scene, wide, high, bars) == 0, "no bars without a scene");
   for (frame = 0; frame < 3; frame++)
   {
      rdp_upscaler_triangle_t t;
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      rdp_upscaler_set_scissor(u, 0.0f, 0.0f, 320.0f, 240.0f);
      make_triangle(&t, 10, 5, 10, 30, 40, 30);
      rdp_upscaler_triangle(u, &t, sig(1), 0, 0, SCALE);
      if (frame < 2)
         rdp_upscaler_set_scissor(u, 0.0f, frame ? 30.0f : 20.0f, 300.0f, 210.0f);
      make_triangle(&t, 60, 50, 60, 90, 100, 90);
      rdp_upscaler_triangle(u, &t, sig(2), RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE, 0, SCALE);
      scanout(u, FB, &g);
      CHECK(g.view[0] < -1.0e6f, "no edge at the picture's");
      if (!frame)
         CHECK(g.view[1] < -1.0e6f && g.view[2] > 1.0e6f && g.view[3] > 1.0e6f, "and none without a frame before");
      else
         CHECK(near(g.view[1], (frame == 1 ? 20.0 : 30.0) * SCALE, 0.01) && near(g.view[2], 300.0 * SCALE, 0.01)
               && near(g.view[3], 210.0 * SCALE, 0.01), "the edges are the frame before's");
      if (frame == 2)
      {
         CHECK(rdp_upscaler_bars(g.scene, wide, high, bars) == 0, "no bars where the scene is all there is");
         continue;
      }
      CHECK(rdp_upscaler_bars(g.scene, wide, high, bars) == 3, "three bars, of this frame's scene");
      CHECK(bars[0].x0 == 0 && bars[0].x1 == (int32_t)wide && bars[0].y0 == 0
            && bars[0].y1 == (frame ? 30 : 20) * SCALE, "above it");
      CHECK(bars[1].x0 == 300 * SCALE && bars[1].x1 == (int32_t)wide && bars[1].y0 == 0
            && bars[1].y1 == (int32_t)high, "right of it");
      CHECK(bars[2].x0 == 0 && bars[2].x1 == (int32_t)wide && bars[2].y0 == 210 * SCALE
            && bars[2].y1 == (int32_t)high, "below it");
      scanout(u, FB, &g);
      CHECK(rdp_upscaler_bars(g.scene, wide, high, bars) == 3, "and of the frame shown again");
   }
   rdp_upscaler_free(u);
}

/* A spike's flat edges meet at its tip however the frame moves it: of the
 * raster's lines at twice the size, eight to a native one, none is drawn on
 * past it for more than a quarter of what the edges make in two */
static void test_tip(void)
{
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   int frame, moved = 0;
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 8; frame++)
   {
      rdp_upscaler_triangle_t t;
      double y;
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      make_triangle(&t, 40, 40, 200, 46, 40, 52);
      rdp_upscaler_triangle(u, &t, sig(1), 0, 0, 2);
      moved += t.ym != 46 * 4;
      for (y = (double)t.yh; y < (double)t.yl; y += 0.5)
      {
         const double mid = (double)t.xm + (y - (double)(t.yh & ~3)) * (double)t.dxmdy;
         const double low = (double)t.xl + (y - (double)t.ym) * (double)t.dxldy;
         CHECK((y < (double)t.ym ? mid - low : low - mid)
               < 0.26 * fabs((double)t.dxmdy - (double)t.dxldy), "hardly anything is drawn past the tip");
      }
      scanout(u, FB, &g);
   }
   CHECK(moved > 0, "the bend moves with the edges");
   rdp_upscaler_free(u);
}

/* What is on either side of an edge meets there however the frame moves it,
 * most of all where that is all but level: nothing is seen between the two.
 * As the raster has them, in eight lines to a native one. */
static void test_seams(void)
{
   static const double of[6][6] = {
      { 40, 40, 280, 40,   40, 50 },   { 280, 40,   40, 50,   280, 50.5 },
      { 40, 50, 280, 50.5, 40, 60 },   { 280, 50.5, 40, 60,   280, 60 },
      { 40, 60, 280, 60,   40, 70.25 }, { 280, 60,  40, 70.25, 280, 71 } };
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   unsigned frame, i, open = 0, twice = 0, all = 0;
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 8; frame++)
   {
      rdp_upscaler_triangle_t t[6];
      double x, y;
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      for (i = 0; i < 6; i++)
      {
         make_triangle(&t[i], of[i][0], of[i][1], of[i][2], of[i][3], of[i][4], of[i][5]);
         rdp_upscaler_triangle(u, &t[i], sig(1), 0, 0, 2);
      }
      for (y = 42 * 4; y < 69 * 4; y += 0.5)
         for (x = 60.3; x < 260.0; x += 3.1)
         {
            unsigned in = 0;
            for (i = 0; i < 6; i++)
            {
               const double base = (double)(t[i].yh & ~3);
               const double h = (double)t[i].xh + (y - base) * (double)t[i].dxhdy;
               const double o = y < (double)t[i].ym ? (double)t[i].xm + (y - base) * (double)t[i].dxmdy
                  : (double)t[i].xl + (y - (double)t[i].ym) * (double)t[i].dxldy;
               /* the odd ones are to the left of their major edge */
               const double left = (i & 1 ? o : h) / 32768.0, right = (i & 1 ? h : o) / 32768.0;
               in += y >= (double)t[i].yh && y < (double)t[i].yl && x > left - 0.02 && x < right + 0.02;
            }
            all++;
            open  += !in;
            twice += in > 1;
         }
      scanout(u, FB, &g);
   }
   CHECK(!open, "nothing is seen between two that meet");
   CHECK(twice < all / 100, "and hardly any of one is over the other");
   if (getenv("SEAMS"))
      printf("seams: %u open, %u twice, of %u\n", open, twice, all);
   rdp_upscaler_free(u);
}

/* Scenery cut at the edge of the scissor stays there: jittered further in, a
 * line of what is behind it would be seen beside it. What is on it goes with
 * the rest. */
static void test_border(void)
{
   static const double of[2][6] = {
      { 8, 12, 312, 12, 8, 228 }, { 312, 12, 8, 228, 312, 228 } };
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   unsigned frame, i, open = 0, astray = 0;
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 8; frame++)
   {
      rdp_upscaler_triangle_t t[2];
      double y;
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      rdp_upscaler_set_scissor(u, 8.0f, 12.0f, 312.0f, 228.0f);
      for (i = 0; i < 2; i++)
      {
         make_triangle(&t[i], of[i][0], of[i][1], of[i][2], of[i][3], of[i][4], of[i][5]);
         /* (as it is across the screen, and down it) */
         t[i].attr[4]    = (int32_t)(of[i][0] * 65536.0);
         t[i].attr_dx[4] = 65536;
         t[i].attr_de[4] = (int32_t)((double)t[i].dxhdy * 8.0);
         t[i].attr[5]    = (int32_t)(of[i][1] * 65536.0);
         t[i].attr_dx[5] = 0;
         t[i].attr_de[5] = 65536;
         rdp_upscaler_triangle(u, &t[i], sig(1), 0, 0, 2);
      }
      scanout(u, FB, &g);
      open += t[0].yh > 12 * 4 || t[1].yl < 228 * 4;
      for (y = 13 * 4; y < 227 * 4; y++)
      {
         const double at = y - (double)(t[0].yh & ~3), after = y - (double)(t[1].yh & ~3);
         open += ((double)t[0].xh + at * (double)t[0].dxhdy) / 32768.0 > 8.0
            && ((double)t[0].xm + at * (double)t[0].dxmdy) / 32768.0 > 8.0;
         open += ((double)t[1].xh + after * (double)t[1].dxhdy) / 32768.0 < 312.0
            && ((double)t[1].xm + after * (double)t[1].dxmdy) / 32768.0 < 312.0;
      }
      for (i = 0; i < 2; i++)
      {
         /* where the major edge is, in the first line */
         const double x = (double)t[i].xh / 32768.0, line = (double)(t[i].yh >> 2);
         astray += !near((double)t[i].attr[4] / 65536.0, x - g.jitter_x / 2.0, 0.01)
            || !near((double)t[i].attr[5] / 65536.0, line - g.jitter_y / 2.0, 0.01);
      }
   }
   CHECK(!open, "nothing is seen between the scenery and the edge it was cut at");
   CHECK(!astray, "and what is on it goes with the jitter");
   rdp_upscaler_free(u);
}

/* One of a mesh that faced away and turns to face was where its own corners
 * were, not where the nearest that was drawn is; and the ones after it go by
 * the mesh's move, not by that */
static void test_turn(void)
{
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   unsigned i;
   int frame;
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 4; frame++)
   {
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      for (i = 0; i < 6; i++)
      {
         const float x = 60.0f + 3.0f * (float)frame, y = 40.0f + 25.0f * (float)i;
         float xyz[9];
         memset(xyz, 0, sizeof(xyz));
         xyz[0] = x;         xyz[1] = y;
         xyz[3] = x + 20.0f; xyz[4] = y + 4.0f;
         xyz[6] = x + 10.0f; xyz[7] = y + 22.0f;
         /* the second and the third turn to face in the last */
         if ((i == 1 || i == 2) && frame < 3)
         {
            xyz[6] = x + 10.4f;
            xyz[7] = y + 1.0f;
            rdp_upscaler_triangle_culled(u, xyz, sig(90), 7 + i);
            continue;
         }
         if (i == 1 || i == 2)
         {
            xyz[6] = x + 9.6f;
            xyz[7] = y + 3.0f;
         }
         rdp_upscaler_triangle_vertices(u, xyz, NULL, sig(90), 7 + i,
               RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE);
      }
      scanout(u, FB, &g);
   }
   CHECK(g.num_vertices == 18, "all six are drawn");
   for (i = 0; i < g.num_vertices; i++)
      CHECK(near(g.vertices[i].motion_x, -3.0 * SCALE, 1.0 * SCALE)
            && near(g.vertices[i].motion_y, 0.0, 2.5 * SCALE), "it was where it faced away");
   rdp_upscaler_free(u);
}

/* What is left of a floor cut at the edge of the view, a quarter of a line
 * thick and as long as the screen: its corners are in quarters, and what they
 * say of a pixel off the line through it is nothing. It went as that did. */
static void test_thin(void)
{
   rdp_upscaler_t *u = rdp_upscaler_new();
   rdp_upscaler_geometry_t g;
   unsigned i;
   int frame;
   rdp_upscaler_configure(u, true, 8, false);
   scanout(u, FB, &g);
   for (frame = 0; frame < 2; frame++)
   {
      const double x = 3.0 * frame;
      rdp_upscaler_triangle_t t;
      rdp_upscaler_set_color_image(u, FB, STRIDE, 1);
      make_triangle(&t, 10 + x, 60, 10 + x, frame ? 60.25 : 61, 300 + x, 90);
      rdp_upscaler_triangle(u, &t, sig(5), RDP_UPSCALER_DEPTH_TEST | RDP_UPSCALER_DEPTH_WRITE
            | RDP_UPSCALER_ANY_COVERAGE, 0, SCALE);
      scanout(u, FB, &g);
   }
   CHECK(g.num_vertices != 0, "it is drawn");
   for (i = 0; i < g.num_vertices; i++)
      CHECK(near(g.vertices[i].motion_x, -3.0 * SCALE, 0.6 * SCALE)
            && near(g.vertices[i].motion_y, 0.2 * SCALE, 0.4 * SCALE), "it went as the line through it did");
   rdp_upscaler_free(u);
}

static void test_all(void)
{
   unsigned k;
   test_thin();
   test_turn();
   test_tip();
   test_seams();
   test_border();
   test_view();
   unsigned i;
   for (i = 0; i < 16; i++)
      test_new_picture((i & 1) != 0, (i & 2) != 0, (i & 4) != 0, (i & 8) != 0);
   test_crowd();
   test_belt();
   test_shine(false);
   test_shine(true);
   test_sky(false);
   test_sky(true);
   test_scene(0);
   test_scene(9);
   test_scene(10);
   test_rectangles();
   test_overlay();
   for (i = 0; i < 5; i++)
      test_mark(i);
   test_mark_forgotten();
   test_seen_through(RDP_UPSCALER_TRANSLUCENT);
   test_seen_through(RDP_UPSCALER_DEPTH_WRITE);
   test_first_layer();
   test_mesh();
   test_slow();
   test_cut_tiles();
   test_land(1);
   test_land(2);
   test_lit_land();
   test_loaded();
   test_wall();
   test_slow_cut();
   test_creep(false);
   test_creep(true);
   test_scene_part();
   test_look_down();
   test_vertices();
   test_factor();
   test_inactive_and_offscreen();
   test_screen_image();
   test_jitter();
   test_motion();
   test_cut_short();
   test_depth_and_draws();
   test_sample_rule();
   test_planes();
   test_translucent();
   test_over_plain();
   test_room_picture();
   test_comes_from_behind();
   test_goes_ahead(0.0);
   test_goes_ahead(12.0);
   test_goes_ahead(-12.0);
   test_ground_goes_by(0.9, true);
   test_ground_goes_by(0.65, true);
   test_ground_goes_by(0.45, false);
   test_fades();
   test_shade_fades();
   test_history();
   for (i = 1; i <= 2; i++)
      for (k = 1; k <= 3; k++)
      {
         test_ahead(i, k, 0);
         test_ahead(i, 0, k);
      }
}

int main(void)
{
   test_all();
   as_outlines = true;
   test_all();
   free(outlines);
   free(outline_vertices);
   free(outline_draws);
   if (s_failures)
   {
      printf("%d failure(s)\n", s_failures);
      return 1;
   }
   printf("temporal upscaler: ok\n");
   return 0;
}
