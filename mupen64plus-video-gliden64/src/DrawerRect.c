#include <math.h>
#include <stddef.h>

#include "Types.h"
#include "GBI.h"
#include "N64.h"
#include "VI.h"
#include "gDP.h"
#include "gSP.h"
#include "gli_drawer.h"
#include "../../Graphics/RDP/rdp_texrect.h"

/* The four corners of @_rect (ulx, uly, lrx, lry) in clip space */
static void positions(RectVertex *_v, const f32 *_rect, const f32 *_scale)
{
	const f32 z = gli_rect_depth_clip();
	const f32 x0 = _rect[0] * (2.0f * _scale[0]) - 1.0f;
	const f32 y0 = _rect[1] * (2.0f * _scale[1]) - 1.0f;
	const f32 x1 = _rect[2] * (2.0f * _scale[0]) - 1.0f;
	const f32 y1 = _rect[3] * (2.0f * _scale[1]) - 1.0f;
	u32 i;
	_v[0].x = x0; _v[0].y = y0;
	_v[1].x = x1; _v[1].y = y0;
	_v[2].x = x0; _v[2].y = y1;
	_v[3].x = x1; _v[3].y = y1;
	for (i = 0; i < 4; ++i) {
		_v[i].z = z;
		_v[i].w = 1.0f;
	}
}

int gli_drawer_immersive_rect(const f32 *_rect, int *_fullScreen)
{
	f32 width, height;
	if (!gli_gSPImmersiveActive() || gDP.colorImage.address == gDP.depthImageAddress ||
			gDP.colorImage.width < VI.width * 98 / 100)
		return 0;
	width = (f32)gDP.colorImage.width;
	height = (f32)VI.height;
	*_fullScreen = _rect[0] <= 1.0f && _rect[1] <= 1.0f && _rect[2] >= width - 2.0f && _rect[3] >= height - 2.0f;
	return 1;
}

/* Rectangles are kept in clip space with w = 1, but the immersive placement
 * works in N64 pixels and returns homogeneous ones: converted there and back
 * with the same scales */
void gli_drawer_immersive_clip(RectVertex *_v, int _fullScreen, const f32 *_scale)
{
	u32 i;
	for (i = 0; i < 4; ++i) {
		_v[i].x = (_v[i].x + 1.0f) / (2.0f * _scale[0]);
		_v[i].y = (_v[i].y + 1.0f) / (2.0f * _scale[1]);
	}
	gli_gSPImmersiveRect(_v, 4, _fullScreen != 0);
	for (i = 0; i < 4; ++i) {
		_v[i].x = _v[i].x * 2.0f * _scale[0] - _v[i].w;
		_v[i].y = _v[i].y * 2.0f * _scale[1] - _v[i].w;
	}
}

int gli_drawer_fill_rect(RectVertex *_v, const s32 *_r, const f32 *_scale, int _adjustScreen, f32 _adjustScale)
{
	f32 rect[4];
	int fullScreen = 0;
	u32 i;

	for (i = 0; i < 4; ++i)
		rect[i] = (f32)_r[i];
	positions(_v, rect, _scale);

	if (_adjustScreen && gDP.colorImage.width > VI.width * 98 / 100 && (u32)(_r[2] - _r[0]) < VI.width * 9 / 10) {
		for (i = 0; i < 4; ++i)
			_v[i].x *= _adjustScale;
	}

	if (gli_drawer_immersive_rect(rect, &fullScreen)) {
		const s32 width = (s32)gDP.colorImage.width;
		const s32 height = (s32)VI.height;
		/* letterbox bars over the full width are not drawn */
		if (!gli_gSPImmersiveBackground() && _r[0] <= 16 && _r[2] >= width - 16 &&
				(_r[1] <= 16 || _r[3] >= height - 16) && (_r[3] - _r[1]) < height / 4)
			return 0;
		if (!fullScreen || gli_gSPImmersiveBackground() || gli_gSPImmersiveClearsShownBuffers())
			gli_drawer_immersive_clip(_v, fullScreen, _scale);
	}
	return 1;
}

/* A tile's texel coordinate for the rect's first texel and its scale, by
 * the tile's shift: 11 to 15 shift left, 1 to 10 right */
static f32 shifted(s16 _c, u32 _shift, f32 *_shiftScale)
{
	*_shiftScale = 1.0f;
	if (_shift > 10) {
		const u32 sh = 16 - _shift;
		_c = (s16)(_c * (1 << sh));
		*_shiftScale = (f32)(1 << sh);
	} else if (_shift > 0) {
		_c = (s16)(_c >> _shift);
		*_shiftScale /= (f32)(1 << _shift);
	}
	return _FIXED2FLOAT(_c, 5);
}

/* Tile @_t's s0, t0, s1, t1; returns its clamp bits */
static u32 tile_st(u32 _t, const gli_texrect_params *_p, const gli_tex *_tex,
		f32 _offsetX, f32 _offsetY, f32 _res, f32 *_st)
{
	const gDPTile *tile = gSP.textureTile[_t];
	f32 shiftScaleS, shiftScaleT;
	const f32 uls = shifted(_p->s, tile->shifts, &shiftScaleS);
	const f32 lrs = uls + _offsetX * shiftScaleS;
	const f32 ult = shifted(_p->t, tile->shiftt, &shiftScaleT);
	const f32 lrt = ult + _offsetY * shiftScaleT;
	u32 clamp = 0;

	_st[0] = uls - tile->fuls;
	_st[2] = lrs - tile->fuls;
	_st[1] = ult - tile->fult;
	_st[3] = lrt - tile->fult;

	if (_tex->frameBufferTexture == GLI_TEX_FB_NONE) {
		if (gDP.otherMode.textureFilter == G_TF_POINT || gDP.otherMode.cycleType == G_CYC_COPY) {
			_st[0] = rdp_texrect_start(_st[0], _p->dsdx * shiftScaleS, _res);
			_st[1] = rdp_texrect_start(_st[1], _p->dtdy * shiftScaleT, _res);
		} else {
			_st[0] = rdp_texrect_start_filtered(_st[0], _p->dsdx * shiftScaleS, _res);
			_st[1] = rdp_texrect_start_filtered(_st[1], _p->dtdy * shiftScaleT, _res);
		}
		_st[2] = _st[0] + _offsetX * shiftScaleS;
		_st[3] = _st[1] + _offsetY * shiftScaleT;
	} else {
		if (uls > lrs) {
			_st[0] -= _p->dsdx * shiftScaleS;
			_st[2] -= _p->dsdx * shiftScaleS;
		}
		if (ult > lrt) {
			_st[1] -= _p->dtdy * shiftScaleT;
			_st[3] -= _p->dtdy * shiftScaleT;
		}
	}

	if (_tex->frameBufferTexture != GLI_TEX_FB_NONE) {
		_st[0] = _tex->offsetS + _st[0];
		_st[1] = _tex->offsetT + _st[1];
		_st[2] = _tex->offsetS + _st[2];
		_st[3] = _tex->offsetT + _st[3];
	}

	if (_tex->frameBufferTexture != GLI_TEX_FB_MULTI_SAMPLE) {
		const f32 w = (f32)_tex->width;
		const f32 h = (f32)_tex->height;
		/* inside the texture, or a non-masked S far out of range */
		if ((_tex->mirrorS == 0 &&
				(_st[0] < _st[2] ? _st[0] >= 0.0f && _st[2] <= w : _st[2] >= 0.0f && _st[0] <= w))
				|| (_tex->maskS == 0 && (_st[0] < -1024.0f || _st[2] > 1023.99f)))
			clamp |= 1;
		if (_tex->mirrorT == 0 &&
				(_st[1] < _st[3] ? _st[1] >= 0.0f && _st[3] <= h : _st[3] >= 0.0f && _st[1] <= h))
			clamp |= 2;
	}

	_st[0] *= _tex->scaleS;
	_st[1] *= _tex->scaleT;
	_st[2] *= _tex->scaleS;
	_st[3] *= _tex->scaleT;
	return clamp;
}

u32 gli_drawer_texrect_vertices(RectVertex *_v, const gli_texrect_params *_p,
		const gli_tex *const *_tex, const f32 *_scale, f32 _res,
		int _adjustScreen, f32 _adjustScale)
{
	/* s0, t0, s1, t1 per tile */
	f32 st[2][4];
	f32 offsetX, offsetY;
	u32 t, clamp = 0;

	positions(_v, &_p->ulx, _scale);

	if (_p->flip) {
		offsetX = (_p->lry - _p->uly) * _p->dsdx;
		offsetY = (_p->lrx - _p->ulx) * _p->dtdy;
	} else {
		offsetX = (_p->lrx - _p->ulx) * _p->dsdx;
		offsetY = (_p->lry - _p->uly) * _p->dtdy;
	}

	for (t = 0; t < 2; ++t) {
		if (_tex[t] != NULL)
			clamp |= tile_st(t, _p, _tex[t], offsetX, offsetY, _res, st[t]) << (2 * t);
		else
			st[t][0] = st[t][1] = st[t][2] = st[t][3] = 0.0f;
	}

	_v[0].s0 = st[0][0]; _v[0].t0 = st[0][1]; _v[0].s1 = st[1][0]; _v[0].t1 = st[1][1];
	_v[3].s0 = st[0][2]; _v[3].t0 = st[0][3]; _v[3].s1 = st[1][2]; _v[3].t1 = st[1][3];
	if (_p->flip) {
		_v[1].s0 = st[0][0]; _v[1].t0 = st[0][3]; _v[1].s1 = st[1][0]; _v[1].t1 = st[1][3];
		_v[2].s0 = st[0][2]; _v[2].t0 = st[0][1]; _v[2].s1 = st[1][2]; _v[2].t1 = st[1][1];
	} else {
		_v[1].s0 = st[0][2]; _v[1].t0 = st[0][1]; _v[1].s1 = st[1][2]; _v[1].t1 = st[1][1];
		_v[2].s0 = st[0][0]; _v[2].t0 = st[0][3]; _v[2].s1 = st[1][0]; _v[2].t1 = st[1][3];
	}

	if (_adjustScreen && (_p->forceAjustScale ||
			(gDP.colorImage.width > VI.width * 98 / 100 && (u32)(_p->lrx - _p->ulx) < VI.width * 9 / 10))) {
		for (t = 0; t < 4; ++t)
			_v[t].x *= _adjustScale;
	}
	return clamp;
}

/* A tile's coordinate along one side of a rectangle: @start at its start, by @step a
 * pixel of the RDP's, but none below @low or above @high */
typedef struct side_st { f32 start, step, low, high; } side_st;

/* Of the rectangle from @_ul to @_lr on the side, @_c the coordinate that the RDP starts
 * from and @_start the one that the GPU does */
static void side_bounds(side_st *_s, f32 _c, f32 _start, f32 _step, f32 _ul, f32 _lr, int _filtered)
{
	/* what the first and the last of the RDP's pixels read */
	f32 first = _c + ((f32)ceil(_ul) - _ul) * _step;
	f32 last = _c + ((f32)ceil(_lr) - _ul - 1.0f) * _step;
	int from, to;

	_s->start = _start;
	_s->step = _step;
	if (_filtered) {
		/* (a texel's middle is where a GPU has it alone) */
		first += 0.5f;
		last += 0.5f;
		from = to = 1;
	} else {
		/* the middle of the texel, where another is read before it or after */
		first = (f32)floor(first) + 0.5f;
		last = (f32)floor(last) + 0.5f;
		from = fabs(_start - first) > 0.5f;
		to = fabs(_start + (_lr - _ul) * _step - last) > 0.5f;
	}
	_s->low = -65536.0f;
	_s->high = 65536.0f;
	if (_step > 0.0f) {
		if (from)
			_s->low = first;
		if (to)
			_s->high = last;
	} else if (_step < 0.0f) {
		if (from)
			_s->high = first;
		if (to)
			_s->low = last;
	}
}

static f32 side_at(const side_st *_s, f32 _at)
{
	const f32 c = _s->start + _at * _s->step;
	return c < _s->low ? _s->low : c > _s->high ? _s->high : c;
}

/* Where the side is cut, its ends included, in order: where a coordinate comes to where
 * it is held. A cut less than 1/64 of a pixel from the one before is none. */
static u32 side_cuts(f32 *_cuts, const side_st *_s, const int *_has, f32 _length)
{
	u32 n = 1, t, i, j;

	_cuts[0] = 0.0f;
	for (t = 0; t < 2; ++t) {
		f32 at[2];
		if (!_has[t] || _s[t].step == 0.0f)
			continue;
		at[0] = (_s[t].low - _s[t].start) / _s[t].step;
		at[1] = (_s[t].high - _s[t].start) / _s[t].step;
		for (i = 0; i < 2; ++i) {
			if (at[i] < 1.0f / 64.0f || _length - at[i] < 1.0f / 64.0f)
				continue;
			for (j = 0; j < n && fabs(_cuts[j] - at[i]) >= 1.0f / 64.0f; ++j)
				;
			if (j < n)
				continue;
			for (j = n++; j > 1 && _cuts[j - 1] > at[i]; --j)
				_cuts[j] = _cuts[j - 1];
			_cuts[j] = at[i];
		}
	}
	_cuts[n++] = _length;
	return n;
}

/* Is it held anywhere on the side? */
static int side_held(const side_st *_s, f32 _length)
{
	const f32 end = _s->start + _length * _s->step;
	return side_at(_s, 0.0f) != _s->start || side_at(_s, _length) != end;
}

u32 gli_drawer_texrect_bounds(RectVertex *_out, const RectVertex *_v, const gli_texrect_params *_p,
		const gli_tex *const *_tex, f32 _res)
{
	const f32 width = _p->lrx - _p->ulx, height = _p->lry - _p->uly;
	const int filtered = gDP.otherMode.textureFilter != G_TF_POINT && gDP.otherMode.cycleType != G_CYC_COPY;
	side_st across[2], down[2];
	f32 x[6], y[6];
	int has[2], any = 0;
	u32 t, i, j, c, nx, ny, n = 0;

	if (_res <= 1.0f || !(width > 0.0f) || !(height > 0.0f))
		return 0;
	for (t = 0; t < 2; ++t) {
		const gDPTile *tile = gSP.textureTile[t];
		f32 scaleS, scaleT, s, tt;
		side_st *sideS, *sideT;

		/* a frame buffer's, or a replaced one, has more between its texels than the RDP */
		has[t] = _tex[t] != NULL && _tex[t]->frameBufferTexture == GLI_TEX_FB_NONE && !_tex[t]->bHDTexture;
		if (!has[t])
			continue;
		s = shifted(_p->s, tile->shifts, &scaleS) - tile->fuls;
		tt = shifted(_p->t, tile->shiftt, &scaleT) - tile->fult;
		sideS = _p->flip ? &down[t] : &across[t];
		sideT = _p->flip ? &across[t] : &down[t];
		side_bounds(sideS, s, (t ? _v[0].s1 : _v[0].s0) / _tex[t]->scaleS, _p->dsdx * scaleS,
			_p->flip ? _p->uly : _p->ulx, _p->flip ? _p->lry : _p->lrx, filtered);
		side_bounds(sideT, tt, (t ? _v[0].t1 : _v[0].t0) / _tex[t]->scaleT, _p->dtdy * scaleT,
			_p->flip ? _p->ulx : _p->uly, _p->flip ? _p->lrx : _p->lry, filtered);
		any |= side_held(&across[t], width) || side_held(&down[t], height);
	}
	if (!any)
		return 0;
	nx = side_cuts(x, across, has, width);
	ny = side_cuts(y, down, has, height);

	for (j = 0; j + 1 < ny; ++j) {
		for (i = 0; i + 1 < nx; ++i) {
			for (c = 0; c < 6; ++c) {
				/* the corners 0, 1, 2 and 1, 2, 3 */
				const u32 corner = c < 3 ? c : c - 2;
				const f32 px = x[i + (corner & 1)], py = y[j + (corner >> 1)];
				const f32 fx = px / width, fy = py / height;
				RectVertex *v = &_out[n++];
				*v = _v[0];
				/* (the ends as they were) */
				v->x = px == width ? _v[3].x : _v[0].x + (_v[3].x - _v[0].x) * fx;
				v->y = py == height ? _v[3].y : _v[0].y + (_v[3].y - _v[0].y) * fy;
				for (t = 0; t < 2; ++t) {
					f32 s, tt;
					if (has[t]) {
						s = (_p->flip ? side_at(&down[t], py) : side_at(&across[t], px)) * _tex[t]->scaleS;
						tt = (_p->flip ? side_at(&across[t], px) : side_at(&down[t], py)) * _tex[t]->scaleT;
					} else {
						const f32 fs = _p->flip ? fy : fx, ft = _p->flip ? fx : fy;
						s = t ? _v[0].s1 + (_v[3].s1 - _v[0].s1) * fs : _v[0].s0 + (_v[3].s0 - _v[0].s0) * fs;
						tt = t ? _v[0].t1 + (_v[3].t1 - _v[0].t1) * ft : _v[0].t0 + (_v[3].t0 - _v[0].t0) * ft;
					}
					if (t) {
						v->s1 = s;
						v->t1 = tt;
					} else {
						v->s0 = s;
						v->t0 = tt;
					}
				}
			}
		}
	}
	return n;
}

void gli_drawer_copy_rect(RectVertex *_v, const gli_copy_rect *_p)
{
	const f32 scaleX = 1.0f / (f32)_p->dstWidth;
	const f32 scaleY = 1.0f / (f32)_p->dstHeight;
	const f32 scaleS = 1.0f / (f32)_p->srcWidth;
	const f32 scaleT = 1.0f / (f32)_p->srcHeight;
	f32 x0 = (f32)_p->dstX0 * (2.0f * scaleX) - 1.0f;
	f32 y0 = (f32)_p->dstY0 * (2.0f * scaleY) - 1.0f;
	f32 x1 = (f32)_p->dstX1 * (2.0f * scaleX) - 1.0f;
	f32 y1 = (f32)_p->dstY1 * (2.0f * scaleY) - 1.0f;
	const f32 s0 = (f32)_p->srcX0 * scaleS;
	const f32 s1 = (f32)_p->srcX1 * scaleS;
	const f32 t0 = (f32)_p->srcY0 * scaleT;
	const f32 t1 = (f32)_p->srcY1 * scaleT;
	u32 i;

	if (_p->invertX) {
		x0 = -x0;
		x1 = -x1;
	}
	if (_p->invertY) {
		y0 = -y0;
		y1 = -y1;
	}

	_v[0].x = x0; _v[0].y = y0; _v[0].s0 = s0; _v[0].t0 = t0;
	_v[1].x = x1; _v[1].y = y0; _v[1].s0 = s1; _v[1].t0 = t0;
	_v[2].x = x0; _v[2].y = y1; _v[2].s0 = s0; _v[2].t0 = t1;
	_v[3].x = x1; _v[3].y = y1; _v[3].s0 = s1; _v[3].t0 = t1;
	for (i = 0; i < 4; ++i) {
		_v[i].z = 0.0f;
		_v[i].w = 1.0f;
	}
}
