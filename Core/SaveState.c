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

#include "Common/Serialize/Serializer.h"
#include "Core/ConfigC.h"
#include "Core/Core.h"
#include "Core/CoreTimingC.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/ReplaceTables.h"
#include "Core/HLE/sceKernel.h"
#include "Core/HLE/sceSas.h"
#include "Core/HW/MemoryStick.h"
#include "Core/MIPS/JitCommon/JitC.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MemMapC.h"
#include "Core/SaveState.h"
#include "GPU/GPUC.h"

/* "HALT": the game had gone wrong when it was saved. Older states have
 * another number there, how often savedata was written. */
#define STATE_HALTED 0x544C4148

static bool was_halted;
static int generation;
/* The version that the first state was saved with, of those that led to this one */
static char first_version[128];

bool save_state_was_halted(void)
{
	return was_halted;
}

void save_state_init(void)
{
	generation       = 0;
	first_version[0] = 0;
}

static void do_achievements(PointerWrap *p)
{
	/* RetroArch owns achievements. Consume old client data without restoring it. */
	u32 size = 0;

	if (!state_section(p, "Achievements", 0, 1))
		return;
	STATE_DO(p, size);
	state_skip(p, size);
	state_section_end(p, "Achievements");
}

/* What the jit has in memory is saved before copying it, and restored after. */
static void do_memory(PointerWrap *p)
{
	const bool writing = state_writing(p);

	if (writing)
		jit_take_out_blocks();
	mem_map_do_state(p);
	if (writing)
		jit_put_back_blocks();
}

void save_state_do(PointerWrap *p)
{
	const uid_list_t *replacements = NULL;
	bool keep_blocks               = false;
	int halted                     = CORE_STATE() == CORE_RUNTIME_ERROR ? STATE_HALTED : 0;
	int ver;

	/* Nothing may still be writing PSP memory while it's saved, or be left to write into what's loaded. */
	__SasWaitForMix();
	gpu_flush_pending();

	ver = state_section(p, "SaveStart", 1, 3);
	if (!ver)
		return;

	if (ver >= 2)
	{
		/* Not counted up by a save: saving changes nothing, and a frontend saves at any time. */
		STATE_DO(p, generation);
		if (!first_version[0])
			strlcpy(first_version, config_version(), sizeof(first_version));
		state_string(p, first_version, sizeof(first_version));
	}
	else
		generation = 1;
	if (ver >= 3)
		STATE_DO(p, halted);
	was_halted = ver >= 3 && halted == STATE_HALTED;

	/* Gotta do CoreTiming before HLE, but from v3 we've moved it after the memory stuff. */
	if (ver <= 2)
		coretiming_do_state(p);

	/* Memory is a bit tricky with replacements and the jit, since there's emuhacks in it.
	 * Measuring reads no RAM. */
	if (state_loading(p) || state_writing(p))
		replacements = replacements_take_out();
	/* A load keeps the jit blocks whose code it leaves as it was. */
	if (replacements && state_loading(p))
	{
		keep_blocks = jit_load_begin(replacements->ids, replacements->count);
		mips_keep_jit_on_load(keep_blocks);
	}
	do_memory(p);
	if (ver >= 3)
		coretiming_do_state(p);

	/* Don't bother restoring if reading, we'll deal with that in KernelModuleDoState.
	 * In theory, different functions might have been runtime loaded in the state. */
	if (!state_loading(p))
		replacements_put_back();

	MemoryStick_DoState(p);
	mips_do_state(p);
	HLEDoState(p);
	__KernelDoState(p);
	do_achievements(p);
	/* Kernel object destructors might close open files, so do the filesystem last. */
	pspfs_do_state(p);

	if (keep_blocks)
	{
		mips_keep_jit_on_load(false);
		replacements = replacements_take_out();
		jit_load_end(!state_failed(p), replacements->ids, replacements->count);
		replacements_put_back();
	}
	state_section_end(p, "SaveStart");
}
