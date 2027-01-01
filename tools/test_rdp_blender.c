/* The RDP's blender as a GPU can have it (Graphics/RDP/rdp_blender.c),
 * against the RDP's P * A + M * B worked out here, for every blender with and
 * without FORCE_BL, ALPHA_CVG_SEL and CVG_X_ALPHA, of one cycle and two:
 *
 *   * what it says is all there is to it is, by the color it moves the
 *     pixel's to and the blend it asks for;
 *   * it says no where the coverage kept or the shade's alpha is a factor of
 *     what is there, and yes to the render modes games draw most with;
 *   * a cycle that goes between two colors by the pixel's or the shade's
 *     alpha is the caller's, given here as the caller has it. C89. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "rdp_blender.h"

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } } while (0)

static const float pixel[4] = { 0.31f, 0.12f, 0.25f, 0.4f };
static const float memory[3] = { 0.2f, 0.37f, 0.11f };
static const float blend[4] = { 0.05f, 0.3f, 0.22f, 0.8f };
static const float fog[4] = { 0.28f, 0.02f, 0.17f, 0.3f };

static const float *color_of(unsigned k, const float *now)
{
   return k == 0 ? now : k == 1 ? memory : k == 2 ? blend : fog;
}

/* returns 0 where a factor is not known here */
static int cycle_of(uint32_t l, int at, const float *now, float *out, float *sum)
{
   const unsigned p = l >> (at + 12) & 3, a = l >> (at + 8) & 3, m = l >> (at + 4) & 3, b = l >> at & 3;
   const float *pc = color_of(p, now), *mc = color_of(m, now);
   const float af = a == 0 ? (l & 0x3000) == 0x2000 ? 1.0f : pixel[3] : a == 1 ? fog[3] : 0.0f;
   const float bf = b == 0 ? 1.0f - af : b == 2 ? 1.0f : 0.0f;
   float r[3];
   int i;
   if (a == 2 || b == 1)
      return 0;
   for (i = 0; i < 3; i++)
      r[i] = pc[i] * af + mc[i] * bf;
   memcpy(out, r, sizeof(r));
   *sum = af + bf;
   return 1;
}

static float factor(enum rdp_blender_factor f)
{
   if (f == RDP_BLENDER_CONSTANT || f == RDP_BLENDER_INV_CONSTANT)
      return f == RDP_BLENDER_CONSTANT ? fog[3] : 1.0f - fog[3];
   return f == RDP_BLENDER_ZERO ? 0.0f : f == RDP_BLENDER_ONE ? 1.0f : f == RDP_BLENDER_ALPHA ? pixel[3] : 1.0f - pixel[3];
}

/* between two colors, neither what is there, by an alpha of the pixel's */
static int own_alpha(uint32_t l, int at)
{
   const unsigned p = l >> (at + 12) & 3, a = l >> (at + 8) & 3, m = l >> (at + 4) & 3;
   return p != 1 && m != 1 && p != m && (a == 2 || (a == 0 && (l & 0x3000) != 0x2000));
}

static void every(void)
{
   unsigned long compared = 0;
   uint32_t bl, low;
   int two;

   for (two = 0; two < 2; two++)
      for (low = 0; low < 8; low++)
         for (bl = 0; bl < 0x10000; bl++)
         {
            const uint32_t l = bl << 16 | low << 12;
            const int first = 18, last = two ? 16 : 18;
            float now[3], want[3], got[3], sum = 1.0f, sum1 = 1.0f;
            rdp_blender b;
            int i, ok = 1;

            if (!two && (bl & 0x3333))
               continue;
            if (!rdp_blender_solve(l, two, blend, fog, &b))
               continue;
            memcpy(now, pixel, sizeof(now));
            if (two)
            {
               /* (one that reads what is there is given alone: not compared) */
               if ((l >> (first + 12) & 3) == 1 || (l >> (first + 4) & 3) == 1 || own_alpha(l, first))
                  continue;
               ok = cycle_of(l, first, now, now, &sum1);
            }
            if (low & 4)
            {
               if (own_alpha(l, last))
                  continue;
               ok = ok && cycle_of(l, last, now, want, &sum);
            }
            else
               memcpy(want, color_of(l >> (last + 12) & 3, now), sizeof(want));
            /* (past 1 the RDP's wraps: no game means that) */
            if (!ok || sum > 1.001f || sum1 > 1.001f)
               continue;
            for (i = 0; i < 3; i++)
            {
               float c = pixel[i];
               if (b.goes)
                  c += (b.toward[i] - c) * b.toward[3];
               got[i] = c * factor(b.src) + memory[i] * factor(b.dst);
            }
            compared++;
            if (fabs(got[0] - want[0]) > 0.001 || fabs(got[1] - want[1]) > 0.001 || fabs(got[2] - want[2]) > 0.001)
            {
               if (failures++ < 10)
                  printf("FAILED %08lx of %d: %f %f %f, not %f %f %f\n", (unsigned long)l, two + 1,
                        got[0], got[1], got[2], want[0], want[1], want[2]);
            }
         }
   CHECK(compared > 50000);
}

static int asks(uint32_t l, int two, enum rdp_blender_factor src, enum rdp_blender_factor dst, int goes)
{
   rdp_blender b;
   return rdp_blender_solve(l, two, blend, fog, &b) && b.src == src && b.dst == dst && b.goes == goes;
}

static void known(void)
{
   rdp_blender b;
   /* opaque, translucent, a line's, an edge's */
   CHECK(asks(0x00442078, 0, RDP_BLENDER_ONE, RDP_BLENDER_ZERO, 0));
   CHECK(asks(0x004049D8, 0, RDP_BLENDER_ALPHA, RDP_BLENDER_INV_ALPHA, 0));
   CHECK(asks(0x00407858, 0, RDP_BLENDER_ALPHA, RDP_BLENDER_INV_ALPHA, 0));
   CHECK(asks(0x00443078, 0, RDP_BLENDER_ONE, RDP_BLENDER_ZERO, 0));
   /* the same second, the fog's by the shade's alpha first: the caller's */
   CHECK(asks(0xC8112078, 1, RDP_BLENDER_ONE, RDP_BLENDER_ZERO, 0));
   CHECK(asks(0xC81049D8, 1, RDP_BLENDER_ALPHA, RDP_BLENDER_INV_ALPHA, 0));
   /* and by its own */
   CHECK(asks(0xC4112078, 1, RDP_BLENDER_ONE, RDP_BLENDER_ZERO, 1));
   CHECK(asks(0xC41049D8, 1, RDP_BLENDER_ALPHA, RDP_BLENDER_INV_ALPHA, 1));
   /* added */
   CHECK(asks(0x04484340, 0, RDP_BLENDER_CONSTANT, RDP_BLENDER_ONE, 0));
   /* and with the fog's by the shade's alpha first */
   CHECK(asks(0xC9124340, 1, RDP_BLENDER_CONSTANT, RDP_BLENDER_ONE, 0));
   /* by the fog's alpha, and what it leaves */
   CHECK(asks(0x04404000, 0, RDP_BLENDER_CONSTANT, RDP_BLENDER_INV_CONSTANT, 0));
   CHECK(asks(0xC9104000, 1, RDP_BLENDER_CONSTANT, RDP_BLENDER_INV_CONSTANT, 0));
   CHECK(asks(0x44004000, 0, RDP_BLENDER_INV_CONSTANT, RDP_BLENDER_CONSTANT, 0));
   CHECK(rdp_blender_solve(0xC9124340, 1, blend, fog, &b) && b.constant == fog[3]);
   /* the coverage kept and the shade's alpha */
   CHECK(!rdp_blender_solve(0x00444000, 0, blend, fog, &b));
   CHECK(!rdp_blender_solve(0x08404000, 0, blend, fog, &b));
}

int main(void)
{
   every();
   known();
   printf("rdp blender: %s\n", failures ? "FAILED" : "ok");
   return failures ? 1 : 0;
}
