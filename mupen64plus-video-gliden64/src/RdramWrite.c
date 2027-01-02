#include <math.h>

#include <retro_inline.h>

#if !defined(MSB_FIRST) && (defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2))
#define RDRAM_WRITE_SSE2 1
#include <emmintrin.h>
#elif !defined(MSB_FIRST) && (defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(_M_ARM64))
#define RDRAM_WRITE_NEON 1
#include <arm_neon.h>
#endif

#include "Types.h"
#include "N64.h"
#include "GBI.h"
#include "VI.h"
#include "gli_textures.h"
#include "gli_rdram_write.h"

/* One loop per format with its conversion inlined, so a pixel costs no
 * call. A copy starting mid-row writes the rest of that row first; an
 * odd start backs up a pixel to keep the swapped pairs whole */
#define WRITE_BODY(TSrc, TDst, XOR, TEST, CONV) \
	TDst *dst = (TDst *)(RDRAM + _w->startAddress); \
	u32 numPixels = _w->numPixels; \
	u32 chunkStart = ((_w->startAddress - _w->bufferAddress) >> (_w->size - 1)) % _w->width; \
	u32 numStored = 0, y = 0, dsty = 0, x; \
	TSrc c; \
	if (chunkStart % 2 != 0) { \
		--chunkStart; \
		--dst; \
		++numPixels; \
	} \
	if (chunkStart > 0) { \
		for (x = chunkStart; x < _w->width; ++x) { \
			c = _src[x]; \
			if (c != (TEST)) \
				dst[numStored ^ (XOR)] = CONV(c); \
			++numStored; \
		} \
		++y; \
		dst += numStored; \
	} \
	for (; y < _w->height; ++y) { \
		for (x = 0; x < _w->width && numStored < numPixels; ++x) { \
			c = _src[x + y * _w->srcStride]; \
			if (c != (TEST)) \
				dst[(x + dsty * _w->width) ^ (XOR)] = CONV(c); \
			++numStored; \
		} \
		++dsty; \
	}

#define DEFINE_WRITE(name, TSrc, TDst, XOR, TEST, CONV) \
void name(const TSrc *_src, const gli_rdram_write *_w) \
{ \
	WRITE_BODY(TSrc, TDst, XOR, TEST, CONV) \
}

typedef union
{
	struct
	{
		u8 r, g, b, a;
	} c;
	u32 raw;
} rgba_px;

static INLINE u32 to_rgba32(u32 _c)
{
	rgba_px p;
	p.raw = _c;
	return ((u32)p.c.r << 24) | ((u32)p.c.g << 16) | ((u32)p.c.b << 8) | p.c.a;
}

static INLINE u16 to_rgba16(u32 _c)
{
	rgba_px p;
	p.raw = _c;
	return (u16)(((p.c.r >> 3) << 11) | ((p.c.g >> 3) << 6) | ((p.c.b >> 3) << 1) | (p.c.a == 0 ? 0 : 1));
}

#define TO_R8(c) (c)

/* the RDP's (its dither.c in angrylion): by the pixel's row, then its column */
static const u8 dither_patterns[2][16] = {
	{ 0, 4, 1, 5, 4, 0, 5, 1, 3, 7, 2, 6, 7, 3, 6, 2 },
	{ 0, 6, 1, 7, 4, 2, 5, 3, 3, 5, 2, 4, 7, 1, 6, 0 }
};

/* a color of 8 bits in 5, by each of the pattern's eight */
static u8 dithered[8][256];

static void make_dithered(void)
{
	u32 d, c;
	if (dithered[0][255] != 0)
		return;
	/* c * 31 / 255, up from what the pattern has: never within 24 of 255 of one, as a
	 * color that came from 5 bits (v << 3 | v >> 2) is that far off v at most */
	for (d = 0; d < 8; ++d)
		for (c = 0; c < 256; ++c)
			dithered[d][c] = (u8)((c * 31 + 24 + (7 - d) * 29) / 255);
}

static INLINE u16 to_rgba16_by(u32 _c, const u8 *_to5)
{
	rgba_px p;
	p.raw = _c;
	return (u16)((_to5[p.c.r] << 11) | (_to5[p.c.g] << 6) | (_to5[p.c.b] << 1) | (p.c.a == 0 ? 0 : 1));
}

u16 gli_depth_to_n64(f32 _z)
{
	static const u16 *zLUT = NULL;
	u32 idx = 0x3FFFF;
	if (zLUT == NULL)
		zLUT = gli_depth_zlut();
	if (_z < 0.0f) {
		idx = 0;
	} else if (_z < 1.0f) {
		u32 v;
		_z *= 262144.0f;
		v = (u32)(f32)floor((double)(_z + 0.5f));
		idx = v < 0x3FFFFU ? v : 0x3FFFFU;
	}
	return zLUT[idx];
}

DEFINE_WRITE(gli_rdram_write_rgba32, u32, u32, 0, 0, to_rgba32)

/* @n pixels of a row, the first at @at of @dst: not those nothing was drawn to */
static void row_rgba16(const u32 *_src, u16 *_dst, u32 _at, u32 _n)
{
	u32 x = 0, c;

	if ((_at & 1) != 0 && _n != 0) {
		if (_src[0] != 0)
			_dst[_at ^ 1] = to_rgba16(_src[0]);
		x = 1;
	}
	while (x < _n) {
		const u32 end = _n - x < 8 ? _n : x + 8;
#if defined(RDRAM_WRITE_SSE2)
		if (end - x == 8) {
			const __m128i r = _mm_set1_epi32(0xF8), g = _mm_set1_epi32(0xF800), b = _mm_set1_epi32(0xF80000);
			const __m128i zero = _mm_setzero_si128(), one = _mm_set1_epi32(1);
			__m128i lo = _mm_loadu_si128((const __m128i *)(_src + x));
			__m128i hi = _mm_loadu_si128((const __m128i *)(_src + x + 4));
			if (_mm_movemask_epi8(_mm_or_si128(_mm_cmpeq_epi32(lo, zero), _mm_cmpeq_epi32(hi, zero))) == 0) {
#define TO_16(v) _mm_or_si128( \
	_mm_or_si128(_mm_slli_epi32(_mm_and_si128(v, r), 8), _mm_srli_epi32(_mm_and_si128(v, g), 5)), \
	_mm_or_si128(_mm_srli_epi32(_mm_and_si128(v, b), 18), _mm_andnot_si128(_mm_cmpeq_epi32(_mm_srli_epi32(v, 24), zero), one)))
				lo = TO_16(lo);
				hi = TO_16(hi);
#undef TO_16
				/* (packed as signed: their sign is their upper bit) */
				lo = _mm_srai_epi32(_mm_slli_epi32(lo, 16), 16);
				hi = _mm_srai_epi32(_mm_slli_epi32(hi, 16), 16);
				lo = _mm_packs_epi32(lo, hi);
				lo = _mm_shufflehi_epi16(_mm_shufflelo_epi16(lo, 0xB1), 0xB1);
				_mm_storeu_si128((__m128i *)(_dst + _at + x), lo);
				x = end;
				continue;
			}
		}
#elif defined(RDRAM_WRITE_NEON)
		if (end - x == 8) {
			const uint8x8x4_t v = vld4_u8((const uint8_t *)(_src + x));
			const uint8x8_t none = vceq_u8(vorr_u8(vorr_u8(v.val[0], v.val[1]), vorr_u8(v.val[2], v.val[3])), vdup_n_u8(0));
			if (vget_lane_u64(vreinterpret_u64_u8(none), 0) == 0) {
				uint16x8_t to = vshll_n_u8(v.val[0], 8);
				to = vsriq_n_u16(to, vshll_n_u8(v.val[1], 8), 5);
				to = vsriq_n_u16(to, vshll_n_u8(v.val[2], 8), 10);
				to = vsriq_n_u16(to, vshll_n_u8(vtst_u8(v.val[3], v.val[3]), 8), 15);
				vst1q_u16(_dst + _at + x, vrev32q_u16(to));
				x = end;
				continue;
			}
		}
#endif
		for (; x < end; ++x) {
			c = _src[x];
			if (c != 0)
				_dst[(_at + x) ^ 1] = to_rgba16(c);
		}
	}
}

/* (WRITE_BODY's, a row at a time) */
void gli_rdram_write_rgba16(const u32 *_src, const gli_rdram_write *_w)
{
	u16 *dst = (u16 *)(RDRAM + _w->startAddress);
	u32 numPixels = _w->numPixels;
	u32 chunkStart = ((_w->startAddress - _w->bufferAddress) >> (_w->size - 1)) % _w->width;
	u32 numStored = 0, y = 0, dsty = 0;
	if (chunkStart % 2 != 0) {
		--chunkStart;
		--dst;
		++numPixels;
	}
	if (chunkStart > 0) {
		numStored = _w->width - chunkStart;
		row_rgba16(_src + chunkStart, dst, 0, numStored);
		++y;
		dst += numStored;
	}
	for (; y < _w->height && numStored < numPixels; ++y, ++dsty) {
		const u32 n = numPixels - numStored < _w->width ? numPixels - numStored : _w->width;
		row_rgba16(_src + y * _w->srcStride, dst, dsty * _w->width, n);
		numStored += n;
	}
}

void gli_rdram_write_rgba16_dithered(const u32 *_src, const gli_rdram_write *_w, int _magicSquare)
{
	const u8 *pattern = dither_patterns[_magicSquare != 0];
	/* the picture's row, not the copy's: its parts are one pattern */
	const u32 row = ((_w->startAddress - _w->bufferAddress) >> (_w->size - 1)) / _w->width;
	make_dithered();
#define TO_DITHERED(c) to_rgba16_by(c, dithered[pattern[((row + y) & 3) << 2 | (x & 3)]])
	{
		WRITE_BODY(u32, u16, 1, 0, TO_DITHERED)
	}
#undef TO_DITHERED
}

DEFINE_WRITE(gli_rdram_write_r8, u8, u8, 3, 0, TO_R8)
DEFINE_WRITE(gli_rdram_write_depth, f32, u16, 1, 2.0f, gli_depth_to_n64)

void gli_rdram_write_white(u32 _address, u32 _size)
{
	u32 x, y;
	if (_size == G_IM_SIZ_32b) {
		u32 *dst = (u32 *)(RDRAM + _address);
		for (y = 0; y < VI.height; ++y)
			for (x = 0; x < VI.width; ++x)
				dst[x + y * VI.width] = 0xFFFFFFFF;
	} else {
		u16 *dst = (u16 *)(RDRAM + _address);
		for (y = 0; y < VI.height; ++y)
			for (x = 0; x < VI.width; ++x)
				dst[(x + y * VI.width) ^ 1] = 0xFFFF;
	}
}
