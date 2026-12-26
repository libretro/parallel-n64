#ifndef _RDP_YUV_H_
#define _RDP_YUV_H_

/* YUV texels in TMEM, as the RDP has them. C89.
 *
 * In RDRAM two texels are four bytes: U, the first's Y, V, the second's Y. A
 * load puts them apart: U and V in the low half of TMEM, the two Y at the same
 * place in the high half. So a line of a tile holds eight texels to its 64
 * bits, and an odd line has the halves of each 64 bits swapped, as any
 * texture's has.
 *
 * @tmem is TMEM as its 4096 bytes, in its own order. */

#include <stdint.h>

#include <retro_inline.h>

/* @qwords times 64 bits of RDRAM (its words in the host's order, @last its last
 * address) from @address, to the pair of texels @pair on of the line that
 * starts at the 64 bits @at; @odd: of an odd line. Past RDRAM nothing is read. */
static INLINE void rdp_yuv_load(uint8_t *tmem, const uint8_t *rdram, uint32_t last,
      uint32_t address, uint32_t qwords, uint32_t at, uint32_t pair, uint32_t odd)
{
   const uint32_t swap = (odd & 1) << 2;
   uint32_t n = qwords << 1;
   uint32_t to = (at << 3) + (pair << 1);

   if (address > last)
      return;
   if (n > (last - address + 1) >> 2)
      n = (last - address + 1) >> 2;

   for (; n; n--, address += 4, to += 2)
   {
      const uint32_t uv = (to ^ swap) & 0x7fe;
      const uint32_t y  = uv | 0x800;
      tmem[uv]     = rdram[(address + 0) ^ 3];
      tmem[y]      = rdram[(address + 1) ^ 3];
      tmem[uv + 1] = rdram[(address + 2) ^ 3];
      tmem[y + 1]  = rdram[(address + 3) ^ 3];
   }
}

/* LoadTile: @height lines of @width texels, @bpl bytes of RDRAM apart and @line
 * times 64 bits of TMEM */
static INLINE void rdp_yuv_load_tile(uint8_t *tmem, const uint8_t *rdram, uint32_t last,
      uint32_t address, uint32_t bpl, uint32_t at, uint32_t line, uint32_t width, uint32_t height)
{
   uint32_t y;
   for (y = 0; y < height; y++, address += bpl, at += line)
      rdp_yuv_load(tmem, rdram, last, address, (width + 3) >> 2, at, 0, y);
}

/* LoadBlock: @qwords times 64 bits, each 1/2048ths of a line @dxt on. (The
 * tile's own @line is mostly 0: all go one after the other.) */
static INLINE void rdp_yuv_load_block(uint8_t *tmem, const uint8_t *rdram, uint32_t last,
      uint32_t address, uint32_t qwords, uint32_t at, uint32_t line, uint32_t dxt)
{
   uint32_t i, t = 0;
   /* TMEM round once is all of it */
   if (qwords > 512)
      qwords = 512;
   for (i = 0; i < qwords; i++, t += dxt)
      rdp_yuv_load(tmem, rdram, last, address + (i << 3), 1, at + line * (t >> 11), i << 1, t >> 11);
}

/* texel @x of the line that starts at the 64 bits @at, as Y << 16 | V << 8 | U */
static INLINE uint32_t rdp_yuv_texel(const uint8_t *tmem, uint32_t at, uint32_t x, uint32_t odd)
{
   const uint32_t from = ((at << 3) + x) ^ ((odd & 1) << 2);
   const uint32_t uv   = from & 0x7fe;
   return (uint32_t)tmem[(from & 0x7ff) | 0x800] << 16 | (uint32_t)tmem[uv + 1] << 8 | tmem[uv];
}

/* What the combiner gets of a YUV texel */
#define RDP_YUV_CONVERTED 0 /* RGB, by K0 to K3 */
#define RDP_YUV_RAW       1 /* U, V and Y, as they are filtered */
#define RDP_YUV_LUMA      2 /* Y alone */

/* the bits of the RDP's modes, the upper word, that say it */
#define RDP_YUV_MODE_BITS 0x00300e00u

/* In the second of two cycles, is TEXEL1 made of TEXEL0, and no tile's? */
static INLINE int rdp_yuv_texel1_is_0(uint32_t modes)
{
   return (modes & 0x00300200u) == 0x00100200u;
}

/* by the modes' upper word, for tile @second or the first. Where TEXEL1 is
 * made of TEXEL0, what TEXEL1 is: a texture that is filtered and converted
 * then is as good converted first. */
static INLINE int rdp_yuv_mode(uint32_t modes, int second)
{
   if (modes & 0x00200000u) /* copied */
      return RDP_YUV_CONVERTED;
   if (rdp_yuv_texel1_is_0(modes))
      return (modes & 0x400) ? RDP_YUV_LUMA : RDP_YUV_CONVERTED;
   return (modes & ((second && (modes & 0x00100000u)) ? 0x400 : 0x800)) ? RDP_YUV_RAW : RDP_YUV_CONVERTED;
}

/* of nine bits that go round, as the combiner takes them: the last quarter is
 * below 0 */
static INLINE uint32_t rdp_yuv_clamp(int32_t c)
{
   c &= 0x1ff;
   return c >= 0x180 ? 0 : c > 255 ? 255 : (uint32_t)c;
}

/* A texel's three colors as @u, @v and @y, by K0 to K3 with their signs:
 * A << 24 | B << 16 | G << 8 | R. Its alpha is Y. */
static INLINE uint32_t rdp_yuv_convert(int32_t u, int32_t v, int32_t y, int32_t k0, int32_t k1, int32_t k2, int32_t k3)
{
   return (uint32_t)y << 24
      | rdp_yuv_clamp(y + (((2 * k3 + 1) * u + 0x80) >> 8)) << 16
      | rdp_yuv_clamp(y + (((2 * k1 + 1) * u + (2 * k2 + 1) * v + 0x80) >> 8)) << 8
      | rdp_yuv_clamp(y + (((2 * k0 + 1) * v + 0x80) >> 8));
}

/* @c of rdp_yuv_texel as the combiner gets it, by @mode, in that order */
static INLINE uint32_t rdp_yuv_rgba(uint32_t c, int mode, int32_t k0, int32_t k1, int32_t k2, int32_t k3)
{
   const int32_t y = (int32_t)(c >> 16 & 0xff);
   const int32_t v = (int32_t)(c >> 8 & 0xff) - 128;
   const int32_t u = (int32_t)(c & 0xff) - 128;

   if (mode == RDP_YUV_LUMA)
      return (uint32_t)y * 0x01010101u;
   if (mode == RDP_YUV_RAW)
      return (uint32_t)y << 24 | (uint32_t)y << 16 | (v < 0 ? 0u : (uint32_t)v) << 8 | (u < 0 ? 0u : (uint32_t)u);
   return rdp_yuv_convert(u, v, y, k0, k1, k2, k3);
}

/* The modes convert a texture of any format, red as U, green as V and blue as
 * Y: how one that is not YUV is, RDP_YUV_RAW for as it is. (One that is copied
 * is, where YUV is made RGB all the same.) */
static INLINE int rdp_rgb_mode(uint32_t modes, int second)
{
   return (modes & 0x00200000u) ? RDP_YUV_RAW : rdp_yuv_mode(modes, second);
}

/* @count texels of 32 bits by such a @mode, in place; red is the byte @red
 * bits up, 0 or 16, and blue the other */
static INLINE void rdp_rgb_convert(uint32_t *texels, uint32_t count, int mode, int red,
      int32_t k0, int32_t k1, int32_t k2, int32_t k3)
{
   const int blue = 16 - red;
   uint32_t i;
   if (mode == RDP_YUV_RAW)
      return;
   for (i = 0; i < count; i++)
   {
      const uint32_t c = texels[i];
      const uint32_t y = c >> blue & 0xff;
      uint32_t to;
      if (mode == RDP_YUV_LUMA)
      {
         texels[i] = y * 0x01010101u;
         continue;
      }
      to = rdp_yuv_convert((int32_t)(c >> red & 0xff), (int32_t)(c >> 8 & 0xff), (int32_t)y, k0, k1, k2, k3);
      texels[i] = (to & 0xff00ff00u) | (to & 0xff) << red | (to >> 16 & 0xff) << blue;
   }
}

/* What a cache tells textures of the same texels apart by, in two words: 0 for
 * RDP_YUV_RAW */
static INLINE void rdp_yuv_key(uint32_t key[2], int mode, int32_t k0, int32_t k1, int32_t k2, int32_t k3)
{
   key[0] = (uint32_t)(mode == RDP_YUV_RAW ? 0 : mode + 1) << 18;
   key[1] = 0;
   if (mode == RDP_YUV_CONVERTED)
   {
      key[0] |= (uint32_t)(k0 & 0x1ff) << 9 | (uint32_t)(k1 & 0x1ff);
      key[1]  = (uint32_t)(k2 & 0x1ff) << 9 | (uint32_t)(k3 & 0x1ff);
   }
}

#endif
