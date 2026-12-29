// Copyright (c) 2012- PPSSPP Project.
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.
//
// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/
//
// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.


// Code of the parts that are still classes: a space (CodeSpace.h) with the names that those of the other CPUs have.

#pragma once

#include "Common/ABI.h"
#include "Common/x64Emitter.h"

class XCodeBlock {
public:
	XCodeBlock() {}
	virtual ~XCodeBlock() { code_space_free(&space_); }
	XCodeBlock(const XCodeBlock &) = delete;
	XCodeBlock &operator=(const XCodeBlock &) = delete;

	void AllocCodeSpace(int size) { code_space_alloc(&space_, size); }
	void ClearCodeSpace(int offset) { code_space_clear(&space_, offset, 0xCCCCCCCC); }

	void BeginWrite(size_t expected) {
		code_space_begin(&space_, expected);
		writing_ = true;
	}
	void EndWrite() {
		code_space_end(&space_);
		writing_ = false;
	}

	u8 *GetCodePtr() const { return writing_ ? code_ptr : space_.next; }
	size_t GetOffset(const u8 *ptr) const { return ptr - space_.region; }
	size_t GetSpaceLeft() const { return code_space_left(&space_); }
	bool IsInSpace(const u8 *ptr) const { return code_space_has(&space_, ptr); }
	// Not while it's being written
	void ResetCodePtr(size_t offset) { space_.next = space_.region + offset; }

private:
	code_space_t space_{};
	bool writing_ = false;
};
