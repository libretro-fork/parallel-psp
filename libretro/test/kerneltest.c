/* Kernel objects without the rest of the core: the threads, the clock and the interrupts are what
 * the test says they are. For cases that no test program for the PSP gets into. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Core/CoreTimingC.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/KernelWait.h"
#include "Core/HLE/sceKernelAlarm.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/sceKernelMemory.h"
#include "Core/HLE/sceKernelVTimer.h"

#define HANDLER_A 0x08900000
#define HANDLER_B 0x08900100

static int failures;

#define CHECK(what) \
	do { if (!(what)) { printf("kerneltest: line %d: %s\n", __LINE__, #what); failures++; } } while (0)

/* What the test looks at and decides. */

static MIPSState cpu;
static u32 pc;
static u64 now;
static SceUID thread;
static ThreadCallback thread_end;
static const intr_ops_t *handlers[PSP_NUMBER_INTERRUPTS];
static coretiming_callback_t events[4];
static int event_count;

MIPSState *currentMIPS = &cpu;
void mips_set_pc(u32 address) { pc = address; }
int CPU_HZ = 222000000;
u64 coretiming_ticks(void) { return now * 222; }
u64 coretiming_us(void) { return now; }
int coretiming_register(const char *name, coretiming_callback_t callback)
{
	(void)name;
	events[event_count] = callback;
	return event_count++;
}
void coretiming_restore(int event, const char *name, coretiming_callback_t callback) { (void)event; (void)name; (void)callback; }
void coretiming_schedule(s64 cycles, int event, u64 userdata) { (void)cycles; (void)event; (void)userdata; }
s64 coretiming_unschedule(int event, u64 userdata) { (void)event; (void)userdata; return 0; }

void __RegisterIntrHandler(PSPInterrupt intno, const intr_ops_t *ops) { handlers[intno] = ops; }
void __SetIntrHandlerCosts(PSPInterrupt intno, int entry, int exit) { (void)intno; (void)entry; (void)exit; }
int __TriggerInterrupt(int type, PSPInterrupt intno, int subintr) { (void)type; (void)intno; (void)subintr; return 1; }
bool __IsInInterrupt(void) { return false; }

SceUID __KernelGetCurThread(void) { return thread; }
u32 __KernelGetThreadPrio(SceUID id) { (void)id; return 32; }
bool __KernelThreadSortPriority(SceUID a, SceUID b) { (void)a; (void)b; return false; }
bool __KernelIsDispatchEnabled(void) { return true; }
bool __KernelCurThreadIsKernelMode(void) { return false; }
void __KernelListenThreadEnd(ThreadCallback callback) { thread_end = callback; }
void __KernelRegisterWaitTypeFuncs(WaitType type, WaitBeginCallbackFunc begin, WaitEndCallbackFunc end, WaitTimeoutFunc timeout) { (void)type; (void)begin; (void)end; (void)timeout; }
/* Nothing waits. */
SceUID __KernelGetWaitID(SceUID id, WaitType type, u32 *error) { (void)id; (void)type; *error = 0; return 0; }
u32 __KernelGetWaitValue(SceUID id, u32 *error) { (void)id; *error = 0; return 0; }
u32 __KernelGetWaitTimeoutPtr(SceUID id, u32 *error) { (void)id; *error = 0; return 0; }
u32 __KernelResumeThreadFromWait(SceUID id, u32 result) { (void)id; (void)result; return 0; }
void __KernelWaitCurThread(WaitType type, SceUID id, u32 value, u32 timeout, bool callbacks, const char *reason) { (void)type; (void)id; (void)value; (void)timeout; (void)callbacks; (void)reason; }
void __KernelWaitCurThreadWithTimeout(WaitType type, SceUID id, u32 value, u32 timeout, bool callbacks, const char *reason) { (void)type; (void)id; (void)value; (void)timeout; (void)callbacks; (void)reason; }
bool __KernelWaitTimesOutAtOnce(u32 timeout, int base, int step) { (void)timeout; (void)base; (void)step; return false; }
int __KernelWaitTimeoutEvent(void) { return -1; }
void __KernelRestoreOldWaitTimeoutEvent(int event, const char *name) { (void)event; (void)name; }
void __KernelReSchedule(const char *reason) { (void)reason; }

/* The rest of what they need. */

u8 *g_memBase;
u32 g_MemorySize = 0x02000000;
u32 g_UserPartitionSize;
u32 g_ppgeAtlasFakeSize;
retro_atomic_int_t g_videoMemoryPending;
bool ResolveVideoMemory(u32 address, u32 size) { (void)address; (void)size; return true; }
bool IsRAMAddress(u32 address) { return address >= 0x08000000 && address < 0x0A000000; }
u32 ReadOrException_U32(u32 address) { return ReadUnchecked_U32(address); }
void WriteOrException_U32(u32 data, u32 address) { WriteUnchecked_U32(data, address); }
u8 *GetPointerWriteRangeOrException(u32 address, u32 size) { (void)size; return GetPointerWriteUnchecked(address); }

static bool log_enabled;
bool *g_bLogEnabledSetting = &log_enabled;
retro_atomic_int_t g_log[LOG_NUMBER_OF_LOGS];
void GenericLog(int type, int level, const char *file, int line, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; }

void RegisterHLEModule(const char *name, int count, const HLEFunction *table) { (void)name; (void)count; (void)table; }
void hleLeave(void) {}
void hleEatCycles(int cycles) { (void)cycles; }
void hleCheckCurrentCallbacks(void) {}
bool hleIsKernelMode(void) { return false; }
void hle_reschedule(const char *reason) { (void)reason; }
u32 hle_delay_result(u32 result, const char *reason, int usec) { (void)reason; (void)usec; return result; }
u32 hle_log(int type, int level, const char *file, int line, u32 res, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; return res; }
u32 sceKernelDevkitVersion(void) { return 0; }

int state_section(PointerWrap *p, const char *title, int min_ver, int ver) { (void)p; (void)title; (void)min_ver; (void)ver; return 0; }
void state_section_end(PointerWrap *p, const char *title) { (void)p; (void)title; }
void state_do(PointerWrap *p, void *data, size_t size) { (void)p; (void)data; (void)size; }
int state_count(PointerWrap *p, int count, size_t size) { (void)p; (void)count; (void)size; return 0; }
void state_skip(PointerWrap *p, size_t size) { (void)p; (void)size; }
size_t state_remaining(const PointerWrap *p) { (void)p; return 0; }
void state_fail(PointerWrap *p) { (void)p; }
bool state_failed(const PointerWrap *p) { (void)p; return false; }
bool state_loading(const PointerWrap *p) { (void)p; return false; }

#define NO_TYPE(name) const kernel_type_t name = { 0, NULL, 0, NULL, NULL, NULL }
NO_TYPE(kernel_thread_type);
NO_TYPE(kernel_semaphore_type);
NO_TYPE(kernel_event_flag_type);
NO_TYPE(kernel_mbx_type);
NO_TYPE(kernel_msg_pipe_type);
NO_TYPE(kernel_callback_type);
NO_TYPE(kernel_thread_event_handler_type);
NO_TYPE(kernel_mutex_type);
NO_TYPE(kernel_lwmutex_type);
NO_TYPE(kernel_module_type);
NO_TYPE(kernel_file_type);
NO_TYPE(kernel_dir_listing_type);
NO_TYPE(kernel_heap_type);

/* An alarm that is cancelled between going off and its handler (interrupts were suspended) must not
 * keep the ones after it from ever running. */
static void test_cancelled_alarm(void)
{
	const intr_ops_t *ops;
	SceUID a;
	SceUID b;

	event_count = 0;
	__KernelAlarmInit();
	ops = handlers[PSP_SYSTIMER0_INTR];
	a   = sceKernelSetAlarm(1000, HANDLER_A, 1);
	b   = sceKernelSetAlarm(2000, HANDLER_B, 2);
	events[0](a, 0);
	events[0](b, 0);
	CHECK(sceKernelCancelAlarm(a) == 0);

	CHECK(!ops->run(0));
	CHECK(ops->run(0));
	CHECK(pc == HANDLER_B && cpu.r[MIPS_REG_A0] == 2);
	cpu.r[MIPS_REG_V0] = 0;
	ops->done(0);
	CHECK(!kernel_object_is(b, &kernel_alarm_type));
	/* One interrupt too many is no harm. */
	CHECK(!ops->run(0));
	ops->done(0);
}

/* A timer that its own handler deletes, with another that has gone off as well. */
static void test_deleted_vtimer(void)
{
	const intr_ops_t *ops;
	SceUID a;
	SceUID b;

	event_count = 0;
	__KernelVTimerInit();
	ops = handlers[PSP_SYSTIMER1_INTR];
	cpu.r[MIPS_REG_SP] = 0x09000000;
	a = sceKernelCreateVTimer("a", 0);
	b = sceKernelCreateVTimer("b", 0);
	sceKernelSetVTimerHandlerWide(a, 1000, HANDLER_A, 0);
	sceKernelSetVTimerHandlerWide(b, 1000, HANDLER_B, 0);
	events[0](a, 0);
	events[0](b, 0);

	CHECK(ops->run(0) && pc == HANDLER_A);
	CHECK(sceKernelDeleteVTimer(a) == 0);
	cpu.r[MIPS_REG_V0] = 0;
	ops->done(0);
	CHECK(ops->run(0) && pc == HANDLER_B);
	ops->done(0);
	CHECK(!ops->run(0));
	CHECK(cpu.r[MIPS_REG_SP] == 0x09000000);
	sceKernelDeleteVTimer(b);
}

/* A thread that ends gives back its block in every pool, not only in the first. */
static void test_tls_of_ended_thread(void)
{
	SceUID pools[3];
	int i;

	__KernelMemoryInit();
	thread = 100;
	for (i = 0; i < 3; i++)
	{
		pools[i] = sceKernelCreateTlspl("tls", USER_PARTITION_ID, 0, 16, 1, 0);
		CHECK(pools[i] > 0);
		CHECK(sceKernelGetTlsAddr(pools[i]) != 0);
	}
	thread_end(100);

	thread = 200;
	for (i = 0; i < 3; i++)
		CHECK(sceKernelGetTlsAddr(pools[i]) != 0);
	thread_end(200);
	for (i = 0; i < 3; i++)
		CHECK(sceKernelDeleteTlspl(pools[i]) == 0);
}

/* The blocks of a variable length pool: what is freed can be had again, in one piece. */
static void test_vpl(void)
{
	const u32 out = 0x09800000;
	u32 blocks[8];
	const SceUID vpl = sceKernelCreateVpl("vpl", USER_PARTITION_ID, 0, 0x420, 0);
	int i;

	for (i = 0; i < 8; i++)
	{
		CHECK(sceKernelTryAllocateVpl(vpl, 0x78, out) == 0);
		blocks[i] = ReadUnchecked_U32(out);
	}
	CHECK(sceKernelTryAllocateVpl(vpl, 0x78, out) != 0);
	for (i = 0; i < 8; i += 2)
		CHECK(sceKernelFreeVpl(vpl, blocks[i]) == 0);
	CHECK(sceKernelFreeVpl(vpl, blocks[0]) != 0);
	CHECK(sceKernelTryAllocateVpl(vpl, 0xF8, out) != 0);
	for (i = 1; i < 8; i += 2)
		CHECK(sceKernelFreeVpl(vpl, blocks[i]) == 0);
	CHECK(sceKernelTryAllocateVpl(vpl, 0x3F0, out) == 0);
	CHECK(sceKernelFreeVpl(vpl, ReadUnchecked_U32(out)) == 0);
	CHECK(sceKernelDeleteVpl(vpl) == 0);
}

int main(void)
{
	u8 *memory = (u8 *)calloc(1, g_MemorySize);

	if (!memory)
		return 1;
	g_memBase = memory - 0x08000000;

	test_tls_of_ended_thread();
	test_vpl();
	test_cancelled_alarm();
	test_deleted_vtimer();

	kernel_object_clear();
	__KernelMemoryShutdown();
	free(memory);
	if (failures == 0)
		printf("kerneltest: ok\n");
	return failures != 0;
}
