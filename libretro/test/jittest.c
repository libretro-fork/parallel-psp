/* The jit for x86 against the interpreter */

#include <retro_posix_source.h>

#include "cpustub.h"
/* It adds four elements up in pairs, which rounds differently. */
#define OTHER_DOT_ORDER
#include "cpurandom.h"

#include "Common/CPUDetect.h"
#include "Core/Config.h"
#include "Core/MIPS/JitCommon/JitCommon.h"

Config g_Config;

bool config_fast_memory(void) { return g_Config.bFastMemory; }
void coretiming_force_check(void) {}
const HLEFunction *GetSyscallFunctionData(u32 op, u32 pc)
{
   static const HLEFunction stop = { 0 };

   (void)op;
   (void)pc;
   return &stop;
}
hle_call_t GetQuickSyscallFunc(const HLEFunction *info, u32 op) { (void)info; (void)op; return NULL; }
void CallSyscall(u32 op) { (void)op; SET_CORE_STATE(CORE_POWERDOWN); }
void CallSyscallUnresolvedAtPC(u32 pc) { (void)pc; SET_CORE_STATE(CORE_POWERDOWN); }
void ir_jit_create(void) {}

int main(void)
{
#if PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64)
   int i, mode, bad = 0;

   g_MemorySize = RAM_NORMAL_SIZE;
   if (!mem_map_init(false) || !mem_map_active())
      return 1;
   random_data();
   for (mode = 0; mode < 4; mode++)
   {
      static const char *const how[4] = { "", "without fast memory", "with SSE2 alone", "with SSE2 alone and without fast memory" };
      const CPUInfo saved             = cpu_info;

      g_Config.bFastMemory = !(mode & 1);
      if (mode & 2)
      {
         cpu_info.bSSE3   = false;
         cpu_info.bSSSE3  = false;
         cpu_info.bSSE4_1 = false;
         cpu_info.bAVX    = false;
         cpu_info.bBMI2   = false;
      }
      jit_create(CPU_CORE_JIT);
      CHECK(jit_exists());
      for (i = 0; i < 60000 && bad < 10; i++)
      {
         random_code(1 + i % COUNT, (i & 4) != 0);
         WriteUnchecked_U32(12, STOP);
         jit_invalidate(CODE, code.size);
         random_code_start();
         SET_CORE_STATE(CORE_RUNNING_CPU);
         jit_run();
         if (!random_code_good(how[mode]))
            bad++;
      }
      jit_destroy();
      cpu_info = saved;
   }
   CHECK(!bad && !exceptions);
   mips_shutdown();
   mem_map_shutdown();
#endif
   printf("jittest: %s\n", failures ? "FAIL" : "ok");
   return failures ? 1 : 0;
}
