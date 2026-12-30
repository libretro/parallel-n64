/* test_gliden64_depth_raster -- the depth GLideN64 draws into RDRAM.
 *
 * A steep triangle can go past the farthest depth there is before the edge it
 * is cut at, by the rounding of where it is and how it slopes. The sum went
 * round to a negative number, the nearest there is, and hid what a game draws
 * by that depth. It stays at the farthest, and at the nearest the other way;
 * in between each pixel is what the slope says.
 */
#include <stdio.h>
#include <string.h>

#include "../mupen64plus-video-gliden64/src/N64.h"
#include "../mupen64plus-video-gliden64/src/gDP.h"
#include "../mupen64plus-video-gliden64/src/DepthBufferRender/DepthBufferRender.h"

#define WIDTH 320
#define HEIGHT 40

struct gDPInfo gDP;
u8 *RDRAM;

static u32 memory[WIDTH * HEIGHT / 2];
static u16 lut[0x40000];
static int failures;

static void check(int _cond, const char *_what)
{
	if (_cond)
		return;
	++failures;
	printf("FAIL: %s\n", _what);
}

/* a square from (10, 4) to (210, 24), at @_z on its left */
static void square(int _z, int _dzdx, const char *_what)
{
	vertexi v[4];
	int x, y, off = 0, beside = 0;
	memset(memory, 0xff, sizeof(memory));
	v[0].x = v[1].x = 10 << 16;
	v[2].x = v[3].x = 210 << 16;
	v[0].y = v[3].y = 4 << 16;
	v[1].y = v[2].y = 24 << 16;
	v[0].z = v[1].z = _z;
	v[2].z = v[3].z = 0; /* (the slope is given) */
	gli_Rasterize(v, 4, _dzdx, lut, WIDTH);
	for (y = 0; y < HEIGHT; y++)
		for (x = 0; x < WIDTH; x++) {
			const u16 got = ((const u16 *)memory)[(x + y * WIDTH) ^ 1];
			if (x >= 10 && x < 210 && y >= 4 && y < 24) {
				double z = (double)_z + (double)_dzdx * (x - 10);
				z = z < 0.0 ? 0.0 : z > 2147483647.0 ? 2147483647.0 : z;
				off += got != lut[(unsigned)z >> 13];
			} else
				beside += got != 0xffff;
		}
	check(!off, _what);
	check(!beside, "nothing is drawn beside it");
}

/* a triangle with its corners as far apart in depth as can be */
static void corners(void)
{
	static const int lines[2] = { 5, 22 };
	vertexi v[3];
	int i;
	memset(memory, 0xff, sizeof(memory));
	v[0].x = v[1].x = 10 << 16;
	v[2].x = 210 << 16;
	v[0].y = v[2].y = 4 << 16;
	v[1].y = 24 << 16;
	v[0].z = v[2].z = -2147483647;
	v[1].z = 2147483647;
	gli_Rasterize(v, 3, 0, lut, WIDTH);
	for (i = 0; i < 2; i++) {
		double z = -2147483647.0 + 4294967294.0 * (lines[i] - 4) / 20.0;
		const u16 got = ((const u16 *)memory)[(10 + lines[i] * WIDTH) ^ 1];
		z = z < 0.0 ? 0.0 : z;
		check(got + 1 >= lut[(unsigned)z >> 13] && got <= lut[(unsigned)z >> 13] + 1, "between corners past both ends");
	}
}

int main(void)
{
	unsigned i;
	for (i = 0; i < 0x40000; i++)
		lut[i] = (u16)(i >> 3);
	RDRAM = (u8 *)memory;
	gDP.scissor.lrx = WIDTH;
	gDP.scissor.lry = HEIGHT;
	square(0x10000000, 1 << 21, "the depth the slope says");
	square(0x40000000, -(1 << 21), "and going nearer");
	square(0x70000000, 60042433, "past the farthest: it stays there");
	square(0x08000000, -60042433, "past the nearest: it stays there");
	corners();
	printf("gliden64 depth raster: %s\n", failures ? "FAILED" : "ok");
	return failures ? 1 : 0;
}
