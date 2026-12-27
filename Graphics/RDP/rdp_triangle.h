#ifndef RDP_TRIANGLE_H
#define RDP_TRIANGLE_H

#include <stdint.h>

/* The RDP's triangle commands as points a GPU draws, for the renderers that
 * give it triangles (GLideN64, Glide64, glN64, Rice). C89. */

#ifdef __cplusplus
extern "C" {
#endif

/* A point of an RDP triangle: screen position and the shade, depth, S, T
 * and W there, in the units of the RDP's fixed point values */
typedef struct rdp_tri_point
{
   double x, y;
   double r, g, b, a, z, s, t, w;
} rdp_tri_point;

/* A shade of a point, an lvalue or constant, to 8 bits. (By a minimum and a
 * maximum: what a shade is, is no guess for a branch.) */
#define RDP_TRI_SHADE_MAX (255.0 * 65536.0)
#define RDP_TRI_SHADE(_c) \
   ((int32_t)((_c) < 0.0 ? 0.0 : (_c) > RDP_TRI_SHADE_MAX ? RDP_TRI_SHADE_MAX : (_c)) >> 16)

/* The RDP triangle's values as planes in screen space: each is given at
 * the major edge's x (@x0) on the triangle's first scanline (@y0), with
 * its step per pixel along x and per scanline along the major edge, whose
 * x moves @dxhdy per scanline. In the order r, g, b, a, z, s, t, w. */
typedef struct rdp_tri_plane
{
   double x0, y0, dxhdy;
   double v[8], dvdx[8], dvde[8];
} rdp_tri_plane;

/* The least W, in the RDP's s15.16, a point is drawn with */
#define RDP_TRI_MIN_W 0x100

/* The most points @_n strip corners turn into */
#define RDP_TRI_MAX_POINTS(_n) (((_n) < 3 ? 0 : (_n) - 2) * 6)

/* @_p at screen point @_x, @_y, every value from @_pl's planes */
void rdp_tri_point_at(const rdp_tri_plane *_pl, double _x, double _y,
      rdp_tri_point *_p);

/* a triangle is at most as many as a strip */
#define RDP_TRI_MAX_CORNERS 8

/* The strip of @_n corners @_p, made the points to draw, in place. The GPU takes
 * texture coordinates by perspective from each vertex's W; where W
 * reaches zero or below inside the triangle, near the horizon, that is no
 * longer the RDP's S/W and T/W and the texture warps across the triangle.
 * With @_persp such a strip is cut, every value along screen space as the
 * RDP steps it, to where W is at least RDP_TRI_MIN_W, and given as
 * triangles. Returns the points written; @_list says whether they are
 * triangles rather than the strip. */
unsigned rdp_tri_cut(rdp_tri_point *_p, unsigned _n, int _persp, int *_list);

/* the most points a command turns into */
#define RDP_TRI_POINTS RDP_TRI_MAX_POINTS(RDP_TRI_MAX_CORNERS)

/* The triangle command @_cmd, with the coefficients its opcode says it has,
 * as rdp_tri_cut gives it. Fewer than 3 points: nothing to draw. Shade is 0
 * without its coefficients. */
unsigned rdp_tri_points(const uint32_t *_cmd, int _persp,
      rdp_tri_point *_out, int *_list);

#ifdef __cplusplus
}
#endif

#endif
