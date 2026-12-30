#include <stdlib.h>
#include <memory.h>
#include <time.h>

#include <retro_miscellaneous.h>

#include "Common.h"
#include "Config.h"
#include "OpenGL.h"
#include "Textures.h"
#include "GBI.h"
#include "RSP.h"
#include "gDP.h"
#include "gSP.h"
#include "N64.h"
#include "convert.h"
#include "FrameBuffer.h"

#include "../../Graphics/RDP/rdp_yuv.h"
#include "../../Graphics/RDP/gDP_state.h"
#include "../../Graphics/image_convert.h"
#include "Hash.h"

#define FORMAT_NONE     0
#define FORMAT_I8       1
#define FORMAT_IA88     2
#define FORMAT_RGBA4444 3
#define FORMAT_RGBA5551 4
#define FORMAT_RGBA8888 5

#ifdef __GNUC__
# define likely(x) __builtin_expect((x),1)
# define unlikely(x) __builtin_expect((x),0)
# define prefetch(x, y) __builtin_prefetch((x),(y))
#else
# define likely(x) (x)
# define unlikely(x) (x)
# define prefetch(x, y)
#endif

/* a copy has 16 bits as they are, the palette's too */
#define COPIED     (gDP.otherMode.cycleType == G_CYC_COPY)
#define COPIED_KEY 0x10

/* The palette's kind, G_TT_RGBA16 or G_TT_IA16; none where the mode has a kind
 * and does not turn the palette on */
#define TEXTURE_LUT (gDP.otherMode.textureLUT <= 1 ? G_TT_NONE : COPIED ? G_TT_RGBA16 : gDP.otherMode.textureLUT)

/* the kind a background of CI goes by */
#define BACKGROUND_LUT (TEXTURE_LUT == G_TT_IA16 ? G_TT_IA16 : G_TT_RGBA16)

/* where imageFormat has those of a kind of palette */
#define LUT_ROWS(lut) ((lut) != G_TT_NONE ? (lut) - 1 : 0)

TextureCache    cache;

/* The decoded texels of a texture being loaded, and a background's
 * unswapped bytes: grown as needed and kept, rather than allocated and
 * freed for every texture. */
static void *texture_scratch_ptr[2];
static size_t texture_scratch_size[2];

static void *texture_scratch(unsigned slot, size_t bytes)
{
   if (bytes > texture_scratch_size[slot])
   {
      free(texture_scratch_ptr[slot]);
      texture_scratch_ptr[slot]  = malloc(bytes);
      texture_scratch_size[slot] = texture_scratch_ptr[slot] ? bytes : 0;
   }
   return texture_scratch_ptr[slot];
}

static INLINE uint32_t GetCI4IA_RGBA4444( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	uint8_t color4B = ((uint8_t*)src)[(x>>1)^(i<<1)];

	if (x & 1)
		return IA88_RGBA4444( *(uint16_t*)&TMEM[256 + (palette << 4) + (color4B & 0x0F)] );
   return IA88_RGBA4444( *(uint16_t*)&TMEM[256 + (palette << 4) + (color4B >> 4)] );
}

static INLINE uint32_t GetCI4IA_RGBA8888( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	uint8_t color4B = ((uint8_t*)src)[(x>>1)^(i<<1)];

	if (x & 1)
		return IA88_RGBA8888( *(uint16_t*)&TMEM[256 + (palette << 4) + (color4B & 0x0F)] );
   return IA88_RGBA8888( *(uint16_t*)&TMEM[256 + (palette << 4) + (color4B >> 4)] );
}

static INLINE uint32_t GetCI4RGBA_RGBA5551( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	uint8_t color4B = ((uint8_t*)src)[(x>>1)^(i<<1)];

	if (x & 1)
		return RGBA5551_RGBA5551( *(uint16_t*)&TMEM[256 + (palette << 4) + (color4B & 0x0F)] );
   return RGBA5551_RGBA5551( *(uint16_t*)&TMEM[256 + (palette << 4) + (color4B >> 4)] );
}

static INLINE uint32_t GetCI4RGBA_RGBA8888( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	uint8_t color4B = ((uint8_t*)src)[(x>>1)^(i<<1)];

	if (x & 1)
		return RGBA5551_RGBA8888( *(uint16_t*)&TMEM[256 + (palette << 4) + (color4B & 0x0F)] );
   return RGBA5551_RGBA8888( *(uint16_t*)&TMEM[256 + (palette << 4) + (color4B >> 4)] );
}

static INLINE uint32_t GetIA31_RGBA8888( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	uint8_t color4B = ((uint8_t*)src)[(x>>1)^(i<<1)];

	return IA31_RGBA8888( (x & 1) ? (color4B & 0x0F) : (color4B >> 4) );
}

static INLINE uint32_t GetIA31_RGBA4444( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	uint8_t color4B = ((uint8_t*)src)[(x>>1)^(i<<1)];

	return IA31_RGBA4444( (x & 1) ? (color4B & 0x0F) : (color4B >> 4) );
}

static INLINE uint32_t GetI4_RGBA8888( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	uint8_t color4B = ((uint8_t*)src)[(x>>1)^(i<<1)];

	return I4_RGBA8888( (x & 1) ? (color4B & 0x0F) : (color4B >> 4) );
}

static INLINE uint32_t GetI4_RGBA4444( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	uint8_t color4B = ((uint8_t*)src)[(x>>1)^(i<<1)];

	return I4_RGBA4444( (x & 1) ? (color4B & 0x0F) : (color4B >> 4) );
}

static INLINE uint32_t GetCI8IA_RGBA4444( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	return IA88_RGBA4444( *(uint16_t*)&TMEM[256 + ((uint8_t*)src)[x^(i<<1)]] );
}

static INLINE uint32_t GetCI8IA_RGBA8888( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	return IA88_RGBA8888( *(uint16_t*)&TMEM[256 + ((uint8_t*)src)[x^(i<<1)]] );
}

static INLINE uint32_t GetCI8RGBA_RGBA5551( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	return RGBA5551_RGBA5551( *(uint16_t*)&TMEM[256 + ((uint8_t*)src)[x^(i<<1)]] );
}

static INLINE uint32_t GetCI8RGBA_RGBA8888( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	return RGBA5551_RGBA8888( *(uint16_t*)&TMEM[256 + ((uint8_t*)src)[x^(i<<1)]] );
}

static INLINE uint32_t GetIA44_RGBA8888( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	return IA44_RGBA8888(((uint8_t*)src)[x^(i<<1)]);
}

static INLINE uint32_t GetIA44_RGBA4444( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	return IA44_RGBA4444(((uint8_t*)src)[x^(i<<1)]);
}

static INLINE uint32_t GetI8_RGBA8888( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	return I8_RGBA8888(((uint8_t*)src)[x^(i<<1)]);
}

static INLINE uint32_t GetI8_RGBA4444( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	return I8_RGBA4444(((uint8_t*)src)[x^(i<<1)]);
}

/* the palette entry of a 16-bit texel: that of its first byte */
static INLINE uint16_t tlut16(const uint64_t *src, uint16_t x, uint16_t i)
{
	return *(const uint16_t*)&TMEM[256 + (((const uint16_t*)src)[x^i] & 0xFF)];
}

static INLINE uint32_t GetCI16IA_RGBA8888(uint64_t *src, uint16_t x, uint16_t i, uint8_t palette)
{
	return IA88_RGBA8888(tlut16(src, x, i));
}

static INLINE uint32_t GetCI16IA_RGBA4444(uint64_t *src, uint16_t x, uint16_t i, uint8_t palette)
{
	return IA88_RGBA4444(tlut16(src, x, i));
}

static INLINE uint32_t GetCI16RGBA_RGBA8888(uint64_t *src, uint16_t x, uint16_t i, uint8_t palette)
{
	return RGBA5551_RGBA8888(tlut16(src, x, i));
}

static INLINE uint32_t GetCI16RGBA_RGBA5551(uint64_t *src, uint16_t x, uint16_t i, uint8_t palette)
{
	return RGBA5551_RGBA5551(tlut16(src, x, i));
}

/* 16 bits of CI or I without a palette: the first byte is red and blue, the
 * second green and alpha */
static INLINE uint32_t GetCI16_RGBA8888(uint64_t *src, uint16_t x, uint16_t i, uint8_t palette)
{
	const uint32_t tex = ((uint16_t*)src)[x^i];
	return tex << 16 | tex;
}

static INLINE uint32_t GetCI16_RGBA4444(uint64_t *src, uint16_t x, uint16_t i, uint8_t palette)
{
	return RGBA8888_RGBA4444(GetCI16_RGBA8888(src, x, i, palette));
}

/* CI of 4 bits without a palette: the palette's number is its upper four */
static INLINE uint32_t GetCI4_RGBA8888(uint64_t *src, uint16_t x, uint16_t i, uint8_t palette)
{
	const uint8_t color4B = ((uint8_t*)src)[(x>>1)^(i<<1)];
	return I8_RGBA8888((uint8_t)(palette << 4 | ((x & 1) ? (color4B & 0x0F) : (color4B >> 4))));
}

static INLINE uint32_t GetCI4_RGBA4444(uint64_t *src, uint16_t x, uint16_t i, uint8_t palette)
{
	return I4_RGBA4444(palette);
}

static INLINE uint32_t GetRGBA5551_RGBA8888(uint64_t *src, uint16_t x, uint16_t i, uint8_t palette)
{
	uint16_t tex = ((uint16_t*)src)[x^i];
	return RGBA5551_RGBA8888(tex);
}

static INLINE uint32_t GetRGBA5551_RGBA5551( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	uint16_t tex = ((uint16_t*)src)[x^i];
	return RGBA5551_RGBA5551(tex);
}

static INLINE uint32_t GetIA88_RGBA8888( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	return IA88_RGBA8888(((uint16_t*)src)[x^i]);
}

static INLINE uint32_t GetIA88_RGBA4444( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	return IA88_RGBA4444(((uint16_t*)src)[x^i]);
}

static INLINE uint32_t GetRGBA8888_RGBA8888( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	return ((uint32_t*)src)[x^i];
}

static INLINE uint32_t GetRGBA8888_RGBA4444( uint64_t *src, uint16_t x, uint16_t i, uint8_t palette )
{
	return RGBA8888_RGBA4444(((uint32_t*)src)[x^i]);
}


/* A row decoder for each of them, its texel inlined: @n texels of the row @src
 * into @dst, column x the texel at the lesser of x and @clamp, by the mask, from
 * the other end where @mirror is set in x. @i: 0, or 2 for an odd line of TMEM,
 * whose words are swapped */
#define DEFINE_ROW(bits, name) \
static void Row##name(void *dst_, uint64_t *src, uint32_t n, uint32_t clamp, uint32_t mask, uint32_t mirror, uint16_t i, uint8_t palette) \
{ \
   uint##bits##_t *dst = (uint##bits##_t*)dst_; \
   uint32_t x; \
   for (x = 0; x < n; ++x) \
   { \
      uint32_t tx = (x < clamp ? x : clamp) & mask; \
      if (x & mirror) \
         tx ^= mask; \
      dst[x] = (uint##bits##_t)Get##name(src, tx, i, palette); \
   } \
}

DEFINE_ROW(16, CI4IA_RGBA4444)
DEFINE_ROW(32, CI4IA_RGBA8888)
DEFINE_ROW(16, CI4RGBA_RGBA5551)
DEFINE_ROW(32, CI4RGBA_RGBA8888)
DEFINE_ROW(32, IA31_RGBA8888)
DEFINE_ROW(16, IA31_RGBA4444)
DEFINE_ROW(32, I4_RGBA8888)
DEFINE_ROW(16, I4_RGBA4444)
DEFINE_ROW(16, CI8IA_RGBA4444)
DEFINE_ROW(32, CI8IA_RGBA8888)
DEFINE_ROW(16, CI8RGBA_RGBA5551)
DEFINE_ROW(32, CI8RGBA_RGBA8888)
DEFINE_ROW(32, IA44_RGBA8888)
DEFINE_ROW(16, IA44_RGBA4444)
DEFINE_ROW(32, I8_RGBA8888)
DEFINE_ROW(16, I8_RGBA4444)
DEFINE_ROW(32, CI4_RGBA8888)
DEFINE_ROW(16, CI4_RGBA4444)
DEFINE_ROW(32, CI16_RGBA8888)
DEFINE_ROW(16, CI16_RGBA4444)
DEFINE_ROW(32, CI16IA_RGBA8888)
DEFINE_ROW(16, CI16IA_RGBA4444)
DEFINE_ROW(32, CI16RGBA_RGBA8888)
DEFINE_ROW(16, CI16RGBA_RGBA5551)
DEFINE_ROW(32, RGBA5551_RGBA8888)
DEFINE_ROW(16, RGBA5551_RGBA5551)
DEFINE_ROW(32, IA88_RGBA8888)
DEFINE_ROW(16, IA88_RGBA4444)
DEFINE_ROW(32, RGBA8888_RGBA8888)
DEFINE_ROW(16, RGBA8888_RGBA4444)

static void RowNone16(void *dst, uint64_t *src, uint32_t n, uint32_t clamp, uint32_t mask, uint32_t mirror, uint16_t i, uint8_t palette)
{
   memset(dst, 0, n * sizeof(uint16_t));
}

static void RowNone32(void *dst, uint64_t *src, uint32_t n, uint32_t clamp, uint32_t mask, uint32_t mirror, uint16_t i, uint8_t palette)
{
   memset(dst, 0, n * sizeof(uint32_t));
}

/* The row of TMEM from its 64-bit word @at on, of which @bytes are read: where
 * it is, or put together where it goes round TMEM's end */
static uint64_t *tmem_row(uint32_t at, uint32_t bytes)
{
   static uint64_t row[512 * 5];
   uint32_t words = MIN((bytes + 7) >> 3, 512 * 5), k;
   at &= 511;
   if (at + words <= 512)
      return &TMEM[at];
   for (k = 0; k < words; k++)
      row[k] = TMEM[(at + k) & 511];
   return row;
}

const struct TextureLoadParameters
{
	GetRowFunc	Row16;
	GLenum			glType16;
	GLint			   glInternalFormat16;
	GetRowFunc	Row32;
	GLenum			glType32;
	GLint			   glInternalFormat32;
	uint32_t				autoFormat, lineShift, maxTexels;
} imageFormat[3][4][5] =
{ // G_TT_NONE
	{ //		Row16					glType16						glInternalFormat16	Row32					glType32						glInternalFormat32	autoFormat
		{ /* 4-bit */
			{ RowI4_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowI4_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 4, 8192 }, // RGBA as I
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 4, 8192 }, // YUV
			{ RowCI4_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowCI4_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA, 4, 8192 }, // CI without palette: its number above the texel
			{ RowIA31_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowIA31_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA, 4, 8192 }, // IA
			{ RowI4_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowI4_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 4, 8192 }, // I
		},
		{ /* 8-bit */
			{ RowI8_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowI8_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA, 3, 4096 }, // RGBA as I
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 0, 4096 }, // YUV
			{ RowI8_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowI8_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA, 3, 4096 }, // CI without palette
			{ RowIA44_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowIA44_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 3, 4096 }, // IA
			{ RowI8_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowI8_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA, 3, 4096 }, // I
		},
		{ /* 16-bit */
			{ RowRGBA5551_RGBA5551, GL_UNSIGNED_SHORT_5_5_5_1, GL_RGB5_A1, RowRGBA5551_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGB5_A1, 2, 2048 }, // RGBA
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA, 3, 2048 }, // YUV
			{ RowCI16_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowCI16_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA, 2, 2048 }, // CI
			{ RowIA88_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowIA88_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA, 2, 2048 }, // IA
			{ RowCI16_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowCI16_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA, 2, 2048 }, // I
		},
		{ /* 32-bit */
			{ RowRGBA8888_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowRGBA8888_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA, 2, 1024 }, // RGBA
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 0, 1024 }, // YUV
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 0, 1024 }, // CI
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 0, 1024 }, // IA
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 0, 1024 }, // I
		}
	},
	// G_TT_RGBA16
	{ //		Row16					glType16						glInternalFormat16	Row32					glType32						glInternalFormat32	autoFormat
		{ // 4-bit
			{ RowCI4RGBA_RGBA5551, GL_UNSIGNED_SHORT_5_5_5_1, GL_RGB5_A1, RowCI4RGBA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGB5_A1, 4, 4096 }, // CI (Banjo-Kazooie uses this, doesn't make sense, but it works...)
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 4, 8192 }, // YUV
			{ RowCI4RGBA_RGBA5551, GL_UNSIGNED_SHORT_5_5_5_1, GL_RGB5_A1, RowCI4RGBA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGB5_A1, 4, 4096 }, // CI
			{ RowCI4RGBA_RGBA5551, GL_UNSIGNED_SHORT_5_5_5_1, GL_RGB5_A1, RowCI4RGBA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGB5_A1, 4, 4096 }, // IA as CI
			{ RowCI4RGBA_RGBA5551, GL_UNSIGNED_SHORT_5_5_5_1, GL_RGB5_A1, RowCI4RGBA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGB5_A1, 4, 4096 }, // I as CI
		},
		{ // 8-bit
			{ RowCI8RGBA_RGBA5551, GL_UNSIGNED_SHORT_5_5_5_1, GL_RGB5_A1, RowCI8RGBA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGB5_A1, 3, 2048 }, // RGBA
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 0, 4096 }, // YUV
			{ RowCI8RGBA_RGBA5551, GL_UNSIGNED_SHORT_5_5_5_1, GL_RGB5_A1, RowCI8RGBA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGB5_A1, 3, 2048 }, // CI
			{ RowCI8RGBA_RGBA5551, GL_UNSIGNED_SHORT_5_5_5_1, GL_RGB5_A1, RowCI8RGBA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGB5_A1, 3, 2048 }, // IA as CI
			{ RowCI8RGBA_RGBA5551, GL_UNSIGNED_SHORT_5_5_5_1, GL_RGB5_A1, RowCI8RGBA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGB5_A1, 3, 2048 }, // I as CI
		},
		{ // 16-bit
			{ RowCI16RGBA_RGBA5551, GL_UNSIGNED_SHORT_5_5_5_1, GL_RGB5_A1, RowCI16RGBA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGB5_A1, 2, 2048 }, // RGBA as CI
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA, 3, 2048 }, // YUV
			{ RowCI16RGBA_RGBA5551, GL_UNSIGNED_SHORT_5_5_5_1, GL_RGB5_A1, RowCI16RGBA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGB5_A1, 2, 2048 }, // CI
			{ RowCI16RGBA_RGBA5551, GL_UNSIGNED_SHORT_5_5_5_1, GL_RGB5_A1, RowCI16RGBA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGB5_A1, 2, 2048 }, // IA as CI
			{ RowCI16RGBA_RGBA5551, GL_UNSIGNED_SHORT_5_5_5_1, GL_RGB5_A1, RowCI16RGBA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGB5_A1, 2, 2048 }, // I as CI
		},
		{ // 32-bit
			{ RowRGBA8888_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowRGBA8888_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA, 2, 1024 }, // RGBA
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 0, 1024 }, // YUV
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 0, 1024 }, // CI
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 0, 1024 }, // IA
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 0, 1024 }, // I
		}
	},
	// G_TT_IA16
	{ //		Row16					glType16						glInternalFormat16	Row32					glType32						glInternalFormat32	autoFormat
		{ // 4-bit
			{ RowCI4IA_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowCI4IA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 4, 4096 }, // IA
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 4, 8192 }, // YUV
			{ RowCI4IA_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowCI4IA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 4, 4096 }, // CI
			{ RowCI4IA_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowCI4IA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 4, 4096 }, // IA as CI
			{ RowCI4IA_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowCI4IA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 4, 4096 }, // I as CI
		},
		{ // 8-bit
			{ RowCI8IA_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowCI8IA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 3, 2048 }, // RGBA
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 0, 4096 }, // YUV
			{ RowCI8IA_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowCI8IA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 3, 2048 }, // CI
			{ RowCI8IA_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowCI8IA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 3, 2048 }, // IA as CI
			{ RowCI8IA_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowCI8IA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 3, 2048 }, // I as CI
		},
		{ // 16-bit
			{ RowCI16IA_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowCI16IA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA, 2, 2048 }, // RGBA
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA, 3, 2048 }, // YUV
			{ RowCI16IA_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowCI16IA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA, 2, 2048 }, // CI
			{ RowCI16IA_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowCI16IA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA, 2, 2048 }, // IA
			{ RowCI16IA_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowCI16IA_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA, 2, 2048 }, // I as CI
		},
		{ // 32-bit
			{ RowRGBA8888_RGBA4444, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowRGBA8888_RGBA8888, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA, 2, 1024 }, // RGBA
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 0, 1024 }, // YUV
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 0, 1024 }, // CI
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 0, 1024 }, // IA
			{ RowNone16, GL_UNSIGNED_SHORT_4_4_4_4, GL_RGBA4, RowNone32, GL_UNSIGNED_BYTE, GL_RGBA, GL_RGBA4, 0, 1024 }, // I
		}
	}
};

int isTexCacheInit = 0;

void TextureCache_Init(void)
{
   int x, y, i;
   uint8_t noise[64*64*2];
   uint32_t dummyTexture[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };

   isTexCacheInit = 1;
   cache.current[0] = NULL;
   cache.current[1] = NULL;
   cache.top = NULL;
   cache.bottom = NULL;
   cache.numCached = 0;
   cache.cachedBytes = 0;

   GLN_PixelStorei(GL_PACK_ALIGNMENT, 1);
   GLN_PixelStorei(GL_UNPACK_ALIGNMENT, 1);
   GLN_GenTextures( 32, cache.glNoiseNames );

   srand((unsigned)time(NULL));
   for (i = 0; i < 32; i++)
   {
      GLN_BindTexture( GL_TEXTURE_2D, cache.glNoiseNames[i] );
      for (y = 0; y < 64; y++)
      {
         for (x = 0; x < 64; x++)
         {
            uint32_t r = rand() & 0xFF;
            noise[y*64*2+x*2] = r;
            noise[y*64*2+x*2+1] = r;
         }
      }
      GLN_TexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE_ALPHA, 64, 64, 0, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, noise);
   }

   cache.dummy = TextureCache_AddTop();
   cache.dummy->address = 0;
   cache.dummy->clampS = 1;
   cache.dummy->clampT = 1;
   cache.dummy->clampWidth = 2;
   cache.dummy->clampHeight = 2;
   cache.dummy->crc = 0;
   cache.dummy->format = 0;
   cache.dummy->size = 0;
   cache.dummy->frameBufferTexture = false;
   cache.dummy->width = 2;
   cache.dummy->height = 2;
   cache.dummy->realWidth = 2;
   cache.dummy->realHeight = 2;
   cache.dummy->maskS = 0;
   cache.dummy->maskT = 0;
   cache.dummy->scaleS = 0.5f;
   cache.dummy->scaleT = 0.5f;
   cache.dummy->shiftScaleS = 1.0f;
   cache.dummy->shiftScaleT = 1.0f;
   cache.dummy->textureBytes = 2 * 2 * 4;
   cache.dummy->tMem = 0;

   GLN_BindTexture( GL_TEXTURE_2D, cache.dummy->glName );
   GLN_TexImage2D( GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, dummyTexture);

   cache.cachedBytes = cache.dummy->textureBytes;
   TextureCache_ActivateDummy(0);
   TextureCache_ActivateDummy(1);
}

bool TextureCache_Verify(void)
{
   uint16_t i;
   CachedTexture *current;

   i = 0;
   current = cache.top;

   while (current)
   {
      i++;
      current = current->lower;
   }

   if (i != cache.numCached)
      return false;

   i = 0;
   current = cache.bottom;
   while (current)
   {
      i++;
      current = current->higher;
   }

   if (i != cache.numCached)
      return false;

   return true;
}

/* The textures by their checksum: a draw that changes texture finds it here,
 * not down the list of all of them */
static CachedTexture **bucket_of(uint32_t crc)
{
   return &cache.buckets[crc & (TEXTURECACHE_BUCKETS - 1)];
}

static void bucket_add(CachedTexture *texture)
{
   CachedTexture **bucket = bucket_of(texture->crc);
   texture->next_alike = *bucket;
   texture->bucketed   = 1;
   *bucket = texture;
}

static void bucket_remove(CachedTexture *texture)
{
   CachedTexture **at = bucket_of(texture->crc);
   if (!texture->bucketed)
      return;
   while (*at != texture)
      at = &(*at)->next_alike;
   *at = texture->next_alike;
}

/* a texture about to be freed is no longer the one a tile was last drawn with:
 * the next draw looks there first */
static void forget(const CachedTexture *texture)
{
   if (cache.current[0] == texture)
      cache.current[0] = NULL;
   if (cache.current[1] == texture)
      cache.current[1] = NULL;
}

void TextureCache_RemoveBottom(void)
{
   CachedTexture *newBottom = cache.bottom->higher;

   forget( cache.bottom );
   bucket_remove( cache.bottom );
   GLN_DeleteTextures( 1, &cache.bottom->glName );
   cache.cachedBytes -= cache.bottom->textureBytes;

   if (cache.bottom == cache.top)
      cache.top = NULL;

   free( cache.bottom );

   cache.bottom = newBottom;

   if (cache.bottom)
      cache.bottom->lower = NULL;

   cache.numCached--;
}

void TextureCache_Remove( CachedTexture *texture )
{
   if ((texture == cache.bottom) && (texture == cache.top))
   {
      cache.top = NULL;
      cache.bottom = NULL;
   }
   else if (texture == cache.bottom)
   {
      cache.bottom = texture->higher;

      if (cache.bottom)
         cache.bottom->lower = NULL;
   }
   else if (texture == cache.top)
   {
      cache.top = texture->lower;

      if (cache.top)
         cache.top->higher = NULL;
   }
   else
   {
      texture->higher->lower = texture->lower;
      texture->lower->higher = texture->higher;
   }

   forget( texture );
   bucket_remove( texture );
   GLN_DeleteTextures( 1, &texture->glName );
   cache.cachedBytes -= texture->textureBytes;
   free( texture );

   cache.numCached--;
}

CachedTexture *TextureCache_AddTop(void)
{
   CachedTexture *newtop;
   while (cache.cachedBytes > TEXTURECACHE_MAX)
   {
      if (cache.bottom != cache.dummy)
         TextureCache_RemoveBottom();
      else if (cache.dummy->higher)
         TextureCache_Remove( cache.dummy->higher );
   }

   newtop = (CachedTexture*)calloc( 1, sizeof( CachedTexture ) );

   GLN_GenTextures( 1, &newtop->glName );
   memset(newtop->glParams, 0xff, sizeof(newtop->glParams));

   newtop->lower = cache.top;
   newtop->higher = NULL;

   if (cache.top)
      cache.top->higher = newtop;

   if (!cache.bottom)
      cache.bottom = newtop;

   cache.top = newtop;

   cache.numCached++;

   return newtop;
}

void TextureCache_MoveToTop( CachedTexture *newtop )
{
   if (newtop == cache.top)
      return;

   if (newtop == cache.bottom)
   {
      cache.bottom = newtop->higher;
      cache.bottom->lower = NULL;
   }
   else
   {
      newtop->higher->lower = newtop->lower;
      newtop->lower->higher = newtop->higher;
   }

   newtop->higher = NULL;
   newtop->lower = cache.top;
   cache.top->higher = newtop;
   cache.top = newtop;
}

void TextureCache_Destroy(void)
{
   unsigned i;

   /* the dummy is one of the cached textures: this deletes it too */
   while (cache.bottom)
      TextureCache_RemoveBottom();

   GLN_DeleteTextures( 32, cache.glNoiseNames );

   cache.top = NULL;
   cache.bottom = NULL;
   cache.dummy = NULL;
   /* the textures in use went with the rest: a combiner set before the
    * cache is made again (OGL_Start at a context reset) reads none */
   cache.current[0] = NULL;
   cache.current[1] = NULL;

   for (i = 0; i < 2; i++)
   {
      free(texture_scratch_ptr[i]);
      texture_scratch_ptr[i]  = NULL;
      texture_scratch_size[i] = 0;
   }
}

/* how texels of @size and @format are read: copied, any 16 bits but YUV's are
 * the frame buffer's, of RGBA */
static uint32_t texel_format(uint32_t size, uint32_t format)
{
   return COPIED && size == G_IM_SIZ_16b && format != G_IM_FMT_YUV && TEXTURE_LUT == G_TT_NONE ? G_IM_FMT_RGBA : format;
}

/* the modes above that a texture is read by */
uint32_t TextureCache_Modes(void)
{
   return TEXTURE_LUT | (COPIED ? COPIED_KEY : 0);
}

/* the table's row for a texture in the RDP's own terms: the formats it doesn't
 * have (5-7) as the last one's */
static const struct TextureLoadParameters *load_params(uint32_t lut, uint32_t size, uint32_t format)
{
   return (const struct TextureLoadParameters*)&imageFormat[LUT_ROWS(lut)][size & 3][MIN(format, G_IM_FMT_I)];
}

struct TileSizes
{
	uint32_t maskWidth, clampWidth, width, realWidth;
	uint32_t maskHeight, clampHeight, height, realHeight;
};

static void _calcTileSizes(uint32_t _t, struct TileSizes *_sizes, struct gDPTile * _pLoadTile)
{
   uint32_t lineWidth, lineHeight, maskWidth, maskHeight, width, height;
   struct gDPLoadTileInfo *info;
   uint32_t loadWidth = 0, loadHeight = 0;
   struct gDPTile * pTile = _t < 2 ? gSP.textureTile[_t] : &gDP.tiles[_t];
   const struct TextureLoadParameters *loadParams = load_params(TEXTURE_LUT, pTile->size, pTile->format);
   const uint32_t maxTexels = loadParams->maxTexels;
   const uint32_t tileWidth = ((pTile->lrs - pTile->uls) & 0x03FF) + 1;
   const uint32_t tileHeight = ((pTile->lrt - pTile->ult) & 0x03FF) + 1;

   const bool bUseLoadSizes = _pLoadTile != NULL && pTile->tmem == _pLoadTile->tmem;

   if (bUseLoadSizes) {
      loadWidth = ((_pLoadTile->lrs - _pLoadTile->uls) & 0x03FF) + 1;
      loadHeight = ((_pLoadTile->lrt - _pLoadTile->ult) & 0x03FF) + 1;
   }



   lineWidth = pTile->line << loadParams->lineShift;
   lineHeight = lineWidth != 0 ? MIN(maxTexels / lineWidth, tileHeight) : 0;

   maskWidth = 1 << pTile->masks;
   maskHeight = 1 << pTile->maskt;

   info = (struct gDPLoadTileInfo*)&gDP.loadInfo[pTile->tmem];
   if (info->loadType == LOADTYPE_TILE) {
      if (pTile->masks && ((maskWidth * maskHeight) <= maxTexels))
         width = maskWidth; // Use mask width if set and valid
      else {
         /* the load's own width where it went through this tile's TMEM: the
          * other is cut to the mask the tile had then */
         width = MIN(bUseLoadSizes ? loadWidth : info->width, info->texWidth);
         if (info->size > pTile->size)
            width <<= info->size - pTile->size;
      }
      if (pTile->maskt && ((maskWidth * maskHeight) <= maxTexels))
         height = maskHeight;
      else
         height = bUseLoadSizes ? loadHeight : info->height;
   } else {
      if (pTile->masks && ((maskWidth * maskHeight) <= maxTexels))
         width = maskWidth; // Use mask width if set and valid
      else if ((tileWidth * tileHeight) <= maxTexels)
         width = tileWidth; // else use tile width if valid
      else
         width = lineWidth; // else use line-based width

      if (pTile->maskt && ((maskWidth * maskHeight) <= maxTexels))
         height = maskHeight;
      else if ((tileWidth * tileHeight) <= maxTexels)
         height = tileHeight;
      else
         height = lineHeight;
   }

   _sizes->clampWidth = (pTile->clamps && gDP.otherMode.cycleType != G_CYC_COPY) ? tileWidth : width;
   _sizes->clampHeight = (pTile->clampt && gDP.otherMode.cycleType != G_CYC_COPY) ? tileHeight : height;

   if (_sizes->clampWidth > 256)
      pTile->clamps = 0;
   if (_sizes->clampHeight > 256)
      pTile->clampt = 0;

   // Make sure masking is valid
   if (maskWidth > width) {
      pTile->masks = powof(width);
      maskWidth = 1 << pTile->masks;
   }

   if (maskHeight > height) {
      pTile->maskt = powof(height);
      maskHeight = 1 << pTile->maskt;
   }

   _sizes->maskWidth = maskWidth;
   _sizes->maskHeight = maskHeight;
   _sizes->width = width;
   _sizes->height = height;

   if (pTile->clamps != 0)
      _sizes->realWidth = _sizes->clampWidth;
   else if (pTile->masks != 0)
      _sizes->realWidth = _sizes->maskWidth;
   else
      _sizes->realWidth = _sizes->width;

   if (pTile->clampt != 0)
      _sizes->realHeight = _sizes->clampHeight;
   else if (pTile->maskt != 0)
      _sizes->realHeight = _sizes->maskHeight;
   else
      _sizes->realHeight = _sizes->height;

   if (gSP.texture.level > gSP.texture.tile)
   {
      _sizes->realWidth = pow2(_sizes->realWidth);
      _sizes->realHeight = pow2(_sizes->realHeight);
   }
}

static void _loadBackground( CachedTexture *pTexture )
{
	uint32_t *pDest;
	uint8_t *pSwapped;
	uint32_t bpl, pitch, y;
	GetRowFunc Row;
	GLuint glInternalFormat;
	GLenum glType;
	bool bLoaded = false;
	const struct TextureLoadParameters *loadParams = load_params(pTexture->format == G_IM_FMT_CI ? BACKGROUND_LUT : G_TT_NONE,
			pTexture->size, texel_format(pTexture->size, pTexture->format));
	if (loadParams->autoFormat == GL_RGBA) {
		pTexture->textureBytes = (pTexture->realWidth * pTexture->realHeight) << 2;
		Row = loadParams->Row32;
		glInternalFormat = loadParams->glInternalFormat32;
		glType = loadParams->glType32;
	} else {
		pTexture->textureBytes = (pTexture->realWidth * pTexture->realHeight) << 1;
		Row = loadParams->Row16;
		glInternalFormat = loadParams->glInternalFormat16;
		glType = loadParams->glType16;
	}

	bpl   = gSP.bgImage.width << gSP.bgImage.size >> 1;
	pitch = pTexture->realWidth << (glInternalFormat == GL_RGBA ? 2 : 1);
	/* a row at a time, its bytes put in the N64's order */
	pSwapped = (uint8_t*)texture_scratch(1, bpl + 8);
	if (pSwapped == NULL)
		return;
	/* on Vulkan decoded straight into the ring, where the GPU takes it */
	pDest = GLN64_ON_VK ? (uint32_t*)gln64_vk_texture_lend(pTexture->textureBytes) : NULL;
	if (pDest == NULL)
		pDest = (uint32_t*)texture_scratch(0, pTexture->textureBytes);
	if (pDest == NULL)
		return;

	for (y = 0; y < pTexture->realHeight; y++) {
		const uint32_t address = gSP.bgImage.address + bpl * MIN(y, pTexture->height - 1);

		if (address + bpl > RDRAMSize)
			memset(pSwapped, 0, bpl);
		else
			UnswapCopyWrap(gfx_info.RDRAM, address, pSwapped, 0, 0xFFFFFFFF, bpl);
		Row((uint8_t*)pDest + pitch * y, (uint64_t*)pSwapped, pTexture->realWidth, pTexture->width - 1, 0xFFFF, 0, 0, pTexture->palette);
	}

#if 0
	if ((config.textureFilter.txEnhancementMode | config.textureFilter.txFilterMode) != 0 && config.textureFilter.txFilterIgnoreBG == 0 && TFH.isInited())
   {
		GHQTexInfo ghqTexInfo;
		if (txfilter_filter((uint8_t*)pDest, pTexture->realWidth, pTexture->realHeight, glInternalFormat, (uint64)pTexture->crc, &ghqTexInfo) != 0 && ghqTexInfo.data != NULL) {
			if (ghqTexInfo.width % 2 != 0 && ghqTexInfo.format != GL_RGBA)
				GLN_PixelStorei(GL_UNPACK_ALIGNMENT, 2);
			GLN_TexImage2D(GL_TEXTURE_2D, 0, ghqTexInfo.format, ghqTexInfo.width, ghqTexInfo.height, 0, ghqTexInfo.texture_format, ghqTexInfo.pixel_type, ghqTexInfo.data);
			_updateCachedTexture(ghqTexInfo, pTexture);
			bLoaded = true;
		}
	}
#endif
	if (!bLoaded)
   {
      if (pTexture->realWidth % 2 != 0 && glInternalFormat != GL_RGBA)
         GLN_PixelStorei(GL_UNPACK_ALIGNMENT, 2);
      GLN_TexImage2D(GL_TEXTURE_2D, 0, glInternalFormat, pTexture->realWidth, pTexture->realHeight, 0, GL_RGBA, glType, pDest);
   }
	GLN_PixelStorei(GL_UNPACK_ALIGNMENT, 1);
}

static INLINE void TextureCache_getTextureDestData(CachedTexture *tmptex, uint32_t* pDest, GLuint glInternalFormat, GetRowFunc Row, uint16_t* pLine, int yuv_mode)
{
	uint64_t *pSrc;
	uint32_t x, y, j, tx, ty;
	uint16_t mirrorSBit, maskSMask, clampSClamp;
	uint16_t mirrorTBit, maskTMask, clampTClamp;

   if (tmptex->maskS > 0) {
      clampSClamp = tmptex->clampS ? tmptex->clampWidth - 1 : (tmptex->mirrorS ? (tmptex->width << 1) - 1 : tmptex->width - 1);
      maskSMask = (1 << tmptex->maskS) - 1;
      mirrorSBit = tmptex->mirrorS != 0 ? 1 << tmptex->maskS : 0;
   } else {
      clampSClamp = MIN(tmptex->clampWidth, tmptex->width) - 1;
      maskSMask = 0xFFFF;
      mirrorSBit = 0x0000;
   }

   if (tmptex->maskT > 0) {
      clampTClamp = tmptex->clampT ? tmptex->clampHeight - 1 : (tmptex->mirrorT ? (tmptex->height << 1) - 1 : tmptex->height - 1);
      maskTMask = (1 << tmptex->maskT) - 1;
      mirrorTBit = tmptex->mirrorT != 0 ? 1 << tmptex->maskT : 0;
   } else {
      clampTClamp = MIN(tmptex->clampHeight, tmptex->height) - 1;
      maskTMask = 0xFFFF;
      mirrorTBit = 0x0000;
   }

   if (tmptex->size == G_IM_SIZ_32b) {
	   int line32;
	   int width;
      const uint8_t *tmem = (const uint8_t*)TMEM;
      const uint32_t tbase = tmptex->tMem << 2;

      int wid_64 = (tmptex->clampWidth) << 2;
      if (wid_64 & 15) wid_64 += 16;
      wid_64 &= 0xFFFFFFF0;
      wid_64 >>= 3;
      line32 = tmptex->line << 1;
      line32 = (line32 - wid_64) * 8;
      if (wid_64 < 1) wid_64 = 1;
      width = wid_64 << 1;
      line32 = width + (line32 >> 2);

      j = 0;
      for (y = 0; y < tmptex->realHeight; ++y) {
		  uint32_t tline, xorval;
         ty = MIN(y, clampTClamp) & maskTMask;
         if (y & mirrorTBit)
            ty ^= maskTMask;

         tline = tbase + line32 * ty;
         xorval = (ty & 1) << 1;

         for (x = 0; x < tmptex->realWidth; ++x) {
			 uint32_t taddr;
            tx = MIN(x, clampSClamp) & maskSMask;
            if (x & mirrorSBit)
               tx ^= maskSMask;

            taddr = (((tline + tx) ^ xorval) & 0x3ff) << 1;
            pDest[j++] = (uint32_t)tmem[taddr | 0x801] << 24 | (uint32_t)tmem[taddr | 0x800] << 16
               | (uint32_t)tmem[taddr + 1] << 8 | tmem[taddr];
         }
      }
   } else if (tmptex->format == G_IM_FMT_YUV) {
      j = 0;
      for (y = 0; y < tmptex->realHeight; ++y) {
         ty = MIN(y, clampTClamp) & maskTMask;
         if (y & mirrorTBit)
            ty ^= maskTMask;

         for (x = 0; x < tmptex->realWidth; ++x) {
            uint32_t c;
            tx = MIN(x, clampSClamp) & maskSMask;
            if (x & mirrorSBit)
               tx ^= maskSMask;

            c = rdp_yuv_texel((const uint8_t*)TMEM, tmptex->tMem + *pLine * ty, tx, ty);
            c = rdp_yuv_rgba(c, yuv_mode, gDP.convert.k0, gDP.convert.k1, gDP.convert.k2, gDP.convert.k3);
            if (glInternalFormat == GL_RGBA)
               pDest[j++] = c;
            else
               ((uint16_t*)pDest)[j++] = RGBA8888_RGBA4444(c);
         }
      }
   }
   else
   {
      const uint32_t tMemMask = TEXTURE_LUT == G_TT_NONE ? 0x1FF : 0xFF;
      const uint32_t pitch    = tmptex->realWidth << (glInternalFormat == GL_RGBA ? 2 : 1);
      /* the furthest texel a row reads; 2 bytes a texel at most, and the odd
       * lines' swap */
      uint32_t last = tmptex->realWidth ? tmptex->realWidth - 1 : 0;
      uint8_t *pRow = (uint8_t*)pDest;

      last = MIN(last, clampSClamp);
      if (last > maskSMask || mirrorSBit)
         last = maskSMask;

      for (y = 0; y < tmptex->realHeight; ++y)
      {
         ty = MIN(y, clampTClamp) & maskTMask;

         if (y & mirrorTBit)
            ty ^= maskTMask;

         Row(pRow, tmem_row((tmptex->tMem + *pLine * ty) & tMemMask, ((last + 1) << 1) + 8),
               tmptex->realWidth, clampSClamp, maskSMask, mirrorSBit, (ty & 1) << 1, tmptex->palette);
         pRow += pitch;
      }
   }
}

/* How the RDP converts a texture of @_format for the texel @_t (rdp_yuv.h) */
static int conversion(uint32_t _format, uint32_t _t)
{
   return _format == G_IM_FMT_YUV ? rdp_yuv_mode(gDP.otherMode.h, (int)_t) : rdp_rgb_mode(gDP.otherMode.h, (int)_t);
}

static void _load(uint32_t _tile, CachedTexture *_pTexture)
{
	const int convert = conversion(_pTexture->format, _tile);
	/* the texels are read again to convert them */
	const bool again = _pTexture->format != G_IM_FMT_YUV && convert != RDP_YUV_RAW;
	uint32_t *pDest, *pScratch;
   uint16_t line;
	GetRowFunc Row;
	GLuint glInternalFormat;
	GLenum glType;
	uint32_t sizeShift;
	uint64_t ricecrc = 0;
	GLint mipLevel = 0, maxLevel = 0;
	CachedTexture tmptex = {0};

	const struct TextureLoadParameters *loadParams = load_params(TEXTURE_LUT, _pTexture->size, texel_format(_pTexture->size, _pTexture->format));
	/* 32-bit texels are decoded as they are, whatever the format */
	if (loadParams->autoFormat == GL_RGBA || again || _pTexture->size == G_IM_SIZ_32b)
   {
		sizeShift = 2;
		_pTexture->textureBytes = (_pTexture->realWidth * _pTexture->realHeight) << sizeShift;
		Row = loadParams->Row32;
		glInternalFormat = loadParams->glInternalFormat32;
		glType = loadParams->glType32;
	}
   else
   {
		sizeShift = 1;
		_pTexture->textureBytes = (_pTexture->realWidth * _pTexture->realHeight) << sizeShift;
		Row = loadParams->Row16;
		glInternalFormat = loadParams->glInternalFormat16;
		glType = loadParams->glType16;
	}

	pScratch = (uint32_t*)texture_scratch(0, _pTexture->textureBytes);
	if (pScratch == NULL)
		return;


	if (config.generalEmulation.enableLOD != 0 && gSP.texture.level > gSP.texture.tile + 1)
		maxLevel = _tile == 0 ? 0 : gSP.texture.level - gSP.texture.tile - 1;

	_pTexture->max_level = maxLevel;
	/* on Vulkan its image is made with its levels at level 0 */
	if (GLN64_ON_VK)
		gln64_vk_texture_levels(maxLevel + 1);

	memcpy(&tmptex, _pTexture, sizeof(CachedTexture));

	line = tmptex.line;

	while (true)
   {
      struct TileSizes sizes;
      uint32_t tileMipLevel;
      struct gDPTile *mipTile;
      bool bLoaded = false;
      /* on Vulkan each level decoded straight into the ring */
      pDest = GLN64_ON_VK && !again ? (uint32_t*)gln64_vk_texture_lend((size_t)(tmptex.realWidth * tmptex.realHeight) << sizeShift) : NULL;
      if (pDest == NULL)
         pDest = pScratch;
      TextureCache_getTextureDestData(&tmptex, pDest, glInternalFormat, Row, &line, convert);
      if (again)
         rdp_rgb_convert(pDest, tmptex.realWidth * tmptex.realHeight, convert, 0,
               gDP.convert.k0, gDP.convert.k1, gDP.convert.k2, gDP.convert.k3);

#if 0
      if (m_toggleDumpTex && config.textureFilter.txHiresEnable != 0 && config.textureFilter.txDump != 0) {
         txfilter_dmptx((uint8_t*)pDest, tmptex.realWidth, tmptex.realHeight, tmptex.realWidth, glInternalFormat, (unsigned short)(_pTexture->format << 8 | _pTexture->size), ricecrc);
      }
#endif
#if 0
      else if ((config.textureFilter.txEnhancementMode | config.textureFilter.txFilterMode) != 0 && maxLevel == 0 && (config.textureFilter.txFilterIgnoreBG == 0 || (RSP.cmd != G_TEXRECT && RSP.cmd != G_TEXRECTFLIP)) && TFH.isInited())
      {
         GHQTexInfo ghqTexInfo;
         if (txfilter_filter((uint8_t*)pDest, tmptex.realWidth, tmptex.realHeight, glInternalFormat, (uint64)_pTexture->crc, &ghqTexInfo) != 0 && ghqTexInfo.data != NULL) {
            GLN_TexImage2D(GL_TEXTURE_2D, 0, ghqTexInfo.format, ghqTexInfo.width, ghqTexInfo.height, 0, ghqTexInfo.texture_format, ghqTexInfo.pixel_type, ghqTexInfo.data);
            _updateCachedTexture(ghqTexInfo, _pTexture);
            bLoaded = true;
         }
      }
#endif
      if (!bLoaded)
      {
         if (tmptex.realWidth % 2 != 0 && glInternalFormat != GL_RGBA)
            GLN_PixelStorei(GL_UNPACK_ALIGNMENT, 2);
         GLN_TexImage2D(GL_TEXTURE_2D, mipLevel, glInternalFormat, tmptex.realWidth, tmptex.realHeight, 0, GL_RGBA, glType, pDest);
      }
      if (mipLevel == maxLevel)
         break;
      ++mipLevel;


      tileMipLevel = gSP.texture.tile + mipLevel + 1;
      mipTile = (struct gDPTile*)&gDP.tiles[tileMipLevel];
      line           = mipTile->line;
      tmptex.tMem    = mipTile->tmem;
      tmptex.palette = mipTile->palette;
      tmptex.maskS   = mipTile->masks;
      tmptex.maskT   = mipTile->maskt;
      _calcTileSizes(tileMipLevel, &sizes, NULL);
      tmptex.width = sizes.width;
      tmptex.clampWidth = sizes.clampWidth;
      tmptex.height = sizes.height;
      tmptex.clampHeight = sizes.clampHeight;
      // Ensure mip-map levels size consistency.
      if (tmptex.realWidth > 1)
         tmptex.realWidth >>= 1;
      if (tmptex.realHeight > 1)
         tmptex.realHeight >>= 1;
      _pTexture->textureBytes += (tmptex.realWidth * tmptex.realHeight) << sizeShift;
   }
	GLN_PixelStorei(GL_UNPACK_ALIGNMENT, 1);
}

struct TextureParams
{
	uint16_t width;
	uint16_t height;
	uint16_t clampWidth;
	uint16_t clampHeight;
	uint8_t maskS;
	uint8_t maskT;
	uint8_t mirrorS;
	uint8_t mirrorT;
	uint8_t clampS;
	uint8_t clampT;
	uint8_t format;
	uint8_t size;
};

/* @_bytes of TMEM from its 64-bit word @_at on, round its end as the tiles go */
static uint32_t tmem_crc(uint32_t _crc, uint32_t _at, uint32_t _bytes)
{
   uint32_t first;
   _at   &= 511;
   _bytes = MIN(_bytes, sizeof(TMEM));
   first  = MIN(_bytes, (512 - _at) * sizeof(TMEM[0]));
   _crc   = Hash_Calculate(_crc, &TMEM[_at], first);
   return first < _bytes ? Hash_Calculate(_crc, TMEM, _bytes - first) : _crc;
}

static uint32_t _calculateCRC(uint32_t t, const struct TextureParams *_params)
{
   /* all it is made of, and the last one of each: a draw that changes
    * neither the tile nor TMEM has the same */
   struct crc_of
   {
      uint32_t loads, tmem, bytes;
      uint32_t palette[2]; /* what reads it, and its checksum */
      uint32_t converted[2]; /* how its colors are (rdp_yuv.h) */
      struct TextureParams params;
   } of;
   static struct crc_of last[2];
   static uint32_t last_crc[2];
   static bool known[2];

   const struct gDPTile *tile = gSP.textureTile[t];
   uint32_t crc;

   memset(&of, 0, sizeof(of));
   of.loads   = TMEM_loads;
   of.tmem    = tile->tmem;
   of.bytes   = _params->height * (tile->line << 3);
   of.params  = *_params;
   if (TEXTURE_LUT != G_TT_NONE || tile->format == G_IM_FMT_CI)
   {
      gln64PalettesHash();
      of.palette[0] = TEXTURE_LUT;
      of.palette[1] = tile->size == G_IM_SIZ_4b ? gDP.paletteCRC16[tile->palette] : gDP.paletteCRC256;
   }
   if (texel_format(tile->size, tile->format) != tile->format)
      of.palette[0] = COPIED_KEY;
   rdp_yuv_key(of.converted, conversion(tile->format, t), gDP.convert.k0, gDP.convert.k1, gDP.convert.k2, gDP.convert.k3);

   if (known[t] && !memcmp(&of, &last[t], sizeof(of)))
      return last_crc[t];

   crc = tmem_crc(0xFFFFFFFF, of.tmem, of.bytes);
   if (tile->size == G_IM_SIZ_32b || tile->format == G_IM_FMT_YUV) /* in both halves */
      crc = tmem_crc(crc, of.tmem + 256, of.bytes);
   crc = Hash_Calculate(crc, of.palette, sizeof(of.palette));
   crc = Hash_Calculate(crc, of.converted, sizeof(of.converted));
   crc = Hash_Calculate(crc, _params, sizeof(*_params));

   last[t]     = of;
   last_crc[t] = crc;
   known[t]    = true;
   return crc;
}

void TextureCache_SetParam( CachedTexture *texture, int which, GLenum pname, GLint value )
{
   if (texture->glParams[which] == value)
      return;
   texture->glParams[which] = value;
   GLN_TexParameteri(GL_TEXTURE_2D, pname, value);
}

#define SET_PARAM(which, pname, value) TextureCache_SetParam(_pTexture, TEX_PARAM_##which, pname, value)

/* (the RDP filters nothing it copies) */
bool TextureCache_PointSampled(void)
{
   return gDP.otherMode.cycleType == G_CYC_COPY || gDP.otherMode.textureFilter == 0;
}

/* Does the shader filter @_pTexture, from the RDP's three texels? Not a
 * framebuffer's, whose texels are the GPU's, nor by levels of detail. */
bool TextureCache_ThreePoint( const CachedTexture *_pTexture )
{
   return config.texture.bilinearMode == BILINEAR_3POINT && !TextureCache_PointSampled()
      && !_pTexture->frameBufferTexture && _pTexture->max_level == 0
      && (config.generalEmulation.enableLOD == 0 || gSP.texture.level <= gSP.texture.tile);
}

/* What is added to a triangle's texture coordinates. The half texel is where
 * the GPU has the middle of a texel, which the RDP filters from; point
 * sampled, it takes the texel a coordinate is in. A sprite's coordinates end
 * at its last texel, and have the half texel to be from middle to middle. */
void TextureCache_Offset( const CachedTexture *_pTexture, float *_s, float *_t )
{
   const float half = !OGL.sprite && !_pTexture->frameBufferTexture && TextureCache_PointSampled() ? 0.5f : 0.0f;
   *_s = _pTexture->offsetS - half;
   *_t = _pTexture->offsetT - half;
}

void TextureCache_ActivateTexture( uint32_t t, CachedTexture *_pTexture )
{
   bool bUseBilinear;
   GLN_ActiveTexture( GL_TEXTURE0 + t );
   GLN_BindTexture( GL_TEXTURE_2D, _pTexture->glName );

   bUseBilinear = !TextureCache_PointSampled() && !TextureCache_ThreePoint(_pTexture);

   if (bUseBilinear) {
      if (_pTexture->max_level > 0)
         SET_PARAM(MIN, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_NEAREST);
      else
         SET_PARAM(MIN, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      SET_PARAM(MAG, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
   } else {
      if (_pTexture->max_level > 0)
         SET_PARAM(MIN, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
      else
         SET_PARAM(MIN, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      SET_PARAM(MAG, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
   }

#ifndef HAVE_OPENGLES
   SET_PARAM(MAX_LEVEL, GL_TEXTURE_MAX_LEVEL, _pTexture->max_level);
#endif

   /* Set clamping modes */
   SET_PARAM(WRAP_S, GL_TEXTURE_WRAP_S, _pTexture->clampS ? GL_CLAMP_TO_EDGE : _pTexture->mirrorS ? GL_MIRRORED_REPEAT : GL_REPEAT);
   SET_PARAM(WRAP_T, GL_TEXTURE_WRAP_T, _pTexture->clampT ? GL_CLAMP_TO_EDGE : _pTexture->mirrorT ? GL_MIRRORED_REPEAT : GL_REPEAT);

   if (OGL.renderState == RS_TRIANGLE && config.texture.maxAnisotropy > 0)
   {
      SET_PARAM(ANISOTROPY, GL_TEXTURE_MAX_ANISOTROPY_EXT, config.texture.maxAnisotropy);
   }

   _pTexture->lastDList = __RSP.DList;
   TextureCache_MoveToTop( _pTexture );
   cache.current[t] = _pTexture;
}

#undef SET_PARAM

void TextureCache_ActivateDummy( uint32_t t)
{
   GLN_ActiveTexture(GL_TEXTURE0 + t);
   GLN_BindTexture(GL_TEXTURE_2D, cache.dummy->glName );
   TextureCache_SetParam(cache.dummy, TEX_PARAM_MIN, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
   TextureCache_SetParam(cache.dummy, TEX_PARAM_MAG, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
}

int _background_compare(CachedTexture *current, uint32_t crc)
{
   if ((current != NULL) &&
         (current->crc == crc) &&
         (current->width == gSP.bgImage.width) &&
         (current->height == gSP.bgImage.height) &&
         (current->format == gSP.bgImage.format) &&
         (current->size == gSP.bgImage.size))
      return 1;
   else
      return 0;
}

void _updateBackground(void)
{
   uint32_t numBytes, crc;
   CachedTexture *current;
   CachedTexture *pCurrent;

   if (!gSP.bgImage.hashed)
   {
      numBytes = gSP.bgImage.width * gSP.bgImage.height << gSP.bgImage.size >> 1;
      if (gSP.bgImage.address >= RDRAMSize)
         numBytes = 0;
      numBytes = MIN(numBytes, RDRAMSize - gSP.bgImage.address);
      crc = Hash_Calculate( 0xFFFFFFFF, &gfx_info.RDRAM[gSP.bgImage.address], numBytes );

      if (TEXTURE_LUT != G_TT_NONE || gSP.bgImage.format == G_IM_FMT_CI)
      {
         gln64PalettesHash();
         if (gSP.bgImage.size == G_IM_SIZ_4b)
            crc = Hash_Calculate( crc, &gDP.paletteCRC16[gSP.bgImage.palette], 4 );
         else if (gSP.bgImage.size == G_IM_SIZ_8b)
            crc = Hash_Calculate( crc, &gDP.paletteCRC256, 4 );
      }
      if (gSP.bgImage.format == G_IM_FMT_CI)
         crc ^= BACKGROUND_LUT;
      if (texel_format(gSP.bgImage.size, gSP.bgImage.format) != gSP.bgImage.format)
         crc ^= COPIED_KEY;
      gSP.bgImage.crc    = crc;
      gSP.bgImage.hashed = 1;
   }
   crc = gSP.bgImage.crc;

   //before we traverse cache, check to see if texture is already bound:
   if (_background_compare(cache.current[0], crc))
   {
      cache.current[0]->clampS = gSP.bgImage.clampS;
      cache.current[0]->clampT = gSP.bgImage.clampT;
      TextureCache_ActivateTexture( 0, cache.current[0] );
      return;
   }

   current = *bucket_of(crc);
   while (current)
   {
      if (_background_compare(current, crc))
      {
         current->clampS = gSP.bgImage.clampS;
         current->clampT = gSP.bgImage.clampT;
         TextureCache_ActivateTexture( 0, current );
         cache.hits++;
         return;
      }
      current = current->next_alike;
   }
   cache.misses++;

   GLN_ActiveTexture(GL_TEXTURE0);

   pCurrent = TextureCache_AddTop();

   GLN_BindTexture( GL_TEXTURE_2D, pCurrent->glName );

   pCurrent->address = gSP.bgImage.address;
   pCurrent->crc = crc;
   bucket_add( pCurrent );

   pCurrent->format = gSP.bgImage.format;
   pCurrent->size = gSP.bgImage.size;

   pCurrent->width = gSP.bgImage.width;
   pCurrent->height = gSP.bgImage.height;

   pCurrent->clampWidth = gSP.bgImage.width;
   pCurrent->clampHeight = gSP.bgImage.height;
   pCurrent->palette = gSP.bgImage.palette;
   pCurrent->maskS = 0;
   pCurrent->maskT = 0;
   pCurrent->mirrorS = 0;
   pCurrent->mirrorT = 0;
   pCurrent->clampS = gSP.bgImage.clampS;
   pCurrent->clampT = gSP.bgImage.clampT;
   pCurrent->line = 0;
   pCurrent->tMem = 0;
   pCurrent->lastDList = __RSP.DList;
   pCurrent->frameBufferTexture = false;

   pCurrent->realWidth = gSP.bgImage.width;
   pCurrent->realHeight = gSP.bgImage.height;

   pCurrent->scaleS = 1.0f / (float)(pCurrent->realWidth);
   pCurrent->scaleT = 1.0f / (float)(pCurrent->realHeight);

   pCurrent->shiftScaleS = 1.0f;
   pCurrent->shiftScaleT = 1.0f;

   pCurrent->offsetS = 0.5f;
   pCurrent->offsetT = 0.5f;

   _loadBackground( pCurrent );
   TextureCache_ActivateTexture( 0, pCurrent );

   cache.cachedBytes += pCurrent->textureBytes;
   cache.current[0] = pCurrent;
}

int _texture_compare(uint32_t t, CachedTexture *current, uint32_t crc,  uint32_t width, uint32_t height, uint32_t clampWidth, uint32_t clampHeight)
{
   return  ((current != NULL) &&
         (current->crc == crc) &&
         (current->width == width) &&
         (current->height == height) &&
         (current->clampWidth == clampWidth) &&
         (current->clampHeight == clampHeight) &&
         (current->maskS == gSP.textureTile[t]->masks) &&
         (current->maskT == gSP.textureTile[t]->maskt) &&
         (current->mirrorS == gSP.textureTile[t]->mirrors) &&
         (current->mirrorT == gSP.textureTile[t]->mirrort) &&
         (current->clampS == gSP.textureTile[t]->clamps) &&
         (current->clampT == gSP.textureTile[t]->clampt) &&
         (current->format == gSP.textureTile[t]->format) &&
         (current->size == gSP.textureTile[t]->size));
}

static
void _updateShiftScale(uint32_t _t, CachedTexture *_pTexture)
{
	_pTexture->shiftScaleS = 1.0f;
	_pTexture->shiftScaleT = 1.0f;

	if (gSP.textureTile[_t]->shifts > 10)
		_pTexture->shiftScaleS = (float)(1 << (16 - gSP.textureTile[_t]->shifts));
	else if (gSP.textureTile[_t]->shifts > 0)
		_pTexture->shiftScaleS /= (float)(1 << gSP.textureTile[_t]->shifts);

	if (gSP.textureTile[_t]->shiftt > 10)
		_pTexture->shiftScaleT = (float)(1 << (16 - gSP.textureTile[_t]->shiftt));
	else if (gSP.textureTile[_t]->shiftt > 0)
		_pTexture->shiftScaleT /= (float)(1 << gSP.textureTile[_t]->shiftt);
}

void TextureCache_Update( uint32_t _t )
{
   CachedTexture *current;
   CachedTexture *pCurrent;
   uint32_t crc;
   struct TextureParams params;
   struct TileSizes sizes;

   switch (gSP.textureTile[_t]->textureMode)
   {
      case TEXTUREMODE_BGIMAGE:
         _updateBackground();
         return;
      case TEXTUREMODE_FRAMEBUFFER:
         FrameBuffer_ActivateBufferTexture( _t, gSP.textureTile[_t]->frameBuffer );
         return;
      case TEXTUREMODE_FRAMEBUFFER_BG:
         FrameBuffer_ActivateBufferTextureBG( _t, gSP.textureTile[_t]->frameBuffer );
         return;
   }

	if (gDP.otherMode.textureLOD == G_TL_LOD && gSP.texture.level == gSP.texture.tile && _t == 1 && cache.current[0])
   {
		cache.current[1] = cache.current[0];
		TextureCache_ActivateTexture(_t, cache.current[_t]);
		return;
	}

   if (gSP.texture.tile == 7 && _t == 0 && gSP.textureTile[0] == gDP.loadTile && gDP.loadTile->loadType == LOADTYPE_BLOCK && gSP.textureTile[0]->tmem == gSP.textureTile[1]->tmem)
		gSP.textureTile[0] = gSP.textureTile[1];

   _calcTileSizes(_t, &sizes, gDP.loadTile);

   params.width = sizes.width;
   params.height = sizes.height;
   params.clampWidth = sizes.clampWidth;
   params.clampHeight = sizes.clampHeight;
   params.maskS = gSP.textureTile[_t]->masks;
   params.maskT = gSP.textureTile[_t]->maskt;
   params.mirrorS = gSP.textureTile[_t]->mirrors;
   params.mirrorT = gSP.textureTile[_t]->mirrort;
   params.clampS = gSP.textureTile[_t]->clamps;
   params.clampT = gSP.textureTile[_t]->clampt;
   params.format = gSP.textureTile[_t]->format;
   params.size = gSP.textureTile[_t]->size;

   crc = _calculateCRC(_t, &params );

   //before we traverse cache, check to see if texture is already bound:
   if (_texture_compare(_t, cache.current[_t], crc, params.width, params.height, params.clampWidth, params.clampHeight))
   {
      _updateShiftScale(_t, cache.current[_t]);
      TextureCache_ActivateTexture(_t, cache.current[_t]);
      return;
   }

   current = *bucket_of(crc);
   while (current)
   {
      if (_texture_compare(_t, current, crc, params.width, params.height, params.clampWidth, params.clampHeight))
      {
         _updateShiftScale(_t, current);
         TextureCache_ActivateTexture(_t, current );
         cache.hits++;
         return;
      }
      current = current->next_alike;
   }
   cache.misses++;

   GLN_ActiveTexture( GL_TEXTURE0 + _t);

   pCurrent = TextureCache_AddTop();

   GLN_BindTexture( GL_TEXTURE_2D, pCurrent->glName );

   pCurrent->address = gDP.textureImage.address;

   pCurrent->crc = crc;
   bucket_add( pCurrent );

   pCurrent->format = gSP.textureTile[_t]->format;
   pCurrent->size   = gSP.textureTile[_t]->size;

   pCurrent->width = sizes.width;
   pCurrent->height = sizes.height;

   pCurrent->clampWidth = sizes.clampWidth;
   pCurrent->clampHeight = sizes.clampHeight;

   pCurrent->palette = gSP.textureTile[_t]->palette;

   pCurrent->maskS = gSP.textureTile[_t]->masks;
   pCurrent->maskT = gSP.textureTile[_t]->maskt;
   pCurrent->mirrorS = gSP.textureTile[_t]->mirrors;
   pCurrent->mirrorT = gSP.textureTile[_t]->mirrort;
   pCurrent->clampS = gSP.textureTile[_t]->clamps;
   pCurrent->clampT = gSP.textureTile[_t]->clampt;
   pCurrent->line = gSP.textureTile[_t]->line;
   pCurrent->tMem = gSP.textureTile[_t]->tmem;
   pCurrent->lastDList = __RSP.DList;

   pCurrent->realWidth = sizes.realWidth;
   pCurrent->realHeight = sizes.realHeight;

   pCurrent->scaleS = 1.0f / (float)(pCurrent->realWidth);
   pCurrent->scaleT = 1.0f / (float)(pCurrent->realHeight);

   pCurrent->offsetS = 0.5f;
   pCurrent->offsetT = 0.5f;

   pCurrent->shiftScaleS = 1.0f;
   pCurrent->shiftScaleT = 1.0f;

	_updateShiftScale(_t, pCurrent);

   _load(_t, pCurrent );
   TextureCache_ActivateTexture(_t, pCurrent );

   cache.cachedBytes += pCurrent->textureBytes;

   cache.current[_t] = pCurrent;
}

void TextureCache_ActivateNoise(uint32_t t)
{
   GLN_ActiveTexture(GL_TEXTURE0 + t);
   GLN_BindTexture(GL_TEXTURE_2D, cache.glNoiseNames[__RSP.DList & 0x1F]);
   GLN_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT );
   GLN_TexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT );
}
