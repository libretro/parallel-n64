/* Killer Instinct Gold: a fighter's sprite decompressed once, the game's
 * side.
 *
 * Each fighter is drawn from a sprite the game decompresses into a
 * buffer: a picture of some hundred by some hundred pixels, 16 bits of
 * colour and 8 of coverage each, out of a stream of codes read a bit at a
 * time (0x800310C0, with 0x80032600 and 0x80032670 for the codes). That
 * is two thirds of all the game's CPU does in a fight. It is done for one
 * fighter at each picture, the two taking turns (the byte at 0x8004EAA4),
 * whether or not the fighter shows another sprite than the last time: and
 * a fighter stands in one for five ticks or so.
 *
 * There are three buffers for the two fighters. At its turn a fighter is
 * given the spare one (0x8001D080, called at 0x80010A34: the fighter's
 * entry at 0x8004CED0 + 0x1C * fighter and the spare at 0x8004EAA8 change
 * places), the colours it is drawn in are copied to the page at address
 * 0 (the page at 0x803A4000), and its sprite is decompressed into the buffer (the call at
 * 0x8001DE34), while the picture before may still be drawn from the one
 * it had.
 *
 * Here the call is left out where it would make what the fighter had
 * already: the same stream, with the same colours and the same code
 * trees, and the buffer it just gave up still the one that was made
 * from them. The fighter is given that buffer back and the spare one
 * stays spare: nothing is copied. A turn in which the sprite came some
 * other way (the game has other decoders, for other kinds of sprite), or
 * not at all, is followed by a decompression whatever the stream.
 *
 * The sprite in the buffer is byte for byte what the decoder would have
 * made. What lies beside it is not: the decoder leaves some texels at
 * the end of a line and the lines after the sprite's last as they were,
 * so they hold what an earlier sprite put there, and the RDP's filter
 * reads a texel of that at the sprite's edge. Which earlier sprite
 * depends on which buffer, in the game as here; so a few pixels at a
 * fighter's edge can come out a little different from the game's.
 *
 * The addresses in these comments are the USA 1.0 cartridge's; see
 * kig_versions.h. */

#include "kig_versions.h"

/* KIG_OF(x): x of the cartridge this is built for */
#define KIG_CAT2(a, b, c) a##b##_##c
#define KIG_CAT(a, b, c)  KIG_CAT2(a, b, c)
#define KIG_OF(x)         KIG_CAT(KIG_, KV, x)

typedef unsigned int kig_u32;
typedef unsigned char kig_u8;

#define KIGS_DECODE   ((void (*)(const void *))KIG_OF(DECODE))
#define KIGS_ROTATE   ((void (*)(void))KIG_OF(ROTATE))
/* whose turn it is, and the fighter whose sprite the decoder is given */
#define KIGS_TURN     (*(const kig_u8 *)KIG_OF(TURN))
#define KIGS_INDEX    (*(const kig_u32 *)KIG_OF(SPRITE_INDEX))
/* a fighter's entry: its buffer's 16-bit and 8-bit halves first */
#define KIGS_ENTRY(i) ((kig_u32 *)(KIG_OF(SPRITES) + 0x1C * (i)))
#define KIGS_SPARE    ((kig_u32 *)KIG_OF(SPARE))
/* the code trees the decoder reads by */
#define KIGS_TREES0   (*(const kig_u32 *)KIG_OF(TREES0))
#define KIGS_TREES1   (*(const kig_u32 *)KIG_OF(TREES1))
/* the colours a code stands for: 256 of 16 bits in the page the game maps
 * at address 0 (the lui and ori at COLOURS_AT, which the core checks),
 * read here where it lies: a mapped address is slow going for the
 * recompiler */
#define KIGS_COLOURS  ((const volatile kig_u32 *)0x803A4000u)
#define KIGS_COLOUR_WORDS 128
/* the fight's tick as it is while the fight's code is the code in memory */
#define KIGS_FIGHT0   (*(const kig_u32 *)KIG_OF(FIGHT0))
#define KIGS_FIGHT1   (*(const kig_u32 *)KIG_OF(FIGHT1))

struct kig_sprite
{
   kig_u32 ksp_from;       /* the stream, 0 for none */
   kig_u32 ksp_buffer[2];  /* the buffer made from it */
   kig_u32 ksp_trees[2];
   kig_u32 ksp_colours[2]; /* two sums of the colours */
};

struct kig_sprites
{
   kig_u32 ks_open;        /* a turn began and its sprite has not come by */
   kig_u32 ks_turn;        /* whose */
   struct kig_sprite ks_last[2];
};

extern struct kig_sprites kig_sprites;

/* In place of the main loop's call that gives the fighter whose turn it
 * is the spare buffer (0x80010A34) */
void kig_rotate_c(void)
{
   if (kig_sprites.ks_open)
      kig_sprites.ks_last[kig_sprites.ks_turn & 1].ksp_from = 0;
   kig_sprites.ks_turn = KIGS_TURN & 1;
   kig_sprites.ks_open = KIGS_FIGHT0 == 0x40086000u && KIGS_FIGHT1 == 0x11000007u;
   if (!kig_sprites.ks_open)
      kig_sprites.ks_last[kig_sprites.ks_turn].ksp_from = 0;
   KIGS_ROTATE();
}

/* In place of the call that decompresses a fighter's sprite (0x8001DE34) */
void kig_decode_c(const void *from)
{
   kig_u32 index = KIGS_INDEX;
   struct kig_sprite *last;
   kig_u32 *entry, *spare;
   kig_u32 sum0 = 0, sum1 = 0;
   kig_u32 trees0, trees1;
   unsigned i;

   if (index > 1 || !kig_sprites.ks_open || index != kig_sprites.ks_turn)
   {
      if (index <= 1)
         kig_sprites.ks_last[index].ksp_from = 0;
      KIGS_DECODE(from);
      return;
   }
   kig_sprites.ks_open = 0;
   last   = &kig_sprites.ks_last[index];
   entry  = KIGS_ENTRY(index);
   spare  = KIGS_SPARE;
   trees0 = KIGS_TREES0;
   trees1 = KIGS_TREES1;
   for (i = 0; i < KIGS_COLOUR_WORDS; i++)
   {
      kig_u32 w = KIGS_COLOURS[i];
      sum0 = sum0 * 0x01000193u + w;
      sum1 = ((sum1 << 5) | (sum1 >> 27)) ^ w;
   }
   if (last->ksp_from == (kig_u32)from
         && last->ksp_buffer[0] == spare[0] && last->ksp_buffer[1] == spare[1]
         && last->ksp_trees[0] == trees0 && last->ksp_trees[1] == trees1
         && last->ksp_colours[0] == sum0 && last->ksp_colours[1] == sum1)
   {
      /* the buffer it had holds this: back to it, the other spare again */
      spare[0] = entry[0];
      spare[1] = entry[1];
      entry[0] = last->ksp_buffer[0];
      entry[1] = last->ksp_buffer[1];
      return;
   }
   KIGS_DECODE(from);
   last->ksp_from       = (kig_u32)from;
   last->ksp_buffer[0]  = entry[0];
   last->ksp_buffer[1]  = entry[1];
   last->ksp_trees[0]   = trees0;
   last->ksp_trees[1]   = trees1;
   last->ksp_colours[0] = sum0;
   last->ksp_colours[1] = sum1;
}
