#ifndef RSP_CLIP_H
#define RSP_CLIP_H

/* Triangles cut as the RSP cuts them, for the renderers. C89.
 *
 * The RSP clips a triangle reaching past the near or far plane or the
 * guard band into a polygon of new vertices, and the RDP interpolates its
 * shade in screen space. Clipped by the GPU instead, shade interpolated in
 * screen space comes out differently: across a vertex behind the eye it
 * has no screen position at all. */

#ifdef __cplusplus
extern "C" {
#endif

/* What it clips to: the near plane, z >= -w, unless the microcode has no
 * near clipping (NoN); the far plane, z <= w; and the four sides of the
 * guard band, the screen scaled by the clip ratio, which also keep every
 * vertex in front of the eye */
#define RSP_CLIP_PLANES  6
/* a triangle against so many planes has at most this many corners */
#define RSP_CLIP_CORNERS (3 + RSP_CLIP_PLANES)
/* the most floats a vertex may have */
#define RSP_CLIP_FLOATS  24

/* Whether the vertex at @xyzw, in clip space, is outside of it */
int rsp_clip_outside(const float *xyzw, float ratio, int no_near);

/* The triangle of vertices @tri, each of @floats floats with x, y, z and w
 * first, cut into the corners at @out, @floats apart, wound as it was:
 * every float is taken along the edges in clip space, as the RSP makes the
 * vertices of a clipped polygon. Returns the corners, 0 with nothing left. */
unsigned rsp_clip_triangle(const float *const tri[3], unsigned floats, float ratio, int no_near, float *out);

/* The clip ratio a task starts with: the microcode's data segment, which
 * holds it, is loaded with every task. F3D builds load 1, the later ones 2. */
#define RSP_CLIP_DEFAULT_RATIO(_f3d) ((_f3d) ? 1 : 2)

#ifdef __cplusplus
}
#endif

#endif
