/* Copyright (c) 2012- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#ifndef _MSC_VER
#include <strings.h>
#endif
#include <compat/posix_string.h>
#include <compat/strl.h>

#include "Common/Data/Collections/Pool.h"
#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/Core.h"
#include "Core/CoreTimingC.h"
#include "Core/FileSystems/DiscReads.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/HLEHelperThread.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/KernelWait.h"
#include "Core/HLE/UidList.h"
#include "Core/HLE/sceChnnlsv.h"
#include "Core/HLE/sceIo.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/sceKernelThread.h"
#include "Core/HW/MemoryStick.h"
#include "ext/libkirk/amctrl.h"

/* TODO: Should actually report the real free space like we do in the savedata code. */
#define FAKE_FREE_SPACE ((1024 + 512) * 1024 * 1024)

/* TODO: async io is missing features!
 *
 * flash0: - fat access - system file volume
 * flash1: - fat access - configuration file volume
 * flashfat#: this too
 *
 * lflash: - block access - entire flash
 * fatms: memstick
 * isofs: fat access - umd
 * disc0: fat access - umd
 * ms0: - fat access - memcard
 * umd: - block access - umd
 * irda?: - (?=0..9) block access - infra-red port (doesnt support seeking, maybe send/recieve data from port tho)
 * mscm0: - block access - memstick cm??
 * umd00: block access - umd
 * umd01: block access - umd */

#define PSP_O_RDONLY 0x0001
#define PSP_O_WRONLY 0x0002
#define PSP_O_RDWR   0x0003
#define PSP_O_NBLOCK 0x0010
#define PSP_O_APPEND 0x0100
#define PSP_O_CREAT  0x0200
#define PSP_O_TRUNC  0x0400
#define PSP_O_EXCL   0x0800
#define PSP_O_NOWAIT 0x8000
#define PSP_O_NPDRM  0x40000000

/* chstat */
#define SCE_CST_MODE 0x0001
#define SCE_CST_ATTR 0x0002
#define SCE_CST_SIZE 0x0004
#define SCE_CST_CT   0x0008
#define SCE_CST_AT   0x0010
#define SCE_CST_MT   0x0020
#define SCE_CST_PRVT 0x0040

#define SCE_STM_FDIR 0x1000
#define SCE_STM_FREG 0x2000
#define SCE_STM_FLNK 0x4000

#define TYPE_DIR  0x10
#define TYPE_FILE 0x20

#define PSP_COUNT_FDS 64
/* TODO: stdin/stdout/stderr are special values aliased to 0? */
#define PSP_MIN_FD 3
#define PSP_STDIN  0
#define PSP_STDOUT 1
#define PSP_STDERR 2

#define MAX_STICK_CALLBACKS 32

/* What a homebrew program can ask of the emulator: Android's joystick axes and key codes. */
#define EMULATOR_AXES 44
#define EMULATOR_KEYS 1010

typedef struct
{
	s32 st_mode;
	u32 st_attr;
	guest_s64 st_size;
	ScePspDateTime st_c_time;
	ScePspDateTime st_a_time;
	ScePspDateTime st_m_time;
	u32 st_private[6];
} SceIoStat;

typedef struct
{
	SceIoStat d_stat;
	char d_name[256];
	u32 d_private;
} SceIoDirEnt;

/* For the ioctls that seek. */
typedef struct
{
	guest_u64 offset;
	u32 unk;
	u32 whence;
} SeekInfo;

typedef struct
{
	u32 maxClusters;
	u32 freeClusters;
	u32 maxSectors;
	u32 sectorSize;
	u32 sectorCount;
} DeviceSize;

enum {
	ASYNC_NONE,
	ASYNC_OPEN,
	ASYNC_CLOSE,
	ASYNC_READ,
	ASYNC_WRITE,
	ASYNC_SEEK,
	ASYNC_IOCTL
};

/* In save states as it is. */
typedef struct
{
	int op;
	int priority;
	union {
		struct {
			u32 filenameAddr;
			int flags;
			int mode;
		} open;
		struct {
			u32 addr;
			u32 size;
		} std;
		struct {
			s64 pos;
			int whence;
		} seek;
		struct {
			u32 cmd;
			u32 inAddr;
			u32 inSize;
			u32 outAddr;
			u32 outSize;
		} ioctl;
	} u;
} IoAsyncParams;

/* A read or write that is done, but that the game hasn't been told of: that takes its time. */
typedef struct
{
	u32 handle;
	u32 invalidate;  /* what was read into, 0 for a write */
	s64 result;
	u64 finish;      /* the tick that it ends at on a PSP */
	u32 read;        /* to be waited for, 0 if it is there */
	u32 bytes;       /* of it */
} io_result_t;

typedef struct
{
	KernelObject base;
	char path[PSP_PATH_SIZE];
	u32 handle;
	u32 callbackID;
	u32 callbackArg;
	s64 asyncResult;
	bool hasAsyncResult;
	bool pendingAsyncResult;
	bool sectorBlockMode;
	bool closePending;
	bool infoReady;
	bool isTTY;
	PSPFileInfo info;
	u32 openMode;
	u32 npdrm;
	u32 pgd_offset;
	PGD_DESC *pgd;
	/* For the async result, and for reads and writes. */
	wait_list_t waits;
	uid_list_t syncWaits;
} FileNode;

typedef struct
{
	KernelObject base;
	char path[PSP_PATH_SIZE];
	psp_dir_list_t listing;
	int index;
	fat_short_name_t *short_names;
} DirListing;

static int asyncNotifyEvent = -1;
static int syncNotifyEvent  = -1;
static SceUID fds[PSP_COUNT_FDS];

static IoAsyncParams asyncParams[PSP_COUNT_FDS];
static helper_thread_t asyncThreads[PSP_COUNT_FDS];
static int asyncDefaultPriority = -1;

/* By handle. No more than one for each file. */
static io_result_t results[PSP_COUNT_FDS];
static int result_count;

static uid_list_t stickCallbacks;
static uid_list_t stickFatCallbacks;
static MemStickState lastStickState;
static MemStickFatState lastStickFatState;

static const wait_kind_t async_waits = { WAITTYPE_ASYNCIO, &kernel_file_type, offsetof(FileNode, waits), sizeof(SceUID), -1, false };

/* The results. */

static io_result_t *find_result(u32 handle)
{
	int i;

	for (i = 0; i < result_count; i++)
		if (results[i].handle == handle)
			return &results[i];
	return NULL;
}

static io_result_t *add_result(u32 handle, s64 result, int usec, u32 invalidate)
{
	io_result_t *r;
	int i = result_count;

	while (i > 0 && results[i - 1].handle > handle)
		i--;
	r = &results[i];
	memmove(r + 1, r, (result_count - i) * sizeof(*r));
	result_count++;
	r->handle     = handle;
	r->invalidate = invalidate;
	r->result     = result;
	r->finish     = coretiming_ticks() + US_TO_CYCLES(usec);
	r->read       = 0;
	r->bytes      = 0;
	return r;
}

/* Whether another can be added for the file. */
static bool can_defer(u32 handle)
{
	return result_count < PSP_COUNT_FDS && !find_result(handle);
}

static bool take_result(u32 handle, s64 *result)
{
	io_result_t *r = find_result(handle);

	if (!r)
		return false;
	disc_read_wait(r->read);
	*result = r->result;
	if (r->invalidate && r->result > 0)
		mips_invalidate_icache_now(r->invalidate, r->bytes ? r->bytes : (u32)r->result);
	result_count--;
	memmove(r, r + 1, (results + result_count - r) * sizeof(*r));
	return true;
}

void __IoFinishReads(void)
{
	disc_reads_finish();
}

/* Without the bits that only say which alias or mirror it is */
static u32 plain_address(u32 address)
{
	address &= 0x3FFFFFFF;
	return IsVRAMAddress(address) ? address & 0x041FFFFF : address;
}

void __IoFinishReadsAt(u32 address, u32 size)
{
	/* As much as is protected with it */
	const u64 start = plain_address(address) & ~0xFFFFu;
	const u64 end   = ((u64)plain_address(address) + size + 0xFFFF) & ~(u64)0xFFFF;
	int i;

	for (i = 0; i < result_count; i++)
	{
		const io_result_t *r = &results[i];
		const u64 at         = plain_address(r->invalidate);

		if (r->read && at < end && start < at + r->bytes)
			disc_read_wait(r->read);
	}
}

static void results_do_state(PointerWrap *p)
{
	const int ver = state_section(p, "AsyncIoManager", 1, 2);
	int count;
	int i;

	if (!ver)
		return;
	/* The handles alone. */
	count = state_count(p, result_count, sizeof(u32));
	if (state_loading(p))
		state_skip(p, count * sizeof(u32));
	else
		for (i = 0; i < count; i++)
			STATE_DO(p, results[i].handle);

	count = state_count(p, result_count, sizeof(u32) + sizeof(size_t));
	if (count > PSP_COUNT_FDS)
	{
		state_fail(p);
		return;
	}
	for (i = 0; i < count; i++)
	{
		io_result_t *r = &results[i];

		/* What was read is in memory before a state is made. */
		if (state_loading(p))
			r->read = r->bytes = 0;
		STATE_DO(p, r->handle);
		if (ver >= 2)
		{
			const int result_ver = state_section(p, "AsyncIOResult", 1, 2);

			if (!result_ver)
				return;
			STATE_DO(p, r->result);
			STATE_DO(p, r->finish);
			if (result_ver >= 2)
				STATE_DO(p, r->invalidate);
			else
				r->invalidate = 0;
			state_section_end(p, "AsyncIOResult");
		}
		else
		{
			size_t result = 0;

			STATE_DO(p, result);
			r->result     = result;
			r->finish     = 0;
			r->invalidate = 0;
		}
	}
	result_count = count;
	state_section_end(p, "AsyncIoManager");
}

/* Open files. */

static KernelObject *file_create(void)
{
	FileNode *f = (FileNode *)pool_alloc(sizeof(*f));

	if (f)
		f->info.type = FILETYPE_NORMAL;
	return (KernelObject *)f;
}

static void file_destroy(KernelObject *o)
{
	FileNode *f = (FileNode *)o;

	/* A state that is loaded goes on with those that it has open too. */
	if (f->handle != (u32)-1 && !kernel_object_is_loading())
		pspfs_close(f->handle);
	pgd_close(f->pgd);
	wait_list_free(&f->waits);
	uid_list_free(&f->syncWaits);
	pool_free(f);
}

static void pgd_do_state(PointerWrap *p, FileNode *f)
{
	bool has_pgd = f->pgd != NULL;

	STATE_DO(p, has_pgd);
	if (!has_pgd)
		return;
	if (state_loading(p))
		f->pgd = (PGD_DESC *)calloc(1, sizeof(PGD_DESC));
	if (!f->pgd)
	{
		state_fail(p);
		return;
	}
	state_do(p, f->pgd, sizeof(PGD_DESC));
	if (state_loading(p))
	{
		/* The block itself isn't in there. */
		f->pgd->current_block = (u32)-1;
		f->pgd->block_buf     = state_failed(p) ? NULL : (u8 *)malloc((size_t)f->pgd->block_size * 2);
		if (!f->pgd->block_buf)
			state_fail(p);
	}
}

static void file_do_state(PointerWrap *p, KernelObject *o)
{
	const int ver = state_section(p, "FileNode", 1, 3);
	FileNode *f   = (FileNode *)o;
	char name[1];

	if (!ver)
		return;
	state_string(p, f->path, sizeof(f->path));
	STATE_DO(p, f->handle);
	STATE_DO(p, f->callbackID);
	STATE_DO(p, f->callbackArg);
	STATE_DO(p, f->asyncResult);
	STATE_DO(p, f->hasAsyncResult);
	STATE_DO(p, f->pendingAsyncResult);
	STATE_DO(p, f->sectorBlockMode);
	STATE_DO(p, f->closePending);
	name[0] = '\0';
	psp_file_info_do_state(p, &f->info, name, sizeof(name));
	STATE_DO(p, f->openMode);
	if (state_loading(p))
		f->infoReady = f->info.exists;

	STATE_DO(p, f->npdrm);
	STATE_DO(p, f->pgd_offset);
	pgd_do_state(p, f);

	wait_list_do_state_waiting(p, &async_waits, &f->waits);
	if (ver >= 2)
		uid_list_do_state(p, &f->syncWaits);
	if (ver >= 3)
		STATE_DO(p, f->isTTY);
	wait_list_do_state_paused(p, &async_waits, &f->waits);
	state_section_end(p, "FileNode");
}

const kernel_type_t kernel_file_type = {
	PPSSPP_KERNEL_TMID_File, "OpenFile", SCE_KERNEL_ERROR_BADF,
	file_create, file_destroy, file_do_state
};

static bool async_busy(const FileNode *f)
{
	return f->pendingAsyncResult || f->hasAsyncResult;
}

static const PSPFileInfo *file_info(FileNode *f)
{
	if (!f->infoReady)
	{
		if (!pspfs_info(f->path, &f->info))
			ERROR_LOG(LOG_IO, "File %s no longer exists when reading info", f->path);
		f->infoReady = true;
	}
	return &f->info;
}

static FileNode *get_fd(int fd, u32 *error)
{
	if (fd < 0 || fd >= PSP_COUNT_FDS)
	{
		*error = SCE_KERNEL_ERROR_BADF;
		return NULL;
	}
	return (FileNode *)kernel_object_get(fds[fd], &kernel_file_type, error);
}

static int alloc_fd(const FileNode *f)
{
	int fd;

	/* The PSP takes the lowest available id after stderr/etc. */
	for (fd = PSP_MIN_FD; fd < PSP_COUNT_FDS; fd++)
	{
		if (fds[fd] == 0)
		{
			fds[fd] = f->base.uid;
			return fd;
		}
	}
	/* Bugger, out of fds... */
	return (int)SCE_KERNEL_ERROR_MFILE;
}

static void cleanup_async_thread(int fd)
{
	if (helper_thread_is_running(&asyncThreads[fd]))
		helper_thread_terminate(&asyncThreads[fd]);
	helper_thread_destroy(&asyncThreads[fd]);
}

static u32 free_fd(int fd)
{
	FileNode *f;
	u32 error;
	int i;

	if (fd == PSP_STDIN || fd == PSP_STDERR || fd == PSP_STDOUT)
		return SCE_KERNEL_ERROR_ILLEGAL_PERM;
	if (fd < PSP_MIN_FD || fd >= PSP_COUNT_FDS)
		return SCE_KERNEL_ERROR_BADF;

	f = get_fd(fd, &error);
	if (f)
	{
		/* If there are pending results, don't allow closing. */
		if (find_result(f->handle))
			return SCE_KERNEL_ERROR_ASYNC_BUSY;

		/* Wake anyone waiting on the file before closing it. */
		for (i = 0; i < f->waits.count; i++)
			wait_finish(*(const SceUID *)wait_list_at(&async_waits, &f->waits, i), WAITTYPE_ASYNCIO, f->base.uid, (int)SCE_KERNEL_ERROR_WAIT_DELETE);

		coretiming_unschedule(asyncNotifyEvent, fd);
		for (i = 0; i < f->syncWaits.count; i++)
			coretiming_unschedule(syncNotifyEvent, ((u64)f->syncWaits.ids[i] << 32) | fd);

		cleanup_async_thread(fd);
	}
	error   = kernel_object_destroy(fds[fd], &kernel_file_type);
	fds[fd] = 0;
	return error;
}

static int io_timing(void)
{
	return psp_compat_flags()->ForceUMDDelay ? IOTIMING_REALISTIC : config_io_timing();
}

/* Async IO seems to work roughly like this:
 * 1. Game calls SceIo*Async() to start the process.
 * 2. This runs a thread with a customizable priority.
 * 3. The operation runs, which takes an inconsistent amount of time from UMD.
 * 4. Once done (regardless of other syscalls), the fd-registered callback is notified.
 * 5. The game can find out via *CB() or sceKernelCheckCallback().
 * 6. At this point, the fd is STILL not usable.
 * 7. One must call sceIoWaitAsync / sceIoWaitAsyncCB / sceIoPollAsync / possibly sceIoGetAsyncStat.
 * 8. Finally, the fd is usable (or closed via sceIoCloseAsync.)  Presumably the io thread has joined now.
 *
 * TODO: Closed files are a bit special: until the fd is reused (?), the async result is still available.
 * Clearly a buffer is used, it doesn't seem like they are actually kernel objects. */

/* Gives the game the result, and closes the file if that is what it was for. */
static void give_async_result(FileNode *f, int fd, u32 address)
{
	if (IsValid4AlignedRange(address, 8))
		WriteUnchecked_U64((u64)f->asyncResult, address);
	f->hasAsyncResult = false;
	if (f->closePending)
		free_fd(fd);
}

/* The tick to come back at, or 0 if the operation is done. */
static u64 complete_async(FileNode *f)
{
	if (io_timing() == IOTIMING_REALISTIC)
	{
		const io_result_t *r = find_result(f->handle);

		if (r && r->finish > coretiming_ticks())
			return r->finish;
	}
	/* It's okay if there is none, not all operations are deferred. */
	take_result(f->handle, &f->asyncResult);
	if (f->callbackID)
		__KernelNotifyCallback(f->callbackID, f->callbackArg);
	f->pendingAsyncResult = false;
	f->hasAsyncResult     = true;
	return 0;
}

static void async_notify(u64 userdata, int cycles_late)
{
	const int fd = (int)userdata;
	SceUID thread;
	u32 address;
	u32 error;
	u64 finish;
	FileNode *f = get_fd(fd, &error);

	(void)cycles_late;
	if (!f)
	{
		ERROR_LOG(LOG_sceIo, "__IoAsyncNotify: file no longer exists?");
		return;
	}

	finish = complete_async(f);
	if (finish)
	{
		/* Reschedule for later, since we now know how long it ought to take. */
		coretiming_schedule(finish - coretiming_ticks(), asyncNotifyEvent, userdata);
		return;
	}
	if (f->waits.count == 0)
		return;

	thread = *(const SceUID *)wait_list_at(&async_waits, &f->waits, 0);
	wait_list_remove(&async_waits, &f->waits, 0);

	address = __KernelGetWaitValue(thread, &error);
	if (wait_finish(thread, WAITTYPE_ASYNCIO, f->base.uid, 0))
	{
		/* Someone woke up, so it's no longer got one. */
		give_async_result(f, fd, address);
		/* Like any interrupt that wakes a thread, this dispatches right away, so a better
		 * priority waiter doesn't sit ready until something else happens to reschedule. */
		__KernelReSchedule("async io completed");
	}
}

static void sync_notify(u64 userdata, int cycles_late)
{
	const SceUID thread = (SceUID)(userdata >> 32);
	const int fd        = (int)(userdata & 0xFFFFFFFF);
	s64 result          = -1;
	u32 error;
	int waiting;
	FileNode *f = get_fd(fd, &error);

	(void)cycles_late;
	if (!f)
	{
		ERROR_LOG(LOG_sceIo, "__IoSyncNotify: file no longer exists?");
		return;
	}

	if (io_timing() == IOTIMING_REALISTIC)
	{
		const io_result_t *r = find_result(f->handle);
		const u64 now        = coretiming_ticks();

		if (r && r->finish > now)
		{
			/* Reschedule for later when the result should finish. */
			coretiming_schedule(r->finish - now, syncNotifyEvent, userdata);
			return;
		}
	}

	if (!take_result(f->handle, &result))
		ERROR_LOG(LOG_sceIo, "Unable to complete IO operation on %s", f->path);
	f->pendingAsyncResult = false;
	f->hasAsyncResult     = false;

	if (wait_verify(thread, WAITTYPE_IO, fd))
		__KernelResumeThreadFromWait64(thread, result);
	waiting = uid_list_find(&f->syncWaits, thread);
	if (waiting >= 0)
		uid_list_remove_at(&f->syncWaits, waiting);
	__KernelReSchedule("io completed");
}

static void async_begin_callback(SceUID thread, SceUID prev_callback)
{
	const wait_result_t result = wait_begin_callback(&async_waits, thread, prev_callback);

	if (result == WAIT_CB_SUCCESS)
		DEBUG_LOG(LOG_sceIo, "sceIoWaitAsync: Suspending wait for callback");
	else if (result == WAIT_CB_BAD_WAIT_ID)
		WARN_LOG(LOG_sceIo, "sceIoWaitAsync: beginning callback with bad wait id?");
}

static bool check_async_wait(KernelObject *o, void *waiter, int result, bool *woke)
{
	FileNode *f         = (FileNode *)o;
	const SceUID thread = *(const SceUID *)waiter;
	u32 error;
	int fd = 0;

	while (fd < PSP_COUNT_FDS && fds[fd] != f->base.uid)
		fd++;
	if (fd == PSP_COUNT_FDS)
	{
		ERROR_LOG(LOG_sceIo, "__IoCheckAsyncWait: could not find io handle");
		return true;
	}
	if (!wait_verify(thread, WAITTYPE_ASYNCIO, f->base.uid))
		return true;

	/* If result is an error code, we're just letting it go. */
	if (result == 0)
	{
		if (f->pendingAsyncResult || !f->hasAsyncResult)
			return false;
		give_async_result(f, fd, __KernelGetWaitValue(thread, &error));
	}

	__KernelResumeThreadFromWait(thread, result);
	*woke = true;
	return true;
}

static void async_end_callback(SceUID thread, SceUID prev_callback)
{
	if (wait_end_callback(&async_waits, thread, prev_callback, check_async_wait) == WAIT_CB_RESUMED_WAIT)
		DEBUG_LOG(LOG_sceIo, "sceIoWaitAsync: Resuming wait after callback");
}

static void notify_all(const uid_list_t *callbacks, int arg)
{
	int i;

	for (i = 0; arg != 0 && i < callbacks->count; i++)
		__KernelNotifyCallback(callbacks->ids[i], arg);
}

void __IoVblank(void)
{
	MemStickState state;
	MemStickFatState fat;
	int arg = 0;

	/* This will only change status if the setting was changed. */
	MemoryStick_SetState(config_memstick_inserted() ? PSP_MEMORYSTICK_STATE_INSERTED : PSP_MEMORYSTICK_STATE_NOT_INSERTED);
	state = MemoryStick_State();
	fat   = MemoryStick_FatState();

	/* First, the fat callbacks, these are easy. */
	if (lastStickFatState != fat)
	{
		if (fat == PSP_FAT_MEMORYSTICK_STATE_ASSIGNED)
			arg = 1;
		else if (fat == PSP_FAT_MEMORYSTICK_STATE_UNASSIGNED)
			arg = 2;
		notify_all(&stickFatCallbacks, arg);
	}

	/* Next, the controller notifies mounting (fat) too. */
	if (lastStickState != state || lastStickFatState != fat)
	{
		arg = 0;
		if (state == PSP_MEMORYSTICK_STATE_INSERTED && fat == PSP_FAT_MEMORYSTICK_STATE_ASSIGNED)
			arg = 1;
		else if (state == PSP_MEMORYSTICK_STATE_INSERTED && fat == PSP_FAT_MEMORYSTICK_STATE_UNASSIGNED)
			arg = 4;  /* Still mounting (1 will come later.) */
		else if (state == PSP_MEMORYSTICK_STATE_NOT_INSERTED)
			arg = 2;
		notify_all(&stickCallbacks, arg);
	}

	lastStickState    = state;
	lastStickFatState = fat;
}

static void forget_async(int fd)
{
	asyncParams[fd].op       = ASYNC_NONE;
	asyncParams[fd].priority = -1;
	helper_thread_forget(&asyncThreads[fd]);
}

void __IoInit(void)
{
	int i;

	asyncNotifyEvent = coretiming_register("IoAsyncNotify", async_notify);
	syncNotifyEvent  = coretiming_register("IoSyncNotify", sync_notify);
	__KernelListenThreadEnd(pspfs_thread_ended);
	__KernelRegisterWaitTypeFuncs(WAITTYPE_ASYNCIO, async_begin_callback, async_end_callback, NULL);

	memset(fds, 0, sizeof(fds));
	memset(asyncParams, 0, sizeof(asyncParams));
	for (i = 0; i < PSP_COUNT_FDS; i++)
		forget_async(i);
	asyncDefaultPriority = -1;
	result_count         = 0;

	MemoryStick_Init();
	lastStickState    = MemoryStick_State();
	lastStickFatState = MemoryStick_FatState();
}

void __IoShutdown(void)
{
	__IoFinishReads();
	result_count = 0;
	MemoryStick_Shutdown();
	uid_list_free(&stickCallbacks);
	uid_list_free(&stickFatCallbacks);
}

void __IoDoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceIo", 1, 5);
	int i;

	if (!ver)
		return;
	results_do_state(p);
	STATE_DO(p, fds);
	STATE_DO(p, asyncNotifyEvent);
	asyncNotifyEvent = coretiming_restore(asyncNotifyEvent, "IoAsyncNotify", async_notify);
	STATE_DO(p, syncNotifyEvent);
	syncNotifyEvent = coretiming_restore(syncNotifyEvent, "IoSyncNotify", sync_notify);
	uid_list_do_state(p, &stickCallbacks);
	uid_list_do_state(p, &stickFatCallbacks);

	if (ver >= 3)
	{
		STATE_DO(p, lastStickState);
		STATE_DO(p, lastStickFatState);
	}
	else
	{
		lastStickState    = MemoryStick_State();
		lastStickFatState = MemoryStick_FatState();
	}

	for (i = 0; i < PSP_COUNT_FDS; i++)
	{
		bool has_thread = asyncThreads[i].entry != 0;

		if (ver < 4)
		{
			forget_async(i);
			continue;
		}
		STATE_DO(p, asyncParams[i]);
		STATE_DO(p, has_thread);
		if (has_thread)
			helper_thread_do_state(p, &asyncThreads[i]);
		else
			helper_thread_forget(&asyncThreads[i]);
	}

	if (ver >= 5)
		STATE_DO(p, asyncDefaultPriority);
	else
		asyncDefaultPriority = -1;
	state_section_end(p, "sceIo");
}

u32 __IoGetFileHandleFromId(u32 id, u32 *error)
{
	const FileNode *f = get_fd(id, error);

	return f ? f->handle : (u32)-1;
}

/* The operation is in asyncParams. */
static void start_async_thread(int fd, FileNode *f)
{
	helper_thread_t *t = &asyncThreads[fd];

	if (helper_thread_is_running(t))
	{
		/* Wake the thread up. */
		if (asyncParams[fd].priority == -1 && sceKernelGetCompiledSdkVersion() >= 0x04020000)
			helper_thread_set_priority(t, KernelCurThreadPriority());
		helper_thread_resume(t, WAITTYPE_ASYNCIO, fd, 0);
	}
	else
	{
		int priority = asyncParams[fd].priority;

		cleanup_async_thread(fd);
		if (priority == -1)
			priority = KernelCurThreadPriority();
		helper_thread_create_call(t, "SceIoAsync", "IoFileMgrForUser", "__IoAsyncFinish", priority, 0x200);
		helper_thread_start(t, fd, 0);
	}
	f->pendingAsyncResult = true;
}

/* The file, for an operation that is to start. NULL if it can't: then the call ended with result. */
static FileNode *begin_async(int id, u32 *result)
{
	u32 error;
	FileNode *f = get_fd(id, &error);

	if (!f)
		*result = hleLogError(LOG_sceIo, error, "bad file descriptor");
	else if (async_busy(f))
		*result = hleLogWarning(LOG_sceIo, SCE_KERNEL_ERROR_ASYNC_BUSY, "async busy");
	else
		return f;
	return NULL;
}

static void schedule_async(FileNode *f, int fd, int usec)
{
	coretiming_schedule(US_TO_CYCLES(usec), asyncNotifyEvent, fd);
	f->pendingAsyncResult = true;
	f->hasAsyncResult     = false;
}

/* The thread waits until the result is there. */
static u32 wait_for_result(FileNode *f, int fd, int usec, const char *reason)
{
	const SceUID thread = __KernelGetCurThread();

	coretiming_schedule(US_TO_CYCLES(usec), syncNotifyEvent, ((u64)thread << 32) | fd);
	f->pendingAsyncResult = false;
	f->hasAsyncResult     = false;
	__KernelWaitCurThread(WAITTYPE_IO, fd, 0, 0, false, reason);
	uid_list_add(&f->syncWaits, thread);
	return hleLogDebug(LOG_sceIo, 0, "deferring result");
}

static u32 sceIoAssign(u32 alias_addr, u32 physical_addr, u32 filesystem_addr, int mode, u32 arg_addr, int argSize)
{
	if (!IsValidNullTerminatedString(alias_addr) || !IsValidNullTerminatedString(physical_addr) || !IsValidNullTerminatedString(filesystem_addr))
		return hleLogError(LOG_sceIo, -1, "Bad parameters");

	WARN_LOG(LOG_sceIo, "sceIoAssign(%s, %s, %s, %s, %08x, %i)", GetCharPointerUnchecked(alias_addr),
		GetCharPointerUnchecked(physical_addr), GetCharPointerUnchecked(filesystem_addr),
		mode == 0 ? "IOASSIGN_RDWR" : mode == 1 ? "IOASSIGN_RDONLY" : "unhandled", arg_addr, argSize);
	return hleNoLog(0);
}

static u32 sceIoUnassign(const char *alias)
{
	(void)alias;
	return hleLogWarning(LOG_sceIo, 0, "UNIMPL");
}

static u32 sceKernelStdin(void)
{
	return hleLogDebug(LOG_sceIo, PSP_STDIN);
}

static u32 sceKernelStdout(void)
{
	return hleLogDebug(LOG_sceIo, PSP_STDOUT);
}

static u32 sceKernelStderr(void)
{
	return hleLogDebug(LOG_sceIo, PSP_STDERR);
}

void ConvertTmToPspDateTime(ScePspDateTime *out, const struct tm *in, int microseconds)
{
	out->year        = in->tm_year + 1900;
	out->month       = in->tm_mon + 1;
	out->day         = in->tm_mday;
	out->hour        = in->tm_hour;
	out->minute      = in->tm_min;
	out->second      = in->tm_sec;
	out->microsecond = microseconds;
}

/* is_fat is whether the file lives on a FAT volume (the memory stick), which changes both the
 * permissions reported and whether st_private means anything. */
static void fill_stat(SceIoStat *stat, const PSPFileInfo *info, bool is_fat)
{
	/* Deliberately no memset: pspautotests io/stat poisons the struct and shows a real PSP writes
	 * only as far as the timestamps - the six st_private words come back exactly as the caller
	 * left them. Clearing the whole struct would destroy 24 bytes the kernel never touches. */
	const bool is_dir = (info->type & FILETYPE_DIRECTORY) != 0;
	const int type    = is_dir ? SCE_STM_FDIR : SCE_STM_FREG;
	const int attr    = is_dir ? TYPE_DIR : TYPE_FILE;

	if (is_fat)
	{
		/* FAT has no permissions of its own, so everything reads back as 0777 - including the
		 * execute bits, which is what Beats needed (issue #14812). Clearing the write bits is
		 * the read-only attribute, and that shows up in st_attr too. */
		const bool read_only = (info->access & 0222) == 0;

		stat->st_mode = type | (read_only ? 0555 : 0777);
		stat->st_attr = attr | (read_only ? 0x01 : 0x00);
	}
	else
	{
		stat->st_mode = type | info->access;
		stat->st_attr = attr;
	}
	stat->st_size = info->size;
	ConvertTmToPspDateTime(&stat->st_a_time, &info->atime, info->atimeUs);
	ConvertTmToPspDateTime(&stat->st_c_time, &info->ctime, info->ctimeUs);
	ConvertTmToPspDateTime(&stat->st_m_time, &info->mtime, info->mtimeUs);
	/* st_private[0] carries the LBN on a UMD, which games read to build disc0:/sce_lbn paths -
	 * see umd/raw_access. On the memory stick a real PSP leaves it alone entirely. */
	if (!is_fat)
		stat->st_private[0] = info->startSector;
}

/* For a path that isn't in memory. Not tested on the PSP. */
static u32 no_path(void)
{
	return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND, "nullptr file not found");
}

static u32 sceIoGetstat(const char *filename, u32 addr)
{
	/* TODO: Improve timing (although this seems normally slow..) */
	const int usec = 1000;
	SceIoStat *stat;
	const char *rest;
	PSPFileInfo info;

	if (!filename)
		return no_path();

	/* A real PSP refuses to stat the root of a volume - io/stat records sceIoGetstat("ms0:/")
	 * coming back as an invalid argument rather than describing the directory. */
	rest = strchr(filename, ':');
	if (rest)
	{
		rest++;
		while (*rest == '/')
			rest++;
		if (*rest == '\0')
			return hleDelayResult(hleLogWarning(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT, "volume root"), "io getstat", usec);
	}

	if (!pspfs_info(filename, &info))
		return hleDelayResult(hleLogWarning(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND, "FILE NOT FOUND"), "io getstat", usec);
	stat = GUEST_PTR(SceIoStat, addr);
	if (!stat)
		return hleDelayResult(hleLogError(LOG_sceIo, -1, "bad address"), "io getstat", usec);
	fill_stat(stat, &info, (pspfs_flags(filename) & FS_FLAG_SIMULATE_FAT32) != 0);
	return hleDelayResult(hleLogDebug(LOG_sceIo, 0, "sector = %08x", info.startSector), "io getstat", usec);
}

static u32 sceIoChstat(const char *filename, u32 iostatptr, u32 changebits)
{
	const SceIoStat *stat = GUEST_PTR(SceIoStat, iostatptr);

	if (!stat || !filename)
		return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT, "bad address");

	/* On a FAT volume the write bits in st_mode and the 0x01 bit in st_attr are two views of the
	 * same read-only flag: io/stat/readonly records that setting either one produces both, and
	 * that it's reversible. Anything else in the struct is still ignored. */
	if (changebits & (SCE_CST_MODE | SCE_CST_ATTR))
	{
		/* The attribute wins if both were asked for, since it names the flag directly. */
		const bool writable = (changebits & SCE_CST_ATTR) ? (stat->st_attr & 0x01) == 0 : (stat->st_mode & 0222) != 0;

		/* Nothing to be done on a host that can't express it, or a read-only filesystem.
		 * Hardware would have succeeded, so don't fail the call. */
		if (!pspfs_set_writable(filename, writable))
			WARN_LOG(LOG_sceIo, "sceIoChstat: could not make %s %s", filename, writable ? "writable" : "read-only");
	}
	if (changebits & SCE_CST_SIZE)
		ERROR_LOG(LOG_sceIo, "sceIoChstat: change size requested");
	if (changebits & SCE_CST_CT)
		ERROR_LOG(LOG_sceIo, "sceIoChstat: change creation time requested");
	if (changebits & SCE_CST_AT)
		ERROR_LOG(LOG_sceIo, "sceIoChstat: change access time requested");
	if (changebits & SCE_CST_MT)
		ERROR_LOG(LOG_sceIo, "sceIoChstat: change modification time to %04d-%02d-%02d requested", stat->st_m_time.year, stat->st_m_time.month, stat->st_m_time.day);
	if (changebits & SCE_CST_PRVT)
		ERROR_LOG(LOG_sceIo, "sceIoChstat: change private data requested");
	return hleNoLog(0);
}

static u32 npdrm_read(FileNode *f, u8 *data, int size)
{
	PGD_DESC *pgd = f->pgd;
	u32 block, offset, remain;

	if (!pgd)
	{
		/* Without the key it is read as it is. */
		DEBUG_LOG(LOG_IO, "npdrmRead: pgdInfo is null for file %s, reading as non-encrypted", f->path);
		return (u32)pspfs_read(f->handle, data, size, NULL);
	}

	block  = pgd->file_offset / pgd->block_size;
	offset = pgd->file_offset % pgd->block_size;
	if (size > (int)pgd->data_size)
		size = (int)pgd->data_size;

	for (remain = size; remain != 0; )
	{
		u32 count = pgd->block_size - offset;

		if (count > remain)
			count = remain;
		if (pgd->current_block != block)
		{
			pspfs_seek(f->handle, (s32)(pgd->data_offset + block * pgd->block_size), FILEMOVE_BEGIN);
			pspfs_read(f->handle, pgd->block_buf, pgd->block_size, NULL);
			pgd_decrypt_block(pgd, block);
			pgd->current_block = block;
		}
		memcpy(data, pgd->block_buf + offset, count);
		data             += count;
		remain           -= count;
		pgd->file_offset += count;
		block++;
		offset = 0;
	}
	return size;
}

/* With dispatch suspended, a call fails in the driver when it tries to wait. The memory stick driver
 * returns SCE_KERNEL_ERROR_CAN_NOT_WAIT, while usbhostfs (host0: under PSPLink, what homebrew
 * developers run from) returns -1, which is what host0: does here too. */
static u32 dispatch_disabled_error(const char *filename)
{
	return pspfs_is_host(filename) ? (u32)-1 : SCE_KERNEL_ERROR_CAN_NOT_WAIT;
}

int __IoOpenDelayUs(const char *filename)
{
	/* UMD: Speed varies from 1-6ms.
	 * Card: Path depth matters, but typically between 10-13ms on a standard Pro Duo. */
	return (pspfs_flags(filename) & FS_FLAG_UMD) ? 4000 : 10000;
}

int __IoReadDelayUs(int size)
{
	int us;

	if (psp_compat_flags()->ForceUMDReadSpeed || config_io_timing() == IOTIMING_UMDSLOWREALISTIC)
		us = (int)(size / 4.2);
	else
		us = size / 100;
	return us > 100 ? us : 100;
}

/* False if the result comes later. */
static bool io_read(int *result, int id, u32 data_addr, int size, int *us)
{
	FileNode *f;
	u8 *data;
	u32 valid;
	u32 bytes;
	u32 error;

	/* Low estimate, may be improved later from the ReadFile result. */
	*us = __IoReadDelayUs(size);

	if (id == PSP_STDIN)
	{
		DEBUG_LOG(LOG_sceIo, "sceIoRead STDIN");
		*result = 0;
		return true;
	}

	f = get_fd(id, &error);
	if (!f)
		*result = (int)error;
	else if (async_busy(f))
		*result = (int)SCE_KERNEL_ERROR_ASYNC_BUSY;
	else if (!(f->openMode & FILEACCESS_READ))
		*result = (int)SCE_KERNEL_ERROR_BADF;
	else if (size < 0)
		*result = (int)SCE_KERNEL_ERROR_ILLEGAL_ADDR;
	else if (!IsValidAddress(data_addr))
		/* TODO: For some combinations of bad pointer + size, SCE_KERNEL_ERROR_ILLEGAL_ADDR.
		 * Seems like only for kernel RAM.  For most cases, it really is -1. */
		*result = size != 0 ? -1 : 0;
	else
	{
		data  = GetPointerWriteUnchecked(data_addr);
		valid = ClampValidSizeAt(data_addr, size);
		bytes = valid;
		/* A whole disc is read by the sector. */
		if (pspfs_dev_type(f->handle) & PSP_DEV_BLOCK)
		{
			const u32 room = ClampValidSizeAt(data_addr, 0x10000000) / BLOCK_DEVICE_SECTOR;

			valid = (u32)size < room ? (u32)size : room;
			bytes = valid * BLOCK_DEVICE_SECTOR;
		}
		/* The host doesn't read into pages that are protected, nor do the workers fill them. */
		PrepareVideoMemoryAccess(data_addr, bytes);
		if (f->npdrm)
			*result = (int)npdrm_read(f, data, valid);
		else if (__KernelIsDispatchEnabled() && size > 0 && can_defer(f->handle))
		{
			int usec = 0;
			u32 read;
			const s64 length = pspfs_start_read(f->handle, data, valid, &usec, &read);
			io_result_t *r   = add_result(f->handle, length, usec, data_addr);

			r->read  = read;
			r->bytes = bytes;
			return false;
		}
		else
			*result = (int)pspfs_read(f->handle, data, valid, io_timing() == IOTIMING_REALISTIC ? us : NULL);
		mips_invalidate_icache(data_addr, bytes);
	}
	return true;
}

static u32 sceIoRead(int id, u32 data_addr, int size)
{
	int result;
	int us;
	u32 error;
	FileNode *f = get_fd(id, &error);

	if (!f)
		return hleLogError(LOG_sceIo, error, "bad file descriptor");
	if (id > 2)
	{
		if (async_busy(f))
			return hleLogWarning(LOG_sceIo, SCE_KERNEL_ERROR_ASYNC_BUSY, "async busy");
		if (!__KernelIsDispatchEnabled())
			return hleLogError(LOG_sceIo, dispatch_disabled_error(f->path), "dispatch disabled");
		if (__IsInInterrupt())
			return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ILLEGAL_CONTEXT, "inside interrupt");
	}

	if (!io_read(&result, id, data_addr, size, &us))
		return wait_for_result(f, id, us, "io read");
	if (result >= 0)
		return hleDelayResult(hleLogDebug(LOG_sceIo, result), "io read", us);
	return hleLogWarning(LOG_ME, result, "error %08x", result);
}

static u32 sceIoReadAsync(int id, u32 data_addr, int size)
{
	u32 result;
	FileNode *f = begin_async(id, &result);

	if (!f)
		return result;
	asyncParams[id].op         = ASYNC_READ;
	asyncParams[id].u.std.addr = data_addr;
	asyncParams[id].u.std.size = size;
	start_async_thread(id, f);
	return hleLogDebug(LOG_sceIo, 0);
}

/* BEL and other characters that a log shouldn't have. */
#define IS_BAD_CHAR(c) ((signed char)(c) < 32 && (c) != 10 && (c) != 13)

/* What the program wrote to stdout, stderr or a tty goes in the log, without the newline at the
 * end, since the log adds one. */
static void write_to_log(const char *text, u32 valid, int size, const char *name)
{
	char *copy = NULL;
	int length = size <= 0 ? 0 : (int)valid;
	int i      = 0;

	if (!GENERIC_LOG_ENABLED(LOG_Printf, INFO_LEVEL))
		return;
	if (length > 0 && text[length - 1] == '\n')
		length--;
	while (i < length && !IS_BAD_CHAR(text[i]))
		i++;
	if (i < length)
	{
		copy = (char *)pool_alloc(length);
		if (!copy)
			return;
		memcpy(copy, text, length);
		for (; i < length; i++)
			if (IS_BAD_CHAR(copy[i]))
				copy[i] = ' ';
		text = copy;
	}
	INFO_LOG(LOG_Printf, "%s: %.*s", name, length, length > 0 ? text : "");
	pool_free(copy);
}

/* False if the result comes later. */
static bool io_write(int *result, int id, u32 data_addr, int size, int *us)
{
	const u8 *data  = GetPointerOrException(data_addr);
	const u32 valid = data ? ClampValidSizeAt(data_addr, size) : 0;
	FileNode *f;
	u32 error;

	PrepareVideoMemoryAccess(data_addr, valid);
	/* Low estimate. */
	*us = size / 100;
	if (*us < 100)
		*us = 100;

	/* Let's handle stdout/stderr specially. */
	if (id == PSP_STDOUT || id == PSP_STDERR)
	{
		write_to_log((const char *)data, valid, size, id == PSP_STDOUT ? "stdout" : "stderr");
		*result = (int)valid;
		return true;
	}

	f = get_fd(id, &error);
	if (!f)
	{
		ERROR_LOG(LOG_sceIo, "sceIoWrite ERROR: no file open");
		*result = (int)error;
	}
	else if (async_busy(f))
		*result = (int)SCE_KERNEL_ERROR_ASYNC_BUSY;
	else if (!(f->openMode & FILEACCESS_WRITE))
		*result = (int)SCE_KERNEL_ERROR_BADF;
	else if (size < 0)
		*result = (int)SCE_KERNEL_ERROR_ILLEGAL_ADDR;
	else if (f->isTTY)
	{
		write_to_log((const char *)data, valid, size, "tty");
		*result = (int)valid;
	}
	else if (__KernelIsDispatchEnabled() && size > 0 && can_defer(f->handle))
	{
		add_result(f->handle, pspfs_write(f->handle, data, valid), 0, 0);
		return false;
	}
	else
		*result = (int)pspfs_write(f->handle, data, valid);
	return true;
}

static u32 sceIoWrite(int id, u32 data_addr, int size)
{
	int result;
	int us;
	u32 error;
	FileNode *f = get_fd(id, &error);

	if (id > 2 && f)
	{
		if (!__KernelIsDispatchEnabled())
			return hleLogError(LOG_sceIo, dispatch_disabled_error(f->path), "dispatch disabled");
		if (__IsInInterrupt())
			return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ILLEGAL_CONTEXT, "inside interrupt");
	}

	if (!io_write(&result, id, data_addr, size, &us))
		return wait_for_result(f, id, us, "io write");
	if (result < 0)
		return hleLogWarning(LOG_sceIo, result, "%08x", result);
	if (!__KernelIsDispatchEnabled())
		return hleLogDebug(LOG_sceIo, result);
	/* If we wrote to stdout, return an error (even though we did log it) rather than delaying.
	 * On actual hardware, it would just return this... we just want the log output. */
	if (__IsInInterrupt())
		return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ILLEGAL_CONTEXT);
	/* A write to stdout or stderr doesn't give up the CPU (pspautotests threads/scheduling/dispatch). */
	if (id <= 2)
		return hleLogDebug(LOG_sceIo, result);
	return hleDelayResult(hleLogDebug(LOG_sceIo, result), "io write", us);
}

static u32 sceIoWriteAsync(int id, u32 data_addr, int size)
{
	u32 result;
	FileNode *f = begin_async(id, &result);

	if (!f)
		return result;
	asyncParams[id].op         = ASYNC_WRITE;
	asyncParams[id].u.std.addr = data_addr;
	asyncParams[id].u.std.size = size;
	start_async_thread(id, f);
	return hleLogDebug(LOG_sceIo, 0);
}

static u32 sceIoGetDevType(int id)
{
	u32 error;
	const FileNode *f;

	if (id == PSP_STDOUT || id == PSP_STDERR || id == PSP_STDIN)
		return hleLogDebug(LOG_sceIo, PSP_DEV_FILE);

	f = get_fd(id, &error);
	if (!f)
	{
		ERROR_LOG(LOG_sceIo, "sceIoGetDevType: unknown id %d", id);
		return hleNoLog(SCE_KERNEL_ERROR_BADF);
	}
	/* TODO: When would this return PSP_DEV_TYPE_ALIAS? */
	WARN_LOG(LOG_sceIo, "sceIoGetDevType(%d - %s)", id, f->path);
	return hleNoLog(f->isTTY ? PSP_DEV_FILE : pspfs_dev_type(f->handle) & PSP_DEV_EMU_MASK);
}

static u32 sceIoCancel(int id)
{
	u32 error;

	/* It seems like this is unsupported for UMDs and memory sticks, based on tests. */
	if (get_fd(id, &error))
		return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_UNSUP, "unimplemented or unsupported");
	return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_BADF, "invalid fd");
}

static u32 npdrm_lseek(FileNode *f, s32 where, FileMove whence)
{
	PGD_DESC *pgd = f->pgd;
	u32 pos;

	if (!pgd)
		return (u32)pspfs_seek(f->handle, where, whence);
	if (whence == FILEMOVE_BEGIN)
		pos = where;
	else if (whence == FILEMOVE_CURRENT)
		pos = pgd->file_offset + where;
	else
		pos = pgd->data_size + where;
	if (pos > pgd->data_size)
		return -EINVAL;

	pgd->file_offset = pos;
	pspfs_seek(f->handle, (s32)(pgd->data_offset + (pos & ~(pgd->block_size - 1))), whence);
	return pos;
}

/* Where that would be, or an error below 0. */
static s64 seek_target(FileNode *f, s64 offset, int whence, FileMove *move)
{
	s64 pos;

	switch (whence)
	{
	case 0:
		*move = FILEMOVE_BEGIN;
		pos   = offset;
		break;
	case 1:
		*move = FILEMOVE_CURRENT;
		pos   = pspfs_tell(f->handle) + offset;
		break;
	case 2:
		*move = FILEMOVE_END;
		pos   = file_info(f)->size + offset;
		break;
	default:
		*move = FILEMOVE_BEGIN;
		return (s32)SCE_KERNEL_ERROR_INVAL;
	}
	/* Yes, -1 is the correct return code for this case. */
	return pos < 0 ? -1 : pos;
}

static s64 io_lseek(int id, s64 offset, int whence)
{
	FileMove move;
	s64 pos;
	u32 error;
	FileNode *f = get_fd(id, &error);

	if (!f)
		return (s32)error;
	if (async_busy(f))
	{
		WARN_LOG(LOG_sceIo, "sceIoLseek*(%d, %llx, %i): async busy", id, (unsigned long long)offset, whence);
		return (s64)SCE_KERNEL_ERROR_ASYNC_BUSY;
	}
	pos = seek_target(f, offset, whence, &move);
	if (f->npdrm)
		return npdrm_lseek(f, (s32)offset, move);
	if (pos < 0)
		return pos;
	return pspfs_seek(f->handle, (s32)offset, move);
}

static s64 sceIoLseek(int id, s64 offset, int whence)
{
	const s64 result = io_lseek(id, offset, whence);

	if (result >= 0 || result == -1)
	{
		/* Educated guess at timing. */
		hleEatCycles(1400);
		hleReSchedule("io seek");
		DEBUG_LOG(LOG_sceIo, "%lld=sceIoLseek(%d, %llx, %i)", (long long)result, id, (unsigned long long)offset, whence);
		return (s64)hleNoLog64((u64)result);
	}
	return (s32)hleLogError(LOG_sceIo, (u32)result, "bad file descriptor");
}

static u32 sceIoLseek32(int id, int offset, int whence)
{
	const s32 result = (s32)io_lseek(id, offset, whence);

	if (result >= 0 || result == -1)
	{
		/* Educated guess at timing. */
		hleEatCycles(1400);
		hleReSchedule("io seek");
		return hleLogDebug(LOG_sceIo, result);
	}
	return hleLogError(LOG_sceIo, result, "bad file descriptor");
}

static u32 sceIoLseekAsync(int id, s64 offset, int whence)
{
	u32 result;
	FileNode *f = get_fd(id, &result);

	if (f && (whence < 0 || whence > 2))
		return hleLogWarning(LOG_sceIo, SCE_KERNEL_ERROR_INVAL, "invalid whence");
	f = begin_async(id, &result);
	if (!f)
		return result;
	asyncParams[id].op            = ASYNC_SEEK;
	asyncParams[id].u.seek.pos    = offset;
	asyncParams[id].u.seek.whence = whence;
	start_async_thread(id, f);
	return hleLogDebug(LOG_sceIo, 0);
}

static u32 sceIoLseek32Async(int id, int offset, int whence)
{
	return sceIoLseekAsync(id, offset, whence);
}

/* A file that stands for the path, and isn't open. NULL without room for another. */
static FileNode *new_file(const char *filename)
{
	FileNode *f = (FileNode *)file_create();

	if (!f)
		return NULL;
	f->handle = (u32)-1;
	strlcpy(f->path, filename, sizeof(f->path));
	if (kernel_object_add(&f->base, &kernel_file_type) == 0)
	{
		file_destroy(&f->base);
		return NULL;
	}
	return f;
}

static FileNode *open_file(int *error, const char *filename, int flags)
{
	const char *colon = strchr(filename, ':');
	const bool is_tty = strncasecmp(filename, "tty0:", 5) == 0;
	int access        = FILEACCESS_NONE;
	int handle        = -1;
	FileNode *f;

	if (flags & PSP_O_RDONLY)
		access |= FILEACCESS_READ;
	if (flags & PSP_O_WRONLY)
		access |= FILEACCESS_WRITE;
	if (flags & PSP_O_APPEND)
		access |= FILEACCESS_APPEND;
	if (flags & PSP_O_CREAT)
		access |= FILEACCESS_CREATE;
	if (flags & PSP_O_TRUNC)
		access |= FILEACCESS_TRUNCATE;
	if (flags & PSP_O_EXCL)
		access |= FILEACCESS_EXCL;

	/* Characters FAT can't store make the memory stick driver reject the path outright rather than
	 * report a missing file (utility/savedata/idlist opens a file under "TEST99901A?C"). */
	if (colon && (pspfs_flags(filename) & FS_FLAG_SIMULATE_FAT32) && strpbrk(colon + 1, "?*<>|\""))
	{
		*error = (int)SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT;
		return NULL;
	}

	/* TODO: Technically, tty1, etc. too and space doesn't matter. */
	if (!is_tty)
	{
		handle = pspfs_open(filename, access | FILEACCESS_PPSSPP_QUIET);
		if (handle < 0)
		{
			*error = handle;
			return NULL;
		}
	}

	f = new_file(filename);
	if (!f)
	{
		if (!is_tty)
			pspfs_close(handle);
		*error = (int)SCE_KERNEL_ERROR_NO_MEMORY;
		return NULL;
	}
	*error         = 0;
	f->handle      = handle;
	f->asyncResult = handle;
	f->openMode    = access;
	f->npdrm       = (flags & PSP_O_NPDRM) != 0;
	f->isTTY       = is_tty;
	if (is_tty)
	{
		f->info.access = 0777;
		f->info.exists = true;
		f->infoReady   = true;
	}
	return f;
}

static u32 sceIoOpen(const char *filename, int flags, int mode)
{
	FileNode *f;
	int error;
	int id;

	(void)mode;
	hleEatCycles(18000);

	if (!filename)
		return no_path();
	if (!__KernelIsDispatchEnabled())
	{
		hleEatCycles(48000);
		return hleLogError(LOG_sceIo, dispatch_disabled_error(filename), "dispatch disabled");
	}

	f = open_file(&error, filename, flags);
	if (!f)
	{
		/* TODO: Timing is not accurate. */
		if (error == (int)SCE_KERNEL_ERROR_NOCWD)
			return hleDelayResult(hleLogError(LOG_sceIo, error, "no current working directory"), "file opened", 10000);
		if (error == (int)SCE_KERNEL_ERROR_NODEV)
			return hleLogError(LOG_sceIo, error, "device not found");
		if (error == (int)SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND)
		{
			/* UMD: Varies between 5-10ms, could take longer if disc spins up.
			 *      TODO: Bad filename at root (disc0:/no.exist) should take ~200us.
			 * Card: Path depth matters, but typically between 10-13ms on a standard Pro Duo.
			 * TODO: If a UMD and spun down, this can easily take 1s+. */
			const int delay = (pspfs_flags(filename) & FS_FLAG_UMD) ? 6000 : 10000;

			return hleDelayResult(hleLogWarning(LOG_sceIo, error, "file not found"), "file opened", delay);
		}
		return hleDelayResult(hleLogError(LOG_sceIo, error), "file opened", 10000);
	}

	id = alloc_fd(f);
	if (id < 0)
	{
		kernel_object_destroy(f->base.uid, &kernel_file_type);
		return hleDelayResult(hleLogError(LOG_sceIo, id, "out of fds"), "file opened", 1000);
	}
	asyncParams[id].priority = asyncDefaultPriority;
	/* These are fast to open, no delay or even rescheduling happens. */
	if (!f->isTTY && pspfs_has_device(filename) && (pspfs_dev_type(f->handle) & (PSP_DEV_BLOCK | PSP_DEV_EMU_LBN)))
		return hleLogDebug(LOG_sceIo, id);
	return hleDelayResult(hleLogDebug(LOG_sceIo, id), "file opened", __IoOpenDelayUs(filename));
}

static u32 sceIoClose(int id)
{
	/* Timing is not accurate, aiming low for now. */
	return hleDelayResult(hleLogDebug(LOG_sceIo, free_fd(id)), "file closed", 100);
}

static u32 sceIoRemove(const char *filename)
{
	if (!filename)
		return no_path();
	if (!pspfs_exists(filename))
		return hleDelayResult(hleLogWarning(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND), "file removed", 100);

	pspfs_remove(filename);
	/* TODO: This timing isn't necessarily accurate, low end for now. */
	return hleDelayResult(hleLogDebug(LOG_sceIo, 0), "file removed", 100);
}

static u32 sceIoMkdir(const char *dirname, int mode)
{
	(void)mode;
	if (!dirname)
		return no_path();
	/* TODO: Improve timing. */
	if (pspfs_make_dir(dirname))
		return hleDelayResult(hleLogDebug(LOG_sceIo, 0), "mkdir", 1000);
	return hleDelayResult(hleLogWarning(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_FILE_ALREADY_EXISTS), "mkdir", 1000);
}

static u32 sceIoRmdir(const char *dirname)
{
	if (!dirname)
		return no_path();
	/* TODO: Improve timing. */
	if (pspfs_remove_dir(dirname))
		return hleDelayResult(hleLogDebug(LOG_sceIo, 0), "rmdir", 1000);
	return hleDelayResult(hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND), "rmdir", 1000);
}

static u32 sceIoSync(const char *devicename, int flag)
{
	(void)devicename;
	(void)flag;
	return hleLogDebug(LOG_sceIo, 0);
}

/* The devices' own calls. Each returns false if it doesn't know cmd. */

static u32 devctl_ok(void)
{
	return hleLogDebug(LOG_sceIo, 0);
}

static u32 devctl_bad(void)
{
	return hleLogError(LOG_sceIo, SCE_ERROR_MEMSTICK_DEVCTL_BAD_PARAMS);
}

static bool umd_devctl(u32 *result, const char *name, int cmd, u32 argAddr, int argLen, u32 outPtr, int outLen)
{
	const bool has_arg = IsValidAddress(argAddr) && argLen >= 4;

	switch (cmd)
	{
	case 0x01E18030:
		/* Check whether the disc's region matches the console's. Unusually, the answer is the
		 * return value rather than something written to outPtr: 1 matches, 0 doesn't. We have no
		 * notion of a region-locked disc - anything PPSSPP can load is something it should run -
		 * so this always matches. Leaving it unimplemented made the VSH open with "This disc
		 * cannot be started. The region code is not correct." */
		*result = argLen >= 16 ? hleLogDebug(LOG_sceIo, 1, "region matches") : hleLogError(LOG_sceIo, -1, "bad params");
		return true;
	case 0x01F20001:
		/* Get UMD disc type */
		if (!IsValid4AlignedRange(outPtr, 8) || outLen < 8)
			break;
		WriteUnchecked_U32(0x10, outPtr + 4);  /* Always return game disc (if present) */
		*result = devctl_ok();
		return true;
	case 0x01F20002:
		/* Get UMD current LBA */
		if (!IsValid4AlignedRange(outPtr, 4) || outLen < 4)
			break;
		WriteUnchecked_U32(0x10, outPtr);  /* Assume first sector */
		*result = devctl_ok();
		return true;
	case 0x01F20003:
	{
		PSPFileInfo info;

		if (!IsValid4AlignedRange(argAddr, 4) || argLen < 4 || !IsValidRange(outPtr, 4))
			break;
		pspfs_info("umd1:", &info);
		WriteUnchecked_U32((u32)info.size - 1, outPtr);
		*result = devctl_ok();
		return true;
	}
	case 0x01F100A3:
		/* Seek UMD disc (raw) */
		if (!has_arg)
			break;
		*result = hleDelayResult(devctl_ok(), "dev seek", 100);
		return true;
	case 0x01F300A5:
		/* Prepare UMD data into cache and get status */
		if (!has_arg)
			break;
		if (!IsValid4AlignedAddress(outPtr))
		{
			*result = hleLogError(LOG_sceIo, SCE_ERROR_MEMSTICK_DEVCTL_BAD_PARAMS, "bad outptr");
			return true;
		}
		WriteUnchecked_U32(1, outPtr);  /* Status (unitary index of the requested read, greater or equal to 1) */
		*result = devctl_ok();
		return true;
	case 0x01F100A4:
		/* Prepare UMD data into cache. */
	case 0x01F300A7:
		/* Wait for the UMD data cache thread
		 * TODO: Place the calling thread in wait state */
	case 0x01F300A8:
		/* Poll the UMD data cache thread
		 * 0 - UMD data cache thread has finished
		 * 0x10 - UMD data cache thread is waiting
		 * 0x20 - UMD data cache thread is running */
	case 0x01F300A9:
		/* Cancel the UMD data cache thread
		 * TODO: Wake up the thread waiting for the UMD data cache handling. */
		if (!has_arg)
			break;
		*result = devctl_ok();
		return true;
	/* TODO: What do these do?  Seem to require a u32 in, no output. */
	case 0x01F100A6:
	case 0x01F100A8:
	case 0x01F100A9:
		*result = hleLogError(LOG_sceIo, 0, "UNIMPL sceIoDevctl(\"%s\", %08x, %08x, %i, %08x, %i)", name, cmd, argAddr, argLen, outPtr, outLen);
		return true;
	default:
		return false;
	}
	*result = devctl_bad();
	return true;
}

/* The state is what the callback is told at once if there is a card. */
static u32 register_stick_callback(uid_list_t *callbacks, u32 argAddr, int state, const char *what)
{
	const SceUID id = ReadUnchecked_U32(argAddr);

	if (callbacks->count >= MAX_STICK_CALLBACKS || !kernel_object_is(id, &kernel_callback_type))
		return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT);
	uid_list_add(callbacks, id);
	if (MemoryStick_State() == PSP_MEMORYSTICK_STATE_INSERTED)
	{
		/* Only fired immediately if the card is currently inserted.
		 * Values observed:
		 *  * 1 = Memory stick inserted
		 *  * 2 = Memory stick removed
		 *  * 4 = Memory stick mounting? (followed by a 1 about 500ms later) */
		DEBUG_LOG(LOG_sceIo, "sceIoDevctl: %s callback %i registered, notifying immediately", what, id);
		__KernelNotifyCallback(id, state);
	}
	else
		DEBUG_LOG(LOG_sceIo, "sceIoDevctl: %s callback %i registered", what, id);
	return hleNoLog(0);
}

static u32 unregister_stick_callback(uid_list_t *callbacks, u32 argAddr, const char *what)
{
	const SceUID id = ReadUnchecked_U32(argAddr);
	/* We want to only remove one at a time. */
	const int i     = uid_list_find(callbacks, id);

	if (i < 0)
		return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT);
	uid_list_remove_at(callbacks, i);
	return hleLogDebug(LOG_sceIo, 0, "sceIoDevctl: Unregistered %s callback %i", what, id);
}

/* What "ms0:" and "fatms0:" both have. */
static bool stick_devctl(u32 *result, int cmd, u32 argAddr, int argLen, u32 outPtr, int outLen)
{
	if (cmd != 0x02425818 && cmd != 0x02425824)
		return false;
	if (MemoryStick_State() != PSP_MEMORYSTICK_STATE_INSERTED)
	{
		*result = hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_DEVICE_NOT_FOUND);
		return true;
	}

	if (cmd == 0x02425818)
	{
		/* Get MS capacity (fatms0).
		 * TODO: Pretend we have a 2GB memory stick?  Should we check MemoryStick_FreeSpace? */
		if (IsValidRange(argAddr, 4) && argLen >= 4)  /* NOTE: not outPtr */
		{
			DeviceSize *size = GUEST_PTR(DeviceSize, ReadUnchecked_U32(argAddr));

			if (size)
			{
				size->maxClusters  = (u32)((u64)FAKE_FREE_SPACE * 95 / 100 / MEMORY_STICK_SECTOR_SIZE);
				size->freeClusters = size->maxClusters;
				size->maxSectors   = size->maxClusters;
				size->sectorSize   = 0x200;
				size->sectorCount  = MEMORY_STICK_SECTOR_SIZE / 0x200;
			}
			*result = devctl_ok();
		}
		else
			*result = devctl_bad();
	}
	else if (IsValidRange(outPtr, 4) && outLen == 4)
	{
		/* Check if write protected */
		WriteUnchecked_U32(0, outPtr);
		*result = devctl_ok();
	}
	else
		*result = hleLogError(LOG_sceIo, -1, "Failed 0x02425824 fat");
	return true;
}

static bool memstick_devctl(u32 *result, int cmd, u32 argAddr, int argLen, u32 outPtr, int outLen)
{
	switch (cmd)
	{
	case 0x02025801:
		/* Check the MemoryStick's driver status (mscmhc0: only.) */
		if (!IsValidRange(outPtr, 4) || outLen < 4)
			break;
		/* 1 = not inserted (ready), 4 = inserted */
		WriteUnchecked_U32(MemoryStick_State() == PSP_MEMORYSTICK_STATE_INSERTED ? PSP_MEMORYSTICK_STATE_DEVICE_INSERTED : PSP_MEMORYSTICK_STATE_DRIVER_READY, outPtr);
		*result = devctl_ok();
		return true;
	case 0x02015804:
		/* Register MemoryStick's insert/eject callback (mscmhc0) */
		if (!IsValid4AlignedAddress(argAddr) || outPtr != 0 || argLen < 4)
			break;
		*result = register_stick_callback(&stickCallbacks, argAddr, MemoryStick_State(), "Memstick");
		return true;
	case 0x02015805:
		/* Unregister MemoryStick's insert/eject callback (mscmhc0) */
		if (!IsValid4AlignedAddress(argAddr) || argLen < 4)
			break;
		*result = unregister_stick_callback(&stickCallbacks, argAddr, "memstick");
		return true;
	case 0x02025806:
		/* Check if the device is inserted (mscmhc0) */
		if (!IsValid4AlignedAddress(outPtr) || outLen < 4)
			break;
		/* 1 = Inserted, 2 = Not inserted. */
		WriteUnchecked_U32(MemoryStick_State(), outPtr);
		*result = devctl_ok();
		return true;
	case 0x02425856:
		/* Used by VSH, no clue what it should do. Let's just return 0. */
		*result = hleLogError(LOG_sceIo, 0, "Unknown memstick devctl: %08x", cmd);
		return true;
	default:
		return stick_devctl(result, cmd, argAddr, argLen, outPtr, outLen);
	}
	*result = devctl_bad();
	return true;
}

static bool fat_devctl(u32 *result, int cmd, u32 argAddr, int argLen, u32 outPtr, int outLen)
{
	switch (cmd)
	{
	case 0x02415821:
		/* MScmRegisterMSInsertEjectCallback */
		if (argLen >= 4 && IsValidRange(argAddr, argLen))
			*result = register_stick_callback(&stickFatCallbacks, argAddr, MemoryStick_FatState(), "Memstick FAT");
		else
			*result = hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT);
		return true;
	case 0x02415822:
		/* MScmUnregisterMSInsertEjectCallback */
		if (!IsValidRange(argAddr, 4) || argLen < 4)
			return false;
		*result = unregister_stick_callback(&stickFatCallbacks, argAddr, "memstick FAT");
		return true;
	case 0x02415823:
		/* Set FAT as enabled */
		if (IsValidRange(argAddr, 4) && argLen == 4)
		{
			MemoryStick_SetFatState((MemStickFatState)ReadUnchecked_U32(argAddr));
			*result = devctl_ok();
		}
		else
			*result = hleLogError(LOG_sceIo, -1, "Failed 0x02415823 fat");
		return true;
	case 0x02425823:
		/* Check if FAT enabled
		 * If the values added together are >= 0x80000000, or less than outPtr, invalid address. */
		if ((s32)(outPtr + (u32)outLen) < (s32)outPtr)
			*result = hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "sceIoDevctl: fatms0: 0x02425823 command, bad address");
		else if (!IsValidRange(outPtr, 4))
			/* Technically, only checks for NULL, crashes for many bad addresses. */
			*result = hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT, "fatms0: 0x02425823 command, no output address");
		else
		{
			/* Does not care about outLen, even if it's 0.
			 * Note: writes 1 when inserted, 0 when not inserted. */
			WriteUnchecked_U32(MemoryStick_FatState(), outPtr);
			*result = hleDelayResult(devctl_ok(), "check fat state", (int)CYCLES_TO_US(23500));
		}
		return true;
	default:
		/* TODO: 0x0240d81e: Invalidate MS driver file table cache (nop) */
		return stick_devctl(result, cmd, argAddr, argLen, outPtr, outLen);
	}
}

/* Emulator special tricks! */
static u32 emulator_devctl(int cmd, u32 argAddr, int argLen, u32 outPtr)
{
	enum {
		EMULATOR_DEVCTL__GET_HAS_DISPLAY = 1,
		EMULATOR_DEVCTL__SEND_OUTPUT,
		EMULATOR_DEVCTL__IS_EMULATOR,
		EMULATOR_DEVCTL__VERIFY_STATE,

		EMULATOR_DEVCTL__EMIT_SCREENSHOT = 0x20,

		EMULATOR_DEVCTL__TOGGLE_FASTFORWARD = 0x30,
		EMULATOR_DEVCTL__GET_ASPECT_RATIO,
		EMULATOR_DEVCTL__GET_SCALE,
		EMULATOR_DEVCTL__GET_AXIS,
		EMULATOR_DEVCTL__GET_VKEY
	};
	const bool has_out = IsValidRange(outPtr, 4);

	switch (cmd)
	{
	case EMULATOR_DEVCTL__SEND_OUTPUT:
		/* pspautotests: libretro/test/expected.sh looks for this name. */
		if (IsValidRange(argAddr, argLen))
			write_to_log(GetCharPointerUnchecked(argAddr), argLen, argLen, "test");
		return hleNoLog(0);
	case EMULATOR_DEVCTL__IS_EMULATOR:
		if (has_out)
			WriteUnchecked_U32(1, outPtr);
		return devctl_ok();
	case EMULATOR_DEVCTL__GET_ASPECT_RATIO:
		if (has_out)
			WriteUnchecked_Float(480.0f / 272.0f, outPtr);
		return devctl_ok();
	case EMULATOR_DEVCTL__GET_HAS_DISPLAY:
	case EMULATOR_DEVCTL__GET_SCALE:
		/* The window is the frontend's, and the size of it isn't known here. */
		if (has_out)
			WriteUnchecked_U32(0, outPtr);
		return devctl_ok();
	case EMULATOR_DEVCTL__GET_AXIS:
	case EMULATOR_DEVCTL__GET_VKEY:
		/* There is only what the PSP has: no stick or key beyond that is ever moved or down. */
		if (cmd == EMULATOR_DEVCTL__GET_AXIS && has_out && argAddr < EMULATOR_AXES)
			WriteUnchecked_Float(0.0f, outPtr);
		if (cmd == EMULATOR_DEVCTL__GET_VKEY && IsValidAddress(outPtr) && argAddr < EMULATOR_KEYS)
			WriteUnchecked_U8(0, outPtr);
		return devctl_ok();
	case EMULATOR_DEVCTL__VERIFY_STATE:
	case EMULATOR_DEVCTL__EMIT_SCREENSHOT:
	case EMULATOR_DEVCTL__TOGGLE_FASTFORWARD:
		/* The frontend does these. libretro/test/states.sh verifies states. */
		return devctl_ok();
	default:
		return hleLogError(LOG_sceIo, 0, "UNKNOWN PARAMETERS");
	}
}

static u32 sceIoDevctl(const char *name, int cmd, u32 argAddr, int argLen, u32 outPtr, int outLen)
{
	u32 result;

	if (!name)
		return no_path();
	if (strcmp(name, "emulator:"))
		DEBUG_LOG(LOG_sceIo, "sceIoDevctl(\"%s\", %08x, %08x, %i, %08x, %i)", name, cmd, argAddr, argLen, outPtr, outLen);

	if (umd_devctl(&result, name, cmd, argAddr, argLen, outPtr, outLen))
		return result;
	/* This should really send it on to a file system instead. */
	if ((!strcmp(name, "mscmhc0:") || !strcmp(name, "ms0:") || !strcmp(name, "memstick:")) &&
		memstick_devctl(&result, cmd, argAddr, argLen, outPtr, outLen))
		return result;
	if (!strcmp(name, "fatms0:") && fat_devctl(&result, cmd, argAddr, argLen, outPtr, outLen))
		return result;
	if (!strcmp(name, "kemulator:") || !strcmp(name, "emulator:"))
		return emulator_devctl(cmd, argAddr, argLen, outPtr);

	ERROR_LOG(LOG_sceIo, "UNIMPL sceIoDevctl(\"%s\", %08x, %08x, %i, %08x, %i)", name, cmd, argAddr, argLen, outPtr, outLen);
	return hleNoLog(SCE_KERNEL_ERROR_UNSUP);
}

static u32 sceIoRename(const char *from, const char *to)
{
	int result;

	if (!from || !to)
		return no_path();

	/* TODO: Timing isn't terribly accurate.
	 *
	 * sceIoRename doesn't expand wildcards, it refuses them - in either path, and before it
	 * looks at whether anything is actually there. */
	if (strpbrk(from, "*?") || strpbrk(to, "*?"))
		return hleDelayResult(hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT, "wildcard in path"), "file renamed", 1000);
	if (!pspfs_exists(from))
		return hleDelayResult(hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND), "file renamed", 1000);
	/* The PSP won't rename onto something that already exists, and renaming a file onto itself
	 * counts. Host rename() would happily replace the destination. */
	if (pspfs_exists(to))
		return hleDelayResult(hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_FILE_ALREADY_EXISTS, "destination exists"), "file renamed", 1000);

	result = pspfs_rename(from, to);
	/* Renaming across devices is refused up front, without the wait the other errors take. */
	if (result == (int)SCE_KERNEL_ERROR_XDEV)
		return hleLogError(LOG_sceIo, result, "cannot rename across devices");
	if (result < 0)
		WARN_LOG(LOG_sceIo, "Could not move %s to %s", from, to);
	return hleDelayResult(hleLogDebug(LOG_sceIo, result), "file renamed", 1000);
}

static u32 sceIoChdir(const char *dirname)
{
	if (!dirname)
		return no_path();
	return hleLogDebug(LOG_sceIo, pspfs_change_dir(dirname));
}

static int sceIoChangeAsyncPriority(int id, int priority)
{
	u32 error;

	/* priority = -1 is valid, means the current thread's priority */
	if (priority != -1 && (priority < 0x08 || priority > 0x77))
		return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ILLEGAL_PRIORITY, "illegal priority %d", priority);
	if (id == -1)
	{
		asyncDefaultPriority = priority;
		return hleLogDebug(LOG_sceIo, 0);
	}
	if (!get_fd(id, &error))
		return hleLogError(LOG_sceIo, error, "bad file descriptor");

	if (helper_thread_is_running(&asyncThreads[id]))
	{
		if (priority == -1)
			priority = KernelCurThreadPriority();
		helper_thread_set_priority(&asyncThreads[id], priority);
	}
	asyncParams[id].priority = priority;
	return hleLogDebug(LOG_sceIo, 0);
}

static int sceIoCloseAsync(int id)
{
	u32 result;
	FileNode *f = begin_async(id, &result);

	if (!f)
		return result;
	f->closePending    = true;
	asyncParams[id].op = ASYNC_CLOSE;
	start_async_thread(id, f);
	return hleLogDebug(LOG_sceIo, 0);
}

static u32 sceIoSetAsyncCallback(int id, u32 callback, u32 arg)
{
	u32 error;
	FileNode *f = get_fd(id, &error);

	if (!f)
		return hleLogError(LOG_sceIo, error);
	f->callbackID  = callback;
	f->callbackArg = arg;
	return hleLogDebug(LOG_sceIo, 0);
}

static u32 sceIoOpenAsync(const char *filename, int flags, int mode)
{
	IoAsyncParams *params;
	FileNode *f;
	int error;
	int fd;

	hleEatCycles(18000);
	if (!filename)
		return no_path();

	/* TODO: Use an internal method so as not to pollute the log?
	 * Intentionally does not work when interrupts disabled. */
	if (!__KernelIsDispatchEnabled())
	{
		hle_push_call("ThreadManForUser", "sceKernelResumeDispatchThread");
		sceKernelResumeDispatchThread(1);
	}

	f = open_file(&error, filename, flags);
	/* We have to return an fd here, which may have been destroyed when we reach Wait if it failed. */
	if (!f)
	{
		if (error == (int)SCE_KERNEL_ERROR_NODEV)
			return hleLogError(LOG_sceIo, error, "device not found");
		f = new_file(filename);
		if (!f)
			return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_NO_MEMORY);
		f->closePending = true;
	}

	/* We need an fd even for errors, since it's async. */
	fd = alloc_fd(f);
	if (fd < 0)
	{
		kernel_object_destroy(f->base.uid, &kernel_file_type);
		return hleDelayResult(hleLogError(LOG_sceIo, fd, "out of fds"), "file opened", 1000);
	}

	params                      = &asyncParams[fd];
	params->op                  = ASYNC_OPEN;
	params->priority            = asyncDefaultPriority;
	params->u.open.filenameAddr = PARAM(0);
	params->u.open.flags        = flags;
	params->u.open.mode         = mode;
	start_async_thread(fd, f);

	/* This is not necessarily an error, a lot of games check for the presence of files and are fine with no. */
	f->asyncResult = error != 0 ? error : fd;
	if (error != 0)
		return hleLogWarning(LOG_sceIo, fd, "file not found");
	return hleLogDebug(LOG_sceIo, fd);
}

/* Until the operation on the file is done, and then the result goes to the address. */
static void wait_for_async(FileNode *f, u32 address, bool callbacks)
{
	const SceUID thread = __KernelGetCurThread();

	wait_list_insert(&async_waits, &f->waits, f->waits.count, &thread);
	__KernelWaitCurThread(WAITTYPE_ASYNCIO, f->base.uid, address, 0, callbacks, "io waited");
}

static u32 sceIoGetAsyncStat(int id, u32 poll, u32 address)
{
	u32 error;
	FileNode *f = get_fd(id, &error);

	if (!f)
	{
		if (id == 0)
			return hleLogDebug(LOG_sceIo, SCE_KERNEL_ERROR_BADF, "ERROR - sceIoGetAsyncStat with invalid id %d", id);
		return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_BADF, "ERROR - sceIoGetAsyncStat with invalid id %d", id);
	}
	if (__IsInInterrupt())
		return hleLogDebug(LOG_sceIo, SCE_KERNEL_ERROR_ILLEGAL_CONTEXT, "illegal context");
	if (!async_busy(f))
		return hleLogWarning(LOG_sceIo, SCE_KERNEL_ERROR_NOASYNC, "no async pending");
	if (f->pendingAsyncResult && poll)
		return hleLogDebug(LOG_sceIo, 1, "not ready");
	if (!__KernelIsDispatchEnabled())
		return hleLogDebug(LOG_sceIo, SCE_KERNEL_ERROR_CAN_NOT_WAIT, "dispatch disabled");
	if (f->pendingAsyncResult)
	{
		wait_for_async(f, address, false);
		return hleLogDebug(LOG_sceIo, 0, "waiting");
	}
	give_async_result(f, id, address);
	return hleLogDebug(LOG_sceIo, 0, "complete");
}

static int sceIoWaitAsync(int id, u32 address)
{
	u32 error;
	FileNode *f = get_fd(id, &error);

	if (!f)
		return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_BADF, "invalid fd");
	if (__IsInInterrupt())
		return hleLogDebug(LOG_sceIo, SCE_KERNEL_ERROR_ILLEGAL_CONTEXT, "illegal context");
	/* This is normal. */
	if (!async_busy(f))
		return hleLogDebug(LOG_sceIo, SCE_KERNEL_ERROR_NOASYNC, "no async pending");
	if (!__KernelIsDispatchEnabled())
		return hleLogDebug(LOG_sceIo, SCE_KERNEL_ERROR_CAN_NOT_WAIT, "dispatch disabled");
	if (f->pendingAsyncResult)
	{
		wait_for_async(f, address, false);
		return hleLogDebug(LOG_sceIo, 0, "waiting");
	}
	give_async_result(f, id, address);
	return hleLogDebug(LOG_sceIo, 0, "complete");
}

static int sceIoWaitAsyncCB(int id, u32 address)
{
	u32 error;
	FileNode *f = get_fd(id, &error);

	if (!f)
		return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_BADF, "invalid fd");
	if (__IsInInterrupt())
		return hleLogWarning(LOG_sceIo, SCE_KERNEL_ERROR_ILLEGAL_CONTEXT, "illegal context");

	hleCheckCurrentCallbacks();
	if (f->pendingAsyncResult)
	{
		/* TODO: This seems to re-enable dispatch or something? */
		wait_for_async(f, address, true);
		return hleLogDebug(LOG_sceIo, 0, "waiting");
	}
	if (!f->hasAsyncResult)
		return hleLogWarning(LOG_sceIo, SCE_KERNEL_ERROR_NOASYNC, "no async pending");
	give_async_result(f, id, address);
	return hleLogDebug(LOG_sceIo, 0, "complete");
}

static u32 sceIoPollAsync(int id, u32 address)
{
	u32 error;
	FileNode *f = get_fd(id, &error);

	if (!f)
		return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_BADF, "invalid fd");
	if (f->pendingAsyncResult)
		return hleLogVerbose(LOG_sceIo, 1, "not ready");
	if (!f->hasAsyncResult)
		return hleLogDebug(LOG_sceIo, SCE_KERNEL_ERROR_NOASYNC, "no async pending");
	give_async_result(f, id, address);
	return hleLogDebug(LOG_sceIo, 0);
}

/* Directories. */

static KernelObject *dir_create(void)
{
	return (KernelObject *)pool_alloc(sizeof(DirListing));
}

static void dir_destroy(KernelObject *o)
{
	DirListing *dir = (DirListing *)o;

	psp_dir_list_free(&dir->listing);
	pool_free(dir->short_names);
	pool_free(dir);
}

static void dir_do_state(PointerWrap *p, KernelObject *o)
{
	DirListing *dir = (DirListing *)o;

	if (!state_section(p, "DirListing", 1, 1))
		return;
	state_string(p, dir->path, sizeof(dir->path));
	STATE_DO(p, dir->index);
	psp_dir_list_do_state(p, &dir->listing);
	if (state_loading(p) && (dir->index < 0 || dir->index > dir->listing.count))
		dir->index = dir->listing.count;
	state_section_end(p, "DirListing");
}

const kernel_type_t kernel_dir_listing_type = {
	PPSSPP_KERNEL_TMID_DirList, "DirListing", SCE_KERNEL_ERROR_BADF,
	dir_create, dir_destroy, dir_do_state
};

/* The FAT short name for an entry, which games read out of d_private. Derived from the listing
 * rather than stored, so it needs no savestate of its own - it's rebuilt on first use, which
 * includes after loading a state. */
static const char *short_name(DirListing *dir, int i)
{
	if (!dir->short_names)
	{
		dir->short_names = (fat_short_name_t *)pool_alloc(dir->listing.count * sizeof(fat_short_name_t));
		if (dir->short_names && !fat_short_names(dir->listing.entries, dir->listing.count, dir->short_names))
		{
			pool_free(dir->short_names);
			dir->short_names = NULL;
		}
	}
	return dir->short_names ? dir->short_names[i].text : "";
}

/* Games should not be able to find out about these in ms0:/PSP, and nor about a GAME directory in
 * the root, which confuses Wipeout.
 * If we're stripping PSP from the path due to setting a directory named PSP as the memstick root,
 * they will also show up at ms0: which is not ideal. Should find some other way to deal with that. */
static bool is_hidden(const char *name, bool root)
{
	static const char *const hidden[] = {
		"CHEATS", "PPSSPP_STATE", "PLUGINS", "SYSTEM", "SCREENSHOT", "TEXTURES", "DUMP", "SHADERS", "DRIVERS"
	};
	int i;

	for (i = 0; i < (int)ARRAY_SIZE(hidden); i++)
		if (!strcasecmp(name, hidden[i]))
			return true;
	return root && !strcasecmp(name, "GAME");
}

static u32 sceIoDopen(const char *path)
{
	DirListing *dir;
	bool root;

	if (!path)
		return no_path();

	dir = (DirListing *)dir_create();
	if (!dir)
		return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_NO_MEMORY);
	if (!pspfs_list(path, &dir->listing))
	{
		dir_destroy(&dir->base);
		return hleLogWarning(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND);
	}
	strlcpy(dir->path, path, sizeof(dir->path));

	root = !strcmp(path, "ms0:");
	if (root || !strcmp(path, "ms0:/PSP"))
	{
		PSPFileInfo *entries = dir->listing.entries;
		int kept             = 0;
		int i;

		for (i = 0; i < dir->listing.count; i++)
			if (!is_hidden(entries[i].name, root))
				entries[kept++] = entries[i];
		dir->listing.count = kept;
	}

	if (kernel_object_add(&dir->base, &kernel_dir_listing_type) == 0)
	{
		dir_destroy(&dir->base);
		return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_NO_MEMORY);
	}
	/* TODO: The result is delayed only from the memstick, it seems. */
	return hleLogDebug(LOG_sceIo, dir->base.uid);
}

/* With its NUL no more than size bytes. Leaves what comes after it alone. */
static void put_name(u32 address, const char *name, u32 size)
{
	size = ClampValidSizeAt(address, size);
	if (size != 0)
		strlcpy((char *)GetPointerWriteUnchecked(address), name, size);
}

static u32 sceIoDread(int id, u32 dirent_addr)
{
	const PSPFileInfo *info;
	SceIoDirEnt *entry;
	bool is_fat;
	u32 error;
	DirListing *dir = (DirListing *)kernel_object_get(id, &kernel_dir_listing_type, &error);

	if (!dir)
		return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_BADF, "invalid listing");
	entry = GUEST_PTR(SceIoDirEnt, dirent_addr);
	if (!entry)
	{
		Core_MemoryException(dirent_addr, sizeof(SceIoDirEnt), mips_pc(), MEMORY_EXCEPTION_WRITE_BLOCK, "sceIoDread");
		return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "invalid address");
	}

	if (dir->index == dir->listing.count)
	{
		entry->d_name[0] = '\0';
		return hleLogDebug(LOG_sceIo, 0, "end");
	}

	info   = &dir->listing.entries[dir->index];
	is_fat = (pspfs_flags(dir->path) & FS_FLAG_SIMULATE_FAT32) != 0;
	fill_stat(&entry->d_stat, info, is_fat);
	/* All of it is written. */
	strncpy(entry->d_name, info->name, sizeof(entry->d_name) - 1);
	entry->d_name[sizeof(entry->d_name) - 1] = '\0';

	/* Only write d_private for memory stick, for supporting Custom BGM.
	 * ref JPCSP https://code.google.com/p/jpcsp/source/detail?r=3468 */
	if (is_fat && IsValidAddress(entry->d_private))
	{
		const u32 out = entry->d_private;

		if (sceKernelGetCompiledSdkVersion() <= 0x0307FFFF)
		{
			/* d_private is pointing to an area of unknown size
			 * - [0..12] "8.3" file name (null-terminated), could be empty.
			 * - [13..???] long file name (null-terminated) */
			put_name(out, short_name(dir, dir->index), 13);
			put_name(out + 13, entry->d_name, sizeof(entry->d_name));
		}
		else if (IsValidRange(out, 4) && ReadUnchecked_U32(out) >= 1044)
		{
			/* d_private is pointing to an area of total size 1044
			 * - [0..3] size of area
			 * - [4..19] "8.3" file name (null-terminated), could be empty.
			 * - [20..???] long file name (null-terminated) */
			put_name(out + 4, short_name(dir, dir->index), 16);
			put_name(out + 20, entry->d_name, sizeof(entry->d_name));
		}
	}

	/* TODO: Improve timing.  Only happens on the *first* entry read, ms and umd. */
	if (dir->index++ == 0)
		return hleDelayResult(hleLogDebug(LOG_sceIo, 1, "%s", entry->d_name), "readdir", 1000);
	return hleLogDebug(LOG_sceIo, 1, "%s", entry->d_name);
}

static u32 sceIoDclose(int id)
{
	return hleLogDebug(LOG_sceIo, kernel_object_destroy(id, &kernel_dir_listing_type));
}

/* The amctrl.prx DRM: what is read from now on is decrypted. */
static u32 start_decryption(FileNode *f, u32 key_addr, u32 key_size)
{
	static const u8 magic[4] = { 0x00, 0x50, 0x47, 0x44 };
	u8 header[0x90];
	u8 key[16];
	const bool has_key = key_size == 16 && IsValidRange(key_addr, 16);

	if (has_key)
		MemcpyFromGuestUnchecked(key, key_addr, 16);

	INFO_LOG(LOG_sceIo, "ioctl: Decrypting PGD DRM files from '%s'", f->path);
	memset(header, 0, sizeof(header));
	pspfs_seek(f->handle, (s32)f->pgd_offset, FILEMOVE_BEGIN);
	pspfs_read(f->handle, header, sizeof(header), NULL);
	pgd_close(f->pgd);
	f->pgd = pgd_open(header, 2, has_key ? key : NULL);
	if (f->pgd)
	{
		f->npdrm             = true;
		f->pgd->data_offset += f->pgd_offset;
		return 0;
	}

	f->npdrm      = false;
	f->pgd_offset = 0;  /* Reset PGD offset so file can be read as regular file */
	pspfs_seek(f->handle, 0, FILEMOVE_BEGIN);
	if (memcmp(header, magic, sizeof(magic)) == 0)
	{
		/* File is PGD file, but key mismatch */
		ERROR_LOG(LOG_sceIo, "%s is PGD file, but there's likely a key mismatch. Returning error.", f->path);
		return SCE_ERROR_PGD_INVALID_HEADER;
	}
	WARN_LOG(LOG_sceIo, "%s is not an encrypted PGD file as was expected. Proceeding anyway.", f->path);
	return 0;
}

/* It is not allowed to seek past the end of the file with this API. */
static u32 ioctl_seek(FileNode *f, u32 address, u32 size, u32 past_end)
{
	const SeekInfo *seek = GUEST_PTR(SeekInfo, address);
	FileMove move;
	s64 pos;

	/* Even if the size is 4, it still actually reads a 16 byte struct, it seems. */
	if (!seek || size < 4)
		return SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT;
	pos = seek_target(f, seek->offset, seek->whence, &move);
	if (pos < 0 || pos > file_info(f)->size)
		return past_end;
	pspfs_seek(f->handle, (s32)seek->offset, move);
	return 0;
}

static u32 ioctl_read(int id, u32 in, u32 in_size, u32 out, u32 out_size, bool sectors, int *usec)
{
	u32 size;

	if (!IsValidRange(in, 4) || in_size < 4)
		return SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT;
	/* Note that size is specified in sectors, not bytes, for a device. */
	size = ReadUnchecked_U32(in);
	if ((sectors && size == 0) || !IsValidRange(out, size) || size > out_size)
		return SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT;
	/* sceIoRead does its own delaying (and deferring.) */
	*usec = 0;
	hle_push_call("IoFileMgrForUser", "sceIoRead");
	return sceIoRead(id, out, size);
}

static u32 ioctl_put(u32 value, u32 out, u32 out_size)
{
	if (!IsValidRange(out, 4) || out_size < 4)
		return SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT;
	WriteUnchecked_U32(value, out);
	return 0;
}

/* TODO: This kind of stuff should be moved to the file systems and does not belong in this file.
 * Same thing with Devctl. The 0x0102 and 0x0103 ones should not work for umd0:/, ms0:/, etc., and
 * those for sectors only for umd0:/, etc. not for ms0:/ or disc0:/. */
int __IoIoctl(u32 id, u32 cmd, u32 in, u32 in_size, u32 out, u32 out_size, int *usec)
{
	int result;
	u32 error;
	FileNode *f = get_fd(id, &error);

	if (!f)
		return error;
	if (async_busy(f))
	{
		ERROR_LOG(LOG_sceIo, "__IoIoctl: async busy");
		return SCE_KERNEL_ERROR_ASYNC_BUSY;
	}

	/* TODO: Move this into each command, probably? */
	*usec += 100;

	switch (cmd)
	{
	case 0x04100001:
		/* Define decryption key (amctrl.prx DRM) */
		return start_decryption(f, in, in_size);
	case 0x04100002:
		/* Set PGD offset. Called from sceNpDrmEdataSetupKey */
		f->pgd_offset = in;
		return 0;
	case 0x04100010:
		/* Get PGD data size. Called from sceNpDrmEdataGetDataSize */
		return f->pgd ? (int)f->pgd->data_size : (int)file_info(f)->size;
	case 0x01020003:
		/* Get UMD sector size: ISOs always use 2048 sized sectors. */
		INFO_LOG(LOG_sceIo, "sceIoIoctl: Asked for sector size of file %i", id);
		return ioctl_put(2048, out, out_size);
	case 0x01020004:
		/* Get UMD file offset */
		DEBUG_LOG(LOG_sceIo, "sceIoIoctl: Asked for file offset of file %d", id);
		return ioctl_put((u32)pspfs_tell(f->handle), out, out_size);
	case 0x01010005:
		INFO_LOG(LOG_sceIo, "sceIoIoctl: Seek for file %i", id);
		return ioctl_seek(f, in, in_size, SCE_KERNEL_ERROR_ERRNO_IO_ERROR);
	case 0x01020006:
		/* Get UMD file start sector. */
		INFO_LOG(LOG_sceIo, "sceIoIoctl: Asked for start sector of file %i", id);
		return ioctl_put(file_info(f)->startSector, out, out_size);
	case 0x01020007:
		/* Get UMD file size in bytes. */
		INFO_LOG(LOG_sceIo, "sceIoIoctl: Asked for size of file %i", id);
		if (!IsValid4AlignedRange(out, 8))
			return SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT;
		WriteUnchecked_U64(file_info(f)->size, out);
		return 0;
	case 0x01030008:
		/* Read from UMD file. */
		INFO_LOG(LOG_sceIo, "sceIoIoctl: Read from file %i", id);
		return ioctl_read(id, in, in_size, out, out_size, false, usec);
	case 0x01d20001:
		/* Get current sector seek pos from UMD device file. */
		INFO_LOG(LOG_sceIo, "sceIoIoctl: Sector tell from file %i", id);
		return ioctl_put((u32)pspfs_tell(f->handle), out, out_size);
	case 0x01f30003:
		/* Read raw sectors from UMD device file. */
		INFO_LOG(LOG_sceIo, "sceIoIoctl: Sector read from file %i", id);
		return ioctl_read(id, in, in_size, out, out_size, true, usec);
	case 0x01f100a6:
		/* Seek by sector in UMD device file. */
		INFO_LOG(LOG_sceIo, "sceIoIoctl: Sector seek for file %i", id);
		*usec += 15000;  /* Fantasy Golf Pangya Portable(KS) needs a delay over 15000us. */
		return ioctl_seek(f, in, in_size, SCE_KERNEL_ERROR_ERRNO_INVALID_FILE_SIZE);
	default:
		result = pspfs_ioctl(f->handle, cmd, out, out_size);
		if (result == (int)SCE_KERNEL_ERROR_ERRNO_FUNCTION_NOT_SUPPORTED)
			ERROR_LOG(LOG_sceIo, "UNIMPL 0=sceIoIoctl id: %08x, cmd %08x, indataPtr %08x, inlen %08x, outdataPtr %08x, outLen %08x", id, cmd, in, in_size, out, out_size);
		return result;
	}
}

static u32 sceIoIoctl(u32 id, u32 cmd, u32 in, u32 in_size, u32 out, u32 out_size)
{
	int usec         = 0;
	const u32 result = hleLogDebugOrError(LOG_sceIo, __IoIoctl(id, cmd, in, in_size, out, out_size, &usec));

	return usec != 0 ? hleDelayResult(result, "io ctrl command", usec) : result;
}

static u32 sceIoIoctlAsync(u32 id, u32 cmd, u32 in, u32 in_size, u32 out, u32 out_size)
{
	IoAsyncParams *params;
	u32 result;
	FileNode *f = begin_async(id, &result);

	if (!f)
		return result;
	params                  = &asyncParams[id];
	params->op              = ASYNC_IOCTL;
	params->u.ioctl.cmd     = cmd;
	params->u.ioctl.inAddr  = in;
	params->u.ioctl.inSize  = in_size;
	params->u.ioctl.outAddr = out;
	params->u.ioctl.outSize = out_size;
	start_async_thread(id, f);
	return hleLogDebug(LOG_sceIo, 0);
}

static u32 sceIoGetFdList(u32 out, int size, u32 count_addr)
{
	int count = 0;
	int fd;

	WARN_LOG(LOG_sceIo, "sceIoGetFdList(%08x, %i, %08x)", out, size, count_addr);

	for (fd = 0; fd < PSP_COUNT_FDS; fd++)
	{
		/* Always have the first three.
		 * TODO: Technically it seems like these are fixed ids > PSP_COUNT_FDS. */
		if (fd >= PSP_MIN_FD && fds[fd] == 0)
			continue;
		if (count < size && IsValidRange(out + count * 4, 4))
			WriteUnchecked_U32(fd, out + count * 4);
		count++;
	}

	if (IsValidRange(count_addr, 4))
		WriteUnchecked_U32(count, count_addr);
	return hleNoLog(count >= size ? size : count);
}

/* Presumably lets you hook up stderr to a MsgPipe. */
static u32 sceKernelRegisterStderrPipe(u32 msgPipeUID)
{
	ERROR_LOG(LOG_sceIo, "UNIMPL sceKernelRegisterStderrPipe(%08x)", msgPipeUID);
	return hleNoLog(0);
}

static u32 sceKernelRegisterStdoutPipe(u32 msgPipeUID)
{
	ERROR_LOG(LOG_sceIo, "UNIMPL sceKernelRegisterStdoutPipe(%08x)", msgPipeUID);
	return hleNoLog(0);
}

/* See notes on timing in sceIoOpen. */
static int async_open_delay(const FileNode *f, u32 filename_addr)
{
	const char *filename;
	bool umd;

	if (!IsValidNullTerminatedString(filename_addr))
	{
		ERROR_LOG(LOG_sceIo, "Bad pointer to filename %08x", filename_addr);
		return 80;
	}
	filename = GetCharPointerUnchecked(filename_addr);
	umd      = (pspfs_flags(filename) & FS_FLAG_UMD) != 0;
	if (!pspfs_has_device(filename))
		return 80;
	if (f->asyncResult == (int)SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND)
		return umd ? 6000 : 10000;
	/* These are fast to open, no delay or even rescheduling happens. */
	if (pspfs_dev_type(f->handle) & (PSP_DEV_BLOCK | PSP_DEV_EMU_LBN))
		return 80;
	return umd ? 4000 : 10000;
}

/* What the thread of an async operation runs. */
static int IoAsyncFinish(int id)
{
	IoAsyncParams *params;
	int result;
	int us = 0;
	u32 error;
	FileNode *f = get_fd(id, &error);

	if (!f)
		return hleLogError(LOG_sceIo, error, "bad file descriptor");

	/* Reset this so the Io funcs don't reject the request. */
	f->pendingAsyncResult = false;
	/* Reset the PC back so we will run again on resume. */
	mips_set_pc(asyncThreads[id].entry);

	params = &asyncParams[id];
	switch (params->op)
	{
	case ASYNC_READ:
		if (io_read(&result, id, params->u.std.addr, params->u.std.size, &us))
			f->asyncResult = result;
		break;
	case ASYNC_WRITE:
		if (io_write(&result, id, params->u.std.addr, params->u.std.size, &us))
			f->asyncResult = result;
		break;
	case ASYNC_SEEK:
		f->asyncResult = io_lseek(id, params->u.seek.pos, params->u.seek.whence);
		/* Educated guess at timing. */
		us = 100;
		break;
	case ASYNC_OPEN:
		us = async_open_delay(f, params->u.open.filenameAddr);
		break;
	case ASYNC_CLOSE:
		/* CLOSE shouldn't have a delay. See #12549. */
		f->asyncResult = 0;
		break;
	case ASYNC_IOCTL:
		/* __IoIoctl will add 100. */
		f->asyncResult = __IoIoctl(id, params->u.ioctl.cmd, params->u.ioctl.inAddr, params->u.ioctl.inSize, params->u.ioctl.outAddr, params->u.ioctl.outSize, &us);
		break;
	default:
		ERROR_LOG(LOG_sceIo, "Unknown async op %d", params->op);
		break;
	}

	schedule_async(f, id, us);
	__KernelWaitCurThread(WAITTYPE_ASYNCIO, id, 0, 0, false, "async io");
	hleSkipDeadbeef();

	params->op = ASYNC_NONE;
	return hleLogDebug(LOG_sceIo, 0);
}

HLE_WRAP1(HLE_RET, sceIoDopen, S)
HLE_WRAP2(HLE_RET, sceIoDread, N, N)
HLE_WRAP1(HLE_RET, sceIoDclose, N)
HLE_WRAP6(HLE_RET, sceIoIoctlAsync, N, N, N, N, N, N)
HLE_WRAP6(HLE_RET, sceIoIoctl, N, N, N, N, N, N)
HLE_WRAP2(HLE_RET, sceIoGetstat, S, N)
HLE_WRAP3(HLE_RET, sceIoChstat, S, N, N)
HLE_WRAP1(HLE_RET, sceIoChdir, S)
HLE_WRAP1(HLE_RET, sceIoGetDevType, N)
HLE_WRAP6(HLE_RET, sceIoAssign, N, N, N, N, N, N)
HLE_WRAP1(HLE_RET, sceIoCancel, N)
HLE_WRAP2(HLE_RET, sceIoChangeAsyncPriority, N, N)
HLE_WRAP1(HLE_RET, sceIoClose, N)
HLE_WRAP1(HLE_RET, sceIoCloseAsync, N)
HLE_WRAP6(HLE_RET, sceIoDevctl, S, N, N, N, N, N)
HLE_WRAP3(HLE_RET, sceIoGetAsyncStat, N, N, N)
static void Wrap_sceIoLseek(void)
{
	RETURN64(sceIoLseek(PARAM(0), (s64)PARAM64(2), PARAM(4)));
}

HLE_WRAP3(HLE_RET, sceIoLseek32, N, N, N)
HLE_WRAP3(HLE_RET, sceIoLseek32Async, N, N, N)
static void Wrap_sceIoLseekAsync(void)
{
	RETURN(sceIoLseekAsync(PARAM(0), (s64)PARAM64(2), PARAM(4)));
}

HLE_WRAP3(HLE_RET, sceIoOpen, S, N, N)
HLE_WRAP3(HLE_RET, sceIoOpenAsync, S, N, N)
HLE_WRAP2(HLE_RET, sceIoMkdir, S, N)
HLE_WRAP2(HLE_RET, sceIoPollAsync, N, N)
HLE_WRAP3(HLE_RET, sceIoRead, N, N, N)
HLE_WRAP3(HLE_RET, sceIoReadAsync, N, N, N)
HLE_WRAP1(HLE_RET, sceIoRemove, S)
HLE_WRAP2(HLE_RET, sceIoRename, S, S)
HLE_WRAP1(HLE_RET, sceIoRmdir, S)
HLE_WRAP3(HLE_RET, sceIoSetAsyncCallback, N, N, N)
HLE_WRAP2(HLE_RET, sceIoSync, S, N)
HLE_WRAP1(HLE_RET, sceIoUnassign, S)
HLE_WRAP3(HLE_RET, sceIoWrite, N, N, N)
HLE_WRAP3(HLE_RET, sceIoWriteAsync, N, N, N)
HLE_WRAP2(HLE_RET, sceIoWaitAsyncCB, N, N)
HLE_WRAP2(HLE_RET, sceIoWaitAsync, N, N)
HLE_WRAP3(HLE_RET, sceIoGetFdList, N, N, N)
HLE_WRAP1(HLE_RET, IoAsyncFinish, N)
HLE_WRAP0(HLE_RET, sceKernelStdin)
HLE_WRAP0(HLE_RET, sceKernelStdout)
HLE_WRAP0(HLE_RET, sceKernelStderr)
HLE_WRAP1(HLE_RET, sceKernelRegisterStdoutPipe, N)
HLE_WRAP1(HLE_RET, sceKernelRegisterStderrPipe, N)

static const HLEFunction IoFileMgrForUser[] = {
	{ 0xB29DDF9C, Wrap_sceIoDopen,               "sceIoDopen",               'i', "s",      0,                    0 },
	{ 0xE3EB004C, Wrap_sceIoDread,               "sceIoDread",               'i', "ix",     0,                    0 },
	{ 0xEB092469, Wrap_sceIoDclose,              "sceIoDclose",              'i', "i",      0,                    0 },
	{ 0xE95A012B, Wrap_sceIoIoctlAsync,          "sceIoIoctlAsync",          'i', "ixpipi", 0,                    0 },
	{ 0x63632449, Wrap_sceIoIoctl,               "sceIoIoctl",               'i', "ixpipi", 0,                    0 },
	{ 0xACE946E8, Wrap_sceIoGetstat,             "sceIoGetstat",             'i', "sx",     0,                    0 },
	{ 0xB8A740F4, Wrap_sceIoChstat,              "sceIoChstat",              'i', "sxx",    0,                    0 },
	{ 0x55F4717D, Wrap_sceIoChdir,               "sceIoChdir",               'i', "s",      0,                    0 },
	{ 0x08BD7374, Wrap_sceIoGetDevType,          "sceIoGetDevType",          'x', "i",      0,                    0 },
	{ 0xB2A628C1, Wrap_sceIoAssign,              "sceIoAssign",              'i', "sssixi", 0,                    0 },
	{ 0xE8BC6571, Wrap_sceIoCancel,              "sceIoCancel",              'i', "i",      0,                    0 },
	{ 0xB293727F, Wrap_sceIoChangeAsyncPriority, "sceIoChangeAsyncPriority", 'i', "ix",     0,                    0 },
	{ 0x810C4BC3, Wrap_sceIoClose,               "sceIoClose",               'i', "i",      0,                    0 },
	{ 0xFF5940B6, Wrap_sceIoCloseAsync,          "sceIoCloseAsync",          'i', "i",      0,                    0 },
	{ 0x54F5FB11, Wrap_sceIoDevctl,              "sceIoDevctl",              'i', "sxpipi", 0,                    0 },
	{ 0xCB05F8D6, Wrap_sceIoGetAsyncStat,        "sceIoGetAsyncStat",        'i', "iiP",    0,                    0 },
	{ 0x27EB27B8, Wrap_sceIoLseek,               "sceIoLseek",               'I', "iIi",    0,                    0 },
	{ 0x68963324, Wrap_sceIoLseek32,             "sceIoLseek32",             'i', "iii",    0,                    0 },
	{ 0x1B385D8F, Wrap_sceIoLseek32Async,        "sceIoLseek32Async",        'i', "iii",    0,                    0 },
	{ 0x71B19E77, Wrap_sceIoLseekAsync,          "sceIoLseekAsync",          'i', "iIi",    0,                    0 },
	{ 0x109F50BC, Wrap_sceIoOpen,                "sceIoOpen",                'i', "sii",    HLE_NOT_IN_INTERRUPT, 0 },
	{ 0x89AA9906, Wrap_sceIoOpenAsync,           "sceIoOpenAsync",           'i', "sii",    0,                    0 },
	{ 0x06A70004, Wrap_sceIoMkdir,               "sceIoMkdir",               'i', "si",     0,                    0 },
	{ 0x3251EA56, Wrap_sceIoPollAsync,           "sceIoPollAsync",           'i', "iP",     0,                    0 },
	{ 0x6A638D83, Wrap_sceIoRead,                "sceIoRead",                'i', "ixi",    0,                    0 },
	{ 0xA0B5A7C2, Wrap_sceIoReadAsync,           "sceIoReadAsync",           'i', "ixi",    0,                    0 },
	{ 0xF27A9C51, Wrap_sceIoRemove,              "sceIoRemove",              'i', "s",      0,                    0 },
	{ 0x779103A0, Wrap_sceIoRename,              "sceIoRename",              'i', "ss",     0,                    0 },
	{ 0x1117C65F, Wrap_sceIoRmdir,               "sceIoRmdir",               'i', "s",      0,                    0 },
	{ 0xA12A0514, Wrap_sceIoSetAsyncCallback,    "sceIoSetAsyncCallback",    'i', "ixx",    0,                    0 },
	{ 0xAB96437F, Wrap_sceIoSync,                "sceIoSync",                'i', "si",     0,                    0 },
	{ 0x6D08A871, Wrap_sceIoUnassign,            "sceIoUnassign",            'i', "s",      0,                    0 },
	{ 0x42EC03AC, Wrap_sceIoWrite,               "sceIoWrite",               'i', "ixi",    0,                    0 },
	{ 0x0FACAB19, Wrap_sceIoWriteAsync,          "sceIoWriteAsync",          'i', "ixi",    0,                    0 },
	{ 0x35DBD746, Wrap_sceIoWaitAsyncCB,         "sceIoWaitAsyncCB",         'i', "iP",     0,                    0 },
	{ 0xE23EEC33, Wrap_sceIoWaitAsync,           "sceIoWaitAsync",           'i', "iP",     0,                    0 },
	{ 0x5C2BE2CC, Wrap_sceIoGetFdList,           "sceIoGetFdList",           'i', "xip",    0,                    0 },
	{ 0x13370001, Wrap_IoAsyncFinish,            "__IoAsyncFinish",          'i', "i",      0,                    0 }
};

void Register_IoFileMgrForUser(void)
{
	RegisterHLEModule("IoFileMgrForUser", ARRAY_SIZE(IoFileMgrForUser), IoFileMgrForUser);
}

static const HLEFunction IoFileMgrForKernel[] = {
	{ 0xA905B705, NULL,                  "sceIoCloseAll",        '?', "",       0,                  0 },
	{ 0x411106BA, NULL,                  "sceIoGetThreadCwd",    '?', "",       0,                  0 },
	{ 0xCB0A151F, NULL,                  "sceIoChangeThreadCwd", '?', "",       0,                  0 },
	{ 0x8E982A74, NULL,                  "sceIoAddDrv",          '?', "",       0,                  0 },
	{ 0xC7F35804, NULL,                  "sceIoDelDrv",          '?', "",       0,                  0 },
	{ 0x3C54E908, NULL,                  "sceIoReopen",          '?', "",       0,                  0 },
	{ 0xB29DDF9C, Wrap_sceIoDopen,       "sceIoDopen",           'i', "s",      HLE_KERNEL_SYSCALL, 0 },
	{ 0xE3EB004C, Wrap_sceIoDread,       "sceIoDread",           'i', "ix",     HLE_KERNEL_SYSCALL, 0 },
	{ 0xEB092469, Wrap_sceIoDclose,      "sceIoDclose",          'i', "i",      HLE_KERNEL_SYSCALL, 0 },
	{ 0x109F50BC, Wrap_sceIoOpen,        "sceIoOpen",            'i', "sii",    HLE_KERNEL_SYSCALL, 0 },
	{ 0x6A638D83, Wrap_sceIoRead,        "sceIoRead",            'i', "ixi",    HLE_KERNEL_SYSCALL, 0 },
	{ 0x42EC03AC, Wrap_sceIoWrite,       "sceIoWrite",           'i', "ixi",    HLE_KERNEL_SYSCALL, 0 },
	{ 0x68963324, Wrap_sceIoLseek32,     "sceIoLseek32",         'i', "iii",    HLE_KERNEL_SYSCALL, 0 },
	{ 0x27EB27B8, Wrap_sceIoLseek,       "sceIoLseek",           'I', "iIi",    HLE_KERNEL_SYSCALL, 0 },
	{ 0x810C4BC3, Wrap_sceIoClose,       "sceIoClose",           'i', "i",      HLE_KERNEL_SYSCALL, 0 },
	{ 0x779103A0, Wrap_sceIoRename,      "sceIoRename",          'i', "ss",     HLE_KERNEL_SYSCALL, 0 },
	{ 0xF27A9C51, Wrap_sceIoRemove,      "sceIoRemove",          'i', "s",      HLE_KERNEL_SYSCALL, 0 },
	{ 0x55F4717D, Wrap_sceIoChdir,       "sceIoChdir",           'i', "s",      HLE_KERNEL_SYSCALL, 0 },
	{ 0x06A70004, Wrap_sceIoMkdir,       "sceIoMkdir",           'i', "si",     HLE_KERNEL_SYSCALL, 0 },
	{ 0x1117C65F, Wrap_sceIoRmdir,       "sceIoRmdir",           'i', "s",      HLE_KERNEL_SYSCALL, 0 },
	{ 0x54F5FB11, Wrap_sceIoDevctl,      "sceIoDevctl",          'i', "sxpipi", HLE_KERNEL_SYSCALL, 0 },
	{ 0x63632449, Wrap_sceIoIoctl,       "sceIoIoctl",           'i', "ixpipi", HLE_KERNEL_SYSCALL, 0 },
	{ 0xAB96437F, Wrap_sceIoSync,        "sceIoSync",            'i', "si",     HLE_KERNEL_SYSCALL, 0 },
	{ 0xB2A628C1, Wrap_sceIoAssign,      "sceIoAssign",          'i', "sssixi", HLE_KERNEL_SYSCALL, 0 },
	{ 0x6D08A871, Wrap_sceIoUnassign,    "sceIoUnassign",        'i', "s",      HLE_KERNEL_SYSCALL, 0 },
	{ 0xACE946E8, Wrap_sceIoGetstat,     "sceIoGetstat",         'i', "sx",     HLE_KERNEL_SYSCALL, 0 },
	{ 0xB8A740F4, Wrap_sceIoChstat,      "sceIoChstat",          'i', "sxx",    HLE_KERNEL_SYSCALL, 0 },
	{ 0xA0B5A7C2, Wrap_sceIoReadAsync,   "sceIoReadAsync",       'i', "ixi",    HLE_KERNEL_SYSCALL, 0 },
	{ 0x3251EA56, Wrap_sceIoPollAsync,   "sceIoPollAsync",       'i', "iP",     HLE_KERNEL_SYSCALL, 0 },
	{ 0xE23EEC33, Wrap_sceIoWaitAsync,   "sceIoWaitAsync",       'i', "iP",     HLE_KERNEL_SYSCALL, 0 },
	{ 0x35DBD746, Wrap_sceIoWaitAsyncCB, "sceIoWaitAsyncCB",     'i', "iP",     HLE_KERNEL_SYSCALL, 0 },
	{ 0xBD17474F, NULL,                  "sceIoGetIobUserLevel", '?', "",       0,                  0 },
	{ 0x76DA16E3, NULL,                  "sceIoTerminateFd",     '?', "",       0,                  0 }
};

void Register_IoFileMgrForKernel(void)
{
	RegisterHLEModule("IoFileMgrForKernel", ARRAY_SIZE(IoFileMgrForKernel), IoFileMgrForKernel);
}

static const HLEFunction StdioForUser[] = {
	{ 0x172D316E, Wrap_sceKernelStdin,              "sceKernelStdin",              'i', "",  0, 0 },
	{ 0xA6BAB2E9, Wrap_sceKernelStdout,             "sceKernelStdout",             'i', "",  0, 0 },
	{ 0xF78BA90A, Wrap_sceKernelStderr,             "sceKernelStderr",             'i', "",  0, 0 },
	{ 0x432D8F5C, Wrap_sceKernelRegisterStdoutPipe, "sceKernelRegisterStdoutPipe", 'i', "x", 0, 0 },
	{ 0x6F797E03, Wrap_sceKernelRegisterStderrPipe, "sceKernelRegisterStderrPipe", 'i', "x", 0, 0 },
	{ 0xA46785C9, NULL,                             "sceKernelStdioSendChar",      '?', "",  0, 0 },
	{ 0x0CBB0571, NULL,                             "sceKernelStdioLseek",         '?', "",  0, 0 },
	{ 0x3054D478, NULL,                             "sceKernelStdioRead",          '?', "",  0, 0 },
	{ 0xA3B931DB, NULL,                             "sceKernelStdioWrite",         '?', "",  0, 0 },
	{ 0x924ABA61, NULL,                             "sceKernelStdioOpen",          '?', "",  0, 0 },
	{ 0x9D061C19, NULL,                             "sceKernelStdioClose",         '?', "",  0, 0 }
};

void Register_StdioForUser(void)
{
	RegisterHLEModule("StdioForUser", ARRAY_SIZE(StdioForUser), StdioForUser);
}

static const HLEFunction StdioForKernel[] = {
	{ 0x98220F3E, NULL,                 "sceKernelStdoutReopen", '?', "", 0,                  0 },
	{ 0xFB5380C5, NULL,                 "sceKernelStderrReopen", '?', "", 0,                  0 },
	{ 0xCAB439DF, NULL,                 "printf",                '?', "", 0,                  0 },
	{ 0x2CCF071A, NULL,                 "fdprintf",              '?', "", 0,                  0 },
	{ 0xD97C8CB9, NULL,                 "puts",                  '?', "", 0,                  0 },
	{ 0x172D316E, NULL,                 "sceKernelStdin",        '?', "", 0,                  0 },
	{ 0xA6BAB2E9, Wrap_sceKernelStdout, "sceKernelStdout",       'i', "", HLE_KERNEL_SYSCALL, 0 },
	{ 0xF78BA90A, NULL,                 "sceKernelStderr",       '?', "", 0,                  0 }
};

void Register_StdioForKernel(void)
{
	RegisterHLEModule("StdioForKernel", ARRAY_SIZE(StdioForKernel), StdioForKernel);
}
