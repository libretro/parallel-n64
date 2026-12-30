#ifndef _RDP_LOAD_H_
#define _RDP_LOAD_H_

/* Texels from RDRAM into TMEM, as the RDP puts them there. C89.
 *
 * It takes 64 bits of the image at a time, and puts them where the tile has the
 * texel they start with: by its own size, which need not be the image's. Each
 * goes on from TMEM's end to its start. An odd line has the halves of its 64
 * bits the other way round. YUV has a way of its own (rdp_yuv.h).
 *
 * The texels of a tile of 32 bits are halved: red and green in TMEM's lower half,
 * blue and alpha at the same place in its upper.
 *
 * @tmem is TMEM as its 4096 bytes, in its own order. */

#include <stdint.h>
#include <string.h>

#include <retro_endianness.h>
#include <retro_inline.h>

/* how many of an image's texels, of @image bits (0 to 3 for 4 to 32), are 64 bits */
#define RDP_LOAD_TEXELS(image) (16u >> (image))

/* the 16 bits of TMEM that texel @s of a line is in, for a tile of @size */
#define RDP_LOAD_SHORT(size, s) ((size) == 0 ? (s) >> 2 : (size) == 1 ? (s) >> 1 : (s))

/* the 64 bits at @address, that are not of a tile's texels in order */
static INLINE void rdp_load_apart(uint8_t *tmem, const uint8_t *rdram, uint32_t address,
      uint32_t size, uint32_t from, uint32_t to, uint32_t odd)
{
   /* (as angrylion has it, the second bit gone) */
   const uint32_t first = (from + to) & 0x7fd;
   const uint32_t upper = first & 0x400;
   uint32_t at[4], n;

   for (n = 0; n < 4; n++)
   {
      const uint32_t i = ((first + n) & 0x7ff) ^ (odd << 1);
      at[i & 3] = i & 0x3ff;
   }
   if (size == 3)
   {
      const uint32_t pair = (to & 2) ^ (odd << 1);
      for (n = 0; n < 4; n++)
      {
         const uint32_t i = at[pair + (n >> 1)] | (n & 1) << 10;
         tmem[2 * i]      = rdram[(address + 2 * n) ^ 3];
         tmem[2 * i + 1]  = rdram[(address + 2 * n + 1) ^ 3];
      }
   }
   else
      for (n = 0; n < 4; n++)
      {
         const uint32_t i = at[n ^ (odd << 1)] | upper;
         tmem[2 * i]     = rdram[(address + 2 * n) ^ 3];
         tmem[2 * i + 1] = rdram[(address + 2 * n + 1) ^ 3];
      }
}

/* @texels of an image of @image bits from @address on, on each of @rows lines
 * @bpl bytes apart, for a tile of @size, @line times 64 bits a line, at the 64
 * bits @at. A block is of one row, and @dxt 2048ths of a line go by with each 64
 * bits. RDRAM's words are in the host's order, @last its last address: past it
 * nothing is loaded. */
static INLINE void rdp_load(uint8_t *tmem, const uint8_t *rdram, uint32_t last,
      uint32_t address, uint32_t bpl, uint32_t image, uint32_t size, uint32_t at,
      uint32_t line, uint32_t texels, uint32_t rows, uint32_t dxt)
{
   const uint32_t each  = RDP_LOAD_TEXELS(image);
   const uint32_t words = (texels + each - 1) / each;
   const int in_order   = size != 3 && RDP_LOAD_SHORT(size, each) == 4;
   uint32_t y, i;

   if (image == 0) /* which hangs the RDP */
      return;
   for (y = 0; y < rows; y++, address += bpl)
   {
      uint32_t from = address, t = y << 11;
      for (i = 0; i < words; i++, from += 8, t += dxt)
      {
         const uint32_t odd   = (t >> 11) & 1;
         const uint32_t start = at + (((t >> 11) * line) & 0x1ff);
         if (from > last || last - from < 7)
            break;
         if (in_order)
         {
            uint8_t *to = tmem + (((start + i) & 0x1ff) << 3);
            uint32_t w[2], half[2];
            if (from & 3)
            {
               const uint32_t shift = (from & 3) << 3;
               const uint8_t *word  = rdram + (from & ~3u);
               uint32_t w2          = 0;
               memcpy(w, word, sizeof(w));
               memcpy(&w2, word + 8, sizeof(w2));
               w[0] = w[0] << shift | w[1] >> (32 - shift);
               w[1] = w[1] << shift | w2 >> (32 - shift);
            }
            else
               memcpy(w, rdram + from, sizeof(w));
            half[odd]     = SWAP32(w[0]);
            half[odd ^ 1] = SWAP32(w[1]);
            memcpy(to, half, sizeof(half));
         }
         else
            rdp_load_apart(tmem, rdram, from, size, start << 2, RDP_LOAD_SHORT(size, i * each) & 0x7ff, odd);
      }
   }
}

/* Those of the palettes in TMEM's upper half (as rdp_load_tlut's) that such a load,
 * rdp_load's or rdp_yuv_load's, for a tile of @format may change: all, or none
 * where it does not get there. */
static INLINE uint32_t rdp_load_palettes(uint32_t image, uint32_t format, uint32_t size,
      uint32_t at, uint32_t line, uint32_t texels, uint32_t rows, uint32_t dxt)
{
   const uint32_t words = image ? (texels + RDP_LOAD_TEXELS(image) - 1) / RDP_LOAD_TEXELS(image) : 0;
   const uint32_t lines = (rows ? rows - 1 : 0) + ((words * dxt) >> 11);

   if (size == 3 || format == 1) /* YUV: as 32 bits, a half in each */
      return 0xffff;
   return at + lines * line + (RDP_LOAD_SHORT(size, words * RDP_LOAD_TEXELS(image)) >> 2) + 1 > 0x100 ? 0xffff : 0;
}

/* LoadTLUT: a color of 16 bits is put into all four 16 bits of the 64 at @at, and
 * the next at the next, round TMEM's end: from an image of 16 bits, for a tile of
 * 4. A tile of 8 bits has them 2 apart, others 4; and an image of 8 bits has only
 * the first of each four, twice as far apart, one of 32 the first of four too, and
 * half as far. */

/* how many colors @texels of an image are, how many bytes from each to the next,
 * and which 64 bits color @i is at */
#define RDP_LOAD_TLUT_COLORS(image, texels) ((image) == 2 ? (texels) : (image) == 0 ? 0u : ((texels) + RDP_LOAD_TEXELS(image) - 1) >> (4 - (image)))
#define RDP_LOAD_TLUT_BYTES(image)          ((image) == 2 ? 2u : 8u)
#define RDP_LOAD_TLUT_AT(image, size, i)    (RDP_LOAD_SHORT(size, (i) * (64u >> (image))) >> 2)

/* @texels from @address on. Palettes are read from TMEM's upper half, but nothing
 * keeps them to it. Returns those of 16 entries that have changed there, the first
 * by bit 0. */
static INLINE uint32_t rdp_load_tlut(uint8_t *tmem, const uint8_t *rdram, uint32_t last,
      uint32_t address, uint32_t image, uint32_t size, uint32_t at, uint32_t texels)
{
   const uint32_t colors = RDP_LOAD_TLUT_COLORS(image, texels);
   uint32_t changed = 0, i;

   address &= ~1u;
   for (i = 0; i < colors && address < last; i++, address += RDP_LOAD_TLUT_BYTES(image))
   {
      const uint32_t to = (at + RDP_LOAD_TLUT_AT(image, size, i)) & 0x1ff;
      uint8_t color[2];
      uint32_t n;
      color[0] = rdram[address ^ 3];
      color[1] = rdram[(address + 1) ^ 3];
      for (n = 0; n < 8; n++)
         tmem[(to << 3) + n] = color[n & 1];
      if (to & 0x100)
         changed |= 1u << ((to >> 4) & 15);
   }
   return changed;
}

#endif
