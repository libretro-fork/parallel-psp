/* SPDX-License-Identifier: GPL-2.0-or-later */
/* As much of libnx and libounce as Common/SwitchMemory.c asks for, on Linux:
 * system.c has the functions. */
#ifndef SWITCHMEM_SWITCH_H
#define SWITCHMEM_SWITCH_H

#include <stddef.h>
#include <stdint.h>

/* The file is built with what only the Switch 2 has in it */
#ifndef __SWITCH2__
#define __SWITCH2__ 1
#endif

typedef uint64_t u64;
typedef uint32_t Result;
typedef uint32_t Handle;
typedef struct VirtmemReservation VirtmemReservation;
typedef enum { JitType_SetProcessMemoryPermission, JitType_CodeMemory } JitType;
typedef struct
{
   JitType type;
   size_t size;
   void *src_addr;
   void *rx_addr;
   void *rw_addr;
   int is_executable;
   VirtmemReservation *rv;
} Jit;

enum { Perm_Rx = 5 };
#define INVALID_HANDLE  ((Handle)0)

#define R_SUCCEEDED(rc) ((rc) == 0)
#define R_FAILED(rc)    ((rc) != 0)
#define jitGetRxAddr(j) ((j)->rx_addr)
#define jitGetRwAddr(j) ((j)->rw_addr)

int envIsSyscallHinted(unsigned svc);
Handle envGetOwnProcessHandle(void);

Result jitCreate(Jit *jit, size_t size);
Result jitTransitionToExecutable(Jit *jit);
Result jitClose(Jit *jit);
Result kaihenPublishJitAlias(Jit *jit, size_t offset, const void *bytes, size_t size);
void armDCacheFlush(void *at, size_t size);
void armICacheInvalidate(void *at, size_t size);

void virtmemLock(void);
void virtmemUnlock(void);
void *virtmemFindAslr(size_t size, size_t guard);
void *virtmemFindCodeMemory(size_t size, size_t guard);
VirtmemReservation *virtmemAddReservation(void *at, size_t size);
void virtmemRemoveReservation(VirtmemReservation *rv);

Result svcMapProcessCodeMemory(Handle process, u64 dst, u64 src, u64 size);
Result svcUnmapProcessCodeMemory(Handle process, u64 dst, u64 src, u64 size);
Result svcSetProcessMemoryPermission(Handle process, u64 at, u64 size, uint32_t perm);
Result svcMapProcessMemory(void *dst, Handle process, u64 src, u64 size);
Result svcUnmapProcessMemory(void *dst, Handle process, u64 src, u64 size);

/* The test's: what is mapped or reserved, and what was asked for that the
 * system would not have done */
int switchmem_live(void);
int switchmem_faults(void);

#endif
