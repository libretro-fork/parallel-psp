// Copyright (C) 2023 M4xw

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

#include "Common/SwitchMemory.h"
#ifdef HAVE_SWITCH_CODE

#include "Common/Log.h"
#include "Common/MemArena.h"

static u8 *memoryBase;

size_t MemArena::roundup(size_t x) {
	return x;
}

bool MemArena::NeedsProbing() {
	return false;
}

bool MemArena::GrabMemSpace(size_t size) {
	memoryBase = (u8 *)switch_arena_make(size);
	if (!memoryBase)
		ERROR_LOG(Log::MemMap, "The system gives no memory of %d bytes that can be mapped", (int)size);
	return memoryBase != nullptr;
}

void MemArena::ReleaseSpace() {
	switch_arena_free();
	memoryBase = nullptr;
}

void *MemArena::CreateView(s64 offset, size_t size, void *base) {
	return switch_arena_view(base, (size_t)offset, size) ? base : nullptr;
}

void MemArena::ReleaseView(s64 offset, void *view, size_t size) {
	switch_arena_unview(view);
}

u8 *MemArena::Find4GBBase() {
	return memoryBase;
}

#endif
