/* sceIo on real files, with threads and a clock that are what the test says they are: for what no
 * PSP program gets into. In the directory given, which is emptied. */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/LogC.h"
#include "Common/File/HostFile.h"
#include "Common/Thread/Parking.h"
#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/Core.h"
#include "Core/CoreTimingC.h"
#include "Core/FileSystems/DirectoryFileSystem.h"
#include "Core/FileSystems/DiscReads.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/HLEHelperThread.h"
#include "Core/HLE/KernelObject.h"
#include "Core/HLE/KernelWait.h"
#include "Core/HLE/sceIo.h"
#include "Core/HLE/sceMd5.h"
#include "Core/HLE/sceParseHttp.h"
#include "Core/HLE/sceParseUri.h"
#include "Core/HLE/sceReg.h"
#include "Core/HW/MemoryStick.h"
#include "ext/libkirk/amctrl.h"

#include "statestub.h"

#define RAM  0x08000000u
#define TEXT 0x08900000u  /* where paths are put */
#define DATA 0x08910000u
#define OUT  0x08920000u

static int failures;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL: iotest: line %d: %s\n", __LINE__, #cond); failures++; } } while (0)

/* The log: the last line that a program wrote. */
static char logged[8192];
void GenericLog(int type, int level, const char *file, int line, const char *fmt, ...)
{
	va_list args;

	(void)level; (void)file; (void)line;
	if (type != LOG_Printf)
		return;
	va_start(args, fmt);
	vsnprintf(logged, sizeof(logged), fmt, args);
	va_end(args);
}
void SetCurrentThreadName(const char *name) { (void)name; }
void notify_disc_read_error(const char *path) { (void)path; }

static CompatFlags compat;
const CompatFlags *psp_compat_flags(void) { return &compat; }
void psp_disc_id(char *out, size_t size) { strncpy(out, "ULUS12345", size); }
static int timing;
int config_io_timing(void) { return timing; }
bool config_memstick_inserted(void) { return true; }

static MemStickState stick        = PSP_MEMORYSTICK_STATE_INSERTED;
static MemStickFatState stick_fat = PSP_FAT_MEMORYSTICK_STATE_ASSIGNED;
void MemoryStick_NotifyWrite(void) {}
void MemoryStick_Init(void) {}
void MemoryStick_Shutdown(void) {}
MemStickState MemoryStick_State(void) { return stick; }
MemStickFatState MemoryStick_FatState(void) { return stick_fat; }
void MemoryStick_SetState(MemStickState s) { stick = s; }
void MemoryStick_SetFatState(MemStickFatState s) { stick_fat = s; }


/* The guest. */
static MIPSState cpu;
MIPSState *currentMIPS = &cpu;
u8 *g_memBase;
u32 g_MemorySize = 0x02000000;
u32 g_UserPartitionSize;
u32 g_ppgeAtlasFakeSize;
retro_atomic_int_t g_videoMemoryPending;
/* The last that was asked for, as if it were on the GPU */
static u32 video_address, video_size;
bool ResolveVideoMemory(u32 address, u32 size)
{
	if (size > video_size)
	{
		video_address = address;
		video_size    = size;
	}
	return true;
}
const u8 *GetPointerOrException(u32 address) { return IsValidAddress(address) ? GetPointerUnchecked(address) : NULL; }
void WriteOrException_U32(u32 data, u32 address) { WriteUnchecked_U32(data, address); }
void Core_MemoryException(u32 address, u32 size, u32 pc, int type, const char *info) { (void)address; (void)size; (void)pc; (void)type; (void)info; }
void mips_set_pc(u32 pc) { (void)pc; }
u32 mips_pc(void) { return 0; }
static u32 invalidated;
void mips_invalidate_icache(u32 address, u32 length) { (void)length; invalidated = address; }
void mips_invalidate_icache_now(u32 address, u32 length) { (void)length; invalidated = address; }

/* The clock: what is scheduled runs when run_events() is called. */
int CPU_HZ = 222000000;
static u64 now;
static coretiming_callback_t callbacks[4];
static int callback_count;
static struct { u64 at; u64 userdata; int event; } events[16];
static int event_count;
u64 coretiming_ticks(void) { return now; }
int coretiming_register(const char *name, coretiming_callback_t callback) { (void)name; callbacks[callback_count] = callback; return callback_count++; }
int coretiming_restore(int event, const char *name, coretiming_callback_t callback) { (void)name; callbacks[event] = callback; return event; }
void coretiming_schedule(s64 cycles, int event, u64 userdata)
{
	events[event_count].at       = now + cycles;
	events[event_count].userdata = userdata;
	events[event_count++].event  = event;
}
s64 coretiming_unschedule(int event, u64 userdata)
{
	int i, kept = 0;

	for (i = 0; i < event_count; i++)
		if (events[i].event != event || events[i].userdata != userdata)
			events[kept++] = events[i];
	event_count = kept;
	return 0;
}
static void run_events(void)
{
	while (event_count)
	{
		int i, first = 0;
		const u64 at = now;

		for (i = 1; i < event_count; i++)
			if (events[i].at < events[first].at)
				first = i;
		now = events[first].at > at ? events[first].at : at;
		i   = first;
		{
			const u64 userdata = events[i].userdata;
			const int event    = events[i].event;

			memmove(&events[i], &events[i + 1], (--event_count - i) * sizeof(events[0]));
			callbacks[event](userdata, 0);
		}
	}
}

/* One thread, and what it waits for. */
static WaitType wait_type;
static SceUID wait_id;
static u32 wait_value;
static s64 woken_with;
static bool dispatch = true;
SceUID __KernelGetCurThread(void) { return 77; }
u32 __KernelGetThreadPrio(SceUID id) { (void)id; return 32; }
bool __KernelThreadSortPriority(SceUID a, SceUID b) { (void)a; (void)b; return false; }
int KernelCurThreadPriority(void) { return 32; }
bool __KernelIsDispatchEnabled(void) { return dispatch; }
bool __IsInInterrupt(void) { return false; }
void __KernelListenThreadEnd(ThreadCallback callback) { (void)callback; }
void __KernelRegisterWaitTypeFuncs(WaitType type, WaitBeginCallbackFunc begin, WaitEndCallbackFunc end, WaitTimeoutFunc timeout) { (void)type; (void)begin; (void)end; (void)timeout; }
SceUID __KernelGetWaitID(SceUID id, WaitType type, u32 *error) { (void)id; *error = 0; return type == wait_type ? wait_id : 0; }
u32 __KernelGetWaitValue(SceUID id, u32 *error) { (void)id; *error = 0; return wait_value; }
u32 __KernelGetWaitTimeoutPtr(SceUID id, u32 *error) { (void)id; *error = 0; return 0; }
u32 __KernelResumeThreadFromWait(SceUID id, u32 result) { (void)id; wait_type = WAITTYPE_NONE; woken_with = (s32)result; return 0; }
u32 __KernelResumeThreadFromWait64(SceUID id, u64 result) { (void)id; wait_type = WAITTYPE_NONE; woken_with = result; return 0; }
void __KernelWaitCurThread(WaitType type, SceUID id, u32 value, u32 timeout, bool cb, const char *reason)
{
	(void)timeout; (void)cb; (void)reason;
	wait_type  = type;
	wait_id    = id;
	wait_value = value;
}
int __KernelWaitTimeoutEvent(void) { return -1; }
void __KernelReSchedule(const char *reason) { (void)reason; }
void __KernelNotifyCallback(SceUID id, int arg) { (void)id; (void)arg; }
u32 sceKernelResumeDispatchThread(u32 enabled) { dispatch = enabled != 0; return 0; }
static int sdk;
int sceKernelGetCompiledSdkVersion(void) { return sdk; }

/* The threads of async operations. */
bool helper_thread_create_call(helper_thread_t *t, const char *name, const char *module, const char *func, u32 prio, int stack)
{
	(void)name; (void)module; (void)func; (void)prio; (void)stack;
	t->id    = 1;
	t->entry = 1;
	return true;
}
void helper_thread_destroy(helper_thread_t *t) { t->entry = 0; }
void helper_thread_forget(helper_thread_t *t) { t->entry = 0; }
void helper_thread_do_state(PointerWrap *p, helper_thread_t *t) { STATE_DO(p, *t); }
void helper_thread_start(const helper_thread_t *t, u32 a0, u32 a1) { (void)t; (void)a0; (void)a1; }
void helper_thread_terminate(const helper_thread_t *t) { (void)t; }
bool helper_thread_is_running(const helper_thread_t *t) { return t->entry != 0; }
void helper_thread_set_priority(const helper_thread_t *t, u32 prio) { (void)t; (void)prio; }
void helper_thread_resume(const helper_thread_t *t, WaitType type, SceUID object, int result) { (void)t; (void)type; (void)object; (void)result; }

static const HLEFunction *module;
static int module_size;
void RegisterHLEModule(const char *name, int count, const HLEFunction *table) { (void)name; module = table; module_size = count; }
void hle_push_call(const char *m, const char *func) { (void)m; (void)func; }
void hleLeave(void) {}
void hleSkipDeadbeef(void) {}
void hleEatCycles(int cycles) { (void)cycles; }
void hleCheckCurrentCallbacks(void) {}
void hle_reschedule(const char *reason) { (void)reason; }
u32 hle_delay_result(u32 result, const char *reason, int usec) { (void)reason; (void)usec; return result; }
u32 hle_log(int type, int level, const char *file, int line, u32 res, const char *fmt, ...) { (void)type; (void)level; (void)file; (void)line; (void)fmt; return res; }

#define NO_TYPE(name) const kernel_type_t name = { -1, NULL, 0, NULL, NULL, NULL }
NO_TYPE(kernel_thread_type);
NO_TYPE(kernel_semaphore_type);
NO_TYPE(kernel_event_flag_type);
NO_TYPE(kernel_mbx_type);
NO_TYPE(kernel_vpl_type);
NO_TYPE(kernel_fpl_type);
NO_TYPE(kernel_msg_pipe_type);
NO_TYPE(kernel_callback_type);
NO_TYPE(kernel_thread_event_handler_type);
NO_TYPE(kernel_alarm_type);
NO_TYPE(kernel_vtimer_type);
NO_TYPE(kernel_mutex_type);
NO_TYPE(kernel_lwmutex_type);
NO_TYPE(kernel_tlspl_type);
NO_TYPE(kernel_module_type);
NO_TYPE(kernel_memory_type);
NO_TYPE(kernel_pmb_type);
NO_TYPE(kernel_heap_type);

static int call(const char *name, u32 a, u32 b, u32 c, u32 d, u32 e, u32 f)
{
	int i;

	cpu.r[MIPS_REG_A0] = a;
	cpu.r[MIPS_REG_A1] = b;
	cpu.r[MIPS_REG_A2] = c;
	cpu.r[MIPS_REG_A3] = d;
	cpu.r[MIPS_REG_A4] = e;
	cpu.r[MIPS_REG_A5] = f;
	for (i = 0; i < module_size && strcmp(module[i].name, name); i++)
		;
	CHECK(i < module_size);
	if (i < module_size)
		module[i].func();
	return cpu.r[MIPS_REG_V0];
}
#define CALL1(name, a)       call(name, a, 0, 0, 0, 0, 0)
#define CALL2(name, a, b)    call(name, a, b, 0, 0, 0, 0)
#define CALL3(name, a, b, c) call(name, a, b, c, 0, 0, 0)

static u32 path(const char *text)
{
	strcpy((char *)GetPointerWriteUnchecked(TEXT), text);
	return TEXT;
}
#define OPEN(text, flags) CALL3("sceIoOpen", path(text), flags, 0777)
#define RD    1
#define WR    2
#define CREAT 0x200
#define NPDRM 0x40000000

/* A read or write that the thread waits for. */
static int finish(int result)
{
	CHECK(result == 0 && wait_type == WAITTYPE_IO);
	run_events();
	CHECK(wait_type == WAITTYPE_NONE);
	return (int)woken_with;
}
#define READ(fd, to, size)    finish(CALL3("sceIoRead", fd, to, size))
#define WRITE(fd, from, size) finish(CALL3("sceIoWrite", fd, from, size))

static bool save(void)
{
	loading   = false;
	state_bad = false;
	state_at  = 0;
	pspfs_do_state(NULL);
	__IoDoState(NULL);
	kernel_object_do_state(NULL);
	state_size = state_at;
	return !state_bad;
}

static bool load(void)
{
	loading   = true;
	state_bad = false;
	state_at  = 0;
	kernel_object_clear();
	pspfs_do_state(NULL);
	__IoDoState(NULL);
	if (!state_bad)
		kernel_object_do_state(NULL);
	return !state_bad && state_at == state_size;
}

static void test_files(void)
{
	int fd;
	int i;

	for (i = 0; i < 3000; i++)
		WriteUnchecked_U8((u8)(i * 7), DATA + i);
	fd = OPEN("ms0:/a.bin", RD | WR | CREAT);
	CHECK(fd == 3 && WRITE(fd, DATA, 3000) == 3000);
	CHECK(CALL3("sceIoLseek32", fd, 1000, 0) == 1000);
	invalidated = 0;
	CHECK(READ(fd, OUT, 5000) == 2000 && invalidated == OUT);
	CHECK(!memcmp(GetPointerUnchecked(OUT), GetPointerUnchecked(DATA + 1000), 2000));
	CHECK(CALL3("sceIoLseek32", fd, -1, 0) == -1);
	CHECK(CALL3("sceIoRead", fd, 0, 4) == -1 && CALL3("sceIoRead", fd, 0, 0) == 0);

	/* What doesn't fit into memory is left out. */
	CALL3("sceIoLseek32", fd, 0, 0);
	CHECK(READ(fd, RAM + g_MemorySize - 16, 100) == 16);

	/* An operation is the only one on its file until the game was told. */
	CALL3("sceIoLseek32", fd, 0, 0);
	CHECK(CALL3("sceIoRead", fd, OUT, 10) == 0);
	CHECK(CALL1("sceIoClose", fd) == (int)SCE_KERNEL_ERROR_ASYNC_BUSY);
	CHECK(CALL3("sceIoRead", fd, OUT + 100, 10) == 10);
	run_events();
	CHECK(woken_with == 10);

	/* Async: the operation's thread runs, then the result comes. */
	CHECK(CALL3("sceIoLseek32Async", fd, 5, 0) == 0 && CALL3("sceIoReadAsync", fd, OUT, 5) == (int)SCE_KERNEL_ERROR_ASYNC_BUSY);
	CALL1("__IoAsyncFinish", fd);
	CHECK(CALL2("sceIoPollAsync", fd, OUT) == 1);
	run_events();
	CHECK(CALL2("sceIoPollAsync", fd, OUT) == 0 && ReadUnchecked_U64(OUT) == 5);
	CHECK(CALL2("sceIoPollAsync", fd, OUT) == (int)SCE_KERNEL_ERROR_NOASYNC);
	CHECK(CALL3("sceIoReadAsync", fd, DATA + 4000, 6) == 0);
	CALL1("__IoAsyncFinish", fd);
	CHECK(CALL2("sceIoWaitAsync", fd, OUT + 8) == 0 && wait_type == WAITTYPE_ASYNCIO);
	run_events();
	CHECK(wait_type == WAITTYPE_NONE && ReadUnchecked_U64(OUT + 8) == 6 && ReadUnchecked_U8(DATA + 4000) == 35);
	CHECK(CALL1("sceIoCloseAsync", fd) == 0);
	CALL1("__IoAsyncFinish", fd);
	run_events();
	CHECK(CALL2("sceIoWaitAsync", fd, OUT) == 0 && CALL2("sceIoWaitAsync", fd, OUT) == (int)SCE_KERNEL_ERROR_BADF);

	/* One that isn't there still gets an fd. */
	CHECK(CALL3("sceIoOpenAsync", path("ms0:/none"), RD, 0) == 3);
	CALL1("__IoAsyncFinish", 3);
	run_events();
	CHECK(CALL2("sceIoWaitAsync", 3, OUT) == 0 && ReadUnchecked_U64(OUT) == (u64)(s64)(s32)SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND);
	CHECK(kernel_object_count() == 0);

	/* All of them, and one more. */
	for (i = 3; i < 64; i++)
		CHECK(OPEN("ms0:/a.bin", RD) == i);
	CHECK(OPEN("ms0:/a.bin", RD) == (int)SCE_KERNEL_ERROR_MFILE);
	CHECK(CALL3("sceIoGetFdList", OUT, 64, DATA) == 64 && ReadUnchecked_U32(OUT + 63 * 4) == 63);
	/* Each with a read that isn't done, and all of that in a state. */
	event_count = 0;
	for (i = 3; i < 19; i++)
		CHECK(CALL3("sceIoRead", i, OUT + i * 4, 4) == 0);
	CHECK(save());
	run_events();
	CHECK(load());
	for (i = 3; i < 64; i++)
		CHECK((CALL1("sceIoClose", i) == 0) == (i >= 19));
	for (i = 3; i < 19; i++)
	{
		coretiming_schedule(0, 1, ((u64)77 << 32) | i);
		run_events();
		CHECK(CALL1("sceIoClose", i) == 0);
	}
	CHECK(kernel_object_count() == 0);

	/* How long it takes. */
	timing = IOTIMING_REALISTIC;
	fd     = OPEN("ms0:/a.bin", RD);
	CHECK(READ(fd, OUT, 3000) == 3000);
	CALL1("sceIoClose", fd);
	timing = IOTIMING_FAST;
}

/* All of what is read or written is taken from the GPU first, not only its first byte: the host and the
 * threads that decompress can't do that. */
static void test_video_memory(void)
{
	int fd;

	memset(GetPointerWriteUnchecked(DATA), 7, 20000);
	retro_atomic_store_release_int(&g_videoMemoryPending, 1);
	fd = OPEN("ms0:/video.bin", WR | CREAT);
	video_size = 0;
	CHECK(WRITE(fd, DATA, 20000) == 20000);
	CHECK(video_address == DATA && video_size == 20000);
	CALL1("sceIoClose", fd);
	fd = OPEN("ms0:/video.bin", RD);
	video_size = 0;
	CHECK(READ(fd, OUT, 20000) == 20000);
	CHECK(video_address == OUT && video_size == 20000);
	CALL1("sceIoClose", fd);
	retro_atomic_store_release_int(&g_videoMemoryPending, 0);
}

/* A disc whose reads stop where they are until the gate opens. Each sector has its number in it. */
typedef struct
{
	u32 handle;
	u32 position;
} disc_file_t;
static retro_atomic_int_t gate;
static block_device_t disc;
static bool disc_blocks(block_device_t *device, u32 first, u32 count, u8 *out)
{
	u32 i;

	(void)device;
	parking_wait_for_zero(&gate);
	for (i = 0; i < count; i++)
		memset(out + i * BLOCK_DEVICE_SECTOR, (int)(first + i), BLOCK_DEVICE_SECTOR);
	return true;
}
static int disc_open(file_system_t *fs, char *name, int access, const char *device)
{
	disc_file_t file;

	(void)name;
	(void)access;
	(void)device;
	file.handle   = pspfs_new_handle();
	file.position = 1;
	open_files_add(&fs->files, &file);
	return (int)file.handle;
}
static void disc_close(file_system_t *fs, void *file) { (void)fs; (void)file; }
static void disc_destroy(file_system_t *fs) { (void)fs; }
static void disc_state(file_system_t *fs, PointerWrap *p) { (void)fs; (void)p; }
static u32 disc_type(file_system_t *fs, void *file) { (void)fs; (void)file; return PSP_DEV_BLOCK; }
static s64 disc_start_read(file_system_t *fs, void *item, u8 *data, s64 size, int *usec, u32 *read)
{
	disc_file_t *file = (disc_file_t *)item;

	(void)fs;
	(void)usec;
	*read           = disc_read_start_blocks(&disc, file->position, (u32)size, data);
	file->position += (u32)size;
	return size;
}

/* The game goes on while the disc is read, and has it once it is told. What must have it earlier waits. */
static void test_disc_reads(void)
{
	static const file_system_ops_t ops = {
		disc_destroy, disc_state, disc_open, disc_close, NULL, NULL, NULL, disc_type, NULL, NULL, NULL,
		NULL, NULL, NULL, NULL, NULL, NULL, disc_start_read
	};
	file_system_t *fs = (file_system_t *)calloc(1, sizeof(*fs));
	const u8 *out     = GetPointerUnchecked(OUT);
	const u32 end     = RAM + g_MemorySize;
	int fd;

	fs->ops             = &ops;
	fs->files.item_size = sizeof(disc_file_t);
	disc.read_blocks    = disc_blocks;
	disc.any_thread     = true;
	parking_init();
	retro_atomic_int_init(&gate, 0);
	disc_reads_open();
	pspfs_mount("umd0:", fs);
	fd = OPEN("umd0:/disc", RD);
	CHECK(fd > 0);

	memset(GetPointerWriteUnchecked(OUT), 0xEE, 0x10000);
	retro_atomic_store_release_int(&gate, 1);
	CHECK(CALL3("sceIoRead", fd, OUT, 3) == 0 && wait_type == WAITTYPE_IO && out[0] == 0xEE);
	/* Elsewhere, this doesn't wait. */
	__IoFinishReadsAt(OUT + 0x40000, 0x10000);
	__IoFinishReadsAt(OUT - 0x40000, 0x10000);
	retro_atomic_store_release_int(&gate, 0);
	parking_notify(&gate);
	__IoFinishReadsAt((OUT + 2 * BLOCK_DEVICE_SECTOR + 5) | 0x40000000, 1);
	CHECK(out[0] == 1 && out[BLOCK_DEVICE_SECTOR * 3 - 1] == 3 && out[BLOCK_DEVICE_SECTOR * 3] == 0xEE);
	run_events();
	CHECK(wait_type == WAITTYPE_NONE && woken_with == 3);
	CHECK(READ(fd, OUT, 2) == 2 && out[0] == 4 && out[BLOCK_DEVICE_SECTOR] == 5);

	/* Nothing past the end of the memory, in sectors */
	CHECK(READ(fd, end - BLOCK_DEVICE_SECTOR - 100, 5) == 1 && ReadUnchecked_U8(end - 101) == 6 && ReadUnchecked_U8(end - 100) == 0);
	CHECK(CALL1("sceIoClose", fd) == 0);
	disc_reads_close();
	parking_free();
}

static void test_bad_pointers(void)
{
	static const char *const one_path[] = { "sceIoOpen", "sceIoOpenAsync", "sceIoDopen", "sceIoGetstat", "sceIoChstat", "sceIoRemove", "sceIoMkdir", "sceIoRmdir", "sceIoChdir", "sceIoRename", "sceIoDevctl" };
	int i;

	for (i = 0; i < (int)ARRAY_SIZE(one_path); i++)
		CHECK(CALL3(one_path[i], 0, 0, 0) < 0);
	CHECK(CALL2("sceIoRename", path("ms0:/a.bin"), 0) < 0);
	CHECK(call("sceIoDevctl", path("umd0:"), 0x01F20003, DATA, 4, 0, 4) < 0);
	CHECK(call("sceIoDevctl", path("fatms0:"), 0x02425823, 0, 0, 0x7FFFFFFF, 0x7FFFFFFF) < 0);
	CHECK(CALL3("sceIoGetFdList", RAM + g_MemorySize - 4, 64, 0) == 3);
	CHECK(kernel_object_count() == 0);
}

static void test_dirs(void)
{
	const u32 entry = RAM + g_MemorySize - 1024;
	const u32 name  = entry + 88;  /* the six words of st_private come before it */
	int dir;
	int count = 0;

	CHECK(CALL2("sceIoMkdir", path("ms0:/PSP"), 0777) == 0 && CALL2("sceIoMkdir", path("ms0:/PSP/SYSTEM"), 0777) == 0);
	CHECK(CALL2("sceIoMkdir", path("ms0:/PSP/A long name of a directory"), 0777) == 0);
	/* The names at the very end of memory. */
	sdk = 0x03000000;
	dir = CALL1("sceIoDopen", path("ms0:/PSP"));
	CHECK(dir > 0 && save() && load());
	WriteUnchecked_U32(RAM + g_MemorySize - 20, name + 256);
	while (CALL2("sceIoDread", dir, entry) == 1)
	{
		CHECK(strcmp(GetCharPointerUnchecked(name), "SYSTEM"));
		if (!strncmp(GetCharPointerUnchecked(name), "A long", 6))
		{
			CHECK(!strcmp(GetCharPointerUnchecked(RAM + g_MemorySize - 20), "ALONGN~1"));
			CHECK(!strcmp(GetCharPointerUnchecked(RAM + g_MemorySize - 7), "A long"));
			count++;
		}
	}
	CHECK(count == 1 && CALL1("sceIoDclose", dir) == 0 && CALL1("sceIoDclose", dir) == (int)SCE_KERNEL_ERROR_BADF);
	CHECK(CALL2("sceIoDread", dir, entry) == (int)SCE_KERNEL_ERROR_BADF);
	CHECK(kernel_object_count() == 0);
}

static void test_output(void)
{
	static const char text[] = "a\ab\0c\n";

	memcpy(GetPointerWriteUnchecked(DATA), text, 6);
	CHECK(CALL3("sceIoWrite", 1, DATA, 6) == 6 && !strcmp(logged, "stdout: a b c"));
	memset(GetPointerWriteUnchecked(DATA), 'x', 5000);
	CHECK(CALL3("sceIoWrite", 2, DATA, 5000) == 5000 && strlen(logged) == 5008);
	CHECK(CALL3("sceIoWrite", 1, DATA, 0) == 0 && !strcmp(logged, "stdout: "));
	CHECK(CALL3("sceIoWrite", 1, 0, 9) == 0);
	CHECK(OPEN("tty0:", WR) == 3 && CALL3("sceIoWrite", 3, DATA, 2) == 2 && !strcmp(logged, "tty: xx"));
	CHECK(CALL1("sceIoClose", 3) == 0);
}

/* A PGD file of 5000 bytes, in blocks of 1024, after 0x90 bytes of something else. */
static void test_encrypted(void)
{
	static const u8 fixed_key[16] = { 0xED, 0xE2, 0x5D, 0x2D, 0xBB, 0xF8, 0x12, 0xE5, 0x3C, 0x5C, 0x59, 0x32, 0xFA, 0xE3, 0xE2, 0x43 };
	u8 file[0x90 + 0x90 + 5120];
	u8 plain[5120];
	u8 key[16], data_key[16];
	u8 *pgd = file + 0x90;
	u32 words[3];
	MAC_KEY mac;
	CIPHER_KEY cipher;
	int fd;
	int i;

	memset(file, 0, sizeof(file));
	for (i = 0; i < 5120; i++)
		plain[i] = (u8)(i * 13 + (i >> 8));
	for (i = 0; i < 16; i++)
	{
		key[i]        = (u8)(i + 1);
		data_key[i]   = (u8)(0x80 - i);
		pgd[0x10 + i] = (u8)(i * 3);
	}
	memcpy(pgd, "\0PGD\1\0\0\0\1\0\0\0", 12);
	memcpy(pgd + 0x30, data_key, 16);
	words[0] = 5000;
	words[1] = 1024;
	words[2] = 0x90;
	memcpy(pgd + 0x44, words, sizeof(words));
	sceDrmBBCipherInit(&cipher, 1, pgd + 0x10, key, 0);
	sceDrmBBCipherUpdate(&cipher, pgd + 0x30, 0x30);
	sceDrmBBMacInit(&mac, 1);
	sceDrmBBMacUpdate(&mac, pgd, 0x70);
	sceDrmBBMacFinal(&mac, pgd + 0x70, key);
	sceDrmBBMacInit(&mac, 1);
	sceDrmBBMacUpdate(&mac, pgd, 0x80);
	sceDrmBBMacFinal(&mac, pgd + 0x80, (u8 *)fixed_key);
	memcpy(pgd + 0x90, plain, sizeof(plain));
	for (i = 0; i < 5; i++)
	{
		sceDrmBBCipherInit(&cipher, 1, data_key, key, (i * 1024) >> 4);
		sceDrmBBCipherUpdate(&cipher, pgd + 0x90 + i * 1024, 1024);
	}
	CHECK(pspfs_write_file("ms0:/pgd", file, sizeof(file)));

	fd = OPEN("ms0:/pgd", RD | NPDRM);
	memcpy(GetPointerWriteUnchecked(DATA), key, 16);
	CHECK(call("sceIoIoctl", fd, 0x04100002, 0x90, 0, 0, 0) == 0);
	/* Twice, the first of them must not stay behind. */
	CHECK(call("sceIoIoctl", fd, 0x04100001, DATA, 16, 0, 0) == 0);
	CHECK(call("sceIoIoctl", fd, 0x04100001, DATA, 16, 0, 0) == 0);
	CHECK(call("sceIoIoctl", fd, 0x04100010, 0, 0, 0, 0) == 5000);
	CHECK(CALL3("sceIoRead", fd, OUT, 100) == 100 && !memcmp(GetPointerUnchecked(OUT), plain, 100));
	/* The rest of a block after a state was loaded. */
	CHECK(save() && load());
	CHECK(CALL3("sceIoRead", fd, OUT, 2500) == 2500 && !memcmp(GetPointerUnchecked(OUT), plain + 100, 2500));
	CHECK(CALL3("sceIoLseek32", fd, -1000, 2) == 4000);
	CHECK(CALL3("sceIoRead", fd, OUT, 1000) == 1000 && !memcmp(GetPointerUnchecked(OUT), plain + 4000, 1000));
	CHECK(CALL3("sceIoLseek32", fd, 5001, 0) < 0);
	CHECK(CALL1("sceIoClose", fd) == 0);

	/* The wrong key. */
	fd = OPEN("ms0:/pgd", RD | NPDRM);
	WriteUnchecked_U8(99, DATA);
	call("sceIoIoctl", fd, 0x04100002, 0x90, 0, 0, 0);
	CHECK(call("sceIoIoctl", fd, 0x04100001, DATA, 16, 0, 0) == (int)SCE_ERROR_PGD_INVALID_HEADER);
	CHECK(CALL1("sceIoClose", fd) == 0);
}

/* The registry: what a program gets is never more than it asked for. */
static void test_registry(void)
{
	u8 *out = GetPointerWriteUnchecked(OUT);
	int category, count, version;

	Register_sceReg();
	__RegInit();
	CHECK(CALL3("sceRegOpenRegistry", DATA, 2, OUT) == 0);
	CHECK(call("sceRegOpenCategory", 0, path("/CONFIG/SYSTEM"), 1, OUT, 0, 0) == 0);
	category = ReadUnchecked_U32(OUT);
	CHECK(category == 1337);
	CHECK(CALL2("sceRegGetKeysNum", category, OUT) == 0);
	count = ReadUnchecked_U32(OUT);
	CHECK(count > 3);
	memset(out, 0xEE, 27 * (count + 2));
	CHECK(CALL3("sceRegGetKeys", category, OUT, 2) == 0);
	CHECK(!strcmp((char *)out, "owner_name") && !strcmp((char *)out + 27, "backlight_brightness") && out[54] == 0xEE);
	CHECK(CALL3("sceRegGetKeys", category, OUT, count + 1) == 0);
	CHECK(!strcmp((char *)out + 27 * (count - 1), "CHARACTER_SET") && out[27 * count] == 0xEE);

	/* Bytes and text are cut off, a number is there or it isn't. */
	memset(out, 0xEE, 16);
	CHECK(call("sceRegGetKeyValueByName", category, path("first_boot_tick"), OUT, 4, 0, 0) == 0);
	CHECK(!memcmp(out, "\307\216\216\266\356", 5));
	memset(out, 0xEE, 16);
	CHECK(call("sceRegGetKeyValueByName", category, path("umd_autoboot"), OUT, 2, 0, 0) == 0 && out[0] == 0xEE);
	CHECK(call("sceRegGetKeyValueByName", category, path("umd_autoboot"), OUT, 4, 0, 0) == 0 && ReadUnchecked_U32(OUT) == 1);
	CHECK(call("sceRegGetKeyValueByName", category, path("nothing"), OUT, 4, 0, 0) < 0);
	CHECK(call("sceRegGetKeyValue", category, count, OUT, 4, 0, 0) < 0 && call("sceRegGetKeyValue", category, -1, OUT, 4, 0, 0) < 0);

	/* One slash too many at the end is fine, more aren't. */
	CHECK(call("sceRegOpenCategory", 0, path("CONFIG/"), 1, OUT, 0, 0) == 0 && ReadUnchecked_U32(OUT) == 1338);
	CHECK(call("sceRegOpenCategory", 0, path("//CONFIG"), 1, OUT, 0, 0) < 0 && ReadUnchecked_U32(OUT) == 0xFFFFFFFF);
	CHECK(call("sceRegOpenCategory", 0, path("/CONFIG/SYSTEM/owner_name"), 1, OUT, 0, 0) < 0);
	CHECK(call("sceRegOpenCategory", 0, path("/CONFIG/SYST"), 1, OUT, 0, 0) < 0);

	/* A state, and the ones from before it had the number of times the registry is open and the next handle. */
	loading   = false;
	state_bad = false;
	state_at  = 0;
	__RegDoState(NULL);
	CHECK(!state_bad);
	for (version = 3; version; version--)
	{
		state_size = state_at - 4 * (3 - version);
		memcpy(state + 16, &version, sizeof(version));
		__RegShutdown();
		loading  = true;
		state_at = 0;
		__RegDoState(NULL);
		CHECK(!state_bad && state_at == state_size);
		CHECK(CALL2("sceRegGetKeysNum", category, OUT) == 0 && (int)ReadUnchecked_U32(OUT) == count);
		CHECK(call("sceRegOpenCategory", 0, path("/DATA"), 1, OUT, 0, 0) == 0 && ReadUnchecked_U32(OUT) == 1339);
		state_at += 4 * (3 - version);
	}
	state_size = state_at;
	version    = 3;
	memcpy(state + 16, &version, sizeof(version));
	while (state_size--)
	{
		state_at  = 0;
		state_bad = false;
		__RegDoState(NULL);
		CHECK(state_bad);
	}
	state_bad = false;
	__RegShutdown();
}

/* The answer of a web server: the length of what is found of it, which has to be there as text. */
static bool http_value(const char *headers, const char *name, const char *want)
{
	const int len = (int)strlen(headers);
	int result;

	memcpy(GetPointerWriteUnchecked(DATA), headers, len);
	WriteUnchecked_U32(0, OUT + 4);
	result = call("sceParseHttpResponseHeader", DATA, len, path(name), OUT, OUT + 4, 0);
	if (!want)
		return result < 0 && ReadUnchecked_U32(OUT) == 0;
	return result == (int)strlen(want) && ReadUnchecked_U32(OUT + 4) == (u32)result && !memcmp(GetPointerUnchecked(ReadUnchecked_U32(OUT)), want, result);
}

static bool http_status(const char *headers, int code, const char *comment)
{
	const int len = (int)strlen(headers);
	int result;

	memcpy(GetPointerWriteUnchecked(DATA), headers, len);
	cpu.r[MIPS_REG_T2] = OUT + 16;
	result = call("sceParseHttpStatusLine", DATA, len, OUT, OUT + 4, OUT + 8, OUT + 12);
	if (!comment)
		return result < 0;
	return result == 0 && ReadUnchecked_U32(OUT) == 1 && ReadUnchecked_U32(OUT + 4) == 0 && (int)ReadUnchecked_U32(OUT + 8) == code &&
		ReadUnchecked_U32(OUT + 16) == strlen(comment) && !memcmp(GetPointerUnchecked(ReadUnchecked_U32(OUT + 12)), comment, strlen(comment));
}

static void test_web(void)
{
	static const char answer[] = "HTTP/1.0 200 OK\r\nContent-Length:  12 \r\n Server : x:y\r\nEmpty:\r\nAlone\r\nLast: z";

	Register_sceParseHttp();
	CHECK(http_value(answer, "content-length", "12 "));
	CHECK(http_value(answer, " Server ", "x:y"));
	CHECK(http_value(answer, "Empty", ""));
	CHECK(http_value(answer, "Alone", ""));
	CHECK(http_value(answer, "Last", "z"));
	CHECK(http_value(answer, "Las", NULL));
	CHECK(http_value("", "Last", NULL));
	CHECK(http_status(answer, 200, " OK"));
	CHECK(http_status("junk HTTP/1.0  404", 404, ""));
	/* The comment, and not the same text somewhere before it. */
	CHECK(http_status("0 HTTP/1.0 500 0 HTTP/1.0\n", 500, " 0 HTTP/1.0"));
	CHECK(http_status("HTTP/1.0 \n200 OK", 0, NULL));
	CHECK(http_status("HTTP/1.0 99999999999 OK", 0, NULL));
	CHECK(http_status("HTTP/1.0", 0, NULL));

	/* An address is put together as it was taken apart. */
	Register_sceParseUri();
	CHECK(call("sceUriParse", OUT, path("ftp://me:pw@host:2121/a/b?q#f"), DATA, OUT + 64, 256, 0) == 0);
	CHECK(call("sceUriBuild", DATA + 512, OUT + 64, 256, OUT, 0xFF, 0) == 0);
	CHECK(!strcmp((const char *)GetPointerUnchecked(DATA + 512), "ftp://me:pw@host:2121/a/b?q#f") && ReadUnchecked_U32(OUT + 64) == 30);
	CHECK(call("sceUriBuild", DATA + 512, OUT + 64, 29, OUT, 0xFF, 0) < 0);
	CHECK(call("sceUriBuild", DATA + 512, OUT + 64, 256, OUT, 0x8A, 0) == 0);
	CHECK(!strcmp((const char *)GetPointerUnchecked(DATA + 512), "//host/a/b#f"));
}

/* A context has 64 bits in it, but only the alignment that its words need. ARM faulted. */
static void test_hashes(void)
{
	static const u8 digest[16] =
	{
		0x90, 0x01, 0x50, 0x98, 0x3C, 0xD2, 0x4F, 0xB0, 0xD6, 0x96, 0x3F, 0x7D, 0x28, 0xE1, 0x7F, 0x72
	};
	int at;

	Register_sceMd5();
	strcpy((char *)GetPointerWriteUnchecked(DATA + 1), "abc");
	for (at = 0; at < 16; at += 4)
	{
		CHECK(CALL1("sceMd5BlockInit", OUT + at) == 0);
		CHECK(CALL3("sceMd5BlockUpdate", OUT + at, DATA + 1, 3) == 0);
		CHECK(CALL2("sceMd5BlockResult", OUT + at, OUT + 0x81) == 0);
		CHECK(!memcmp(GetPointerWriteUnchecked(OUT + 0x81), digest, sizeof(digest)));
	}
}

int main(int argc, char **argv)
{
	u8 *memory;
	char root[HOST_PATH_SIZE];
	size_t i;

	if (argc < 2)
		return 1;
	strcpy(root, argv[1]);
	host_delete_dir(root, sizeof(root));
	/* The PSP's memory is not at the start of what the host has for it. */
	memory    = (u8 *)calloc(1, g_MemorySize);
	g_memBase = memory - RAM;
	Register_IoFileMgrForUser();
	pspfs_mount("ms0:", directory_file_system(argv[1], FS_FLAG_SIMULATE_FAT32 | FS_FLAG_CARD));
	__IoInit();

	test_files();
	test_disc_reads();
	test_video_memory();
	test_bad_pointers();
	test_dirs();
	test_output();
	test_encrypted();

	/* A state that is cut off anywhere is refused. */
	OPEN("ms0:/a.bin", RD);
	CALL1("sceIoDopen", path("ms0:/PSP"));
	CHECK(save());
	for (i = state_size; i--; )
	{
		state_size = i;
		CHECK(!load());
	}

	test_registry();
	test_web();
	test_hashes();

	kernel_object_clear();
	pspfs_shutdown();
	__IoShutdown();
	CHECK(host_delete_dir(root, sizeof(root)));
	free(memory);
	printf("iotest: %d failures\n", failures);
	return failures != 0;
}
