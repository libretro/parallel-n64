/* The RDP's coverage, for the renderers that keep none (rdp_coverage.h).
 * C89. The arithmetic follows angrylion's (n64video/rdp blender.c and
 * fbuffer.c). */
#include "rdp_coverage.h"

/* set_other_modes' low word */
#define OM_ALPHA_COMPARE  0x0001u
#define OM_Z_COMPARE      0x0010u
#define OM_IMAGE_READ     0x0040u
#define OM_COLOR_ON_CVG   0x0080u
#define OM_FORCE_BLEND    0x4000u
/* the first cycle's blender inputs: P (2a), A (1b), M (2a), B (2b) */
#define BL_P(l) (((l) >> 30) & 3u)
#define BL_A(l) (((l) >> 26) & 3u)
#define BL_M(l) (((l) >> 22) & 3u)
#define BL_B(l) (((l) >> 18) & 3u)
#define BL_CLR_IN  0u
#define BL_CLR_BL  2u
#define BL_ZERO    3u  /* as A */
#define BL_A_MEM   1u  /* as B */
#define BL_ONE     2u  /* as B */

/* RDRAM keeps each 32-bit word in host order */
static void write8(uint8_t *_rdram, uint32_t _size, uint32_t _addr, uint8_t _v)
{
	if (_addr < _size)
		_rdram[_addr ^ 3] = _v;
}

static void write16(uint8_t *_rdram, uint32_t _size, uint32_t _addr, uint16_t _v)
{
	if (_addr + 1 < _size) {
		_rdram[_addr ^ 3] = (uint8_t)(_v >> 8);
		_rdram[(_addr + 1) ^ 3] = (uint8_t)_v;
	}
}

static void write32(uint8_t *_rdram, uint32_t _size, uint32_t _addr, uint32_t _v)
{
	write16(_rdram, _size, _addr, (uint16_t)(_v >> 16));
	write16(_rdram, _size, _addr + 2, (uint16_t)_v);
}

int rdpcvg_draws_coverage(uint32_t _l)
{
	return (_l & OM_FORCE_BLEND) != 0 && (_l & OM_IMAGE_READ) != 0 &&
		BL_A(_l) == BL_ZERO && BL_M(_l) == BL_CLR_BL && BL_B(_l) == BL_A_MEM;
}

void rdpcvg_fill(uint8_t *_rdram, uint32_t _rdramSize, uint32_t _address, uint32_t _width,
		uint32_t _size, int32_t _ulx, int32_t _uly, int32_t _lrx, int32_t _lry, uint32_t _rgb)
{
	/* Memory alpha of full coverage is 0xe0, which as the blender's B is
	 * 31 and multiplies by 32: the blend color, whole. Coverage written
	 * back is full: the 16-bit alpha bit, the 32-bit alpha's top three. */
	const uint32_t r = (_rgb >> 16) & 0xff, g = (_rgb >> 8) & 0xff, b = _rgb & 0xff;
	const uint16_t c16 = (uint16_t)(((r >> 3) << 11) | ((g >> 3) << 6) | ((b >> 3) << 1) | 1);
	const uint32_t c32 = (r << 24) | (g << 16) | (b << 8) | 0xe0;
	int32_t x, y;
	if (_ulx < 0)
		_ulx = 0;
	if (_uly < 0)
		_uly = 0;
	if (_lrx > (int32_t)_width)
		_lrx = (int32_t)_width;
	for (y = _uly; y < _lry; ++y) {
		const uint32_t row = (uint32_t)y * _width;
		for (x = _ulx; x < _lrx; ++x) {
			const uint32_t px = row + (uint32_t)x;
			if (_size == 2)
				write16(_rdram, _rdramSize, _address + (px << 1), c16);
			else if (_size == 3)
				write32(_rdram, _rdramSize, _address + (px << 2), c32);
			else if (_size == 1)
				write8(_rdram, _rdramSize, _address + px, (uint8_t)(((_address + px) & 1) ? g : r));
		}
	}
}

/* a 5-bit channel widened as the texture unit widens it */
static uint32_t widen5(uint32_t _c)
{
	return (_c << 3) | (_c >> 2);
}

void rdpcvg_texrect_8(uint8_t *_rdram, uint32_t _rdramSize, uint32_t _address, uint32_t _width,
		int32_t _ulx, int32_t _uly, int32_t _lrx, int32_t _lry, int32_t _s, int32_t _t,
		int32_t _step, const rdpcvg_tile *_tile)
{
	int32_t x, y;
	if (_tile->width == 0 || _tile->height == 0)
		return;
	if (_ulx < 0) {
		_s -= _ulx;
		_ulx = 0;
	}
	if (_uly < 0) {
		_t -= _uly;
		_uly = 0;
	}
	if (_lrx > (int32_t)_width)
		_lrx = (int32_t)_width;
	for (y = _uly; y < _lry; ++y) {
		int32_t t = _t + (y - _uly);
		const uint32_t row = (uint32_t)y * _width;
		uint32_t line, swap;
		if (t < 0)
			t = 0;
		if (t >= (int32_t)_tile->height)
			t = (int32_t)_tile->height - 1;
		line = (_tile->first + _tile->line * (uint32_t)t) << 3;
		/* an odd line has its 32-bit words swapped */
		swap = (uint32_t)(t & 1) << 2;
		for (x = _ulx; x < _lrx; ++x) {
			const int32_t along = x - _ulx;
			int32_t s = _s + (along >> 3) * _step + (along & 7);
			const uint32_t addr = _address + row + (uint32_t)x;
			uint32_t c, at;
			if (s < 0)
				s = 0;
			if (s >= (int32_t)_tile->width)
				s = (int32_t)_tile->width - 1;
			if (_tile->size == 1)
				c = _tile->tmem[(line + ((uint32_t)s ^ swap)) & 0xfff];
			else {
				at = (line + (((uint32_t)s << 1) ^ swap)) & 0xffe;
				c = _tile->tmem[at];
				if (_tile->format != 3)
					c = widen5((addr & 1) ? ((c & 7) << 2) | (_tile->tmem[at + 1] >> 6) : c >> 3);
			}
			write8(_rdram, _rdramSize, addr, (uint8_t)c);
		}
	}
}

int32_t rdpcvg_texel_copy(uint32_t _cycleType, uint32_t _l, uint32_t _mulRgb1, uint32_t _addRgb1, uint32_t _ciSize,
		const rdpcvg_tile *_tile, int _tlut, double _dsdx, double _dtdy, int _flip)
{
	if (_ciSize != 1 || _tlut || _dtdy != 1.0 || _flip)
		return 0;
	if (_cycleType == 2)
		return _tile->size == 1 && _dsdx >= 1.0 && _dsdx == (double)(int32_t)_dsdx ? (int32_t)_dsdx : 0;
	if (_cycleType != 0 || _dsdx != 1.0)
		return 0;
	if (_tile->size == 2 ? (_tile->format != 0 && _tile->format != 3) :
			(_tile->size != 1 || (_tile->format != 2 && _tile->format != 4)))
		return 0;
	if ((_l & (OM_IMAGE_READ | OM_ALPHA_COMPARE | OM_Z_COMPARE | OM_COLOR_ON_CVG)) != 0 || BL_P(_l) != BL_CLR_IN)
		return 0;
	/* an opaque surface's blend is the pixel's own color: by nothing, and by one */
	if ((_l & OM_FORCE_BLEND) != 0 && (BL_A(_l) != BL_ZERO || BL_M(_l) != BL_CLR_IN || BL_B(_l) != BL_ONE))
		return 0;
	/* one cycle reads the second cycle's combiner: TEXEL0 added to a
	 * product by zero */
	return _mulRgb1 >= 16 && _addRgb1 == 1 ? 8 : 0;
}
