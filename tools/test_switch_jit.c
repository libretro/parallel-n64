/* The Switch's code cache (new_dynarec/arm64/switch_jit.c) on a libnx in
 * software, with each kind of jit buffer the system can give: what is
 * written through one mapping is there in the other, publishing cleans the
 * one written and invalidates the one run, over the same bytes, and nothing
 * is left mapped, whatever fails. C89. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>

#include <switch.h>
#include "switch_jit.h"

#define CACHE_BYTES (1u << 20)

static int nx_code_memory, nx_no_map_calls, nx_map_fails, nx_no_jit;
static int nx_fd, nx_buffers, nx_aliases, nx_locked, failures;
static uint8_t *cleaned, *dropped;
static size_t cleaned_bytes, dropped_bytes;

#define CHECK(what) do { if (!(what)) { printf("%s:%d: %s\n", mode, __LINE__, #what); failures++; } } while (0)

static void *pages(size_t size, int prot, void *at)
{
   if (prot == PROT_NONE)
      return mmap(at, size, prot, MAP_PRIVATE | MAP_ANONYMOUS | (at ? MAP_FIXED : 0), -1, 0);
   return mmap(at, size, prot, MAP_SHARED | (at ? MAP_FIXED : 0), nx_fd, 0);
}

Result jitCreate(Jit *j, size_t size)
{
   char name[] = "/tmp/switch-jit-XXXXXX";
   if (nx_no_jit)
      return 1;
   nx_fd = mkstemp(name);
   if (nx_fd < 0 || unlink(name) || ftruncate(nx_fd, (off_t)size))
      return 1;
   j->type          = nx_code_memory ? JitType_CodeMemory : JitType_SetProcessMemoryPermission;
   j->size          = size;
   j->is_executable = 0;
   j->src_addr      = pages(size, nx_code_memory ? PROT_NONE : PROT_READ | PROT_WRITE, NULL);
   j->rx_addr       = pages(size, nx_code_memory ? PROT_READ : PROT_NONE, NULL);
   j->rw_addr       = nx_code_memory ? pages(size, PROT_READ | PROT_WRITE, NULL) : j->src_addr;
   nx_buffers++;
   return 0;
}

Result jitTransitionToExecutable(Jit *j)
{
   if (!nx_code_memory && !j->is_executable)
   {
      pages(j->size, PROT_NONE, j->src_addr);
      pages(j->size, PROT_READ, j->rx_addr);
   }
   j->is_executable = 1;
   return 0;
}

Result jitTransitionToWritable(Jit *j)
{
   /* the kernel does not take pages away that are mapped elsewhere */
   if (nx_aliases)
      return 1;
   if (!nx_code_memory && j->is_executable)
   {
      pages(j->size, PROT_NONE, j->rx_addr);
      pages(j->size, PROT_READ | PROT_WRITE, j->src_addr);
   }
   j->is_executable = 0;
   return 0;
}

Result jitClose(Jit *j)
{
   if (jitTransitionToWritable(j))
      return 1;
   munmap(j->src_addr, j->size);
   munmap(j->rx_addr, j->size);
   if (nx_code_memory)
      munmap(j->rw_addr, j->size);
   close(nx_fd);
   nx_buffers--;
   return 0;
}

int envIsSyscallHinted(unsigned svc)
{
   return !((svc == 0x74 || svc == 0x75) && nx_no_map_calls);
}

Handle envGetOwnProcessHandle(void) { return 7; }
void virtmemLock(void)   { nx_locked++; }
void virtmemUnlock(void) { nx_locked--; }

void *virtmemFindAslr(size_t size, size_t guard_size)
{
   (void)guard_size;
   return nx_locked ? pages(size, PROT_NONE, NULL) : NULL;
}

Result svcMapProcessMemory(void *dst, Handle proc, u64 src, u64 size)
{
   if (proc != 7 || !src || nx_map_fails)
      return 1;
   pages((size_t)size, PROT_READ | PROT_WRITE, dst);
   nx_aliases++;
   return 0;
}

Result svcUnmapProcessMemory(void *dst, Handle proc, u64 src, u64 size)
{
   if (proc != 7 || !src || !nx_aliases)
      return 1;
   munmap(dst, (size_t)size);
   nx_aliases--;
   return 0;
}

void armDCacheFlush(void *addr, size_t size)      { cleaned = (uint8_t*)addr; cleaned_bytes = size; }
void armICacheInvalidate(void *addr, size_t size) { dropped = (uint8_t*)addr; dropped_bytes = size; }

static void run(const char *mode, int works)
{
   int again;
   for (again = 0; again < 2; again++)
   {
      uint8_t *rw, *rx;
      CHECK(switch_jit_init(CACHE_BYTES) == works);
      rw = (uint8_t*)switch_jit_rw();
      rx = (uint8_t*)switch_jit_rx();
      CHECK(!rw == !works && !rx == !works);
      if (works && rw && rx)
      {
         CHECK(rw != rx);
         CHECK(switch_jit_init(CACHE_BYTES) && switch_jit_rw() == rw);
         CHECK(!switch_jit_init(CACHE_BYTES * 2));
         memset(rw + 4096 - 8, 0x5a, 16);
         rw[CACHE_BYTES - 1] = 0xa5;
         CHECK(rx[4096 - 8] == 0x5a && rx[4096 + 7] == 0x5a && !rx[4096 + 8] && rx[CACHE_BYTES - 1] == 0xa5);
         switch_jit_publish(rx + 4096 - 8, rx + 4096 + 8);
         CHECK(cleaned == rw + 4096 - 8 && cleaned_bytes == 16);
         CHECK(dropped == rx + 4096 - 8 && dropped_bytes == 16);
         cleaned = dropped = NULL;
         switch_jit_publish(rx + 64, rx + 64);
         CHECK(!cleaned && !dropped);
         switch_jit_publish(rx, rx + CACHE_BYTES);
         CHECK(cleaned == rw && dropped_bytes == CACHE_BYTES);
      }
      switch_jit_close();
      switch_jit_close();
      CHECK(!switch_jit_rw() && !switch_jit_rx());
      CHECK(!nx_buffers && !nx_aliases && !nx_locked);
   }
}

int main(void)
{
   nx_code_memory = 1;
   run("code memory", 1);
   nx_code_memory = 0;
   run("process memory", 1);
   nx_no_map_calls = 1;
   run("no calls to map it twice", 0);
   nx_no_map_calls = 0;
   nx_map_fails = 1;
   run("mapping it twice fails", 0);
   nx_map_fails = 0;
   nx_no_jit = 1;
   run("no jit", 0);
   if (!failures)
      printf("switch jit: ok\n");
   return failures ? 1 : 0;
}
