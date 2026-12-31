/* test_rdp_coverage -- the RDP's coverage written for the renderers that keep
 * none (Graphics/rdp_coverage.h).
 *
 * Ocarina of Time, pausing, draws its frame buffer's coverage with the
 * blender (G_RM_VISCVG), copies it into an 8-bit image with a texture
 * rectangle, and filters on the CPU each pixel that image calls partly
 * covered. This holds the modes that draw coverage told from those that do
 * not, the coverage rectangle to the blend color and full coverage in each
 * pixel size, the copy to the texel's red at an even address and green at an
 * odd one, clamped to the tile, and the copy told from other rectangles.
 *
 * Others copy texels of 8 bits into such an image, and draw with it.
 *
 *   ./test_rdp_coverage
 */
#include <stdio.h>
#include <string.h>

#include "rdp_coverage.h"

static int failures;

static void check(int _ok, const char *_what)
{
	if (!_ok) {
		printf("FAIL: %s\n", _what);
		failures++;
	}
}

#define RDRAM_SIZE 0x1000
static uint8_t rdram[RDRAM_SIZE];

/* a byte as the CPU reads it: RDRAM words are in host order */
static uint8_t rd8(uint32_t _a)
{
	return rdram[_a ^ 3];
}

static uint16_t rd16(uint32_t _a)
{
	return (uint16_t)((rd8(_a) << 8) | rd8(_a + 1));
}

static uint32_t rd32(uint32_t _a)
{
	return ((uint32_t)rd16(_a) << 16) | rd16(_a + 2);
}

/* G_RM_VISCVG in one cycle, as Ocarina of Time sets it */
#define VISCVG 0x0fa54044u

static void test_modes(void)
{
	check(rdpcvg_draws_coverage(VISCVG), "G_RM_VISCVG draws coverage");
	check(!rdpcvg_draws_coverage(VISCVG & ~0x4000u), "not without forced blending");
	check(!rdpcvg_draws_coverage(VISCVG & ~0x40u), "not without reading memory");
	check(!rdpcvg_draws_coverage((VISCVG & ~(3u << 26)) | (2u << 26)), "not with the pixel's color as A");
	check(!rdpcvg_draws_coverage((VISCVG & ~(3u << 22)) | (1u << 22)), "not with memory color as M");
	check(!rdpcvg_draws_coverage((VISCVG & ~(3u << 18)) | (3u << 18)), "not with B other than memory alpha");
	/* G_RM_OPA_SURF, the most common mode */
	check(!rdpcvg_draws_coverage(0x0f0a4000u), "an opaque surface draws none");
	check(RDPCVG_MAY_DRAW_COVERAGE(VISCVG), "the inline test lets G_RM_VISCVG through");
	check(!RDPCVG_MAY_DRAW_COVERAGE(VISCVG & ~0x4000u) && !RDPCVG_MAY_DRAW_COVERAGE(VISCVG & ~0x40u) &&
		!RDPCVG_MAY_DRAW_COVERAGE(0x0f0a4000u), "and stops modes without forced blending or memory reads");
}

static void test_fill(void)
{
	memset(rdram, 0x55, sizeof(rdram));
	/* 16-bit, 8 wide, from (1,1) to but not through (3,2) */
	rdpcvg_fill(rdram, RDRAM_SIZE, 0x100, 8, 2, 1, 1, 3, 2, 0xffffff);
	check(rd16(0x100 + (8 + 1) * 2) == 0xffff && rd16(0x100 + (8 + 2) * 2) == 0xffff,
		"16-bit white with full coverage is 0xffff");
	check(rd16(0x100 + (8 + 0) * 2) == 0x5555 && rd16(0x100 + (8 + 3) * 2) == 0x5555 &&
		rd16(0x100 + 1 * 2) == 0x5555 && rd16(0x100 + (16 + 1) * 2) == 0x5555,
		"nothing outside the rectangle");
	rdpcvg_fill(rdram, RDRAM_SIZE, 0x200, 8, 2, 0, 0, 1, 1, 0x804020);
	check(rd16(0x200) == ((0x10 << 11) | (0x08 << 6) | (0x04 << 1) | 1), "16-bit channels are their top five bits");

	rdpcvg_fill(rdram, RDRAM_SIZE, 0x300, 4, 3, 0, 0, 2, 1, 0x123456);
	check(rd32(0x300) == 0x123456e0u && rd32(0x304) == 0x123456e0u && rd32(0x308) == 0x55555555u,
		"32-bit: the color and the top three coverage bits of alpha");

	rdpcvg_fill(rdram, RDRAM_SIZE, 0x400, 4, 1, 0, 0, 4, 1, 0xa0b0c0);
	check(rd8(0x400) == 0xa0 && rd8(0x401) == 0xb0 && rd8(0x402) == 0xa0 && rd8(0x403) == 0xb0,
		"8-bit: red at an even address, green at an odd one");

	memset(rdram, 0x55, sizeof(rdram));
	rdpcvg_fill(rdram, RDRAM_SIZE, 0x100, 4, 2, -2, -1, 6, 1, 0xffffff);
	check(rd16(0x100) == 0xffff && rd16(0x106) == 0xffff && rd16(0x108) == 0x5555,
		"clipped to the image's first row and width");
	rdpcvg_fill(rdram, RDRAM_SIZE, RDRAM_SIZE - 2, 4, 2, 0, 0, 4, 4, 0xffffff);
	check(rd16(RDRAM_SIZE - 2) == 0xffff, "the last word of RDRAM written, none past it");
}

static uint8_t tmem[0x1000];

/* the bytes @_v at 64 bits @_at of TMEM; an odd line's words are swapped */
static void line_of(uint32_t _at, int _odd, const uint8_t *_v)
{
	uint32_t i;
	for (i = 0; i < 8; ++i)
		tmem[((_at << 3) & 0xfff) + (i ^ (_odd ? 4 : 0))] = _v[i];
}

static rdpcvg_tile tile_of(uint32_t _size, uint32_t _format, uint32_t _width, uint32_t _height)
{
	rdpcvg_tile tile;
	tile.tmem = tmem;
	tile.first = 5;
	tile.line = 1;
	tile.size = _size;
	tile.format = _format;
	tile.width = _width;
	tile.height = _height;
	return tile;
}

static void test_texrect(void)
{
	static const uint8_t a[8] = { 0x00, 0xf1, 0x10, 0xf2, 0x20, 0xf3, 0x30, 0xf4 };
	static const uint8_t b[8] = { 0x01, 0xf5, 0x11, 0xf6, 0x21, 0xf7, 0x31, 0xf8 };
	static const uint8_t c[8] = { 0xfc, 0x00, 0x04, 0x00, 0, 0, 0, 0 };
	rdpcvg_tile tile = tile_of(2, 3, 4, 2);
	uint32_t i;
	line_of(5, 0, a);
	line_of(6, 1, b);

	memset(rdram, 0x55, sizeof(rdram));
	/* 16-bit IA, the first byte the intensity */
	rdpcvg_texrect_8(rdram, RDRAM_SIZE, 0x100, 8, 0, 0, 4, 2, 0, 0, 8, &tile);
	check(rd8(0x100) == 0x00 && rd8(0x101) == 0x10 && rd8(0x103) == 0x30 && rd8(0x108) == 0x01 && rd8(0x10b) == 0x31,
		"IA: the intensity, one texel a pixel, a row a line, an odd one's words swapped");
	check(rd8(0x104) == 0x55 && rd8(0x110) == 0x55, "nothing past the rectangle");

	/* clamped to the tile: s from 2 for 4 pixels gives 2, 3, 3, 3 */
	rdpcvg_texrect_8(rdram, RDRAM_SIZE, 0x200, 8, 0, 0, 4, 3, 2, 1, 8, &tile);
	check(rd8(0x200) == 0x21 && rd8(0x201) == 0x31 && rd8(0x203) == 0x31 && rd8(0x210) == 0x21,
		"clamped to the tile's width and height");

	/* starting left of the image: the texels move along */
	rdpcvg_texrect_8(rdram, RDRAM_SIZE, 0x300, 8, -1, 0, 2, 1, 0, 0, 8, &tile);
	check(rd8(0x300) == 0x10 && rd8(0x301) == 0x20 && rd8(0x302) == 0x55, "clipped on the left, texels from the next");

	/* 8 bits: as they are */
	tile = tile_of(1, 2, 8, 2);
	rdpcvg_texrect_8(rdram, RDRAM_SIZE, 0x500, 16, 0, 0, 8, 2, 0, 0, 8, &tile);
	for (i = 0; i < 8; ++i)
		check(rd8(0x500 + i) == a[i] && rd8(0x510 + i) == b[i], "8 bits: the texel");
	/* eight pixels, then the next eight from four texels on */
	rdpcvg_texrect_8(rdram, RDRAM_SIZE, 0x600, 16, 0, 0, 12, 1, 0, 0, 4, &tile);
	check(rd8(0x607) == a[7] && rd8(0x608) == a[4] && rd8(0x60b) == a[7], "a step of four: eight texels, and four over again");
	/* TMEM's end goes on at its start */
	tile.first = 0x1ff;
	line_of(0x200, 1, b);
	rdpcvg_texrect_8(rdram, RDRAM_SIZE, 0x700, 8, 0, 1, 8, 2, 0, 1, 8, &tile);
	check(rd8(0x708) == b[0] && rd8(0x70f) == b[7], "past TMEM's end at its start");

	/* RGBA: red and green widened from five bits */
	line_of(5, 0, c);
	tile = tile_of(2, 0, 2, 1);
	rdpcvg_texrect_8(rdram, RDRAM_SIZE, 0x400, 8, 0, 0, 2, 1, 0, 0, 8, &tile);
	check(rd8(0x400) == 0xff && rd8(0x401) == 0x84, "RGBA: red at an even address, green at an odd one, widened");

	memset(rdram, 0x55, sizeof(rdram));
	tile.width = 0;
	rdpcvg_texrect_8(rdram, RDRAM_SIZE, 0x100, 8, 0, 0, 4, 2, 0, 0, 8, &tile);
	check(rd8(0x100) == 0x55, "an empty tile copies nothing");
	tile = tile_of(1, 2, 8, 2);
	rdpcvg_texrect_8(rdram, RDRAM_SIZE, RDRAM_SIZE - 4, 8, 0, 0, 8, 2, 0, 0, 8, &tile);
	check(rd8(RDRAM_SIZE - 1) == c[3], "up to RDRAM's end, and not past it");
}

/* rdpcvg_texel_copy into @_ci of a tile of @_size and @_format */
static int32_t copies(uint32_t _cycle, uint32_t _l, uint32_t _mul, uint32_t _add, uint32_t _ci, uint32_t _size, uint32_t _format,
		double _dsdx, double _dtdy)
{
	const rdpcvg_tile tile = tile_of(_size, _format, 8, 8);
	check(rdpcvg_texel_copy(_cycle, _l, _mul, _add, _ci, &tile, 0, _dsdx, _dtdy, 1) == 0, "not flipped");
	check(rdpcvg_texel_copy(_cycle, _l, _mul, _add, _ci, &tile, 1, _dsdx, _dtdy, 0) == 0, "not by a palette");
	return rdpcvg_texel_copy(_cycle, _l, _mul, _add, _ci, &tile, 0, _dsdx, _dtdy, 0);
}

static void test_copy(void)
{
	/* Ocarina of Time's copy: 1 cycle, unblended, TEXEL0 */
	const uint32_t l = 0x0f0a0004u;
	check(copies(0, l, 31, 1, 1, 2, 3, 1.0, 1.0) == 8, "the coverage copy");
	check(copies(0, l, 16, 1, 1, 2, 0, 1.0, 1.0) == 8, "from RGBA too, by zero of any code past 15");
	check(copies(0, l, 31, 1, 1, 1, 2, 1.0, 1.0) == 8 && copies(0, l, 31, 1, 1, 1, 4, 1.0, 1.0) == 8, "from 8 bits of CI and I");
	check(copies(0, l | 0x4000u, 31, 1, 1, 2, 3, 1.0, 1.0) == 8, "an opaque surface's blending is none");
	check(!copies(1, l, 31, 1, 1, 2, 3, 1.0, 1.0), "not in two cycles");
	check(!copies(0, l, 31, 1, 2, 2, 3, 1.0, 1.0), "not into a 16-bit image");
	check(!copies(0, l, 31, 1, 1, 1, 3, 1.0, 1.0), "not from 8 bits of IA");
	check(!copies(0, l, 31, 1, 1, 2, 2, 1.0, 1.0), "not from 16 bits of CI");
	check(!copies(0, l, 31, 1, 1, 0, 4, 1.0, 1.0) && !copies(0, l, 31, 1, 1, 3, 0, 1.0, 1.0), "nor from 4 bits or 32");
	check(!copies(0, l, 31, 1, 1, 2, 3, 0.5, 1.0), "not scaled across");
	check(!copies(0, l, 31, 1, 1, 2, 3, 1.0, 2.0), "not scaled down");
	check(!copies(0, (l | 0x4000u) & ~(3u << 26), 31, 1, 1, 2, 3, 1.0, 1.0), "not blended by an alpha");
	check(!copies(0, l | 0x4000u | 1u << 22, 31, 1, 1, 2, 3, 1.0, 1.0), "nor with memory");
	check(!copies(0, l | 0x40u, 31, 1, 1, 2, 3, 1.0, 1.0), "not reading memory");
	check(!copies(0, l | 0x1u, 31, 1, 1, 2, 3, 1.0, 1.0), "not alpha compared");
	check(!copies(0, l | 0x10u, 31, 1, 1, 2, 3, 1.0, 1.0), "not depth compared");
	check(!copies(0, l | 0x80u, 31, 1, 1, 2, 3, 1.0, 1.0), "not color on coverage");
	check(!copies(0, l | (1u << 30), 31, 1, 1, 2, 3, 1.0, 1.0), "not with P other than the pixel's color");
	check(!copies(0, l, 15, 1, 1, 2, 3, 1.0, 1.0), "not multiplied by something");
	check(!copies(0, l, 31, 4, 1, 2, 3, 1.0, 1.0), "not adding shade");
	/* the copy cycle: whatever the combiner and the blender */
	check(copies(2, 0, 0, 0, 1, 1, 3, 8.0, 1.0) == 8 && copies(2, 0, 0, 0, 1, 1, 2, 4.0, 1.0) == 4, "copied, by its step");
	check(!copies(2, 0, 0, 0, 1, 2, 0, 4.0, 1.0) && !copies(2, 0, 0, 0, 2, 1, 2, 4.0, 1.0), "8 bits to 8 bits alone");
	check(!copies(2, 0, 0, 0, 1, 1, 2, -4.0, 1.0) && !copies(2, 0, 0, 0, 1, 1, 2, 4.5, 1.0), "not backwards, nor by half a texel");
	check(!copies(3, 0, 0, 0, 1, 1, 2, 1.0, 1.0), "not in the fill cycle");
}

int main(void)
{
	test_modes();
	test_fill();
	test_texrect();
	test_copy();
	if (failures) {
		printf("%d failed\n", failures);
		return 1;
	}
	printf("rdp coverage: ok\n");
	return 0;
}
