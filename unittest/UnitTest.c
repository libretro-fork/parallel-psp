/* Copyright (c) 2012- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
/* A program to directly test various functions, without going through a PSP. Especially useful for
 * things like opcode emitters, hashes, and various data conversion utility functions.
 * It is given the names of one or more of the tests below, or "all". */

#include "ppsspp_config.h"

#include <stdlib.h>
#include <time.h>

#include <string/stdstring.h>

#include "GPU/Common/TextureRecycler.h"
#include "Common/Data/Convert/SmallDataConvert.h"
#include "Common/Data/Encoding/Utf8Char.h"
#include "Common/Math/SIMDHeaders.h"
#if PPSSPP_ARCH(SSE2)
#include <immintrin.h>
#endif
#include "Common/System/AudioOutput.h"
#include "Common/System/System.h"
#include "Common/Thread/ThreadUtil.h"
#include "Common/BitScan.h"
#include "Common/CPUDetect.h"
#include "Common/CommonFuncs.h"
#include "Common/Data/Convert/ColorConv.h"
#include "Common/Math/matrix.h"
#include "Common/Serialize/Serializer.h"
#include "Core/Config.h"
#include "Core/FileSystems/FileSystem.h"
#include "Core/FileSystems/IsoImage.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/HLE/sceKernelMemory.h"
#include "Core/HW/AvcDecoder.h"
#include "Core/MIPS/MIPSVFPUUtils.h"
#include "Core/MemMapC.h"
#include "Core/Util/BlockAllocator.h"
#include "GPU/Common/GPUStateUtils.h"
#include "GPU/Common/TextureDecoder.h"
#include "unittest/UnitTest.h"

#include <libretro.h>

bool system_can_jit(void) { return true; }
int system_android_version(void) { return -1; }
void audio_output_clear(void) { }
void audio_output_push(const s32 *samples, int frames)
{
	(void)samples;
	(void)frames;
}

double calls_per_second(void (*fn)(void *arg), void *arg, double seconds, int batch)
{
	const clock_t from = clock();
	double calls = 0.0, took;
	int i;

	do
	{
		for (i = 0; i < batch; i++)
			fn(arg);
		calls += batch;
		took = (double)(clock() - from) / CLOCKS_PER_SEC;
	}
	while (took < seconds);
	return calls / took;
}

static int destroyed;
static void count_destroyed(void *context, void *texture)
{
	(void)context;
	(void)texture;
	destroyed++;
}

static bool any_texture(const void *wanted, const void *texture)
{
	(void)wanted;
	(void)texture;
	return true;
}

static bool same_texture(const void *wanted, const void *texture) { return wanted == texture; }

/* What a texture cache keeps of dropped textures: nothing dropped in the current frame is handed
 * out, and the holder stays within its count, its bytes and its age. */
static bool TestTextureRecycler(void)
{
	static int textures[TEXTURE_RECYCLER_COUNT + 1];
	static texture_recycler_t r;
	int *texA, *texB, *texC;
	int i;

	destroyed = 0;
	texA = &textures[0];
	texB = &textures[1];
	texC = &textures[2];
	memset(&r, 0, sizeof(r));
	r.destroy = count_destroyed;

	texture_recycler_put(&r, texA, 100);
	/* Dropped in this frame: a draw of this frame may still sample it. */
	EXPECT_TRUE(texture_recycler_take(&r, any_texture, NULL) == NULL);
	texture_recycler_next_frame(&r);
	EXPECT_TRUE(texture_recycler_take(&r, same_texture, texB) == NULL);
	EXPECT_TRUE(texture_recycler_take(&r, any_texture, NULL) == texA);
	EXPECT_EQ_INT(r.count, 0);
	EXPECT_EQ_INT(r.asked, 3);
	EXPECT_EQ_INT(r.taken, 1);

	/* Over the count: the oldest makes room. */
	texture_recycler_put(&r, texA, 100);
	texture_recycler_next_frame(&r);
	for (i = 1; i <= TEXTURE_RECYCLER_COUNT; i++)
		texture_recycler_put(&r, &textures[i], 100);
	EXPECT_EQ_INT(destroyed, 1);
	EXPECT_EQ_INT(r.count, TEXTURE_RECYCLER_COUNT);
	texture_recycler_next_frame(&r);
	EXPECT_TRUE(texture_recycler_take(&r, same_texture, texA) == NULL);
	EXPECT_TRUE(texture_recycler_take(&r, same_texture, texC) == texC);

	/* Over the bytes: the same, and one too large for the budget is not kept at all. */
	texture_recycler_put(&r, texC, TEXTURE_RECYCLER_BYTES + 1);
	EXPECT_EQ_INT(destroyed, 2);
	EXPECT_EQ_INT(r.count, TEXTURE_RECYCLER_COUNT - 1);
	texture_recycler_drop_all(&r);
	EXPECT_EQ_INT(destroyed, TEXTURE_RECYCLER_COUNT + 1);
	EXPECT_EQ_INT(r.bytes, 0);
	destroyed = 0;
	texture_recycler_put(&r, texA, TEXTURE_RECYCLER_BYTES - 50);
	texture_recycler_put(&r, texB, 100);
	EXPECT_EQ_INT(destroyed, 1);
	EXPECT_EQ_INT(r.count, 1);

	/* Age. */
	for (i = 0; i < TEXTURE_RECYCLER_FRAMES; i++)
		texture_recycler_next_frame(&r);
	EXPECT_EQ_INT(r.count, 1);
	texture_recycler_next_frame(&r);
	EXPECT_EQ_INT(destroyed, 2);
	EXPECT_EQ_INT(r.count, 0);
	return true;
}

static bool TestUtf8(void)
{
	static const char cut[] = { 'a', 'b', 'c', (char)0xF4 };
	char stray[32];
	int index = 3;
	/* u8_nextchar must stop at the end of the buffer instead of reading past a
	 * truncated multi-byte sequence (a lead byte with no continuation bytes). */
	EXPECT_EQ_INT(u8_nextchar(cut, &index, sizeof(cut)), 0xF4);
	EXPECT_EQ_INT(index, (int)sizeof(cut));
	/* A long run of stray continuation bytes must not walk off the end of the
	 * internal offsetsFromUTF8 table (used to read arbitrarily far out of bounds). */
	memset(stray, 0x80, sizeof(stray));
	index = 0;
	u8_nextchar(stray, &index, sizeof(stray));
	EXPECT_TRUE(index > 0 && index <= (int)sizeof(stray));
	return true;
}

/* Writes the memory block record as states had it when the core still kept one. */
static void WriteOldMemBlockInfo(PointerWrap *p, int slabVersion)
{
	int map;

	state_section(p, "MemBlockInfo", 0, 1);
	for (map = 0; map < 4; map++)
	{
		int count, i;

		state_section(p, "MemSlabMap", 1, 1);
		count = map + 1;
		STATE_DO(p, count);
		for (i = 0; i < count; i++)
		{
			u32 start, end, pc;
			u64 ticks;
			bool allocated;
			char tag[128];

			state_section(p, "MemSlabMapSlab", 1, slabVersion);
			start = i * 16;
			end = start + 16;
			pc = 0;
			ticks = 1;
			allocated = true;
			STATE_DO(p, start);
			STATE_DO(p, end);
			STATE_DO(p, ticks);
			STATE_DO(p, pc);
			STATE_DO(p, allocated);
			memset(tag, 0, sizeof(tag));
			strcpy(tag, "Tag");
			if (slabVersion == 1)
				state_string(p, tag, sizeof(tag));
			else
				state_do(p, tag, slabVersion == 2 ? 32 : 128);
			state_section_end(p, "MemSlabMapSlab");
		}
		state_section_end(p, "MemSlabMap");
	}
	state_section_end(p, "MemBlockInfo");
}

/* Old states must still load: what follows the record is found at the right place. */
static bool TestOldMemBlockInfoSkipped(void)
{
	int slabVersion;

	for (slabVersion = 1; slabVersion <= 3; slabVersion++)
	{
		static u8 buf[16384];
		PointerWrap p;
		u32 after = 0x12345678;
		size_t size;

		state_write(&p, buf, sizeof(buf));
		WriteOldMemBlockInfo(&p, slabVersion);
		STATE_DO(&p, after);
		EXPECT_FALSE(state_failed(&p));
		size = state_offset(&p);
		after = 0;
		state_read(&p, buf, size);
		SkipMemBlockInfo(&p);
		STATE_DO(&p, after);
		EXPECT_FALSE(state_failed(&p));
		EXPECT_EQ_HEX(after, 0x12345678);
	}
	return true;
}

/* BlockAllocator backs sceKernelAllocPartitionMemory and friends. It's pure address bookkeeping -
 * no real memory involved - which makes it cheap to check hard: after any sequence of operations
 * the blocks must still tile the range exactly, and the free-space accessors must match reality. */

/* Rebuilds the block list through the public accessors and checks it tiles [start, start+size)
 * with no gaps, overlaps or strays, then cross-checks GetTotalFreeBytes/GetLargestFreeBlockSize
 * against what is actually in the list. */
static bool ValidateAllocator(BlockAllocator *a, u32 rangeStart, u32 rangeSize)
{
	u32 addr = rangeStart;
	u32 totalFree = 0;
	u32 largestFree = 0;
	int guard = 0;
	while (addr < rangeStart + rangeSize)
	{
		const u32 blockStart = block_start(a, addr);
		const u32 blockSize = block_size(a, addr);
		if (blockStart != addr)
			return false;  /* a gap, or the block misreports where it starts */
		if (blockSize == 0 || blockSize == (u32)-1)
			return false;
		if ((u64)blockStart + blockSize > (u64)rangeStart + rangeSize)
			return false;  /* runs off the end of the range */
		if (block_is_free(a, addr))
		{
			totalFree += blockSize;
			if (blockSize > largestFree)
				largestFree = blockSize;
		}
		addr += blockSize;
		if (++guard > 200000)
			return false;  /* cycle in the list */
	}
	if (addr != rangeStart + rangeSize)
		return false;  /* last block overshot the end */
	if (block_total_free(a) != totalFree)
		return false;
	if (block_largest_free(a) != largestFree)
		return false;
	return true;
}

/* Writes one allocator's state and reads it back into another, the way a savestate does.
 * Returns false if either direction reported an error. */
static bool SaveLoadAllocator(BlockAllocator *from, BlockAllocator *to)
{
	static u8 buffer[64 * 1024];
	PointerWrap p;
	state_write(&p, buffer, sizeof(buffer));
	block_alloc_do_state(&p, from);
	if (state_failed(&p))
		return false;
	state_read(&p, buffer, state_offset(&p));
	block_alloc_do_state(&p, to);
	/* Both sides must have walked exactly the same number of bytes. */
	return !state_failed(&p) && state_remaining(&p) == 0;
}

#define kStart 0x08800000u
#define kSize 0x00100000u  /* 1MB */
#define kGrain 256
#define MOST_LIVE 4096

/* The one that an address is taken out of */
static u32 take_live(u32 *live, int *count, int index)
{
	const u32 addr = live[index];
	(*count)--;
	memmove(live + index, live + index + 1, (*count - index) * sizeof(*live));
	return addr;
}

static u32 block_random;
static u32 next_block_random(void)
{
	block_random = block_random * 1103515245u + 12345u;
	return (block_random >> 16) & 0x7FFF;
}

/* Validating is quadratic in the block count, so the churn loops below only do it periodically.
 * A broken tiling or free count doesn't repair itself, so it's still caught, just a few steps late. */
static bool validate_every(int i, int count) { return (i & 63) == 63 || i == count - 1; }

/* A fresh allocator is one free block covering everything. */
static bool block_test_fresh(void)
{
	BlockAllocator a = BLOCK_ALLOC_INIT(kGrain);
	block_alloc_init(&a, kStart, kSize);
	EXPECT_TRUE(ValidateAllocator(&a, kStart, kSize));
	EXPECT_EQ_INT((int)block_total_free(&a), (int)kSize);
	EXPECT_EQ_INT((int)block_largest_free(&a), (int)kSize);
	EXPECT_TRUE(block_is_free(&a, kStart));
	block_alloc_shutdown(&a);
	return true;
}

/* Bottom-up allocation starts at the bottom; top-down ends at the top. */
static bool block_test_ends(void)
{
	BlockAllocator a = BLOCK_ALLOC_INIT(kGrain);
	u32 sizeA, addrA, sizeB, addrB;

	block_alloc_init(&a, kStart, kSize);

	sizeA = 0x1000;
	addrA = block_alloc(&a, &sizeA, false, "bottom");
	EXPECT_EQ_INT((int)addrA, (int)kStart);
	EXPECT_FALSE(block_is_free(&a, addrA));

	sizeB = 0x1000;
	addrB = block_alloc(&a, &sizeB, true, "top");
	EXPECT_EQ_INT((int)(addrB + sizeB), (int)(kStart + kSize));
	EXPECT_TRUE(ValidateAllocator(&a, kStart, kSize));
	EXPECT_EQ_INT((int)block_total_free(&a), (int)(kSize - sizeA - sizeB));

	EXPECT_TRUE(block_free(&a, addrA));
	EXPECT_TRUE(block_free(&a, addrB));
	EXPECT_EQ_INT((int)block_largest_free(&a), (int)kSize);
	EXPECT_TRUE(ValidateAllocator(&a, kStart, kSize));
	block_alloc_shutdown(&a);
	return true;
}

/* Sizes are rounded up to the grain, and the caller is told about it. */
static bool block_test_grain(void)
{
	BlockAllocator a = BLOCK_ALLOC_INIT(kGrain);
	u32 size, addr;

	block_alloc_init(&a, kStart, kSize);
	size = 1;
	addr = block_alloc(&a, &size, false, "tiny");
	EXPECT_FALSE(addr == (u32)-1);
	EXPECT_EQ_INT((int)size, (int)kGrain);
	EXPECT_EQ_INT((int)block_size(&a, addr), (int)kGrain);
	EXPECT_TRUE(ValidateAllocator(&a, kStart, kSize));
	block_alloc_shutdown(&a);
	return true;
}

/* Nonsense sizes are refused rather than wrapping into something huge. */
static bool block_test_nonsense(void)
{
	BlockAllocator a = BLOCK_ALLOC_INIT(kGrain);
	u32 zero, huge;

	block_alloc_init(&a, kStart, kSize);
	zero = 0;
	EXPECT_EQ_INT((int)block_alloc(&a, &zero, false, "zero"), -1);
	huge = kSize + 1;
	EXPECT_EQ_INT((int)block_alloc(&a, &huge, false, "huge"), -1);
	/* A failed allocation must not have disturbed anything. */
	EXPECT_EQ_INT((int)block_total_free(&a), (int)kSize);
	EXPECT_TRUE(ValidateAllocator(&a, kStart, kSize));
	block_alloc_shutdown(&a);
	return true;
}

/* Freeing the middle of three leaves a hole; freeing its neighbours merges it all back. */
static bool block_test_merge(void)
{
	BlockAllocator a = BLOCK_ALLOC_INIT(kGrain);
	u32 s1, s2, s3, a1, a2, a3;

	block_alloc_init(&a, kStart, kSize);
	s1 = 0x10000;
	s2 = 0x10000;
	s3 = 0x10000;
	a1 = block_alloc(&a, &s1, false, "1");
	a2 = block_alloc(&a, &s2, false, "2");
	a3 = block_alloc(&a, &s3, false, "3");
	EXPECT_TRUE(a1 < a2 && a2 < a3);

	EXPECT_TRUE(block_free(&a, a2));
	EXPECT_TRUE(block_is_free(&a, a2));
	EXPECT_EQ_INT((int)block_size(&a, a2), (int)s2);
	EXPECT_TRUE(ValidateAllocator(&a, kStart, kSize));

	EXPECT_TRUE(block_free(&a, a1));
	/* a1 and a2 are adjacent and both free now, so they must have become one block. */
	EXPECT_EQ_INT((int)block_start(&a, a2), (int)a1);
	EXPECT_EQ_INT((int)block_size(&a, a1), (int)(s1 + s2));
	EXPECT_TRUE(ValidateAllocator(&a, kStart, kSize));

	EXPECT_TRUE(block_free(&a, a3));
	EXPECT_EQ_INT((int)block_largest_free(&a), (int)kSize);
	EXPECT_TRUE(ValidateAllocator(&a, kStart, kSize));
	block_alloc_shutdown(&a);
	return true;
}

/* Double free, and freeing an address that was never allocated, must fail rather than corrupt. */
static bool block_test_bad_free(void)
{
	BlockAllocator a = BLOCK_ALLOC_INIT(kGrain);
	u32 size, addr;

	block_alloc_init(&a, kStart, kSize);
	size = 0x1000;
	addr = block_alloc(&a, &size, false, "once");
	EXPECT_TRUE(block_free(&a, addr));
	EXPECT_FALSE(block_free(&a, addr));
	EXPECT_FALSE(block_free(&a, kStart + kSize + 0x1000));  /* outside the range entirely */
	EXPECT_TRUE(ValidateAllocator(&a, kStart, kSize));
	block_alloc_shutdown(&a);
	return true;
}

/* AllocAt places a block exactly, and refuses if it is already taken. */
static bool block_test_exact(void)
{
	BlockAllocator a = BLOCK_ALLOC_INIT(kGrain);
	u32 target, got;

	block_alloc_init(&a, kStart, kSize);
	target = kStart + 0x20000;
	got = block_alloc_at(&a, target, 0x1000, "at");
	EXPECT_EQ_INT((int)got, (int)target);
	EXPECT_FALSE(block_is_free(&a, target));
	EXPECT_TRUE(block_is_free(&a, kStart));  /* the space below it stays free */
	EXPECT_TRUE(ValidateAllocator(&a, kStart, kSize));

	EXPECT_EQ_INT((int)block_alloc_at(&a, target, 0x1000, "again"), -1);
	EXPECT_EQ_INT((int)block_alloc_at(&a, target + 0x800, 0x100, "overlap"), -1);
	EXPECT_TRUE(ValidateAllocator(&a, kStart, kSize));

	EXPECT_TRUE(block_free(&a, target));
	EXPECT_EQ_INT((int)block_largest_free(&a), (int)kSize);
	block_alloc_shutdown(&a);
	return true;
}

/* AllocAligned honours a coarser alignment than the allocator's own grain. */
static bool block_test_aligned(void)
{
	BlockAllocator a = BLOCK_ALLOC_INIT(16);
	u32 skew, size, addr, topSize, topAddr;

	block_alloc_init(&a, kStart + 16, kSize);  /* deliberately not 4K-aligned to start with */
	skew = 0x30;
	EXPECT_FALSE(block_alloc(&a, &skew, false, "skew") == (u32)-1);

	size = 0x1000;
	addr = block_alloc_aligned(&a, &size, 0x1000, 0x1000, false, "aligned");
	EXPECT_FALSE(addr == (u32)-1);
	EXPECT_EQ_INT((int)(addr & 0xFFF), 0);
	EXPECT_TRUE(ValidateAllocator(&a, kStart + 16, kSize));

	topSize = 0x1000;
	topAddr = block_alloc_aligned(&a, &topSize, 0x1000, 0x1000, true, "aligned-top");
	EXPECT_FALSE(topAddr == (u32)-1);
	EXPECT_EQ_INT((int)(topAddr & 0xFFF), 0);
	EXPECT_TRUE(ValidateAllocator(&a, kStart + 16, kSize));
	block_alloc_shutdown(&a);
	return true;
}

/* Fill the range completely, then drain it - nothing should leak or go missing. */
static bool block_test_fill(void)
{
	static u32 addrs[MOST_LIVE];
	int count = 0;
	BlockAllocator a = BLOCK_ALLOC_INIT(kGrain);
	int j;

	block_alloc_init(&a, kStart, kSize);
	for (;;)
	{
		u32 size = 0x4000;
		const u32 addr = block_alloc(&a, &size, false, "fill");
		if (addr == (u32)-1)
			break;
		addrs[count++] = addr;
	}
	EXPECT_EQ_INT(count, (int)(kSize / 0x4000));
	EXPECT_EQ_INT((int)block_total_free(&a), 0);
	EXPECT_TRUE(ValidateAllocator(&a, kStart, kSize));

	for (j = 0; j < count; ++j)
		EXPECT_TRUE(block_free(&a, addrs[j]));
	EXPECT_EQ_INT((int)block_total_free(&a), (int)kSize);
	EXPECT_EQ_INT((int)block_largest_free(&a), (int)kSize);
	EXPECT_TRUE(ValidateAllocator(&a, kStart, kSize));
	block_alloc_shutdown(&a);
	return true;
}

/* AllocAt with a position that is not on the grain: it must still round down to a whole block
 * and keep the range tiled, and it reports back how much the caller actually got from their
 * requested position (which is less than a whole block, since the block starts lower). */
static bool block_test_unaligned(void)
{
	BlockAllocator a = BLOCK_ALLOC_INIT(kGrain);
	u32 unaligned, size, got;

	block_alloc_init(&a, kStart, kSize);
	unaligned = kStart + 0x2010;
	size = 0x100;
	got = block_alloc_at(&a, unaligned, size, "unaligned");
	EXPECT_EQ_INT((int)got, (int)unaligned);
	EXPECT_TRUE(ValidateAllocator(&a, kStart, kSize));
	/* The block it landed in starts at the grain boundary below. */
	EXPECT_EQ_INT((int)block_start(&a, unaligned), (int)(kStart + 0x2000));
	EXPECT_FALSE(block_is_free(&a, unaligned));
	/* Free() takes any address inside the block, so the address AllocAt handed back works. */
	EXPECT_TRUE(block_free(&a, got));
	EXPECT_EQ_INT((int)block_largest_free(&a), (int)kSize);
	EXPECT_TRUE(ValidateAllocator(&a, kStart, kSize));
	block_alloc_shutdown(&a);
	return true;
}

/* FreeExact only accepts the true start of a block, so an unaligned AllocAt address is
 * rejected - worth pinning down, since Free() and FreeExact() differ here. */
static bool block_test_free_exact(void)
{
	BlockAllocator a = BLOCK_ALLOC_INIT(kGrain);
	u32 unaligned, size;

	block_alloc_init(&a, kStart, kSize);
	unaligned = kStart + 0x2010;
	size = 0x100;
	EXPECT_EQ_INT((int)block_alloc_at(&a, unaligned, size, "unaligned"), (int)unaligned);
	EXPECT_FALSE(block_free_exact(&a, unaligned));
	EXPECT_TRUE(block_free_exact(&a, kStart + 0x2000));
	EXPECT_TRUE(ValidateAllocator(&a, kStart, kSize));
	block_alloc_shutdown(&a);
	return true;
}

/* A range whose size is not a multiple of the grain. The leftover tail can never be handed
 * out, but it must not break the tiling or the accounting. */
static bool block_test_odd_size(void)
{
	static u32 addrs[MOST_LIVE];
	int count = 0;
	BlockAllocator a = BLOCK_ALLOC_INIT(kGrain);
	const u32 oddSize = 0x10000 + 0x10;
	int j;

	block_alloc_init(&a, kStart, oddSize);
	EXPECT_TRUE(ValidateAllocator(&a, kStart, oddSize));
	for (;;)
	{
		u32 size = 0x1000;
		const u32 addr = block_alloc(&a, &size, false, "odd");
		if (addr == (u32)-1)
			break;
		addrs[count++] = addr;
		EXPECT_TRUE(ValidateAllocator(&a, kStart, oddSize));
	}
	for (j = 0; j < count; ++j)
		EXPECT_TRUE(block_free(&a, addrs[j]));
	EXPECT_EQ_INT((int)block_total_free(&a), (int)oddSize);
	EXPECT_TRUE(ValidateAllocator(&a, kStart, oddSize));
	block_alloc_shutdown(&a);
	return true;
}

/* Churn again, this time mixing in aligned allocations and AllocAt so the block list gets into
 * shapes the plain alloc/free loop never produces. */
static bool block_test_churn_aligned(void)
{
	static u32 live[MOST_LIVE];
	int count = 0;
	BlockAllocator a = BLOCK_ALLOC_INIT(16);
	int i, j;

	block_alloc_init(&a, kStart, kSize);
	block_random = 987654321;
	for (i = 0; i < 3000; ++i)
	{
		const int op = next_block_random() % 100;
		if (op < 30 && count > 0)
		{
			const int idx = next_block_random() % count;
			EXPECT_TRUE(block_free(&a, take_live(live, &count, idx)));
		}
		else if (op < 60)
		{
			u32 size = ((next_block_random() % 32) + 1) * 16;
			const u32 addr = block_alloc(&a, &size, (next_block_random() % 2) != 0, "churn2");
			if (addr != (u32)-1)
				live[count++] = addr;
		}
		else if (op < 90)
		{
			/* Alignments of 16, 64, 256, 1024, 4096. */
			const u32 align = 16u << ((next_block_random() % 5) * 2);
			u32 size = ((next_block_random() % 32) + 1) * 16;
			const u32 addr = block_alloc_aligned(&a, &size, align, align, (next_block_random() % 2) != 0, "aligned2");
			if (addr != (u32)-1)
			{
				if ((addr & (align - 1)) != 0)
				{
					printf("AllocAligned returned %08x for alignment %08x at iteration %d\n", addr, align, i);
					return false;
				}
				live[count++] = addr;
			}
		}
		else
		{
			const u32 pos = kStart + ((next_block_random() % (kSize / 0x1000)) * 0x1000);
			const u32 addr = block_alloc_at(&a, pos, 0x800, "at2");
			if (addr != (u32)-1)
				live[count++] = addr;
		}
		if (validate_every(i, 3000) && !ValidateAllocator(&a, kStart, kSize))
		{
			printf("BlockAllocator invariant broken by iteration %d\n", i);
			return false;
		}
	}

	for (j = 0; j < count; ++j)
		EXPECT_TRUE(block_free(&a, live[j]));
	EXPECT_EQ_INT((int)block_total_free(&a), (int)kSize);
	EXPECT_EQ_INT((int)block_largest_free(&a), (int)kSize);
	EXPECT_TRUE(ValidateAllocator(&a, kStart, kSize));
	block_alloc_shutdown(&a);
	return true;
}

/* Randomised churn. Fixed seed so a failure is reproducible; the point is to reach block
 * layouts hand-written cases would not, while checking the invariants after every step. */
static bool block_test_churn(void)
{
	static u32 live[MOST_LIVE], sizes[MOST_LIVE];
	int count = 0;
	BlockAllocator a = BLOCK_ALLOC_INIT(kGrain);
	int i, j;

	block_alloc_init(&a, kStart, kSize);
	block_random = 12345;
	for (i = 0; i < 2000; ++i)
	{
		const bool doAlloc = count == 0 || (next_block_random() % 100) < 55;
		if (doAlloc)
		{
			u32 size = ((next_block_random() % 64) + 1) * kGrain;
			const bool fromTop = (next_block_random() % 2) != 0;
			const u32 addr = block_alloc(&a, &size, fromTop, "churn");
			if (addr != (u32)-1)
			{
				int j;

				/* It must not overlap anything already handed out. */
				for (j = 0; j < count; ++j)
				{
					const bool overlaps = addr < live[j] + sizes[j] && live[j] < addr + size;
					EXPECT_FALSE(overlaps);
				}
				live[count] = addr;
				sizes[count++] = size;
			}
		}
		else
		{
			const int idx = next_block_random() % count;
			int left = count;
			EXPECT_TRUE(block_free(&a, take_live(live, &count, idx)));
			take_live(sizes, &left, idx);
		}
		if (validate_every(i, 2000) && !ValidateAllocator(&a, kStart, kSize))
		{
			printf("BlockAllocator invariant broken by iteration %d\n", i);
			return false;
		}
	}

	for (j = 0; j < count; ++j)
		EXPECT_TRUE(block_free(&a, live[j]));
	/* Everything given back means one free block again - if merging ever misses a case, this
	 * is where it shows up. */
	EXPECT_EQ_INT((int)block_total_free(&a), (int)kSize);
	EXPECT_EQ_INT((int)block_largest_free(&a), (int)kSize);
	EXPECT_TRUE(ValidateAllocator(&a, kStart, kSize));
	block_alloc_shutdown(&a);
	return true;
}

/* Savestates. An allocator that nothing has Init'd yet has no blocks at all, and that has to
 * survive a round trip as readily as a populated one - sceVideocodec saves an allocator for
 * memory no game has asked for until it plays a video. */
static bool block_test_empty_state(void)
{
	BlockAllocator empty = BLOCK_ALLOC_INIT(kGrain);
	BlockAllocator loaded = BLOCK_ALLOC_INIT(kGrain);
	block_alloc_init(&loaded, kStart, kSize);  /* starts populated, to prove the load clears it */
	EXPECT_TRUE(SaveLoadAllocator(&empty, &loaded));
	EXPECT_EQ_INT((int)block_total_free(&loaded), 0);
	EXPECT_EQ_INT((int)block_largest_free(&loaded), 0);
	EXPECT_FALSE(block_is_free(&loaded, kStart));

	/* And an empty one can be Init'd afterwards and behave normally. */
	block_alloc_init(&loaded, kStart, kSize);
	EXPECT_TRUE(ValidateAllocator(&loaded, kStart, kSize));
	block_alloc_shutdown(&loaded);
	block_alloc_shutdown(&empty);
	return true;
}

static bool block_test_state(void)
{
	BlockAllocator a = BLOCK_ALLOC_INIT(kGrain);
	BlockAllocator b = BLOCK_ALLOC_INIT(kGrain);
	u32 size1, size2, a1, a2;

	block_alloc_init(&a, kStart, kSize);
	size1 = 0x1000;
	size2 = 0x2000;
	a1 = block_alloc(&a, &size1, false, "saved1");
	a2 = block_alloc(&a, &size2, true, "saved2");

	EXPECT_TRUE(SaveLoadAllocator(&a, &b));
	EXPECT_TRUE(ValidateAllocator(&b, kStart, kSize));
	EXPECT_EQ_INT((int)block_total_free(&b), (int)block_total_free(&a));
	EXPECT_EQ_INT((int)block_largest_free(&b), (int)block_largest_free(&a));
	EXPECT_FALSE(block_is_free(&b, a1));
	EXPECT_FALSE(block_is_free(&b, a2));
	EXPECT_EQ_STR(block_tag(&b, a1), "saved1");
	EXPECT_EQ_STR(block_tag(&b, a2), "saved2");
	/* The loaded copy is a working allocator, not just a readable snapshot. */
	EXPECT_TRUE(block_free(&b, a1));
	EXPECT_TRUE(block_free(&b, a2));
	EXPECT_EQ_INT((int)block_largest_free(&b), (int)kSize);
	block_alloc_shutdown(&b);
	block_alloc_shutdown(&a);
	return true;
}

static bool TestBlockAllocator(void)
{
	return block_test_fresh() &&
		block_test_ends() &&
		block_test_grain() &&
		block_test_nonsense() &&
		block_test_merge() &&
		block_test_bad_free() &&
		block_test_exact() &&
		block_test_aligned() &&
		block_test_fill() &&
		block_test_unaligned() &&
		block_test_free_exact() &&
		block_test_odd_size() &&
		block_test_churn_aligned() &&
		block_test_churn() &&
		block_test_empty_state() &&
		block_test_state();
}

static uint64_t rnd(void)
{
	static uint64_t state = 0x9E3779B97F4A7C15ULL;
	state ^= state << 13;
	state ^= state >> 7;
	state ^= state << 17;
	return state;
}

static float from_bits(uint32_t bits)
{
	float f;
	memcpy(&f, &bits, sizeof(f));
	return f;
}

static uint32_t to_bits(float f)
{
	uint32_t bits;
	memcpy(&bits, &f, sizeof(bits));
	return bits;
}

static int clamp_exponent(int e) { return e < 0 ? 0 : e > 254 ? 254 : e; }

/* vfpu_dot's SIMD versions against the reference, on inputs chosen to make trouble: close
 * exponents, cancelling products, ties, zeroes and subnormals, the overflow and underflow edges,
 * inf and NaN, and sums whose rounding carries into the next power of two. */
static bool same_dot(const float a[4], const float b[4])
{
	const uint32_t expected = to_bits(vfpu_dot_reference(a, b));
	const uint32_t actual = to_bits(vfpu_dot(a, b));
	if (expected == actual)
		return true;
	printf("vfpu_dot(%08x %08x %08x %08x, %08x %08x %08x %08x) = %08x, expected %08x\n",
		to_bits(a[0]), to_bits(a[1]), to_bits(a[2]), to_bits(a[3]), to_bits(b[0]), to_bits(b[1]), to_bits(b[2]), to_bits(b[3]), actual, expected);
	return false;
}

static bool TestVFPUDot(void)
{
	static const float ones[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	int n, e;

	for (n = 0; n < 4000000; n++)
	{
		float a[4], b[4];
		const int mode = (int)(rnd() & 15);
		const int base = 1 + (int)(rnd() % 254);
		const int spread = mode < 8 ? 3 : 40;
		int i;

		for (i = 0; i < 4; i++)
		{
			int ea, eb;
			uint32_t xa, xb;

			if (mode == 15)
			{
				a[i] = from_bits((uint32_t)rnd());
				b[i] = from_bits((uint32_t)rnd());
				continue;
			}
			ea = base + (int)(rnd() % (2 * spread + 1)) - spread;
			eb = 127 + (int)(rnd() % (2 * spread + 1)) - spread;
			ea = clamp_exponent(ea);
			eb = clamp_exponent(eb);
			xa = ((uint32_t)rnd() & 0x80000000) | (ea << 23) | ((uint32_t)rnd() & 0x7FFFFF);
			xb = ((uint32_t)rnd() & 0x80000000) | (eb << 23) | ((uint32_t)rnd() & 0x7FFFFF);
			switch (rnd() & 63)
			{
			case 0:
				xa &= 0x80000000;
				break;
			case 1:
				xb &= 0x807FFFFF;
				break;
			case 2:
				xa |= 0x7F800000;
				xa &= 0xFF800000;
				break;
			case 3:
				xb |= 0x7FC00000;
				break;
			case 4:
				xa &= 0xFFFF0000;
				break;
			}
			a[i] = from_bits(xa);
			b[i] = from_bits(xb);
		}
		if (mode == 5)
		{
			/* Nearly cancelling products. */
			a[1] = -a[0];
			b[1] = from_bits(to_bits(b[0]) ^ ((uint32_t)rnd() & 7));
		}
		if (!same_dot(a, b))
			return false;
	}

	/* Sums just below and above a power of two, whose rounding carries into the next exponent:
	 * 1.0 from just under it, and inf at the top of the range. */
	for (e = 1; e <= 254; e++)
	{
		int s;

		for (s = 0; s < 2; s++)
		{
			const uint32_t sign = (uint32_t)s << 31;
			int k;

			for (k = 1; k <= 40; k++)
			{
				const uint32_t small = e - k >= 1 ? ((uint32_t)(e - k) << 23) | ((uint32_t)k * 0x2AAAA) : 0;
				float a[4];
				a[0] = from_bits(sign | (e << 23));
				a[1] = from_bits((sign ^ 0x80000000u) | small);
				a[2] = a[3] = 0.0f;
				if (!same_dot(a, ones))
					return false;
				a[0] = from_bits(sign | (e << 23) | 0x7FFFFF);
				a[1] = from_bits(sign | small);
				if (!same_dot(a, ones))
					return false;
				a[2] = a[1];
				if (!same_dot(a, ones))
					return false;
			}
		}
	}
	return true;
}

#define HALF_PI 1.57079632679489661923

static bool TestVFPUSinCos(void)
{
	float sine, cosine;
	float angle;

	vfpu_sincos(0.0f, &sine, &cosine);
	EXPECT_EQ_FLOAT(sine, 0.0f);
	EXPECT_EQ_FLOAT(cosine, 1.0f);
	vfpu_sincos(1.0f, &sine, &cosine);
	EXPECT_APPROX_EQ_FLOAT(sine, 1.0f);
	EXPECT_APPROX_EQ_FLOAT(cosine, 0.0f);
	vfpu_sincos(2.0f, &sine, &cosine);
	EXPECT_APPROX_EQ_FLOAT(sine, 0.0f);
	EXPECT_APPROX_EQ_FLOAT(cosine, -1.0f);
	vfpu_sincos(3.0f, &sine, &cosine);
	EXPECT_APPROX_EQ_FLOAT(sine, -1.0f);
	EXPECT_APPROX_EQ_FLOAT(cosine, 0.0f);
	vfpu_sincos(4.0f, &sine, &cosine);
	EXPECT_EQ_FLOAT(sine, 0.0f);
	EXPECT_EQ_FLOAT(cosine, 1.0f);
	vfpu_sincos(5.0f, &sine, &cosine);
	EXPECT_APPROX_EQ_FLOAT(sine, 1.0f);
	EXPECT_APPROX_EQ_FLOAT(cosine, 0.0f);

	vfpu_sincos(-1.0f, &sine, &cosine);
	EXPECT_EQ_FLOAT(sine, -1.0f);
	EXPECT_EQ_FLOAT(cosine, 0.0f);
	vfpu_sincos(-2.0f, &sine, &cosine);
	EXPECT_EQ_FLOAT(sine, 0.0f);
	EXPECT_EQ_FLOAT(cosine, -1.0f);

	for (angle = -10.0f; angle < 10.0f; angle += 0.1f)
	{
		vfpu_sincos(angle, &sine, &cosine);
		EXPECT_APPROX_EQ_FLOAT(sine, sin(angle * HALF_PI));
		EXPECT_APPROX_EQ_FLOAT(cosine, cos(angle * HALF_PI));
	}
	return true;
}

static bool TestVFPUMatrixTranspose(void)
{
	MatrixSize sz = M_4x4;
	int matrix = 0;  /* M000 */
	u8 cols[4];
	u8 rows[4];
	int transposed, i;
	u8 x_cols[4], x_rows[4];

	GetMatrixColumns(matrix, sz, cols);
	GetMatrixRows(matrix, sz, rows);

	transposed = Xpose(matrix);

	GetMatrixColumns(transposed, sz, x_cols);
	GetMatrixRows(transposed, sz, x_rows);

	for (i = 0; i < GetMatrixSide(sz); i++)
	{
		EXPECT_EQ_INT(cols[i], x_rows[i]);
		EXPECT_EQ_INT(x_cols[i], rows[i]);
	}
	return true;
}

static bool TestParseLBN(void)
{
	const char *validStrings[] = {
		"/sce_lbn0x5fa0_size0x1428",
		"/sce_lbn7050_sizeee850",
		"/sce_lbn0x5eeeh_size0x234x",  /* Check for trailing chars. See #7960. */
		"/sce_lbneee__size434.",  /* Check for trailing chars. See #7960. */
	};
	int expectedResults[][2] = {
		{0x5fa0, 0x1428},
		{0x7050, 0xee850},
		{0x5eee, 0x234},
		{0xeee,  0x434},
	};
	const char *invalidStrings[] = {
		"/sce_lbn0x5fa0_sze0x1428",
		"",
		"//",
	};
	int i;

	for (i = 0; i < ARRAY_SIZE(validStrings); i++)
	{
		u32 startSector = 0, readSize = 0;
		EXPECT_TRUE(iso_parse_lbn(validStrings[i], &startSector, &readSize));
		EXPECT_EQ_INT(startSector, expectedResults[i][0]);
		EXPECT_EQ_INT(readSize, expectedResults[i][1]);
	}
	for (i = 0; i < ARRAY_SIZE(invalidStrings); i++)
	{
		u32 startSector, readSize;
		EXPECT_FALSE(iso_parse_lbn(invalidStrings[i], &startSector, &readSize));
	}
	return true;
}

#define BUF_SIZE 1024

static bool TestQuickTexHash(void)
{
	static u32 words[BUF_SIZE / 4 + 4];
	char *buf = (char *)(((uintptr_t)words + 15) & ~(uintptr_t)15);
	int i, j;

	memset(buf, 0, BUF_SIZE);
	EXPECT_EQ_HEX(StableQuickTexHash(buf, BUF_SIZE), 0xaa756edc);

	memset(buf, 1, BUF_SIZE);
	EXPECT_EQ_HEX(StableQuickTexHash(buf, BUF_SIZE), 0x66f81b1c);

	strncpy(buf, "hello", BUF_SIZE);
	EXPECT_EQ_HEX(StableQuickTexHash(buf, BUF_SIZE), 0xf6028131);

	strncpy(buf, "goodbye", BUF_SIZE);
	EXPECT_EQ_HEX(StableQuickTexHash(buf, BUF_SIZE), 0xef81b54f);

	/* Simple patterns. */
	for (i = 0; i < BUF_SIZE; ++i)
	{
		buf[i] = i & 0xFF;
	}
	EXPECT_EQ_HEX(StableQuickTexHash(buf, BUF_SIZE), 0x0d64531c);

	j = 573;
	for (i = 0; i < BUF_SIZE; ++i)
	{
		j += ((i * 7) + (i & 3)) * 11;
		buf[i] = j & 0xFF;
	}
	EXPECT_EQ_HEX(StableQuickTexHash(buf, BUF_SIZE), 0x58de8dbc);

	return true;
}

static bool TestCLZ(void)
{
	static const uint32_t input[] = {
		0xFFFFFFFF,
		0x00FFFFF0,
		0x00101000,
		0x00003000,
		0x00000001,
		0x00000000,
	};
	static const uint32_t expected[] = {
		0,
		8,
		11,
		18,
		31,
		32,
	};
	int i;

	for (i = 0; i < ARRAY_SIZE(input); i++)
	{
		EXPECT_EQ_INT(clz32(input[i]), expected[i]);
	}
	return true;
}

static bool TestMemMap(void)
{
	int r;

	static const struct { uint32_t base, size; int mirrors; } ranges[] = {
		{ 0x08000000, RAM_DOUBLE_SIZE, 3 },  /* the kernel's too */
		{ 0x00010000, SCRATCHPAD_SIZE, 2 },
		{ 0x04000000, 0x00800000, 2 }  /* VRAM (although we don't take wrapping into account here...) */
	};
	static const uint32_t extraBits[] = {
		0x00000000,
		0x40000000,
		0x80000000,
	};

	g_MemorySize = RAM_DOUBLE_SIZE;
	for (r = 0; r < 3; ++r)
	{
		const uint32_t size = ranges[r].size;
		int i;

		for (i = 0; i < ranges[r].mirrors; ++i)
		{
			const uint32_t base = ranges[r].base | extraBits[i];

			EXPECT_TRUE(IsValidAddress(base));
			EXPECT_TRUE(IsValidAddress(base + size - 1));
			EXPECT_FALSE(IsValidAddress(base + size));
			EXPECT_FALSE(IsValidAddress(base - 1));

			EXPECT_EQ_HEX(ClampValidSizeAt(base, size), size);
			EXPECT_EQ_HEX(ClampValidSizeAt(base, size + 1), size);
			EXPECT_EQ_HEX(ClampValidSizeAt(base, size - 1), size - 1);
			EXPECT_EQ_HEX(ClampValidSizeAt(base, 0), 0);
			EXPECT_EQ_HEX(ClampValidSizeAt(base, 0x80000001), size);
			EXPECT_EQ_HEX(ClampValidSizeAt(base, 0x40000001), size);
			EXPECT_EQ_HEX(ClampValidSizeAt(base, 0x20000001), size);
			EXPECT_EQ_HEX(ClampValidSizeAt(base, 0x10000001), size);

			EXPECT_EQ_HEX(ClampValidSizeAt(base + size - 0x10, 0x20000001), 0x10);
		}
	}

	EXPECT_FALSE(IsValidAddress(0x00015000));
	EXPECT_FALSE(IsValidAddress(0x04900000));
	EXPECT_EQ_HEX(ClampValidSizeAt(0x00015000, 4), 0);
	EXPECT_EQ_HEX(ClampValidSizeAt(0x04900000, 4), 0);

	/* Test the regular kernel check */
	EXPECT_TRUE(IsKernelAddress(0x08002000));
	EXPECT_TRUE(IsKernelAddress(0x08000000));  /* to avoid our patches at the start of kernel ram */
	EXPECT_TRUE(IsKernelAddress(0x08300000));  /* to avoid our patches at the start of kernel ram */
	EXPECT_FALSE(IsKernelAddress(0x08800000));  /* to avoid our patches at the start of kernel ram */

	/* Test the code kernel space hack. */
	EXPECT_TRUE(IsKernelCodeAddress(0x08002000));
	EXPECT_FALSE(IsKernelCodeAddress(0x08000000));  /* to avoid our patches at the start of kernel ram */
	EXPECT_TRUE(IsKernelCodeAddress(0x08300000));  /* to avoid our patches at the start of kernel ram */
	EXPECT_FALSE(IsKernelCodeAddress(0x08800000));  /* to avoid our patches at the start of kernel ram */

	return true;
}

static bool TestSmallDataConvert(void)
{
	float f[4] = { 1.0f / 255.0f, 2.0f / 255.0f, 3.0f / 255.0f, 4.0f / 255.f };
	uint32_t result = Float4ToUint8x4(f);
	EXPECT_EQ_HEX(result, 0x04030201);
	return true;
}

static u32 ReferenceRGBA5551ToRGBA8888(u16 src)
{
	u8 r = Convert5To8((src >> 0) & 0x1F);
	u8 g = Convert5To8((src >> 5) & 0x1F);
	u8 b = Convert5To8((src >> 10) & 0x1F);
	u8 a = (src >> 15) & 0x1;
	a = (a) ? 0xff : 0;
	return (a << 24) | (b << 16) | (g << 8) | r;
}

static u32 ReferenceRGB565ToRGBA8888(u16 src)
{
	u8 r = Convert5To8((src >> 0) & 0x1F);
	u8 g = Convert6To8((src >> 5) & 0x3F);
	u8 b = Convert5To8((src >> 11) & 0x1F);
	u8 a = 0xFF;
	return (a << 24) | (b << 16) | (g << 8) | r;
}

static bool TestColorConv(void)
{
	int i;

	/* Can exhaustively test the 16->32 conversions. */
	for (i = 0; i < 65536; i++)
	{
		u16 col16 = i;

		u32 reference = ReferenceRGBA5551ToRGBA8888(col16);
		u32 value = RGBA5551ToRGBA8888(col16);
		EXPECT_EQ_INT(reference, value);

		reference = ReferenceRGB565ToRGBA8888(col16);
		value = RGB565ToRGBA8888(col16);
		EXPECT_EQ_INT(reference, value);
	}

	return true;
}

#if PPSSPP_ARCH(SSE2) && defined(__GNUC__)
__attribute__((target("sse4.1")))
#endif
static bool TestSIMD(void)
{
#if PPSSPP_ARCH(SSE2)
	static const u16 want[] = { 0x1111, 0x2222, 0x3333, 0x4444, 0, 0, 0, 0 };
	static const u16 want2[] = { 0x1111, 0x2222, 0x3333, 0x4444, 0x5555, 0x6666, 0x7777, 0x8888 };
	const __m128i a = _mm_set_epi16(0, 0x4444, 0, 0x3333, 0, 0x2222, 0, 0x1111);
	const __m128i b = _mm_set_epi16(0, (s16)0x8888, 0, 0x7777, 0, 0x6666, 0, 0x5555);
	u16 got[8];
	_mm_storeu_si128((__m128i *)got, _mm_packu_epi32_SSE2(a));
	EXPECT_TRUE(!memcmp(got, want, sizeof(got)));
	_mm_storeu_si128((__m128i *)got, _mm_packu2_epi32_SSE2(a, b));
	EXPECT_TRUE(!memcmp(got, want2, sizeof(got)));
#endif
	return true;
}

static bool TestLinAlg(void)
{
	static const float m1[16] = {
		1, 2, 3, 4,
		5, 6, 7, 8,
		9, 10, 11, 12,
		13, 14, 15, 16
	};
	static const float m2[16] = {
		56, 0, 24, 2,
		0.5f, 35, 2, 4,
		1, 6, 1, 2,
		4, 0, -1, -4
	};
	static const float correct[16] = {
		298.0f, 380.0f, 462.0f, 544.0f,
		245.5f, 287.0f, 328.5f, 370.0f,
		66.0f, 76.0f, 86.0f, 96.0f,
		-57.0f, -58.0f, -59.0f, -60.0f,
	};

	static const float correct4x4[16] = {
		30.0f, 36.0f, 42.0f, 0.0f,
		66.0f, 81.0f, 96.0f, 0.0f,
		102.0f, 126.0f, 150.0f, 0.0f,
		148.0f, 182.0f, 216.0f, 1.0f,
	};
	static const float correct4x4transposed[16] = {
		14.0f, 32.0f, 50.0f, 68.0f,
		32.0f, 77.0f, 122.0f, 167.0f,
		50.0f, 122.0f, 194.0f, 266.0f,
		68.0f, 167.0f, 266.0f, 366.0f,
	};
	static const float lastRow[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	float a4x4[16];
	float b4x4[16];
	float d[16];
	int i;

	matrix_mul_44(d, m2, m1);

	for (i = 0; i < 16; i++)
	{
		EXPECT_EQ_FLOAT(d[i], correct[i]);
	}

	/* OK, now test 4x3 multiplication. */
	matrix_43_to_44(a4x4, m1);
	matrix_43_to_44(b4x4, m1);
	matrix_mul_44(d, a4x4, b4x4);

	for (i = 0; i < 16; i++)
	{
		EXPECT_EQ_FLOAT(d[i], correct4x4[i]);
	}

	matrix_43_to_34_transposed(b4x4, m1);
	memcpy(b4x4 + 12, lastRow, sizeof(lastRow));
	matrix_mul_44(d, a4x4, b4x4);

	for (i = 0; i < 16; i++)
	{
		EXPECT_EQ_FLOAT(d[i], correct4x4transposed[i]);
	}
	return true;
}

/* The 8.3 short names games read out of d_private. These aren't verified against hardware yet (no
 * pspautotest covers d_private), so this pins down the behavior we chose - notably that the counter
 * keeps going past ~4 rather than switching to a hash the way Windows does. */
#define MOST_NAMES 8

/* The names, and then what they become */
static bool has_short_names(const char *const *names, const char *const *want, int count)
{
	fat_short_name_t got[MOST_NAMES];
	psp_dir_list_t listing;
	int i;

	memset(&listing, 0, sizeof(listing));
	for (i = 0; i < count; i++)
		psp_dir_list_add(&listing, names[i]);
	fat_short_names(listing.entries, listing.count, got);
	psp_dir_list_free(&listing);
	for (i = 0; i < count; i++)
		EXPECT_EQ_STR(got[i].text, want[i]);
	return true;
}

static bool TestFatShortNames(void)
{
	/* A name that is already valid uppercase 8.3 is kept as-is, and the navigation entries are
	 * left alone. "readme.md" is not: its extension is lowercase, which a PSP can't record, so it
	 * gets a counter - see the next one. */
	static const char *const plain[2][5] = {
		{ ".", "..", "TEST.TXT", "readme.md", "WIPEOUT" },
		{ ".", "..", "TEST.TXT", "README~1.MD", "WIPEOUT" }
	};
	/* Capitalisation, as recorded off a real PSP by pspautotests io/shortname. FAT keeps a
	 * lowercase flag for the base and another for the extension, but the PSP only honours the
	 * base one - so a lowercase base survives on its own and a lowercase extension never does. */
	static const char *const cased[2][4] = {
		{ "shrt", "readme.txt", "UPPER.TXT", "MiXeD.txt" },
		{ "SHRT", "README~1.TXT", "UPPER.TXT", "MIXED~1.TXT" }
	};
	/* Long names get truncated to six characters plus a counter, which keeps counting past ~4.
	 * A different stem numbers independently. */
	static const char *const many[2][7] = {
		{
			"sample-12s.mp3", "sample-15s-cbr-128kbps.mp3", "sample-15s-cbr-192kbps.mp3", "sample-15s-cbr-320kbps.mp3",
			"sample-15s-cbr-64kbps.mp3", "sample-15s-vbr-v0.mp3", "music-sample-320kbps.mp3"
		},
		{
			"SAMPLE~1.MP3", "SAMPLE~2.MP3", "SAMPLE~3.MP3", "SAMPLE~4.MP3",
			"SAMPLE~5.MP3", "SAMPLE~6.MP3", "MUSIC-~1.MP3"
		}
	};
	/* Spaces and characters FAT won't take force a counter even when the name is short enough. */
	static const char *const odd[2][4] = {
		{ "my song.mp3", "a+b.mp3", "no_ext", ".hidden" },
		{ "MYSONG~1.MP3", "A_B~1.MP3", "NO_EXT", "HIDDEN~1" }
	};
	/* The rest of what io/shortname records, so the whole recorded set is pinned here and not
	 * only in a test that needs a PSP to re-run. */
	static const char *const hw[2][6] = {
		{
			"a.b.c.txt", "noextensionhere", "sp ace.txt", "+plus[brack].txt",
			"toolongextension.mpeg", "LongDirectoryName"
		},
		{ "ABC~1.TXT", "NOEXTE~1", "SPACE~1.TXT", "_PLUS_~1.TXT", "TOOLON~1.MPE", "LONGDI~1" }
	};
	/* Two long names sharing a six character stem must not collide. */
	static const char *const collide[2][2] = {
		{ "longname-one.txt", "longname-two.txt" },
		{ "LONGNA~1.TXT", "LONGNA~2.TXT" }
	};
	return has_short_names(plain[0], plain[1], 5) &&
		has_short_names(cased[0], cased[1], 4) &&
		has_short_names(many[0], many[1], 7) &&
		has_short_names(odd[0], odd[1], 4) &&
		has_short_names(hw[0], hw[1], 6) &&
		has_short_names(collide[0], collide[1], 2);
}

static int avc_opened, avc_closed;

/* A decoder of the frontend's: nothing for the first packet, and the same picture for each after that */
typedef struct avc_fixture
{
	int packets;
	bool drained;
} avc_fixture_t;

static void avc_picture(struct retro_video_decode_frame *frame)
{
	static const u8 pixels[12] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
	memset(frame, 0, sizeof(*frame));
	frame->planes[0] = pixels;
	frame->planes[1] = pixels + 8;
	frame->planes[2] = pixels + 10;
	frame->strides[0] = 4;
	frame->strides[1] = frame->strides[2] = 2;
	frame->width = 4;
	frame->height = 2;
	frame->hardware = true;
}

static void *avc_open(void)
{
	avc_opened++;
	return test_alloc(sizeof(avc_fixture_t));
}

static void *avc_open_none(void) { return NULL; }

static void avc_close(void *decoder)
{
	avc_closed++;
	free(decoder);
}

static int avc_decode(void *decoder, const uint8_t *data, size_t size, struct retro_video_decode_frame *frame)
{
	avc_fixture_t *fixture = (avc_fixture_t *)decoder;
	if (!size || data[0] == 0xff)
		return -1;
	if (++fixture->packets == 1)
		return 0;
	avc_picture(frame);
	return 1;
}

static int avc_drain(void *decoder, struct retro_video_decode_frame *frame)
{
	avc_fixture_t *fixture = (avc_fixture_t *)decoder;
	if (fixture->drained)
		return 0;
	fixture->drained = true;
	avc_picture(frame);
	return 1;
}

static bool test_avc_frontend(void)
{
	static const u8 data[] = { 0 }, bad[] = { 0xff };
	struct retro_video_decode_interface iface;
	avc_opened = avc_closed = 0;
	memset(&iface, 0, sizeof(iface));
	iface.interface_version = RETRO_VIDEO_DECODE_INTERFACE_VERSION;
	iface.open = avc_open;
	iface.decode = avc_decode;
	iface.drain = avc_drain;
	iface.close = avc_close;
	avc_set_frontend_decoder(&iface);
	{
		avc_decoder_t *decoder = avc_decoder_new();
		EXPECT_EQ_INT(avc_opened, 1);
		EXPECT_FALSE(avc_decoder_decode(decoder, data, sizeof(data), false));
		EXPECT_EQ_INT(avc_decoder_result(decoder), 0);
		EXPECT_TRUE(avc_decoder_decode(decoder, data, sizeof(data), false));
		EXPECT_EQ_INT(avc_decoder_width(decoder), 4);
		EXPECT_EQ_INT(avc_decoder_height(decoder), 2);
		EXPECT_EQ_INT(avc_decoder_stride(decoder, 1), 2);
		EXPECT_EQ_INT(avc_decoder_plane(decoder, 0)[7], 8);
		EXPECT_EQ_INT(avc_decoder_plane(decoder, 1)[1], 10);
		EXPECT_EQ_INT(avc_decoder_plane(decoder, 2)[1], 12);
		EXPECT_FALSE(avc_decoder_decode(decoder, bad, sizeof(bad), false));
		EXPECT_EQ_INT(avc_decoder_result(decoder), -1);
		EXPECT_TRUE(avc_decoder_plane(decoder, 0) == NULL);
		EXPECT_TRUE(avc_decoder_drain(decoder, false));
		EXPECT_FALSE(avc_decoder_drain(decoder, false));
		avc_decoder_flush(decoder);
		EXPECT_EQ_INT(avc_closed, 1);
		EXPECT_EQ_INT(avc_opened, 2);
		EXPECT_FALSE(avc_decoder_has_frame(decoder));
		EXPECT_FALSE(avc_decoder_decode(decoder, data, sizeof(data), false));
		EXPECT_TRUE(avc_decoder_decode(decoder, data, sizeof(data), false));
		avc_decoder_free(decoder);
	}
	EXPECT_EQ_INT(avc_opened, avc_closed);
	iface.open = avc_open_none;
	{
		avc_decoder_t *fallback = avc_decoder_new();
		avc_decoder_flush(fallback);
		EXPECT_FALSE(avc_decoder_has_frame(fallback));
		avc_decoder_free(fallback);
	}
	return true;
}

static bool TestAvcFrontend(void)
{
	const bool ok = test_avc_frontend();
	avc_set_frontend_decoder(NULL);
	return ok;
}

#define TEST_ITEM(name) { #name, Test##name }

static const struct test_item {
	const char *name;
	bool (*run)(void);
} tests[] = {
	TEST_ITEM(AvcFrontend),
#if PPSSPP_ARCH(AMD64) || PPSSPP_ARCH(X86)
	TEST_ITEM(X64Emitter),
#endif
	TEST_ITEM(VFPUSinCos),
	TEST_ITEM(VFPUDot),
	TEST_ITEM(BasisVectorAllocFails),
	TEST_ITEM(TextureRecycler),
	TEST_ITEM(BlockAllocator),
	TEST_ITEM(OldMemBlockInfoSkipped),
	TEST_ITEM(D3D12ShaderBank),
	TEST_ITEM(TemporalUpscaler),
	TEST_ITEM(IndexGenerator),
	TEST_ITEM(Utf8),
	TEST_ITEM(Jit),
	TEST_ITEM(VFPUMatrixTranspose),
	TEST_ITEM(ParseLBN),
	TEST_ITEM(QuickTexHash),
	TEST_ITEM(CLZ),
	TEST_ITEM(MemMap),
	TEST_ITEM(ShaderGenerators),
	TEST_ITEM(BuiltinVulkanShaders),
	TEST_ITEM(BuiltinTextureShaders),
	TEST_ITEM(BuiltinDepalShaders),
	TEST_ITEM(BuiltinGameVertexShaders),
	TEST_ITEM(BuiltinGameFragmentShaders),
	TEST_ITEM(VideoMemoryHost),
	TEST_ITEM(VideoMemory),
	TEST_ITEM(DeferredVideoDecode),
	TEST_ITEM(SoftwareGPUJit),
	TEST_ITEM(ThreadManager),
	TEST_ITEM(NetWait),
	TEST_ITEM(SmallDataConvert),
	TEST_ITEM(ColorConv),
	TEST_ITEM(SIMD),
	TEST_ITEM(LinAlg),
	TEST_ITEM(ZipSlip),
	TEST_ITEM(Lzrc),
	TEST_ITEM(MpegCsc),
	TEST_ITEM(SplineTessellation),
	TEST_ITEM(GEMath),
	TEST_ITEM(TextureReplacer),
	TEST_ITEM(Ktx2Transcode),
#ifdef PPSSPP_VIDEO_SURFACE_GPU_TEST
	TEST_ITEM(VulkanVideoSurface),
#endif
	TEST_ITEM(FatShortNames)
};

static bool is_chosen(int test, int argc, char **argv)
{
	int i;

	if (argc == 2 && string_is_equal_noncase(argv[1], "all"))
		return true;
	for (i = 1; i < argc; i++)
	{
		if (string_is_equal_noncase(argv[i], tests[test].name))
			return true;
	}
	return false;
}

/* A name that isn't one is an error: a partial run (from a typo) would be worse. */
static bool are_known(int argc, char **argv)
{
	bool known = argc > 1;
	int i;

	if (argc == 2 && string_is_equal_noncase(argv[1], "all"))
		return true;
	for (i = 1; i < argc; i++)
	{
		int t = 0;
		while (t < ARRAY_SIZE(tests) && !string_is_equal_noncase(argv[i], tests[t].name))
			t++;
		if (t == ARRAY_SIZE(tests))
		{
			printf("Unknown test: %s\n", argv[i]);
			known = false;
		}
	}
	return known;
}

int main(int argc, char **argv)
{
	static const char *failed[ARRAY_SIZE(tests)];
	int passes = 0, fails = 0;
	int i;

	setvbuf(stdout, NULL, _IONBF, 0);
	SetCurrentThreadName("UnitTest");
	cpu_info_detect();
	/* In case we're on ARM, assume this is available. */
	cpu_info.bVFPv4 = true;

	if (!are_known(argc, argv))
	{
		int i;

		printf("Give it \"all\", or one or more of these tests:\n\n");
		for (i = 0; i < ARRAY_SIZE(tests); i++)
			printf("  * %s\n", tests[i].name);
		return 1;
	}
	for (i = 0; i < ARRAY_SIZE(tests); i++)
	{
		if (!is_chosen(i, argc, argv))
			continue;
		printf("\n**** Running test %s ****\n", tests[i].name);
		if (tests[i].run())
		{
			passes++;
		}
		else
		{
			printf("%s: FAILED\n", tests[i].name);
			failed[fails++] = tests[i].name;
		}
	}
	if (passes > 0)
		printf("%d tests passed.\n", passes);
	if (fails > 0)
		printf("%d tests failed!\n", fails);
	for (i = 0; i < fails; i++)
		printf("  * %s\n", failed[i]);
	return fails > 0 ? 2 : 0;
}
