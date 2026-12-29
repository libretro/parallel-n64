#include <math.h>
#include <boolean.h>

#include "Types.h"
#include "GBI.h"
#include "RSP.h"
#include "gDP.h"
#include "gSP.h"
#include "gli_drawer.h"
#include "gli_tri_clip.h"
#include "Config.h"
#include "Graphics/gli_context.h"

bool gli_drawer_flat_colors(void)
{
	if ((gSP.geometryMode & G_LIGHTING) == 0)
		return (gSP.geometryMode & G_SHADE) == 0 || (gSP.geometryMode & G_SHADING_SMOOTH) == 0;
	/* (lit by the GPU, they are normals) */
	return (gSP.geometryMode & G_SHADE) != 0 && (gSP.geometryMode & G_SHADING_SMOOTH) == 0 &&
		!gli_isHWLightingAllowed();
}

/* The flat colors of @_vtx, the RGB of @_from: its alpha is its own, as the RSP
 * has it, for the fog is in it. The vertex's stay for a smooth triangle. */
static void flat_color(SPVertex *_vtx, const SPVertex *_from)
{
	const bool shade = (gSP.geometryMode & G_SHADE) != 0;
	_vtx->flat_r = shade ? _from->r : gDP.primColor.r;
	_vtx->flat_g = shade ? _from->g : gDP.primColor.g;
	_vtx->flat_b = shade ? _from->b : gDP.primColor.b;
	_vtx->flat_a = shade || (gSP.geometryMode & G_FOG) != 0 ? _vtx->a : gDP.primColor.a;
}

void gli_drawer_add_triangle(s32 _v0, s32 _v1, s32 _v2)
{
	SPVertex *vertices = gli_tris.vertices;
	u16 *elements = gli_tris.elements;
	const bool flat = gli_drawer_flat_colors();
	u32 firstIndex, num, i;

	/* the last triangle's vertices can be this one's too */
	if (flat && gli_tris.num != 0)
		gli_drawer_draw_triangles();
	num = firstIndex = gli_tris.num;

	elements[num++] = (u16)_v0;
	elements[num++] = (u16)_v1;
	elements[num++] = (u16)_v2;
	gli_tris.num = num;
	if (gli_tris.maxElement < _v0)
		gli_tris.maxElement = _v0;
	if (gli_tris.maxElement < _v1)
		gli_tris.maxElement = _v1;
	if (gli_tris.maxElement < _v2)
		gli_tris.maxElement = _v2;

	gli_tris.modify |= vertices[_v0].modify | vertices[_v1].modify | vertices[_v2].modify;

	if (flat) {
		/* the vertex Fast3D's command names, the first otherwise */
		const u32 from = RSP.cmd == 0xBF ? ((RSP.w1 >> 24) & 3) % 3 : 0;
		for (i = firstIndex; i < num; ++i)
			flat_color(&vertices[elements[i]], &vertices[elements[firstIndex + from]]);
	}

	if (gDP.otherMode.depthSource == G_ZS_PRIM) {
		const f32 z = gli_prim_depth_clip();
		for (i = firstIndex; i < num; ++i) {
			SPVertex *vtx = &vertices[elements[i]];
			vtx->z = z * vtx->w;
		}
	}

	if (!gli_ctx.clipControl) {
		if (gli_GBI->NoN && gDP.otherMode.depthCompare == 0 && gDP.otherMode.depthUpdate == 0) {
			for (i = firstIndex; i < num; ++i)
				vertices[elements[i]].z = 0.0f;
		}
	}

	for (i = firstIndex; i < num; ++i)
		gli_tris.clip |= gli_tri_clip_vertex_outside(&vertices[elements[i]]);
}

bool gli_drawer_is_rejected(s32 _v0, s32 _v1, s32 _v2)
{
	static gDPScissor rejectBox;
	s32 verts[3];
	f32 ySign;
	u32 i;

	if (!gli_GBI->Rej || gSP.clipRatio < 2)
		return false;

	if ((gDP.changed & CHANGED_REJECT_BOX) != 0) {
		const f32 scissorWidth2 = (gDP.scissor.lrx - gDP.scissor.ulx) * (gSP.clipRatio - 1) * 0.5f;
		const f32 scissorHeight2 = (gDP.scissor.lry - gDP.scissor.uly) * (gSP.clipRatio - 1) * 0.5f;
		rejectBox.ulx = gDP.scissor.ulx - scissorWidth2;
		rejectBox.lrx = gDP.scissor.lrx + scissorWidth2;
		rejectBox.uly = gDP.scissor.uly - scissorHeight2;
		rejectBox.lry = gDP.scissor.lry + scissorHeight2;
		gDP.changed ^= CHANGED_REJECT_BOX;
	}
	verts[0] = _v0;
	verts[1] = _v1;
	verts[2] = _v2;
	ySign = gli_GBI->negativeY ? -1.0f : 1.0f;
	for (i = 0; i < 3; ++i) {
		const SPVertex *v = &gli_tris.vertices[verts[i]];
		const f32 sx = gSP.viewport.vtrans[0] + (v->x / v->w) * gSP.viewport.vscale[0];
		f32 sy;
		if (sx < rejectBox.ulx)
			return true;
		if (sx > rejectBox.lrx)
			return true;
		sy = gSP.viewport.vtrans[1] + (v->y / v->w) * gSP.viewport.vscale[1] * ySign;
		if (sy < rejectBox.uly)
			return true;
		if (sy > rejectBox.lry)
			return true;
	}
	return false;
}

/* Screen space position of vertex @_v */
static void line_end(SPVertex *_out, const SPVertex *_v, f32 _ySign)
{
	*_out = *_v;
	_out->x = _out->x / _out->w * gSP.viewport.vscale[0] + gSP.viewport.vtrans[0];
	_out->y = _ySign * _out->y / _out->w * gSP.viewport.vscale[1] + gSP.viewport.vtrans[1];
	_out->z = _out->z / _out->w * gSP.viewport.vscale[2] + gSP.viewport.vtrans[2];
}

void gli_drawer_thick_line(SPVertex *_out, u32 _v0, u32 _v1, f32 _halfWidth, u32 _flag)
{
	SPVertex *vertices = gli_tris.vertices;
	const f32 ySign = gli_GBI->negativeY ? -1.0f : 1.0f;

	if (gli_drawer_flat_colors()) {
		flat_color(&vertices[_v0], &vertices[_flag]);
		flat_color(&vertices[_v1], &vertices[_flag]);
	}

	line_end(&_out[0], &vertices[_v0], ySign);
	_out[1] = _out[0];
	line_end(&_out[2], &vertices[_v1], ySign);
	_out[3] = _out[2];

	if (fabs(_out[0].y - _out[2].y) < 0.0001) {
		const f32 y = _out[0].y;
		_out[0].y = _out[2].y = y - _halfWidth;
		_out[1].y = _out[3].y = y + _halfWidth;
	} else if (fabs(_out[0].x - _out[2].x) < 0.0001) {
		const f32 x = _out[0].x;
		_out[0].x = _out[2].x = x - _halfWidth;
		_out[1].x = _out[3].x = x + _halfWidth;
	} else {
		const f32 x0 = _out[0].x, y0 = _out[0].y;
		const f32 x1 = _out[2].x, y1 = _out[2].y;
		const f32 dx = x1 - x0;
		const f32 dy = y1 - y0;
		const f32 len = sqrtf(dx * dx + dy * dy);
		const f32 wx = dy * _halfWidth / len;
		const f32 wy = dx * _halfWidth / len;
		_out[0].x = x0 + wx; _out[0].y = y0 - wy;
		_out[1].x = x0 - wx; _out[1].y = y0 + wy;
		_out[2].x = x1 + wx; _out[2].y = y1 - wy;
		_out[3].x = x1 - wx; _out[3].y = y1 + wy;
	}
}
