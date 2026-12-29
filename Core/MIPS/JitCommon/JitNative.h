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

// For the jits that are in C++.

#pragma once

#include <string>

#include "Common/CommonTypes.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/MIPSTables.h"

namespace MIPSComp {
	// The functions of the guest's instructions
	class MIPSFrontendInterface {
	public:
		virtual ~MIPSFrontendInterface() {}

#define X(name) virtual void Comp_##name(MIPSOpcode op) = 0;
		COMPILE_LIST(X)
#undef X
	};

	// As jit_ops_t
	class JitInterface {
	public:
		virtual ~JitInterface() {}

		virtual void RunLoop() = 0;
		virtual void Compile(u32 em_address) = 0;
		virtual void ClearCache() = 0;
		virtual void InvalidateCacheAt(u32 em_address, u32 length) = 0;
		virtual void UpdateFCR31() {}
		virtual MIPSOpcode GetOriginalOp(MIPSOpcode op) = 0;
		virtual void DoState(PointerWrap *p) = 0;
		virtual void TakeOutBlocks() = 0;
		virtual void PutBackBlocks() = 0;

		virtual bool CodeInRange(const u8 *ptr) const = 0;
		virtual bool IsAtDispatchFetch(const u8 *ptr) const {
			return false;
		}
		virtual const u8 *GetCrashHandler() const = 0;
		virtual bool DescribeCodePtr(const u8 *ptr, std::string &name) = 0;
	};

	// What those have in common that compile straight from the guest's code, with the blocks of JitBlockCache.h.
	class BlockJit : public JitInterface, public MIPSFrontendInterface {
	public:
		BlockJit();
		~BlockJit();

		void InvalidateCacheAt(u32 em_address, u32 length) override;
		MIPSOpcode GetOriginalOp(MIPSOpcode op) override;
		void DoState(PointerWrap *p) override;
		void TakeOutBlocks() override;
		void PutBackBlocks() override;

		void Comp_RunBlock(MIPSOpcode op) override;
		void Comp_DoNothing(MIPSOpcode op) override {}

	protected:
		// Call with the start of the code once there is memory for it.
		void InitBlocks(const u8 *code);

		virtual void LinkBlock(u8 *exitPoint, const u8 *checkedEntry) = 0;
		virtual void UnlinkBlock(const u8 *checkedEntry, u32 originalAddress) = 0;

		u32 GetCompilerPC() const {
			return js.compilerPC;
		}
		MIPSOpcode GetOffsetInstruction(int offset) const;
		void EatInstruction(MIPSOpcode op);

		JitOptions jo;
		JitState js;
		MIPSState *mips_;
	};
}

// Has the instruction's function of the jit compile it.
void MIPSCompileOp(MIPSOpcode op, MIPSComp::MIPSFrontendInterface *jit, JitState *js);
