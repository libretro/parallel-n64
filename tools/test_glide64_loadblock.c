/* test_glide64_loadblock -- LoadBlock and LoadTile (Graphics/RDP/rdp_load.h, of
 * GLideN64, Glide64, glN64 and Rice).
 *
 * LoadBlock puts 64 bits after 64 bits into TMEM, round its end, and by the lines
 * that the command's dxt counts: those of an odd one with their halves the other
 * way round, and as much further on as the tile's own line says. LoadTile has the
 * halves of every other line's the other way round, each @bpl bytes on in RDRAM.
 *
 * Neither needs its texels to begin at a word of RDRAM.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

/* a tile of 16-bit texels, @words times 64 bits a line, @line of them apart in TMEM:
 * the last of those that are for the same place stays */
static void tile(int words, int rows, int at, int line, uint32_t off, uint32_t bpl)
{
   int from[512], swapped[512], i, y;

   for (i = 0; i < 2 * WORDS + 4; i++)
      rdram[i] = 0x01020304u * (uint32_t)(i + 1) + (uint32_t)i;
   memset(tmem, 0xee, sizeof(tmem));
   for (i = 0; i < 512; i++)
      from[i] = -1, swapped[i] = 0;
   for (y = 0; y < rows; y++)
      for (i = 0; i < words; i++)
      {
         const int to = (at + i + y * line) & 511;
         const int src = (int)off + y * (int)bpl + i * 8;
         if (src + 7 >= (int)sizeof(rdram))
            break;
         from[to]    = src;
         swapped[to] = y & 1;
      }

   rdp_load((uint8_t*)tmem, (const uint8_t*)rdram, sizeof(rdram) - 1, off, bpl, 2, 2, (uint32_t)at, (uint32_t)line, (uint32_t)words * 4, (uint32_t)rows, 0);

   for (i = 0; i < 512; i++)
      if (!is_from(i, from[i], swapped[i]))
      {
         fprintf(stderr, "LoadTile %d words by %d from byte %u (%u a line) to %d, line %d: wrong at %d\n", words, rows, (unsigned)off, (unsigned)bpl, at, line, i);
         failures++;
         return;
      }
}

/* 32-bit texels halved: red and green of each four in the 64 bits @at, blue and
 * alpha 2048 bytes on, both round the end of their half */
static void halves(int texels, int rows, int at, int line, uint32_t off, uint32_t bpl)
{
   const uint8_t *ram = (const uint8_t*)rdram;
   uint8_t want[4096];
   int i, y;

   for (i = 0; i < 2 * WORDS + 4; i++)
      rdram[i] = 0x01020304u * (uint32_t)(i + 1) + (uint32_t)i;
   memset(tmem, 0xee, sizeof(tmem));
   memset(want, 0xee, sizeof(want));
   texels = (texels + 1) & ~1;
   for (y = 0; y < rows; y++)
      for (i = 0; i < texels; i++)
      {
         const uint32_t from = off + (uint32_t)y * bpl + 4 * (uint32_t)i;
         const uint32_t to   = (((uint32_t)(at + y * line) * 4 + (uint32_t)i) ^ ((y & 1) << 1)) & 0x3ff;
         if ((from & ~7u) + 8 > sizeof(rdram))
            break;
         want[2 * to]             = ram[from ^ 3];
         want[2 * to + 1]         = ram[(from + 1) ^ 3];
         want[2 * to + 0x800]     = ram[(from + 2) ^ 3];
         want[2 * to + 0x800 + 1] = ram[(from + 3) ^ 3];
      }
   rdp_load((uint8_t*)tmem, ram, sizeof(rdram) - 1, off, bpl, 3, 3, (uint32_t)at, (uint32_t)line, (uint32_t)texels, (uint32_t)rows, 0);
   if (memcmp(tmem, want, sizeof(want)))
   {
      fprintf(stderr, "32 bits: %d texels by %d from byte %u (%u a line) to %d, line %d: wrong\n", texels, rows, (unsigned)off, (unsigned)bpl, at, line);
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
   for (off = 0; off < 64; off += 8)
   {
      halves(8, 3, 0, 2, off, 32);
      halves(13, 4, 250, 4, off, 56);
      halves(2, 5, 300, 1, off, 16);
      halves(20, 6, 9, 5, off, 88);
   }
   for (off = 0; off < 12; off++)
   {
      tile(2, 3, 0, 2, off, 24);
      tile(3, 4, 509, 3, off, 40);   /* round TMEM's end */
      tile(5, 5, 7, 4, off, 48);     /* more than a line */
      tile(1, 9, 100, 6, off, 16);
      tile(7, 6, 500, 9, off, 100);  /* past RDRAM's end */
   }

   if (failures)
   {
      fprintf(stderr, "test_glide64_loadblock: %d failure(s)\n", failures);
      return 1;
   }
   printf("test_glide64_loadblock: ok\n");
   return 0;
}
