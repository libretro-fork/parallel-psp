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

#include <string.h>

#include "Common/Data/Collections/Pool.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelWait.h"
#include "Core/HLE/sceKernelMbx.h"

#define SCE_KERNEL_MBA_THPRI        0x100
#define SCE_KERNEL_MBA_MSPRI        0x400
#define SCE_KERNEL_MBA_ATTR_KNOWN   (SCE_KERNEL_MBA_THPRI | SCE_KERNEL_MBA_MSPRI)

#define PSP_MBX_ERROR_DUPLICATE_MSG 0x800201C9u

/* What a message starts with. */
typedef struct
{
	u32 next;
	u8 priority;
	u8 padding[3];
} NativeMbxPacket;

typedef struct
{
	SceUID threadID;
	u32 packetAddr;
	u64 pausedTimeout;
} MbxWaitingThread;

typedef struct
{
	u32 size;
	char name[KERNELOBJECT_MAX_NAME_LENGTH + 1];
	u32 attr;
	s32 numWaitThreads;
	s32 numMessages;
	u32 packetListHead;
} NativeMbx;

typedef struct
{
	KernelObject base;
	NativeMbx nmb;
	wait_list_t waits;
} Mbx;

static const wait_kind_t mbx_waits = {
	WAITTYPE_MBX, &kernel_mbx_type, offsetof(Mbx, waits), sizeof(MbxWaitingThread), offsetof(MbxWaitingThread, pausedTimeout), false
};

static KernelObject *mbx_create(void)
{
	return (KernelObject *)pool_alloc(sizeof(Mbx));
}

static void mbx_destroy(KernelObject *o)
{
	wait_list_free(&((Mbx *)o)->waits);
	pool_free(o);
}

static void mbx_do_state(PointerWrap *p, KernelObject *o)
{
	Mbx *m = (Mbx *)o;

	if (!state_section(p, "Mbx", 1, 1))
		return;
	STATE_DO(p, m->nmb);
	wait_list_do_state(p, &mbx_waits, &m->waits);
	state_section_end(p, "Mbx");
}

const kernel_type_t kernel_mbx_type = {
	SCE_KERNEL_TMID_Mbox, "Mbx", SCE_KERNEL_ERROR_UNKNOWN_MBXID, mbx_create, mbx_destroy, mbx_do_state
};

static Mbx *get_mbx(SceUID id, u32 *error)
{
	return (Mbx *)kernel_object_get(id, &kernel_mbx_type, error);
}

static void add_waiting_thread(Mbx *m, SceUID id, u32 addr)
{
	MbxWaitingThread waiting;
	int at = m->waits.count;
	int i;

	waiting.threadID      = id;
	waiting.packetAddr    = addr;
	waiting.pausedTimeout = 0;
	if (m->nmb.attr & SCE_KERNEL_MBA_THPRI)
	{
		for (i = 0; i < m->waits.count; i++)
		{
			const MbxWaitingThread *other = (const MbxWaitingThread *)wait_list_at(&mbx_waits, &m->waits, i);

			if (__KernelGetThreadPrio(id) < __KernelGetThreadPrio(other->threadID))
			{
				at = i;
				break;
			}
		}
	}
	wait_list_insert(&mbx_waits, &m->waits, at, &waiting);
}

/* receivePtr must be valid. */
static u32 receive_message(Mbx *m, u32 receivePtr)
{
	const u32 ptr = m->nmb.packetListHead;
	int c         = 0;

	if (!IsValid4AlignedAddress(ptr))
		return SCE_KERNEL_ERROR_ILLEGAL_ADDR;

	/* Check over the linked list and reset the head. */
	for (;;)
	{
		u32 next = ReadUnchecked_U32(m->nmb.packetListHead);

		if (!IsValid4AlignedAddress(next))
			return SCE_KERNEL_ERROR_ILLEGAL_ADDR;
		if (next == ptr)
		{
			if (m->nmb.packetListHead != ptr)
			{
				next = ReadUnchecked_U32(next);
				WriteUnchecked_U32(next, m->nmb.packetListHead);
				m->nmb.packetListHead = next;
				break;
			}
			if (c < m->nmb.numMessages - 1)
				return PSP_MBX_ERROR_DUPLICATE_MSG;

			m->nmb.packetListHead = 0;
			break;
		}

		m->nmb.packetListHead = next;
		c++;
		/* The list is circular and should come back around to ptr within numMessages steps.
		 * A corrupt list can contain a loop that doesn't include ptr, and without this we'd
		 * just keep following it - every pointer in it is valid, so nothing else stops us. */
		if (c > m->nmb.numMessages)
		{
			ERROR_LOG(LOG_sceKernel, "Mbx message list doesn't loop back to the head, corrupt?");
			return SCE_KERNEL_ERROR_ILLEGAL_ADDR;
		}
	}

	/* Tell the receiver about the message. */
	WriteUnchecked_U32(ptr, receivePtr);
	m->nmb.numMessages--;
	return 0;
}

static bool unlock_mbx(KernelObject *o, void *waiter, int result, bool *woke)
{
	const SceUID threadID = *(const SceUID *)waiter;

	if (!wait_verify(threadID, WAITTYPE_MBX, o->uid))
		return true;
	wait_resume(threadID, result);
	*woke = true;
	return true;
}

static bool unlock_mbx_if_message(KernelObject *o, void *waiter, int result, bool *woke)
{
	Mbx *m = (Mbx *)o;

	(void)result;
	if (m->nmb.numMessages > 0 && unlock_mbx(o, waiter, 0, woke))
	{
		receive_message(m, ((const MbxWaitingThread *)waiter)->packetAddr);
		return true;
	}
	return false;
}

static void mbx_begin_callback(SceUID threadID, SceUID prevCallbackId)
{
	const wait_result_t result = wait_begin_callback(&mbx_waits, threadID, prevCallbackId);

	if (result == WAIT_CB_SUCCESS)
		DEBUG_LOG(LOG_sceKernel, "sceKernelReceiveMbxCB: Suspending mbx wait for callback");
	else if (result == WAIT_CB_BAD_WAIT_DATA)
		ERROR_LOG(LOG_sceKernel, "sceKernelReceiveMbxCB: wait not found to pause for callback");
	else
		WARN_LOG(LOG_sceKernel, "sceKernelReceiveMbxCB: beginning callback with bad wait id?");
}

static void mbx_end_callback(SceUID threadID, SceUID prevCallbackId)
{
	if (wait_end_callback(&mbx_waits, threadID, prevCallbackId, unlock_mbx_if_message) == WAIT_CB_RESUMED_WAIT)
		DEBUG_LOG(LOG_sceKernel, "sceKernelReceiveMbxCB: Resuming mbx wait from callback");
}

static void mbx_timeout(u64 userdata, int cyclesLate)
{
	(void)cyclesLate;
	wait_timed_out(&mbx_waits, (SceUID)userdata);
}

void __KernelMbxInit(void)
{
	__KernelRegisterWaitTypeFuncs(WAITTYPE_MBX, mbx_begin_callback, mbx_end_callback, mbx_timeout);
}

void __KernelMbxDoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceKernelMbx", 1, 2);

	if (!ver)
		return;
	if (ver < 2)
	{
		int oldTimeoutEvent = -1;

		STATE_DO(p, oldTimeoutEvent);
		__KernelRestoreOldWaitTimeoutEvent(oldTimeoutEvent, "MbxTimeout");
	}
	state_section_end(p, "sceKernelMbx");
}

SceUID sceKernelCreateMbx(const char *name, u32 attr, u32 optAddr)
{
	Mbx *m;
	SceUID id;

	if (!name)
	{
		WARN_LOG(LOG_sceKernel, "%08x=sceKernelCreateMbx(): invalid name", SCE_KERNEL_ERROR_ERROR);
		return SCE_KERNEL_ERROR_ERROR;
	}
	/* Accepts 0x000 - 0x0FF, 0x100 - 0x1FF, and 0x400 - 0x4FF. */
	if (((attr & ~SCE_KERNEL_MBA_ATTR_KNOWN) & ~0xFF) != 0)
	{
		WARN_LOG(LOG_sceKernel, "%08x=sceKernelCreateMbx(): invalid attr parameter: %08x", SCE_KERNEL_ERROR_ILLEGAL_ATTR, attr);
		return SCE_KERNEL_ERROR_ILLEGAL_ATTR;
	}

	m = (Mbx *)mbx_create();
	if (!m)
		return SCE_KERNEL_ERROR_NO_MEMORY;
	id = kernel_object_add(&m->base, &kernel_mbx_type);

	m->nmb.size = sizeof(m->nmb);
	strncpy(m->nmb.name, name, KERNELOBJECT_MAX_NAME_LENGTH);
	m->nmb.attr = attr;

	DEBUG_LOG(LOG_sceKernel, "%i=sceKernelCreateMbx(%s, %08x, %08x)", id, name, attr, optAddr);

	if (optAddr != 0 && IsValidRange(optAddr, 4))
	{
		const u32 size = ReadUnchecked_U32(optAddr);

		if (size > 4)
			WARN_LOG(LOG_sceKernel, "sceKernelCreateMbx(%s) unsupported options parameter, size = %d", name, size);
	}
	if ((attr & ~SCE_KERNEL_MBA_ATTR_KNOWN) != 0)
		WARN_LOG(LOG_sceKernel, "sceKernelCreateMbx(%s) unsupported attr parameter: %08x", name, attr);

	return id;
}

int sceKernelDeleteMbx(SceUID id)
{
	u32 error;
	Mbx *m = get_mbx(id, &error);

	if (m)
	{
		DEBUG_LOG(LOG_sceKernel, "sceKernelDeleteMbx(%i)", id);
		if (wait_list_clear(&mbx_waits, &m->base, SCE_KERNEL_ERROR_WAIT_DELETE, unlock_mbx))
			hleReSchedule("mbx deleted");
	}
	else
		ERROR_LOG(LOG_sceKernel, "sceKernelDeleteMbx(%i): invalid mbx id", id);
	return kernel_object_destroy(id, &kernel_mbx_type);
}

static u32 queue_message(Mbx *m, u32 packetAddr)
{
	const NativeMbxPacket *addPacket = (const NativeMbxPacket *)GetPointerUnchecked(packetAddr);
	const int count                  = m->nmb.numMessages;
	u32 next                         = m->nmb.packetListHead;
	u32 prev                         = 0;
	int i;

	if (count == 0)
	{
		m->nmb.numMessages++;
		WriteUnchecked_U32(packetAddr, packetAddr);
		m->nmb.packetListHead = packetAddr;
		return 0;
	}

	for (i = 0; i < count; i++)
	{
		if (next == packetAddr)
			return PSP_MBX_ERROR_DUPLICATE_MSG;
		if (!IsValid4AlignedAddress(next))
			return SCE_KERNEL_ERROR_ILLEGAL_ADDR;

		prev = next;
		next = ReadUnchecked_U32(next);
	}

	m->nmb.numMessages++;
	if (m->nmb.attr & SCE_KERNEL_MBA_MSPRI)
	{
		for (i = 0; i < count; i++)
		{
			const NativeMbxPacket *p = (const NativeMbxPacket *)GetPointerUnchecked(next);

			if (addPacket->priority < p->priority)
			{
				/* Before next. The first one is where the circle starts. */
				WriteUnchecked_U32(i == 0 ? m->nmb.packetListHead : next, packetAddr);
				WriteUnchecked_U32(packetAddr, prev);
				if (i == 0)
					m->nmb.packetListHead = packetAddr;
				return 0;
			}

			prev = next;
			next = p->next;
		}
	}
	/* At the end. */
	WriteUnchecked_U32(packetAddr, prev);
	WriteUnchecked_U32(m->nmb.packetListHead, packetAddr);
	return 0;
}

int sceKernelSendMbx(SceUID id, u32 packetAddr)
{
	u32 error;
	Mbx *m    = get_mbx(id, &error);
	bool woke = false;

	if (!m)
		return hleLogError(LOG_sceKernel, error, "invalid mbx id");
	if (!IsValidRange(packetAddr, sizeof(NativeMbxPacket)))
		return hleLogError(LOG_sceKernel, -1, "invalid packet address");

	/* If the queue is empty, maybe someone is waiting.
	 * We have to check them first, they might've timed out. */
	if (m->nmb.numMessages == 0)
	{
		while (m->waits.count > 0)
		{
			const int i        = (m->nmb.attr & SCE_KERNEL_MBA_THPRI) != 0 ? wait_list_best(&mbx_waits, &m->waits) : 0;
			MbxWaitingThread t = *(const MbxWaitingThread *)wait_list_at(&mbx_waits, &m->waits, i);

			unlock_mbx(&m->base, &t, 0, &woke);
			wait_list_remove(&mbx_waits, &m->waits, i);

			if (woke)
			{
				WriteOrException_U32(packetAddr, t.packetAddr);
				hleReSchedule("mbx sent");

				/* We don't need to do anything else, finish here. */
				return hleLogDebug(LOG_sceKernel, 0, "threads waiting, resuming %d", t.threadID);
			}
		}
	}

	DEBUG_LOG(LOG_sceKernel, "sceKernelSendMbx(%i, %08x): no threads currently waiting, adding message to queue", id, packetAddr);

	error = queue_message(m, packetAddr);
	if (error)
		return error;
	return hleNoLog(0);
}

static int receive_mbx(SceUID id, u32 packetAddrPtr, u32 timeoutPtr, bool processCallbacks)
{
	u32 error;
	Mbx *m = get_mbx(id, &error);
	SceUID threadID;

	if (!m)
		return hleLogError(LOG_sceKernel, error, "invalid mbx id");

	if (m->nmb.numMessages > 0)
	{
		if (processCallbacks)
			hleCheckCurrentCallbacks();
		return hleLogDebug(LOG_sceKernel, receive_message(m, packetAddrPtr), "sending first queue message");
	}

	threadID = __KernelGetCurThread();
	wait_list_remove_thread(&mbx_waits, &m->waits, threadID);
	if (WAIT_TIMES_OUT_AT_ONCE(timeoutPtr))
		return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_WAIT_TIMEOUT, "timed out at once");
	add_waiting_thread(m, threadID, packetAddrPtr);
	__KernelWaitCurThreadWithTimeout(WAITTYPE_MBX, id, 0, timeoutPtr, processCallbacks, "mbx waited");
	return hleLogDebug(LOG_sceKernel, 0, "no message in queue, waiting");
}

int sceKernelReceiveMbx(SceUID id, u32 packetAddrPtr, u32 timeoutPtr)
{
	return receive_mbx(id, packetAddrPtr, timeoutPtr, false);
}

int sceKernelReceiveMbxCB(SceUID id, u32 packetAddrPtr, u32 timeoutPtr)
{
	return receive_mbx(id, packetAddrPtr, timeoutPtr, true);
}

int sceKernelPollMbx(SceUID id, u32 packetAddrPtr)
{
	u32 error;
	Mbx *m = get_mbx(id, &error);

	if (!m)
	{
		ERROR_LOG(LOG_sceKernel, "sceKernelPollMbx(%i, %08x): invalid mbx id", id, packetAddrPtr);
		return error;
	}

	if (m->nmb.numMessages > 0)
	{
		DEBUG_LOG(LOG_sceKernel, "sceKernelPollMbx(%i, %08x): sending first queue message", id, packetAddrPtr);
		return receive_message(m, packetAddrPtr);
	}
	DEBUG_LOG(LOG_sceKernel, "SCE_KERNEL_ERROR_MBOX_NOMSG=sceKernelPollMbx(%i, %08x): no message in queue", id, packetAddrPtr);
	return SCE_KERNEL_ERROR_MBOX_NOMSG;
}

int sceKernelCancelReceiveMbx(SceUID id, u32 numWaitingThreadsAddr)
{
	u32 error;
	Mbx *m = get_mbx(id, &error);
	int count;

	if (!m)
	{
		ERROR_LOG(LOG_sceKernel, "sceKernelCancelReceiveMbx(%i, %08x): invalid mbx id", id, numWaitingThreadsAddr);
		return error;
	}

	count = m->waits.count;
	DEBUG_LOG(LOG_sceKernel, "sceKernelCancelReceiveMbx(%i, %08x): cancelling %d threads", id, numWaitingThreadsAddr, count);

	if (wait_list_clear(&mbx_waits, &m->base, SCE_KERNEL_ERROR_WAIT_CANCEL, unlock_mbx))
		hleReSchedule("mbx canceled");

	if (numWaitingThreadsAddr)
		WriteOrException_U32(count, numWaitingThreadsAddr);
	return 0;
}

/* The PSP's ReferMbxStatus doesn't just read packetListHead - it traverses
 * the linked list and *updates* firstMessage to handle test programs that
 * corrupt the kernel-managed ->next pointers in PSP memory. This behavior
 * was confirmed from pspautotests expected output.
 *
 * The mailbox uses a circular linked list of NativeMbxPacket nodes:
 *   head -> msg1 -> msg2 -> ... -> msgN -> head
 * A single message points to itself (head -> msg -> msg).
 * numMessages tracks the intended count separately from the chain.
 *
 * Three corruption patterns are handled:
 *
 * 1. NULL in the chain (msgK->next = 0):
 *    The list is broken. The PSP sets firstMessage = NULL.
 *    count stays unchanged (kernel owns it, user can't modify it).
 *
 * 2. Self-pointer with count mismatch (msgK->next = msgK, N > 1):
 *    The test set a message's next to itself. The PSP detects this and
 *    sets firstMessage = that message. Subsequent ReceiveMessage calls
 *    then find a self-pointer where count > 1 and return PSP_MBX_ERROR_DUPLICATE_MSG.
 *
 * 3. Extra nodes beyond count (count=N but chain has M > N nodes):
 *    The count-bound walk doesn't return to the original head. The PSP
 *    keeps walking until it finds the node whose ->next == original_head
 *    (the wrap point), then sets firstMessage = that node.
 *    This happens when test code manually splices extra messages into the
 *    circular chain after a normal sceKernelSendMbx (which only tracks
 *    count of kernel-sent messages but writes ->next into PSP memory). */
static void refresh_head(Mbx *m)
{
	const u32 head  = m->nmb.packetListHead;
	const int count = m->nmb.numMessages;
	u32 packet      = head;
	u32 next;
	int i;

	for (i = 0; i < count; i++)
	{
		next = IsValidAddress(packet) ? ReadUnchecked_U32(packet) : 0;
		if (next == 0)
		{
			m->nmb.packetListHead = 0;
			return;
		}
		if (next == packet)
		{
			if (count > 1)
				m->nmb.packetListHead = packet;
			break;
		}
		packet = next;
	}
	if (packet == 0 || packet == head)
		return;

	/* At most numMessages more steps to complete the circle back to head. */
	for (i = 0; i < count; i++)
	{
		if (!IsValidAddress(packet))
			return;
		next = ReadUnchecked_U32(packet);
		if (next == head)
		{
			m->nmb.packetListHead = packet;
			return;
		}
		if (next == 0 || next == packet)
			return;
		packet = next;
	}
}

int sceKernelReferMbxStatus(SceUID id, u32 infoAddr)
{
	u32 error;
	Mbx *m = get_mbx(id, &error);
	NativeMbx *info;

	if (!m)
		return hleLogError(LOG_sceKernel, error, "invalid mbx id");

	/* Should we crash the thread somehow? */
	info = GUEST_PTR(NativeMbx, infoAddr);
	if (!info)
		return hleLogError(LOG_sceKernel, -1, "invalid pointer");

	refresh_head(m);
	wait_list_cleanup(&mbx_waits, &m->waits, id);

	/* For whatever reason, it won't write if the size (first member) is 0. */
	if (info->size != 0)
	{
		m->nmb.numWaitThreads = m->waits.count;
		*info                 = m->nmb;
	}
	return 0;
}
