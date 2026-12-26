/* Copyright (c) 2020 PPSSPP Project.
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

#include "ppsspp_config.h"

#include <stddef.h>

#include "Core/Instance.h"

#if PPSSPP_PLATFORM(WINDOWS)
#include <boolean.h>
#include <retro_atomic.h>

#include "Common/CommonTypes.h"
#include "Common/CommonWindows.h"
#include "Common/LogC.h"

#define SHARED_NAME "/PPSSPP_ID"
#define SHARED_SIZE 4096

/* The copies share a word: two bytes that aren't used, then the last ID, then how many copies there are. */
#define NEXT_ID(word)  (((word) >> 16) & 0xFF)
#define TOTAL(word)    (((word) >> 24) & 0xFF)

static HANDLE shared;
#endif

uint8_t PPSSPP_ID;

#if PPSSPP_PLATFORM(WINDOWS)
/* Counts one more or one less, and returns the word. 0 if there is none. */
static u32 count_copies(bool more)
{
	retro_atomic_int_t *word = shared ? (retro_atomic_int_t *)MapViewOfFile(shared, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(*word)) : NULL;
	u32 old, next, total;

	if (!word)
	{
		ERROR_LOG(LOG_sceNet, "Could not map view of file %s, error %u", SHARED_NAME, (unsigned)GetLastError());
		return 0;
	}
	do
	{
		old   = (u32)retro_atomic_load_acquire_int(word);
		next  = NEXT_ID(old);
		total = (TOTAL(old) + (more ? 1 : 0xFF)) & 0xFF;
		/* It climbs for as long as there are copies, and 0 is no ID. */
		if (more)
			next = next == 0xFF ? 1 : next + 1;
	} while (!retro_atomic_cas_int(word, (int)old, (int)((old & 0xFFFF) | (next << 16) | (total << 24))));
	UnmapViewOfFile((void *)word);
	return (next << 16) | (total << 24);
}
#endif

/* Must be called only once during init.
 * TODO: replace shm_open & shm_unlink with ashmem or android-shmem */
void InitInstanceCounter(void)
{
#if PPSSPP_PLATFORM(WINDOWS)
	u32 word;

	shared = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, SHARED_SIZE, SHARED_NAME);
	word   = count_copies(true);
	if (word)
	{
		PPSSPP_ID = (uint8_t)NEXT_ID(word);
		return;
	}
#endif
	PPSSPP_ID = 1;
}

void ShutdownInstanceCounter(void)
{
#if PPSSPP_PLATFORM(WINDOWS)
	if (!shared)
		return;
	count_copies(false);
	/* If program exited(or crashed?) or the last handle reference closed the shared memory object will be deleted. */
	CloseHandle(shared);
	shared = NULL;
#endif
}
