/* test_glide64_loadblock -- LoadBlock (Graphics/RDP/rdp_load.h, of GLideN64,
 * Glide64, glN64 and Rice) and Glide64's LoadTile (its TexLoadBlock.c).
 *
 * LoadBlock puts 64 bits after 64 bits into TMEM, round its end, and by the lines
 * that the command's dxt counts: those of an odd one with their halves the other
 * way round, and as much further on as the tile's own line says. LoadTile copies
 * whole lines and swaps the halves on every other one.
 *
 * Neither needs its texels to begin at a word of RDRAM.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../mupen64plus-video-glide64/src/Glide64/TexLoadBlock.h"
#include "../Graphics/RDP/rdp_load.h"

static int failures;

#define WORDS 64

static uint32_t swap32(uint32_t x)
{
   return (x >> 24) | ((x >> 8) & 0xff00) | ((x << 8) & 0xff0000) | (x << 24);
}

static uint32_t rdram[2 * WORDS + 4], tmem[1024];

/* what TMEM has at the 64 bits @at: those from byte @from of RDRAM, their
 * halves the other way round or not; -1 for what was there before */
static int is_from(int at, int from, int swapped)
{
   int i;
   for (i = 0; i < 8; i++)
   {
      const int src = from + (swapped ? i ^ 4 : i);
      const unsigned got = swap32(tmem[at * 2 + (i >> 2)]) >> (24 - 8 * (i & 3)) & 0xff;
      if (got != (from < 0 ? 0xeeu : rdram[src >> 2] >> (24 - 8 * (src & 3)) & 0xff))
         return 0;
   }
   return 1;
}

/* a block of 16-bit texels: each 64 bits by their line, and nothing else */
static void block(uint32_t dxt, int words, int at, int line, uint32_t off)
{
   int from[512], swapped[512], i;

   for (i = 0; i < 2 * WORDS + 4; i++)
      rdram[i] = 0x01020304u * (uint32_t)(i + 1) + (uint32_t)i;
   memset(tmem, 0xee, sizeof(tmem));
   for (i = 0; i < 512; i++)
      from[i] = -1, swapped[i] = 0;
   for (i = 0; i < words; i++)
   {
      const int t = (int)((uint32_t)i * dxt >> 11), to = (at + i + t * line) & 511;
      from[to]    = (int)off + i * 8;
      swapped[to] = t & 1;
   }

   rdp_load((uint8_t*)tmem, (const uint8_t*)rdram, sizeof(rdram) - 1, off, 0, 2, 2, (uint32_t)at, (uint32_t)line, (uint32_t)words * 4, 1, dxt);

   for (i = 0; i < 512; i++)
      if (!is_from(i, from[i], swapped[i]))
      {
         fprintf(stderr, "LoadBlock dxt %u, %d words from byte %u to %d, line %d: wrong at %d\n", (unsigned)dxt, words, (unsigned)off, at, line, i);
         failures++;
         return;
      }
}

static void tile(void)
{
   uint32_t src[64];
   uint32_t dst[64];
   int i, row;

   for (i = 0; i < 64; i++)
   {
      src[i] = 0x11223344u + (uint32_t)i * 0x01010101u;
      dst[i] = 0xdeadbeefu;
   }

   /* 3 lines of 2 words, 24 bytes apart in the source */
   loadTile(src, dst, 2, 2, 3, 24, 8, dst + 63);

   for (row = 0; row < 3; row++)
      for (i = 0; i < 2; i++)
      {
         const uint32_t *s = src + 2 + row * 6 + 2 * i;
         const uint32_t lo = swap32(s[0]), hi = swap32(s[1]);
         const uint32_t *d = dst + row * 4 + 2 * i;
         if (d[0] != ((row & 1) ? hi : lo) || d[1] != ((row & 1) ? lo : hi))
         {
            fprintf(stderr, "loadTile: line %d word %d is %08x %08x\n", row, i, (unsigned)d[0], (unsigned)d[1]);
            failures++;
            return;
         }
      }
   if (dst[12] != 0xdeadbeefu)
   {
      fprintf(stderr, "loadTile: wrote past its lines\n");
      failures++;
   }
}

/* no texel past RDRAM's end is read, and no more than there is of TMEM written */
static void ends(void)
{
   memset(tmem, 0xee, sizeof(tmem));
   rdp_load((uint8_t*)tmem, (const uint8_t*)rdram, sizeof(rdram) - 1, sizeof(rdram) - 16, 0, 2, 2, 0, 0, 4096, 1, 0);
   if (!is_from(1, (int)sizeof(rdram) - 8, 0) || !is_from(2, -1, 0))
   {
      fprintf(stderr, "LoadBlock: past RDRAM's end\n");
      failures++;
   }
}

/* from any byte of RDRAM, which has the four of a word the other way round */
static void from_byte(uint32_t off)
{
   uint32_t src[24];
   uint32_t dst[18];
   int i;

   for (i = 0; i < 24; i++)
      src[i] = 0x01020304u * (uint32_t)(i + 1) + (uint32_t)i;
   for (i = 0; i < 18; i++)
      dst[i] = 0xdeadbeefu;
   loadTile(src, dst, 8, 8, 1, 64, (int)off, dst + 16);
   for (i = 0; i < 64; i++)
   {
      const uint32_t at = off + (uint32_t)i;
      const unsigned want = src[at >> 2] >> (24 - 8 * (at & 3)) & 0xff;
      const unsigned got = swap32(dst[i >> 2]) >> (24 - 8 * (i & 3)) & 0xff;
      if (got != want)
      {
         fprintf(stderr, "loadTile from byte %u: byte %d is %02x, not %02x\n", (unsigned)off, i, got, want);
         failures++;
         return;
      }
   }
   if (dst[16] != 0xdeadbeefu || dst[17] != 0xdeadbeefu)
   {
      fprintf(stderr, "loadTile from byte %u: wrote past its words\n", (unsigned)off);
      failures++;
   }
}

int main(void)
{
   static const uint32_t steps[] = { 0, 1, 100, 410, 512, 683, 1024, 2047, 2048, 4095 };
   uint32_t off;
   unsigned i;

   for (i = 0; i < sizeof(steps) / sizeof(steps[0]); i++)
   {
      block(steps[i], WORDS, 0, 0, 0);
      block(steps[i], WORDS, 500, 0, 0);
      block(steps[i], 17, 32, 0, 0);
      block(steps[i], 16, 32, 3, 0);
      block(steps[i], 1, 511, 0, 0);
      block(steps[i], 0, 0, 0, 0);
   }
   for (off = 0; off < 12; off++)
      block(512, 32, 8, 0, off);
   ends();
   tile();
   for (off = 0; off < 12; off++)
      from_byte(off);

   if (failures)
   {
      fprintf(stderr, "test_glide64_loadblock: %d failure(s)\n", failures);
      return 1;
   }
   printf("test_glide64_loadblock: ok\n");
   return 0;
}
