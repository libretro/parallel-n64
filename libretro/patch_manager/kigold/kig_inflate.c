/* Killer Instinct Gold: the inflater's codes read faster, the game's side.
 *
 * What the game loads from the cartridge is deflated: 0x80000900
 * inflates it, block by block, and each block's codes are read by
 * 0x80000FA0 (inflate_codes, as in gzip, without the window: what it
 * makes goes straight where it was asked for). That is most of a fight's
 * load. The game's keeps where it reads and writes in memory and loads
 * them again for each byte; this one keeps them in registers and puts
 * them back when the block's codes end. It reads the same bytes at the
 * same points, makes the same bytes and leaves the inflater's variables
 * as the game's does.
 *
 * The addresses in these comments are the USA 1.0 cartridge's; see
 * kig_versions.h. */

#include "kig_versions.h"

#define KIG_CAT2(a, b, c) a##b##_##c
#define KIG_CAT(a, b, c)  KIG_CAT2(a, b, c)
#define KIG_OF(x)         KIG_CAT(KIG_, KV, x)

typedef unsigned int kig_u32;
typedef unsigned short kig_u16;

/* A table entry: e (16 a literal, 15 the end, over 16 a table further,
 * else the extra bits), b the bits of the code, v the value (its upper
 * half) or the table further */
struct kig_huft
{
   unsigned char kh_e;
   unsigned char kh_b;
   kig_u16 kh_unused;
   kig_u32 kh_v;
};

/* The inflater's variables: where it reads, where it writes, how far it
 * has read, how much it has made, its tables' memory, the bits read and
 * not used and how many */
#define KIN_VARS  ((kig_u32 *)KIG_OF(INFLATE_VARS))
#define KIN_MASKS ((const kig_u16 *)KIG_OF(INFLATE_MASKS))

#define KIN_NEED(n) \
   while (k < (kig_u32)(n)) \
   { \
      b |= (kig_u32)*in++ << k; \
      k += 8; \
   }
#define KIN_DUMP(n) \
   do { \
      b >>= (n); \
      k -= (n); \
   } while (0)

kig_u32 kig_inflate_codes(const struct kig_huft *tl, const struct kig_huft *td,
      kig_u32 bl, kig_u32 bd)
{
   kig_u32 *vars             = KIN_VARS;
   const kig_u16 *mask       = KIN_MASKS;
   const unsigned char *in0  = (const unsigned char *)(vars[0] + vars[2]);
   const unsigned char *in   = in0;
   unsigned char *out        = (unsigned char *)vars[1];
   kig_u32 w                 = vars[3];
   kig_u32 b                 = vars[5];
   kig_u32 k                 = vars[6];
   kig_u32 ml                = mask[bl];
   kig_u32 md                = mask[bd];

   for (;;)
   {
      const struct kig_huft *t;
      kig_u32 e, n, d;

      KIN_NEED(bl)
      t = tl + (b & ml);
      e = t->kh_e;
      while (e > 16)
      {
         KIN_DUMP(t->kh_b);
         e -= 16;
         KIN_NEED(e)
         t = (const struct kig_huft *)t->kh_v + (b & mask[e]);
         e = t->kh_e;
      }
      KIN_DUMP(t->kh_b);
      if (e == 16)
      {
         out[w++] = (unsigned char)(t->kh_v >> 16);
         continue;
      }
      if (e == 15)
         break;

      /* a length, then a distance back */
      KIN_NEED(e)
      n = (t->kh_v >> 16) + (b & mask[e]);
      KIN_DUMP(e);
      KIN_NEED(bd)
      t = td + (b & md);
      e = t->kh_e;
      while (e > 16)
      {
         KIN_DUMP(t->kh_b);
         e -= 16;
         KIN_NEED(e)
         t = (const struct kig_huft *)t->kh_v + (b & mask[e]);
         e = t->kh_e;
      }
      KIN_DUMP(t->kh_b);
      KIN_NEED(e)
      d = w - (t->kh_v >> 16) - (b & mask[e]);
      KIN_DUMP(e);

      /* a byte at a time, forward, as the game's: where the copy's end
       * reaches its start it repeats what it has just written */
      {
         unsigned char *to         = out + w;
         const unsigned char *from = out + d;
         w += n;
         for (; n >= 4; n -= 4, to += 4, from += 4)
         {
            to[0] = from[0];
            to[1] = from[1];
            to[2] = from[2];
            to[3] = from[3];
         }
         for (; n; n--)
            *to++ = *from++;
      }
   }

   vars[2] += (kig_u32)(in - in0);
   vars[3]  = w;
   vars[5]  = b;
   vars[6]  = k;
   return 0;
}
