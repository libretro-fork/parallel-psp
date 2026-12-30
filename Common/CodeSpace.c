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
#include <string.h>
#include "Common/CodeSpace.h"
#include "Common/LogC.h"
#include "Common/MemoryUtil.h"
#include "Common/SwitchMemory.h"

u8 *code_ptr;
ptrdiff_t code_writable;

bool code_space_alloc(code_space_t *space, size_t size)
{
	memset(space, 0, sizeof(*space));
#ifdef HAVE_SWITCH_CODE
	{
		void *rw = NULL;

		space->region = (u8 *)switch_code_alloc(size, &rw);
		if (space->region)
			space->writable = (u8 *)rw - space->region;
	}
#else
	space->region = (u8 *)AllocateExecutableMemory(size);
#endif
	if (!space->region)
	{
		ERROR_LOG(LOG_JIT, "No memory for %d bytes of code", (int)size);
		return false;
	}
	space->size = size;
	space->next = space->region;
	return true;
}

void code_space_free(code_space_t *space)
{
	if (space->region)
	{
#ifdef HAVE_SWITCH_CODE
		switch_code_free(space->region);
#else
		ProtectMemoryPages(space->region, space->size, MEM_PROT_READ | MEM_PROT_WRITE);
		FreeExecutableMemory(space->region, space->size);
#endif
	}
	memset(space, 0, sizeof(*space));
}

void code_space_clear(code_space_t *space, size_t offset, u32 fill)
{
	u8 *to, *end;

	if (!space->region)
		return;
	to  = space->region + space->writable + offset;
	end = space->region + space->writable + space->size;
	if (PlatformIsWXExclusive())
		ProtectMemoryPages(space->region, space->size, MEM_PROT_READ | MEM_PROT_WRITE);
	for (; to + sizeof(fill) <= end; to += sizeof(fill))
		memcpy(to, &fill, sizeof(fill));
	space->next = space->region + offset;
	/* What is left has to run again. */
	if (PlatformIsWXExclusive() && offset != 0)
		ProtectMemoryPages(space->region, offset, MEM_PROT_READ | MEM_PROT_EXEC);
}

void code_space_begin(code_space_t *space, size_t expected)
{
	const size_t left = code_space_left(space);

	space->start    = space->next;
	space->expected = expected < left ? expected : left;
	space->before   = code_ptr;
	code_ptr        = space->next;
	space->writable_before = code_writable;
	code_writable          = space->writable;
	/* The last page can have code already. */
	if (PlatformIsWXExclusive())
		ProtectMemoryPages(space->start, space->expected, MEM_PROT_READ | MEM_PROT_WRITE);
}

void code_space_end(code_space_t *space)
{
	size_t size = (size_t)(code_ptr - space->start);

	if (PlatformIsWXExclusive())
	{
		if (size > space->expected)
			WARN_LOG(LOG_JIT, "%d bytes of code were expected, not %d", (int)space->expected, (int)size);
		else
			size = space->expected;
		ProtectMemoryPages(space->start, size, MEM_PROT_READ | MEM_PROT_EXEC);
	}
	space->next = code_ptr;
	code_ptr    = space->before;
	code_writable = space->writable_before;
}
