/* The interpreter, the CPU's part of save states of all ages, and the guest's memory. */

#include <retro_posix_source.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/LogC.h"
#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/CoreC.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/PSPThreadContext.h"
#include "Core/HLE/ReplaceTables.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HW/VideoMemory.h"
#include "Core/MIPS/Interpreter.h"
#include "Core/MIPS/JitCommon/JitC.h"
#include "Core/MIPS/MIPSCode.h"
#include "Core/MIPS/MIPSTables.h"
#include "Core/MIPS/MIPSVFPUUtils.h"
#include "Core/MemFault.h"
#include "Core/MemMapC.h"

#define STATE_BYTES (0x04C00000 + 0x00200000 + 65536)
#include "statestub.h"
bool state_writing(const PointerWrap *p) { (void)p; return !loading && !state_bad; }

#define RAM 0x08800000

static int failures;

#define CHECK(what) \
   do { if (!(what)) { printf("cputest: line %d: %s\n", __LINE__, #what); failures++; } } while (0)

/* The rest of the core. */

static bool log_enabled;
bool *g_bLogEnabledSetting = &log_enabled;
retro_atomic_int_t g_log[LOG_NUMBER_OF_LOGS];
void GenericLog(int type, int level, const char *file, int line, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; }
bool should_log_n_times(const char *identifier, int n) { (void)identifier; (void)n; return false; }
void IncrementDebugCounter(int counter) { (void)counter; }

retro_atomic_int_t coreState;
bool g_RemasterMode;
u32 g_ppgeAtlasFakeSize;
retro_atomic_int_t g_videoMemoryPending;
bool ResolveVideoMemory(u32 address, u32 size) { (void)address; (void)size; return true; }
bool ResolveAllVideoMemory(void) { return true; }
void ResetVideoMemory(void) {}
u32 video_memory_canonical(u32 address) { return address & 0x3FFFFFFF; }
void MemFault_Init(void) {}
void parallel_memcpy(void *dst, const void *src, size_t size) { memcpy(dst, src, size); }

static int exceptions;
void Core_MemoryException(u32 address, u32 size, u32 pc, int type, const char *info) { (void)address; (void)size; (void)pc; (void)type; (void)info; exceptions++; }
void Core_ExecException(u32 address, u32 pc, int type) { (void)address; (void)pc; (void)type; exceptions++; }
void Core_BreakException(u32 pc) { (void)pc; exceptions++; }
void Core_FPUException(u32 pc) { (void)pc; exceptions++; }
void Core_ReenterDispatcher(void) {}
void CallSyscallWithPC(u32 op, u32 pc) { (void)op; (void)pc; SET_CORE_STATE(CORE_POWERDOWN); }
static bool interrupts = true;
void __EnableInterrupts(void) { interrupts = true; }
void __DisableInterrupts(void) { interrupts = false; }
bool __InterruptsEnabled(void) { return interrupts; }
u64 coretiming_ticks(void) { return 1; }
void coretiming_advance(void) { mipsr4k.downcount = 1000; }
static CompatFlags compat;
const CompatFlags *psp_compat_flags(void) { return &compat; }
bool config_fpu_exception_traps(void) { return false; }
const ReplacementTableEntry *GetReplacementFunc(size_t index) { (void)index; return NULL; }
bool replaced_instruction(u32 address, u32 *op) { (void)address; *op = 0; return true; }
u32 gpio_mmio_read(u32 address) { return address; }
void gpio_mmio_write(u32 address, u32 value) { (void)address; (void)value; }
u32 syscon_mmio_read(u32 address) { return address; }
void syscon_mmio_write(u32 address, u32 value) { (void)address; (void)value; }

static bool have_jit;
static int jit_invalidated, jit_cleared, jit_created;
bool jit_exists(void) { return have_jit; }
void jit_create(int core) { have_jit = core != CPU_CORE_INTERPRETER; jit_created++; }
void jit_destroy(void) { have_jit = false; }
void jit_run(u64 ticks) { (void)ticks; }
void jit_invalidate(u32 address, u32 length) { (void)address; (void)length; jit_invalidated++; }
void jit_clear(void) { jit_cleared++; }
void jit_update_fcr31(void) {}
u32 jit_original_op(u32 op) { return op; }
void jit_do_state(PointerWrap *p)
{
   bool unused = true;

   state_do(p, &unused, 1);
}

static u32 random_state = 1;
static u32 next_random(void)
{
   random_state ^= random_state << 13;
   random_state ^= random_state >> 17;
   random_state ^= random_state << 5;
   return random_state;
}

static void start_state(bool load)
{
   if (load)
      state_size = state_at;
   state_at  = 0;
   loading   = load;
   state_bad = false;
}

/* The switch that runs most of the instructions against the tables, which the jits go by. */
static void test_tables(void)
{
   static MIPSState a, b;
   int i, bad = 0;

   for (i = 0; i < 2000000 && bad < 10; i++)
   {
      const u32 op = next_random();
      const bool known = mips_op_function(op) != NULL;
      int j, cycles;

      /* The core's own */
      if (MIPS_IS_EMUHACK(op))
         continue;
      if (mips_op_compile(op) < 0 && mips_op_flags(op) != BAD_INSTRUCTION)
         bad++;
      memset(&a, 0, sizeof(a));
      for (j = 0; j < 32; j++)
      {
         a.r[j] = j ? RAM + (next_random() & 0xFFF0) : 0;
         a.f[j] = (float)(int)next_random();
      }
      for (j = 0; j < 128; j++)
         a.v[j] = (float)(int)next_random() * 0.0001f;
      a.vfpuCtrl[VFPU_CTRL_SPREFIX] = a.vfpuCtrl[VFPU_CTRL_TPREFIX] = 0xe4;
      a.pc = RAM;
      b    = a;
      SET_CORE_STATE(CORE_RUNNING_CPU);
      cycles = ExecInstruction(&a, op);
      if ((cycles >= 0) != known || (known && cycles != mips_op_cycles(op)))
      {
         printf("cputest: %08x is %d cycles in the switch, %d in the tables\n", op, cycles, known ? mips_op_cycles(op) : -1);
         bad++;
      }
      if (!known)
         continue;
      mips_interpret(&b, op);
      /* The rows of a store go where the first one put them. */
      if (memcmp(&a, &b, sizeof(a)) && !(mips_op_flags(op) & (IN_MEM | OUT_MEM)))
      {
         printf("cputest: %08x is another instruction in the switch\n", op);
         bad++;
      }
   }
   CHECK(!bad);
}

static void test_fpu(void)
{
   MIPSState *mips = &mipsr4k;
   float up, down;

   mips_reset(CPU_CORE_INTERPRETER);
   /* sqrt.s f1, f1: of less than zero it's a positive NaN, also where it replaces what it was of. */
   mips->f[1] = -4.0f;
   ExecInstruction(mips, 0x46000844);
   CHECK(mips->fi[1] == 0x7FC00000);
   mips->f[1] = 4.0f;
   ExecInstruction(mips, 0x46000844);
   CHECK(mips->f[1] == 2.0f);

   /* vsgn.s S000, S001 with a lane that there isn't: 0, whatever is in the way */
   mips_reset(CPU_CORE_INTERPRETER);
   mips->v[voffset[1]]                = 5.0f;
   mips->vfpuCtrl[VFPU_CTRL_SPREFIX]  = 0xE5;
   ExecInstruction(mips, 0xD04A0100);
   CHECK(mips->v[voffset[0]] == 0.0f);
   ExecInstruction(mips, 0xD04A0100);
   CHECK(mips->v[voffset[0]] == 1.0f);
   /* vscmp.s: a NaN is more than minus infinity, the furthest apart there are. */
   mips->vi[voffset[1]] = 0x7FFFFFFF;
   mips->vi[voffset[2]] = 0xFF800000;
   ExecInstruction(mips, 0x6E820100);
   CHECK(mips->v[voffset[0]] == 1.0f);

   /* The host rounds as the guest does, while the guest's code runs. */
   mips->f[2] = 1.0f;
   mips->f[3] = 3.0f;
   mips->r[8] = 2;
   ExecInstruction(mips, 0x44C8F800);  /* ctc1 t0, fcr31 */
   ExecInstruction(mips, 0x46031103);  /* div.s f4, f2, f3 */
   up = mips->f[4];
   mips->r[8] = 3;
   ExecInstruction(mips, 0x44C8F800);
   ExecInstruction(mips, 0x46031103);
   down = mips->f[4];
   mips_rounding_restore();
   CHECK(up > down);
   ExecInstruction(mips, 0x46031103);
   CHECK(mips->f[4] == up);

   /* addiu v0, v0, 1; jr ra; addiu v0, v0, 1; syscall */
   WriteUnchecked_U32(0x24420001, RAM);
   WriteUnchecked_U32(MIPS_MAKE_JR_RA(), RAM + 4);
   WriteUnchecked_U32(0x24420001, RAM + 8);
   WriteUnchecked_U32(0x0000000C, RAM + 0x100);
   mips_reset(CPU_CORE_INTERPRETER);
   mips->pc                = RAM;
   mips->r[MIPS_REG_RA]    = RAM + 0x100;
   SET_CORE_STATE(CORE_RUNNING_CPU);
   exceptions = 0;
   mips_run_until(1000000);
   CHECK(mips->r[MIPS_REG_V0] == 2 && !exceptions && mips->pc == RAM + 0x104);
}

static void fill_registers(MIPSState *mips)
{
   int i;

   for (i = 0; i < 32; i++)
   {
      mips->r[i]  = 1000 + i;
      mips->fi[i] = 2000 + i;
   }
   for (i = 0; i < 128; i++)
      mips->vi[voffset[i]] = 3000 + i;
   for (i = 0; i < 16; i++)
      mips->vfpuCtrl[i] = 4000 + i;
   mips->pc          = 1;
   mips->nextPC      = 2;
   mips->downcount   = 3;
   mips->hi          = 4;
   mips->lo          = 5;
   mips->fpcond      = 6;
   mips->fcr31       = 7;
   mips->inDelaySlot = true;
   mips->llBit       = 8;
   mips->debugCount  = 9;
}

static void write_old_state(const MIPSState *mips, int ver)
{
   u32 i, unused = 0;
   bool prefix = true;

   start_state(false);
   state_section(NULL, "MIPSState", 1, ver);
   state_do(NULL, &prefix, 1);
   state_do(NULL, (void *)mips->r, sizeof(mips->r));
   state_do(NULL, (void *)mips->f, sizeof(mips->f));
   for (i = 0; i < 128; i++)
      state_do(NULL, (void *)&mips->v[ver <= 2 ? voffset[i] : i], 4);
   state_do(NULL, (void *)mips->vfpuCtrl, sizeof(mips->vfpuCtrl));
   state_do(NULL, (void *)&mips->pc, 4);
   state_do(NULL, (void *)&mips->nextPC, 4);
   state_do(NULL, (void *)&mips->downcount, 4);
   state_do(NULL, (void *)&mips->hi, 4);
   state_do(NULL, (void *)&mips->lo, 4);
   state_do(NULL, (void *)&mips->fpcond, 4);
   if (ver <= 1)
      state_do(NULL, &unused, 4);
   state_do(NULL, (void *)&mips->fcr31, 4);
   if (ver <= 3)
   {
      state_do(NULL, &unused, 4);
      state_do(NULL, &unused, 4);
   }
   state_do(NULL, (void *)&mips->inDelaySlot, sizeof(mips->inDelaySlot));
   state_do(NULL, (void *)&mips->llBit, 4);
   state_do(NULL, (void *)&mips->debugCount, 4);
}

/* The version is after the title. */
static int state_version(void)
{
   int ver;

   memcpy(&ver, state + 16, sizeof(ver));
   return ver;
}

static void test_cpu_states(void)
{
   static MIPSState want;
   int ver, i;

   for (i = 0; i < 128; i++)
      CHECK(fromvoffset[voffset[i]] == i && voffset[i] == ((i >> 2) & 7) * 16 + (i & 3) * 4 + (i >> 5));
   mips_reset(CPU_CORE_INTERPRETER);
   fill_registers(&mipsr4k);
   want = mipsr4k;
   for (ver = 1; ver <= 4; ver++)
   {
      write_old_state(&want, ver);
      if (ver == 4)
      {
         const size_t size = state_at;
         u8 *old           = (u8 *)malloc(size);

         /* What is written now has to be the same. */
         memcpy(old, state, size);
         start_state(false);
         mipsr4k = want;
         mips_do_state(NULL);
         CHECK(state_version() == 4 && state_at == size && !memcmp(old, state, size));
         free(old);
      }
      start_state(true);
      memset(&mipsr4k, 0x55, sizeof(mipsr4k));
      /* The stub gives the version that is in the state. */
      mips_do_state(NULL);
      CHECK(!state_bad && state_at == state_size);
      CHECK(!memcmp(mipsr4k.r, want.r, sizeof(want.r)) && !memcmp(mipsr4k.f, want.f, sizeof(want.f)));
      CHECK(!memcmp(mipsr4k.v, want.v, sizeof(want.v)) && !memcmp(mipsr4k.vfpuCtrl, want.vfpuCtrl, sizeof(want.vfpuCtrl)));
      CHECK(mipsr4k.pc == 1 && mipsr4k.nextPC == 2 && mipsr4k.downcount == 3 && mipsr4k.hi == 4 && mipsr4k.lo == 5);
      CHECK(mipsr4k.fpcond == 6 && mipsr4k.fcr31 == 7 && mipsr4k.inDelaySlot && mipsr4k.llBit == 8 && mipsr4k.debugCount == 9);
   }

   /* The jit goes with a load, or stays where it is kept. */
   mips_reset(CPU_CORE_JIT);
   start_state(false);
   mips_do_state(NULL);
   start_state(true);
   jit_created = 0;
   mips_do_state(NULL);
   CHECK(jit_created == 1);
   mips_keep_jit_on_load(true);
   start_state(true);
   state_size = sizeof(state);
   mips_do_state(NULL);
   mips_keep_jit_on_load(false);
   CHECK(jit_created == 1 && have_jit);

   /* More changes of code than there is a place for */
   jit_invalidated = 0;
   for (i = 0; i < 3; i++)
      mips_invalidate_icache(RAM + i * 64, 64);
   CHECK(!jit_invalidated);
   mips_run_until(1);
   CHECK(jit_invalidated == 3 && !jit_cleared);
   for (i = 0; i < 3000; i++)
      mips_invalidate_icache(RAM + i * 64, 64);
   mips_run_until(1);
   CHECK(jit_invalidated == 3 && jit_cleared == 1);
   mips_run_until(1);
   CHECK(jit_cleared == 1);
   mips_reset(CPU_CORE_INTERPRETER);
}

/* Where the memory's version, model and size are, after the titles */
#define AT_VERSION 16
#define AT_MODEL   20
#define AT_SIZE    24

static void set_word(size_t at, u32 value)
{
   memcpy(state + at, &value, sizeof(value));
}

static void test_memory(void)
{
   static const u32 sizes[3] = { RAM_NORMAL_SIZE, RAM_DOUBLE_SIZE, 0x04C00000 };
   int i;

   for (i = 0; i < 3; i++)
   {
      u32 guest = 0;

      if (mem_map_active())
         mem_map_shutdown();
      g_MemorySize = sizes[i];
      CHECK(mem_map_init(i == 1) && mem_map_active());
      if (!mem_map_active())
         return;
      WriteUnchecked_U32(0x12345678, 0x08000000 + sizes[i] - 4);
      CHECK(ReadUnchecked_U32(0x48000000 + sizes[i] - 4) == 0x12345678);
#ifndef MASKED_PSP_MEMORY
      CHECK(ReadUnchecked_U32(0x88000000 + sizes[i] - 4) == 0x12345678);
#endif
      WriteUnchecked_U32(0x9ABCDEF0, 0x04000010);
      CHECK(ReadUnchecked_U32(0x44600010) == 0x9ABCDEF0);
      WriteUnchecked_U32(0x13579BDF, 0x00010020);
      CHECK(ReadUnchecked_U32(0x40010020) == 0x13579BDF);
      CHECK(VideoGuestAddress((uintptr_t)GetPointerWriteUnchecked(0x48000000 + sizes[i] - 4), &guest) && guest == 0x08000000 + sizes[i] - 4);
      CHECK(!VideoGuestAddress((uintptr_t)&guest, &guest));
      CHECK(ProtectVideoPages(0x08800000, 0x1000, true) && ProtectVideoPages(0x08800000, 0x1000, false));
      CHECK(!ProtectVideoPages(0x08000000 + sizes[i], 0x1000, true));

      start_state(false);
      mem_map_do_state(NULL);
      CHECK(!state_bad);
      memset(GetPointerWriteUnchecked(0x08000000), 0x55, sizes[i]);
      WriteUnchecked_U32(0, 0x04000010);
      /* With another amount before */
      mem_map_shutdown();
      g_MemorySize = sizes[(i + 1) % 3];
      CHECK(mem_map_init(false));
      start_state(true);
      mem_map_do_state(NULL);
      CHECK(!state_bad && state_at == state_size && g_MemorySize == sizes[i]);
      CHECK(ReadUnchecked_U32(0x08000000 + sizes[i] - 4) == 0x12345678 && ReadUnchecked_U32(0x04000010) == 0x9ABCDEF0);
      CHECK(ReadUnchecked_U32(0x00010020) == 0x13579BDF);

      /* An amount that can't be: nothing changes. */
      set_word(AT_SIZE, 0x7FFFFFFF);
      start_state(true);
      state_size = sizeof(state);
      mem_map_do_state(NULL);
      CHECK(state_bad && mem_map_active() && g_MemorySize == sizes[i]);
      /* Cut short */
      set_word(AT_SIZE, sizes[i]);
      start_state(true);
      state_size = 1000;
      mem_map_do_state(NULL);
      CHECK(state_bad && mem_map_active());
   }

   /* In version 2 it follows from the model, and there is no size. */
   mem_map_shutdown();
   g_MemorySize = RAM_DOUBLE_SIZE;
   CHECK(mem_map_init(false));
   WriteUnchecked_U32(0x11223344, 0x0BFFFFFC);
   start_state(false);
   mem_map_do_state(NULL);
   memmove(state + AT_SIZE, state + AT_SIZE + 4, state_at - AT_SIZE - 4);
   state_at -= 4;
   set_word(AT_VERSION, 2);
   set_word(AT_MODEL, PSP_MODEL_SLIM);
   mem_map_shutdown();
   g_MemorySize = RAM_NORMAL_SIZE;
   CHECK(mem_map_init(false));
   start_state(true);
   mem_map_do_state(NULL);
   CHECK(!state_bad && g_MemorySize == RAM_DOUBLE_SIZE && g_PSPModel == PSP_MODEL_SLIM);
   CHECK(ReadUnchecked_U32(0x0BFFFFFC) == 0x11223344);

   CHECK(mips_instruction_at(0x0BFFFFFC, true) == 0x11223344);
   CHECK(mips_instruction_at(0x0C000000, true) == 0 && mips_instruction_at(0x08800001, true) == 0);
}

int main(void)
{
   test_memory();
   if (!mem_map_active())
      return 1;
   test_tables();
   test_fpu();
   test_cpu_states();
   mips_shutdown();
   mem_map_shutdown();
   printf("cputest: %s\n", failures ? "FAIL" : "ok");
   return failures ? 1 : 0;
}
