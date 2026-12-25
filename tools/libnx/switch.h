/* What the Switch's code cache (arm64/switch_jit.c) asks of libnx, for
 * tools/test_switch_jit.c, which has it on POSIX with the kernel's rules. */
#ifndef PARALLEL_TEST_SWITCH_H
#define PARALLEL_TEST_SWITCH_H

#include <stddef.h>
#include <stdint.h>

typedef uint64_t u64;
typedef uint32_t u32;
typedef u32 Result;
typedef u32 Handle;
#define R_FAILED(rc)    ((rc) != 0)
#define R_SUCCEEDED(rc) ((rc) == 0)

typedef enum { JitType_SetProcessMemoryPermission, JitType_CodeMemory } JitType;
typedef struct
{
   JitType type;
   size_t  size;
   void   *src_addr;
   void   *rx_addr;
   void   *rw_addr;
   int     is_executable;
} Jit;

Result jitCreate(Jit *j, size_t size);
Result jitTransitionToWritable(Jit *j);
Result jitTransitionToExecutable(Jit *j);
Result jitClose(Jit *j);
#define jitGetRwAddr(j) ((j)->rw_addr)
#define jitGetRxAddr(j) ((j)->rx_addr)

int    envIsSyscallHinted(unsigned svc);
Handle envGetOwnProcessHandle(void);
void   virtmemLock(void);
void   virtmemUnlock(void);
void  *virtmemFindAslr(size_t size, size_t guard_size);
Result svcMapProcessMemory(void *dst, Handle proc, u64 src, u64 size);
Result svcUnmapProcessMemory(void *dst, Handle proc, u64 src, u64 size);
void   armDCacheFlush(void *addr, size_t size);
void   armICacheInvalidate(void *addr, size_t size);

#endif
