/* The renderer's shaders made ahead: dk_baked.h. C89. */
#include <stdlib.h>

#include <encodings/rzstd.h>
#include <encodings/xxh3.h>
#include <retro_atomic.h>

#include "dk_baked.h"
#ifdef __SWITCH2__
#include "baked/switch2.inc"
#else
#include "baked/switch1.inc"
#endif

#define NUM_GROUPS  (sizeof(baked_groups) / sizeof(baked_groups[0]))
#define NUM_ENTRIES (sizeof(baked_entries) / sizeof(baked_entries[0]))

/* a group unpacked, from when the first of its shaders is asked for */
static retro_atomic_ptr_t groups_[NUM_GROUPS];

uint64_t dkb_version(void)
{
   return xxh3_64(baked_packed, sizeof(baked_packed), 0);
}

void dkb_free(void)
{
   size_t i;
   for (i = 0; i < NUM_GROUPS; i++)
      free(retro_atomic_exchange_ptr(&groups_[i], NULL));
}

static const uint8_t *group_bytes(uint32_t group)
{
   const dkb_group *g = &baked_groups[group];
   uint8_t *bytes     = (uint8_t*)retro_atomic_load_acquire_ptr(&groups_[group]);
   size_t got         = 0;
   if (bytes || !(bytes = (uint8_t*)malloc(g->dkb_size)))
      return bytes;
   if (rzstd_decode(bytes, g->dkb_size, baked_packed + g->dkb_packed, g->dkb_packed_size, &got) != RZSTD_PROCESS_END
         || got != g->dkb_size)
   {
      free(bytes);
      return NULL;
   }
   /* another thread may have been first */
   if (!retro_atomic_cas_ptr(&groups_[group], NULL, bytes))
   {
      free(bytes);
      bytes = (uint8_t*)retro_atomic_load_acquire_ptr(&groups_[group]);
   }
   return bytes;
}

const dkb_entry *dkb_find(const uint32_t *words, unsigned count, const uint8_t **control)
{
   const uint64_t key = xxh3_64(words, count * sizeof(*words), 0);
   size_t low = 0, high = NUM_ENTRIES;
   while (low < high)
   {
      const size_t mid   = low + (high - low) / 2;
      const dkb_entry *e = &baked_entries[mid];
      const uint64_t at  = ((uint64_t)e->dkb_key_hi << 32) | e->dkb_key_lo;
      if (at == key)
      {
         const uint8_t *bytes = group_bytes(e->dkb_group);
         if (!bytes)
            return NULL;
         *control = bytes + e->dkb_offset;
         return e;
      }
      if (at < key)
         low = mid + 1;
      else
         high = mid;
   }
   return NULL;
}
