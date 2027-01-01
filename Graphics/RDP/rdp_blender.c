/* The RDP's blender as a GPU can have it (rdp_blender.h). C89. */
#include "rdp_blender.h"

enum { C_PIXEL, C_MEMORY, C_BLEND, C_FOG };
enum { A_PIXEL, A_FOG, A_SHADE, A_ZERO };
enum { B_LEFT, B_MEMORY, B_ONE, B_ZERO };

/* the pixel's color so far: the combiner's times scale, and add */
typedef struct
{
   float scale, add[3];
} linear;

/* what @color is, times @by */
static linear times(const linear *pixel, unsigned color, const float *constant, float by)
{
   linear r;
   int i;
   r.scale = color == C_PIXEL ? pixel->scale * by : 0.0f;
   for (i = 0; i < 3; i++)
      r.add[i] = (color == C_PIXEL ? pixel->add[i] : constant[i]) * by;
   return r;
}

static linear plus(linear x, linear y)
{
   int i;
   x.scale += y.scale;
   for (i = 0; i < 3; i++)
      x.add[i] += y.add[i];
   return x;
}

int rdp_blender_by_shade(uint32_t l, int two)
{
   const unsigned at = two ? 16 : 18;
   const unsigned p = l >> (at + 12) & 3, m = l >> (at + 4) & 3;

   if ((l >> (at + 8) & 3) != A_SHADE || !(l & 0x4000) || (l >> at & 3) == B_MEMORY || (p != C_MEMORY && m != C_MEMORY))
      return 0;
   /* the alpha compare, and coverage times alpha where the coverage is looked at */
   if ((l & 3) || ((l & 0x1000) && ((l & 8) || (m == C_MEMORY && (l & 0x80)))))
      return 0;
   /* the first cycle by it, between two colors */
   return !two || (l >> 26 & 3) != A_PIXEL || (l >> 30 & 3) == (l >> 22 & 3);
}

uint64_t rdp_blender_mux(uint64_t mux, uint32_t l, int two)
{
   /* A, C, B and D of the last alpha, and of the first: one cycle is either's */
   const uint32_t last = 7u << 21 | 7u << 18 | 7u << 3 | 7u, first = 7u << 12 | 7u << 9;
   uint32_t s0 = (uint32_t)(mux >> 32), s1 = (uint32_t)mux;

   if (!rdp_blender_by_shade(l, two))
      return mux;
   /* (0 - 0) * 0 + SHADE */
   s1 = (s1 & ~last) | 7u << 21 | 7u << 18 | 7u << 3 | 4u;
   if (!two)
   {
      s0 |= first;
      s1 = (s1 & ~first) | 7u << 12 | 4u << 9;
   }
   return (uint64_t)s0 << 32 | s1;
}

int rdp_blender_solve(uint32_t l, int two, const float *blend, const float *fog, rdp_blender *o)
{
   /* the coverage in the alpha's place: a whole pixel's is 1 */
   const int one = (l & 0x3000) == 0x2000;
   int force = (l & 0x4000) != 0, cycle = two ? 0 : 1, moved = 0, i;
   linear pixel;

   pixel.scale = 1.0f;
   pixel.add[0] = pixel.add[1] = pixel.add[2] = 0.0f;
   o->goes = 0;
   o->constant = fog[3];

   for (; cycle < 2; cycle++)
   {
      /* in one cycle the first's are read, above the second's */
      const unsigned at = 16 + (two && cycle ? 0 : 2);
      const unsigned p = l >> (at + 12) & 3, a = l >> (at + 8) & 3, m = l >> (at + 4) & 3, b = l >> at & 3;
      const float *pc = p == C_FOG ? fog : blend, *mc = m == C_FOG ? fog : blend;
      const int constant = a == A_ZERO || a == A_FOG || (a == A_PIXEL && one);
      const float af = a == A_ZERO ? 0.0f : a == A_FOG ? fog[3] : 1.0f;
      const int last = cycle || p == C_MEMORY || m == C_MEMORY;

      if (!cycle && last)
         /* the first reads what is there: it is the GPU's, the second left out */
         force = 1;

      if (last && !force)
      {
         o->src = p == C_MEMORY ? RDP_BLENDER_ZERO : RDP_BLENDER_ONE;
         o->dst = p == C_MEMORY ? RDP_BLENDER_ONE : RDP_BLENDER_ZERO;
         if (p != C_MEMORY && p != C_PIXEL)
            pixel = times(&pixel, p, pc, 1.0f);
         break;
      }

      if (p == C_MEMORY && m == C_MEMORY)
      {
         o->src = RDP_BLENDER_ZERO;
         o->dst = RDP_BLENDER_ONE;
         if (b == B_LEFT || b == B_ONE)
            break;
         if (b != B_ZERO || (a == A_SHADE && !(cycle && rdp_blender_by_shade(l, two))))
            return 0;
         o->dst = a == A_ZERO ? RDP_BLENDER_ZERO : a == A_FOG ? RDP_BLENDER_CONSTANT : one && a == A_PIXEL ? RDP_BLENDER_ONE : RDP_BLENDER_ALPHA;
         break;
      }

      if (p == C_MEMORY || m == C_MEMORY)
      {
         /* by the pixel's alpha, which the shade's is then, or by the draw's
          * fog alpha */
         const unsigned own = p == C_MEMORY ? m : p;
         enum rdp_blender_factor fa = RDP_BLENDER_ALPHA, fb = RDP_BLENDER_INV_ALPHA;

         if (b == B_MEMORY || (a == A_SHADE && !(cycle && rdp_blender_by_shade(l, two))))
            return 0;
         if (constant)
         {
            fa = af == 0.0f ? RDP_BLENDER_ZERO : af == 1.0f ? RDP_BLENDER_ONE : RDP_BLENDER_CONSTANT;
            fb = af == 0.0f ? RDP_BLENDER_ONE : af == 1.0f ? RDP_BLENDER_ZERO : RDP_BLENDER_INV_CONSTANT;
         }
         if (b != B_LEFT)
            fb = b == B_ONE ? RDP_BLENDER_ONE : RDP_BLENDER_ZERO;
         o->src = own == p ? fa : fb;
         o->dst = own == p ? fb : fa;
         if (o->src != RDP_BLENDER_ZERO && own != C_PIXEL)
            pixel = times(&pixel, own, own == p ? pc : mc, 1.0f);
         break;
      }

      /* neither is what is there */
      if (last)
      {
         o->src = RDP_BLENDER_ONE;
         o->dst = RDP_BLENDER_ZERO;
      }
      if (b == B_MEMORY)
      {
         /* (the coverage kept is not known) */
         if (last)
            return 0;
         moved = 1;
         continue;
      }
      if (!constant && b != B_LEFT)
      {
         /* one color by the alpha, or that and all of another */
         if (b == B_ONE || a == A_SHADE || !last)
            return 0;
         o->src = RDP_BLENDER_ALPHA;
         if (p != C_PIXEL)
            pixel = times(&pixel, p, pc, 1.0f);
         break;
      }
      if (p == m && b == B_LEFT)
      {
         /* all of the one color, whatever the alpha */
         if (p != C_PIXEL)
         {
            pixel = times(&pixel, p, pc, 1.0f);
            moved = 0;
         }
         continue;
      }
      if (a == A_ZERO && (b == B_LEFT || b == B_ONE))
      {
         /* M alone */
         if (m != C_PIXEL)
         {
            pixel = times(&pixel, m, mc, 1.0f);
            moved = 0;
         }
         continue;
      }
      if (!constant || (moved && (p == C_PIXEL || m == C_PIXEL)))
      {
         if (last && moved)
            return 0;
         moved = 1;
         continue;
      }
      pixel = plus(times(&pixel, p, pc, af),
            times(&pixel, m, mc, b == B_LEFT ? 1.0f - af : b == B_ONE ? 1.0f : 0.0f));
      moved = 0;
   }

   if (pixel.scale >= 1.0f && (pixel.add[0] > 0.0f || pixel.add[1] > 0.0f || pixel.add[2] > 0.0f))
      return 0;
   if (pixel.scale < 1.0f)
   {
      o->goes = 1;
      o->toward[3] = 1.0f - pixel.scale;
      for (i = 0; i < 3; i++)
         o->toward[i] = pixel.add[i] / o->toward[3];
   }
   return 1;
}
