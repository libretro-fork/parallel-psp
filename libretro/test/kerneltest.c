/* Kernel objects without the rest of the core: the threads, the clock and the interrupts are what
 * the test says they are. For cases that no test program for the PSP gets into. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Core/CoreC.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/HLECalls.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/KernelWait.h"
#include "Core/HLE/ThreadQueue.h"
#include "Core/HLE/UidList.h"
#include "Core/HLE/sceCcc.h"
#include "Core/HLE/sceKernelAlarm.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/sceKernelMemory.h"
#include "Core/HLE/sceKernelVTimer.h"
#include "Core/HLE/sceUsbMic.h"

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
u32 mips_pc(void) { return pc; }
retro_atomic_int_t coreState;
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
static s64 scheduled;
void coretiming_schedule(s64 cycles, int event, u64 userdata) { scheduled = cycles; (void)event; (void)userdata; }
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

static const HLEFunction *module;
static int module_size;
void RegisterHLEModule(const char *name, int count, const HLEFunction *table) { (void)name; module = table; module_size = count; }
/* A call of the module that was registered last, by its name. */
static u32 call(const char *name, u32 a, u32 b, u32 c)
{
	int i;

	cpu.r[MIPS_REG_A0] = a;
	cpu.r[MIPS_REG_A1] = b;
	cpu.r[MIPS_REG_A2] = c;
	for (i = 0; i < module_size && strcmp(module[i].name, name) != 0; i++)
		;
	CHECK(i < module_size);
	if (i < module_size)
		module[i].func();
	return cpu.r[MIPS_REG_V0];
}
void hleLeave(void) {}
void hleSkipDeadbeef(void) {}
void hle_calls_queued(void) {}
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

/* Against a list that is searched from the start: threads of few priorities, in many numbers. */
static void test_thread_queue(void)
{
	static thread_queue_t queue;
	static struct { u32 priority; SceUID id; } model[601];
	static const u32 priorities[4] = { 8, 32, 33, 127 };
	u32 random = 1;
	int count  = 0;
	int step;
	int i;

	CHECK(thread_queue_peek(&queue) == 0);
	CHECK(thread_queue_pop(&queue) == 0);
	for (step = 0; step < 20000; step++)
	{
		u32 priority;
		int best = -1;
		int at   = -1;

		random   = random * 1103515245 + 12345;
		priority = priorities[(random >> 16) & 3];
		for (i = 0; i < count; i++)
		{
			if (best < 0 || model[i].priority < model[best].priority)
				best = i;
			if (at < 0 && model[i].priority == priority)
				at = i;
		}
		CHECK(thread_queue_peek(&queue) == (best < 0 ? 0 : model[best].id));
		CHECK(thread_queue_is_empty(&queue, priority) == (at < 0));

		switch ((random >> 20) % (step < 10000 ? 5 : 7))
		{
		case 0:
		case 1:
		case 2:
			if (count == 600)
				break;
			i = ((random >> 24) & 1) ? 0 : count;
			memmove(&model[i + 1], &model[i], (count - i) * sizeof(model[0]));
			model[i].priority = priority;
			model[i].id       = step + 1;
			count++;
			if (i == 0)
				thread_queue_push_front(&queue, priority, step + 1);
			else
				thread_queue_push_back(&queue, priority, step + 1);
			break;
		case 3:
			if (at < 0)
				break;
			thread_queue_rotate(&queue, priority);
			model[count] = model[at];
			memmove(&model[at], &model[at + 1], (count - at) * sizeof(model[0]));
			break;
		case 4:
			if (at < 0)
				break;
			thread_queue_remove(&queue, priority, model[at].id);
			count--;
			memmove(&model[at], &model[at + 1], (count - at) * sizeof(model[0]));
			break;
		default:
			if (best < 0)
				break;
			if (model[best].priority >= priority)
				CHECK(thread_queue_pop_better(&queue, priority) == 0);
			CHECK(thread_queue_pop(&queue) == model[best].id);
			count--;
			memmove(&model[best], &model[best + 1], (count - best) * sizeof(model[0]));
			break;
		}
	}
	thread_queue_clear(&queue);
	CHECK(thread_queue_peek(&queue) == 0);
}

/* Pairs with the same key stay in the order they came, and removing one leaves the others. */
static void test_uid_pairs(void)
{
	uid_list_t list;
	int i;

	memset(&list, 0, sizeof(list));
	uid_pairs_add(&list, 5, 50);
	uid_pairs_add(&list, -16, 1);
	uid_pairs_add(&list, 5, 51);
	uid_pairs_add(&list, 4, 40);
	i = uid_pairs_find(&list, 5);
	CHECK(list.count == 8);
	CHECK(uid_pairs_is(&list, i, 5) && list.ids[i + 1] == 50);
	CHECK(uid_pairs_is(&list, i + 2, 5) && list.ids[i + 3] == 51);
	CHECK(!uid_pairs_is(&list, i + 4, 5));
	uid_pairs_remove_at(&list, i);
	i = uid_pairs_find(&list, 5);
	CHECK(uid_pairs_is(&list, i, 5) && list.ids[i + 1] == 51);
	CHECK(uid_pairs_is(&list, uid_pairs_find(&list, -16), -16));
	CHECK(!uid_pairs_is(&list, uid_pairs_find(&list, 6), 6));
	uid_list_free(&list);
}

/* Two calls that a system call makes, and after the last of them its action makes one more. */

#define CALL_1  0x08900200
#define CALL_2  0x08900300
#define CALL_3  0x08900400
#define CALLER  0x08900500
#define RETURNS 0x08900600

u32 HLEMipsCallReturnAddress(void) { return RETURNS; }

static void first_done(const u32 *data, mips_result_t *result)
{
	CHECK(data[0] == 11 && data[5] == 16);
	CHECK(result->v0 == 0x1000 && result->v1 == 0x2000);
	result->v1 = 0x3000;
}

static void second_done(const u32 *data, mips_result_t *result)
{
	const u32 arg = 33;

	CHECK(result->v1 == 0x3000);
	result->v0 = data[0] + cpu.r[MIPS_REG_V0];
	hleEnqueueCall(CALL_3, 1, &arg, MIPS_ACTION_NONE, NULL);
}

static void test_calls(void)
{
	static const mips_action_type_t first     = { first_done, NULL };
	static const mips_action_type_t second    = { second_done, NULL };
	static const u32 data_1[MIPS_ACTION_DATA] = { 11, 12, 13, 14, 15, 16 };
	static const u32 data_2[MIPS_ACTION_DATA] = { 20 };
	static const u32 args[2]                  = { 1, 2 };
	const u32 sp            = 0x09900000;
	const int first_action  = mips_action_register(&first);
	const int second_action = mips_action_register(&second);

	CHECK(first_action != second_action);
	pc                 = CALLER;
	cpu.r[MIPS_REG_SP] = sp;
	cpu.r[MIPS_REG_V0] = 0x1000;
	cpu.r[MIPS_REG_V1] = 0x2000;
	hleEnqueueCall(CALL_1, 2, args, first_action, data_1);
	hleEnqueueCall(CALL_2, 1, args + 1, second_action, data_2);
	hle_calls_flush();
	CHECK(pc == CALL_1 && cpu.r[MIPS_REG_A0] == 1 && cpu.r[MIPS_REG_A1] == 2 && cpu.r[MIPS_REG_RA] == RETURNS);
	CHECK(cpu.r[MIPS_REG_SP] < sp);

	HLEReturnFromMipsCall();
	CHECK(pc == CALL_2 && cpu.r[MIPS_REG_A0] == 2 && cpu.r[MIPS_REG_RA] == RETURNS);

	cpu.r[MIPS_REG_V0] = 7;
	HLEReturnFromMipsCall();
	hle_calls_flush();
	CHECK(pc == CALL_3 && cpu.r[MIPS_REG_A0] == 33);

	cpu.r[MIPS_REG_V0] = 8;
	HLEReturnFromMipsCall();
	CHECK(pc == CALLER && cpu.r[MIPS_REG_SP] == sp);
	CHECK(cpu.r[MIPS_REG_V0] == 27 && cpu.r[MIPS_REG_V1] == 0x3000);

	/* A game that wrote over it gets an error, and not a loop without end. */
	hleEnqueueCall(CALL_1, 2, args, second_action, data_2);
	hleEnqueueCall(CALL_2, 1, args, second_action, data_2);
	hle_calls_flush();
	WriteUnchecked_U32(0, cpu.r[MIPS_REG_SP] + ReadUnchecked_U32(cpu.r[MIPS_REG_SP]));
	HLEReturnFromMipsCall();
	CHECK(CORE_STATE() == CORE_RUNTIME_ERROR);

	hle_calls_shutdown();
	mips_action_clear();
}

/* A recording takes as long as its samples do, also a long one, and no rate at all is no crash. */
static void test_microphone(void)
{
	__UsbMicInit();
	CHECK(__MicInput(44096, 44100, 0x09000000, MIC_USB, true) == 44096);
	CHECK(scheduled == US_TO_CYCLES(999909));
	CHECK(__MicInput(64, 0, 0x09000000, MIC_CAMERA, true) == 128);
	CHECK(scheduled == 0);
	__UsbMicShutdown();
}

/* Text that runs into the end of the memory, on either side. */
static void test_text_at_the_end(void)
{
	const u32 end = 0x0A000000;
	const u32 dst = 0x09000000;

	__CccInit();
	Register_sceCcc();
	memset(GetPointerWriteUnchecked(end - 8), 'a', 8);
	CHECK(call("sceCccStrlenUTF8", end - 8, 0, 0) == 8);
	CHECK(call("sceCccStrlenSJIS", end - 8, 0, 0) == 8);
	CHECK(call("sceCccStrlenUTF16", end - 8, 0, 0) == 4);
	CHECK(call("sceCccUTF8toUTF16", dst, 64, end - 8) == 8);
	CHECK(ReadUnchecked_U16(dst + 14) == 'a' && ReadUnchecked_U16(dst + 16) == 0);
	CHECK(call("sceCccUTF16toUTF8", end - 4, 64, dst) == 3);
	CHECK(ReadUnchecked_U32(end - 4) == 0x00616161);

	/* The first half of a pair of bytes, or of a surrogate pair. */
	WriteUnchecked_U8(0x82, end - 1);
	CHECK(call("sceCccStrlenSJIS", end - 1, 0, 0) == 1);
	WriteUnchecked_U16(0xD83D, end - 2);
	CHECK(call("sceCccStrlenUTF16", end - 2, 0, 0) == 1);
	memset(GetPointerWriteUnchecked(end - 8), 0, 8);

	/* Nor is what comes after the 0 read, even where it looks like it belongs to it. */
	WriteUnchecked_U32(0x0000A700, dst);
	CHECK(call("sceCccUTF8toUTF16", dst + 16, 64, dst) == 0);
	CHECK(ReadUnchecked_U16(dst + 16) == 0);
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
	test_thread_queue();
	test_uid_pairs();
	test_calls();
	test_microphone();
	test_text_at_the_end();

	kernel_object_clear();
	__KernelMemoryShutdown();
	free(memory);
	if (failures == 0)
		printf("kerneltest: ok\n");
	return failures != 0;
}
