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

#include <retro_posix_source.h>

#include <stdio.h>
#include <string.h>

#include "Common/Data/Collections/Pool.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/KernelWait.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/sceKernelMsgPipe.h"

/* The waiting threads are first in, first out unless one of the THPRI is there. */
#define SCE_KERNEL_MPA_THPRI_S  0x0100
#define SCE_KERNEL_MPA_THPRI_R  0x1000
#define SCE_KERNEL_MPA_HIGHMEM  0x4000
#define SCE_KERNEL_MPA_KNOWN    (SCE_KERNEL_MPA_THPRI_S | SCE_KERNEL_MPA_THPRI_R | SCE_KERNEL_MPA_HIGHMEM)

#define SCE_KERNEL_MPW_FULL 0
#define SCE_KERNEL_MPW_ASAP 1

#define MSGPIPE_WAIT_VALUE_SEND 0
#define MSGPIPE_WAIT_VALUE_RECV 1

typedef struct
{
	u32 size;
	char name[KERNELOBJECT_MAX_NAME_LENGTH + 1];
	u32 attr;
	s32 bufSize;
	s32 freeSize;
	s32 numSendWaitThreads;
	s32 numReceiveWaitThreads;
} NativeMsgPipe;

typedef struct
{
	SceUID threadID;
	u32 bufAddr;
	u32 bufSize;
	/* Free space at the end for receive, valid/free to read bytes from end for send. */
	u32 freeSize;
	s32 waitMode;
	u32 transferredBytes;    /* where in the guest's memory */
	u64 pausedTimeout;
} MsgPipeWaitingThread;

typedef struct
{
	KernelObject base;
	NativeMsgPipe nmp;
	wait_list_t senders;
	wait_list_t receivers;
	u32 buffer;
} MsgPipe;

/* What a system call asks for. */
typedef struct
{
	u32 addr;
	u32 size;
	int mode;
	u32 result_addr;
	bool poll;
	/* Out: */
	bool resched;
	bool wait;
} transfer_t;

static const wait_kind_t send_waits = {
	WAITTYPE_MSGPIPE, &kernel_msg_pipe_type, offsetof(MsgPipe, senders), sizeof(MsgPipeWaitingThread), offsetof(MsgPipeWaitingThread, pausedTimeout), true
};

static const wait_kind_t receive_waits = {
	WAITTYPE_MSGPIPE, &kernel_msg_pipe_type, offsetof(MsgPipe, receivers), sizeof(MsgPipeWaitingThread), offsetof(MsgPipeWaitingThread, pausedTimeout), true
};

static KernelObject *msg_pipe_create(void)
{
	return (KernelObject *)pool_alloc(sizeof(MsgPipe));
}

static void msg_pipe_destroy(KernelObject *o)
{
	MsgPipe *m = (MsgPipe *)o;

	if (m->buffer != 0)
	{
		BlockAllocator *alloc = BlockAllocatorFromAddr(m->buffer);

		if (alloc)
			block_free(alloc, m->buffer);
	}
	wait_list_free(&m->senders);
	wait_list_free(&m->receivers);
	pool_free(m);
}

static void msg_pipe_do_state(PointerWrap *p, KernelObject *o)
{
	MsgPipe *m = (MsgPipe *)o;

	if (!state_section(p, "MsgPipe", 1, 1))
		return;
	STATE_DO(p, m->nmp);
	wait_list_do_state_waiting(p, &send_waits, &m->senders);
	wait_list_do_state_waiting(p, &receive_waits, &m->receivers);
	wait_list_do_state_paused(p, &send_waits, &m->senders);
	wait_list_do_state_paused(p, &receive_waits, &m->receivers);
	STATE_DO(p, m->buffer);
	state_section_end(p, "MsgPipe");
}

const kernel_type_t kernel_msg_pipe_type = {
	SCE_KERNEL_TMID_Mpipe, "MsgPipe", SCE_KERNEL_ERROR_UNKNOWN_MPPID, msg_pipe_create, msg_pipe_destroy, msg_pipe_do_state
};

static MsgPipe *get_msg_pipe(SceUID id, u32 *error)
{
	return (MsgPipe *)kernel_object_get(id, &kernel_msg_pipe_type, error);
}

static u32 used_size(const MsgPipe *m)
{
	return (u32)(m->nmp.bufSize - m->nmp.freeSize);
}

static u32 smaller(u32 a, u32 b)
{
	return a < b ? a : b;
}

static MsgPipeWaitingThread *first_sender(const MsgPipe *m)
{
	return m->senders.count > 0 ? (MsgPipeWaitingThread *)wait_list_at(&send_waits, &m->senders, 0) : NULL;
}

static MsgPipeWaitingThread *first_receiver(const MsgPipe *m)
{
	return m->receivers.count > 0 ? (MsgPipeWaitingThread *)wait_list_at(&receive_waits, &m->receivers, 0) : NULL;
}

static void complete(const MsgPipe *m, const MsgPipeWaitingThread *thread, int result)
{
	if (wait_verify(thread->threadID, WAITTYPE_MSGPIPE, m->base.uid))
		wait_resume(thread->threadID, result);
}

static bool is_done(const MsgPipeWaitingThread *thread)
{
	return thread->waitMode == SCE_KERNEL_MPW_ASAP || thread->freeSize == 0;
}

static void count_transferred(MsgPipeWaitingThread *thread, u32 len)
{
	thread->freeSize -= len;
	if (IsValidRange(thread->transferredBytes, 4))
		WriteUnchecked_U32(ReadUnchecked_U32(thread->transferredBytes) + len, thread->transferredBytes);
}

static void read_from_sender(MsgPipeWaitingThread *thread, u32 destPtr, u32 len)
{
	MemcpyGuest(destPtr, thread->bufAddr + thread->bufSize - thread->freeSize, len);
	count_transferred(thread, len);
}

static void write_to_receiver(MsgPipeWaitingThread *thread, u32 srcPtr, u32 len)
{
	MemcpyGuest(thread->bufAddr + thread->bufSize - thread->freeSize, srcPtr, len);
	count_transferred(thread, len);
}

/* These also clean up any not waiting at the same time. */
static void sort_senders(MsgPipe *m)
{
	wait_list_cleanup(&send_waits, &m->senders, m->base.uid);
	if ((m->nmp.attr & SCE_KERNEL_MPA_THPRI_S) != 0)
		wait_list_sort(&send_waits, &m->senders);
}

static void sort_receivers(MsgPipe *m)
{
	wait_list_cleanup(&receive_waits, &m->receivers, m->base.uid);
	if ((m->nmp.attr & SCE_KERNEL_MPA_THPRI_R) != 0)
		wait_list_sort(&receive_waits, &m->receivers);
}

/* Adds the running thread, with what is left of its transfer. */
static void add_waiter(const wait_kind_t *kind, wait_list_t *list, transfer_t *t, u32 addr, u32 size)
{
	MsgPipeWaitingThread thread;

	memset(&thread, 0, sizeof(thread));
	thread.threadID         = __KernelGetCurThread();
	thread.bufAddr          = addr;
	thread.bufSize          = size;
	thread.freeSize         = size;
	thread.waitMode         = t->mode;
	thread.transferredBytes = t->result_addr;
	/* Start out with 0 transferred bytes while waiting.
	 * TODO: for receive, it might be a different (partial) number. */
	if (IsValidRange(t->result_addr, 4))
		WriteUnchecked_U32(0, t->result_addr);
	wait_list_insert(kind, list, list->count, &thread);
	t->wait = true;
}

/* Takes bytes out of the start of the buffer, and moves the rest there. */
static void drop_front(MsgPipe *m, u32 bytes)
{
	u8 *ptr = GetPointerWriteOrException(m->buffer);

	m->nmp.freeSize += bytes;
	if (ptr)
		memmove(ptr, ptr + bytes, used_size(m));
}

/* These two move data between the waiting threads and the buffer until nothing more fits, only where
 * there is a buffer (otherwise, data is copied directly to the threads.) True if any thread woke. */
static bool check_senders(MsgPipe *m);

static bool check_receivers(MsgPipe *m)
{
	bool woke  = false;
	bool freed = false;
	MsgPipeWaitingThread *thread;

	sort_receivers(m);
	while (used_size(m) > 0 && (thread = first_receiver(m)) != NULL)
	{
		/* Receive as much as possible, even if it's not enough to wake up. */
		const u32 bytes = smaller(thread->freeSize, used_size(m));

		write_to_receiver(thread, m->buffer, bytes);
		drop_front(m, bytes);
		freed = true;

		/* Stop at the first that can't wake up. */
		if (!is_done(thread))
			break;
		complete(m, thread, 0);
		wait_list_remove(&receive_waits, &m->receivers, 0);
		woke = true;
	}

	if (freed && check_senders(m))
		woke = true;
	return woke;
}

static bool check_senders(MsgPipe *m)
{
	bool woke   = false;
	bool filled = false;
	MsgPipeWaitingThread *thread;

	sort_senders(m);
	while (m->nmp.freeSize > 0 && (thread = first_sender(m)) != NULL)
	{
		const u32 bytes = smaller(thread->freeSize, (u32)m->nmp.freeSize);

		read_from_sender(thread, m->buffer + used_size(m), bytes);
		m->nmp.freeSize -= bytes;
		filled = true;

		/* Unlike receives, we don't do partial sends.  Stop at first blocked thread. */
		if (!is_done(thread))
			break;
		complete(m, thread, 0);
		wait_list_remove(&send_waits, &m->senders, 0);
		woke = true;
	}

	if (filled && check_receivers(m))
		woke = true;
	return woke;
}

/* Whether it has to go on until more was transferred. */
static bool unsatisfied(const transfer_t *t, u32 addr, u32 left)
{
	return left != 0 && (t->mode != SCE_KERNEL_MPW_ASAP || addr == t->addr);
}

static int finish_transfer(const transfer_t *t, u32 addr, int result)
{
	if (IsValid4AlignedAddress(t->result_addr))
		WriteUnchecked_U32(addr - t->addr, t->result_addr);
	return result;
}

/* Without a buffer, data goes from thread to thread and all operations wait. */
static int send_unbuffered(MsgPipe *m, transfer_t *t)
{
	u32 addr = t->addr;
	u32 left = t->size;
	MsgPipeWaitingThread *thread;

	sort_receivers(m);
	while (left != 0 && (thread = first_receiver(m)) != NULL)
	{
		const u32 bytes = smaller(thread->freeSize, left);

		if (bytes > 0)
		{
			write_to_receiver(thread, addr, bytes);
			left -= bytes;
			addr += bytes;
		}
		if (is_done(thread))
		{
			complete(m, thread, 0);
			wait_list_remove(&receive_waits, &m->receivers, 0);
			t->resched = true;
		}
	}

	if (unsatisfied(t, addr, left))
	{
		if (!t->poll)
		{
			add_waiter(&send_waits, &m->senders, t, addr, left);
			return 0;
		}
		/* Generally, result is not updated in this case.  But for a 0 size buffer in ASAP mode, it is. */
		return t->mode == SCE_KERNEL_MPW_ASAP ? finish_transfer(t, addr, SCE_KERNEL_ERROR_MPP_FULL) : (int)SCE_KERNEL_ERROR_MPP_FULL;
	}
	return finish_transfer(t, addr, 0);
}

static int send_data(MsgPipe *m, transfer_t *t)
{
	u32 bytes = 0;

	if (m->nmp.bufSize == 0)
		return send_unbuffered(m, t);

	if (t->size > (u32)m->nmp.bufSize)
	{
		ERROR_LOG(LOG_sceKernel, "__KernelSendMsgPipe(%d): size %d too large for buffer", m->base.uid, t->size);
		return SCE_KERNEL_ERROR_ILLEGAL_SIZE;
	}

	/* If others are already waiting, space or not, we have to get in line. */
	sort_senders(m);
	if (m->senders.count == 0)
	{
		if (t->size <= (u32)m->nmp.freeSize)
			bytes = t->size;
		else if (t->mode == SCE_KERNEL_MPW_ASAP)
			bytes = m->nmp.freeSize;
	}

	if (bytes != 0)
	{
		MemcpyGuest(m->buffer + used_size(m), t->addr, bytes);
		m->nmp.freeSize -= bytes;
		if (check_receivers(m))
			t->resched = true;
	}
	else if (t->size != 0)
	{
		if (t->poll)
			return SCE_KERNEL_ERROR_MPP_FULL;
		add_waiter(&send_waits, &m->senders, t, t->addr, t->size);
		return 0;
	}

	/* We didn't wait, so update the number of bytes transferred now. */
	return finish_transfer(t, t->addr + bytes, 0);
}

static int receive_unbuffered(MsgPipe *m, transfer_t *t)
{
	u32 addr = t->addr;
	u32 left = t->size;
	MsgPipeWaitingThread *thread;

	/* While there are still threads that wait to send. */
	sort_senders(m);
	while (left != 0 && (thread = first_sender(m)) != NULL)
	{
		/* For send threads, "freeSize" is "free to be read". */
		const u32 bytes = smaller(thread->freeSize, left);

		if (bytes > 0)
		{
			read_from_sender(thread, addr, bytes);
			left -= bytes;
			addr += bytes;
		}
		if (is_done(thread))
		{
			complete(m, thread, 0);
			wait_list_remove(&send_waits, &m->senders, 0);
			t->resched = true;
		}
	}

	if (unsatisfied(t, addr, left))
	{
		if (!t->poll)
		{
			add_waiter(&receive_waits, &m->receivers, t, addr, left);
			return 0;
		}
		return t->mode == SCE_KERNEL_MPW_ASAP ? finish_transfer(t, addr, SCE_KERNEL_ERROR_MPP_EMPTY) : (int)SCE_KERNEL_ERROR_MPP_EMPTY;
	}
	return finish_transfer(t, addr, 0);
}

static int receive_data(MsgPipe *m, transfer_t *t)
{
	u32 addr = t->addr;
	u32 left = t->size;

	if (m->nmp.bufSize == 0)
		return receive_unbuffered(m, t);

	if (left > (u32)m->nmp.bufSize)
	{
		ERROR_LOG(LOG_sceKernel, "__KernelReceiveMsgPipe(%d): size %d too large for buffer", m->base.uid, left);
		return SCE_KERNEL_ERROR_ILLEGAL_SIZE;
	}

	while (left != 0 && used_size(m) > 0)
	{
		const u32 bytes = smaller(left, used_size(m));

		MemcpyGuest(addr, m->buffer, bytes);
		drop_front(m, bytes);
		addr += bytes;
		left -= bytes;
		check_senders(m);
	}

	if (unsatisfied(t, addr, left))
	{
		if (t->poll)
			return SCE_KERNEL_ERROR_MPP_EMPTY;
		add_waiter(&receive_waits, &m->receivers, t, addr, left);
		return 0;
	}
	return finish_transfer(t, addr, 0);
}

static void reschedule(bool callbacks, const char *reason)
{
	if (callbacks)
		hle_reschedule_callbacks(reason);
	else
		hleReSchedule(reason);
}

/* Goes on with a wait after a callback. It is added to the list again if it isn't done. */
static bool resume_wait(MsgPipe *m, const MsgPipeWaitingThread *thread, bool sending, bool *woke)
{
	transfer_t t;
	int result;

	if (!wait_verify(thread->threadID, WAITTYPE_MSGPIPE, m->base.uid))
		return true;

	memset(&t, 0, sizeof(t));
	t.addr        = thread->bufAddr;
	t.size        = thread->bufSize;
	t.mode        = thread->waitMode;
	t.result_addr = thread->transferredBytes;

	result = sending ? send_data(m, &t) : receive_data(m, &t);
	if (t.resched)
		reschedule(true, sending ? "msgpipe data sent" : "msgpipe data received");

	/* Could not wake up.  May have transferred some. */
	if (t.wait)
		return false;

	complete(m, thread, result);
	*woke = true;
	return true;
}

static bool resume_send(KernelObject *o, void *waiter, int result, bool *woke)
{
	(void)result;
	return resume_wait((MsgPipe *)o, (const MsgPipeWaitingThread *)waiter, true, woke);
}

static bool resume_receive(KernelObject *o, void *waiter, int result, bool *woke)
{
	(void)result;
	return resume_wait((MsgPipe *)o, (const MsgPipeWaitingThread *)waiter, false, woke);
}

static void msg_pipe_begin_callback(SceUID threadID, SceUID prevCallbackId)
{
	u32 error;
	const bool sending = __KernelGetWaitValue(threadID, &error) == MSGPIPE_WAIT_VALUE_SEND;
	const char *name   = sending ? "sceKernelSendMsgPipeCB" : "sceKernelReceiveMsgPipeCB";

	switch (wait_begin_callback(sending ? &send_waits : &receive_waits, threadID, prevCallbackId))
	{
	case WAIT_CB_SUCCESS:
		DEBUG_LOG(LOG_sceKernel, "%s: Suspending wait for callback", name);
		break;
	case WAIT_CB_BAD_WAIT_DATA:
		ERROR_LOG(LOG_sceKernel, "%s: wait not found to pause for callback", name);
		break;
	default:
		WARN_LOG(LOG_sceKernel, "%s: beginning callback with bad wait id?", name);
		break;
	}
}

static void msg_pipe_end_callback(SceUID threadID, SceUID prevCallbackId)
{
	u32 error;
	const bool sending      = __KernelGetWaitValue(threadID, &error) == MSGPIPE_WAIT_VALUE_SEND;
	const SceUID uid        = __KernelGetWaitID(threadID, WAITTYPE_MSGPIPE, &error);
	const wait_kind_t *kind = sending ? &send_waits : &receive_waits;
	MsgPipe *m;

	switch (wait_end_callback(kind, threadID, prevCallbackId, sending ? resume_send : resume_receive))
	{
	case WAIT_CB_RESUMED_WAIT:
		DEBUG_LOG(LOG_sceKernel, "%s: Resuming wait from callback", sending ? "sceKernelSendMsgPipeCB" : "sceKernelReceiveMsgPipeCB");
		break;
	case WAIT_CB_TIMED_OUT:
		/* It was re-added to the the waiting threads list, but it timed out.  Let's remove it. */
		m = get_msg_pipe(uid, &error);
		if (m)
			wait_list_remove_thread(kind, sending ? &m->senders : &m->receivers, threadID);
		break;
	default:
		break;
	}
}

static void msg_pipe_timeout(u64 userdata, int cyclesLate)
{
	(void)cyclesLate;
	wait_timed_out(&send_waits, (SceUID)userdata);
}

void __KernelMsgPipeInit(void)
{
	__KernelRegisterWaitTypeFuncs(WAITTYPE_MSGPIPE, msg_pipe_begin_callback, msg_pipe_end_callback, msg_pipe_timeout);
}

void __KernelMsgPipeDoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceKernelMsgPipe", 1, 2);

	if (!ver)
		return;
	if (ver < 2)
	{
		int oldTimeoutEvent = -1;

		STATE_DO(p, oldTimeoutEvent);
		__KernelRestoreOldWaitTimeoutEvent(oldTimeoutEvent, "MsgPipeTimeout");
	}
	state_section_end(p, "sceKernelMsgPipe");
}

int sceKernelCreateMsgPipe(const char *name, int partition, u32 attr, u32 size, u32 optionsPtr)
{
	BlockAllocator *allocator;
	u32 memBlockPtr = 0;
	MsgPipe *m;
	SceUID id;

	if (!name)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY, "invalid name");
	/* Only partitions 1-6 exist. sysmem/partitions and its kernel-mode twin record 7 and up
	 * coming back ILLEGAL_ARGUMENT from both privilege levels; what privilege changes is the
	 * permission check below, not the range. */
	if (partition < 1 || partition > 6)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT, "invalid partition %d", partition);

	allocator = BlockAllocatorFromID(partition);
	if (!allocator)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_PERM, "invalid partition %d", partition);

	if ((attr & ~SCE_KERNEL_MPA_KNOWN) >= 0x100)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ATTR, "invalid attr parameter: %08x", attr);

	if (size != 0)
	{
		/* We ignore the upalign to 256. */
		u32 allocSize = size;
		char tag[32];

		snprintf(tag, sizeof(tag), "MsgPipe/%s", name);
		memBlockPtr = block_alloc(allocator, &allocSize, (attr & SCE_KERNEL_MPA_HIGHMEM) != 0, tag);
		if (memBlockPtr == (u32)-1)
			return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY, "failed to allocate %i bytes for buffer", size);
	}

	m = (MsgPipe *)msg_pipe_create();
	if (!m)
	{
		if (memBlockPtr != 0)
			block_free(allocator, memBlockPtr);
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY);
	}
	id = kernel_object_add(&m->base, &kernel_msg_pipe_type);

	m->nmp.size = sizeof(m->nmp);
	strncpy(m->nmp.name, name, KERNELOBJECT_MAX_NAME_LENGTH);
	m->nmp.attr     = attr;
	m->nmp.bufSize  = size;
	m->nmp.freeSize = size;
	m->buffer       = memBlockPtr;

	DEBUG_LOG(LOG_sceKernel, "%d=sceKernelCreateMsgPipe(%s, part=%d, attr=%08x, size=%d, opt=%08x)", id, name, partition, attr, size, optionsPtr);

	if (optionsPtr != 0 && IsValid4AlignedAddress(optionsPtr))
	{
		const u32 optionsSize = ReadUnchecked_U32(optionsPtr);

		if (optionsSize > 4)
			WARN_LOG(LOG_sceKernel, "sceKernelCreateMsgPipe(%s) unsupported options parameter, size = %d", name, optionsSize);
	}
	return hleNoLog(id);
}

/* Ends all the waits with this result. */
static void release_all(MsgPipe *m, int result)
{
	int i;

	for (i = 0; i < m->senders.count; i++)
		complete(m, (const MsgPipeWaitingThread *)wait_list_at(&send_waits, &m->senders, i), result);
	m->senders.count = 0;
	for (i = 0; i < m->receivers.count; i++)
		complete(m, (const MsgPipeWaitingThread *)wait_list_at(&receive_waits, &m->receivers, i), result);
	m->receivers.count = 0;
}

int sceKernelDeleteMsgPipe(SceUID uid)
{
	u32 error;
	MsgPipe *m;

	hleEatCycles(900);
	m = get_msg_pipe(uid, &error);
	if (!m)
		return hleLogError(LOG_sceKernel, error, "bad msgpipe id");

	hleEatCycles(3100);
	if (m->senders.count > 0 || m->receivers.count > 0)
		hleEatCycles(4000);

	release_all(m, SCE_KERNEL_ERROR_WAIT_DELETE);
	DEBUG_LOG(LOG_sceKernel, "sceKernelDeleteMsgPipe(%i)", uid);
	return hleNoLog(kernel_object_destroy(uid, &kernel_msg_pipe_type));
}

static u32 validate(const char *func, SceUID uid, const transfer_t *t)
{
	if (t->size & 0x80000000)
	{
		ERROR_LOG(LOG_sceKernel, "%s(%d): illegal size %d", func, uid, t->size);
		return SCE_KERNEL_ERROR_ILLEGAL_ADDR;
	}

	if (t->size != 0 && !IsValidAddress(t->addr))
	{
		ERROR_LOG(LOG_sceKernel, "%s(%d): bad buffer address %08x (should crash?)", func, uid, t->addr);
		return SCE_KERNEL_ERROR_ILLEGAL_ADDR;
	}

	if (t->mode != SCE_KERNEL_MPW_ASAP && t->mode != SCE_KERNEL_MPW_FULL)
	{
		ERROR_LOG(LOG_sceKernel, "%s(%d): invalid wait mode %d", func, uid, t->mode);
		return SCE_KERNEL_ERROR_ILLEGAL_MODE;
	}

	if (!t->poll)
	{
		if (!__KernelIsDispatchEnabled())
		{
			WARN_LOG(LOG_sceKernel, "%s(%d): dispatch disabled", func, uid);
			return SCE_KERNEL_ERROR_CAN_NOT_WAIT;
		}
		if (__IsInInterrupt())
		{
			WARN_LOG(LOG_sceKernel, "%s(%d): in interrupt", func, uid);
			return SCE_KERNEL_ERROR_ILLEGAL_CONTEXT;
		}
	}
	return 0;
}

static int transfer(SceUID uid, transfer_t *t, bool sending, u32 timeoutPtr, bool callbacks)
{
	u32 error = validate(sending ? "__KernelSendMsgPipe" : "__KernelReceiveMsgPipe", uid, t);
	MsgPipe *m;
	int result;

	if (error != 0)
		return hleLogError(LOG_sceKernel, error);
	m = get_msg_pipe(uid, &error);
	if (!m)
		return hleLogError(LOG_sceKernel, error, "bad msgpipe id");

	/* TODO: Verify callback behavior. */
	if (callbacks)
		hleCheckCurrentCallbacks();

	if (sending)
		hleEatCycles(2400);
	result = sending ? send_data(m, t) : receive_data(m, t);
	if (t->resched)
		reschedule(callbacks, sending ? "msgpipe data sent" : "msgpipe data received");

	if (t->wait)
	{
		/* Always at once up to 2us, never from 3us: what threads/msgpipe/send and receive record, where
		 * each call comes straight after a checkpoint and the code is presumably cold. Back to back the
		 * hardware does 2us at once less often, as other waits do. */
		if (timeoutPtr != 0 && __KernelWaitTimesOutAtOnce(timeoutPtr, 210, 55))
			result = SCE_KERNEL_ERROR_WAIT_TIMEOUT;
		else
		{
			if (timeoutPtr != 0)
				__KernelScheduleWaitTimeout(__KernelGetCurThread(), timeoutPtr);
			__KernelWaitCurThread(WAITTYPE_MSGPIPE, uid, sending ? MSGPIPE_WAIT_VALUE_SEND : MSGPIPE_WAIT_VALUE_RECV,
				timeoutPtr, callbacks, sending ? "msgpipe send waited" : "msgpipe receive waited");
		}
	}
	return hleLogDebug(LOG_sceKernel, result);
}

static transfer_t make_transfer(u32 addr, u32 size, u32 mode, u32 result_addr, bool poll)
{
	transfer_t t;

	t.addr        = addr;
	t.size        = size;
	t.mode        = mode;
	t.result_addr = result_addr;
	t.poll        = poll;
	t.resched     = false;
	t.wait        = false;
	return t;
}

int sceKernelSendMsgPipe(SceUID uid, u32 sendBufAddr, u32 sendSize, u32 waitMode, u32 resultAddr, u32 timeoutPtr)
{
	transfer_t t = make_transfer(sendBufAddr, sendSize, waitMode, resultAddr, false);

	return transfer(uid, &t, true, timeoutPtr, false);
}

int sceKernelSendMsgPipeCB(SceUID uid, u32 sendBufAddr, u32 sendSize, u32 waitMode, u32 resultAddr, u32 timeoutPtr)
{
	transfer_t t = make_transfer(sendBufAddr, sendSize, waitMode, resultAddr, false);

	return transfer(uid, &t, true, timeoutPtr, true);
}

int sceKernelTrySendMsgPipe(SceUID uid, u32 sendBufAddr, u32 sendSize, u32 waitMode, u32 resultAddr)
{
	transfer_t t = make_transfer(sendBufAddr, sendSize, waitMode, resultAddr, true);

	return transfer(uid, &t, true, 0, false);
}

int sceKernelReceiveMsgPipe(SceUID uid, u32 receiveBufAddr, u32 receiveSize, u32 waitMode, u32 resultAddr, u32 timeoutPtr)
{
	transfer_t t = make_transfer(receiveBufAddr, receiveSize, waitMode, resultAddr, false);

	return transfer(uid, &t, false, timeoutPtr, false);
}

int sceKernelReceiveMsgPipeCB(SceUID uid, u32 receiveBufAddr, u32 receiveSize, u32 waitMode, u32 resultAddr, u32 timeoutPtr)
{
	transfer_t t = make_transfer(receiveBufAddr, receiveSize, waitMode, resultAddr, false);

	return transfer(uid, &t, false, timeoutPtr, true);
}

int sceKernelTryReceiveMsgPipe(SceUID uid, u32 receiveBufAddr, u32 receiveSize, u32 waitMode, u32 resultAddr)
{
	transfer_t t = make_transfer(receiveBufAddr, receiveSize, waitMode, resultAddr, true);

	return transfer(uid, &t, false, 0, false);
}

int sceKernelCancelMsgPipe(SceUID uid, u32 numSendThreadsAddr, u32 numReceiveThreadsAddr)
{
	u32 error;
	MsgPipe *m;

	hleEatCycles(900);
	m = get_msg_pipe(uid, &error);
	if (!m)
		return hleLogError(LOG_sceKernel, error, "bad msgpipe id");

	hleEatCycles(1100);
	if (m->senders.count > 0 || m->receivers.count > 0)
		hleEatCycles(4000);

	if (IsValid4AlignedAddress(numSendThreadsAddr))
		WriteUnchecked_U32(m->senders.count, numSendThreadsAddr);
	if (IsValid4AlignedAddress(numReceiveThreadsAddr))
		WriteUnchecked_U32(m->receivers.count, numReceiveThreadsAddr);

	release_all(m, SCE_KERNEL_ERROR_WAIT_CANCEL);

	/* And now the entire buffer is free. */
	m->nmp.freeSize = m->nmp.bufSize;
	return hleLogDebug(LOG_sceKernel, 0);
}

int sceKernelReferMsgPipeStatus(SceUID uid, u32 statusPtr)
{
	u32 error;
	MsgPipe *m = get_msg_pipe(uid, &error);
	NativeMsgPipe *status;

	if (!m)
		return hleLogError(LOG_sceKernel, error, "bad message pipe");
	status = GUEST_PTR(NativeMsgPipe, statusPtr);
	if (!status)
		return hleLogError(LOG_sceKernel, -1, "invalid address");

	/* Clean up any that have timed out. */
	sort_receivers(m);
	sort_senders(m);

	m->nmp.numSendWaitThreads    = m->senders.count;
	m->nmp.numReceiveWaitThreads = m->receivers.count;
	if (status->size != 0)
		*status = m->nmp;
	return hleLogDebug(LOG_sceKernel, 0);
}
