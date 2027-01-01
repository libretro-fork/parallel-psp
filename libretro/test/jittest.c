/* The jits against the interpreter */

#include <retro_posix_source.h>

#include "cpustub.h"
#if PPSSPP_ARCH(RISCV64) || PPSSPP_ARCH(LOONGARCH64)
/* Those that start with the IR */
#define IR_NATIVE
#endif
#if PPSSPP_ARCH(ARM64) || defined(IR_NATIVE)
/* It multiplies and adds with one rounding. */
#define FUSED_ADDS
#elif !PPSSPP_ARCH(ARM)
/* It adds four elements up in pairs, which rounds differently. */
#define OTHER_DOT_ORDER
#endif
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
#ifndef IR_NATIVE
void ir_jit_create(void) {}
#endif

/* With and without fast memory, and the same with only what all of these CPUs have */
#if PPSSPP_ARCH(ARM64)
#define MODES 2
#else
#define MODES 4
#endif

int main(void)
{
#if PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64) || PPSSPP_ARCH(ARM) || PPSSPP_ARCH(ARM64) || defined(IR_NATIVE)
   int i, mode, bad = 0;

   cpu_info_detect();
   g_MemorySize = RAM_NORMAL_SIZE;
   if (!mem_map_init(false) || !mem_map_active())
      return 1;
   random_data();
   for (mode = 0; mode < MODES; mode++)
   {
      static const char *const how[4] = { "", "without fast memory", "with less of the CPU", "with less of the CPU and without fast memory" };
      const CPUInfo saved             = cpu_info;

      g_Config.bFastMemory = !(mode & 1);
#if PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64)
      if (mode & 2)
      {
         cpu_info.bSSE3   = false;
         cpu_info.bSSSE3  = false;
         cpu_info.bSSE4_1 = false;
         cpu_info.bAVX    = false;
         cpu_info.bBMI2   = false;
      }
#elif PPSSPP_ARCH(ARM)
      if (mode & 2)
         cpu_info.bIDIVa = false;
#elif PPSSPP_ARCH(RISCV64)
      if (mode & 2)
      {
         cpu_info.RiscV_C   = false;
         cpu_info.RiscV_V   = false;
         cpu_info.RiscV_Zba = false;
         cpu_info.RiscV_Zbb = false;
         cpu_info.RiscV_Zbs = false;
         cpu_info.RiscV_Zfa = false;
      }
#elif PPSSPP_ARCH(LOONGARCH64)
      if (mode & 2)
         cpu_info.LOONGARCH_LSX = false;
#endif
      jit_create(CPU_CORE_JIT);
      CHECK(jit_exists());
      for (i = 0; i < 60000 && bad < 10; i++)
      {
         make_code(i);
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
