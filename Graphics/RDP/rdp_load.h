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

#if !defined(MSB_FIRST) && (defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2))
#define RDP_LOAD_SSE2 1
#include <emmintrin.h>
#elif !defined(MSB_FIRST) && (defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(_M_ARM64))
#define RDP_LOAD_NEON 1
#include <arm_neon.h>
#endif

/* how many of an image's texels, of @image bits (0 to 3 for 4 to 32), are 64 bits */
#define RDP_LOAD_TEXELS(image) (16u >> (image))

/* the 16 bits of TMEM that texel @s of a line is in, for a tile of @size */
#define RDP_LOAD_SHORT(size, s) ((size) == 0 ? (s) >> 2 : (size) == 1 ? (s) >> 1 : (s))

/* Of tiles of 32 bits only RGBA's have their halves apart in TMEM, and YUV's a way
 * of their own. One of another format is loaded and read as if it were of CI and 16
 * bits: of each 128 bits loaded the last 64 are left there. */
#define RDP_TILE_IS_CI16(format, size) ((size) == 3 && (format) > 1)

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

/* @words times 64 bits from @from of RDRAM on, one after the other, to @to in TMEM:
 * their halves the other way round on an odd line. All are to be in both. */
static INLINE void rdp_load_words(uint8_t *to, const uint8_t *rdram, uint32_t from, uint32_t words, uint32_t odd)
{
   const uint8_t *src  = rdram + (from & ~3u);
   const uint32_t high = odd ? 4 : 0;

   if (from & 3)
   {
      const uint32_t shift = (from & 3) << 3;
      uint32_t w[3], a, b;
      if (!words)
         return;
      memcpy(w, src, 4);
      for (; words; words--, src += 8, to += 8, w[0] = w[2])
      {
         memcpy(w + 1, src + 4, 8);
         a = w[0] << shift | w[1] >> (32 - shift);
         b = w[1] << shift | w[2] >> (32 - shift);
         a = SWAP32(a);
         b = SWAP32(b);
         memcpy(to + high, &a, 4);
         memcpy(to + (high ^ 4), &b, 4);
      }
      return;
   }

#if defined(RDP_LOAD_SSE2)
   for (; words >= 2; words -= 2, src += 16, to += 16)
   {
      __m128i v = _mm_loadu_si128((const __m128i*)src);
      v = _mm_or_si128(_mm_slli_epi16(v, 8), _mm_srli_epi16(v, 8));
      if (odd)
         v = _mm_shufflehi_epi16(_mm_shufflelo_epi16(v, 0x1b), 0x1b);
      else
         v = _mm_shufflehi_epi16(_mm_shufflelo_epi16(v, 0xb1), 0xb1);
      _mm_storeu_si128((__m128i*)to, v);
   }
#elif defined(RDP_LOAD_NEON)
   for (; words >= 2; words -= 2, src += 16, to += 16)
   {
      const uint8x16_t v = vld1q_u8(src);
      vst1q_u8(to, odd ? vrev64q_u8(v) : vrev32q_u8(v));
   }
#endif
   for (; words; words--, src += 8, to += 8)
   {
      uint32_t a, b;
      memcpy(&a, src, 4);
      memcpy(&b, src + 4, 4);
      a = SWAP32(a);
      b = SWAP32(b);
      memcpy(to + high, &a, 4);
      memcpy(to + (high ^ 4), &b, 4);
   }
}

#if defined(RDP_LOAD_SSE2) || defined(RDP_LOAD_NEON)
#define RDP_LOAD_HALVES 1
/* four texels of 32 bits at @src, to the 64 bits @at: as rdp_load_apart has them,
 * for a line of them that starts there */
static INLINE void rdp_load_halves(uint8_t *tmem, const uint8_t *src, uint32_t at, uint32_t odd)
{
   uint8_t *to = tmem + ((at & 0xff) << 3);
#if defined(RDP_LOAD_SSE2)
   __m128i v = _mm_loadu_si128((const __m128i*)src);
   v = _mm_or_si128(_mm_slli_epi16(v, 8), _mm_srli_epi16(v, 8));
   v = _mm_shufflehi_epi16(_mm_shufflelo_epi16(v, 0x8d), 0x8d);
   v = odd ? _mm_shuffle_epi32(v, 0x72) : _mm_shuffle_epi32(v, 0xd8);
   _mm_storel_epi64((__m128i*)to, v);
   _mm_storel_epi64((__m128i*)(to + 0x800), _mm_srli_si128(v, 8));
#else
   const uint16x8_t v   = vreinterpretq_u16_u8(vrev16q_u8(vld1q_u8(src)));
   const uint16x4x2_t h = vuzp_u16(vget_low_u16(v), vget_high_u16(v));
   uint32x2_t ba        = vreinterpret_u32_u16(h.val[0]);
   uint32x2_t rg        = vreinterpret_u32_u16(h.val[1]);
   if (odd)
   {
      ba = vrev64_u32(ba);
      rg = vrev64_u32(rg);
   }
   vst1_u8(to, vreinterpret_u8_u32(rg));
   vst1_u8(to + 0x800, vreinterpret_u8_u32(ba));
#endif
}
#endif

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
      uint32_t from = address, t = y << 11, room, run;
      if (from > last)
         continue;
      /* (none of the last that goes past it) */
      room = (last - from + 1) >> 3;
      if (room > words)
         room = words;
      for (i = 0; i < room; i += run, from += run << 3, t += run * dxt)
      {
         const uint32_t odd   = (t >> 11) & 1;
         const uint32_t start = at + (((t >> 11) * line) & 0x1ff);
         if (in_order)
         {
            /* as many as are of this line, and until TMEM's end */
            const uint32_t to = (start + i) & 0x1ff;
            run = room - i;
            if (run > 0x200 - to)
               run = 0x200 - to;
            if (dxt && (run - 1) * dxt > 0x7ff - (t & 0x7ff))
               run = (0x7ff - (t & 0x7ff)) / dxt + 1;
            rdp_load_words(tmem + (to << 3), rdram, from, run, odd);
         }
#if defined(RDP_LOAD_HALVES)
         else if (size == 3 && each == 2 && !(i & 1) && !(from & 3) && room - i >= 2 && ((t + dxt) >> 11) == (t >> 11))
         {
            run = 2;
            rdp_load_halves(tmem, rdram + from, start + (i >> 1), odd);
         }
#endif
         else
         {
            run = 1;
            rdp_load_apart(tmem, rdram, from, size, start << 2, RDP_LOAD_SHORT(size, i * each) & 0x7ff, odd);
         }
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
