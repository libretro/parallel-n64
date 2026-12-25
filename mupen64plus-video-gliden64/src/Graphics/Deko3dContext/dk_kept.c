/* Shaders kept between sessions: dk_kept.h. C89. */
#include <stdlib.h>
#include <string.h>

#include <encodings/xxh3.h>

#include "dk_kept.h"

#define DKK_MAGIC 0x4b4b4b44u   /* "DKKK" */

typedef struct dkk_header
{
   uint32_t dkk_magic;
   uint32_t dkk_bytes;          /* after this */
   uint32_t dkk_version_hi, dkk_version_lo;
   uint32_t dkk_hash_hi, dkk_hash_lo;
} dkk_header;

static size_t bytes_of(const dkk_shader *e)
{
   return sizeof(*e) + (size_t)e->dkk_control_size + e->dkk_code_size;
}

static dkk_shader *at_word(const dkk_store *s, uint32_t word)
{
   return (dkk_shader*)(void*)(s->dkk_bytes + (size_t)word * 4);
}

/* The slot of a key: its own, or the empty one it goes in */
static uint32_t *slot_of(const dkk_store *s, uint32_t hi, uint32_t lo)
{
   uint32_t i = lo & (s->dkk_slot_count - 1);
   while (s->dkk_slots[i])
   {
      const dkk_shader *e = at_word(s, s->dkk_slots[i]);
      if (e->dkk_key_lo == lo && e->dkk_key_hi == hi)
         break;
      i = (i + 1) & (s->dkk_slot_count - 1);
   }
   return &s->dkk_slots[i];
}

/* Room for one more in the table, under three quarters full */
static int slots_room(dkk_store *s)
{
   uint32_t *was = s->dkk_slots, count = s->dkk_slot_count, i;
   if (was && (s->dkk_count + 1) * 4 <= count * 3)
      return 1;
   s->dkk_slot_count = count ? count * 2 : 1024;
   s->dkk_slots      = (uint32_t*)calloc(s->dkk_slot_count, sizeof(uint32_t));
   if (!s->dkk_slots)
   {
      s->dkk_slots      = was;
      s->dkk_slot_count = count;
      return 0;
   }
   for (i = 0; i < count; i++)
      if (was[i])
      {
         const dkk_shader *e = at_word(s, was[i]);
         *slot_of(s, e->dkk_key_hi, e->dkk_key_lo) = was[i];
      }
   free(was);
   return 1;
}

static int bytes_room(dkk_store *s, size_t more)
{
   size_t room = s->dkk_room ? s->dkk_room : 256u * 1024;
   uint8_t *bytes;
   while (room - s->dkk_size < more)
      room *= 2;
   if (room == s->dkk_room)
      return 1;
   if (!(bytes = (uint8_t*)realloc(s->dkk_bytes, room)))
      return 0;
   s->dkk_bytes = bytes;
   s->dkk_room  = room;
   return 1;
}

static int sane(const dkk_shader *e, size_t left)
{
   return left >= sizeof(*e) && !(e->dkk_control_size & 3) && !(e->dkk_code_size & 3)
      && e->dkk_control_size && e->dkk_code_size
      && e->dkk_control_size <= left - sizeof(*e)
      && e->dkk_code_size <= left - sizeof(*e) - e->dkk_control_size;
}

void dkk_open(dkk_store *s, uint64_t version, const void *kept, size_t size)
{
   dkk_header h;
   size_t at = sizeof(h);
   uint64_t hash;
   memset(s, 0, sizeof(*s));
   s->dkk_version = version;
   s->dkk_size    = sizeof(h);
   if (!kept || size < sizeof(h) || size > 4 * (size_t)DKK_MOST || (size & 3))
      return;
   memcpy(&h, kept, sizeof(h));
   if (h.dkk_magic != DKK_MAGIC || h.dkk_bytes != size - sizeof(h)
         || h.dkk_version_hi != (uint32_t)(version >> 32) || h.dkk_version_lo != (uint32_t)version)
      return;
   hash = xxh3_64((const uint8_t*)kept + sizeof(h), size - sizeof(h), 0);
   if (h.dkk_hash_hi != (uint32_t)(hash >> 32) || h.dkk_hash_lo != (uint32_t)hash || !bytes_room(s, size))
      return;
   memcpy(s->dkk_bytes, kept, size);
   while (at < size)
   {
      dkk_shader *e = at_word(s, (uint32_t)(at / 4));
      uint32_t *slot;
      if (!sane(e, size - at) || !slots_room(s))
         break;
      e->dkk_used = 0;
      slot        = slot_of(s, e->dkk_key_hi, e->dkk_key_lo);
      if (!*slot)
         s->dkk_count++;
      *slot = (uint32_t)(at / 4);
      at   += bytes_of(e);
   }
   s->dkk_size    = at;
   s->dkk_changed = at != size;
}

const dkk_shader *dkk_find(dkk_store *s, const uint32_t *words, unsigned count)
{
   uint64_t key;
   uint32_t at;
   dkk_shader *e;
   if (!s->dkk_count)
      return NULL;
   key = xxh3_64(words, count * sizeof(*words), 0);
   if (!(at = *slot_of(s, (uint32_t)(key >> 32), (uint32_t)key)))
      return NULL;
   e = at_word(s, at);
   e->dkk_used = 1;
   return e;
}

void dkk_add(dkk_store *s, const uint32_t *words, unsigned count, const dkk_shader *about,
      const void *control, const void *code)
{
   const uint64_t key = xxh3_64(words, count * sizeof(*words), 0);
   uint32_t *slot;
   dkk_shader *e;
   if (!sane(about, bytes_of(about)) || !bytes_room(s, bytes_of(about)) || !slots_room(s))
      return;
   slot = slot_of(s, (uint32_t)(key >> 32), (uint32_t)key);
   if (*slot)
      return;
   e             = at_word(s, (uint32_t)(s->dkk_size / 4));
   *e            = *about;
   e->dkk_key_hi = (uint32_t)(key >> 32);
   e->dkk_key_lo = (uint32_t)key;
   e->dkk_used   = 1;
   memcpy(e + 1, control, about->dkk_control_size);
   memcpy((uint8_t*)(e + 1) + about->dkk_control_size, code, about->dkk_code_size);
   *slot          = (uint32_t)(s->dkk_size / 4);
   s->dkk_size   += bytes_of(about);
   s->dkk_count++;
   s->dkk_changed = 1;
}

void *dkk_take(dkk_store *s, size_t *size, int *changed)
{
   const int fits = s->dkk_size <= DKK_MOST;
   size_t from = sizeof(dkk_header), to = sizeof(dkk_header);
   uint8_t *bytes = s->dkk_bytes;
   uint64_t hash;
   dkk_header h;
   *size    = 0;
   *changed = 0;
   if (!s->dkk_count)
   {
      dkk_free(s);
      return NULL;
   }
   while (from < s->dkk_size)
   {
      dkk_shader *e  = (dkk_shader*)(void*)(bytes + from);
      const size_t n = bytes_of(e);
      if (fits || (e->dkk_used && to + n <= DKK_MOST))
      {
         e->dkk_used = 0;
         if (to != from)
            memmove(bytes + to, bytes + from, n);
         to += n;
      }
      from += n;
   }
   hash             = xxh3_64(bytes + sizeof(h), to - sizeof(h), 0);
   h.dkk_magic      = DKK_MAGIC;
   h.dkk_bytes      = (uint32_t)(to - sizeof(h));
   h.dkk_version_hi = (uint32_t)(s->dkk_version >> 32);
   h.dkk_version_lo = (uint32_t)s->dkk_version;
   h.dkk_hash_hi    = (uint32_t)(hash >> 32);
   h.dkk_hash_lo    = (uint32_t)hash;
   memcpy(bytes, &h, sizeof(h));
   *size    = to;
   *changed = s->dkk_changed || !fits;
   s->dkk_bytes = NULL;
   dkk_free(s);
   return bytes;
}

void dkk_free(dkk_store *s)
{
   free(s->dkk_bytes);
   free(s->dkk_slots);
   memset(s, 0, sizeof(*s));
}
