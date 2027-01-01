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

#include "Core/HW/VideoMemory.h"
#include "unittest/UnitTest.h"

typedef struct protection
{
	int protects, unprotects;
	bool fail;
} protection_t;

typedef struct pixels
{
	int copies;
	bool fail;
} pixels_t;

static bool copy(void *owner)
{
	pixels_t *pixels = (pixels_t *)owner;
	pixels->copies++;
	return !pixels->fail;
}

static bool protect(void *context, uint32_t address, uint32_t size, bool on)
{
	protection_t *state = (protection_t *)context;
	if (state->fail || (address & 4095) || (size & 4095))
		return false;
	if (on)
		state->protects++;
	else
		state->unprotects++;
	return true;
}

bool TestVideoMemory(void)
{
	protection_t protection = { 0, 0, false };
	pixels_t pixels[10], capacity[65], group = { 0, false };
	video_memory_t memory;
	uint32_t address;
	int i;

	memset(pixels, 0, sizeof(pixels));
	memset(capacity, 0, sizeof(capacity));
	video_memory_init(&memory, protect, &protection, 4096);
	address = 0x08801080;
	EXPECT_TRUE(video_memory_track(&memory, address, 512, &pixels[0], copy));
	EXPECT_TRUE(video_memory_contains(&memory, address, 1));
	EXPECT_TRUE(video_memory_contains(&memory, address | 0xC0000000, 1));
	EXPECT_TRUE(!video_memory_contains(&memory, address + 8192, 1));
	EXPECT_EQ_INT(pixels[0].copies, 0);
	/* A partial write first makes the whole old surface CPU-visible. */
	EXPECT_TRUE(video_memory_prepare_overwrite(&memory, address + 20, 1));
	EXPECT_EQ_INT(pixels[0].copies, 1);
	EXPECT_EQ_INT(memory.count, 0);
	EXPECT_TRUE(video_memory_resolve(&memory, address, 512));
	EXPECT_EQ_INT(pixels[0].copies, 1);
	EXPECT_TRUE(video_memory_track(&memory, address, 512, &pixels[0], copy));
	EXPECT_TRUE(video_memory_prepare_overwrite(&memory, address | 0x40000000, 512));
	EXPECT_EQ_INT(pixels[0].copies, 1);
	EXPECT_EQ_INT(memory.count, 0);
	/* Unrelated bytes sharing a protected page must remain accessible too. */
	EXPECT_TRUE(video_memory_track(&memory, address, 512, &pixels[0], copy));
	EXPECT_TRUE(video_memory_resolve(&memory, address - 1, 1));
	EXPECT_EQ_INT(pixels[0].copies, 2);
	EXPECT_TRUE(video_memory_track(&memory, address, 512, &pixels[0], copy));
	EXPECT_TRUE(video_memory_track(&memory, address + 600, 32, &pixels[1], copy));
	EXPECT_EQ_INT(pixels[0].copies, 3);
	EXPECT_EQ_INT(memory.count, 1);
	EXPECT_TRUE(video_memory_resolve_owner(&memory, &pixels[1]));
	EXPECT_EQ_INT(pixels[1].copies, 1);
	/* A failed download must retain protection and the pending owner. */
	pixels[2].fail = true;
	EXPECT_TRUE(video_memory_track(&memory, address, 512, &pixels[2], copy));
	EXPECT_TRUE(!video_memory_resolve_all(&memory));
	EXPECT_TRUE(video_memory_contains(&memory, address, 1));
	EXPECT_EQ_INT(memory.count, 1);
	pixels[2].fail = false;
	EXPECT_TRUE(video_memory_resolve_all(&memory));
	EXPECT_EQ_INT(pixels[2].copies, 2);
	protection.fail = true;
	EXPECT_TRUE(!video_memory_track(&memory, address, 512, &pixels[0], copy));
	EXPECT_EQ_INT(memory.count, 0);
	protection.fail = false;
	/* Bounded storage resolves an older surface rather than losing its pixels. */
	for (i = 0; i < 65; ++i)
		EXPECT_TRUE(video_memory_track(&memory, address + i * 8192, 512, &capacity[i], copy));
	EXPECT_EQ_INT(memory.count, 64);
	EXPECT_EQ_INT(capacity[0].copies, 1);
	EXPECT_TRUE(video_memory_resolve_all(&memory));
	for (i = 0; i < 65; ++i)
		EXPECT_EQ_INT(capacity[i].copies, 1);
	EXPECT_TRUE(video_memory_track(&memory, 0x04201080, 32, &pixels[4], copy));
	EXPECT_TRUE(video_memory_resolve(&memory, 0x44001080, 1));
	EXPECT_EQ_INT(pixels[4].copies, 1);
	EXPECT_TRUE(video_memory_track(&memory, 0x04000080, 32, &pixels[4], copy));
	EXPECT_TRUE(video_memory_contains(&memory, 0x041FFFF0, 0x100));
	EXPECT_TRUE(video_memory_resolve(&memory, 0x041FFFF0, 0x100));
	EXPECT_EQ_INT(pixels[4].copies, 2);
	EXPECT_TRUE(!video_memory_track(&memory, address, 0, &pixels[0], copy));
	EXPECT_TRUE(!video_memory_track(&memory, address, 512, NULL, copy));
	EXPECT_TRUE(!video_memory_track(&memory, address, 512, &pixels[0], NULL));
	EXPECT_TRUE(!video_memory_track(&memory, 0x3FFFFFF0, 0xFFFFFFFF, &pixels[0], copy));
	EXPECT_TRUE(video_memory_track(&memory, address, 512, &pixels[5], copy));
	video_memory_forget_all(&memory);
	EXPECT_EQ_INT(pixels[5].copies, 0);
	EXPECT_TRUE(video_memory_track(&memory, address, 512, &group, copy));
	EXPECT_TRUE(video_memory_track(&memory, address + 600, 32, &group, copy));
	EXPECT_EQ_INT(group.copies, 0);
	EXPECT_TRUE(video_memory_resolve(&memory, address, 1));
	EXPECT_EQ_INT(group.copies, 1);
	EXPECT_EQ_INT(memory.count, 0);
	EXPECT_TRUE(video_memory_track(&memory, address, 512, &group, copy));
	EXPECT_TRUE(video_memory_track(&memory, address + 8192, 32, &group, copy));
	EXPECT_TRUE(video_memory_prepare_overwrite(&memory, address, 512));
	EXPECT_EQ_INT(group.copies, 2);
	EXPECT_EQ_INT(memory.count, 0);
	EXPECT_TRUE(video_memory_track(&memory, address, 512, &group, copy));
	EXPECT_TRUE(video_memory_track(&memory, address + 8192, 32, &group, copy));
	EXPECT_TRUE(video_memory_prepare_overwrite(&memory, address, 8192 + 32));
	EXPECT_EQ_INT(group.copies, 2);
	EXPECT_TRUE(!video_memory_contains_owner(&memory, &group));
	EXPECT_EQ_INT(protection.protects, protection.unprotects);
	return true;
}
