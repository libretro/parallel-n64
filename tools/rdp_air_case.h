#ifndef RDP_AIR_CASE_H
#define RDP_AIR_CASE_H

/* What tools/test_rdp_air.c runs parallel-RDP's shaders on and, on a Mac,
 * tools/test_rdp_metal.c after it: buffers and textures filled from a seed,
 * so a case is a few numbers and what comes of them. C89. */
#include <stdint.h>

#define RAC_WORDS   65536u   /* of each buffer */
#define RAC_SIDE    64u      /* of each texture, and its layers: */
#define RAC_LAYERS  4u
#define RAC_MAGIC   0x31434152u
#define RAC_FIRST   "atomics_of_11.library" /* a kernel in Metal 1.1's AIR */

/* A file of cases, <shader>.cases next to <shader>.metallib, all of it
 * 32-bit words: RAC_MAGIC, the three sizes of a threadgroup, how many
 * places and for each its kind, index and whether it is written; how many
 * cases, and for each its seed, how many threadgroups across, and for each
 * written buffer how many words changed, then each one's place and value;
 * for a written texture the four components of every texel. */

static uint32_t rac_next(uint32_t *state)
{
   uint32_t x = *state;
   x ^= x << 13;
   x ^= x >> 17;
   x ^= x << 5;
   *state = x;
   return x * 0x9e3779b1u;
}

/* Words for the buffer at @index of the case @seed. What is in it goes by
 * the seed: anything, small numbers, four small bytes, or some of each, so
 * that what is an index mostly is one within bounds. Constants are small
 * and seldom none. */
static void rac_fill(uint32_t *words, unsigned count, uint32_t seed, unsigned index, int is_constants)
{
   uint32_t state = (seed * 0x01000193u ^ (index + 1) * 0x85ebca6bu) | 1u;
   const unsigned mode = is_constants ? 1 + 2 * (seed & 1u) : (seed >> 1 & 3u);
   unsigned i;
   for (i = 0; i < 8; i++)
      rac_next(&state);
   for (i = 0; i < count; i++)
   {
      uint32_t x = rac_next(&state);
      const uint32_t how = rac_next(&state);
      const unsigned this_one = mode < 3 ? mode : (how & 7u) == 0 ? 0 : 1 + (how & 1u);
      if (this_one == 1)
         x &= (how >> 8 & 7u) ? (1u << (how >> 11 & 7u)) - 1u : 1023u;
      else if (this_one == 2)
         x &= 0x01010101u * ((1u << (how >> 11 & 3u)) | 1u);
      if (is_constants && (how >> 16 & 3u))
         x |= 8u << (how >> 18 & 7u);
      words[i] = x;
   }
}

/* a texel of a texture of unsigned integers of @bits each */
static uint32_t rac_texel(uint32_t seed, unsigned index, unsigned x, unsigned y, unsigned layer, unsigned component)
{
   uint32_t state = (seed ^ (index + 9) * 0x27d4eb2fu ^ (x + y * 131u + layer * 40503u + component * 77777u)) | 1u;
   rac_next(&state);
   rac_next(&state);
   return rac_next(&state) >> 24;
}

#endif
