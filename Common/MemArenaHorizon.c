/* Copyright (C) 2023 M4xw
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
 * If not, see http://www.gnu.org/licenses/ */

#include "Common/MemArena.h"
#include "Common/SwitchMemory.h"

#ifdef HAVE_SWITCH_CODE

#include "Common/LogC.h"

static u8 *window;

size_t mem_arena_round(size_t size)
{
	return size;
}

bool mem_arena_open(size_t size)
{
	window = (u8 *)switch_arena_make(size);
	if (!window)
		ERROR_LOG(LOG_MemMap, "The system gives no memory of %d bytes that can be mapped", (int)size);
	return window != NULL;
}

u8 *mem_arena_base(void)
{
	return window;
}

bool mem_arena_map(size_t offset, size_t size, u8 *at)
{
	return switch_arena_view(at, offset, size) != 0;
}

void mem_arena_unmap(size_t offset, size_t size, u8 *at)
{
	(void)offset;
	(void)size;
	switch_arena_unview(at);
}

void mem_arena_close(void)
{
	switch_arena_free();
	window = NULL;
}

#endif
