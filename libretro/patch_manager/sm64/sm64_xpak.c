/* Super Mario 64: a level's data decompressed once (Expansion Pak
 * Enhancements), the game's side.
 *
 * A level is loaded in segments, most of them compressed (MIO0) in the
 * cartridge: load_segment_decompress and load_segment_decompress_heap
 * read a segment from the cartridge (dma_read) into a buffer and
 * decompress it (decompress) to where the segment goes. Going into a
 * level again, or back to the castle, decompresses the same segments
 * again: about a million of the CPU's instructions each.
 *
 * Here the two calls of each go to code in the 4 MiB the Expansion Pak
 * adds, which the game never uses. The read is the game's own, as ever.
 * A decompression whose source is the buffer that read just filled is
 * known by the part of the cartridge read; the first time, the game
 * decompresses it and what it made is kept; after that it is copied to
 * where the game decompresses it to, byte for byte what decompressing
 * makes (the cartridge does not change). The list of what is kept is at
 * 0x80402000, cleared as the part goes in; the data from 0x80410000 to
 * the end, the oldest giving way.
 *
 * The addresses in these comments are the USA cartridge's; see
 * sm64_versions.h. */

#include "sm64_versions.h"

#define SM64_CAT2(a, b, c) a##b##_##c
#define SM64_CAT(a, b, c)  SM64_CAT2(a, b, c)
#define SM64_OF(x)         SM64_CAT(SM64_, SV, x)

typedef unsigned int sm64_u32;
typedef unsigned char sm64_u8;

#define SXP_DMA         ((void (*)(void *, const void *, const void *))SM64_OF(DMA))
#define SXP_DECOMPRESS  ((void (*)(const void *, void *))SM64_OF(DECOMPRESS))

#define SXP_STORE       0x80410000u
#define SXP_STORE_END   0x80800000u
#define SXP_SEGMENTS    128

struct sm64_xpak_segment
{
   sm64_u32 sxs_rom_start;   /* the part of the cartridge, 0 for none */
   sm64_u32 sxs_rom_end;
   sm64_u32 sxs_at;          /* where its decompressed data is kept */
   sm64_u32 sxs_bytes;
};

struct sm64_xpak
{
   sm64_u32 sx_read_to;      /* the last read: where to, and from what */
   sm64_u32 sx_read_start;
   sm64_u32 sx_read_end;
   sm64_u32 sx_next;         /* the list's next place to take */
   sm64_u32 sx_head;         /* the store's next byte, 0 for its start */
   struct sm64_xpak_segment sx_segments[SXP_SEGMENTS];
};

extern struct sm64_xpak sm64_xpak;

static void sm64_xpak_copy(sm64_u8 *to, const sm64_u8 *from, sm64_u32 bytes)
{
   if (!(((sm64_u32)to | (sm64_u32)from) & 3))
   {
      sm64_u32 *t = (sm64_u32 *)to;
      const sm64_u32 *f = (const sm64_u32 *)from;
      for (; bytes >= 4; bytes -= 4)
         *t++ = *f++;
      to = (sm64_u8 *)t;
      from = (const sm64_u8 *)f;
   }
   for (; bytes; bytes--)
      *to++ = *from++;
}

/* In place of the calls of dma_read in the two */
void sm64_xpak_dma_c(void *to, const void *start, const void *end)
{
   SXP_DMA(to, start, end);
   sm64_xpak.sx_read_to    = (sm64_u32)to;
   sm64_xpak.sx_read_start = (sm64_u32)start;
   sm64_xpak.sx_read_end   = (sm64_u32)end;
}

/* In place of the calls of decompress in the two */
void sm64_xpak_decompress_c(const void *from, void *to)
{
   sm64_u32 start = sm64_xpak.sx_read_start, end = sm64_xpak.sx_read_end;
   sm64_u32 bytes, at;
   struct sm64_xpak_segment *s;
   unsigned i;

   if ((sm64_u32)from != sm64_xpak.sx_read_to || !start)
   {
      sm64_xpak.sx_read_to = 0;
      SXP_DECOMPRESS(from, to);
      return;
   }
   sm64_xpak.sx_read_to = 0;
   /* the header's size of the data decompressed */
   bytes = ((const sm64_u32 *)from)[1];
   for (i = 0; i < SXP_SEGMENTS; i++)
   {
      s = &sm64_xpak.sx_segments[i];
      if (s->sxs_rom_start == start && s->sxs_rom_end == end && s->sxs_bytes == bytes)
      {
         sm64_xpak_copy((sm64_u8 *)to, (const sm64_u8 *)s->sxs_at, bytes);
         return;
      }
   }
   SXP_DECOMPRESS(from, to);
   if (bytes > (SXP_STORE_END - SXP_STORE) / 4)
      return;
   at = SXP_STORE + sm64_xpak.sx_head;
   if (at + bytes > SXP_STORE_END)
      at = SXP_STORE;
   for (i = 0; i < SXP_SEGMENTS; i++)
   {
      struct sm64_xpak_segment *o = &sm64_xpak.sx_segments[i];
      if (o->sxs_rom_start && o->sxs_at < at + bytes && o->sxs_at + o->sxs_bytes > at)
         o->sxs_rom_start = 0;
   }
   s = &sm64_xpak.sx_segments[sm64_xpak.sx_next];
   sm64_xpak.sx_next = (sm64_xpak.sx_next + 1) % SXP_SEGMENTS;
   sm64_xpak.sx_head = ((at + bytes + 7) & ~7u) - SXP_STORE;
   sm64_xpak_copy((sm64_u8 *)at, (const sm64_u8 *)to, bytes);
   s->sxs_rom_end   = end;
   s->sxs_at        = at;
   s->sxs_bytes     = bytes;
   s->sxs_rom_start = start;
}
