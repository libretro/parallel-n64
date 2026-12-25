/* The deko3d renderer's shaders kept between sessions (dk_kept.c): what a
 * session made is found by the next, whole and at the same key; a session
 * with nothing new says so; another compiler's, a damaged or a cut one is
 * none, and nothing of it is read past its end; past DKK_MOST only what was
 * asked for stays. C89. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dk_kept.h"

#define SHADERS 3000

static unsigned failures;
static uint32_t control[256], code[16384];

static void check(int ok, const char *what)
{
   if (ok)
      return;
   failures++;
   printf("FAIL %s\n", what);
}

static unsigned words_of(unsigned n, uint32_t *words)
{
   unsigned i, count = 20 + n % 50;
   for (i = 0; i < count; i++)
      words[i] = n * 2654435761u + i * 40503u;
   return count;
}

static void add(dkk_store *s, unsigned n, uint32_t code_size)
{
   uint32_t words[80];
   const unsigned count = words_of(n, words);
   dkk_shader about;
   memset(&about, 0, sizeof(about));
   about.dkk_control_size = 256;
   about.dkk_code_size    = code_size;
   about.dkk_scratch      = n;
   about.dkk_textures     = n * 3;
   about.dkk_images       = n & 1;
   control[0]             = n;
   code[code_size / 4 - 1] = ~n;
   dkk_add(s, words, count, &about, control, code);
}

/* whether it is there as it was put in */
static int has(dkk_store *s, unsigned n, uint32_t code_size)
{
   uint32_t words[80];
   const unsigned count = words_of(n, words);
   const dkk_shader *e  = dkk_find(s, words, count);
   const uint32_t *at;
   if (!e)
      return 0;
   at = (const uint32_t*)(e + 1);
   return e->dkk_control_size == 256 && e->dkk_code_size == code_size && e->dkk_scratch == n
      && e->dkk_textures == n * 3 && e->dkk_images == (n & 1) && at[0] == n
      && at[64 + code_size / 4 - 1] == ~n;
}

static uint32_t size_for(unsigned n) { return 256u * (1 + n % 9); }

int main(void)
{
   dkk_store s;
   size_t size, size2, cut;
   int changed;
   unsigned n, there;
   uint8_t *kept, *again, *bad;

   dkk_open(&s, 7, NULL, 0);
   check(!has(&s, 1, 256), "an empty store finds something");
   check(!dkk_take(&s, &size, &changed) && !size && !changed, "an empty store hands something back");

   dkk_open(&s, 7, NULL, 0);
   for (n = 0; n < SHADERS; n++)
      add(&s, n, size_for(n));
   add(&s, 5, size_for(5));
   check(s.dkk_count == SHADERS, "one twice");
   kept = (uint8_t*)dkk_take(&s, &size, &changed);
   check(kept && changed, "what was made is not handed back");

   dkk_open(&s, 7, kept, size);
   for (n = 0, there = 0; n < SHADERS; n++)
      there += has(&s, n, size_for(n));
   check(there == SHADERS, "not all are there again");
   check(!has(&s, SHADERS, 256), "one that never was");
   again = (uint8_t*)dkk_take(&s, &size2, &changed);
   check(!changed && size2 == size && again && !memcmp(kept, again, size), "a session with nothing new changed it");
   free(again);

   dkk_open(&s, 8, kept, size);
   check(!s.dkk_count, "another compiler's is taken");
   dkk_free(&s);
   /* (in memory of just its size, for a sanitizer to see what is read) */
   for (cut = 0; cut < size; cut += 1 + cut / 3)
   {
      bad = (uint8_t*)malloc(cut + 1);
      memcpy(bad, kept, cut);
      dkk_open(&s, 7, bad, cut);
      check(!s.dkk_count, "a cut one is taken");
      dkk_free(&s);
      free(bad);
      bad = (uint8_t*)malloc(size);
      memcpy(bad, kept, size);
      bad[cut] ^= 0x10;
      dkk_open(&s, 7, bad, size);
      check(!s.dkk_count, "a damaged one is taken");
      dkk_free(&s);
      free(bad);
   }
   free(kept);

   /* 600 of 64 KB are more than is kept: 100 are asked for the next time */
   dkk_open(&s, 7, NULL, 0);
   for (n = 0; n < 600; n++)
      add(&s, n, 65536);
   kept = (uint8_t*)dkk_take(&s, &size, &changed);
   check(kept && size <= DKK_MOST, "more is handed back than is kept");
   dkk_open(&s, 7, kept, size);
   free(kept);
   for (n = 0; n < 100; n++)
      check(has(&s, n, 65536), "the first are not there");
   for (n = 600; n < 1000; n++)
      add(&s, n, 65536);
   kept = (uint8_t*)dkk_take(&s, &size, &changed);
   dkk_open(&s, 7, kept, size);
   for (n = 0, there = 0; n < 1000; n++)
      there += has(&s, n, 65536) && (n < 100 || n >= 600);
   check(there == s.dkk_count && there > 100 && has(&s, 99, 65536), "what was asked for did not stay");
   dkk_free(&s);
   free(kept);

   printf(failures ? "%u failed\n" : "shaders kept between sessions: ok\n", failures);
   return failures != 0;
}
