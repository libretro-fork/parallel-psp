/* SPDX-License-Identifier: GPL-2.0-or-later */
/* A system for Common/SwitchMemory.c, on Linux. SWITCHMEM_WAY is how it gives
 * memory for code:
 *    object   one block at two addresses, as from svcCreateCodeMemory()
 *    loader   the Switch 2's: what is written is somewhere else altogether, and
 *             only what is published is there to be run
 *    one      either written or run; process memory can be mapped again
 *    nocode   not at all
 *    none     nor may process memory be mapped
 * Memory that is run can't be written where it runs, nor memory at its old
 * address once it is mapped as code, as on the console. */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <switch.h>

#define MAX_BLOCKS 64
#define MAX_VIEWS  128

struct VirtmemReservation
{
   char *at;
   size_t size;
   struct VirtmemReservation *next;
};

typedef struct
{
   char *at;            /* where it runs, or is code */
   void *from;          /* the heap's memory it was made of */
   char *hidden;        /* the loader's own way to write to it */
   size_t size;
   int fd;
} block_t;

typedef struct
{
   char *at;
   size_t size;
   block_t *block;
   u64 src;
} view_t;

static block_t blocks[MAX_BLOCKS];
static view_t views[MAX_VIEWS];
static VirtmemReservation *reservations;
static int locked, faults, jits;

enum { WAY_OBJECT, WAY_LOADER, WAY_ONE, WAY_NOCODE, WAY_NONE };

static int way(void)
{
   const char *name = getenv("SWITCHMEM_WAY");
   if (!name || !strcmp(name, "loader"))
      return WAY_LOADER;
   return !strcmp(name, "object") ? WAY_OBJECT : !strcmp(name, "one") ? WAY_ONE
      : !strcmp(name, "nocode") ? WAY_NOCODE : WAY_NONE;
}

static Result fault(const char *what)
{
   faults++;
   fprintf(stderr, "switchmem: %s\n", what);
   return 1;
}

int switchmem_faults(void)
{
   return faults;
}

int switchmem_live(void)
{
   int i, live = jits;
   VirtmemReservation *rv;
   for (i = 0; i < MAX_BLOCKS; i++)
      live += blocks[i].at != NULL;
   for (i = 0; i < MAX_VIEWS; i++)
      live += views[i].at != NULL;
   for (rv = reservations; rv; rv = rv->next)
      live++;
   return live;
}

int envIsSyscallHinted(unsigned svc)
{
   return svc >= 0x73 && svc <= 0x78 && way() != WAY_NONE;
}

Handle envGetOwnProcessHandle(void)
{
   return way() == WAY_NONE ? INVALID_HANDLE : 1;
}

/* Addresses */

void virtmemLock(void)
{
   if (locked++)
      fault("virtmemLock() twice");
}

void virtmemUnlock(void)
{
   if (--locked)
      fault("virtmemUnlock() without the lock");
}

void *virtmemFindAslr(size_t size, size_t guard)
{
   void *at;
   (void)guard;
   if (!locked)
      return NULL;
   at = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
   if (at == MAP_FAILED)
      return NULL;
   munmap(at, size);
   return at;
}

void *virtmemFindCodeMemory(size_t size, size_t guard)
{
   return virtmemFindAslr(size, guard);
}

static int keep(void *at, size_t size)
{
   return mmap(at, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) == at;
}

VirtmemReservation *virtmemAddReservation(void *at, size_t size)
{
   VirtmemReservation *rv = (VirtmemReservation *)malloc(sizeof(*rv));
   if (!locked || !rv || !keep(at, size))
   {
      fault("virtmemAddReservation()");
      free(rv);
      return NULL;
   }
   rv->at       = (char *)at;
   rv->size     = size;
   rv->next     = reservations;
   reservations = rv;
   return rv;
}

void virtmemRemoveReservation(VirtmemReservation *rv)
{
   VirtmemReservation **link = &reservations;
   while (*link && *link != rv)
      link = &(*link)->next;
   if (!locked || !*link)
   {
      fault("virtmemRemoveReservation()");
      return;
   }
   *link = rv->next;
   munmap(rv->at, rv->size);
   free(rv);
}

static int reserved(const char *at, size_t size)
{
   const VirtmemReservation *rv;
   for (rv = reservations; rv; rv = rv->next)
      if (at >= rv->at && at + size <= rv->at + rv->size)
         return 1;
   return 0;
}

/* @at is either in a reservation, or was found just now and is still free */
static int put(block_t *block, char *at, size_t offset, size_t size, int prot)
{
   const int fixed = reserved(at, size) ? MAP_FIXED : MAP_FIXED_NOREPLACE;
   return mmap(at, size, prot, MAP_SHARED | fixed, block->fd, (off_t)offset) == at;
}

static void take(char *at, size_t size)
{
   if (reserved(at, size))
      keep(at, size);
   else
      munmap(at, size);
}

/* Blocks */

static block_t *block_make(void *at, void *from, size_t size)
{
   int i;
   for (i = 0; i < MAX_BLOCKS && blocks[i].at; i++);
   if (i == MAX_BLOCKS)
      return NULL;
   blocks[i].fd = memfd_create("switchmem", 0);
   if (blocks[i].fd < 0 || ftruncate(blocks[i].fd, (off_t)size)
         || (from && pwrite(blocks[i].fd, from, size, 0) != (ssize_t)size)
         || !put(&blocks[i], (char *)at, 0, size, PROT_READ | PROT_EXEC))
      return NULL;
   blocks[i].at     = (char *)at;
   blocks[i].from   = from;
   blocks[i].hidden = NULL;
   blocks[i].size   = size;
   return &blocks[i];
}

static block_t *block_of(u64 at, u64 size)
{
   int i;
   for (i = 0; i < MAX_BLOCKS; i++)
      if (blocks[i].at && at >= (uintptr_t)blocks[i].at
            && at + size <= (uintptr_t)blocks[i].at + blocks[i].size)
         return &blocks[i];
   return NULL;
}

static int block_end(block_t *block)
{
   int i;
   for (i = 0; i < MAX_VIEWS; i++)
      if (views[i].at && views[i].block == block)
         return 0;
   if (block->hidden)
      munmap(block->hidden, block->size);
   take(block->at, block->size);
   close(block->fd);
   block->at = NULL;
   return 1;
}

Result svcMapProcessCodeMemory(Handle process, u64 dst, u64 src, u64 size)
{
   if (process != 1 || (dst | src | size) & 0xfff || !reserved((char *)(uintptr_t)dst, size)
         || !block_make((void *)(uintptr_t)dst, (void *)(uintptr_t)src, size))
      return fault("svcMapProcessCodeMemory()");
   mprotect((void *)(uintptr_t)src, size, PROT_NONE);
   return 0;
}

Result svcUnmapProcessCodeMemory(Handle process, u64 dst, u64 src, u64 size)
{
   block_t *block = block_of(dst, size);
   if (process != 1 || !block || (uintptr_t)block->from != src || block->size != size
         || !block_end(block))
      return fault("svcUnmapProcessCodeMemory()");
   mprotect((void *)(uintptr_t)src, size, PROT_READ | PROT_WRITE);
   return 0;
}

Result svcSetProcessMemoryPermission(Handle process, u64 at, u64 size, uint32_t perm)
{
   if (process != 1 || !block_of(at, size) || perm != Perm_Rx)
      return fault("svcSetProcessMemoryPermission()");
   return 0;
}

Result svcMapProcessMemory(void *dst, Handle process, u64 src, u64 size)
{
   block_t *block = block_of(src, size);
   int i;
   for (i = 0; i < MAX_VIEWS && views[i].at; i++);
   /* (the recompiler's is made where the lock says that it is free) */
   if (process != 1 || !block || i == MAX_VIEWS || (!locked && !reserved((char *)dst, size))
         || ((uintptr_t)dst | src | size) & 0xfff
         || !put(block, (char *)dst, (size_t)(src - (uintptr_t)block->at), size, PROT_READ | PROT_WRITE))
      return fault("svcMapProcessMemory()");
   views[i].at    = (char *)dst;
   views[i].size  = size;
   views[i].block = block;
   views[i].src   = src;
   return 0;
}

Result svcUnmapProcessMemory(void *dst, Handle process, u64 src, u64 size)
{
   int i;
   for (i = 0; i < MAX_VIEWS; i++)
      if (dst && views[i].at == (char *)dst && views[i].src == src && views[i].size == size && process == 1)
      {
         take(views[i].at, size);
         views[i].at = NULL;
         return 0;
      }
   return fault("svcUnmapProcessMemory()");
}

/* Code */

Result jitCreate(Jit *jit, size_t size)
{
   block_t *block;

   memset(jit, 0, sizeof(*jit));
   if (way() >= WAY_NOCODE)
      return 1;
   size          = (size + 0xfff) & ~(size_t)0xfff;
   jit->type     = way() == WAY_OBJECT ? JitType_CodeMemory : JitType_SetProcessMemoryPermission;
   jit->size     = size;
   jit->src_addr = aligned_alloc(0x1000, size);
   virtmemLock();
   jit->rx_addr  = virtmemFindCodeMemory(size, 0x1000);
   jit->rv       = virtmemAddReservation(jit->rx_addr, size);
   virtmemUnlock();
   jit->rw_addr  = jit->src_addr;
   if (way() != WAY_ONE)
   {
      block = block_make(jit->rx_addr, NULL, size);
      if (!block)
         return fault("jitCreate()");
      block->hidden = (char *)mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, block->fd, 0);
      jit->rw_addr  = way() == WAY_OBJECT ? block->hidden : malloc(size);
   }
   jits++;
   return 0;
}

Result jitTransitionToExecutable(Jit *jit)
{
   Result rc = 0;
   if (jit->type == JitType_SetProcessMemoryPermission && jit->rw_addr == jit->src_addr && !jit->is_executable)
      rc = svcMapProcessCodeMemory(1, (uintptr_t)jit->rx_addr, (uintptr_t)jit->src_addr, jit->size);
   if (R_SUCCEEDED(rc))
      jit->is_executable = 1;
   return rc;
}

Result jitClose(Jit *jit)
{
   if (jit->type == JitType_SetProcessMemoryPermission && jit->rw_addr == jit->src_addr)
   {
      if (jit->is_executable && R_FAILED(svcUnmapProcessCodeMemory(1, (uintptr_t)jit->rx_addr,
               (uintptr_t)jit->src_addr, jit->size)))
         return 1;
   }
   else
   {
      if (!block_end(block_of((uintptr_t)jit->rx_addr, jit->size)))
         return fault("jitClose()");
      if (jit->type != JitType_CodeMemory)
         free(jit->rw_addr);
   }
   virtmemLock();
   virtmemRemoveReservation(jit->rv);
   virtmemUnlock();
   free(jit->src_addr);
   jits--;
   return 0;
}

Result kaihenPublishJitAlias(Jit *jit, size_t offset, const void *bytes, size_t size)
{
   block_t *block = block_of((uintptr_t)jit->rx_addr, jit->size);
   if (way() != WAY_LOADER || !block || offset > jit->size || size > jit->size - offset)
      return fault("kaihenPublishJitAlias()");
   memcpy(block->hidden + offset, bytes, size);
   return 0;
}

void armDCacheFlush(void *at, size_t size)
{
   (void)at;
   (void)size;
}

void armICacheInvalidate(void *at, size_t size)
{
#ifdef __aarch64__
   /* What emulates this processor may go by the pages that are written to, and
    * these are written to at another address */
   char *page = (char *)((uintptr_t)at & ~(uintptr_t)0xfff);
   const size_t pages = (size_t)((char *)at + size - page);
   mprotect(page, pages, PROT_READ);
   mprotect(page, pages, PROT_READ | PROT_EXEC);
#endif
   __builtin___clear_cache((char *)at, (char *)at + size);
}
