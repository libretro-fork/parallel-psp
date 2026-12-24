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

#include <stdio.h>
#include <compat/strl.h>
#ifdef _MSC_VER
#include <compat/msvc.h>
#endif

#include "Core/ConfigC.h"
#include "Core/CoreC.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelC.h"
#include "GPU/GPUC.h"

retro_atomic_int_t coreState = { CORE_POWERDOWN };
/* What to go back to once the display list has run. */
static int stateBeforeGe = CORE_POWERDOWN;

void Core_Stop(void) {
	SET_CORE_STATE(CORE_POWERDOWN);
}

bool Core_IsStopped(void) {
	const int state = CORE_STATE();
	return state == CORE_RUNTIME_ERROR || state == CORE_POWERDOWN;
}

void Core_ReenterDispatcher(void) {
	/* This will flip back into CORE_RUNNING_CPU. */
	if (CORE_STATE() == CORE_RUNNING_CPU)
		SET_CORE_STATE(CORE_REENTER_DISPATCH);
}

void Core_SwitchToGe(void) {
	stateBeforeGe = CORE_STATE();
	SET_CORE_STATE(CORE_RUNNING_GE);
}

void Core_RunLoopUntil(u64 globalticks) {
	for (;;) {
		switch (CORE_STATE()) {
		case CORE_RUNNING_CPU:
			mips_run_until(globalticks);
			/* If we are still running, we must have reached the end of a frame. */
			if (CORE_STATE() == CORE_RUNNING_CPU)
				SET_CORE_STATE(CORE_NEXTFRAME);
			break;  /* Will loop around to go to RUNNING_GE or NEXTFRAME, which will exit. */
		case CORE_REENTER_DISPATCH:
			SET_CORE_STATE(CORE_RUNNING_CPU);
			break;
		case CORE_RUNNING_GE:
			gpu_process_lists();
			hleFinishSyscallAfterGe();
			SET_CORE_STATE(stateBeforeGe);
			break;
		default:
			return;
		}
	}
}

bool Core_NextFrame(void) {
	const int state = CORE_STATE();
	if (state == CORE_RUNNING_CPU || state == CORE_REENTER_DISPATCH) {
		/* REENTER_DISPATCH is just a request to bounce out of the dispatcher and come back in,
		 * so that pending jit cache invalidations get applied. Switching to NEXTFRAME instead
		 * bounces out just as well, and both can happen simultaneously, so need to handle it here. */
		SET_CORE_STATE(CORE_NEXTFRAME);
		return true;
	}
	/* The game went wrong in this very slice. It stays that way. */
	if (state == CORE_RUNTIME_ERROR)
		return true;
	ERROR_LOG(LOG_System, "Core_NextFrame called with wrong core state %d", state);
	return false;
}

/* The game can't go on. A state that is loaded gets it running again. */
static void Halt(void) {
	const int state = CORE_STATE();
	if (state == CORE_RUNNING_CPU)
		SET_CORE_STATE(CORE_RUNTIME_ERROR);
	else if (state != CORE_RUNTIME_ERROR)
		WARN_LOG(LOG_CPU, "Exception outside the running state (%d)", state);
}

static const char *MemoryExceptionName(int type) {
	switch (type) {
	case MEMORY_EXCEPTION_UNKNOWN: return "Unknown";
	case MEMORY_EXCEPTION_READ_WORD: return "Read Word";
	case MEMORY_EXCEPTION_READ_BLOCK: return "Read Block";
	case MEMORY_EXCEPTION_WRITE_WORD: return "Write Word";
	case MEMORY_EXCEPTION_WRITE_BLOCK: return "Read/Write Block";
	case MEMORY_EXCEPTION_HLE_READ: return "HLE Read";
	case MEMORY_EXCEPTION_HLE_WRITE: return "HLE Write";
	case MEMORY_EXCEPTION_ALIGNMENT: return "Alignment";
	default: return "N/A";
	}
}

/* An address, and which loaded module (and section) it falls in if any,
 * e.g. "08804000 [EBOOT.BIN.text+1234]". */
typedef struct AddressText {
	char s[112];
} AddressText;

static const char *DescribeAddress(AddressText *out, u32 address) {
	char desc[96];
	if (DescribeModuleAddress(address, desc, sizeof(desc)))
		snprintf(out->s, sizeof(out->s), "%08x [%s]", address, desc);
	else
		snprintf(out->s, sizeof(out->s), "%08x", address);
	return out->s;
}

void Core_MemoryException(u32 address, u32 accessSize, u32 pc, int type, const char *info) {
	const bool ignore = config_ignore_bad_memory_access();
	AddressText at, from, ra;
	/* In jit, we only flush PC when bad accesses aren't ignored. */
	GENERIC_LOG(LOG_CPU, ignore ? WARNING_LEVEL : ERROR_LEVEL, "%s: SIGSEGV at %s (size: %u bytes) PC (jit: approximate) %s RA %s %s",
		MemoryExceptionName(type), DescribeAddress(&at, address), accessSize, DescribeAddress(&from, pc),
		DescribeAddress(&ra, currentMIPS->r[MIPS_REG_RA]), info ? info : "");
	if (!ignore)
		Halt();
}

void Core_MemoryExceptionHLE(u32 address, u32 accessSize, int type) {
	const bool ignore = config_ignore_bad_memory_access();
	const HLEFunction *func = HLEGetFunctionBeingCalled();
	const u32 pc = mips_pc();
	AddressText at, from, ra;
	const char *extra = "";
	char args[256];
	args[0] = '\0';
	if (func)
		HLEFormatLogArgs(currentMIPS, args, sizeof(args), func->argmask);

	/* We do report some unaligned addresses. */
	if (IsValidAddress(address)) {
		if ((accessSize == 2 || accessSize == 4 || accessSize == 8) && (address & (accessSize - 1)))
			extra = " (unaligned)";
		else if (accessSize > 8 && (accessSize & 3))
			extra = " (unaligned struct)";
	}

	GENERIC_LOG(LOG_CPU, ignore ? WARNING_LEVEL : ERROR_LEVEL, "%s: Invalid access%s in %s(%s) at %s (size %08x) PC %s RA %s",
		MemoryExceptionName(type), extra, func ? func->name : "unknown", args, DescribeAddress(&at, address), accessSize,
		DescribeAddress(&from, pc), DescribeAddress(&ra, currentMIPS->r[MIPS_REG_RA]));
	if (!ignore)
		Halt();
}

void Core_ExecException(u32 address, u32 pc, int type) {
	static const char *const names[] = {
		"CPU Jump: Invalid jump", "Thread switch: Invalid thread switch",
		"Kernel permission: Kernel instruction in user mode", "Illegal instruction"
	};
	AddressText to, from, ra;
	char op[16];
	strlcpy(op, "(invalid)", sizeof(op));
	if (IsValid4AlignedAddress(pc))
		snprintf(op, sizeof(op), "[%08x]", ReadUnchecked_U32(pc));

	ERROR_LOG(LOG_CPU, "%s to %s from PC %s %s RA %s", names[type], DescribeAddress(&to, address),
		DescribeAddress(&from, pc), op, DescribeAddress(&ra, currentMIPS->r[MIPS_REG_RA]));
	Halt();
}

void Core_BreakException(u32 pc) {
	AddressText at;
	if (config_ignore_bad_memory_access()) {
		INFO_LOG(LOG_CPU, "Ignoring CPU exception: break instruction hit at %s", DescribeAddress(&at, pc));
		return;
	}
	ERROR_LOG(LOG_CPU, "CPU exception: break instruction hit at %s", DescribeAddress(&at, pc));
	Halt();
}

/* We can't actually deliver the trap to the game's exception handler - nothing here emulates
 * the FPU exception vector - so all we can do is tell the user about it. Execution continues after
 * this returns, just without the destination register having been written (as on hardware). */
void Core_FPUException(u32 pc) {
	AddressText at;
	if (config_ignore_bad_memory_access()) {
		INFO_LOG(LOG_CPU, "Ignoring FPU exception: Divide by zero at %s", DescribeAddress(&at, pc));
		return;
	}
	ERROR_LOG(LOG_CPU, "FPU exception: Divide by zero at %s, unmasked in fcr31", DescribeAddress(&at, pc));
	Halt();
}
