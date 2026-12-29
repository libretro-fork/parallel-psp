// Copyright (c) 2023- PPSSPP Project.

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

#include <climits>
#include "Common/StringUtils.h"
#include "Core/Core.h"
#include "Core/MemMapC.h"
#include "Core/MIPS/MIPSTables.h"
#include "Core/MIPS/IR/IRInterpreter.h"
#include "Core/MIPS/IR/IRNativeCommon.h"

using namespace MIPSComp;

namespace MIPSComp {

// This is called from IR->JIT implementation to fall back to the IR interpreter for missing ops.
// Not fast.
uint32_t IRNativeBackend::DoIRInst(uint64_t value) {
	IRInst inst[2]{};
	memcpy(&inst[0], &value, sizeof(value));
	// Doesn't really matter what value it returns as PC.
	inst[1].op = IROP_ExitToPC;
	return IRInterpret(currentMIPS, &inst[0]);
}

int IRNativeBackend::ReportBadAddress(uint32_t addr, uint32_t alignment, uint32_t isWrite) {
	const auto toss = [&](int t) {
		Core_MemoryException(addr, alignment, currentMIPS->pc, t, NULL);
		return CORE_STATE() != CORE_RUNNING_CPU ? 1 : 0;
	};

	if (!IsValidRange(addr, alignment)) {
		int t = isWrite == 1 ? MEMORY_EXCEPTION_WRITE_WORD : MEMORY_EXCEPTION_READ_WORD;
		if (alignment > 4)
			t = isWrite ? MEMORY_EXCEPTION_WRITE_BLOCK : MEMORY_EXCEPTION_READ_BLOCK;
		return toss(t);
	} else if (alignment > 1 && (addr & (alignment - 1)) != 0) {
		return toss(MEMORY_EXCEPTION_ALIGNMENT);
	}
	return 0;
}

void IRNativeBackend::CompileIRInst(IRInst inst) {
	switch (inst.op) {
	case IROP_Nop:
		break;

	case IROP_SetConst:
	case IROP_SetConstF:
	case IROP_Downcount:
	case IROP_SetPC:
	case IROP_SetPCConst:
		CompIR_Basic(inst);
		break;

	case IROP_Add:
	case IROP_Sub:
	case IROP_AddConst:
	case IROP_SubConst:
	case IROP_Neg:
		CompIR_Arith(inst);
		break;

	case IROP_And:
	case IROP_Or:
	case IROP_Xor:
	case IROP_AndConst:
	case IROP_OrConst:
	case IROP_XorConst:
	case IROP_Not:
		CompIR_Logic(inst);
		break;

	case IROP_Mov:
	case IROP_Ext8to32:
	case IROP_Ext16to32:
		CompIR_Assign(inst);
		break;

	case IROP_ReverseBits:
	case IROP_BSwap16:
	case IROP_BSwap32:
	case IROP_Clz:
		CompIR_Bits(inst);
		break;

	case IROP_Shl:
	case IROP_Shr:
	case IROP_Sar:
	case IROP_Ror:
	case IROP_ShlImm:
	case IROP_ShrImm:
	case IROP_SarImm:
	case IROP_RorImm:
		CompIR_Shift(inst);
		break;

	case IROP_Slt:
	case IROP_SltConst:
	case IROP_SltU:
	case IROP_SltUConst:
		CompIR_Compare(inst);
		break;

	case IROP_MovZ:
	case IROP_MovNZ:
	case IROP_Max:
	case IROP_Min:
		CompIR_CondAssign(inst);
		break;

	case IROP_MtLo:
	case IROP_MtHi:
	case IROP_MfLo:
	case IROP_MfHi:
		CompIR_HiLo(inst);
		break;

	case IROP_Mult:
	case IROP_MultU:
	case IROP_Madd:
	case IROP_MaddU:
	case IROP_Msub:
	case IROP_MsubU:
		CompIR_Mult(inst);
		break;

	case IROP_Div:
	case IROP_DivU:
		CompIR_Div(inst);
		break;

	case IROP_Load8:
	case IROP_Load8Ext:
	case IROP_Load16:
	case IROP_Load16Ext:
	case IROP_Load32:
	case IROP_Load32Linked:
		CompIR_Load(inst);
		break;

	case IROP_Load32Left:
	case IROP_Load32Right:
		CompIR_LoadShift(inst);
		break;

	case IROP_LoadFloat:
		CompIR_FLoad(inst);
		break;

	case IROP_LoadVec4:
		CompIR_VecLoad(inst);
		break;

	case IROP_Store8:
	case IROP_Store16:
	case IROP_Store32:
		CompIR_Store(inst);
		break;

	case IROP_Store32Conditional:
		CompIR_CondStore(inst);
		break;

	case IROP_Store32Left:
	case IROP_Store32Right:
		CompIR_StoreShift(inst);
		break;

	case IROP_StoreFloat:
		CompIR_FStore(inst);
		break;

	case IROP_StoreVec4:
		CompIR_VecStore(inst);
		break;

	case IROP_FAdd:
	case IROP_FSub:
	case IROP_FMul:
	case IROP_FDiv:
	case IROP_FSqrt:
	case IROP_FNeg:
		CompIR_FArith(inst);
		break;

	case IROP_FMin:
	case IROP_FMax:
		CompIR_FCondAssign(inst);
		break;

	case IROP_FMov:
	case IROP_FAbs:
	case IROP_FSign:
		CompIR_FAssign(inst);
		break;

	case IROP_FRound:
	case IROP_FTrunc:
	case IROP_FCeil:
	case IROP_FFloor:
		CompIR_FRound(inst);
		break;

	case IROP_FCvtWS:
	case IROP_FCvtSW:
	case IROP_FCvtScaledWS:
	case IROP_FCvtScaledSW:
		CompIR_FCvt(inst);
		break;

	case IROP_FSat0_1:
	case IROP_FSatMinus1_1:
		CompIR_FSat(inst);
		break;

	case IROP_FCmp:
	case IROP_FCmovVfpuCC:
	case IROP_FCmpVfpuBit:
	case IROP_FCmpVfpuAggregate:
		CompIR_FCompare(inst);
		break;

	case IROP_RestoreRoundingMode:
	case IROP_ApplyRoundingMode:
	case IROP_UpdateRoundingMode:
		CompIR_RoundingMode(inst);
		break;

	case IROP_SetCtrlVFPU:
	case IROP_SetCtrlVFPUReg:
	case IROP_SetCtrlVFPUFReg:
	case IROP_FpCondFromReg:
	case IROP_FpCondToReg:
	case IROP_FpCtrlFromReg:
	case IROP_FpCtrlToReg:
	case IROP_VfpuCtrlToReg:
	case IROP_FMovFromGPR:
	case IROP_FMovToGPR:
		CompIR_Transfer(inst);
		break;

	case IROP_Vec4Init:
	case IROP_Vec4Shuffle:
	case IROP_Vec4Blend:
	case IROP_Vec4Mov:
		CompIR_VecAssign(inst);
		break;

	case IROP_Vec4Add:
	case IROP_Vec4Sub:
	case IROP_Vec4Mul:
	case IROP_Vec4Div:
	case IROP_Vec4Scale:
	case IROP_Vec4Neg:
	case IROP_Vec4Abs:
		CompIR_VecArith(inst);
		break;

	case IROP_Vec4Dot:
		CompIR_VecHoriz(inst);
		break;

	case IROP_Vec2Unpack16To31:
	case IROP_Vec2Unpack16To32:
	case IROP_Vec4Unpack8To32:
	case IROP_Vec4DuplicateUpperBitsAndShift1:
	case IROP_Vec4Pack31To8:
	case IROP_Vec4Pack32To8:
	case IROP_Vec2Pack31To16:
	case IROP_Vec2Pack32To16:
		CompIR_VecPack(inst);
		break;

	case IROP_FSin:
	case IROP_FCos:
	case IROP_FRSqrt:
	case IROP_FRecip:
	case IROP_FAsin:
	case IROP_FVSqrt:
	case IROP_FExp2:
	case IROP_FLog2:
	case IROP_FHalfToFloat:
	case IROP_FSinCos:
		CompIR_FSpecial(inst);
		break;

	case IROP_Interpret:
		CompIR_Interpret(inst);
		break;

	case IROP_Syscall:
	case IROP_SyscallUnresolved:
	case IROP_CallReplacement:
	case IROP_Break:
		CompIR_System(inst);
		break;

	case IROP_ValidateAddress8:
	case IROP_ValidateAddress16:
	case IROP_ValidateAddress32:
	case IROP_ValidateAddress128:
		CompIR_ValidateAddress(inst);
		break;

	case IROP_ExitToConst:
	case IROP_ExitToReg:
	case IROP_ExitToPC:
		CompIR_Exit(inst);
		break;

	case IROP_ExitToConstIfEq:
	case IROP_ExitToConstIfNeq:
	case IROP_ExitToConstIfGtZ:
	case IROP_ExitToConstIfGeZ:
	case IROP_ExitToConstIfLtZ:
	case IROP_ExitToConstIfLeZ:
		CompIR_ExitIf(inst);
		break;

	default:
		CompIR_Generic(inst);
		break;
	}
}

void IRNativeJit::Init(IRNativeBackend &backend) {
	backend_ = &backend;

	ir_native_t native;
	native.self = this;
	native.compile = [](void *self, int block) {
		return ((IRNativeJit *)self)->backend_->CompileBlock(block);
	};
	native.finalize = [](void *self, int block) {
		((IRNativeJit *)self)->backend_->FinalizeBlock(block, ((IRNativeJit *)self)->jo);
	};
	native.invalidate = [](void *self, int block) {
		((IRNativeJit *)self)->backend_->InvalidateBlock(block);
	};
	native.clear = [](void *self) {
		((IRNativeJit *)self)->backend_->ClearAllBlocks();
	};
	ir_jit_init(&native);
	backend_->GenerateFixedCode(currentMIPS);

	// Wanted this to be a reference, but vtbls get in the way.  Shouldn't change.
	hooks_ = backend.GetNativeHooks();
}

bool IRNativeJit::DescribeCodePtr(const u8 *ptr, std::string &name) {
	if (ptr != nullptr && backend_->DescribeCodePtr(ptr, name))
		return true;

	int offset = backend_->OffsetFromCodePtr(ptr);
	if (offset == -1)
		return false;

	int block_num = -1;
	int block_offset = INT_MAX;
	for (int i = 0; i < ir_blocks_count(); ++i) {
		int b_start = ir_block_get(i)->nativeOffset;
		if (b_start > offset)
			continue;

		int b_end = backend_->GetNativeBlock(i)->checkedOffset;
		int b_offset = offset - b_start;
		if (b_end > b_start && b_end >= offset) {
			// For sure within the block.
			block_num = i;
			block_offset = b_offset;
			break;
		}

		if (b_offset < block_offset) {
			// Possibly within the block, unless in some other block...
			block_num = i;
			block_offset = b_offset;
		}
	}

	// Used by profiling tools that don't like spaces.
	if (block_num == -1) {
		name = "unknownOrDeletedBlock";
		return true;
	}

	const IRBlock *block = ir_block_get(block_num);
	name = StringFromFormat("block%d_%08x_0x%x", block_num, block->origAddr, block_offset);
	return true;
}

bool IRNativeJit::CodeInRange(const u8 *ptr) const {
	return backend_->CodeInRange(ptr);
}

bool IRNativeJit::IsAtDispatchFetch(const u8 *ptr) const {
	return ptr == backend_->GetNativeHooks().dispatchFetch;
}

const u8 *IRNativeJit::GetCrashHandler() const {
	return backend_->GetNativeHooks().crashHandler;
}

void IRNativeJit::UpdateFCR31() {
	backend_->UpdateFCR31(currentMIPS);
}

bool IRNativeBackend::CodeInRange(const u8 *ptr) const {
	return CodeBlock().IsInSpace(ptr);
}

bool IRNativeBackend::DescribeCodePtr(const u8 *ptr, std::string &name) const {
	if (!CodeBlock().IsInSpace(ptr))
		return false;

	// Used in disassembly viewer.
	if (ptr == (const uint8_t *)hooks_.enterDispatcher) {
		name = "enterDispatcher";
	} else if (ptr == hooks_.dispatcher) {
		name = "dispatcher";
	} else if (ptr == hooks_.dispatchFetch) {
		name = "dispatchFetch";
	} else if (ptr == hooks_.crashHandler) {
		name = "crashHandler";
	} else {
		return false;
	}
	return true;
}

int IRNativeBackend::OffsetFromCodePtr(const u8 *ptr) {
	auto &codeBlock = CodeBlock();
	if (!codeBlock.IsInSpace(ptr))
		return -1;
	return (int)codeBlock.GetOffset(ptr);
}

void IRNativeBackend::FinalizeBlock(int block_num, const JitOptions &jo) {
	if (jo.enableBlocklink) {
		uint32_t pc = ir_block_get(block_num)->origAddr;

		// First, link other blocks to this one now that it's finalized.
		auto incoming = linksTo_.equal_range(pc);
		for (auto it = incoming.first; it != incoming.second; ++it) {
			auto &exits = nativeBlocks_[it->second].exits;
			for (auto &blockExit : exits) {
				if (blockExit.dest == pc)
					OverwriteExit(blockExit.offset, blockExit.len, block_num);
			}
		}

		// And also any blocks from this one, in case we're finalizing it later.
		auto &outgoing = nativeBlocks_[block_num].exits;
		for (auto &blockExit : outgoing) {
			int dstBlockNum = ir_block_at(blockExit.dest);
			const IRNativeBlock *nativeBlock = GetNativeBlock(dstBlockNum);
			if (nativeBlock)
				OverwriteExit(blockExit.offset, blockExit.len, dstBlockNum);
		}
	}
}

const IRNativeBlock *IRNativeBackend::GetNativeBlock(int block_num) const {
	if (block_num < 0 || block_num >= (int)nativeBlocks_.size())
		return nullptr;
	return &nativeBlocks_[block_num];
}

void IRNativeBackend::SetBlockCheckedOffset(int block_num, int offset) {
	if (block_num >= (int)nativeBlocks_.size())
		nativeBlocks_.resize(block_num + 1);

	nativeBlocks_[block_num].checkedOffset = offset;
}

void IRNativeBackend::AddLinkableExit(int block_num, uint32_t pc, int exitStartOffset, int exitLen) {
	linksTo_.emplace(pc, block_num);

	if (block_num >= (int)nativeBlocks_.size())
		nativeBlocks_.resize(block_num + 1);
	IRNativeBlockExit blockExit;
	blockExit.offset = exitStartOffset;
	blockExit.len = exitLen;
	blockExit.dest = pc;
	nativeBlocks_[block_num].exits.push_back(blockExit);
}

void IRNativeBackend::EraseAllLinks(int block_num) {
	if (block_num == -1) {
		linksTo_.clear();
		nativeBlocks_.clear();
	} else {
		if (block_num >= (int)nativeBlocks_.size())
			return;
		for (const auto &blockExit : nativeBlocks_[block_num].exits) {
			auto links = linksTo_.equal_range(blockExit.dest);
			for (auto it = links.first; it != links.second; ) {
				if (it->second == block_num)
					it = linksTo_.erase(it);
				else
					++it;
			}
		}
		nativeBlocks_[block_num].exits.clear();
	}
}

} // namespace MIPSComp
