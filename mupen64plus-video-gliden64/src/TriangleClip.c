#include <stddef.h>
#include <string.h>

#include "Types.h"
#include "gSP.h"
#include "GBI.h"
#include "gli_tri_clip.h"
#include "../../Graphics/RSP/rsp_clip.h"

/* x to t: every attribute of a vertex is a float ahead of modify */
#define NUM_FLOATS (offsetof(SPVertex, modify) / sizeof(f32))

static f32 guard_ratio(void)
{
	return gSP.clipRatio > 1 ? (f32)gSP.clipRatio : 1.0f;
}

u32 gli_tri_clip_vertex_outside(const SPVertex *_v)
{
	return _v->modify == 0 && rsp_clip_outside(&_v->x, guard_ratio());
}

u32 gli_tri_clip_default_ratio(u32 _type)
{
	return RSP_CLIP_DEFAULT_RATIO(_type == F3D || _type == F3DGOLDEN);
}

u32 gli_tri_clip(const SPVertex *_vertices, const u16 *_elements, u32 _count, SPVertex *_out)
{
	const f32 r = guard_ratio();
	/* Factor 5's loads the corners it cuts as vertices again, fog and all */
	const bool fogged = (gli_GBI->type == F5Rogue || gli_GBI->type == F5Indi_Naboo) && (gSP.geometryMode & G_FOG) != 0;
	u32 written = 0;
	u32 tri;

	for (tri = 0; tri + 2 < _count; tri += 3) {
		const SPVertex *v[3];
		f32 corners[RSP_CLIP_CORNERS][NUM_FLOATS];
		u32 n, i, k;
		for (i = 0; i < 3; ++i)
			v[i] = &_vertices[_elements != NULL ? _elements[tri + i] : tri + i];

		if ((v[0]->modify | v[1]->modify | v[2]->modify) != 0 ||
				!(gli_tri_clip_vertex_outside(v[0]) | gli_tri_clip_vertex_outside(v[1]) |
				gli_tri_clip_vertex_outside(v[2]))) {
			for (i = 0; i < 3; ++i)
				_out[written++] = *v[i];
			continue;
		}

		{
			const f32 *in[3];
			for (i = 0; i < 3; ++i)
				in[i] = &v[i]->x;
			n = rsp_clip_triangle(in, NUM_FLOATS, r, gli_GBI->NoN, corners[0]);
		}

		/* the polygon as a fan, wound as the triangle was */
		for (i = 1; i + 1 < n; ++i) {
			for (k = 0; k < 3; ++k) {
				_out[written] = *v[0];
				memcpy(&_out[written], corners[k == 0 ? 0 : i + k - 1], sizeof(corners[0]));
				if (fogged)
					_out[written].a = _out[written].flat_a = gli_gSPVertexFog(&_out[written]);
				++written;
			}
		}
	}
	return written;
}
