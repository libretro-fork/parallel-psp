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

/* The run state of the emulated machine and what stops it, for C and C++ alike. Core/Core.h has
 * the C++ names. All of it belongs to the thread that runs the CPU. */

#pragma once

#include <boolean.h>
#include <retro_atomic.h>

#include "Common/CommonTypes.h"

/* RUNNING must be at 0, NEXTFRAME must be at 1: the jit compares with them. */
enum CoreState {
	/* Emulation is running normally. */
	CORE_RUNNING_CPU = 0,
	/* Emulation was running normally, just reached the end of a frame. */
	CORE_NEXTFRAME,
	/* Set this when running to bounce out from the dispatcher and just go back in again. Useful for things like cache clears. */
	CORE_REENTER_DISPATCH,
	/* Core is not running. */
	CORE_POWERDOWN,
	/* The game did what it can't go on from. */
	CORE_RUNTIME_ERROR,
	/* Running the GE. When done, will switch over to RUNNING_CPU. */
	CORE_RUNNING_GE
};

/* Kinds for Core_MemoryException */
enum {
	MEMORY_EXCEPTION_NONE = 0,
	MEMORY_EXCEPTION_UNKNOWN,
	MEMORY_EXCEPTION_READ_WORD,
	MEMORY_EXCEPTION_WRITE_WORD,
	MEMORY_EXCEPTION_HLE_READ,
	MEMORY_EXCEPTION_HLE_WRITE,
	MEMORY_EXCEPTION_READ_BLOCK,
	MEMORY_EXCEPTION_WRITE_BLOCK,
	MEMORY_EXCEPTION_ALIGNMENT
};

/* Kinds for Core_ExecException */
enum {
	EXEC_EXCEPTION_JUMP = 0,
	EXEC_EXCEPTION_THREAD,
	EXEC_EXCEPTION_PERM,  /* trying to execute kernel space instructions in user space */
	EXEC_EXCEPTION_ILLEGAL
};

#ifdef __cplusplus
extern "C" {
#else

/* Written on the CPU thread, read anywhere. The jit reads it in place. */
extern retro_atomic_int_t coreState;

#define CORE_STATE()        retro_atomic_load_acquire_int(&coreState)
#define SET_CORE_STATE(s)   retro_atomic_store_release_int(&coreState, (s))

/* accessSize is 0 where the size isn't known. info is more to say in the log, or NULL. */
void Core_MemoryException(u32 address, u32 accessSize, u32 pc, int type, const char *info);
/* The same from within a system call, which the log names. */
void Core_MemoryExceptionHLE(u32 address, u32 accessSize, int type);
/* Can't be ignored. address != pc when this is called for a jump instruction: pc is the source. */
void Core_ExecException(u32 address, u32 pc, int type);

#endif

void Core_BreakException(u32 pc);
/* A division by zero that the game has unmasked in fcr31 - a masked one just sets the flag bit
 * and produces the IEEE default result, without coming through here. */
void Core_FPUException(u32 pc);

/* The game ends itself. */
void Core_Stop(void);
/* The end of a frame. False if the core wasn't running. */
bool Core_NextFrame(void);
/* Switches from CPU emulation to GE display list execution. */
void Core_SwitchToGe(void);
/* Whether the core stands still: no game, or one that can't go on. */
bool Core_IsStopped(void);
/* If you've done things that mess with caches, call this so we can run deferred operations. */
void Core_ReenterDispatcher(void);
/* Runs until the end of the frame, or whatever else hands back to the frontend. */
void Core_RunLoopUntil(u64 globalticks);

#ifdef __cplusplus
}
#endif
