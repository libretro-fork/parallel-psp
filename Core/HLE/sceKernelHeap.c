/* This object and the functions here are available for kernel code only, not game code.
 * This differs from code like sceKernelMutex, which is available for games.
 * This exists in PPSSPP mainly because certain game patches use these kernel modules. */

#include <retro_posix_source.h>

#include <stdio.h>
#include <string.h>

#include "Common/Data/Collections/Pool.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/KernelObject.h"
#include "Core/HLE/sceKernelHeap.h"

/* The first 128 bytes of a heap are reserved, and 8 after each block. */
#define HEAP_HEADER  128
#define HEAP_TRAILER 8

typedef struct
{
	KernelObject base;
	int partitionId;
	u32 size;
	int flags;
	u32 address;
	char name[64];
	BlockAllocator alloc;
} KernelHeap;

static KernelObject *heap_create(void)
{
	static const BlockAllocator empty = BLOCK_ALLOC_INIT(16);
	KernelHeap *heap = (KernelHeap *)pool_alloc(sizeof(*heap));

	if (!heap)
		return NULL;
	heap->alloc = empty;
	return &heap->base;
}

static void heap_destroy(KernelObject *o)
{
	KernelHeap *heap = (KernelHeap *)o;

	block_alloc_shutdown(&heap->alloc);
	pool_free(heap);
}

static void heap_do_state(PointerWrap *p, KernelObject *o)
{
	KernelHeap *heap = (KernelHeap *)o;
	SceUID uid       = o->uid;

	STATE_DO(p, uid);
	STATE_DO(p, heap->partitionId);
	STATE_DO(p, heap->size);
	STATE_DO(p, heap->flags);
	STATE_DO(p, heap->address);
	state_string(p, heap->name, sizeof(heap->name));
	block_alloc_do_state(p, &heap->alloc);
}

const kernel_type_t kernel_heap_type = {
	PPSSPP_KERNEL_TMID_Heap, "Heap", SCE_KERNEL_ERROR_UNKNOWN_UID, heap_create, heap_destroy, heap_do_state
};

static KernelHeap *get_heap(SceUID uid, u32 *error) {
	return (KernelHeap *)kernel_object_get(uid, &kernel_heap_type, error);
}

static int sceKernelCreateHeap(int partitionId, int size, int flags, const char *Name) {
	BlockAllocator *allocator;
	KernelHeap *heap;
	SceUID uid;
	u32 allocSize;
	u32 addr;
	char tag[32];

	/* Everything below is recorded by pspautotests sysmem/kernel/heap, which is the first test
	 * this API has ever had - these used to be guesses.
	 *
	 * Only partitions 1-6 exist, and anything else is ILLEGAL_PARTITION rather than the
	 * ILLEGAL_ARGUMENT this used to return. Note the test can't cover partition 5: creating a
	 * heap in the volatile partition takes a real PSP down hard enough to need a reboot. */
	if (partitionId < 1 || partitionId > 6)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_PARTITION, "invalid partition %d", partitionId);

	allocator = BlockAllocatorFromID(partitionId);
	if (!allocator)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_PARTITION, "invalid partition %d", partitionId);

	/* A zero or negative size is refused outright, before anything is allocated. */
	if (size <= 0)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_HEAPBLOCK_ALLOC_FAILED, "invalid size %d", size);
	/* A name is required, unlike most of the kernel object constructors. */
	if (!Name)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ERROR, "invalid name");

	allocSize = (size + 3) & ~3;

	/* flags really is ignored - the test sweeps -1, 0, 1, 2, 3, 4, 0x100 and 0x1000 and every
	 * one of them creates a heap. */
	snprintf(tag, sizeof(tag), "KernelHeap/%s", Name);
	addr = block_alloc(allocator, &allocSize, false, tag);
	if (addr == (u32)-1) {
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY, "failed to allocate %d bytes of memory", size);
	}

	heap = (KernelHeap *)heap_create();
	if (!heap) {
		block_free(allocator, addr);
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY, "failed to allocate %d bytes of memory", size);
	}
	uid = kernel_object_add(&heap->base, &kernel_heap_type);

	heap->partitionId = partitionId;
	heap->flags = flags;
	strncpy(heap->name, Name, sizeof(heap->name) - 1);
	heap->size = allocSize;
	heap->address = addr;
	block_alloc_init(&heap->alloc, heap->address + HEAP_HEADER, heap->size - HEAP_HEADER);
	return hleLogInfo(LOG_sceKernel, uid);
}

static int sceKernelAllocHeapMemory(int heapId, int size) {
	u32 error;
	KernelHeap *heap = get_heap(heapId, &error);
	u32 memSize = HEAP_TRAILER + size;
	u32 addr;

	if (!heap) {
		/* Returns a pointer, so every failure is a null pointer rather than an error code. */
		return hleLogError(LOG_sceKernel, 0, "invalid heapId");
	}

	/* There's 8 bytes at the end of every block, reserved. */
	addr = block_alloc(&heap->alloc, &memSize, true, NULL);
	if (addr == (u32)-1) {
		/* This returns a pointer, so failure is a null pointer - not the allocator's -1. */
		return hleLogError(LOG_sceKernel, 0, "failed to allocate %d bytes", size);
	}
	return hleLogInfo(LOG_sceKernel, addr);
}

static int sceKernelDeleteHeap(int heapId) {
	u32 error;
	KernelHeap *heap = get_heap(heapId, &error);
	BlockAllocator *allocator;

	if (!heap)
		return hleLogError(LOG_sceKernel, error, "invalid heapId");

	/* Not using heap->partitionId here for backwards compatibility with old save states. */
	allocator = BlockAllocatorFromAddr(heap->address);
	if (allocator)
		block_free(allocator, heap->address);
	kernel_object_destroy(heapId, &kernel_heap_type);
	return hleLogInfo(LOG_sceKernel, 0);
}

static u32 sceKernelPartitionTotalFreeMemSize(int partitionId) {
	BlockAllocator *allocator = BlockAllocatorFromID(partitionId);
	/* TODO: Validate error code. */
	if (!allocator)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT, "invalid partition");
	return hleLogWarning(LOG_sceKernel, block_total_free(allocator));
}

static u32 sceKernelPartitionMaxFreeMemSize(int partitionId) {
	BlockAllocator *allocator = BlockAllocatorFromID(partitionId);
	/* TODO: Validate error code. */
	if (!allocator)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT, "invalid partition");
	return hleLogWarning(LOG_sceKernel, block_largest_free(allocator));
}

static u32 sceKernelGetUidmanCB(void)
{
	ERROR_LOG(LOG_sceKernel, "UNIMP sceKernelGetUidmanCB");
	return 0;
}

static int sceKernelFreeHeapMemory(int heapId, u32 block) {
	u32 error;
	KernelHeap *heap = get_heap(heapId, &error);
	if (!heap)
		return hleLogError(LOG_sceKernel, error, "invalid heapId");
	if (block == 0) {
		return hleLogInfo(LOG_sceKernel, 0, "heapId,0: block");
	}
	if (!block_free_exact(&heap->alloc, block)) {
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_INVALID_POINTER, "invalid pointer %08x", block);
	}
	return hleLogInfo(LOG_sceKernel, 0, "heapId, block");
}

static int sceKernelAllocHeapMemoryWithOption(int heapId, u32 memSize, u32 paramsPtr) {
	u32 error;
	KernelHeap *heap = get_heap(heapId, &error);
	u32 grain = 4;
	u32 addr;

	/* Returns a pointer, so every failure below is a null pointer rather than an error code. */
	if (!heap)
		return hleLogError(LOG_sceKernel, 0, "invalid heapId");
	/* 0 is ignored. */
	if (paramsPtr != 0) {
		if (!IsValid4AlignedRange(paramsPtr, 8))
			return hleLogError(LOG_sceKernel, 0, "invalid paramsPtr");
		/* The size field is not validated at all - sysmem/kernel/heap sweeps 0, 4, 8, 12 and
		 * 0x100 through here and every one of them allocates. Only the alignment matters. */
		grain = ReadUnchecked_U32(paramsPtr + 4);
		/* And it has to be a power of two from 4 to 0x80. 0 means "no preference", 1 and 2 are
		 * refused just as firmly as 0x100 and up. */
		if (grain == 0) {
			grain = 4;
		} else if (grain < 4 || grain > 0x80 || (grain & (grain - 1)) != 0) {
			return hleLogWarning(LOG_sceKernel, 0, "invalid alignment %d", grain);
		}
	}
	/* There's 8 bytes at the end of every block, reserved. */
	memSize += HEAP_TRAILER;
	addr = block_alloc_aligned(&heap->alloc, &memSize, grain, grain, true, NULL);
	if (addr == (u32)-1) {
		/* This returns a pointer, so failure is a null pointer - not the allocator's -1. */
		return hleLogError(LOG_sceKernel, 0, "failed to allocate %d bytes", memSize);
	}
	return hleLogInfo(LOG_sceKernel, addr);
}

static int sceKernelGetModel(void) {
	/* 2 = original slim. */
	return hleLogWarning(LOG_sceKernel, 2 - 1);
}

/* Both configure things PPSSPP has no equivalent of - which kernel image a reboot would use, and
 * whether the UMD read cache is on. Accepted and ignored; the VSH calls them once each during
 * startup and only cares that they succeed. */
static int sceKernelSetRebootKernel(u32 arg) {
	return hleLogWarning(LOG_sceKernel, 0, "UNIMPL");
}

static int sceKernelSetUmdCacheOn(int on) {
	return hleLogWarning(LOG_sceKernel, 0, "UNIMPL");
}

HLE_WRAP1(HLE_RET, sceKernelSetRebootKernel, N)
HLE_WRAP1(HLE_RET, sceKernelSetUmdCacheOn, N)
HLE_WRAP2(HLE_RET, sceKernelAllocHeapMemory, N, N)
HLE_WRAP1(HLE_RET, sceKernelDeleteHeap, N)
HLE_WRAP4(HLE_RET, sceKernelCreateHeap, N, N, N, S)
HLE_WRAP5(HLE_RET, sceKernelAllocPartitionMemory, N, S, N, N, N)
HLE_WRAP1(HLE_RET, sceKernelFreePartitionMemory, N)
HLE_WRAP1(HLE_RET, sceKernelGetBlockHeadAddr, N)
HLE_WRAP1(HLE_RET, sceKernelPartitionTotalFreeMemSize, N)
HLE_WRAP1(HLE_RET, sceKernelPartitionMaxFreeMemSize, N)
HLE_WRAP0(HLE_RET, sceKernelDevkitVersion)
HLE_WRAP0(HLE_RET, sceKernelGetUidmanCB)
HLE_WRAP2(HLE_RET, sceKernelFreeHeapMemory, N, N)
HLE_WRAP3(HLE_RET, sceKernelAllocHeapMemoryWithOption, N, N, N)
HLE_WRAP0(HLE_RET, sceKernelGetModel)

static const HLEFunction SysMemForKernel[] = {
	{ 0X96A3CE2C, &Wrap_sceKernelSetRebootKernel, "sceKernelSetRebootKernel",           'i', "x",     HLE_KERNEL_SYSCALL },
	{ 0X1404C1AA, &Wrap_sceKernelSetUmdCacheOn, "sceKernelSetUmdCacheOn",             'i', "i",     HLE_KERNEL_SYSCALL },
	{ 0X636C953B, &Wrap_sceKernelAllocHeapMemory, "sceKernelAllocHeapMemory",           'x', "ii",    HLE_KERNEL_SYSCALL },
	{ 0XC9805775, &Wrap_sceKernelDeleteHeap, "sceKernelDeleteHeap",                'i', "i" ,    HLE_KERNEL_SYSCALL },
	{ 0X1C1FBFE7, &Wrap_sceKernelCreateHeap, "sceKernelCreateHeap",                'i', "iixs",  HLE_KERNEL_SYSCALL },
	{ 0X237DBD4F, &Wrap_sceKernelAllocPartitionMemory, "sceKernelAllocPartitionMemory",      'i', "isixx", HLE_KERNEL_SYSCALL },
	{ 0XB6D61D02, &Wrap_sceKernelFreePartitionMemory, "sceKernelFreePartitionMemory",       'i', "i",     HLE_KERNEL_SYSCALL },
	{ 0X9D9A5BA1, &Wrap_sceKernelGetBlockHeadAddr, "sceKernelGetBlockHeadAddr",          'x', "i",     HLE_KERNEL_SYSCALL },
	{ 0x9697CD32, &Wrap_sceKernelPartitionTotalFreeMemSize, "sceKernelPartitionTotalFreeMemSize", 'x', "i" ,    HLE_KERNEL_SYSCALL },
	{ 0xE6581468, &Wrap_sceKernelPartitionMaxFreeMemSize, "sceKernelPartitionMaxFreeMemSize",   'x', "i" ,    HLE_KERNEL_SYSCALL },
	{ 0X3FC9AE6A, &Wrap_sceKernelDevkitVersion, "sceKernelDevkitVersion",             'x', "" ,     HLE_KERNEL_SYSCALL },
	{ 0X536AD5E1, &Wrap_sceKernelGetUidmanCB, "sceKernelGetUidmanCB",               'i', "i" ,    HLE_KERNEL_SYSCALL },
	{ 0X7B749390, &Wrap_sceKernelFreeHeapMemory, "sceKernelFreeHeapMemory",            'i', "ix" ,   HLE_KERNEL_SYSCALL },
	{ 0XEB7A74DB, &Wrap_sceKernelAllocHeapMemoryWithOption, "sceKernelAllocHeapMemoryWithOption", 'i', "ixp" ,  HLE_KERNEL_SYSCALL },
	{ 0x6373995d, &Wrap_sceKernelGetModel, "sceKernelGetModel",                  'i', "",      HLE_KERNEL_SYSCALL},  /* 220 */
	{ 0x07C586A1, &Wrap_sceKernelGetModel, "sceKernelGetModel",                  'i', "",      HLE_KERNEL_SYSCALL },  /* 220 */
	/* The 5.xx NID for the same call. */
	{ 0xDA07DC6E, &Wrap_sceKernelGetModel, "sceKernelGetModel",                  'i', "",      HLE_KERNEL_SYSCALL },
	/* 3.95/4.05, 6.00/6.20 and 6.31/6.39 each use another NID again. */
	{ 0x4823B9D9, &Wrap_sceKernelGetModel, "sceKernelGetModel",                  'i', "",      HLE_KERNEL_SYSCALL },
	{ 0x864EBFD7, &Wrap_sceKernelGetModel, "sceKernelGetModel",                  'i', "",      HLE_KERNEL_SYSCALL },
	{ 0x458A70B5, &Wrap_sceKernelGetModel, "sceKernelGetModel",                  'i', "",      HLE_KERNEL_SYSCALL },
	{ 0xA3B0B6BC, &Wrap_sceKernelGetModel, "sceKernelGetModel",                  'i', "",      HLE_KERNEL_SYSCALL },
};

void Register_SysMemForKernel(void) {
	RegisterHLEModule("SysMemForKernel", ARRAY_SIZE(SysMemForKernel), SysMemForKernel);
}
