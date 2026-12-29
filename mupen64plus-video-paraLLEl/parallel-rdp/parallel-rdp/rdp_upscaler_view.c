/* Copyright (c) 2020 Themaister
 *
 * Permission is hereby granted, free of charge, to any person obtaining
 * a copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be
 * included in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
 * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */


#include <string.h>
#include "rdp_upscaler_view.h"

unsigned rdp_upscaler_view_flags(unsigned op, const rdp_static_state_t *static_state,
		const rdp_depth_blend_state_t *depth_blend, bool prim_depth)
{
	unsigned flags = 0;

	/* Fill and copy cycles leave the depth buffer alone */
	if ((static_state->flags & (RASTERIZATION_FILL_BIT | RASTERIZATION_COPY_BIT)) == 0)
	{
		if (depth_blend->flags & DEPTH_BLEND_DEPTH_TEST_BIT)
			flags |= RDP_UPSCALER_DEPTH_TEST;
		if (depth_blend->flags & DEPTH_BLEND_DEPTH_UPDATE_BIT)
			flags |= RDP_UPSCALER_DEPTH_WRITE;
		/* (a decal moves with the surface it lies on; and one that writes its
		 * depth is its pixels' writer to the renderer, however little is seen
		 * of it as it fades away) */
		else if ((depth_blend->flags & DEPTH_BLEND_FORCE_BLEND_BIT) && depth_blend->z_mode != RDP_Z_MODE_DECAL)
			flags |= RDP_UPSCALER_TRANSLUCENT;
		if (static_state->flags & (RASTERIZATION_ALPHA_TEST_BIT | RASTERIZATION_CVG_TIMES_ALPHA_BIT))
			flags |= RDP_UPSCALER_CUT_OUT;
	}
	if (prim_depth)
		flags |= RDP_UPSCALER_DEPTH_CONSTANT;
	if (static_state->flags & (RASTERIZATION_AA_BIT | RASTERIZATION_FILL_BIT | RASTERIZATION_COPY_BIT))
		flags |= RDP_UPSCALER_ANY_COVERAGE;
	if (op & 2)
		flags |= RDP_UPSCALER_TEXTURED;
	if (op & 4)
		flags |= RDP_UPSCALER_SHADED;
	if (static_state->flags & RASTERIZATION_PERSPECTIVE_CORRECT_BIT)
		flags |= RDP_UPSCALER_PERSPECTIVE;
	return flags;
}

/* What it is drawn with but for the picture. (The top bits of a command are
 * its own, and a tile's words have some that the RDP does not look at: after a
 * state is loaded they are as that is sent again, not as the game did.) */
static uint64_t upscaler_view_kind(const rdp_upscaler_view_t *view, unsigned op, unsigned tile)
{
	uint64_t h = rdp_upscaler_hash_init();
	tile &= 7;
	h = rdp_upscaler_hash(h, op);
	h = rdp_upscaler_hash(h, view->other_modes[0] & 0xffffffu);
	h = rdp_upscaler_hash(h, view->other_modes[1]);
	h = rdp_upscaler_hash(h, view->combine[0] & 0xffffffu);
	h = rdp_upscaler_hash(h, view->combine[1]);
	h = rdp_upscaler_hash(h, view->tile[tile][0] & 0xffffffu);
	return rdp_upscaler_hash(h, view->tile[tile][1] & 0x7ffffffu);
}

/* The constant colours it is drawn with */
static void upscaler_view_colors(rdp_upscaler_t *u, const rdp_upscaler_view_t *view)
{
	static const uint32_t none[2] = { 0, 0 };
	const unsigned cycle = (view->other_modes[0] >> 20) & 3;
	rdp_upscaler_set_colors(u, cycle < 2 ? view->combine : none, cycle == 1, view->prim_color, view->env_color);
}

uint64_t rdp_upscaler_view_signature(const rdp_upscaler_view_t *view, unsigned op, unsigned tile)
{
	return rdp_upscaler_hash(upscaler_view_kind(view, op, tile), view->load_addr);
}

/* Whether two tiles' pictures are mixed: the combiner takes TEXEL1 in its
 * first cycle, or in its second TEXEL0, which is that there; and they are not
 * two sizes of the one, for its level of detail. */
static bool upscaler_view_mixed(const rdp_upscaler_view_t *view)
{
	const uint32_t hi = view->combine[0], lo = view->combine[1];
	/* two cycles, without the level of detail */
	if (((view->other_modes[0] >> 20) & 3) != 1 || (view->other_modes[0] & (1u << 16)))
		return false;
	return ((hi >> 20) & 15) == 2 || (lo >> 28) == 2 || ((hi >> 15) & 31) == 2 || ((hi >> 15) & 31) == 9
		|| ((lo >> 15) & 7) == 2
		|| ((hi >> 5) & 15) == 1 || ((lo >> 24) & 15) == 1 || (hi & 31) == 1 || (hi & 31) == 8
		|| ((lo >> 6) & 7) == 1
		/* and its alpha, as lightning has it */
		|| ((hi >> 12) & 7) == 2 || ((lo >> 12) & 7) == 2 || ((hi >> 9) & 7) == 2 || ((lo >> 9) & 7) == 2
		|| ((lo >> 21) & 7) == 1 || ((lo >> 3) & 7) == 1 || ((lo >> 18) & 7) == 1 || (lo & 7) == 1;
}

/* Where the tile's picture starts and how often it repeats, in the units of
 * s and t (over w, in perspective) before the tile shifts them */
static void upscaler_view_tile(const rdp_upscaler_view_t *view, unsigned tile, bool perspective,
		double *start, double *period)
{
	const uint32_t word = view->tile[tile & 7][1];
	unsigned i;
	for (i = 0; i < 2; i++)
	{
		/* t's shift, mask and mirror bit are 10 above s's */
		const uint32_t bits = i ? word >> 10 : word;
		const unsigned shift = bits & 15, mask = (bits >> 4) & 15;
		/* a 32nd of a texel, as the RDP divides */
		double unit = perspective ? 1.0 / 32768.0 : 65536.0;
		unit *= shift > 10 ? 1.0 / (double)(1u << (16 - shift)) : (double)(1u << shift);
		start[i] = (double)view->tile_start[tile & 7][i] * 8.0 * unit;
		period[i] = mask ? (double)(32u << mask) * (bits & (1u << 8) ? 2.0 : 1.0) * unit : 0.0;
	}
}

static void upscaler_view_texture(const rdp_upscaler_view_t *view, unsigned tile, bool perspective,
		rdp_upscaler_texture_t *texture)
{
	memset(texture, 0, sizeof(*texture));
	upscaler_view_tile(view, tile, perspective, texture->start, texture->period);
	texture->mixed = upscaler_view_mixed(view);
	if (texture->mixed)
		upscaler_view_tile(view, tile + 1, perspective, texture->other_start, texture->other_period);
}

void rdp_upscaler_view_triangle(rdp_upscaler_t *u, const rdp_upscaler_view_t *view, unsigned op,
		const rdp_static_state_t *static_state, const rdp_depth_blend_state_t *depth_blend, unsigned scale,
		rdp_triangle_setup_t *setup, rdp_attribute_setup_t *attr)
{
	rdp_upscaler_triangle_t tri;
	rdp_upscaler_texture_t texture;

	if (!u || !rdp_upscaler_is_active(u))
		return;

	tri.xh = setup->xh;
	tri.xm = setup->xm;
	tri.xl = setup->xl;
	tri.dxhdy = setup->dxhdy;
	tri.dxmdy = setup->dxmdy;
	tri.dxldy = setup->dxldy;
	tri.yh = setup->yh;
	tri.ym = setup->ym;
	tri.yl = setup->yl;
	tri.attr[0] = attr->r;
	tri.attr[1] = attr->g;
	tri.attr[2] = attr->b;
	tri.attr[3] = attr->a;
	tri.attr[4] = attr->s;
	tri.attr[5] = attr->t;
	tri.attr[6] = attr->w;
	tri.attr[7] = attr->z;
	tri.attr_de[0] = attr->drde;
	tri.attr_de[1] = attr->dgde;
	tri.attr_de[2] = attr->dbde;
	tri.attr_de[3] = attr->dade;
	tri.attr_de[4] = attr->dsde;
	tri.attr_de[5] = attr->dtde;
	tri.attr_de[6] = attr->dwde;
	tri.attr_de[7] = attr->dzde;
	tri.attr_dx[0] = attr->drdx;
	tri.attr_dx[1] = attr->dgdx;
	tri.attr_dx[2] = attr->dbdx;
	tri.attr_dx[3] = attr->dadx;
	tri.attr_dx[4] = attr->dsdx;
	tri.attr_dx[5] = attr->dtdx;
	tri.attr_dx[6] = attr->dwdx;
	tri.attr_dx[7] = attr->dzdx;

	upscaler_view_colors(u, view);
	rdp_upscaler_set_kind(u, (op & 2) ? upscaler_view_kind(view, op, setup->tile) : 0);
	rdp_upscaler_triangle(u, &tri, rdp_upscaler_view_signature(view, op, setup->tile),
			rdp_upscaler_view_flags(op, static_state, depth_blend, view->prim_depth), view->prim_z, scale);
	if (op & 2)
	{
		upscaler_view_texture(view, setup->tile, (static_state->flags & RASTERIZATION_PERSPECTIVE_CORRECT_BIT) != 0,
				&texture);
		rdp_upscaler_set_texture(u, &texture);
	}

	/* (the jitter moves the edges and what is at them) */
	setup->xh = tri.xh;
	setup->xm = tri.xm;
	setup->xl = tri.xl;
	setup->yh = (int16_t)tri.yh;
	setup->ym = (int16_t)tri.ym;
	setup->yl = (int16_t)tri.yl;
	attr->r = tri.attr[0];
	attr->g = tri.attr[1];
	attr->b = tri.attr[2];
	attr->a = tri.attr[3];
	attr->s = tri.attr[4];
	attr->t = tri.attr[5];
	attr->w = tri.attr[6];
	attr->z = tri.attr[7];
}

void rdp_upscaler_view_rectangle(rdp_upscaler_t *u, const rdp_upscaler_view_t *view, unsigned op,
		const rdp_triangle_setup_t *setup, const rdp_attribute_setup_t *attr, uint32_t raster_flags)
{
	const bool copy_cycle = (raster_flags & RASTERIZATION_COPY_BIT) != 0;
	const uint32_t xh = (uint32_t)setup->xh >> 13, xl = (uint32_t)setup->xl >> 13;
	const uint32_t yh = (uint32_t)setup->yh, yl = (uint32_t)setup->yl;
	uint64_t h, image;
	float x1 = (float)xl * 0.25f, y1 = (float)yl * 0.25f;
	float window[4];

	if (!u || !rdp_upscaler_is_active(u))
		return;

	/* In these cycles the pixel its right edge is on is in it, and so is the
	 * line its last quarter is on */
	if (raster_flags & (RASTERIZATION_COPY_BIT | RASTERIZATION_FILL_BIT))
	{
		x1 = (float)((xl >> 2) + 1);
		y1 = (float)((yl >> 2) + 1);
	}

	/* what it shows, from which texel on, and its size: not where */
	h = image = rdp_upscaler_view_signature(view, op, setup->tile);
	h = rdp_upscaler_hash(h, xl - xh);
	h = rdp_upscaler_hash(h, yl - yh);
	if (attr)
	{
		h = rdp_upscaler_hash(h, (uint32_t)attr->s);
		h = rdp_upscaler_hash(h, (uint32_t)attr->t);
		h = rdp_upscaler_hash(h, (uint32_t)attr->dsdx);
		h = rdp_upscaler_hash(h, (uint32_t)attr->dtdx);
		h = rdp_upscaler_hash(h, (uint32_t)attr->dsde);
		h = rdp_upscaler_hash(h, (uint32_t)attr->dtde);

		/* (a flipped one has t along its lines, and s down them; in the
		 * copy cycle the step is that of four pixels) */
		if (op & 1)
		{
			window[0] = (float)attr->t;
			window[1] = (float)attr->s;
			window[2] = (float)attr->dtdx;
			window[3] = (float)attr->dsde;
		}
		else
		{
			window[0] = (float)attr->s;
			window[1] = (float)attr->t;
			window[2] = (float)attr->dsdx;
			window[3] = (float)attr->dtde;
		}
		if (copy_cycle)
			window[2] *= 0.25f;
		window[2] = window[0] + window[2] * (x1 - (float)xh * 0.25f);
		window[3] = window[1] + window[3] * (y1 - (float)yh * 0.25f);
	}
	upscaler_view_colors(u, view);
	rdp_upscaler_set_kind(u, attr ? upscaler_view_kind(view, op, setup->tile) : 0);
	rdp_upscaler_rectangle_image(u, (float)xh * 0.25f, (float)yh * 0.25f, x1, y1,
			h ? h : 1, attr ? image : 0, attr ? window : NULL);
}

granite_image_t *rdp_upscaler_view_scanout(rdp_upscaler_t *u, rdp_vi_t *vi, granite_device_t *device,
		unsigned scale, unsigned jitter_phase, bool reset, rdp_upscaler_writers_fn writers_of, void *writers_ctx,
		rdp_upscaler_targets_t *targets, enum rdp_upscaler_frame *frame)
{
	rdp_upscaler_writers_t writers;
	bool have_writers = false;
	rdp_upscaler_framebuffer_t fb;
	rdp_upscaler_geometry_t geometry;
	granite_command_buffer_t *cb;
	granite_image_t *image;
	bool repeat = false;

	rdp_upscaler_configure(u, true, jitter_phase, reset);

	image = rdp_vi_upscaler_scanout(vi, scale, &fb, &repeat);
	if (!image)
	{
		*frame = RDP_UPSCALER_FRAME_NONE;
		return NULL;
	}
	if (repeat)
	{
		*frame = RDP_UPSCALER_FRAME_REPEAT;
		return image;
	}

	*frame = RDP_UPSCALER_FRAME_NEW;
	/* (its vertices are written where the pass's draws read them) */
	cb = granite_device_request_command_buffer(device, GRANITE_QUEUE_GRAPHICS);
	rdp_upscaler_resolve_into(u, &fb, scale, cb ? rdp_upscaler_pass_outlines : NULL, cb, &geometry);
	/* (out of memory: a frame without targets) */
	if (cb)
	{
		/* (the plane the renderer keeps for the image the frame is in) */
		if (writers_of && geometry.num_outlines)
			have_writers = writers_of(writers_ctx, geometry.image_addr, &writers);
		rdp_upscaler_motion_pass_writers(device, cb, &geometry, fb.width * scale, fb.height * scale,
				have_writers ? &writers : NULL, targets);
		granite_device_submit(device, cb, NULL, 0, NULL);
	}
	return image;
}
