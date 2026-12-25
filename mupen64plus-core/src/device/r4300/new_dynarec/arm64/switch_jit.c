/* The recompiler's code cache on the Switch and the Switch 2: written
 * through one mapping and run through another, for a block is patched while
 * its caller runs. No mapping moves or grows between content load and
 * unload.
 *
 * Both take it from the system's jit buffer. Where that is a code memory
 * object, both mappings come with it. Otherwise the Switch 2's loader owns
 * the one that is run, and changed bytes are published to it; on the Switch
 * the second mapping is made here, for libnx only turns one of the two on
 * at a time. */
#ifdef __SWITCH2__
#include <kaihen.h>
#else
#include <switch.h>
#endif
#include <stdlib.h>
#include <string.h>
#include "switch_jit.h"

static Jit code;
static int ready;
static void *code_rw;

#ifndef __SWITCH2__
/* the executable pages, mapped again to be written: NULL if the loader did
 * not give the program the calls for it */
static void *switch_jit_map_rw(void)
{
   void *at;
   Result rc;
   if (!envIsSyscallHinted(0x74) || !envIsSyscallHinted(0x75))
      return NULL;
   /* (the pages of the allocation cannot be reached once these are there) */
   if (R_FAILED(jitTransitionToExecutable(&code)))
      return NULL;
   virtmemLock();
   at = virtmemFindAslr(code.size, 0x1000);
   rc = at ? svcMapProcessMemory(at, envGetOwnProcessHandle(), (u64)code.rx_addr, code.size) : 1;
   virtmemUnlock();
   return R_SUCCEEDED(rc) ? at : NULL;
}
#endif

int switch_jit_init(size_t size)
{
   Result rc;
   if (ready)
      return code.size == size;
   memset(&code, 0, sizeof(code));
   rc = jitCreate(&code, size);
   if (R_FAILED(rc))
      return 0;
   code_rw = jitGetRwAddr(&code);
   /* Plain permission toggling cannot patch a block while its caller is
    * executing. */
   if (code.type != JitType_CodeMemory && code.rw_addr == code.src_addr)
   {
#ifdef __SWITCH2__
      code_rw = NULL;
#else
      code_rw = switch_jit_map_rw();
#endif
      if (!code_rw)
      {
         jitClose(&code);
         return 0;
      }
   }
   ready = 1;
   return 1;
}

void switch_jit_close(void)
{
   if (!ready)
      return;
#ifndef __SWITCH2__
   if (code_rw && code_rw != code.rw_addr)
   {
      if (R_FAILED(svcUnmapProcessMemory(code_rw, envGetOwnProcessHandle(), (u64)code.rx_addr, code.size)))
         return;
      code_rw = code.rw_addr;
   }
#endif
   if (R_SUCCEEDED(jitClose(&code)))
   {
      ready = 0;
      code_rw = NULL;
      memset(&code, 0, sizeof(code));
   }
}

void *switch_jit_rw(void) { return ready ? code_rw : NULL; }
void *switch_jit_rx(void) { return ready ? jitGetRxAddr(&code) : NULL; }

void switch_jit_publish(const void *start, const void *end)
{
   uintptr_t first = (uintptr_t)start;
   uintptr_t last = (uintptr_t)end;
   uintptr_t rx = (uintptr_t)code.rx_addr;
   size_t offset, size;
   if (!ready || first < rx || last < first || last - rx > code.size)
      abort();
   offset = (size_t)(first - rx);
   size = (size_t)(last - first);
   if (!size)
      return;
#ifdef __SWITCH2__
   if (code.type != JitType_CodeMemory)
   {
      if (R_FAILED(kaihenPublishJitAlias(&code, offset, (char *)code_rw + offset, size)))
         abort(); /* Never execute stale instructions after failed publication. */
   }
   else
#endif
      armDCacheFlush((char *)code_rw + offset, size);
   /* Required producer/consumer dependency: the bytes are where RX reads
    * them; this thread must invalidate it before executing the new code. */
   armICacheInvalidate((void *)start, size);
}
