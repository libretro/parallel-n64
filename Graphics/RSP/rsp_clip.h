#ifndef RSP_CLIP_H
#define RSP_CLIP_H

/* Triangles cut as the RSP cuts them, for the renderers. C89.
 *
 * The RSP clips a triangle reaching past the near or far plane or the
 * guard band into a polygon of new vertices, and the RDP interpolates its
 * shade in screen space. Clipped by the GPU instead, shade interpolated in
 * screen space comes out differently: across a vertex behind the eye it
 * has no screen position at all. */

#include <stdint.h>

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

/* Whether the vertex at @xyzw, in clip space, is outside of it: its triangle is
 * for rsp_clip_triangle then, without near clipping too */
int rsp_clip_outside(const float *xyzw, float ratio);

/* The triangle of vertices @tri, each of @floats floats with x, y, z and w
 * first, cut into the corners at @out, @floats apart, wound as it was:
 * every float is taken along the edges in clip space, as the RSP makes the
 * vertices of a clipped polygon. Returns the corners, 0 with nothing left.
 *
 * Without near clipping a corner nearer than the near plane is given that
 * plane's depth, as the RSP writes no vertex nearer than 0 to the screen: the
 * depth of the whole triangle goes by it, and the GPU has nothing to cut. */
unsigned rsp_clip_triangle(const float *const tri[3], unsigned floats, float ratio, int no_near, float *out);

/* The clip ratio a task starts with: the microcode's data segment, which
 * holds it, is loaded with every task. F3D builds load 1, the later ones 2. */
#define RSP_CLIP_DEFAULT_RATIO(_f3d) ((_f3d) ? 1 : 2)

/* Whether the microcode whose data is at @data in RDRAM, of @size bytes in the
 * host's words, is one without near clipping: by its name ("RSP Gfx ucode
 * F3DEX.NoN ..."), and those that reject triangles (.Rej) have none either; or,
 * with no such name, by the near plane Fast3D has there (GoldenEye 007). */
int rsp_clip_no_near(const void *rdram, uint32_t size, uint32_t data);

/* Whether it is T3DUX (Graphics/HLE/Microcode/t3dux.h): "T3DUX-0.85 ..." */
int rsp_ucode_is_t3dux(const void *rdram, uint32_t size, uint32_t data);

/* Whether it is F3DEX or F3DLX 0.95 (Mario Kart 64): its gSPCullDisplayList has
 * the vertices as Fast3D has them, by where they are in its memory, 40 bytes
 * each, and the end is past the last */
int rsp_ucode_culls_as_f3d(const void *rdram, uint32_t size, uint32_t data);

/* Whether its command 0xB5 draws lines: 1 for L3DEX, 0 for the others that say
 * their name, which draw a quad by it, and -1 for one that does not */
int rsp_ucode_draws_lines(const void *rdram, uint32_t size, uint32_t data);

#ifdef __cplusplus
}
#endif

#endif
