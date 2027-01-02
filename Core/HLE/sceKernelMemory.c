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
#include "Core/HLE/KernelWait.h"
#include "Core/HLE/UidList.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/sceKernelMemory.h"

#define TLSPL_NUM_INDEXES 16
/* Wait value of a thread waiting in sceKernelGetTlsAddr. In _sceKernelAllocateTlspl it's the address pointer instead. */
#define TLSPL_WAITVALUE_RETURN_ADDR 1

#define SCE_KERNEL_HASCOMPILEDSDKVERSION 0x1000
#define SCE_KERNEL_HASCOMPILERVERSION    0x2000

/* The threads that wait for a pool are first in, first out without PRIORITY. */
#define PSP_FPL_ATTR_PRIORITY   0x0100
#define PSP_FPL_ATTR_HIGHMEM    0x4000
#define PSP_FPL_ATTR_KNOWN      (PSP_FPL_ATTR_PRIORITY | PSP_FPL_ATTR_HIGHMEM)

#define PSP_VPL_ATTR_FIFO       0x0000
#define PSP_VPL_ATTR_PRIORITY   0x0100
#define PSP_VPL_ATTR_SMALLEST   0x0200
#define PSP_VPL_ATTR_MASK_ORDER 0x0300
#define PSP_VPL_ATTR_HIGHMEM    0x4000
#define PSP_VPL_ATTR_KNOWN      (PSP_VPL_ATTR_PRIORITY | PSP_VPL_ATTR_SMALLEST | PSP_VPL_ATTR_HIGHMEM)

/* TODO: Complete untested guesses. */
#define PSP_TLSPL_ATTR_PRIORITY 0x0100
#define PSP_TLSPL_ATTR_HIGHMEM  0x4000
#define PSP_TLSPL_ATTR_KNOWN    (PSP_TLSPL_ATTR_PRIORITY | PSP_TLSPL_ATTR_HIGHMEM)

/* A thread that waits for a pool to have room. */
typedef struct
{
	SceUID threadID;
	u32 addrPtr;
	u64 pausedTimeout;
} PoolWaitingThread;

typedef struct
{
	u32 size;
	char name[KERNELOBJECT_MAX_NAME_LENGTH + 1];
	u32 attr;
	s32 blocksize;
	s32 numBlocks;
	s32 numFreeBlocks;
	s32 numWaitThreads;
} NativeFPL;

/* FPL - Fixed Length Dynamic Memory Pool - every item has the same length */
typedef struct
{
	KernelObject base;
	NativeFPL nf;
	bool *blocks;            /* which ones are taken */
	u32 address;
	int alignedSize;
	int nextBlock;
	wait_list_t waits;
} FPL;

typedef struct
{
	u32 size;
	char name[KERNELOBJECT_MAX_NAME_LENGTH + 1];
	u32 attr;
	s32 poolSize;
	s32 freeSize;
	s32 numWaitThreads;
} SceKernelVplInfo;

/* These two are in the guest's memory, in front of what they describe. */
typedef struct
{
	u32 next;
	/* Includes this info (which is 1 block / 8 bytes.) */
	u32 sizeInBlocks;
} SceKernelVplBlock;

typedef struct
{
	u32 startPtr;
	/* TODO: Why twice?  Is there a case it changes? */
	u32 startPtr2;
	u32 sentinel;
	u32 sizeMinus8;
	u32 allocatedInBlocks;
	u32 nextFreeBlock;
	SceKernelVplBlock firstBlock;
} SceKernelVplHeader;

/* VPL = variable length memory pool */
typedef struct
{
	KernelObject base;
	SceKernelVplInfo nv;
	u32 address;
	wait_list_t waits;
	BlockAllocator alloc;    /* for pools out of the oldest states, which have no header */
	u32 header;
} VPL;

typedef struct
{
	KernelObject base;
	BlockAllocator *alloc;
	u32 address;             /* -1 for none */
	char name[32];
} PartitionMemoryBlock;

typedef struct
{
	u32 size;
	char name[KERNELOBJECT_MAX_NAME_LENGTH + 1];
	u32 attr;
	s32 index;
	u32 blockSize;
	u32 totalBlocks;
	u32 freeBlocks;
	u32 numWaitThreads;
} NativeTlspl;

typedef struct
{
	KernelObject base;
	NativeTlspl ntls;
	u32 address;
	u32 alignment;
	wait_list_t waits;
	int next;
	uid_list_t usage;        /* the thread that has it, for each of the blocks */
} TLSPL;

static const wait_kind_t fpl_waits = {
	WAITTYPE_FPL, &kernel_fpl_type, offsetof(FPL, waits), sizeof(PoolWaitingThread), offsetof(PoolWaitingThread, pausedTimeout), false
};

static const wait_kind_t vpl_waits = {
	WAITTYPE_VPL, &kernel_vpl_type, offsetof(VPL, waits), sizeof(PoolWaitingThread), offsetof(PoolWaitingThread, pausedTimeout), false
};

/* These don't wait with callbacks. */
static const wait_kind_t tlspl_waits = {
	WAITTYPE_TLSPL, &kernel_tlspl_type, offsetof(TLSPL, waits), sizeof(SceUID), -1, false
};

/* STATE BEGIN */
BlockAllocator userMemory     = BLOCK_ALLOC_INIT(256);
BlockAllocator kernelMemory   = BLOCK_ALLOC_INIT(256);
BlockAllocator volatileMemory = BLOCK_ALLOC_INIT(256);

static bool tlsplUsedIndexes[TLSPL_NUM_INDEXES];
/* The blocks that threads give back when they end: pairs of the thread and the pool. */
static uid_list_t tlsplThreadEndChecks;

static int version_flags;
static int sdkVersion;
static int compilerVersion;
/* STATE END */

/* An allocation out of a partition, named after the kind of pool and the pool. */
static u32 alloc_pool(BlockAllocator *allocator, u32 *size, bool at_end, const char *kind, const char *name)
{
	char tag[32];

	snprintf(tag, sizeof(tag), "%s/%s", kind, name);
	return block_alloc(allocator, size, at_end, tag);
}

static void free_pool(u32 address)
{
	BlockAllocator *allocator = BlockAllocatorFromAddr(address);

	if (allocator)
		block_free(allocator, address);
}

/* Adds the running thread, once. */
static void wait_for_pool(const wait_kind_t *kind, wait_list_t *list, u32 addrPtr)
{
	PoolWaitingThread waiting;

	waiting.threadID      = __KernelGetCurThread();
	waiting.addrPtr       = addrPtr;
	waiting.pausedTimeout = 0;
	wait_list_insert(kind, list, list->count, &waiting);
}

/* There's probably a simpler way to get this same basic formula...
 * This is based on results from a PSP. */
static bool is_bad_pool_size(u32 blockSize, u32 count)
{
	const u64 all = (u64)1 << 32;

	return blockSize == 0 || count == 0 || blockSize > all / count - 4 || count >= all / (((u64)blockSize + 3) & ~(u64)3);
}

/* Fixed length pools */

static KernelObject *fpl_create(void)
{
	return (KernelObject *)pool_alloc(sizeof(FPL));
}

static void fpl_destroy(KernelObject *o)
{
	FPL *fpl = (FPL *)o;

	wait_list_free(&fpl->waits);
	pool_free(fpl->blocks);
	pool_free(fpl);
}

static void fpl_do_state(PointerWrap *p, KernelObject *o)
{
	FPL *fpl = (FPL *)o;

	if (!state_section(p, "FPL", 1, 1))
		return;
	STATE_DO(p, fpl->nf);
	if (state_loading(p))
	{
		fpl->blocks = fpl->nf.numBlocks > 0 && state_remaining(p) >= (size_t)fpl->nf.numBlocks ? (bool *)pool_alloc(fpl->nf.numBlocks) : NULL;
		if (!fpl->blocks)
		{
			fpl->nf.numBlocks = 0;
			state_fail(p);
			return;
		}
	}
	state_do(p, fpl->blocks, fpl->nf.numBlocks);
	STATE_DO(p, fpl->address);
	STATE_DO(p, fpl->alignedSize);
	STATE_DO(p, fpl->nextBlock);
	wait_list_do_state(p, &fpl_waits, &fpl->waits);
	state_section_end(p, "FPL");
}

const kernel_type_t kernel_fpl_type = {
	SCE_KERNEL_TMID_Fpl, "FPL", SCE_KERNEL_ERROR_UNKNOWN_FPLID, fpl_create, fpl_destroy, fpl_do_state
};

static FPL *get_fpl(SceUID id, u32 *error)
{
	return (FPL *)kernel_object_get(id, &kernel_fpl_type, error);
}

/* Writes the address of a free block there and takes it, or false if there is none. */
static bool take_fpl_block(FPL *fpl, u32 blockPtrAddr)
{
	int i;

	for (i = 0; i < fpl->nf.numBlocks; i++)
	{
		const int b = fpl->nextBlock++ % fpl->nf.numBlocks;

		if (!fpl->blocks[b])
		{
			fpl->blocks[b] = true;
			WriteOrException_U32(fpl->address + fpl->alignedSize * b, blockPtrAddr);
			return true;
		}
	}
	return false;
}

static bool unlock_fpl(KernelObject *o, void *waiter, int result, bool *woke)
{
	const PoolWaitingThread *thread = (const PoolWaitingThread *)waiter;

	if (!wait_verify(thread->threadID, WAITTYPE_FPL, o->uid))
		return true;
	/* If result is an error code, we're just letting it go. */
	if (result == 0 && !take_fpl_block((FPL *)o, thread->addrPtr))
		return false;
	wait_resume(thread->threadID, result);
	*woke = true;
	return true;
}

static void log_begin_callback(const char *func, const char *what, wait_result_t result)
{
	if (result == WAIT_CB_SUCCESS)
		DEBUG_LOG(LOG_sceKernel, "%s: Suspending %s wait for callback", func, what);
	else if (result == WAIT_CB_BAD_WAIT_DATA)
		ERROR_LOG(LOG_sceKernel, "%s: wait not found to pause for callback", func);
	else
		WARN_LOG(LOG_sceKernel, "%s: beginning callback with bad wait id?", func);
}

static void fpl_begin_callback(SceUID threadID, SceUID prevCallbackId)
{
	log_begin_callback("sceKernelAllocateFplCB", "fpl", wait_begin_callback(&fpl_waits, threadID, prevCallbackId));
}

static void fpl_end_callback(SceUID threadID, SceUID prevCallbackId)
{
	if (wait_end_callback(&fpl_waits, threadID, prevCallbackId, unlock_fpl) == WAIT_CB_RESUMED_WAIT)
		DEBUG_LOG(LOG_sceKernel, "sceKernelAllocateFplCB: Resuming fpl wait from callback");
}

static void fpl_timeout(u64 userdata, int cyclesLate)
{
	(void)cyclesLate;
	wait_timed_out(&fpl_waits, (SceUID)userdata);
}

static void sort_fpl_threads(FPL *fpl)
{
	/* Remove any that are no longer waiting. */
	wait_list_cleanup(&fpl_waits, &fpl->waits, fpl->base.uid);
	if ((fpl->nf.attr & PSP_FPL_ATTR_PRIORITY) != 0)
		wait_list_sort(&fpl_waits, &fpl->waits);
}

int sceKernelCreateFpl(const char *name, u32 mpid, u32 attr, u32 blockSize, u32 numBlocks, u32 optPtr)
{
	BlockAllocator *allocator;
	int alignment = 4;
	int alignedSize;
	u32 totalSize;
	u32 address;
	FPL *fpl;
	SceUID id;

	if (!name)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY, "invalid name");
	/* Only partitions 1-6 exist. sysmem/partitions and its kernel-mode twin record 7 and up
	 * coming back ILLEGAL_ARGUMENT from both privilege levels; what privilege changes is the
	 * permission check below, not the range. */
	if (mpid < 1 || mpid > 6)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT, "invalid partition %d", mpid);

	allocator = BlockAllocatorFromID(mpid);
	if (!allocator)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_PERM, "invalid partition %d", mpid);
	if (((attr & ~PSP_FPL_ATTR_KNOWN) & ~0xFF) != 0)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ATTR, "invalid attr parameter: %08x", attr);
	if (is_bad_pool_size(blockSize, numBlocks))
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_MEMSIZE, "invalid blockSize/count");

	if (IsValidRange(optPtr, 8))
	{
		if (ReadUnchecked_U32(optPtr) >= 4)
			alignment = ReadUnchecked_U32(optPtr + 4);
		/* Must be a power of 2 to be valid. */
		if ((alignment & (alignment - 1)) != 0)
			return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT, "invalid alignment %d", alignment);
	}
	if (alignment < 4)
		alignment = 4;

	alignedSize = ((int)blockSize + alignment - 1) & ~(alignment - 1);
	/* The size check above uses 4 byte alignment, but the caller can ask for much more than that,
	 * so the aligned total can still overflow - and then we'd allocate a small block while
	 * numBlocks stays huge, handing out block addresses outside it. */
	if ((u64)(u32)alignedSize * numBlocks > 0xFFFFFFFF)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_MEMSIZE, "aligned blockSize/count overflows");

	totalSize = alignedSize * numBlocks;
	address   = alloc_pool(allocator, &totalSize, (attr & PSP_FPL_ATTR_HIGHMEM) != 0, "FPL", name);
	if (address == (u32)-1)
		return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY, "FAILED - out of ram");

	fpl = (FPL *)fpl_create();
	if (fpl)
		fpl->blocks = (bool *)pool_alloc(numBlocks * sizeof(bool));
	if (!fpl || !fpl->blocks)
	{
		pool_free(fpl);
		block_free(allocator, address);
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY);
	}
	id = kernel_object_add(&fpl->base, &kernel_fpl_type);

	strncpy(fpl->nf.name, name, KERNELOBJECT_MAX_NAME_LENGTH);
	fpl->nf.attr          = attr;
	fpl->nf.size          = sizeof(fpl->nf);
	fpl->nf.blocksize     = blockSize;
	fpl->nf.numBlocks     = numBlocks;
	fpl->nf.numFreeBlocks = numBlocks;
	fpl->address          = address;
	fpl->alignedSize      = alignedSize;
	return hleLogDebug(LOG_sceKernel, id);
}

int sceKernelDeleteFpl(SceUID uid)
{
	u32 error;
	FPL *fpl;

	hleEatCycles(600);
	fpl = get_fpl(uid, &error);
	if (!fpl)
		return hleLogDebug(LOG_sceKernel, error, "invalid fpl");

	if (wait_list_clear(&fpl_waits, &fpl->base, SCE_KERNEL_ERROR_WAIT_DELETE, unlock_fpl))
		hleReSchedule("fpl deleted");
	free_pool(fpl->address);
	return hleLogDebug(LOG_sceKernel, kernel_object_destroy(uid, &kernel_fpl_type));
}

static int allocate_fpl(SceUID uid, u32 blockPtrAddr, u32 timeoutPtr, bool callbacks)
{
	u32 error;
	FPL *fpl = get_fpl(uid, &error);

	if (!fpl)
		return hleLogDebug(LOG_sceKernel, error, "invalid fpl");

	if (!take_fpl_block(fpl, blockPtrAddr))
	{
		wait_list_remove_thread(&fpl_waits, &fpl->waits, __KernelGetCurThread());
		if (WAIT_TIMES_OUT_AT_ONCE(timeoutPtr))
			return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_WAIT_TIMEOUT, "timed out at once");
		wait_for_pool(&fpl_waits, &fpl->waits, blockPtrAddr);
		__KernelWaitCurThreadWithTimeout(WAITTYPE_FPL, uid, 0, timeoutPtr, callbacks, "fpl waited");
	}
	return hleLogDebug(LOG_sceKernel, 0);
}

int sceKernelAllocateFpl(SceUID uid, u32 blockPtrAddr, u32 timeoutPtr)
{
	return allocate_fpl(uid, blockPtrAddr, timeoutPtr, false);
}

int sceKernelAllocateFplCB(SceUID uid, u32 blockPtrAddr, u32 timeoutPtr)
{
	return allocate_fpl(uid, blockPtrAddr, timeoutPtr, true);
}

int sceKernelTryAllocateFpl(SceUID uid, u32 blockPtrAddr)
{
	u32 error;
	FPL *fpl = get_fpl(uid, &error);

	if (!fpl)
		return hleLogError(LOG_sceKernel, error, "invalid fpl");
	if (!take_fpl_block(fpl, blockPtrAddr))
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY);
	return hleLogDebug(LOG_sceKernel, 0);
}

/* Wakes every thread that can have what it waits for now, or in_order only up to the first that
 * can't. */
static bool wake_waiters(const wait_kind_t *kind, wait_list_t *list, KernelObject *o, wait_unlock_t unlock, bool in_order)
{
	bool woke = false;
	int i     = 0;

	while (i < list->count)
	{
		if (unlock(o, wait_list_at(kind, list, i), 0, &woke))
		{
			wait_list_remove(kind, list, i);
			i = 0;
		}
		else if (in_order)
			break;
		else
			i++;
	}
	return woke;
}

int sceKernelFreeFpl(SceUID uid, u32 blockPtr)
{
	u32 error;
	FPL *fpl;
	int blockNum;

	if (blockPtr > PSP_GetUserMemoryEnd())
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ADDR);
	fpl = get_fpl(uid, &error);
	if (!fpl)
		return hleLogError(LOG_sceKernel, error, "invalid fpl");

	blockNum = (blockPtr - fpl->address) / fpl->alignedSize;
	if (blockNum < 0 || blockNum >= fpl->nf.numBlocks)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_MEMBLOCK);
	/* TODO: Upgrade to ERROR? */
	if (!fpl->blocks[blockNum])
		return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_MEMBLOCK, "already free");

	fpl->blocks[blockNum] = false;
	sort_fpl_threads(fpl);
	if (wake_waiters(&fpl_waits, &fpl->waits, &fpl->base, unlock_fpl, false))
		hleReSchedule("fpl freed");
	return hleLogDebug(LOG_sceKernel, 0);
}

int sceKernelCancelFpl(SceUID uid, u32 numWaitThreadsPtr)
{
	u32 error;
	FPL *fpl;

	hleEatCycles(600);
	fpl = get_fpl(uid, &error);
	if (!fpl)
		return hleLogError(LOG_sceKernel, error, "invalid fpl");

	fpl->nf.numWaitThreads = fpl->waits.count;
	if (IsValid4AlignedAddress(numWaitThreadsPtr))
		WriteUnchecked_U32(fpl->nf.numWaitThreads, numWaitThreadsPtr);
	if (wait_list_clear(&fpl_waits, &fpl->base, SCE_KERNEL_ERROR_WAIT_CANCEL, unlock_fpl))
		hleReSchedule("fpl canceled");
	return hleLogDebug(LOG_sceKernel, 0);
}

int sceKernelReferFplStatus(SceUID uid, u32 statusPtr)
{
	u32 error;
	FPL *fpl = get_fpl(uid, &error);
	NativeFPL *status;
	int i;

	if (!fpl)
		return hleLogError(LOG_sceKernel, error, "invalid fpl");

	/* Refresh waiting threads and free block count. */
	sort_fpl_threads(fpl);
	fpl->nf.numWaitThreads = fpl->waits.count;
	fpl->nf.numFreeBlocks  = 0;
	for (i = 0; i < fpl->nf.numBlocks; i++)
	{
		if (!fpl->blocks[i])
			fpl->nf.numFreeBlocks++;
	}
	status = GUEST_PTR(NativeFPL, statusPtr);
	if (status && status->size != 0)
		*status = fpl->nf;
	return hleLogDebug(LOG_sceKernel, 0);
}

/* Variable length pools. Their blocks are linked in the guest's memory, as the kernel does it. */

static KernelObject *vpl_create(void)
{
	VPL *vpl = (VPL *)pool_alloc(sizeof(VPL));

	if (vpl)
		vpl->alloc.grain = 8;
	return (KernelObject *)vpl;
}

static void vpl_destroy(KernelObject *o)
{
	VPL *vpl = (VPL *)o;

	wait_list_free(&vpl->waits);
	block_alloc_shutdown(&vpl->alloc);
	pool_free(vpl);
}

static void vpl_do_state(PointerWrap *p, KernelObject *o)
{
	VPL *vpl      = (VPL *)o;
	const int ver = state_section(p, "VPL", 1, 2);

	if (!ver)
		return;
	STATE_DO(p, vpl->nv);
	STATE_DO(p, vpl->address);
	wait_list_do_state_waiting(p, &vpl_waits, &vpl->waits);
	block_alloc_do_state(p, &vpl->alloc);
	wait_list_do_state_paused(p, &vpl_waits, &vpl->waits);
	if (ver >= 2)
		STATE_DO(p, vpl->header);
	state_section_end(p, "VPL");
}

const kernel_type_t kernel_vpl_type = {
	SCE_KERNEL_TMID_Vpl, "VPL", SCE_KERNEL_ERROR_UNKNOWN_VPLID, vpl_create, vpl_destroy, vpl_do_state
};

static VPL *get_vpl(SceUID id, u32 *error)
{
	return (VPL *)kernel_object_get(id, &kernel_vpl_type, error);
}

static SceKernelVplBlock *vpl_block(u32 ptr)
{
	return (SceKernelVplBlock *)GetPointerWriteUnchecked(ptr);
}

static u32 first_block(const SceKernelVplHeader *h)
{
	return h->startPtr + 0x18;
}

static u32 last_block(const SceKernelVplHeader *h)
{
	return h->startPtr + h->sizeMinus8;
}

/* What an allocated block has for next. */
static u32 sentinel(const SceKernelVplHeader *h)
{
	return h->startPtr + 8;
}

static void init_header(SceKernelVplHeader *h, u32 ptr, u32 size)
{
	SceKernelVplBlock *last;

	h->startPtr          = ptr;
	h->startPtr2         = ptr;
	h->sentinel          = ptr + 7;
	h->sizeMinus8        = size - 8;
	h->allocatedInBlocks = 0;
	h->nextFreeBlock     = first_block(h);

	h->firstBlock.next = last_block(h);
	/* Includes its own header, which is one block. */
	h->firstBlock.sizeInBlocks = (size - 0x28) / 8 + 1;

	last               = vpl_block(last_block(h));
	last->next         = first_block(h);
	last->sizeInBlocks = 0;
}

static u32 header_allocate(SceKernelVplHeader *h, u32 size)
{
	const u32 blocks = ((size + 7) / 8) + 1;
	u32 prev         = h->nextFreeBlock;

	if (!IsValidRange(prev, sizeof(SceKernelVplBlock)))
	{
		ERROR_LOG(LOG_sceKernel, "VPL: nextFreeBlock invalid.");
		return (u32)-1;
	}
	do
	{
		SceKernelVplBlock *before = vpl_block(prev);
		u32 b                     = before->next;
		SceKernelVplBlock *block;

		if (!IsValidRange(b, sizeof(SceKernelVplBlock)))
			break;
		block = vpl_block(b);
		if (block->sizeInBlocks > blocks)
		{
			/* Its end becomes a block of its own, that never gets into the list of free ones. */
			block->sizeInBlocks  -= blocks;
			b                    += block->sizeInBlocks * 8;
			block                 = vpl_block(b);
			block->sizeInBlocks   = blocks;
			block->next           = before->next;
		}
		if (block->sizeInBlocks == blocks)
		{
			h->allocatedInBlocks += blocks;
			before->next          = block->next;
			h->nextFreeBlock      = prev;
			block->next           = sentinel(h);
			return b + 8;
		}
		prev = b;
	} while (prev != h->nextFreeBlock);
	return (u32)-1;
}

/* Puts a block between two free ones, and makes one of those that touch. */
static void link_free_block(SceKernelVplHeader *h, u32 b, u32 prev, u32 next)
{
	SceKernelVplBlock *block  = vpl_block(b);
	SceKernelVplBlock *before = vpl_block(prev);

	h->allocatedInBlocks -= block->sizeInBlocks;
	h->nextFreeBlock      = prev;

	/* Make sure we don't consider it free later by erasing the magic. */
	block->next = next;
	if (b + block->sizeInBlocks * 8 == next && vpl_block(next)->sizeInBlocks != 0)
	{
		block->next          = vpl_block(next)->next;
		block->sizeInBlocks += vpl_block(next)->sizeInBlocks;
	}

	if (prev + before->sizeInBlocks * 8 == b)
	{
		before->sizeInBlocks += block->sizeInBlocks;
		before->next          = block->next;
	}
	else
		before->next = b;
}

static bool header_free(SceKernelVplHeader *h, u32 ptr)
{
	const u32 last = last_block(h);
	const u32 b    = ptr - 8;
	u32 prev       = last;

	/* Is it even in the right range?  Can't be the last block, which is always 0. */
	if (!IsValidRange(b, sizeof(SceKernelVplBlock)) || ptr < first_block(h) || ptr >= last)
		return false;
	/* Great, let's check if it matches our magic. */
	if (vpl_block(b)->next != sentinel(h) || vpl_block(b)->sizeInBlocks > h->allocatedInBlocks)
		return false;

	do
	{
		const u32 next = vpl_block(prev)->next;

		/* Already free. */
		if (next == b)
			return false;
		if (next > b)
		{
			link_free_block(h, b, prev, next);
			return true;
		}
		prev = next;
	} while (IsValidRange(prev, sizeof(SceKernelVplBlock)) && prev != last);

	/* TODO: Log? */
	return false;
}

/* NULL for a pool out of an older state, which uses the block allocator instead. */
static SceKernelVplHeader *vpl_header(const VPL *vpl)
{
	return GUEST_PTR(SceKernelVplHeader, vpl->header);
}

/* Writes the address there, or false if it doesn't fit. */
static bool take_vpl_memory(VPL *vpl, u32 size, u32 addrPtr)
{
	SceKernelVplHeader *header = vpl_header(vpl);
	u32 addr;

	if (header)
		addr = header_allocate(header, size);
	else
	{
		/* Padding (normally used to track the allocation.) */
		size += 8;
		addr  = block_alloc(&vpl->alloc, &size, true, "VplAllocate");
	}
	if (addr == (u32)-1)
		return false;
	WriteOrException_U32(addr, addrPtr);
	return true;
}

static bool unlock_vpl(KernelObject *o, void *waiter, int result, bool *woke)
{
	const PoolWaitingThread *thread = (const PoolWaitingThread *)waiter;
	u32 error;

	if (!wait_verify(thread->threadID, WAITTYPE_VPL, o->uid))
		return true;
	/* If result is an error code, we're just letting it go. */
	if (result == 0 && !take_vpl_memory((VPL *)o, __KernelGetWaitValue(thread->threadID, &error), thread->addrPtr))
		return false;
	wait_resume(thread->threadID, result);
	*woke = true;
	return true;
}

static void vpl_begin_callback(SceUID threadID, SceUID prevCallbackId)
{
	log_begin_callback("sceKernelAllocateVplCB", "vpl", wait_begin_callback(&vpl_waits, threadID, prevCallbackId));
}

static void vpl_end_callback(SceUID threadID, SceUID prevCallbackId)
{
	if (wait_end_callback(&vpl_waits, threadID, prevCallbackId, unlock_vpl) == WAIT_CB_RESUMED_WAIT)
		DEBUG_LOG(LOG_sceKernel, "sceKernelAllocateVplCB: Resuming vpl wait from callback");
}

static bool is_vpl_fifo(const VPL *vpl)
{
	return (vpl->nv.attr & PSP_VPL_ATTR_MASK_ORDER) == PSP_VPL_ATTR_FIFO;
}

static void vpl_timeout(u64 userdata, int cyclesLate)
{
	const SceUID threadID = (SceUID)userdata;
	u32 error;
	const SceUID uid      = __KernelGetWaitID(threadID, WAITTYPE_VPL, &error);
	VPL *vpl;

	(void)cyclesLate;
	wait_timed_out(&vpl_waits, threadID);

	/* If in FIFO mode, that may have cleared another thread to wake up. */
	vpl = get_vpl(uid, &error);
	if (vpl && is_vpl_fifo(vpl))
		wake_waiters(&vpl_waits, &vpl->waits, &vpl->base, unlock_vpl, true);
}

static void sort_vpl_threads(VPL *vpl)
{
	/* Remove any that are no longer waiting. */
	wait_list_cleanup(&vpl_waits, &vpl->waits, vpl->base.uid);
	if ((vpl->nv.attr & PSP_VPL_ATTR_PRIORITY) != 0)
		wait_list_sort(&vpl_waits, &vpl->waits);
}

SceUID sceKernelCreateVpl(const char *name, int partition, u32 attr, u32 vplSize, u32 optPtr)
{
	BlockAllocator *allocator;
	u32 allocSize;
	u32 memBlockPtr;
	VPL *vpl;
	SceUID id;

	if (!name)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ERROR, "invalid name");
	/* The same range as for sceKernelCreateFpl. */
	if (partition < 1 || partition > 6)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT, "invalid partition %d", partition);

	allocator = BlockAllocatorFromID(partition);
	if (!allocator)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_PERM, "invalid partition %d", partition);

	if (((attr & ~PSP_VPL_ATTR_KNOWN) & ~0xFF) != 0)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ATTR, "invalid attr parameter: %08x", attr);
	if (vplSize == 0)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_MEMSIZE, "invalid size");
	/* Block Allocator seems to A-OK this, let's stop it here. */
	if (vplSize >= 0x80000000)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY, "way too big size");

	/* Can't have that little space in a Vpl, sorry. */
	if (vplSize <= 0x30)
		vplSize = 0x1000;
	vplSize = (vplSize + 7) & ~7;

	/* We ignore the upalign to 256 and do it ourselves by 8. */
	allocSize   = vplSize;
	memBlockPtr = alloc_pool(allocator, &allocSize, (attr & PSP_VPL_ATTR_HIGHMEM) != 0, "VPL", name);
	if (memBlockPtr == (u32)-1)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY, "failed to allocate %i bytes of pool data", vplSize);

	vpl = (VPL *)vpl_create();
	if (!vpl)
	{
		block_free(allocator, memBlockPtr);
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY);
	}
	id = kernel_object_add(&vpl->base, &kernel_vpl_type);

	strncpy(vpl->nv.name, name, KERNELOBJECT_MAX_NAME_LENGTH);
	vpl->nv.attr     = attr;
	vpl->nv.size     = sizeof(vpl->nv);
	vpl->nv.poolSize = vplSize - 0x20;
	vpl->nv.freeSize = vpl->nv.poolSize;

	/* A vpl normally has accounting stuff in the first 32 bytes. */
	vpl->address = memBlockPtr + 0x20;
	block_alloc_init(&vpl->alloc, vpl->address, vpl->nv.poolSize);

	vpl->header = memBlockPtr;
	init_header((SceKernelVplHeader *)GetPointerWriteUnchecked(memBlockPtr), memBlockPtr, vplSize);

	DEBUG_LOG(LOG_sceKernel, "%x=sceKernelCreateVpl(\"%s\", block=%i, attr=%i, size=%i)",
		id, name, partition, vpl->nv.attr, vpl->nv.poolSize);

	if (optPtr != 0 && IsValid4AlignedAddress(optPtr))
	{
		const u32 size = ReadUnchecked_U32(optPtr);

		if (size > 4)
			WARN_LOG(LOG_sceKernel, "sceKernelCreateVpl(): unsupported options parameter, size = %d", size);
	}
	return hleNoLog(id);
}

int sceKernelDeleteVpl(SceUID uid)
{
	u32 error;
	VPL *vpl = get_vpl(uid, &error);

	if (!vpl)
		return hleLogError(LOG_sceKernel, error);

	DEBUG_LOG(LOG_sceKernel, "sceKernelDeleteVpl(%i)", uid);
	if (wait_list_clear(&vpl_waits, &vpl->base, SCE_KERNEL_ERROR_WAIT_DELETE, unlock_vpl))
		hleReSchedule("vpl deleted");
	free_pool(vpl->address);
	kernel_object_destroy(uid, &kernel_vpl_type);
	return hleNoLog(0);
}

/* Returns 0 if it was allocated. NULL as *out is for invalid parameters (e.g. don't check callbacks,
 * etc.) */
static u32 try_vpl(SceUID uid, u32 size, u32 addrPtr, bool trying, const char *func, VPL **out)
{
	u32 error;
	VPL *vpl = get_vpl(uid, &error);

	*out = NULL;
	if (!vpl)
		return error;
	if (size == 0 || size > (u32)vpl->nv.poolSize)
	{
		/* Some games do a lot of 0-sized allocations, ignore. */
		if (size != 0)
			WARN_LOG(LOG_sceKernel, "%s(vpl=%i, size=%i, ptrout=%08x): invalid size", func, uid, size, addrPtr);
		return SCE_KERNEL_ERROR_ILLEGAL_MEMSIZE;
	}

	VERBOSE_LOG(LOG_sceKernel, "%s(vpl=%i, size=%i, ptrout=%08x)", func, uid, size, addrPtr);
	*out = vpl;

	/* For some reason, try doesn't follow the same rules... */
	if (!trying && is_vpl_fifo(vpl))
	{
		sort_vpl_threads(vpl);
		/* Can't allocate, blocked by FIFO queue. */
		if (vpl->waits.count > 0)
			return SCE_KERNEL_ERROR_NO_MEMORY;
	}
	return take_vpl_memory(vpl, size, addrPtr) ? 0 : SCE_KERNEL_ERROR_NO_MEMORY;
}

static int allocate_vpl(SceUID uid, u32 size, u32 addrPtr, u32 timeoutPtr, bool callbacks, const char *func)
{
	VPL *vpl;
	const u32 error = try_vpl(uid, size, addrPtr, false, func, &vpl);

	if (vpl)
	{
		if (callbacks)
			hleCheckCurrentCallbacks();

		if (error == SCE_KERNEL_ERROR_NO_MEMORY)
		{
			/* Allocating does more before setting up the timeout, so short ones time out at once more often. */
			if (__KernelWaitTimesOutAtOnce(timeoutPtr, 117, 17))
				return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_WAIT_TIMEOUT, "timed out at once");

			wait_list_remove_thread(&vpl_waits, &vpl->waits, __KernelGetCurThread());
			wait_for_pool(&vpl_waits, &vpl->waits, addrPtr);
			__KernelWaitCurThreadWithTimeout(WAITTYPE_VPL, uid, size, timeoutPtr, callbacks, "vpl waited");
		}
		/* If anyone else was waiting, the allocation causes a delay. */
		else if (error == 0 && vpl->waits.count > 0)
			return hleDelayResult(hleLogDebug(LOG_sceKernel, error), "vpl allocated", 50);
	}
	return hleLogDebugOrError(LOG_sceKernel, error);
}

int sceKernelAllocateVpl(SceUID uid, u32 size, u32 addrPtr, u32 timeoutPtr)
{
	return allocate_vpl(uid, size, addrPtr, timeoutPtr, false, "sceKernelAllocateVpl");
}

int sceKernelAllocateVplCB(SceUID uid, u32 size, u32 addrPtr, u32 timeoutPtr)
{
	return allocate_vpl(uid, size, addrPtr, timeoutPtr, true, "sceKernelAllocateVplCB");
}

int sceKernelTryAllocateVpl(SceUID uid, u32 size, u32 addrPtr)
{
	VPL *vpl;

	return hleLogDebug(LOG_sceKernel, try_vpl(uid, size, addrPtr, true, "sceKernelTryAllocateVpl", &vpl));
}

int sceKernelFreeVpl(SceUID uid, u32 addr)
{
	SceKernelVplHeader *header;
	u32 error;
	VPL *vpl;

	if (addr && !IsValidAddress(addr))
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "invalid address");

	VERBOSE_LOG(LOG_sceKernel, "sceKernelFreeVpl(%i, %08x)", uid, addr);
	vpl = get_vpl(uid, &error);
	if (!vpl)
		return hleLogError(LOG_sceKernel, error, "invalid vpl");

	header = vpl_header(vpl);
	if (!(header ? header_free(header, addr) : block_free_exact(&vpl->alloc, addr)))
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_MEMBLOCK, "unable to free");

	/* In FIFO, we stop at the first one that can't wake. */
	sort_vpl_threads(vpl);
	if (wake_waiters(&vpl_waits, &vpl->waits, &vpl->base, unlock_vpl, is_vpl_fifo(vpl)))
		hleReSchedule("vpl freed");
	return hleNoLog(0);
}

int sceKernelCancelVpl(SceUID uid, u32 numWaitThreadsPtr)
{
	u32 error;
	VPL *vpl = get_vpl(uid, &error);

	if (!vpl)
		return hleLogError(LOG_sceKernel, error, "invalid vpl");

	vpl->nv.numWaitThreads = vpl->waits.count;
	if (IsValid4AlignedAddress(numWaitThreadsPtr))
		WriteUnchecked_U32(vpl->nv.numWaitThreads, numWaitThreadsPtr);
	if (wait_list_clear(&vpl_waits, &vpl->base, SCE_KERNEL_ERROR_WAIT_CANCEL, unlock_vpl))
		hleReSchedule("vpl canceled");
	return hleLogDebug(LOG_sceKernel, 0);
}

int sceKernelReferVplStatus(SceUID uid, u32 infoPtr)
{
	u32 error;
	VPL *vpl = get_vpl(uid, &error);
	const SceKernelVplHeader *header;
	SceKernelVplInfo *info;

	if (!vpl)
		return hleLogError(LOG_sceKernel, error, "invalid vpl");

	sort_vpl_threads(vpl);
	vpl->nv.numWaitThreads = vpl->waits.count;
	header = vpl_header(vpl);
	/* Size less the header and number of allocated bytes. */
	if (header)
		vpl->nv.freeSize = header->sizeMinus8 + 8 - 0x20 - header->allocatedInBlocks * 8;
	else
		vpl->nv.freeSize = block_total_free(&vpl->alloc);
	info = GUEST_PTR(SceKernelVplInfo, infoPtr);
	if (info && info->size != 0)
		*info = vpl->nv;
	return hleLogDebug(LOG_sceKernel, 0);
}

/* The partitions */

BlockAllocator *BlockAllocatorFromID(int id)
{
	/* A kernel module gets the privileged partitions whichever entry point it came in through -
	 * threads/tls/kernel/partition records sceKernelCreateTlspl accepting 1, 3 and 4 from a
	 * kernel module and refusing them from user mode, and it reaches the kernel through the
	 * ordinary ThreadManForUser NID either way. hleIsKernelMode() alone only catches the case
	 * where the export itself is kernel-only. */
	const bool kernelMode = hleIsKernelMode() || __KernelCurThreadIsKernelMode();

	switch (id)
	{
	case KERNEL_PARTITION_ID:
	case 3:
	case 4:
		return kernelMode ? &kernelMemory : NULL;
	case USER_PARTITION_ID:
	case 6:
		return &userMemory;
	case 8:
	case 10:
		return kernelMode ? &userMemory : NULL;
	case VSHELL_PARTITION_ID:
		return &volatileMemory;
	default:
		return NULL;
	}
}

/* The allocator BlockAllocatorToID named, whoever is asking: a savestate restores the partition
 * a block was in, which the caller's privilege has nothing to do with - and while it loads, the
 * thread that would be asked about may already be gone. */
static BlockAllocator *allocator_from_saved_id(int id)
{
	switch (id)
	{
	case KERNEL_PARTITION_ID: return &kernelMemory;
	case USER_PARTITION_ID:   return &userMemory;
	case VSHELL_PARTITION_ID: return &volatileMemory;
	default:                  return NULL;
	}
}

int BlockAllocatorToID(const BlockAllocator *alloc)
{
	if (alloc == &kernelMemory)
		return KERNEL_PARTITION_ID;
	if (alloc == &userMemory)
		return USER_PARTITION_ID;
	if (alloc == &volatileMemory)
		return VSHELL_PARTITION_ID;
	return 0;
}

BlockAllocator *BlockAllocatorFromAddr(u32 addr)
{
	addr &= 0x3FFFFFFF;
	if (IsKernelAndNotVolatileAddress(addr))
		return &kernelMemory;
	if (IsKernelAddress(addr))
		return &volatileMemory;
	if (IsRAMAddress(addr))
		return &userMemory;
	return NULL;
}

/* For a savestate to be loaded into, which names the allocator if it is new enough. */
static KernelObject *memory_create(void)
{
	PartitionMemoryBlock *block = (PartitionMemoryBlock *)pool_alloc(sizeof(PartitionMemoryBlock));

	if (block)
	{
		block->alloc   = &userMemory;
		block->address = (u32)-1;
	}
	return (KernelObject *)block;
}

static void memory_destroy(KernelObject *o)
{
	PartitionMemoryBlock *block = (PartitionMemoryBlock *)o;

	if (block->address != (u32)-1 && block->alloc)
		block_free(block->alloc, block->address);
	pool_free(block);
}

static void memory_do_state(PointerWrap *p, KernelObject *o)
{
	PartitionMemoryBlock *block = (PartitionMemoryBlock *)o;
	const int ver               = state_section(p, "PMB", 1, 2);

	if (!ver)
		return;
	STATE_DO(p, block->address);
	STATE_DO(p, block->name);
	if (ver >= 2)
	{
		int id = BlockAllocatorToID(block->alloc);

		STATE_DO(p, id);
		block->alloc = allocator_from_saved_id(id);
	}
	state_section_end(p, "PMB");
}

const kernel_type_t kernel_memory_type = {
	PPSSPP_KERNEL_TMID_PMB, "MemoryPart", SCE_KERNEL_ERROR_UNKNOWN_UID, memory_create, memory_destroy, memory_do_state
};

static PartitionMemoryBlock *get_memory(SceUID id, u32 *error)
{
	return (PartitionMemoryBlock *)kernel_object_get(id, &kernel_memory_type, error);
}

/* The SceUID, or 0 if there is no room. */
static SceUID alloc_memory(BlockAllocator *allocator, const char *name, u32 size, int type, u32 addr)
{
	PartitionMemoryBlock *block = (PartitionMemoryBlock *)memory_create();

	if (!block)
		return 0;
	block->alloc = allocator;
	strncpy(block->name, name, sizeof(block->name) - 1);

	if (type == PSP_SMEM_Addr)
		block->address = block_alloc_at(allocator, addr & ~0xFF, size, block->name);
	else if (type == PSP_SMEM_LowAligned || type == PSP_SMEM_HighAligned)
		block->address = block_alloc_aligned(allocator, &size, 0x100, addr, type == PSP_SMEM_HighAligned, block->name);
	else
		block->address = block_alloc(allocator, &size, type == PSP_SMEM_High, block->name);

	if (block->address == (u32)-1)
	{
		pool_free(block);
		return 0;
	}
	return kernel_object_add(&block->base, &kernel_memory_type);
}

static u32 sceKernelMaxFreeMemSize(void)
{
	return hleLogDebug(LOG_sceKernel, block_largest_free(&userMemory));
}

static u32 sceKernelTotalFreeMemSize(void)
{
	return hleLogDebug(LOG_sceKernel, block_total_free(&userMemory));
}

int sceKernelAllocPartitionMemory(int partition, const char *name, int type, u32 size, u32 addr)
{
	BlockAllocator *allocator;
	SceUID uid;

	if (type < PSP_SMEM_Low || type > PSP_SMEM_HighAligned)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_MEMBLOCKTYPE, "invalid type %x", type);
	/* Alignment is only allowed for powers of 2. */
	if ((type == PSP_SMEM_LowAligned || type == PSP_SMEM_HighAligned) && ((addr & (addr - 1)) != 0 || addr == 0))
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ALIGNMENT_SIZE, "invalid alignment %x", addr);
	/* SysMemUserForUser and SysMemForKernel both land here, and sysmem/partitions shows they
	 * report an out-of-range partition differently - ILLEGAL_ARGUMENT from the user entry point,
	 * ILLEGAL_PARTITION from the kernel one. hleIsKernelMode() is exactly "came in through the
	 * kernel NID", which is the distinction being made. */
	if (partition < 1 || partition > 6)
	{
		const u32 error = hleIsKernelMode() ? SCE_KERNEL_ERROR_ILLEGAL_PARTITION : SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT;

		return hleLogWarning(LOG_sceKernel, error, "invalid partition %x", partition);
	}

	allocator = BlockAllocatorFromID(partition);
	if (!allocator)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_PARTITION, "invalid partition %x", partition);
	if (!name)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ERROR, "invalid name");
	if (size == 0)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_MEMBLOCK_ALLOC_FAILED, "invalid size %x", size);

	uid = alloc_memory(allocator, name, size, type, addr);
	if (uid == 0)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_MEMBLOCK_ALLOC_FAILED);
	return hleLogDebug(LOG_sceKernel, uid);
}

int sceKernelFreePartitionMemory(int id)
{
	DEBUG_LOG(LOG_sceKernel, "sceKernelFreePartitionMemory(%d)", id);
	return hleNoLog(kernel_object_destroy(id, &kernel_memory_type));
}

u32 sceKernelGetBlockHeadAddr(int id)
{
	u32 error;
	const PartitionMemoryBlock *block = get_memory(id, &error);

	/* TODO: return value? */
	if (!block)
		return hleLogError(LOG_sceKernel, 0, "sceKernelGetBlockHeadAddr failed(%i)", id);
	return hleLogDebug(LOG_sceKernel, block->address, "addr: %08x", block->address);
}

static u32 sceKernelAllocMemoryBlock(const char *pname, u32 type, u32 size, u32 paramsAddr)
{
	SceUID uid;

	if (IsValid4AlignedAddress(paramsAddr) && ReadUnchecked_U32(paramsAddr) != 4)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT, "unsupported params size %d", ReadUnchecked_U32(paramsAddr));
	if (type != PSP_SMEM_High && type != PSP_SMEM_Low)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_MEMBLOCKTYPE, "unsupported type %d", type);
	if (size == 0)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_MEMBLOCK_ALLOC_FAILED, "invalid size %x", size);
	if (!pname)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ERROR, "NULL name");

	uid = alloc_memory(&userMemory, pname, size, type, 0);
	if (uid == 0)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_MEMBLOCK_ALLOC_FAILED, "allocation failed");
	return hleLogDebugOrError(LOG_sceKernel, uid, "sceKernelAllocMemoryBlock");
}

static u32 sceKernelFreeMemoryBlock(u32 uid)
{
	return hleLogDebugOrError(LOG_sceKernel, kernel_object_destroy(uid, &kernel_memory_type));
}

static u32 sceKernelGetMemoryBlockAddr(u32 uid, u32 addr)
{
	u32 error;
	const PartitionMemoryBlock *block = get_memory(uid, &error);

	if (!block)
		return hleLogError(LOG_sceKernel, 0, "failed");
	WriteOrException_U32(block->address, addr);
	return hleLogDebug(LOG_sceKernel, 0, "block address: %08x", block->address);
}

/* Real name per uofw's src/kd/sysmem/exports.exp: sceKernelTotalMemSize - the total size (not
 * free size, see sceKernelMaxFreeMemSize above) of the user memory partition. */
static u32 sceKernelTotalMemSize(void)
{
	/* The partition's own range, which survives savestates (see PSP_GetUserPartitionEnd). */
	return hleLogDebug(LOG_sceKernel, userMemory.range_size);
}

/* The rest of the module */

/* What does not fit is dropped. */
typedef struct
{
	char text[1024];
	size_t length;
} line_t;

static void line_add(line_t *line, const char *text, size_t length)
{
	if (length > sizeof(line->text) - 1 - line->length)
		length = sizeof(line->text) - 1 - line->length;
	memcpy(line->text + line->length, text, length);
	line->length            += length;
	line->text[line->length] = '\0';
}

static void line_add_number(line_t *line, const char *format, u32 value)
{
	char number[16];

	snprintf(number, sizeof(number), format, value);
	line_add(line, number, strlen(number));
}

static int sceKernelPrintf(const char *format)
{
	bool supported = true;
	int param      = 1;
	line_t line;
	size_t length;
	size_t i;

	if (!format)
		return hleNoLog(-1);

	line.text[0] = '\0';
	line.length  = 0;

	/* Each printf is a separate line already in the log, so don't double space.
	 * This does mean we break up strings, unfortunately. */
	length = strlen(format);
	if (length > 0 && format[length - 1] == '\n')
		length--;

	for (i = 0; supported && i < length; i++)
	{
		const char *percent = (const char *)memchr(format + i, '%', length - i);
		const size_t next   = percent ? (size_t)(percent - format) : length;

		line_add(&line, format + i, next - i);
		if (!percent)
			break;
		i = next + 1;
		if (i >= length)
		{
			supported = false;
			break;
		}

		switch (format[i])
		{
		case '%':
			line_add(&line, "%", 1);
			break;
		case 's':
		{
			const char *s = GetCharPointer(PARAM(param++));

			if (!s)
				s = "(null)";
			line_add(&line, s, strlen(s));
			break;
		}
		case 'd':
		case 'i':
			line_add_number(&line, "%d", PARAM(param++));
			break;
		case 'u':
			line_add_number(&line, "%u", PARAM(param++));
			break;
		case 'x':
			line_add_number(&line, "%x", PARAM(param++));
			break;
		case 'X':
			line_add_number(&line, "%X", PARAM(param++));
			break;
		case 'p':
			line_add_number(&line, "%08x", PARAM(param++));
			break;
		case '0':
			if (i + 3 > length || format[i + 1] != '8' || (format[i + 2] != 'x' && format[i + 2] != 'X'))
				supported = false;
			else
			{
				line_add_number(&line, format[i + 2] == 'x' ? "%08x" : "%08X", PARAM(param++));
				i += 2;
			}
			break;
		case 'f':
		{
			char number[32];
			float f;

			memcpy(&f, &PARAM(param++), sizeof(f));
			snprintf(number, sizeof(number), "%g", f);
			line_add(&line, number, strlen(number));
			break;
		}
		default:
			supported = false;
			break;
		}

		if (param > 6)
			supported = false;
	}

	/* Scrub for beeps and backspaces. */
	for (i = 0; i < line.length; i++)
	{
		if (line.text[i] == 7 || line.text[i] == 8)
			line.text[i] = ' ';
	}

	/* Just in case there were embedded strings that had \n's. */
	if (line.length > 0 && line.text[line.length - 1] == '\n')
		line.text[line.length - 1] = '\0';

	if (!supported)
		return hleLogError(LOG_Printf, 0, "UNIMPL fmt (%.*s, %08x, %08x, %08x)", (int)length, format, PARAM(1), PARAM(2), PARAM(3));
	return hleLogInfo(LOG_Printf, 0, "\"%s\"", line.text);
}

/* Each of the calls is for the versions of its time. */
static int set_sdk_version(const char *func, int version, bool known)
{
	if (!known)
		WARN_LOG(LOG_sceKernel, "%s unknown SDK: %x", func, version);
	sdkVersion     = version;
	version_flags |= SCE_KERNEL_HASCOMPILEDSDKVERSION;
	return hleLogDebug(LOG_sceKernel, 0);
}

static int sceKernelSetCompiledSdkVersion(int version)
{
	bool known = false;

	switch (version & 0xFFFF0000)
	{
	case 0x01000000:
	case 0x01050000:
	case 0x02000000:
	case 0x02050000:
	case 0x02060000:
	case 0x02070000:
	case 0x02080000:
	case 0x03000000:
	case 0x03010000:
	case 0x03030000:
	case 0x03040000:
	case 0x03050000:
	case 0x03060000:
		known = true;
		break;
	default:
		break;
	}
	return set_sdk_version("sceKernelSetCompiledSdkVersion", version, known);
}

static int sceKernelSetCompiledSdkVersion370(int version)
{
	return set_sdk_version("sceKernelSetCompiledSdkVersion370", version, (version >> 16) == 0x0307);
}

static int sceKernelSetCompiledSdkVersion380_390(int version)
{
	const int v = version >> 16;

	return set_sdk_version("sceKernelSetCompiledSdkVersion380_390", version, v == 0x0308 || v == 0x0309);
}

static int sceKernelSetCompiledSdkVersion395(int version)
{
	const int v = version >> 8;

	return set_sdk_version("sceKernelSetCompiledSdkVersion395", version,
		v == 0x040000 || v == 0x040001 || v == 0x040005 || v == 0x030905 || v == 0x030906);
}

static int sceKernelSetCompiledSdkVersion401_402(int version)
{
	const int v = version >> 16;

	return set_sdk_version("sceKernelSetCompiledSdkVersion401_402", version, v == 0x0401 || v == 0x0402);
}

static int sceKernelSetCompiledSdkVersion500_505(int version)
{
	const int v = version >> 16;

	return set_sdk_version("sceKernelSetCompiledSdkVersion500_505", version, v == 0x0500 || v == 0x0505);
}

static int sceKernelSetCompiledSdkVersion507(int version)
{
	return set_sdk_version("sceKernelSetCompiledSdkVersion507", version, (version >> 16) == 0x0507);
}

static int sceKernelSetCompiledSdkVersion600_602(int version)
{
	const int v = version >> 16;

	return set_sdk_version("sceKernelSetCompiledSdkVersion600_602", version, v >= 0x0600 && v <= 0x0602);
}

static int sceKernelSetCompiledSdkVersion603_605(int version)
{
	const int v = version >> 16;

	return set_sdk_version("sceKernelSetCompiledSdkVersion603_605", version, v >= 0x0603 && v <= 0x0605);
}

/* Any other than 6.06 would crash. */
static int sceKernelSetCompiledSdkVersion606(int version)
{
	return set_sdk_version("sceKernelSetCompiledSdkVersion606", version, (version >> 16) == 0x0606);
}

int sceKernelGetCompiledSdkVersion(void)
{
	return (version_flags & SCE_KERNEL_HASCOMPILEDSDKVERSION) ? sdkVersion : 0;
}

static int sceKernelSetCompilerVersion(int version)
{
	compilerVersion = version;
	version_flags  |= SCE_KERNEL_HASCOMPILERVERSION;
	return hleLogDebug(LOG_sceKernel, 0);
}

/* These have no known name. Evangelion Jo calls them, and goes on with a 0. */
static u32 SysMemUserForUser_D8DE5C1E(void)
{
	return hleLogError(LOG_sceKernel, 0, "UNIMPL");
}

static u32 SysMemUserForUser_945E45DA(void)
{
	return hleLogError(LOG_sceKernel, 0, "UNIMPL");
}

/* Pools with a block for each thread: thread-local storage */

static KernelObject *tlspl_create(void)
{
	return (KernelObject *)pool_alloc(sizeof(TLSPL));
}

static void tlspl_destroy(KernelObject *o)
{
	TLSPL *tls = (TLSPL *)o;

	wait_list_free(&tls->waits);
	uid_list_free(&tls->usage);
	pool_free(tls);
}

static void tlspl_do_state(PointerWrap *p, KernelObject *o)
{
	TLSPL *tls    = (TLSPL *)o;
	const int ver = state_section(p, "TLS", 1, 2);

	if (!ver)
		return;
	STATE_DO(p, tls->ntls);
	STATE_DO(p, tls->address);
	if (ver >= 2)
		STATE_DO(p, tls->alignment);
	else
		tls->alignment = 4;
	wait_list_do_state_waiting(p, &tlspl_waits, &tls->waits);
	STATE_DO(p, tls->next);
	uid_list_do_state(p, &tls->usage);
	if ((u32)tls->usage.count != tls->ntls.totalBlocks || (u32)tls->next >= tls->ntls.totalBlocks || (u32)tls->ntls.index >= TLSPL_NUM_INDEXES)
		state_fail(p);
	state_section_end(p, "TLS");
}

const kernel_type_t kernel_tlspl_type = {
	SCE_KERNEL_TMID_Tlspl, "TLS", SCE_KERNEL_ERROR_UNKNOWN_TLSPL_ID, tlspl_create, tlspl_destroy, tlspl_do_state
};

static TLSPL *get_tlspl(SceUID id, u32 *error)
{
	return (TLSPL *)kernel_object_get(id, &kernel_tlspl_type, error);
}

static void do_state_end_checks(PointerWrap *p)
{
	uid_list_t *checks = &tlsplThreadEndChecks;
	const int count    = state_count(p, checks->count / 2, 2 * sizeof(SceUID));

	if (!uid_list_resize(checks, count * 2))
	{
		state_fail(p);
		return;
	}
	if (count > 0)
		state_do(p, checks->ids, count * 2 * sizeof(SceUID));
}

static void sort_tlspl_threads(TLSPL *tls)
{
	/* Remove any that are no longer waiting. */
	wait_list_cleanup(&tlspl_waits, &tls->waits, tls->base.uid);
	if ((tls->ntls.attr & PSP_TLSPL_ATTR_PRIORITY) != 0)
		wait_list_sort(&tlspl_waits, &tls->waits);
}

static u32 tls_block_address(const TLSPL *tls, int block)
{
	return tls->address + block * ((tls->ntls.blockSize + tls->alignment - 1) & ~(tls->alignment - 1));
}

/* Nothing happens if the thread has none in this pool. */
static void free_tls(TLSPL *tls, SceUID threadID)
{
	const int block = uid_list_find(&tls->usage, threadID);
	u32 address;
	int i;

	if (block < 0)
		return;

	/* Whenever freeing a block, clear it (even if it's not going to wake anyone.) */
	address = tls_block_address(tls, block);
	MemsetGuest(address, 0, tls->ntls.blockSize);

	/* First, let's remove the end check for the freeing thread. */
	for (i = uid_pairs_find(&tlsplThreadEndChecks, threadID); uid_pairs_is(&tlsplThreadEndChecks, i, threadID); i += 2)
	{
		if (tlsplThreadEndChecks.ids[i + 1] == tls->base.uid)
		{
			uid_pairs_remove_at(&tlsplThreadEndChecks, i);
			break;
		}
	}

	sort_tlspl_threads(tls);
	while (tls->waits.count > 0)
	{
		const SceUID waiting = *(const SceUID *)wait_list_at(&tlspl_waits, &tls->waits, 0);
		u32 addrPtr;
		u32 error;

		wait_list_remove(&tlspl_waits, &tls->waits, 0);
		/* This thread must've been woken up. */
		if (!wait_verify(waiting, WAITTYPE_TLSPL, tls->base.uid))
			continue;

		/* Otherwise, if there was a thread waiting, we were full, so this newly freed one is theirs. */
		tls->usage.ids[block] = waiting;
		/* _sceKernelAllocateTlspl waits with its address pointer as the wait value, sceKernelGetTlsAddr with 1. */
		addrPtr = __KernelGetWaitValue(waiting, &error);
		if (addrPtr != TLSPL_WAITVALUE_RETURN_ADDR)
			WriteOrException_U32(address, addrPtr);
		wait_resume(waiting, addrPtr != TLSPL_WAITVALUE_RETURN_ADDR ? 0 : (int)address);

		/* Gotta watch the thread to quit as well, since they've allocated now. */
		uid_pairs_add(&tlsplThreadEndChecks, waiting, tls->base.uid);

		/* No need to continue or free it, we're done. */
		return;
	}

	/* No one was waiting, so now we can really free it. */
	tls->usage.ids[block] = 0;
	tls->ntls.freeBlocks++;
}

static void tlspl_thread_end(SceUID threadID)
{
	u32 error;
	/* It wasn't waiting, was it? */
	TLSPL *tls = get_tlspl(__KernelGetWaitID(threadID, WAITTYPE_TLSPL, &error), &error);
	int i;

	if (tls)
		wait_list_remove_thread(&tlspl_waits, &tls->waits, threadID);

	/* Unlock all pools the thread had locked. */
	while (uid_pairs_is(&tlsplThreadEndChecks, i = uid_pairs_find(&tlsplThreadEndChecks, threadID), threadID))
	{
		tls = get_tlspl(tlsplThreadEndChecks.ids[i + 1], &error);
		uid_pairs_remove_at(&tlsplThreadEndChecks, i);
		if (tls)
			free_tls(tls, threadID);
	}
}

SceUID sceKernelCreateTlspl(const char *name, u32 partition, u32 attr, u32 blockSize, u32 count, u32 optionsPtr)
{
	BlockAllocator *allocator;
	u32 alignment = 4;
	u32 alignedSize;
	u32 totalSize;
	u32 blockPtr;
	TLSPL *tls;
	SceUID id;
	int index = 0;

	if (!name)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY, "invalid name");
	if ((attr & ~PSP_TLSPL_ATTR_KNOWN) >= 0x100)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ATTR, "invalid attr parameter: %08x", attr);
	/* Only 1-6 exist, in either privilege level: threads/tls/partition and its kernel-mode twin
	 * both record 7 and up returning ILLEGAL_ARGUMENT on a real PSP. What the privilege changes
	 * is the permission check below - 1, 3 and 4 are ILLEGAL_PERM from user mode and fine from
	 * kernel mode. */
	if (partition < 1 || partition > 6)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT, "invalid partition %d", partition);

	allocator = BlockAllocatorFromID(partition);
	if (!allocator)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_PERM, "invalid partition %x", partition);
	if (is_bad_pool_size(blockSize, count))
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_MEMSIZE, "invalid blockSize/count");

	while (index < TLSPL_NUM_INDEXES && tlsplUsedIndexes[index])
		index++;
	if (index == TLSPL_NUM_INDEXES)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_TOO_MANY_TLSPL, "ran out of indexes for TLS pools");

	/* Unless otherwise specified, we align to 4 bytes (a mips word.) */
	if (IsValidRange(optionsPtr, 8))
	{
		if (ReadUnchecked_U32(optionsPtr) >= 8)
			alignment = ReadUnchecked_U32(optionsPtr + 4);

		/* Note that 0 intentionally is allowed. */
		if ((alignment & (alignment - 1)) != 0)
			return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT, "alignment is not a power of 2: %d", alignment);
		/* This goes for 0, 1, and 2.  Can't have less than 4 byte alignment. */
		if (alignment < 4)
			alignment = 4;
	}

	/* Upalign.  Strangely, the sceKernelReferTlsplStatus value is the original. */
	alignedSize = (blockSize + alignment - 1) & ~(alignment - 1);
	/* The same as for sceKernelCreateFpl. */
	if ((u64)alignedSize * count > 0xFFFFFFFF)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_MEMSIZE, "aligned blockSize/count overflows");

	totalSize = alignedSize * count;
	blockPtr  = alloc_pool(allocator, &totalSize, (attr & PSP_TLSPL_ATTR_HIGHMEM) != 0, "TLS", name);
	if (blockPtr == (u32)-1)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY, "failed to allocate memory");

	tls = (TLSPL *)tlspl_create();
	if (!tls || !uid_list_resize(&tls->usage, count))
	{
		pool_free(tls);
		block_free(allocator, blockPtr);
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY);
	}
	id = kernel_object_add(&tls->base, &kernel_tlspl_type);

	tls->ntls.size = sizeof(tls->ntls);
	strncpy(tls->ntls.name, name, KERNELOBJECT_MAX_NAME_LENGTH);
	tls->ntls.attr          = attr;
	tls->ntls.index         = index;
	tls->ntls.blockSize     = blockSize;
	tls->ntls.totalBlocks   = count;
	tls->ntls.freeBlocks    = count;
	tls->address            = blockPtr;
	tls->alignment          = alignment;
	tlsplUsedIndexes[index] = true;
	return hleLogInfo(LOG_sceKernel, id);
}

int sceKernelDeleteTlspl(SceUID uid)
{
	u32 error;
	TLSPL *tls = get_tlspl(uid, &error);
	int i;

	if (!tls)
		return hleLogError(LOG_sceKernel, error, "bad tlspl");

	for (i = 0; i < tls->usage.count; i++)
	{
		const SceUID threadID = tls->usage.ids[i];

		if (threadID != 0 && threadID != __KernelGetCurThread())
			return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_TLSPL_IN_USE, "in use");
	}

	for (i = 0; i < tls->waits.count; i++)
	{
		const SceUID threadID = *(const SceUID *)wait_list_at(&tlspl_waits, &tls->waits, i);

		/* sceKernelGetTlsAddr returns a null address, _sceKernelAllocateTlspl an error. */
		if (wait_verify(threadID, WAITTYPE_TLSPL, uid))
			wait_resume(threadID, __KernelGetWaitValue(threadID, &error) != TLSPL_WAITVALUE_RETURN_ADDR ? (int)SCE_KERNEL_ERROR_WAIT_DELETE : 0);
	}
	hleReSchedule("deleted tlspl");

	free_pool(tls->address);
	tlsplUsedIndexes[tls->ntls.index] = false;
	kernel_object_destroy(uid, &kernel_tlspl_type);
	return hleLogDebug(LOG_sceKernel, 0);
}

static TLSPL *find_tlspl(SceUID uid)
{
	const int index = (uid >> 3) & (TLSPL_NUM_INDEXES - 1);
	KernelObject *o = NULL;
	u32 error;
	TLSPL *tls      = get_tlspl(uid, &error);

	if (tls || uid < 0)
		return tls;

	/* There's this weird behavior where it looks up by index.  Maybe we shouldn't use uids... */
	if (!tlsplUsedIndexes[index])
		return NULL;
	while ((o = kernel_object_next(o, &kernel_tlspl_type)) != NULL)
	{
		if (((TLSPL *)o)->ntls.index == index)
			return (TLSPL *)o;
	}
	return NULL;
}

/* Returns the current thread's block in the pool, allocating it if needed, or 0 if the pool is full. */
static u32 allocate_tls(TLSPL *tls)
{
	const SceUID threadID = __KernelGetCurThread();
	/* If the thread already has one, return it. */
	int block             = uid_list_find(&tls->usage, threadID);
	u32 address;
	u32 i;

	if (block >= 0)
		return tls_block_address(tls, block);

	for (i = 0; i < tls->ntls.totalBlocks && block < 0; i++)
	{
		/* The PSP doesn't give the same block out twice in a row, even if freed. */
		if (tls->usage.ids[tls->next] == 0)
			block = tls->next;
		tls->next = (tls->next + 1) % tls->ntls.totalBlocks;
	}
	if (block < 0)
		return 0;

	tls->usage.ids[block] = threadID;
	uid_pairs_add(&tlsplThreadEndChecks, threadID, tls->base.uid);
	tls->ntls.freeBlocks--;

	/* We clear the blocks upon first allocation (and also when they are freed, both are necessary.) */
	address = tls_block_address(tls, block);
	MemsetGuest(address, 0, tls->ntls.blockSize);
	return address;
}

static void wait_for_tls(TLSPL *tls)
{
	const SceUID threadID = __KernelGetCurThread();

	wait_list_insert(&tlspl_waits, &tls->waits, tls->waits.count, &threadID);
}

int sceKernelGetTlsAddr(SceUID uid)
{
	TLSPL *tls;
	u32 address;

	if (!__KernelIsDispatchEnabled() || __IsInInterrupt())
		return hleLogWarning(LOG_sceKernel, 0, "dispatch disabled");
	tls = find_tlspl(uid);
	if (!tls)
		return hleLogError(LOG_sceKernel, 0, "tlspl not found");

	address = allocate_tls(tls);
	if (address == 0)
	{
		wait_for_tls(tls);
		__KernelWaitCurThread(WAITTYPE_TLSPL, tls->base.uid, TLSPL_WAITVALUE_RETURN_ADDR, 0, false, "allocate tls");
		return hleLogDebug(LOG_sceKernel, 0, "waiting for tls alloc");
	}
	return hleLogDebug(LOG_sceKernel, address);
}

static void tlspl_timeout(u64 userdata, int cyclesLate)
{
	(void)cyclesLate;
	wait_timed_out(&tlspl_waits, (SceUID)userdata);
}

/* The kernel's check on a pointer from user mode: neither end may be a kernel address. */
static bool is_bad_user_ptr(u32 ptr, u32 size)
{
	if (!__KernelCurThreadIsKernelMode() && ((ptr | (ptr + size)) & 0x80000000) != 0)
		return true;
	return ptr != 0 && !IsValidRange(ptr, size);
}

/* The syscall behind usersystemlib's sceKernelGetTlsAddr, which calls it as (uid, &addr, NULL) when
 * the thread's cached address is null. Homebrew that has to run before usersystemlib.prx is loaded
 * (like plugins) inlines that code, so it imports this directly. Checked against threadman.prx.
 * We don't fill in the per-thread cache at $k0+0x40, so callers always take this path. */
int _sceKernelAllocateTlspl(SceUID uid, u32 addrPtr, u32 timeoutPtr)
{
	u32 error;
	TLSPL *tls;
	u32 address;

	if (is_bad_user_ptr(addrPtr, 4) || addrPtr == 0 || is_bad_user_ptr(timeoutPtr, 4))
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "bad pointer");
	if (__IsInInterrupt())
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_CONTEXT, "in interrupt");
	if (!__KernelIsDispatchEnabled())
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_CAN_NOT_WAIT, "dispatch disabled");

	/* Unlike sceKernelGetTlsAddr, no lookup by index. */
	tls = get_tlspl(uid, &error);
	if (!tls)
		return hleLogError(LOG_sceKernel, error, "tlspl not found");

	address = allocate_tls(tls);
	if (address == 0)
	{
		if (WAIT_TIMES_OUT_AT_ONCE(timeoutPtr))
			return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_WAIT_TIMEOUT, "timed out at once");
		wait_for_tls(tls);
		__KernelWaitCurThreadWithTimeout(WAITTYPE_TLSPL, uid, addrPtr, timeoutPtr, false, "allocate tls");
		return hleLogDebug(LOG_sceKernel, 0, "waiting for tls alloc");
	}

	WriteOrException_U32(address, addrPtr);
	return hleLogDebug(LOG_sceKernel, 0, "addr=%08x", address);
}

/* Parameters are an educated guess. */
int sceKernelFreeTlspl(SceUID uid)
{
	u32 error;
	TLSPL *tls = get_tlspl(uid, &error);

	WARN_LOG(LOG_sceKernel, "UNIMPL sceKernelFreeTlspl(%08x)", uid);
	if (!tls)
		return hleNoLog(error);
	/* We say "okay" even if nothing was freed. */
	free_tls(tls, __KernelGetCurThread());
	return hleNoLog(0);
}

int sceKernelReferTlsplStatus(SceUID uid, u32 infoPtr)
{
	u32 error;
	TLSPL *tls = get_tlspl(uid, &error);
	NativeTlspl *info;

	if (!tls)
		return hleLogError(LOG_sceKernel, error, "invalid tlspl");

	/* Update the waiting threads in case of deletions, etc. */
	sort_tlspl_threads(tls);
	tls->ntls.numWaitThreads = tls->waits.count;
	info = GUEST_PTR(NativeTlspl, infoPtr);
	if (info && info->size != 0)
		*info = tls->ntls;
	return hleLogDebug(LOG_sceKernel, 0);
}

/* All of it */

void __KernelMemoryInit(void)
{
	block_alloc_init(&kernelMemory, PSP_GetKernelMemoryBase(), PSP_GetKernelMemoryEnd() - PSP_GetKernelMemoryBase());
	block_alloc_init(&userMemory, PSP_GetUserMemoryBase(), PSP_GetUserPartitionEnd() - PSP_GetUserMemoryBase());
	block_alloc_init(&volatileMemory, PSP_GetVolatileMemoryStart(), PSP_GetVolatileMemoryEnd() - PSP_GetVolatileMemoryStart());

	MemsetGuest(PSP_GetKernelMemoryBase(), 0, PSP_GetKernelMemoryEnd() - PSP_GetKernelMemoryBase());
	MemsetGuest(PSP_GetUserMemoryBase(), 0, PSP_GetUserMemoryEnd() - PSP_GetUserMemoryBase());
	INFO_LOG(LOG_sceKernel, "Kernel and user memory pools initialized");

	version_flags   = 0;
	sdkVersion      = 0;
	compilerVersion = 0;
	memset(tlsplUsedIndexes, 0, sizeof(tlsplUsedIndexes));

	__KernelListenThreadEnd(tlspl_thread_end);

	__KernelRegisterWaitTypeFuncs(WAITTYPE_VPL, vpl_begin_callback, vpl_end_callback, vpl_timeout);
	__KernelRegisterWaitTypeFuncs(WAITTYPE_FPL, fpl_begin_callback, fpl_end_callback, fpl_timeout);
	__KernelRegisterWaitTypeFuncs(WAITTYPE_TLSPL, NULL, NULL, tlspl_timeout);

	/* The kernel statically allocates this memory, which has some code in it.
	 * It appears this is used for some common funcs in Kernel_Library (memcpy, lwmutex, suspend intr, etc.)
	 * Allocating this block is necessary to have the same memory semantics as real firmware. */
	block_alloc_at(&userMemory, PSP_GetUserMemoryBase(), 0x4000, "usersystemlib");
}

void SkipMemBlockInfo(PointerWrap *p)
{
	int map;

	if (!state_loading(p) || !state_section(p, "MemBlockInfo", 0, 1))
		return;
	for (map = 0; map < 4; map++)
	{
		int count = 0;
		int i;

		if (!state_section(p, "MemSlabMap", 1, 1))
			return;
		STATE_DO(p, count);
		for (i = 0; i < count && !state_failed(p); i++)
		{
			const int ver = state_section(p, "MemSlabMapSlab", 1, 3);
			int length    = ver >= 3 ? 128 : 32;

			if (!ver)
				return;
			state_skip(p, 4 + 4 + 8 + 4 + 1);
			if (ver < 2)
				STATE_DO(p, length);
			state_skip(p, (u32)length);
			state_section_end(p, "MemSlabMapSlab");
		}
		state_section_end(p, "MemSlabMap");
	}
	state_section_end(p, "MemBlockInfo");
}

void __KernelMemoryDoState(PointerWrap *p)
{
	const int ver       = state_section(p, "sceKernelMemory", 1, 5);
	int oldTimeoutEvent = -1;

	if (!ver)
		return;

	block_alloc_do_state(p, &kernelMemory);
	block_alloc_do_state(p, &userMemory);
	if (ver >= 3)
		block_alloc_do_state(p, &volatileMemory);

	if (ver < 5)
	{
		STATE_DO(p, oldTimeoutEvent);
		__KernelRestoreOldWaitTimeoutEvent(oldTimeoutEvent, "VplTimeout");
		STATE_DO(p, oldTimeoutEvent);
		__KernelRestoreOldWaitTimeoutEvent(oldTimeoutEvent, "FplTimeout");
	}
	STATE_DO(p, version_flags);
	STATE_DO(p, sdkVersion);
	STATE_DO(p, compilerVersion);
	STATE_DO(p, tlsplUsedIndexes);
	if (ver >= 2)
		do_state_end_checks(p);
	if (ver == 4)
	{
		STATE_DO(p, oldTimeoutEvent);
		__KernelRestoreOldWaitTimeoutEvent(oldTimeoutEvent, "TlsplTimeout");
	}

	SkipMemBlockInfo(p);
	state_section_end(p, "sceKernelMemory");
}

void __KernelMemoryShutdown(void)
{
	block_alloc_shutdown(&volatileMemory);
	block_alloc_shutdown(&userMemory);
	block_alloc_shutdown(&kernelMemory);
	uid_list_free(&tlsplThreadEndChecks);
}

HLE_WRAP0(HLE_RET, sceKernelMaxFreeMemSize)
HLE_WRAP0(HLE_RET, sceKernelTotalFreeMemSize)
HLE_WRAP0(HLE_RET, sceKernelDevkitVersion)
HLE_WRAP5(HLE_RET, sceKernelAllocPartitionMemory, N, S, N, N, N)
HLE_WRAP1(HLE_RET, sceKernelFreePartitionMemory, N)
HLE_WRAP1(HLE_RET, sceKernelGetBlockHeadAddr, N)
HLE_WRAP1(HLE_RET, sceKernelPrintf, S)
HLE_WRAP1(HLE_RET, sceKernelSetCompiledSdkVersion, N)
HLE_WRAP1(HLE_RET, sceKernelSetCompiledSdkVersion370, N)
HLE_WRAP1(HLE_RET, sceKernelSetCompiledSdkVersion380_390, N)
HLE_WRAP1(HLE_RET, sceKernelSetCompiledSdkVersion395, N)
HLE_WRAP1(HLE_RET, sceKernelSetCompiledSdkVersion401_402, N)
HLE_WRAP1(HLE_RET, sceKernelSetCompilerVersion, N)
HLE_WRAP1(HLE_RET, sceKernelSetCompiledSdkVersion500_505, N)
HLE_WRAP1(HLE_RET, sceKernelSetCompiledSdkVersion507, N)
HLE_WRAP1(HLE_RET, sceKernelSetCompiledSdkVersion600_602, N)
HLE_WRAP1(HLE_RET, sceKernelSetCompiledSdkVersion603_605, N)
HLE_WRAP1(HLE_RET, sceKernelSetCompiledSdkVersion606, N)
HLE_WRAP0(HLE_RET, sceKernelGetCompiledSdkVersion)
HLE_WRAP0(HLE_RET, sceKernelTotalMemSize)
HLE_WRAP0(HLE_RET, SysMemUserForUser_945E45DA)
HLE_WRAP2(HLE_RET, sceKernelGetMemoryBlockAddr, N, N)
HLE_WRAP1(HLE_RET, sceKernelFreeMemoryBlock, N)
HLE_WRAP4(HLE_RET, sceKernelAllocMemoryBlock, S, N, N, N)
HLE_WRAP0(HLE_RET, SysMemUserForUser_D8DE5C1E)

static const HLEFunction SysMemUserForUser[] = {
	{0XA291F107, &Wrap_sceKernelMaxFreeMemSize,               "sceKernelMaxFreeMemSize",               'x', ""     },
	{0XF919F628, &Wrap_sceKernelTotalFreeMemSize,             "sceKernelTotalFreeMemSize",             'x', ""     },
	{0X3FC9AE6A, &Wrap_sceKernelDevkitVersion,                "sceKernelDevkitVersion",                'x', ""     },
	{0X237DBD4F, &Wrap_sceKernelAllocPartitionMemory,     "sceKernelAllocPartitionMemory",         'i', "isixx"},
	{0XB6D61D02, &Wrap_sceKernelFreePartitionMemory,          "sceKernelFreePartitionMemory",          'i', "i"    },
	{0X9D9A5BA1, &Wrap_sceKernelGetBlockHeadAddr,             "sceKernelGetBlockHeadAddr",             'x', "i"    },
	{0X13A5ABEF, &Wrap_sceKernelPrintf,                       "sceKernelPrintf",                       'i', "s"    },
	{0X7591C7DB, &Wrap_sceKernelSetCompiledSdkVersion,        "sceKernelSetCompiledSdkVersion",        'i', "i"    },
	{0X342061E5, &Wrap_sceKernelSetCompiledSdkVersion370,     "sceKernelSetCompiledSdkVersion370",     'i', "i"    },
	{0X315AD3A0, &Wrap_sceKernelSetCompiledSdkVersion380_390, "sceKernelSetCompiledSdkVersion380_390", 'i', "i"    },
	{0XEBD5C3E6, &Wrap_sceKernelSetCompiledSdkVersion395,     "sceKernelSetCompiledSdkVersion395",     'i', "i"    },
	{0X057E7380, &Wrap_sceKernelSetCompiledSdkVersion401_402, "sceKernelSetCompiledSdkVersion401_402", 'i', "i"    },
	{0XF77D77CB, &Wrap_sceKernelSetCompilerVersion,           "sceKernelSetCompilerVersion",           'i', "i"    },
	{0X91DE343C, &Wrap_sceKernelSetCompiledSdkVersion500_505, "sceKernelSetCompiledSdkVersion500_505", 'i', "i"    },
	{0X7893F79A, &Wrap_sceKernelSetCompiledSdkVersion507,     "sceKernelSetCompiledSdkVersion507",     'i', "i"    },
	{0X35669D4C, &Wrap_sceKernelSetCompiledSdkVersion600_602, "sceKernelSetCompiledSdkVersion600_602", 'i', "i"    },
	{0X1B4217BC, &Wrap_sceKernelSetCompiledSdkVersion603_605, "sceKernelSetCompiledSdkVersion603_605", 'i', "i"    },
	{0X358CA1BB, &Wrap_sceKernelSetCompiledSdkVersion606,     "sceKernelSetCompiledSdkVersion606",     'i', "i"    },
	{0XFC114573, &Wrap_sceKernelGetCompiledSdkVersion,        "sceKernelGetCompiledSdkVersion",        'i', ""     },
	{0X2A3E5280, NULL,                                            "sceKernelQueryMemoryInfo",              '?', ""     },
	{0XACBD88CA, &Wrap_sceKernelTotalMemSize,                 "sceKernelTotalMemSize",                 'x', ""     },
	{0X945E45DA, &Wrap_SysMemUserForUser_945E45DA,            "SysMemUserForUser_945E45DA",            'x', ""     },
	{0XA6848DF8, NULL,                                            "sceKernelSetUsersystemLibWork",         '?', ""     },
	{0X6231A71D, NULL,                                            "sceKernelSetPTRIG",                     '?', ""     },
	{0X39F49610, NULL,                                            "sceKernelGetPTRIG",                     '?', ""     },
	/* Obscure raw block API */
	{0XDB83A952, &Wrap_sceKernelGetMemoryBlockAddr,          "sceKernelGetMemoryBlockAddr",           'x', "xx"   },
	{0X50F61D8A, &Wrap_sceKernelFreeMemoryBlock,              "sceKernelFreeMemoryBlock",              'x', "x"    },
	{0XFE707FDF, &Wrap_sceKernelAllocMemoryBlock,          "sceKernelAllocMemoryBlock",             'x', "sxxx" },
	{0XD8DE5C1E, &Wrap_SysMemUserForUser_D8DE5C1E,            "SysMemUserForUser_D8DE5C1E",            'x', ""     },
};

void Register_SysMemUserForUser(void)
{
	RegisterHLEModule("SysMemUserForUser", ARRAY_SIZE(SysMemUserForUser), SysMemUserForUser);
}
