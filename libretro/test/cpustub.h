/* What the CPU needs of the rest of the core, for tests of it. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/LogC.h"
#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/Core.h"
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
   do { if (!(what)) { printf("%s: line %d: %s\n", __FILE__, __LINE__, #what); failures++; } } while (0)

/* The rest of the core. */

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
const ReplacementTableEntry *GetReplacementFunc(size_t index) { (void)index; return NULL; }
bool replaced_instruction(u32 address, u32 *op) { (void)address; *op = 0; return true; }
u32 gpio_mmio_read(u32 address) { return address; }
void gpio_mmio_write(u32 address, u32 value) { (void)address; (void)value; }
u32 syscon_mmio_read(u32 address) { return address; }
void syscon_mmio_write(u32 address, u32 value) { (void)address; (void)value; }

static u32 random_state = 1;
static u32 next_random(void)
{
   random_state ^= random_state << 13;
   random_state ^= random_state >> 17;
   random_state ^= random_state << 5;
   return random_state;
}
