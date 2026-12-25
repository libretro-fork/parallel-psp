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

#include <compat/strl.h>
#include <rthreads/rthreads.h>

#include "Common/LogC.h"
#include "Common/File/HostFile.h"
#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/CoreTimingC.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HW/MemoryStick.h"

#define GIGABYTE ((u64)1024 * 1024 * 1024)

static MemStickState stick_state;
static MemStickFatState fat_state;
static bool needs_assign;
static u64 inserted_at;

/* What the game's save data takes, and at which write that was. */
static u64 current_use;
static u32 current_use_generation;
static u32 write_generation = 1;

/* What would be free without the game's save data. The thread that finds out has it in
 * counted_free until it is joined. */
static u64 initial_free;
static u64 counted_free;
static sthread_t *free_thread;
static char free_thread_game[32];

/* The size of what is in the directories of the game's save data. */
static u64 savedata_size(char *path, size_t size, const char *game)
{
	host_dir_t dir;
	host_file_info_t info;
	u64 total = 0;

	if (!host_dir_open(&dir, path, size))
		return 0;
	while (host_dir_next(&dir, &info))
	{
		if (info.is_directory && dir.name[0] != '.' && !strncmp(dir.name, game, strlen(game)))
		{
			const s64 inner = host_dir_size(path, size);
			if (inner > 0)
				total += inner;
		}
	}
	host_dir_close(&dir);
	return total;
}

static void count_free(void *userdata)
{
	char path[HOST_PATH_SIZE];
	s64 space = 0;

	(void)userdata;
	INFO_LOG(LOG_System, "Calculating initial savedata size for %s...", free_thread_game);
	/* NOTE: We only really need to sum up the diskspace for subfolders related to this game, and add it to the actual free space,
	 * to obtain the free space with the save data removed. */
	if (!config_savedata_dir(path, sizeof(path)))
		return;
	host_free_space(path, &space);
	counted_free = space + savedata_size(path, sizeof(path), free_thread_game);
}

static void finish_count(void)
{
	if (free_thread)
		sthread_join(free_thread);
	free_thread = NULL;
	if (!initial_free)
		initial_free = counted_free;
}

void MemoryStick_DoState(PointerWrap *p)
{
	const int version = state_section(p, "MemoryStick", 1, 5);

	if (!version)
		return;
	STATE_DO(p, stick_state);
	STATE_DO(p, fat_state);
	/* The size of it. */
	if (version == 2 || version == 3)
		state_skip(p, sizeof(u64));
	if (version >= 5)
	{
		/* Keep the basis the game has seen, even when the state is loaded in another session. */
		if (!state_loading(p))
			finish_count();
		STATE_DO(p, initial_free);
	}
	if (version >= 3)
	{
		STATE_DO(p, needs_assign);
		STATE_DO(p, inserted_at);
	}
	state_section_end(p, "MemoryStick");
}

MemStickState MemoryStick_State(void)
{
	return stick_state;
}

MemStickFatState MemoryStick_FatState(void)
{
	/* It's been long enough for us to be done mounting the memory stick. */
	if (needs_assign && coretiming_ticks() > inserted_at + US_TO_CYCLES(500 * 1000))
		MemoryStick_SetFatState(PSP_FAT_MEMORYSTICK_STATE_ASSIGNED);
	return fat_state;
}

u64 MemoryStick_FreeSpace(const char *game)
{
	const CompatFlags *compat = psp_compat_flags();
	/* Cap the memory stick size to avoid math errors when old games get sizes that were
	 * not planned for back then (even though 2GB cards were available.)
	 * We have a compat setting to make it even smaller for Harry Potter : Goblet of Fire, see #13266. */
	const u64 size = compat->ReportSmallMemstick ? GIGABYTE : config_memstick_size_gb() * GIGABYTE;
	u64 space      = 0;
	u64 real;

	INFO_LOG(LOG_IO, "Calculating free disk space (%s)", game);

	/* Assume the memory stick is only used to store savedata, for the current game only. */
	if (current_use_generation != write_generation)
	{
		char path[HOST_PATH_SIZE];
		current_use            = config_savedata_dir(path, sizeof(path)) ? savedata_size(path, sizeof(path), game) : 0;
		current_use_generation = write_generation;
	}

	if (current_use < size)
		space = size - current_use;
	/* There's more stuff in the memstick than the size we report.
	 * This doesn't work, so we'll just have to lie. Not sure what the best way is. */
	else if (compat->ReportSmallMemstick)
		space = GIGABYTE / 2;  /* just pick a value. */

	if (compat->MemstickFixedFree)
	{
		/* Assassin's Creed: Bloodlines fails to save if free space changes incorrectly during game.
		 * See issue #12761 */
		finish_count();
		real = current_use <= initial_free ? initial_free - current_use : 0;
		return real < space ? real : space;
	}
	if (config_accurate_free_space())
	{
		real  = pspfs_free_space("ms0:/");
		space = real < space ? real : space;
		INFO_LOG(LOG_IO, "Done calculating free disk space: %llu", (unsigned long long)space);
	}
	else
		INFO_LOG(LOG_IO, "Reporting simulated free disk space: %llu", (unsigned long long)space);
	return space;
}

void MemoryStick_NotifyWrite(void)
{
	write_generation++;
}

void MemoryStick_SetFatState(MemStickFatState state)
{
	fat_state    = state;
	needs_assign = false;
}

void MemoryStick_SetState(MemStickState state)
{
	if (stick_state == state)
		return;
	INFO_LOG(LOG_System, "Memory stick state changed: %d -> %d", stick_state, state);
	stick_state = state;
	/* If removed, we unmount.  Otherwise, mounting is delayed. */
	if (state == PSP_MEMORYSTICK_STATE_NOT_INSERTED)
		MemoryStick_SetFatState(PSP_FAT_MEMORYSTICK_STATE_UNASSIGNED);
	else
	{
		inserted_at  = coretiming_ticks();
		needs_assign = true;
	}
}

void MemoryStick_NotifyGameName(const char *game)
{
	/* See issue #12761 */
	if (!psp_compat_flags()->MemstickFixedFree || counted_free || free_thread)
		return;
	strlcpy(free_thread_game, game, sizeof(free_thread_game));
	free_thread = sthread_create(count_free, NULL);
	if (!free_thread)
		count_free(NULL);
}

void MemoryStick_Init(void)
{
	const bool inserted = config_memstick_inserted();

	stick_state  = inserted ? PSP_MEMORYSTICK_STATE_INSERTED : PSP_MEMORYSTICK_STATE_NOT_INSERTED;
	fat_state    = inserted ? PSP_FAT_MEMORYSTICK_STATE_ASSIGNED : PSP_FAT_MEMORYSTICK_STATE_UNASSIGNED;
	needs_assign = false;
}

void MemoryStick_Shutdown(void)
{
	finish_count();
	initial_free = 0;
	counted_free = 0;
}
