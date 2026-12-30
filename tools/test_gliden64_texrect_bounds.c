/* test_gliden64_texrect_bounds -- a texture rectangle kept to the RDP's texels.
 *
 * At more pixels than the RDP's, what is filtered or stepped past the last of its
 * pixels' texels, or before the first's, is not the rectangle's. DrawerRect.c cuts the
 * rectangle there into parts whose coordinates stay. Of random ones, turned, shifted
 * and flipped, by either filter: every pixel is in one part alone, has the coordinate
 * it had, held to those that the RDP's first and last read, and the pixels in the
 * middle of the RDP's the one they had.
 *
 *   ./test_gliden64_texrect_bounds
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Types.h"
#include "GBI.h"
#include "N64.h"
#include "VI.h"
#include "gDP.h"
#include "gSP.h"
#include "gli_drawer.h"

VIInfo VI;
gDPInfo gDP;
gSPInfo gSP;
f32 gli_rect_depth_clip(void) { return 0.0f; }
void gli_gSPImmersiveRect(RectVertex *_v, u32 _n, bool _f) { (void)_v; (void)_n; (void)_f; }
bool gli_gSPImmersiveActive(void) { return 0; }
bool gli_gSPImmersiveBackground(void) { return 0; }
bool gli_gSPImmersiveClearsShownBuffers(void) { return 0; }

static u32 seed = 12345;
static u32 rnd(u32 _n) { seed = seed * 1103515245u + 12345u; return (seed >> 8) % _n; }

/* the coordinates of @_n vertices' triangles at @_x, @_y in clip space; how many of them have it */
static u32 at(const RectVertex *_v, u32 _n, f32 _x, f32 _y, f32 *_st)
{
	u32 i, found = 0;
	for (i = 0; i < _n; i += 6) {
		const RectVertex *a = &_v[i], *b = &_v[i + 5]; /* a part's corners */
		const f32 fx = (_x - a->x) / (b->x - a->x), fy = (_y - a->y) / (b->y - a->y);
		const RectVertex *right = &_v[i + 1], *below = &_v[i + 2];
		if (_x < a->x || _x >= b->x || _y < a->y || _y >= b->y)
			continue;
		++found;
		_st[0] = a->s0 + (right->s0 - a->s0) * fx + (below->s0 - a->s0) * fy;
		_st[1] = a->t0 + (right->t0 - a->t0) * fx + (below->t0 - a->t0) * fy;
		_st[2] = a->s1 + (right->s1 - a->s1) * fx + (below->s1 - a->s1) * fy;
		_st[3] = a->t1 + (right->t1 - a->t1) * fx + (below->t1 - a->t1) * fy;
	}
	return found;
}

static f32 held(f32 _v, f32 _a, f32 _b)
{
	const f32 low = _a < _b ? _a : _b, high = _a < _b ? _b : _a;
	return _v < low ? low : _v > high ? high : _v;
}

int main(void)
{
	static const f32 steps[] = { 1.0f, 1.0f, 0.5f, 0.25f, 0.8125f, 1.5f, 2.0f, 4.0f, 7.0f };
	static gDPTile tiles[2];
	static gli_tex tex[2];
	const gli_tex *texs[2];
	RectVertex v[4], whole[6], parts[GLI_TEXRECT_BOUNDS_VERTICES];
	const f32 scale[2] = { 1.0f / 64.0f, 1.0f / 64.0f };
	u32 n, round, cut = 0, failures = 0;

	gDP.colorImage.width = 64;
	VI.width = 64;
	for (round = 0; round < 20000 && failures < 10; ++round) {
		gli_texrect_params p;
		const f32 res = (f32)(1 + rnd(5));
		const int filtered = (int)rnd(2);
		f32 rdp[2], length[2], first[2][2], last[2][2];
		u32 t, k, px, py;

		memset(&p, 0, sizeof(p));
		p.ulx = (f32)rnd(80) / 4.0f;
		p.uly = (f32)rnd(80) / 4.0f;
		p.lrx = p.ulx + 1.0f + (f32)rnd(60) / 4.0f;
		p.lry = p.uly + 1.0f + (f32)rnd(60) / 4.0f;
		p.s = (s16)((rnd(2) ? rnd(64) * 32 : rnd(2048)));
		p.t = (s16)((rnd(2) ? rnd(64) * 32 : rnd(2048)));
		p.dsdx = steps[rnd(9)] * (rnd(4) ? 1.0f : -1.0f);
		p.dtdy = steps[rnd(9)] * (rnd(4) ? 1.0f : -1.0f);
		p.flip = (u8)(rnd(4) == 0);
		p.texrectCmd = 1;
		gDP.otherMode.textureFilter = filtered ? G_TF_BILERP : G_TF_POINT;
		gDP.otherMode.cycleType = 0;
		for (t = 0; t < 2; ++t) {
			tiles[t].shifts = t ? rnd(16) == 0 : 0;
			tiles[t].shiftt = t ? (rnd(16) == 0 ? 15 : 0) : 0;
			tiles[t].fuls = (f32)rnd(8);
			tiles[t].fult = (f32)rnd(8);
			gSP.textureTile[t] = &tiles[t];
			tex[t].width = tex[t].height = 32;
			tex[t].scaleS = tex[t].scaleT = 1.0f / 32.0f;
			texs[t] = t == 0 || rnd(2) ? &tex[t] : NULL;
		}
		gli_drawer_texrect_vertices(v, &p, texs, scale, res, 0, 1.0f);
		n = gli_drawer_texrect_bounds(parts, v, &p, texs, res);
		if (n == 0)
			continue;
		++cut;
		if (n % 6 != 0 || n > GLI_TEXRECT_BOUNDS_VERTICES || res <= 1.0f) {
			printf("FAIL: %u vertices at %g\n", n, res);
			++failures;
			continue;
		}
		whole[0] = v[0]; whole[1] = v[1]; whole[2] = v[2];
		whole[3] = v[1]; whole[4] = v[2]; whole[5] = v[3];

		/* what the RDP's first and last pixels read, as a GPU has it */
		length[0] = p.lrx - p.ulx;
		length[1] = p.lry - p.uly;
		for (t = 0; t < 2; ++t) {
			for (k = 0; k < 2; ++k) { /* S, T */
				const int across = (k == 0) != (p.flip != 0);
				const f32 ul = across ? p.ulx : p.uly, lr = across ? p.lrx : p.lry;
				const u32 sh = k ? tiles[t].shiftt : tiles[t].shifts;
				const f32 sc = sh == 1 ? 0.5f : sh == 15 ? 2.0f : 1.0f;
				const s16 c = k ? p.t : p.s;
				const f32 step = (k ? p.dtdy : p.dsdx) * sc;
				f32 from = (f32)(sh == 1 ? c >> 1 : (s16)(c * (sh == 15 ? 2 : 1))) / 32.0f - (k ? tiles[t].fult : tiles[t].fuls);
				first[t][k] = from + ((f32)ceil(ul) - ul) * step;
				last[t][k] = from + ((f32)ceil(lr) - 1.0f - ul) * step;
				if (!filtered) {
					first[t][k] = (f32)floor(first[t][k]);
					last[t][k] = (f32)floor(last[t][k]);
				}
				first[t][k] += 0.5f;
				last[t][k] += 0.5f;
			}
		}
		for (py = 0; (f32)py < length[1] * res && failures < 10; ++py) {
			for (px = 0; (f32)px < length[0] * res; ++px) {
				f32 was[4], is[4];
				rdp[0] = p.ulx + ((f32)px + 0.5f) / res;
				rdp[1] = p.uly + ((f32)py + 0.5f) / res;
				if (rdp[0] >= p.lrx - 0.01f || rdp[1] >= p.lry - 0.01f)
					continue;
				rdp[0] = rdp[0] * 2.0f * scale[0] - 1.0f;
				rdp[1] = rdp[1] * 2.0f * scale[1] - 1.0f;
				at(whole, 6, rdp[0], rdp[1], was);
				if (at(parts, n, rdp[0], rdp[1], is) != 1) {
					printf("FAIL: round %u: pixel %u, %u is not in one part\n", round, px, py);
					++failures;
					break;
				}
				for (k = 0; k < 4; ++k) {
					const f32 a = is[k] * 32.0f, b = was[k] * 32.0f;
					f32 want = b;
					if (texs[k / 2] == NULL)
						continue;
					want = held(b, first[k / 2][k & 1], last[k / 2][k & 1]);
					/* one that is not filtered: the texel */
					if (filtered ? fabs(a - want) > 0.13f : fabs(a - b) > 0.02f && fabs(floor(a) - floor(want)) > 0) {
						printf("FAIL: round %u: pixel %u, %u of %g: %c%u is %g, not %g (it was %g)\n", round, px, py, res,
							k & 1 ? 'T' : 'S', k / 2, a, want, b);
						++failures;
						break;
					}
				}
				if (k < 4)
					break;
			}
		}
	}
	if (cut < 5000) {
		printf("FAIL: only %u cut\n", cut);
		++failures;
	}
	if (failures == 0)
		printf("GLideN64 texture rectangles' bounds: ok\n");
	return failures != 0;
}
