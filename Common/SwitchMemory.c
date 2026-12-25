/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
#include "Common/SwitchMemory.h"

#ifdef HAVE_SWITCH_CODE

#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#include <switch.h>
#ifdef __SWITCH2__
#include <kaihen.h>
#endif

#define PAGE           0x1000u
#define PAGES(size)    (((size) + PAGE - 1) & ~(size_t)(PAGE - 1))

/* System calls a program only has if its loader gave it them: any other ends it */
#define SVC_SET_PROCESS_MEMORY_PERMISSION 0x73
#define SVC_MAP_PROCESS_MEMORY            0x74
#define SVC_UNMAP_PROCESS_MEMORY          0x75
#define SVC_MAP_PROCESS_CODE_MEMORY       0x77
#define SVC_UNMAP_PROCESS_CODE_MEMORY     0x78

static int can_map_process_memory(void)
{
   return envIsSyscallHinted(SVC_MAP_PROCESS_MEMORY)
      && envIsSyscallHinted(SVC_UNMAP_PROCESS_MEMORY)
      && envGetOwnProcessHandle() != INVALID_HANDLE;
}

/*
 * Code
 */

/* The CPU's recompiler, the vertex decoder's and the software renderer's two */
#define CODE_SLOTS  8
#define CODE_KEPT   (16u * 1024u * 1024u)    /* the size of the CPU's */

enum
{
   SLOT_FREE = 0,
   SLOT_USED,
   SLOT_KEPT,        /* for the next that wants CODE_KEPT */
   SLOT_STUCK        /* the system did not take it back */
};

typedef struct
{
   Jit jit;
   void *rw;
   int state;
} code_t;

static code_t s_code[CODE_SLOTS];
static int s_code_available = -1;

#ifdef __SWITCH2__
/* The Switch 2's loader owns what runs, and is handed what is to be there */
static int code_is_loaders(const code_t *code)
{
   return code->jit.type == JitType_SetProcessMemoryPermission && code->rw == code->jit.rw_addr;
}
#endif

static int code_make(code_t *code, size_t size)
{
   memset(code, 0, sizeof(*code));
   if (R_FAILED(jitCreate(&code->jit, size)))
      return 0;
   code->rw = jitGetRwAddr(&code->jit);
   if (code->jit.type == JitType_CodeMemory || code->jit.rw_addr != code->jit.src_addr)
      return 1;

   /* Memory that is either written or run. Blocks are joined while others run,
    * so it has to be both: it stays executable, and is mapped again to write. */
   code->rw = NULL;
   if (can_map_process_memory() && R_SUCCEEDED(jitTransitionToExecutable(&code->jit)))
   {
      void *at;
      virtmemLock();
      at = virtmemFindAslr(code->jit.size, PAGE);
      if (at && R_SUCCEEDED(svcMapProcessMemory(at, envGetOwnProcessHandle(),
            (u64)(uintptr_t)jitGetRxAddr(&code->jit), code->jit.size)))
         code->rw = at;
      virtmemUnlock();
   }
   if (code->rw)
      return 1;
   jitClose(&code->jit);
   return 0;
}

static void code_unmake(code_t *code)
{
   code->state = SLOT_STUCK;
   if (code->rw != code->jit.rw_addr
         && R_FAILED(svcUnmapProcessMemory(code->rw, envGetOwnProcessHandle(),
               (u64)(uintptr_t)jitGetRxAddr(&code->jit), code->jit.size)))
      return;
   code->rw = code->jit.rw_addr;
   if (R_SUCCEEDED(jitClose(&code->jit)))
      code->state = SLOT_FREE;
}

static code_t *code_find(int state)
{
   unsigned i;
   for (i = 0; i < CODE_SLOTS; i++)
      if (s_code[i].state == state)
         return &s_code[i];
   return NULL;
}

int switch_code_available(void)
{
   if (s_code_available < 0)
   {
      code_t *code     = code_find(SLOT_FREE);
      s_code_available = code && code_make(code, CODE_KEPT);
      if (s_code_available)
         code->state   = SLOT_KEPT;
   }
   return s_code_available;
}

void *switch_code_alloc(size_t size, void **rw)
{
   code_t *code = NULL;

   *rw  = NULL;
   size = PAGES(size);
   if (!switch_code_available())
      return NULL;
   if (size == CODE_KEPT)
      code = code_find(SLOT_KEPT);
   if (!code)
   {
      code = code_find(SLOT_FREE);
      if (!code || !code_make(code, size))
         return NULL;
   }
   code->state = SLOT_USED;
   *rw         = code->rw;
   return jitGetRxAddr(&code->jit);
}

void switch_code_free(void *rx)
{
   unsigned i;
   for (i = 0; i < CODE_SLOTS; i++)
   {
      code_t *code = &s_code[i];
      if (code->state != SLOT_USED || jitGetRxAddr(&code->jit) != rx)
         continue;
      if (code->jit.size == CODE_KEPT && !code_find(SLOT_KEPT))
         code->state = SLOT_KEPT;
      else
         code_unmake(code);
      return;
   }
}

void switch_code_publish(const void *start, const void *end)
{
   const uintptr_t first = (uintptr_t)start;
   const size_t size     = (size_t)((uintptr_t)end - first);
   unsigned i;

   if (!size)
      return;
   for (i = 0; i < CODE_SLOTS; i++)
   {
      code_t *code        = &s_code[i];
      const size_t offset = (size_t)(first - (uintptr_t)jitGetRxAddr(&code->jit));
      char *from;

      if (code->state != SLOT_USED || offset >= code->jit.size)
         continue;
      if (size > code->jit.size - offset)
         break;
      from = (char *)code->rw + offset;
#ifdef __SWITCH2__
      if (code_is_loaders(code))
      {
         if (R_FAILED(kaihenPublishJitAlias(&code->jit, offset, from, size)))
            break;
      }
      else
#endif
         armDCacheFlush(from, size);
      armICacheInvalidate((void *)first, size);
      return;
   }
   /* To run what was there before would be worse */
   abort();
}

/*
 * The guest's memory
 */

#define ARENA_RANGE  ((size_t)1 << 32)
#define ARENA_VIEWS  64

static struct
{
   void *heap;             /* the memory, which can't be used here while it is mapped at */
   char *code;             /* where views can be made of */
   char *range;
   VirtmemReservation *code_rv;
   VirtmemReservation *range_rv;
   size_t size;
   struct
   {
      void *at;
      size_t offset;
      size_t size;
   } views[ARENA_VIEWS];
} s_arena;

/* Addresses that nothing else of the program is given */
static void *reserve(size_t size, int code, VirtmemReservation **rv)
{
   void *at;
   virtmemLock();
   at  = code ? virtmemFindCodeMemory(size, PAGE) : virtmemFindAslr(size, PAGE);
   *rv = at ? virtmemAddReservation(at, size) : NULL;
   virtmemUnlock();
   return *rv ? at : NULL;
}

static void unreserve(VirtmemReservation **rv)
{
   if (!*rv)
      return;
   virtmemLock();
   virtmemRemoveReservation(*rv);
   virtmemUnlock();
   *rv = NULL;
}

void *switch_arena_make(size_t size)
{
   char *code;

   switch_arena_free();
   if (s_arena.heap      /* it could not be given back */
         || !can_map_process_memory()
         || !envIsSyscallHinted(SVC_SET_PROCESS_MEMORY_PERMISSION)
         || !envIsSyscallHinted(SVC_MAP_PROCESS_CODE_MEMORY)
         || !envIsSyscallHinted(SVC_UNMAP_PROCESS_CODE_MEMORY))
      return NULL;

   s_arena.size  = PAGES(size);
   s_arena.heap  = memalign(PAGE, s_arena.size);
   s_arena.range = (char *)reserve(ARENA_RANGE, 0, &s_arena.range_rv);
   code          = (char *)reserve(s_arena.size, 1, &s_arena.code_rv);
   if (s_arena.heap && s_arena.range && code)
   {
      memset(s_arena.heap, 0, s_arena.size);
      if (R_SUCCEEDED(svcMapProcessCodeMemory(envGetOwnProcessHandle(),
            (u64)(uintptr_t)code, (u64)(uintptr_t)s_arena.heap, s_arena.size)))
      {
         s_arena.code = code;
         if (R_SUCCEEDED(svcSetProcessMemoryPermission(envGetOwnProcessHandle(),
               (u64)(uintptr_t)code, s_arena.size, Perm_Rx)))
            return s_arena.range;
      }
   }
   switch_arena_free();
   return NULL;
}

int switch_arena_view(void *at, size_t offset, size_t size)
{
   unsigned i;

   if (!s_arena.code || offset > s_arena.size || size > s_arena.size - offset)
      return 0;
   for (i = 0; i < ARENA_VIEWS && s_arena.views[i].at; i++);
   if (i == ARENA_VIEWS || R_FAILED(svcMapProcessMemory(at, envGetOwnProcessHandle(),
         (u64)(uintptr_t)(s_arena.code + offset), size)))
      return 0;
   s_arena.views[i].at     = at;
   s_arena.views[i].offset = offset;
   s_arena.views[i].size   = size;
   return 1;
}

static int view_end(unsigned i)
{
   if (R_FAILED(svcUnmapProcessMemory(s_arena.views[i].at, envGetOwnProcessHandle(),
         (u64)(uintptr_t)(s_arena.code + s_arena.views[i].offset), s_arena.views[i].size)))
      return 0;
   s_arena.views[i].at = NULL;
   return 1;
}

void switch_arena_unview(void *at)
{
   unsigned i;
   for (i = 0; i < ARENA_VIEWS; i++)
      if (at && s_arena.views[i].at == at)
      {
         view_end(i);
         return;
      }
}

void switch_arena_free(void)
{
   unsigned i;
   for (i = 0; i < ARENA_VIEWS; i++)
      if (s_arena.views[i].at && !view_end(i))
         return;
   if (s_arena.code && R_FAILED(svcUnmapProcessCodeMemory(envGetOwnProcessHandle(),
         (u64)(uintptr_t)s_arena.code, (u64)(uintptr_t)s_arena.heap, s_arena.size)))
      return;
   unreserve(&s_arena.code_rv);
   unreserve(&s_arena.range_rv);
   free(s_arena.heap);
   memset(&s_arena, 0, sizeof(s_arena));
}

void switch_memory_release(void)
{
   unsigned i;
   for (i = 0; i < CODE_SLOTS; i++)
      if (s_code[i].state == SLOT_KEPT || s_code[i].state == SLOT_USED)
         code_unmake(&s_code[i]);
   s_code_available = -1;
   switch_arena_free();
}

#endif
