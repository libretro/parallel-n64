/*
* Glide64 - Glide video plugin for Nintendo 64 emulators.
* Copyright (c) 2002  Dave2001
* Copyright (c) 2003-2009  Sergey 'Gonetz' Lipski
*
* This program is free software; you can redistribute it and/or modify
* it under the terms of the GNU General Public License as published by
* the Free Software Foundation; either version 2 of the License, or
* any later version.
*
* This program is distributed in the hope that it will be useful,
* but WITHOUT ANY WARRANTY; without even the implied warranty of
* MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
* GNU General Public License for more details.
*
* You should have received a copy of the GNU General Public License
* along with this program; if not, write to the Free Software
* Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
*/

/* LoadBlock and LoadTile: RDRAM words into texture memory. On their
 * own so that they can be built and tested without the plugin. */
#include <stdint.h>
#include <boolean.h>
#include <retro_inline.h>
#include <retro_endianness.h>

#include "TexLoadBlock.h"

/* @width 64-bit words from @offset bytes into @src, which need not be a
 * word's start */
static INLINE void load_block_line(const uint32_t *src, uint32_t *dst,
      unsigned offset, unsigned width)
{
   const uint32_t *src32 = src + (offset >> 2);
   const unsigned shift  = (offset & 3) * 8;
   unsigned length       = width * 2;

   if (!shift)
   {
      while (length--)
      {
         const uint32_t word = *src32++;
         *dst++ = SWAP32(word);
      }
   }
   else if (length)
   {
      uint32_t word = *src32++;
      while (length--)
      {
         const uint32_t next = *src32++;
         const uint32_t both = word << shift | next >> (32 - shift);
         *dst++ = SWAP32(both);
         word   = next;
      }
   }
}

static INLINE void dxt_swap(uint32_t *line, int width)
{
   while (width--)
   {
      line[0] ^= line[1];
      line[1] ^= line[0];
      line[0] ^= line[1];
      line += 2;
   }
}

void loadTile(uint32_t *src, uint32_t *dst,
      int width, int step, int height, int line, int off, uint32_t *end)
{
   unsigned odd = 0;

   while (height-- && end > dst)
   {
      const int room  = (int)((end - dst) >> 1);
      const int words = width < room ? width : room;
      load_block_line(src, dst, off, words);

      if (odd)
         dxt_swap(dst, words);

      dst += step * 2;
      off += line;
      odd ^= 1;
   }
}

void loadBlock(uint32_t *src, uint32_t *dst, uint32_t off, int dxt, int cnt)
{
   /* The texture coordinate step accumulates modulo 2^32, and a run of
    * swapped words lasts while its top bit is set: unsigned, so that
    * the wrap is defined. */
   uint32_t v16 = 0;
   int32_t length = cnt;

   load_block_line(src, dst, off, cnt);

   while (length-- > 0)
   {
      int32_t v18 = 0;

      dst += 2;
      v16 += (uint32_t)dxt;

      while ((v16 & 0x80000000u) && length--)
      {
         ++v18;
         v16 += (uint32_t)dxt;
      }

      dxt_swap(dst, v18);
      dst += v18 * 2;
   }
}
