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

#endif
