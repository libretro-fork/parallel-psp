/* unittest/TestVideoMemoryHost.c on the core's own build: guest pages left to the GPU are
 * filled on their first access through every alias and mirror, by generated code's mapping
 * or a native load, and on Windows, Linux and macOS alike, with pages up to 64 KiB. */
#include <stdint.h>
#include <stdio.h>

#include "Common/ExceptionHandler.h"
#include "Core/HW/VideoMemory.h"
#include "Core/MemMapC.h"
#include "Core/System.h"

bool TestVideoMemoryHost(void);

static int jit_faults, fills;

static bool jit_fault(uintptr_t address, void *context)
{
   (void)address;
   (void)context;
   jit_faults++;
   return false;
}

static bool fill(void *owner)
{
   (void)owner;
   fills++;
   return true;
}

/* A load 12 KiB past a tracked buffer, in its 16 KiB page but not its 4 KiB one, fills it only
 * when the protection is that coarse. */
static bool granularity(uint32_t page_size, bool expect_fill)
{
   static int owner;
   bool ok = true;

   g_videoMemoryPageSizeOverride = page_size;
   g_MemorySize = RAM_NORMAL_SIZE;
   if (!mem_map_init(false))
      return false;
   if (CanDeferVideoMemory())
   {
      fills = 0;
      ok = TrackVideoMemory(0x08810080, 256, &owner, fill);
      (void)*(volatile const uint32_t *)(g_memBase + 0x08813000);
      ok = ok && (fills == 1) == expect_fill;
      ResolveAllVideoMemory();
   }
   mem_map_shutdown();
   g_videoMemoryPageSizeOverride = 0;
   return ok;
}

int main(void)
{
   bool ok = TestVideoMemoryHost();

   /* Again behind the JIT's fault handler, as in a running game: the video pages are still
    * filled, and none of their faults reach it. */
   exception_handler_install(jit_fault);
   ok = ok && TestVideoMemoryHost() && jit_faults == 0;
   exception_handler_uninstall();
   /* Protected in 16 KiB and 64 KiB pages, as on Apple silicon and some Android devices. */
   g_videoMemoryPageSizeOverride = 16384;
   ok = ok && TestVideoMemoryHost();
   g_videoMemoryPageSizeOverride = 65536;
   ok = ok && TestVideoMemoryHost();
   g_videoMemoryPageSizeOverride = 0;
   ok = ok && granularity(4096, false) && granularity(16384, true);
   printf("videomemtest: %s\n", ok ? "ok" : "FAIL");
   return ok ? 0 : 1;
}
