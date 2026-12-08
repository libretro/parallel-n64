/* Killer Instinct Gold: the fighters' sprites kept in the Expansion Pak's
 * memory (Expansion Pak Enhancements), the game's side.
 *
 * A fighter is drawn from a sprite the game decompresses into a buffer at
 * its turn (0x800310C0: kig_sprites.c says how). Code Optimizations leaves
 * the decompression out where the fighter shows the sprite it showed at
 * its turn before; a fighter going through a move shows sprites it showed
 * a moment ago, and each of those is decompressed again. Here every sprite
 * decompressed is kept, in the 4 MiB the Expansion Pak adds and the game
 * never uses, and one asked for again is copied out of there into the
 * buffer it is asked for in, with the size the decompression gives it,
 * where the game would have decompressed it.
 *
 * The decompression's way in (its first word) leads here. A sprite is
 * known by its stream (where it is and two sums of its first 256 bytes:
 * the game loads streams into the same place one after another, as on the
 * screen that shows the fighters, and a new fight's fighters where the
 * last's were), the code trees and the colours it is made with (two sums
 * of the 256 of them, as kig_sprites.c has them). What the
 * decompression writes is the two halves of the buffer, from their start,
 * and the sprite's place and size in the fighter's entry (its halfwords
 * 0x8 to 0x10); a copy is of all the words
 * the decompression can write, a sprite's lines times its line's length
 * and 16 bytes more in the first half, lines times its line's length
 * rounded up to 8 in the second. Where the decompression leaves a word
 * of that as it was (beside a line, after the last), the copy has what
 * lay there when the sprite was kept: the same few texels at a fighter's
 * edge kig_sprites.c tells of. Where the game has the decompression make
 * a fighter's table of lines as well (the main loop points the word at
 * 0x8004F2C8 at the fighter's table, 0x8004EAC8 or 0x8004EEC8), the
 * decompression adds a record of 4 bytes, counts and offsets in the
 * buffer, for each line and moves the pointer on: those records are kept
 * with the sprite, and a sprite copied out of the store has them copied
 * to where the pointer is and the pointer moved on as far.
 *
 * What is kept is in the Expansion Pak's memory: the lists at 0x80402000,
 * cleared as the part goes in, and the sprites one after the other from
 * 0x80410000 to 0x80600000, the oldest giving way.
 *
 * The game inflates (deflate, Rare's) what it loads from the cartridge
 * for a screen or a fight: the fight's code, the stage, the fighters, the
 * things every fight shows. A fight's load is mostly this, and the next
 * fight inflates much of the same again. The inflater's way in (0x80000900)
 * leads here as well: what it makes is kept from 0x80600000 to the end,
 * known by what it was made from (the bytes the inflater read, kept with
 * it and compared), and made again it is copied to where it is asked for,
 * the inflater's variables set to what it left them at. Its tables, made
 * in the memory it is given for them, are not: they are made again from
 * the stream at each block and nothing reads them after.
 *
 * The addresses in these comments are the USA 1.0 cartridge's; see
 * kig_versions.h. */

#include "kig_versions.h"

#define KIG_CAT2(a, b, c) a##b##_##c
#define KIG_CAT(a, b, c)  KIG_CAT2(a, b, c)
#define KIG_OF(x)         KIG_CAT(KIG_, KV, x)

typedef unsigned int kig_u32;
typedef unsigned short kig_u16;

#define KXP_INDEX       (*(const kig_u32 *)KIG_OF(SPRITE_INDEX))
#define KXP_ENTRY(i)    ((kig_u32 *)(KIG_OF(SPRITES) + 0x1C * (i)))
#define KXP_TREES0      (*(const kig_u32 *)KIG_OF(TREES0))
#define KXP_TREES1      (*(const kig_u32 *)KIG_OF(TREES1))
#define KXP_LINES_TABLE (*(kig_u32 *)KIG_OF(LINES_TABLE))
#define KXP_COLOURS     ((const volatile kig_u32 *)0x803A4000u)
#define KXP_COLOUR_WORDS 128
#define KXP_STREAM_BYTES 256

/* The sprites kept: from here to the end of the Expansion Pak's memory */
#define KXP_STORE       0x80410000u
#define KXP_STORE_END   0x80600000u
#define KXP_SPRITES     256

/* What the inflater made: from here to the end */
#define KXI_STORE       0x80600000u
#define KXI_STORE_END   0x80800000u
#define KXI_MADE        64
#define KXI_HEAD_BYTES  32
#define KXI_VARS        ((kig_u32 *)KIG_OF(INFLATE_VARS))

struct kig_xpak_sprite
{
   kig_u32 kxs_from;        /* the stream, 0 for none */
   kig_u32 kxs_stream[2];   /* two sums of its first bytes */
   kig_u32 kxs_trees[2];
   kig_u32 kxs_colours[2];
   kig_u32 kxs_at;          /* where it is kept */
   kig_u32 kxs_bytes[2];    /* of the buffer's two halves */
   kig_u32 kxs_lines;       /* bytes of the table of lines, ~0 for none */
   kig_u16 kxs_size[5];     /* the entry's halfwords 0x8 to 0x10 */
   kig_u16 kxs_unused;
};

struct kig_xpak_made
{
   kig_u32 kxm_read;        /* bytes the inflater read, 0 for none */
   kig_u32 kxm_head[2];     /* two sums of the first of them */
   kig_u32 kxm_bytes;       /* made */
   kig_u32 kxm_at;          /* where it is kept: what was read (to 8
                             * bytes), then what was made */
   kig_u32 kxm_vars[8];     /* the inflater's, less where it read, wrote
                             * and made its tables */
};

struct kig_xpak
{
   kig_u32 kx_next;         /* the list's next place to take */
   kig_u32 kx_head;         /* the store's next byte, 0 for its start */
   struct kig_xpak_sprite kx_sprites[KXP_SPRITES];
   kig_u32 kx_made_next;
   kig_u32 kx_made_head;
   struct kig_xpak_made kx_made[KXI_MADE];
};

/* kig_fps.ld keeps this much for it */
typedef char kig_xpak_fits[sizeof(struct kig_xpak) == 0x4510 ? 1 : -1];

extern struct kig_xpak kig_xpak;
/* the decompression as the game has it, its first word done here */
extern void kig_xpak_decompress(const void *from);
/* words copied, 8 bytes at a time; to and from 8-byte aligned */
extern void kig_xpak_copy(void *to, const void *from, kig_u32 bytes);
/* 8 bytes at a time: a copy from anywhere to 8-byte aligned memory
 * (bytes rounded up to 8), and whether the bytes from anywhere are the
 * same as those at 8-byte aligned memory (bytes a multiple of 8) */
extern void kig_xpak_copy_in(void *to, const void *from, kig_u32 bytes);
extern kig_u32 kig_xpak_same(const void *kept, const void *from, kig_u32 bytes);
/* the inflater as the game has it, its first two words done here */
extern kig_u32 kig_xpak_inflate_game(kig_u32 from, kig_u32 to, kig_u32 tables);

static void kig_xpak_forget(kig_u32 from, kig_u32 to)
{
   unsigned i;

   for (i = 0; i < KXP_SPRITES; i++)
   {
      struct kig_xpak_sprite *s = &kig_xpak.kx_sprites[i];
      kig_u32 end = s->kxs_at + s->kxs_bytes[0] + s->kxs_bytes[1]
            + (s->kxs_lines == ~0u ? 0 : s->kxs_lines);

      if (s->kxs_from && s->kxs_at < to && end > from)
         s->kxs_from = 0;
   }
}

static void kig_xpak_words(kig_u32 *to, const kig_u32 *from, kig_u32 bytes)
{
   for (; bytes >= 4; bytes -= 4)
      *to++ = *from++;
}

/* In place of the decompression (its first two words) */
void kig_xpak_decode_c(const void *from)
{
   kig_u32 *entry = KXP_ENTRY(KXP_INDEX);
   kig_u32 trees0 = KXP_TREES0, trees1 = KXP_TREES1;
   kig_u32 sum0 = 0, sum1 = 0, head0 = 0, head1 = 0;
   kig_u32 table = KXP_LINES_TABLE;
   const unsigned char *head = (const unsigned char *)from;
   kig_u32 bytes0, bytes1, lines, at, line;
   kig_u16 *size = (kig_u16 *)(entry + 2);
   struct kig_xpak_sprite *s;
   unsigned i;

   for (i = 0; i < KXP_COLOUR_WORDS; i++)
   {
      kig_u32 w = KXP_COLOURS[i];
      sum0 = sum0 * 0x01000193u + w;
      sum1 = ((sum1 << 5) | (sum1 >> 27)) ^ w;
   }
   for (i = 0; i < KXP_STREAM_BYTES; i++)
   {
      head0 = head0 * 0x01000193u + head[i];
      head1 = ((head1 << 7) | (head1 >> 25)) ^ (head[i] * 0x9E3779B1u);
   }
   for (i = 0; i < KXP_SPRITES; i++)
   {
      s = &kig_xpak.kx_sprites[i];
      if (s->kxs_from == (kig_u32)from
            && s->kxs_stream[0] == head0 && s->kxs_stream[1] == head1
            && s->kxs_trees[0] == trees0 && s->kxs_trees[1] == trees1
            && s->kxs_colours[0] == sum0 && s->kxs_colours[1] == sum1
            && (s->kxs_lines == ~0u) == (table == 0))
      {
         unsigned k;
         kig_xpak_copy((void *)entry[0], (const void *)s->kxs_at, s->kxs_bytes[0]);
         kig_xpak_copy((void *)entry[1], (const void *)(s->kxs_at + s->kxs_bytes[0]),
               s->kxs_bytes[1]);
         for (k = 0; k < 5; k++)
            size[k] = s->kxs_size[k];
         if (table)
         {
            kig_xpak_words((kig_u32 *)table,
                  (const kig_u32 *)(s->kxs_at + s->kxs_bytes[0] + s->kxs_bytes[1]),
                  s->kxs_lines);
            KXP_LINES_TABLE = table + s->kxs_lines;
         }
         return;
      }
   }

   kig_xpak_decompress(from);

   /* the entry's halfwords: 0xC the width, 0xE the lines, 0x10 a line */
   line   = size[4];
   bytes0 = line * 2 * size[3] + 16;
   bytes1 = ((line + 7) & ~7u) * size[3];
   bytes0 = (bytes0 + 7) & ~7u;
   lines  = table ? KXP_LINES_TABLE - table : ~0u;
   if (((entry[0] | entry[1]) & 7) || (table && (lines & 3 || lines > 0x400))
         || bytes0 + bytes1 > (KXP_STORE_END - KXP_STORE) / 4)
      return;
   at = KXP_STORE + kig_xpak.kx_head;
   if (at + bytes0 + bytes1 + (table ? lines : 0) > KXP_STORE_END)
      at = KXP_STORE;
   kig_xpak_forget(at, at + bytes0 + bytes1 + (table ? lines : 0));
   s = &kig_xpak.kx_sprites[kig_xpak.kx_next];
   kig_xpak.kx_next = (kig_xpak.kx_next + 1) % KXP_SPRITES;
   kig_xpak.kx_head = ((at + bytes0 + bytes1 + (table ? lines : 0) + 7) & ~7u) - KXP_STORE;
   kig_xpak_copy((void *)at, (const void *)entry[0], bytes0);
   kig_xpak_copy((void *)(at + bytes0), (const void *)entry[1], bytes1);
   if (table)
      kig_xpak_words((kig_u32 *)(at + bytes0 + bytes1), (const kig_u32 *)table, lines);
   s->kxs_stream[0]  = head0;
   s->kxs_stream[1]  = head1;
   s->kxs_trees[0]   = trees0;
   s->kxs_trees[1]   = trees1;
   s->kxs_colours[0] = sum0;
   s->kxs_colours[1] = sum1;
   s->kxs_at         = at;
   s->kxs_bytes[0]   = bytes0;
   s->kxs_bytes[1]   = bytes1;
   s->kxs_lines      = lines;
   for (i = 0; i < 5; i++)
      s->kxs_size[i] = size[i];
   s->kxs_from       = (kig_u32)from;
}

/* Bytes copied, 8 or 4 at a time where both ends allow */
static void kig_xpak_bytes(unsigned char *to, const unsigned char *from, kig_u32 bytes)
{
   kig_u32 n = 0;

   if (!(((kig_u32)to | (kig_u32)from) & 7))
   {
      n = bytes & ~7u;
      kig_xpak_copy(to, from, n);
   }
   else if (!(((kig_u32)to | (kig_u32)from) & 3))
   {
      n = bytes & ~3u;
      kig_xpak_words((kig_u32 *)to, (const kig_u32 *)from, n);
   }
   for (; n < bytes; n++)
      to[n] = from[n];
}

/* Two sums of a few bytes */
static void kig_xpak_sums(const unsigned char *p, kig_u32 bytes, kig_u32 *sums)
{
   kig_u32 s0 = 0, s1 = 0, i;

   for (i = 0; i < bytes; i++)
   {
      s0 = (s0 ^ p[i]) * 0x01000193u;
      s1 = ((s1 << 7) | (s1 >> 25)) + p[i];
   }
   sums[0] = s0;
   sums[1] = s1;
}

/* The inflater's variables are relative to where it read (its 2-byte
 * header skipped), where it wrote and where it made its tables */
static kig_u32 kig_xpak_var_base(unsigned k, kig_u32 from, kig_u32 to, kig_u32 tables)
{
   return k == 0 ? from : k == 1 ? to : k == 4 ? tables : 0;
}

static void kig_xpak_made_forget(kig_u32 from, kig_u32 to)
{
   unsigned i;

   for (i = 0; i < KXI_MADE; i++)
   {
      struct kig_xpak_made *m = &kig_xpak.kx_made[i];
      kig_u32 end = m->kxm_at + ((m->kxm_read + 7) & ~7u) + m->kxm_bytes;
      if (m->kxm_read && m->kxm_at < to && end > from)
         m->kxm_read = 0;
   }
}

/* In place of the inflater (its first two words): from, the stream (two
 * bytes of header first); to, where it goes; tables, the memory the
 * inflater makes its tables in. Gives the bytes made. */
kig_u32 kig_xpak_inflate_c(kig_u32 from, kig_u32 to, kig_u32 tables)
{
   const unsigned char *in = (const unsigned char *)(from + 2);
   struct kig_xpak_made *m;
   kig_u32 head[2], made, read, read8, at;
   unsigned i, k;

   kig_xpak_sums(in, KXI_HEAD_BYTES, head);
   for (i = 0; i < KXI_MADE; i++)
   {
      const unsigned char *kept;
      m = &kig_xpak.kx_made[i];
      if (!m->kxm_read || m->kxm_head[0] != head[0] || m->kxm_head[1] != head[1])
         continue;
      kept  = (const unsigned char *)m->kxm_at;
      read8 = m->kxm_read & ~7u;
      if (!kig_xpak_same(kept, in, read8))
         continue;
      for (k = read8; k < m->kxm_read && kept[k] == in[k]; k++)
         ;
      if (k < m->kxm_read)
         continue;
      kig_xpak_bytes((unsigned char *)to, kept + ((m->kxm_read + 7) & ~7u), m->kxm_bytes);
      for (k = 0; k < 8; k++)
         KXI_VARS[k] = m->kxm_vars[k] + kig_xpak_var_base(k, from, to, tables);
      return m->kxm_bytes;
   }

   made  = kig_xpak_inflate_game(from, to, tables);
   read  = KXI_VARS[2];
   read8 = (read + 7) & ~7u;
   if (!made || !read || read8 + made > (KXI_STORE_END - KXI_STORE) / 4)
      return made;
   at = KXI_STORE + kig_xpak.kx_made_head;
   if (at + read8 + made > KXI_STORE_END)
      at = KXI_STORE;
   kig_xpak_made_forget(at, at + read8 + made);
   m = &kig_xpak.kx_made[kig_xpak.kx_made_next];
   kig_xpak.kx_made_next = (kig_xpak.kx_made_next + 1) % KXI_MADE;
   kig_xpak.kx_made_head = ((at + read8 + made + 7) & ~7u) - KXI_STORE;
   kig_xpak_copy_in((void *)at, in, read8);
   kig_xpak_bytes((unsigned char *)(at + read8), (const unsigned char *)to, made);
   m->kxm_head[0] = head[0];
   m->kxm_head[1] = head[1];
   m->kxm_bytes   = made;
   m->kxm_at      = at;
   for (k = 0; k < 8; k++)
      m->kxm_vars[k] = KXI_VARS[k] - kig_xpak_var_base(k, from, to, tables);
   m->kxm_read    = read;
   return made;
}
