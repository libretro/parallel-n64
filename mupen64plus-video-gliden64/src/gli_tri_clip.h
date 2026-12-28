#ifndef GLI_TRI_CLIP_H
#define GLI_TRI_CLIP_H

#include "Types.h"

#ifdef __cplusplus
extern "C" {
#endif

struct SPVertex;

/* GLideN64's triangles cut as the RSP cuts them, by rsp_clip.h */

/* Whether vertex @_v, in clip space, is outside what the RSP clips to */
u32 gli_tri_clip_vertex_outside(const struct SPVertex *_v);

/* The clip ratio a task of microcode @_type starts with: the microcode's
 * data segment, which holds it, is loaded with every task */
u32 gli_tri_clip_default_ratio(u32 _type);

/* The most triangles one triangle is clipped into */
#define GLI_TRI_CLIP_MAX 7

/* @_count indices (@_elements, or NULL for vertices in order) into
 * @_vertices, as triangles, clipped as the RSP clips them into @_out as a
 * list of triangles, at most GLI_TRI_CLIP_MAX times @_count vertices.
 * Screen space vertices (modify) pass as they are. Returns the vertices
 * written. */
u32 gli_tri_clip(const struct SPVertex *_vertices, const u16 *_elements, u32 _count,
	struct SPVertex *_out);

#ifdef __cplusplus
}
#endif

#endif
