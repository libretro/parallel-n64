/* The worker thread that builds pipelines (rdp_worker.c): its work is done in
 * order, and it has the stack that was asked for where the platform's own
 * default is a console's 128 KB, which a driver's shader compiler runs out of.
 *
 *   make test_rdp_worker && ./test_rdp_worker
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <string.h>

#include <boolean.h>
#include <retro_atomic.h>
#include <rdp_worker.h>

#if defined(__GLIBC__)
#include <pthread.h>
#define HAVE_SMALL_DEFAULT
#endif

#define ITEMS 64

typedef struct item
{
   mpsc_stack_node_t node;
   int id;
} item_t;

typedef struct state
{
   retro_atomic_int_t done;
   int order[ITEMS];
   unsigned kb;   /* how deep each item goes */
   size_t size;   /* the stack the thread has */
} state_t;

static int fails;

static void expect(int ok, const char *what)
{
   printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
   if (!ok)
      fails++;
}

/* 16 KB a level, each page of it written */
static unsigned deep(unsigned levels)
{
   volatile unsigned char page[16 * 1024];
   unsigned i;
   for (i = 0; i < sizeof(page); i += 1024)
      page[i] = (unsigned char)levels;
   return (levels ? deep(levels - 1) : 0) + page[1024 * (levels & 15)];
}

static void work(void *user, mpsc_stack_node_t *node)
{
   state_t *s = (state_t*)user;
   const int n = retro_atomic_load_acquire_int(&s->done);
   s->order[n] = ((item_t*)node)->id;
#ifdef HAVE_SMALL_DEFAULT
   {
      pthread_attr_t attr;
      if (pthread_getattr_np(pthread_self(), &attr) == 0)
      {
         pthread_attr_getstacksize(&attr, &s->size);
         pthread_attr_destroy(&attr);
      }
   }
   /* (not past the end of one that is too small: that is reported) */
   if (s->size < (size_t)(s->kb + 64) * 1024)
      s->kb = 0;
#endif
   if (s->kb)
      deep(s->kb / 16 - 1);
   retro_atomic_store_release_int(&s->done, n + 1);
}

static bool all_done(void *ctx)
{
   return retro_atomic_load_acquire_int(&((state_t*)ctx)->done) == ITEMS;
}

static int run(state_t *s, size_t stack, unsigned kb)
{
   static item_t items[ITEMS];
   rdp_worker_t *w;
   int i, ordered = 1;

   memset(s, 0, sizeof(*s));
   memset(items, 0, sizeof(items));
   retro_atomic_int_init(&s->done, 0);
   s->kb = kb;
   if (!(w = rdp_worker_new(NULL, work, s, stack)))
      return 0;
   for (i = 0; i < ITEMS; i++)
   {
      items[i].id = i;
      rdp_worker_push(w, &items[i].node);
   }
   rdp_worker_wait(w, all_done, s);
   rdp_worker_free(w);
   for (i = 0; i < ITEMS; i++)
      ordered &= s->order[i] == i;
   return ordered;
}

int main(void)
{
   state_t s;

#ifdef HAVE_SMALL_DEFAULT
   {
      /* as on the Switch: every thread that does not say gets 128 KB */
      pthread_attr_t attr;
      pthread_attr_init(&attr);
      pthread_attr_setstacksize(&attr, 128 * 1024);
      expect(pthread_setattr_default_np(&attr) == 0, "threads have 128 KB unless they ask");
      pthread_attr_destroy(&attr);
   }
#endif
   expect(run(&s, 0, 0), "a worker with the default stack does its work in order");
   expect(run(&s, RDP_WORKER_COMPILES, 3 * 1024), "and so does one that compiles");
#ifdef HAVE_SMALL_DEFAULT
   expect(s.size >= RDP_WORKER_COMPILES, "which has the stack it asked for");
   expect(s.kb == 3 * 1024, "and can go 3 MB deep");
#endif
   printf("%d failed\n", fails);
   return fails != 0;
}
