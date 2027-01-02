/* Kernel objects without the rest of the core: the threads, the clock and the interrupts are what
 * the test says they are. For cases that no test program for the PSP gets into. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rthreads/rthreads.h>

#include "Common/Data/Collections/Pool.h"
#include "Core/Core.h"
#include "Core/CoreTimingC.h"
#include "Core/ELF/ElfReader.h"
#include "Core/HLE/ErrorCodes.h"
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
#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/HLE/MediaEngineC.h"
#include "Core/HLE/scePower.h"
#include "Core/HLE/sceSas.h"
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
static coretiming_callback_t events[8];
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
int coretiming_restore(int event, const char *name, coretiming_callback_t callback) { (void)event; (void)name; (void)callback; return event; }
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
u32 __KernelResumeThreadFromWait64(SceUID id, u64 result) { (void)id; (void)result; return 0; }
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
static uintptr_t main_thread;
static int resolved, resolved_elsewhere;
bool ResolveVideoMemory(u32 address, u32 size)
{
	(void)address;
	(void)size;
	resolved++;
	resolved_elsewhere += sthread_get_current_thread_id() != main_thread;
	return true;
}
bool IsRAMAddress(u32 address) { return address >= 0x08000000 && address < 0x0A000000; }
u32 ReadOrException_U32(u32 address) { return ReadUnchecked_U32(address); }
void WriteOrException_U32(u32 data, u32 address) { WriteUnchecked_U32(data, address); }
u8 *GetPointerWriteRangeOrException(u32 address, u32 size) { return IsValidRange(address, size) ? GetPointerWriteUnchecked(address) : NULL; }
const u8 *GetPointerRangeOrException(u32 address, u32 size) { return IsValidRange(address, size) ? GetPointerUnchecked(address) : NULL; }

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

#define MIXER_HASH 0x46c74289U

/* What the Media Engine has for the sound mixer: frames of 1000 samples that count up. */
static int atrac_frames;
static int atrac_length;
void AtracSasResume(int id) { (void)id; }
int AtracSasBindContextAndGetID(u32 address) { (void)address; atrac_frames = 0; return 0; }
u32 AtracSasAddStreamData(int id, u32 address, u32 size) { (void)id; (void)address; (void)size; return 0; }
void AtracSasDecodeData(int id, u8 *out, int *samples, int *finish)
{
	int i;

	(void)id;
	*samples = atrac_frames < atrac_length ? 1000 : 0;
	for (i = 0; i < *samples; i++)
		((s16 *)out)[i] = (s16)(atrac_frames * 1000 + i);
	atrac_frames++;
	if (atrac_frames == atrac_length)
		*finish = 1;
}
int MEScheduleJob(int us) { return us; }
int PowerScaleFromDefaultClock(int us) { return us; }
static bool sas_threaded;
bool config_separate_sas_thread(void) { return sas_threaded; }
void SetCurrentThreadName(const char *name) { (void)name; }
const CompatFlags *psp_compat_flags(void) { static CompatFlags flags; return &flags; }

static u32 call_mixer(const char *name, u32 a, u32 b, u32 c, u32 d, u32 e)
{
	cpu.r[MIPS_REG_A0 + 3] = c;
	cpu.r[MIPS_REG_A0 + 4] = d;
	cpu.r[MIPS_REG_A0 + 5] = e;
	return call(name, 0x08800000, a, b);
}

static void test_mixer(void)
{
	const u32 end = 0x0A000000;
	const u32 out = 0x09000000;
	const s16 *mixed = (const s16 *)GetPointerUnchecked(out);
	u32 seed = 1, hash = 0;
	int i, v;

	__SasInit();
	Register_sceSasCore();
	/* What is on the GPU can only be taken from it here, so the other thread doesn't mix then. */
	main_thread = sthread_get_current_thread_id();
	retro_atomic_store_release_int(&g_videoMemoryPending, 1);
	resolved = 0;
	call_mixer("__sceSasCore", out, 0, 0, 0, 0);
	__SasWaitForMix();
	CHECK(resolved > 0 && !resolved_elsewhere);
	retro_atomic_store_release_int(&g_videoMemoryPending, 0);
	CHECK(call_mixer("__sceSasInit", 256, 32, 0, 44100, 0) == 0);

	/* The raw mode writes four channels, and none of it past the memory. */
	CHECK(call_mixer("__sceSasSetOutputmode", 1, 0, 0, 0, 0) == 0);
	call_mixer("__sceSasCore", end - 256 * 4, 0, 0, 0, 0);
	call_mixer("__sceSasCore", end - 256 * 8, 0, 0, 0, 0);
	CHECK(call_mixer("__sceSasSetOutputmode", 0, 0, 0, 0, 0) == 0);

	/* ATRAC3 goes on where it was, and is silent after its end. */
	atrac_length = 2;
	CHECK(call_mixer("__sceSasSetVoiceATRAC3", 3, out + 0x10000, 0, 0, 0) == 0);
	CHECK(call_mixer("__sceSasSetSimpleADSR", 3, 0x00FF, 0x1FC0, 0, 0) == 0);
	CHECK(call_mixer("__sceSasSetKeyOn", 3, 0, 0, 0, 0) == 0);
	call_mixer("__sceSasCore", out, 0, 0, 0, 0);
	__SasWaitForMix();
	call_mixer("__sceSasCore", out, 0, 0, 0, 0);
	__SasWaitForMix();
	/* 224 were in the first mix, after 32 that are always silent. */
	for (i = 1; i < 256; i++)
		CHECK(mixed[i * 2] >= mixed[i * 2 - 2] && mixed[i * 2] == mixed[i * 2 + 1]);
	for (i = 0; i < 8; i++)
		call_mixer("__sceSasCore", out, 0, 0, 0, 0);
	CHECK((call_mixer("__sceSasGetEndFlag", 0, 0, 0, 0, 0) >> 3) & 1);
	CHECK(call_mixer("__sceSasUnsetATRAC3", 3, 0, 0, 0, 0) == 0);

	/* All kinds of voices, as the mixer in C++ had them. */
	for (i = 0; i < 0x20000; i++)
	{
		seed = seed * 1664525u + 1013904223u;
		WriteUnchecked_U8((u8)(seed >> 16), out + 0x20000 + i);
	}
	for (i = 0; i < 0x10000; i += 16)
	{
		const u8 b = ReadUnchecked_U8(out + 0x20000 + i);

		WriteUnchecked_U8((u8)(((b >> 4) % 5) << 4 | (b & 0xF) % 13), out + 0x20000 + i);
		WriteUnchecked_U8((u8)(i % 0x700 == 0 ? 6 : i % 0x700 == 0x6F0 ? 3 : 0), out + 0x20001 + i);
	}
	call_mixer("__sceSasRevType", 5, 0, 0, 0, 0);
	call_mixer("__sceSasRevEVOL", 0x1000, 0x800, 0, 0, 0);
	call_mixer("__sceSasRevVON", 1, 1, 0, 0, 0);
	for (i = 0; i < 400; i++)
	{
		seed = seed * 1664525u + 1013904223u;
		v    = (seed >> 8) & 31;
		switch (i % 4)
		{
		case 0:
			if (v & 1)
				call_mixer("__sceSasSetVoice", v, out + 0x20000 + ((seed >> 13) & 0x7000), 0x700, v >> 1 & 1, 0);
			else
				call_mixer("__sceSasSetVoicePCM", v, out + 0x30000 + (seed >> 17), 100 + ((seed >> 5) & 0x3FF), v & 2 ? 50 : (u32)-1, 0);
			break;
		case 1:
			call_mixer("__sceSasSetPitch", v, (seed >> 11) & 0x3FFF, 0, 0, 0);
			call_mixer("__sceSasSetVolume", v, (seed >> 9) & 0xFFF, (seed >> 15) & 0xFFF, (seed >> 12) & 0xFFF, (seed >> 18) & 0xFFF);
			break;
		case 2:
			call_mixer("__sceSasSetSimpleADSR", v, (seed >> 7) & 0xFFFF, (seed >> 13) & 0xDFFF, 0, 0);
			break;
		case 3:
			call_mixer(seed & 0x10000000 ? "__sceSasSetKeyOff" : "__sceSasSetKeyOn", v, 0, 0, 0, 0);
			break;
		}
		if (i & 1)
			continue;
		call_mixer("__sceSasCore", out, 0, 0, 0, 0);
		__SasWaitForMix();
		for (v = 0; v < 512; v++)
			hash = hash * 31 + (u16)mixed[v];
	}
	CHECK(hash == MIXER_HASH);
	if (hash != MIXER_HASH)
		printf("mixer: %08x\n", hash);
	__SasShutdown();
}

#define W(offset, value) do { const u32 v = (value); memcpy(module_file + (offset), &v, 4); } while (0)
static u8 module_file[0x400];

/* Code at 0x100 of the file, data at 0x180 and relocations at 0x200. */
static void make_module(u32 rel_type, u32 rel_size)
{
	static const u32 segments[3][8] = {
		{ PT_LOAD, 0x100, 0x000, 0x110, 0x80, 0x080, 5, 0x100 },
		{ PT_LOAD, 0x180, 0x100, 0x000, 0x20, 0x100, 6, 0x100 },
		{ 0,       0x200, 0x000, 0x000, 0x00, 0x000, 0, 0 }
	};

	memset(module_file, 0, sizeof(module_file));
	memcpy(module_file, "\177ELF\1\1\1", 7);
	W(16, 0xFFA0);
	W(24, 0x40);
	W(28, 0x34);
	W(44, 3);
	memcpy(module_file + 0x34, segments, sizeof(segments));
	W(0x34 + 64, rel_type);
	W(0x34 + 64 + 16, rel_size);
	strcpy((char *)module_file + 0x114, "test");
	W(0x140, 0x3C020000);  /* lui   v0, 0x0000 */
	W(0x144, 0x2442FFF0);  /* addiu v0, v0, -16 */
	W(0x148, 0x0C000010);  /* jal   0x40 */
	W(0x180, 0x00000104);
	W(0x18A, 0x00000108);  /* not aligned */
}

static void test_modules(void)
{
	/* One table, of which the third names a segment that isn't loaded. */
	static const u32 rels[][2] = { { 0x40, 0x00100 | R_MIPS_HI16 }, { 0x44, 0x10000 | R_MIPS_LO16 }, { 0x40, 0x10200 | R_MIPS_32 },
		{ 0x48, R_MIPS_26 }, { 0x00, 0x00100 | R_MIPS_32 }, { 0x0A, 0x00100 | R_MIPS_32 } };
	elf_reader_t elf;
	u32 base;
	int i;

	block_alloc_init(&userMemory, 0x08800000, 0x01800000);
	/* What was there before. */
	memset(GetPointerWriteUnchecked(0x08800000), 0xAA, 0x1000);

	make_module(PT_PSPREL1, sizeof(rels));
	memcpy(module_file + 0x200, rels, sizeof(rels));
	module_file[0x200 + 4 + 1] = 0;    /* the lui is in segment 0 */
	module_file[0x200 + 12 + 2] = 0;
	CHECK(elf_load(&elf, module_file, sizeof(module_file), 0x08808000, false) == 0);
	base = 0x08808000;
	CHECK(elf.vaddr == base && elf.total_size == 0x200 && elf.entry == base + 0x40 && elf_segment_addr(&elf, 2) == 0);
	CHECK(ReadUnchecked_U32(base + 0x40) == 0x3C020880 && ReadUnchecked_U32(base + 0x44) == 0x24427FF0);
	CHECK(ReadUnchecked_U32(base + 0x48) == (0x0C000000 | ((base + 0x40) >> 2)));
	CHECK(ReadUnchecked_U32(base + 0x100) == base + 0x104);
	CHECK(ReadUnchecked_U16(base + 0x10A) == 0x8108 && ReadUnchecked_U16(base + 0x10C) == 0x0880);
	CHECK(ReadUnchecked_U32(base + 0x120) == 0 && ReadUnchecked_U32(base + 0x1FC) == 0);
	CHECK(block_free(&userMemory, base));

	/* All of the second segment is bss, at the end of the file. */
	make_module(0, 0);
	W(0x34 + 32 + 4, sizeof(module_file));
	W(0x34 + 32 + 16, 0);
	memset(GetPointerWriteUnchecked(0x08800000), 0xAA, 0x1000);
	CHECK(elf_load(&elf, module_file, sizeof(module_file), 0, false) == 0 && elf.vaddr == 0x08800000);
	CHECK(ReadUnchecked_U32(elf.vaddr + 0x100) == 0 && ReadUnchecked_U32(elf.vaddr + 0x1FC) == 0);
	CHECK(block_free(&userMemory, elf.vaddr));

	/* A packed one: 2 bits of flags, 3 of types, 1 for the segment. */
	make_module(PT_PSPREL2, 13 + 14);
	{
		static const u8 table[] = { 0, 0, 2, 3, 4, 0x00, 0x01, 0x11, 5, 2, 3, 4, 5 };
		/* flag, segment, type, distance */
		static const u16 commands[][4] = { { 1, 0, 1, 0x40 }, { 3, 0, 3, 0 }, { 2, 0, 4, 4 }, { 2, 0, 2, 4 }, { 1, 1, 1, 0x0A }, { 2, 0, 1, 0 } };
		u8 *to = module_file + 0x200;

		memcpy(to, table, sizeof(table));
		to += sizeof(table);
		for (i = 0; i < 6; i++)
		{
			/* Where the next ones start from has no type. */
			const u32 cmd = commands[i][0] | (commands[i][1] << 2) | (commands[i][0] == 1 ? commands[i][3] << 3 : (commands[i][2] << 3) | (commands[i][3] << 6));

			*to++ = (u8)cmd;
			*to++ = (u8)(cmd >> 8);
			if (commands[i][0] == 3)
			{
				*to++ = 0xF0;
				*to++ = 0xFF;
			}
		}
	}
	CHECK(elf_load(&elf, module_file, sizeof(module_file), 0x08808000, false) == 0);
	CHECK(ReadUnchecked_U32(base + 0x40) == 0x3C020880 && ReadUnchecked_U32(base + 0x44) == 0x24427FF0);
	CHECK(ReadUnchecked_U32(base + 0x48) == (0x0C000000 | ((base + 0x40) >> 2)));
	CHECK(ReadUnchecked_U16(base + 0x10A) == 0x8108 && ReadUnchecked_U16(base + 0x10C) == 0x0880);
	CHECK(block_free(&userMemory, base));

	/* Widths that no command has, and files that end anywhere. */
	module_file[0x202] = 200;
	CHECK(elf_load(&elf, module_file, sizeof(module_file), 0x08808000, false) == 0 && ReadUnchecked_U32(base + 0x40) == 0x3C020000);
	CHECK(block_free(&userMemory, base));
	for (i = 0; i < (int)sizeof(module_file); i++)
	{
		u8 *part        = (u8 *)malloc(i + 1);
		const int error = part ? (memcpy(part, module_file, i), elf_load(&elf, part, i, 0, false)) : 0;

		CHECK((error == 0) == (i >= 0x94));
		if (!error)
			block_free(&userMemory, elf.vaddr);
		free(part);
	}
	CHECK(block_total_free(&userMemory) == 0x01800000);
	block_alloc_shutdown(&userMemory);
}

/* What is freed is what the next of its size gets, zeroed. */
static void test_pool(void)
{
	static u8 *held[2000];
	static u32 sizes[2000];
	u32 state = 1;
	u8 *p, *q;
	int i, round;
	u32 k;

	p = (u8 *)pool_alloc(100);
	CHECK(p && ((uintptr_t)p & 7) == 0);
	memset(p, 0xFF, 100);
	q = (u8 *)pool_resize(p, 1000);
	CHECK(q && q[99] == 0xFF && q[200] == 0 && q[999] == 0);
	pool_free(q);
	pool_free(NULL);
	CHECK(pool_alloc((size_t)-8) == NULL);

	/* None lies over another, in any order. */
	for (round = 0; round < 40; round++)
	{
		for (i = 0; i < 2000; i++)
		{
			state = state * 1103515245 + 12345;
			if (held[i])
			{
				for (k = 0; k < sizes[i] && held[i][k] == (u8)i; k++)
					;
				CHECK(k == sizes[i]);
			}
			if (held[i] && (state >> 16 & 1))
			{
				pool_free(held[i]);
				held[i] = NULL;
			}
			else if (!held[i])
			{
				sizes[i] = (state >> 8) % (i % 100 ? 600 : 70000);
				held[i]  = (u8 *)pool_alloc(sizes[i]);
				for (k = 0; k < sizes[i] && !held[i][k]; k++)
					;
				CHECK(k == sizes[i]);
				memset(held[i], i, sizes[i]);
			}
		}
	}
	for (i = 0; i < 2000; i++)
		pool_free(held[i]);
	pool_release();
}

int main(void)
{
	u8 *memory = (u8 *)calloc(1, g_MemorySize);

	if (!memory)
		return 1;
	g_memBase = memory - 0x08000000;

	test_pool();
	test_tls_of_ended_thread();
	test_vpl();
	test_cancelled_alarm();
	test_deleted_vtimer();
	test_thread_queue();
	test_uid_pairs();
	test_calls();
	test_microphone();
	test_text_at_the_end();
	test_modules();
	test_mixer();
	sas_threaded = true;
	test_mixer();

	kernel_object_clear();
	__KernelMemoryShutdown();
	free(memory);
	if (failures == 0)
		printf("kerneltest: ok\n");
	return failures != 0;
}
