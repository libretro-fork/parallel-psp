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

#include "ppsspp_config.h"

#include <algorithm>
#include <cstdlib>
#include <vector>

#include "Common/LogOnce.h"
#include "Common/StringUtils.h"
#include "Common/SwitchMemory.h"
#include "Common/Serialize/Serializer.h"
#include "Common/Serialize/SerializeFuncs.h"

#include "Common/Data/Convert/SmallDataConvert.h"
#include "Core/Config.h"

#include "Core/MIPS/IR/IRJit.h"
#include "Core/MIPS/JitCommon/JitBlockCache.h"
#include "Core/MIPS/JitCommon/JitC.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/MIPS/JitCommon/JitState.h"
#include "Core/MIPS/MIPSTables.h"

#if PPSSPP_ARCH(ARM)
#include "../ARM/ArmJit.h"
#elif PPSSPP_ARCH(ARM64)
#include "../ARM64/Arm64Jit.h"
#include "../ARM64/Arm64IRJit.h"
#elif PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64)
#include "../x86/Jit.h"
#include "../x86/X64IRJit.h"
#elif PPSSPP_ARCH(RISCV64)
#include "../RiscV/RiscVJit.h"
#elif PPSSPP_ARCH(LOONGARCH64)
#include "../LoongArch64/LoongArch64Jit.h"
#else
#endif

namespace MIPSComp {
	JitInterface *jit;

	void JitAt(MIPSState *mips) {
		// TODO: We could probably check for a bad pc here, and fire an exception. Could spare us from some crashes.
		// Although, we just tried to load from this address to check for a JIT block, and if we're here, that succeeded..
		jit->Compile(mips->pc);
	}

	void DoDummyJitState(PointerWrap &p) {
		// This is here so the savestate matches between jit and non-jit.
		auto s = p.Section("Jit", 1, 2);
		if (!s)
			return;

		// This is startDefaultPrefix. Writing false made a JIT loading the state assume an uneaten
		// prefix for the rest of the session.
		bool dummy = mips_has_default_prefix(currentMIPS);
		Do(p, dummy);
		if (s >= 2) {
			dummy = true;
			Do(p, dummy);
		}
	}

	BranchInfo::BranchInfo(u32 pc, MIPSOpcode o, MIPSOpcode delayO, bool al, bool l)
		: compilerPC(pc), op(o), delaySlotOp(delayO), likely(l), andLink(al) {
		delaySlotInfo = mips_op_flags(delaySlotOp);
		delaySlotIsBranch = (delaySlotInfo & (IS_JUMP | IS_CONDBRANCH)) != 0;
	}

	u32 ResolveNotTakenTarget(const BranchInfo &branchInfo) {
		u32 notTakenTarget = branchInfo.compilerPC + 8;
		if ((branchInfo.delaySlotInfo & (IS_JUMP | IS_CONDBRANCH)) != 0) {
			// If a branch has a j/jr/jal/jalr as a delay slot, that is run if the branch is not taken.
			// TODO: Technically, in the likely case, we should somehow suppress andLink on this exit.
			bool isJump = (branchInfo.delaySlotInfo & IS_JUMP) != 0;
			// If the delay slot is a branch, likely skips it.
			if (isJump || !branchInfo.likely)
				notTakenTarget -= 4;

			// For a branch (not a jump), it actually should try the delay slot and take its target potentially.
			// This is similar to the VFPU case and has not been seen, so just report it.
			if (!isJump && SignExtend16ToU32(branchInfo.delaySlotOp) != SignExtend16ToU32(branchInfo.op) - 1)
				ERROR_LOG(Log::JIT, "Branch in branch delay slot at %08x with different target", branchInfo.compilerPC);
			if (isJump && branchInfo.likely && (branchInfo.delaySlotInfo & (OUT_RA | OUT_RD)) != 0)
				ERROR_LOG(Log::JIT, "Jump in likely branch delay slot with link at %08x", branchInfo.compilerPC);
	}
		return notTakenTarget;
}

	JitInterface *CreateNativeJit(MIPSState *mipsState, bool useIR) {
#ifdef HAVE_SWITCH_CODE
		if (!switch_code_available())
			return new MIPSComp::IRJit(mipsState, false);
#endif
#if PPSSPP_ARCH(ARM)
		return new MIPSComp::ArmJit(mipsState);
#elif PPSSPP_ARCH(ARM64)
		if (useIR)
			return new MIPSComp::Arm64IRJit(mipsState);
		else
			return new MIPSComp::Arm64Jit(mipsState);
#elif PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64)
		if (useIR)
			return new MIPSComp::X64IRJit(mipsState);
		else
			return new MIPSComp::Jit(mipsState);
#elif PPSSPP_ARCH(RISCV64)
		return new MIPSComp::RiscVJit(mipsState);
#elif PPSSPP_ARCH(LOONGARCH64)
		return new MIPSComp::LoongArch64Jit(mipsState);
#else
		return new MIPSComp::FakeJit(mipsState);
#endif
	}

}

using namespace MIPSComp;

static const MIPSCompileFunc compileFuncs[COMPILE_COUNT] = {
	nullptr,
#define COMPILE_FUNC(name) &MIPSFrontendInterface::Comp_##name,
	COMPILE_LIST(COMPILE_FUNC)
#undef COMPILE_FUNC
};

void MIPSCompileOp(MIPSOpcode op, MIPSFrontendInterface *jit) {
	if (op == 0)
		return;
	const int index = mips_op_compile(op);
	if (index < 0) {
		// Any caught here are due to games crashing, due to cheats or bugs.
		ERROR_LOG(Log::CPU, "MIPSCompileOp: Invalid instruction %08x", op);
		return;
	}
	if (compileFuncs[index]) {
		(jit->*compileFuncs[index])(op);
	} else {
		ERROR_LOG(Log::CPU, "MIPSCompileOp %08x failed", op);
	}
	if (mips_op_flags(op) & OUT_EAT_PREFIX)
		jit->EatPrefix();
}

// What JitC.h has for the rest of the core.

bool jit_exists() {
	return jit != nullptr;
}

bool jit_has_code(const void *code) {
	return jit && jit->CodeInRange((const u8 *)code);
}

bool jit_is_dispatching(const void *code) {
	return jit && jit->IsAtDispatchFetch((const u8 *)code);
}

const void *jit_crash_handler() {
	return jit ? jit->GetCrashHandler() : nullptr;
}

bool jit_describe(const void *code, char *out, size_t size) {
	std::string name;
	if (!jit || !jit->DescribeCodePtr((const u8 *)code, name))
		return false;
	snprintf(out, size, "%s", name.c_str());
	return true;
}

void jit_create(int core) {
	switch (core) {
	case CPU_CORE_JIT:
	case CPU_CORE_JIT_IR:
		jit = CreateNativeJit(&mipsr4k, core == CPU_CORE_JIT_IR);
		break;
	case CPU_CORE_IR_INTERPRETER:
		jit = new IRJit(&mipsr4k, false);
		break;
	default:
		jit = nullptr;
		break;
	}
}

void jit_destroy() {
	JitInterface *old = jit;
	jit = nullptr;
	delete old;
}

void jit_run(u64 ticks) {
	if (jit)
		jit->RunLoopUntil(ticks);
}

void jit_invalidate(u32 address, u32 length) {
	if (jit)
		jit->InvalidateCacheAt(address, length);
}

void jit_clear() {
	if (jit)
		jit->ClearCache();
}

void jit_update_fcr31() {
	if (jit)
		jit->UpdateFCR31();
}

u32 jit_original_op(u32 op) {
	return jit ? jit->GetOriginalOp(op) : op;
}

void jit_do_state(PointerWrap *p) {
	if (jit)
		jit->DoState(*p);
	else
		DoDummyJitState(*p);
}

static std::vector<u32> takenOutBlocks;

void jit_take_out_blocks() {
	if (jit)
		takenOutBlocks = jit->SaveAndClearEmuHackOps();
}

void jit_put_back_blocks() {
	if (jit)
		jit->RestoreSavedEmuHackOps(takenOutBlocks);
}

// The jit's own state, as a savestate holds it.
static std::vector<u8> JitStateBytes() {
	u8 *ptr = nullptr;
	PointerWrap measure(&ptr, PointerWrap::MODE_MEASURE);
	jit->DoState(measure);
	std::vector<u8> bytes(measure.Offset());
	ptr = bytes.data();
	PointerWrap write(&ptr, PointerWrap::MODE_WRITE);
	jit->DoState(write);
	return bytes;
}

// Of a load that keeps blocks: what they were made from, and what was assumed.
static std::vector<uint64_t> loadCodeHashes;
static std::vector<u8> loadAssumptions;
static std::vector<u32> loadReplaced;

static void AddReplaced(const int *replaced, int count) {
	for (int i = 0; i < count; i += 2)
		loadReplaced.push_back(replaced[i]);
}

// They are hashed over memory with no emuhacks here, and again once it is all in.
bool jit_load_begin(const int *replaced, int count) {
	JitBlockCache *blocks = jit ? jit->GetBlockCache() : nullptr;
	if (!blocks)
		return false;
	loadReplaced.clear();
	AddReplaced(replaced, count);
	jit->SaveAndClearEmuHackOps();
	loadCodeHashes = blocks->HashCodeForLoad();
	loadAssumptions = JitStateBytes();
	return true;
}

// All blocks go if the jit's own state (VFPU prefixes, rounding) changed, as do those over an address
// replaced before or after the load.
void jit_load_end(bool good, const int *replaced, int count) {
	AddReplaced(replaced, count);
	std::sort(loadReplaced.begin(), loadReplaced.end());
	if (!good || JitStateBytes() != loadAssumptions
		|| !jit->GetBlockCache()->KeepUnchangedAfterLoad(loadCodeHashes, loadReplaced))
		jit->ClearCache();
}
