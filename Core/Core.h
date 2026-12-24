// Copyright (c) 2012- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#pragma once

#include "Core/CoreC.h"
#include "Core/ConfigValues.h"

// Written on the CPU thread, read anywhere. The jit reads it in place, and C sees the value alone.
struct SharedCoreState {
	retro_atomic_int_t value;

	operator CoreState() const {
		return (CoreState)retro_atomic_load_acquire_int(const_cast<retro_atomic_int_t *>(&value));
	}
	SharedCoreState &operator=(CoreState state) {
		retro_atomic_store_release_int(&value, (int)state);
		return *this;
	}
};

static_assert(sizeof(SharedCoreState) == 4, "The jit accesses coreState as a 32-bit int");

extern "C" SharedCoreState coreState;

enum class MemoryExceptionType : int {
	NONE = MEMORY_EXCEPTION_NONE,
	UNKNOWN = MEMORY_EXCEPTION_UNKNOWN,
	READ_WORD = MEMORY_EXCEPTION_READ_WORD,
	WRITE_WORD = MEMORY_EXCEPTION_WRITE_WORD,
	HLE_READ = MEMORY_EXCEPTION_HLE_READ,
	HLE_WRITE = MEMORY_EXCEPTION_HLE_WRITE,
	READ_BLOCK = MEMORY_EXCEPTION_READ_BLOCK,
	WRITE_BLOCK = MEMORY_EXCEPTION_WRITE_BLOCK,
	ALIGNMENT = MEMORY_EXCEPTION_ALIGNMENT,
};
enum class ExecExceptionType : int {
	JUMP = EXEC_EXCEPTION_JUMP,
	THREAD = EXEC_EXCEPTION_THREAD,
	PERM = EXEC_EXCEPTION_PERM,
	ILLEGAL = EXEC_EXCEPTION_ILLEGAL,
};

extern "C" void Core_MemoryException(u32 address, u32 accessSize, u32 pc, MemoryExceptionType type, const char *info = nullptr);
extern "C" void Core_MemoryExceptionHLE(u32 address, u32 accessSize, MemoryExceptionType type);
extern "C" void Core_ExecException(u32 address, u32 pc, ExecExceptionType type);
