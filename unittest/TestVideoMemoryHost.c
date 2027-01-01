/* Copyright (c) 2012- PPSSPP Project.
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/ */

#include "ppsspp_config.h"
#include "Core/HW/VideoMemory.h"
#include "Core/MemMapC.h"
#include "Core/System.h"
#include "Core/MIPS/MIPSC.h"
#include "unittest/UnitTest.h"

#if PPSSPP_VIDEO_MEMORY_FAULTS
typedef struct pixels
{
	int copies;
	u32 address;
} pixels_t;

static bool materialize(void *owner)
{
	pixels_t *pixels = (pixels_t *)owner;
	int i;

	pixels->copies++;
	for (i = 0; i < 64; ++i)
		WriteUnchecked_U32(0x12340000 + i, pixels->address + i * 4);
	return true;
}

static bool test_mapped(void)
{
	static const u32 aliases[] = { 0, 0x40000000, 0x80000000, 0xC0000000 };
	pixels_t pixels = { 0, 0x08810080 };
	u32 mirror;
	int i;

	EXPECT_TRUE(CanDeferVideoMemory());
	for (i = 0; i < 4; i++)
	{
		EXPECT_TRUE(TrackVideoMemory(pixels.address, 256, &pixels, materialize));
		/* A direct native load uses the same protected mapping as generated code. */
		EXPECT_EQ_HEX(*(volatile const u32 *)(g_memBase + (pixels.address | aliases[i])), 0x12340000);
		EXPECT_TRUE(!HasVideoMemory(pixels.address, 1));
	}
	EXPECT_EQ_INT(pixels.copies, 4);
	EXPECT_TRUE(TrackVideoMemory(pixels.address, 256, &pixels, materialize));
	*(u32 *)(g_memBase + (pixels.address | 0x40000000)) = 0x87654321;
	EXPECT_TRUE(!HasVideoMemory(pixels.address, 1));
	EXPECT_EQ_INT(pixels.copies, 5);
	EXPECT_EQ_HEX(ReadUnchecked_U32(pixels.address), 0x87654321);
	EXPECT_EQ_HEX(ReadUnchecked_U32(pixels.address + 4), 0x12340001);
	EXPECT_TRUE(TrackVideoMemory(pixels.address, 256, &pixels, materialize));
	EXPECT_TRUE(PrepareVideoMemoryOverwrite(pixels.address, 256));
	EXPECT_TRUE(!HasVideoMemory(pixels.address, 1));
	EXPECT_EQ_INT(pixels.copies, 5);
	EXPECT_TRUE(TrackVideoMemory(pixels.address, 256, &pixels, materialize));
	EXPECT_TRUE(ResolveAllVideoMemory());
	EXPECT_EQ_INT(pixels.copies, 6);
	pixels.address = 0x04010080;
	for (mirror = 0; mirror < 4; ++mirror)
		for (i = 0; i < 2; i++)
		{
			EXPECT_TRUE(TrackVideoMemory(pixels.address, 256, &pixels, materialize));
			EXPECT_EQ_HEX(*(volatile const u32 *)(g_memBase + pixels.address + mirror * 0x00200000 + aliases[i]), 0x12340000);
			EXPECT_TRUE(!HasVideoMemory(pixels.address, 1));
		}
	EXPECT_EQ_INT(pixels.copies, 14);
	ResetVideoMemory();
	return true;
}
#endif

bool TestVideoMemoryHost(void)
{
#if PPSSPP_VIDEO_MEMORY_FAULTS
	const u32 old_size = g_MemorySize;
	bool ok;

	EXPECT_TRUE(!mem_map_active());
	g_MemorySize = RAM_NORMAL_SIZE;
	EXPECT_TRUE(mem_map_init(false));
	ok = test_mapped();
	mem_map_shutdown();
	g_MemorySize = old_size;
	return ok;
#else
	EXPECT_TRUE(!CanDeferVideoMemory());
	return true;
#endif
}
