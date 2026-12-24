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

/* This is unmaintained legacy code, see sceHeap.h. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/sceHeap.h"

/* The first 128 bytes of a heap are reserved by the implementation, and 8 after each block. */
#define HEAP_HEADER  128
#define HEAP_TRAILER 8
#define HEAP_GRAIN   4

enum
{
	PSP_HEAP_ATTR_HIGHMEM = 0x4000,
	PSP_HEAP_ATTR_EXT     = 0x8000
};

typedef struct Heap
{
	struct Heap *next;    /* in the order of the addresses */
	u32 size;
	u32 address;
	bool fromtop;
	BlockAllocator alloc;
} Heap;

static Heap *heaps;

static Heap *getHeap(u32 addr)
{
	Heap *heap;

	for (heap = heaps; heap; heap = heap->next)
	{
		if (heap->address == addr)
			return heap;
	}
	return NULL;
}

static Heap *newHeap(void)
{
	static const BlockAllocator empty = BLOCK_ALLOC_INIT(HEAP_GRAIN);
	Heap *heap = (Heap *)calloc(1, sizeof(*heap));

	if (heap)
		heap->alloc = empty;
	return heap;
}

static void freeHeap(Heap *heap)
{
	block_alloc_shutdown(&heap->alloc);
	free(heap);
}

static void insertHeap(Heap *heap)
{
	Heap **at = &heaps;

	while (*at && (*at)->address < heap->address)
		at = &(*at)->next;
	heap->next = *at;
	*at        = heap;
}

void __HeapInit(void)
{
	__HeapShutdown();
}

void __HeapShutdown(void)
{
	while (heaps)
	{
		Heap *heap = heaps;

		heaps = heap->next;
		freeHeap(heap);
	}
}

static void doHeap(PointerWrap *p, Heap *heap)
{
	/* The key it was found by. */
	u32 key = heap->address;

	STATE_DO(p, key);
	STATE_DO(p, heap->size);
	STATE_DO(p, heap->address);
	STATE_DO(p, heap->fromtop);
	block_alloc_do_state(p, &heap->alloc);
}

void __HeapDoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceHeap", 1, 2);
	int count     = 0;
	Heap *heap;

	if (!ver)
		return;

	if (state_loading(p))
		__HeapShutdown();
	if (ver >= 2)
	{
		for (heap = heaps; heap; heap = heap->next)
			count++;
		count = state_count(p, count, sizeof(u32));
		if (state_loading(p))
		{
			for (; count > 0 && !state_failed(p); count--)
			{
				heap = newHeap();
				if (!heap)
				{
					state_fail(p);
					break;
				}
				doHeap(p, heap);
				insertHeap(heap);
			}
		}
		else
		{
			for (heap = heaps; heap; heap = heap->next)
				doHeap(p, heap);
		}
	}
	state_section_end(p, "sceHeap");
}

static int sceHeapReallocHeapMemory(u32 heapAddr, u32 memPtr, int memSize)
{
	ERROR_LOG(LOG_HLE, "UNIMPL sceHeapReallocHeapMemory(%08x, %08x, %08x)", heapAddr, memPtr, memSize);
	return hleNoLog(0);
}

static int sceHeapReallocHeapMemoryWithOption(u32 heapPtr, u32 memPtr, int memSize, u32 paramsPtr)
{
	ERROR_LOG(LOG_HLE, "UNIMPL sceHeapReallocHeapMemoryWithOption(%08x, %08x, %08x, %08x)", heapPtr, memPtr, memSize, paramsPtr);
	return hleNoLog(0);
}

static int sceHeapFreeHeapMemory(u32 heapAddr, u32 memAddr)
{
	Heap *heap = getHeap(heapAddr);

	if (!heap)
		return hleLogError(LOG_HLE, SCE_KERNEL_ERROR_INVALID_ID, "invalid heap");

	/* An invalid address will crash the PSP, but 0 is always returns success. */
	if (memAddr == 0)
		return hleLogDebug(LOG_HLE, 0);
	if (!block_free_exact(&heap->alloc, memAddr))
		return hleLogError(LOG_HLE, SCE_KERNEL_ERROR_INVALID_POINTER);
	return hleLogDebug(LOG_HLE, 0);
}

static int sceHeapGetMallinfo(u32 heapAddr, u32 infoPtr)
{
	ERROR_LOG(LOG_HLE, "UNIMPL sceHeapGetMallinfo(%08x, %08x)", heapAddr, infoPtr);
	return hleNoLog(0);
}

static u32 sceHeapAllocHeapMemoryWithOption(u32 heapAddr, u32 memSize, u32 paramsPtr)
{
	Heap *heap = getHeap(heapAddr);
	u32 grain  = 4;

	if (!heap)
		return hleLogError(LOG_HLE, 0, "invalid heap");

	/* 0 is ignored. */
	if (paramsPtr != 0 && IsValid4AlignedRange(paramsPtr, 8))
	{
		u32 size = ReadUnchecked_U32(paramsPtr);

		if (size < 8)
			return hleLogError(LOG_HLE, 0, "invalid param size");
		if (size > 8)
			WARN_LOG(LOG_HLE, "sceHeapAllocHeapMemoryWithOption(): unexpected param size %d", size);
		grain = ReadUnchecked_U32(paramsPtr + 4);
	}

	memSize += HEAP_TRAILER;
	return hleLogDebug(LOG_HLE, block_alloc_aligned(&heap->alloc, &memSize, grain, grain, true, NULL));
}

static int sceHeapGetTotalFreeSize(u32 heapAddr)
{
	Heap *heap = getHeap(heapAddr);
	u32 total;

	if (!heap)
		return hleLogError(LOG_HLE, SCE_KERNEL_ERROR_INVALID_ID, "invalid heap");

	total = block_total_free(&heap->alloc);
	if (total >= HEAP_TRAILER)
		total -= HEAP_TRAILER;
	return hleLogDebug(LOG_HLE, total);
}

static int sceHeapIsAllocatedHeapMemory(u32 heapPtr, u32 memPtr)
{
	Heap *heap;

	if (!IsValidAddress(memPtr))
		return hleLogError(LOG_HLE, SCE_KERNEL_ERROR_INVALID_POINTER, "invalid address");
	heap = getHeap(heapPtr);
	/* An invalid heap is fine, it's not a member of this heap one way or another.
	 * Only an exact address matches.  Off by one crashes, and off by 4 says no. */
	if (heap && block_start(&heap->alloc, memPtr) == memPtr)
		return hleLogDebug(LOG_HLE, 1);
	return hleLogDebug(LOG_HLE, 0);
}

static int sceHeapDeleteHeap(u32 heapAddr)
{
	Heap **at = &heaps;
	Heap *heap;

	while (*at && (*at)->address != heapAddr)
		at = &(*at)->next;
	heap = *at;
	if (!heap)
		return hleLogError(LOG_HLE, SCE_KERNEL_ERROR_INVALID_ID, "invalid heap");

	*at = heap->next;
	freeHeap(heap);
	return hleLogDebug(LOG_HLE, 0);
}

static int sceHeapCreateHeap(const char *name, u32 heapSize, int attr, u32 paramsPtr)
{
	const int allocSize = (heapSize + 3) & ~3;
	char tag[32];
	Heap *heap;

	if (paramsPtr != 0 && IsValid4AlignedAddress(paramsPtr))
	{
		u32 size = ReadUnchecked_U32(paramsPtr);

		if (size > 4)
			WARN_LOG(LOG_HLE, "sceHeapCreateHeap(): unsupported options parameter, size = %d", size);
	}
	if (!name)
	{
		WARN_LOG(LOG_HLE, "sceHeapCreateHeap(): name is NULL");
		return hleNoLog(0);
	}

	heap = newHeap();
	if (!heap)
		return hleLogError(LOG_HLE, 0, "Failed to allocate %i bytes memory", allocSize);
	heap->size    = allocSize;
	heap->fromtop = (attr & PSP_HEAP_ATTR_HIGHMEM) != 0;
	snprintf(tag, sizeof(tag), "Heap/%s", name);
	heap->address = block_alloc(&userMemory, &heap->size, heap->fromtop, tag);
	if (heap->address == (u32)-1)
	{
		freeHeap(heap);
		return hleLogError(LOG_HLE, 0, "Failed to allocate %i bytes memory", allocSize);
	}

	block_alloc_init(&heap->alloc, heap->address + HEAP_HEADER, heap->size - HEAP_HEADER);
	insertHeap(heap);
	return hleLogDebug(LOG_HLE, heap->address);
}

static u32 sceHeapAllocHeapMemory(u32 heapAddr, u32 memSize)
{
	Heap *heap = getHeap(heapAddr);

	/* Yes, not 0 (returns a pointer), but an error code.  Strange. */
	if (!heap)
		return hleLogError(LOG_HLE, SCE_KERNEL_ERROR_INVALID_ID, "invalid heap");

	memSize += HEAP_TRAILER;
	/* Always goes down, regardless of whether the heap is high or low. */
	return hleLogDebug(LOG_HLE, block_alloc(&heap->alloc, &memSize, true, NULL));
}

HLE_WRAP3(HLE_RET, sceHeapReallocHeapMemory, N, N, N)
HLE_WRAP4(HLE_RET, sceHeapReallocHeapMemoryWithOption, N, N, N, N)
HLE_WRAP2(HLE_RET, sceHeapFreeHeapMemory, N, N)
HLE_WRAP2(HLE_RET, sceHeapGetMallinfo, N, N)
HLE_WRAP3(HLE_RET, sceHeapAllocHeapMemoryWithOption, N, N, N)
HLE_WRAP1(HLE_RET, sceHeapGetTotalFreeSize, N)
HLE_WRAP2(HLE_RET, sceHeapIsAllocatedHeapMemory, N, N)
HLE_WRAP1(HLE_RET, sceHeapDeleteHeap, N)
HLE_WRAP4(HLE_RET, sceHeapCreateHeap, S, N, N, N)
HLE_WRAP2(HLE_RET, sceHeapAllocHeapMemory, N, N)

static const HLEFunction sceHeap[] = {
	{0X0E875980, &Wrap_sceHeapReallocHeapMemory,           "sceHeapReallocHeapMemory",           'i', "xxi" },
	{0X1C84B58D, &Wrap_sceHeapReallocHeapMemoryWithOption, "sceHeapReallocHeapMemoryWithOption", 'i', "xxix"},
	{0X2ABADC63, &Wrap_sceHeapFreeHeapMemory,              "sceHeapFreeHeapMemory",              'i', "xx"  },
	{0X2A0C2009, &Wrap_sceHeapGetMallinfo,                 "sceHeapGetMallinfo",                 'i', "xx"  },
	{0X2B7299D8, &Wrap_sceHeapAllocHeapMemoryWithOption,   "sceHeapAllocHeapMemoryWithOption",   'x', "xxx" },
	{0X4929B40D, &Wrap_sceHeapGetTotalFreeSize,            "sceHeapGetTotalFreeSize",            'i', "x"   },
	{0X7012BBDD, &Wrap_sceHeapIsAllocatedHeapMemory,       "sceHeapIsAllocatedHeapMemory",       'i', "xx"  },
	{0X70210B73, &Wrap_sceHeapDeleteHeap,                  "sceHeapDeleteHeap",                  'i', "x"   },
	{0X7DE281C2, &Wrap_sceHeapCreateHeap,                  "sceHeapCreateHeap",                  'i', "sxix"},
	{0XA8E102A0, &Wrap_sceHeapAllocHeapMemory,             "sceHeapAllocHeapMemory",             'x', "xx"  }
};

void Register_sceHeap(void)
{
	RegisterHLEModule("sceHeap", ARRAY_SIZE(sceHeap), sceHeap);
}
