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
#include <unordered_map>
#include <unordered_set>

#include "Common/Data/Hash/CityHash64.h"
#include "Common/File/FileUtil.h"
#include "Common/Log.h"
#include "Common/StringUtils.h"
#include "Core/Config.h"
#include "Core/MemMap.h"
#include "Core/System.h"
#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/MIPSVFPUUtils.h"
#include "Core/MIPS/MIPSTables.h"
#include "Core/MIPS/MIPSAnalyst.h"
#include "Core/MIPS/MIPSCodeUtils.h"
#include "Core/HLE/ReplaceTables.h"

using namespace MIPSCodeUtils;

// The CPU thread's.
static std::vector<MIPSAnalyst::AnalyzedFunction> functions;

#define MIPSTABLE_IMM_MASK 0xFC000000

namespace MIPSAnalyst {
	// Only can ever output a single reg.
	MIPSGPReg GetOutGPReg(MIPSOpcode op) {
		MIPSInfo opinfo = MIPSGetInfo(op);
		if (opinfo & OUT_RT) {
			return MIPS_GET_RT(op);
		}
		if (opinfo & OUT_RD) {
			return MIPS_GET_RD(op);
		}
		if (opinfo & OUT_RA) {
			return MIPS_REG_RA;
		}
		return MIPS_REG_INVALID;
	}

	bool ReadsFromGPReg(MIPSOpcode op, MIPSGPReg reg) {
		MIPSInfo info = MIPSGetInfo(op);
		if ((info & IN_RS) != 0 && MIPS_GET_RS(op) == reg) {
			return true;
		}
		if ((info & IN_RT) != 0 && MIPS_GET_RT(op) == reg) {
			return true;
		}
		return false;
	}

	bool IsDelaySlotNiceReg(MIPSOpcode branchOp, MIPSOpcode op, MIPSGPReg reg1, MIPSGPReg reg2) {
		MIPSInfo branchInfo = MIPSGetInfo(branchOp);
		MIPSInfo info = MIPSGetInfo(op);
		if (info & IS_CONDBRANCH) {
			return false;
		}
		// $0 is never an out reg, it's always 0.
		if (reg1 != MIPS_REG_ZERO && GetOutGPReg(op) == reg1) {
			return false;
		}
		if (reg2 != MIPS_REG_ZERO && GetOutGPReg(op) == reg2) {
			return false;
		}
		// If the branch is an "and link" branch, check the delay slot for RA.
		if ((branchInfo & OUT_RA) != 0) {
			return GetOutGPReg(op) != MIPS_REG_RA && !ReadsFromGPReg(op, MIPS_REG_RA);
		}
		return true;
	}

	bool IsDelaySlotNiceVFPU(MIPSOpcode branchOp, MIPSOpcode op) {
		MIPSInfo info = MIPSGetInfo(op);
		if (info & IS_CONDBRANCH) {
			return false;
		}
		return (info & OUT_VFPU_CC) == 0;
	}

	bool IsDelaySlotNiceFPU(MIPSOpcode branchOp, MIPSOpcode op) {
		MIPSInfo info = MIPSGetInfo(op);
		if (info & IS_CONDBRANCH) {
			return false;
		}
		return (info & OUT_FPUFLAG) == 0;
	}

	bool IsSyscall(MIPSOpcode op) {
		// Syscalls look like this: 0000 00-- ---- ---- ---- --00 1100
		return (op >> 26) == 0 && (op & 0x3f) == 12;
	}




	void Reset() {
		functions.clear();
	}

	enum RegisterUsage {
		USAGE_CLOBBERED,
		USAGE_INPUT,
		USAGE_UNKNOWN,
	};

	static RegisterUsage DetermineInOutUsage(u64 inFlag, u64 outFlag, u32 addr, int instrs) {
		const u32 start = addr;
		u32 end = addr + instrs * sizeof(u32);
		bool canClobber = true;
		while (addr < end) {
			const MIPSOpcode op = Memory::Read_Instruction(addr, true);
			const MIPSInfo info = MIPSGetInfo(op);

			// Yes, used.
			if (info & inFlag)
				return USAGE_INPUT;

			// Clobbered, so not used.
			if (info & outFlag)
				return canClobber ? USAGE_CLOBBERED : USAGE_UNKNOWN;

			// Bail early if we hit a branch (could follow each path for continuing?)
			if ((info & IS_CONDBRANCH) || (info & IS_JUMP)) {
				// Still need to check the delay slot (so end after it.)
				// We'll assume likely are taken.
				end = addr + 8;
				// The reason for the start != addr check is that we compile delay slots before branches.
				// That means if we're starting at the branch, it's not safe to allow the delay slot
				// to clobber, since it might have already been compiled.
				// As for LIKELY, we don't know if it'll run the branch or not.
				canClobber = (info & LIKELY) == 0 && start != addr;
			}
			addr += 4;
		}
		return USAGE_UNKNOWN;
	}

	static RegisterUsage DetermineRegisterUsage(MIPSGPReg reg, u32 addr, int instrs) {
		switch (reg) {
		case MIPS_REG_HI:
			return DetermineInOutUsage(IN_HI, OUT_HI, addr, instrs);
		case MIPS_REG_LO:
			return DetermineInOutUsage(IN_LO, OUT_LO, addr, instrs);
		case MIPS_REG_FPCOND:
			return DetermineInOutUsage(IN_FPUFLAG, OUT_FPUFLAG, addr, instrs);
		case MIPS_REG_VFPUCC:
			return DetermineInOutUsage(IN_VFPU_CC, OUT_VFPU_CC, addr, instrs);
		default:
			break;
		}

		if (reg >= 32) {
			return USAGE_UNKNOWN;
		}

		const u32 start = addr;
		u32 end = addr + instrs * sizeof(u32);
		bool canClobber = true;
		while (addr < end) {
			const MIPSOpcode op = Memory::Read_Instruction(addr, true);
			const MIPSInfo info = MIPSGetInfo(op);

			// Yes, used.
			if ((info & IN_RS) && (MIPS_GET_RS(op) == reg))
				return USAGE_INPUT;
			if ((info & IN_RT) && (MIPS_GET_RT(op) == reg))
				return USAGE_INPUT;

			// Clobbered, so not used.
			bool clobbered = false;
			if ((info & OUT_RT) && (MIPS_GET_RT(op) == reg))
				clobbered = true;
			if ((info & OUT_RD) && (MIPS_GET_RD(op) == reg))
				clobbered = true;
			if ((info & OUT_RA) && (reg == MIPS_REG_RA))
				clobbered = true;
			if (clobbered) {
				if (!canClobber || (info & IS_CONDMOVE))
					return USAGE_UNKNOWN;
				return USAGE_CLOBBERED;
			}

			// Bail early if we hit a branch (could follow each path for continuing?)
			if ((info & IS_CONDBRANCH) || (info & IS_JUMP)) {
				// Still need to check the delay slot (so end after it.)
				// We'll assume likely are taken.
				end = addr + 8;
				// The reason for the start != addr check is that we compile delay slots before branches.
				// That means if we're starting at the branch, it's not safe to allow the delay slot
				// to clobber, since it might have already been compiled.
				// As for LIKELY, we don't know if it'll run the branch or not.
				canClobber = (info & LIKELY) == 0 && start != addr;
			}
			addr += 4;
		}
		return USAGE_UNKNOWN;
	}

	bool IsRegisterUsed(MIPSGPReg reg, u32 addr, int instrs) {
		return DetermineRegisterUsage(reg, addr, instrs) == USAGE_INPUT;
	}

	bool IsRegisterClobbered(MIPSGPReg reg, u32 addr, int instrs) {
		return DetermineRegisterUsage(reg, addr, instrs) == USAGE_CLOBBERED;
	}

	static void HashFunctions() {
		std::vector<u32> buffer;

		for (auto iter = functions.begin(), end = functions.end(); iter != end; iter++) {
			AnalyzedFunction &f = *iter;
			if (!Memory::IsValidRange(f.start, f.end - f.start + 4)) {
				continue;
			}

			// This is unfortunate.  In case of emuhacks or relocs, we have to make a copy.
			buffer.resize((f.end - f.start + 4) / 4);
			size_t pos = 0;
			for (u32 addr = f.start; addr <= f.end; addr += 4) {
				u32 validbits = 0xFFFFFFFF;
				MIPSOpcode instr = Memory::ReadUnchecked_Instruction(addr, true);
				if (MIPS_IS_EMUHACK(instr)) {
					f.hasHash = false;
					goto skip;
				}

				MIPSInfo flags = MIPSGetInfo(instr);
				if (flags & IN_IMM16)
					validbits &= ~0xFFFF;
				if (flags & IN_IMM26)
					validbits &= ~0x03FFFFFF;
				buffer[pos++] = instr & validbits;
			}

			f.hash = city_hash64(&buffer[0], buffer.size() * sizeof(u32));
			f.hasHash = true;
skip:
			;
		}
	}

	static u32 ScanAheadForJumpback(u32 fromAddr, u32 knownStart, u32 knownEnd) {
		static const u32 MAX_AHEAD_SCAN = 0x1000;
		// Maybe a bit high... just to make sure we don't get confused by recursive tail recursion.
		static const u32 MAX_FUNC_SIZE = 0x20000;

		if (fromAddr > knownEnd + MAX_FUNC_SIZE) {
			return INVALIDTARGET;
		}

		// Code might jump halfway up to before fromAddr, but after knownEnd.
		// In that area, there could be another jump up to the valid range.
		// So we track that for a second scan.
		u32 closestJumpbackAddr = INVALIDTARGET;
		u32 closestJumpbackTarget = fromAddr;

		// We assume the furthest jumpback is within the func.
		u32 furthestJumpbackAddr = INVALIDTARGET;

		const u32 scanEnd = fromAddr + Memory::ClampValidSizeAt(fromAddr, MAX_AHEAD_SCAN);
		for (u32 ahead = fromAddr; ahead < scanEnd; ahead += 4) {
			MIPSOpcode aheadOp = Memory::Read_Instruction(ahead, true);
			u32 target = GetBranchTargetNoRA(ahead, aheadOp);
			if (target == INVALIDTARGET && ((aheadOp & 0xFC000000) == 0x08000000)) {
				target = GetJumpTarget(ahead);
			}

			if (target != INVALIDTARGET) {
				// Only if it comes back up to known code within this func.
				if (target >= knownStart && target <= knownEnd) {
					furthestJumpbackAddr = ahead;
				}
				// But if it jumps above fromAddr, we should scan that area too...
				if (target < closestJumpbackTarget && target < fromAddr && target > knownEnd) {
					closestJumpbackAddr = ahead;
					closestJumpbackTarget = target;
				}
			}
			if (aheadOp == MIPS_MAKE_JR_RA()) {
				break;
			}
		}

		if (closestJumpbackAddr != INVALIDTARGET && furthestJumpbackAddr == INVALIDTARGET) {
			for (u32 behind = closestJumpbackTarget; behind < fromAddr; behind += 4) {
				MIPSOpcode behindOp = Memory::Read_Instruction(behind, true);
				u32 target = GetBranchTargetNoRA(behind, behindOp);
				if (target == INVALIDTARGET && ((behindOp & 0xFC000000) == 0x08000000)) {
					target = GetJumpTarget(behind);
				}

				if (target != INVALIDTARGET) {
					if (target >= knownStart && target <= knownEnd) {
						furthestJumpbackAddr = closestJumpbackAddr;
					}
				}
			}
		}

		return furthestJumpbackAddr;
	}

	// endAddr is exclusive.
	void ScanForFunctions(u32 startAddr, u32 endAddr) {


		std::vector<AnalyzedFunction> new_functions;

		AnalyzedFunction currentFunction = {startAddr};

		u32 furthestBranch = 0;
		bool looking = false;
		bool end = false;
		bool decreasedSp = false;

		u32 addr;
		for (addr = startAddr; addr < endAddr; addr += 4) {
			MIPSOpcode op = Memory::Read_Instruction(addr, true);
			u32 target = GetBranchTargetNoRA(addr, op);
			if (target != INVALIDTARGET) {
				if (target > furthestBranch) {
					furthestBranch = target;
				}
			// j X
			} else if ((op & 0xFC000000) == 0x08000000) {
				u32 sureTarget = GetJumpTarget(addr);
				// Check for a tail call.  Might not even have a jr ra.
				if (sureTarget != INVALIDTARGET && sureTarget < currentFunction.start) {
					if (furthestBranch > addr) {
						looking = true;
						addr += 4;
					} else {
						end = true;
					}
				} else if (sureTarget != INVALIDTARGET && sureTarget > addr && sureTarget > furthestBranch) {
					static const u32 MAX_JUMP_FORWARD = 128;
					// If it's a nearby forward jump, and not a stackless leaf, assume not a tail call.
					if (sureTarget <= addr + MAX_JUMP_FORWARD && decreasedSp) {
						// But let's check the delay slot.
						MIPSOpcode op = Memory::Read_Instruction(addr + 4, true);
						// addiu sp, sp, +X
						if ((op & 0xFFFF8000) != 0x27BD0000) {
							furthestBranch = sureTarget;
							continue;
						}
					}

					// A jump later.  Probably tail, but let's check if it jumps back.
					// We use + 8 here in case it jumps right back to the delay slot.  We'll consider that inside the func.
					u32 knownEnd = furthestBranch == 0 ? addr + 8 : furthestBranch;
					u32 jumpback = ScanAheadForJumpback(sureTarget, currentFunction.start, knownEnd);
					if (jumpback != INVALIDTARGET && jumpback > addr && jumpback > knownEnd) {
						furthestBranch = jumpback;
					} else {
						if (furthestBranch > addr) {
							looking = true;
							addr += 4;
						} else {
							end = true;
						}
					}
				}
			}
			if (op == MIPS_MAKE_JR_RA()) {
				// If a branch goes to the jr ra, it's still ending here.
				if (furthestBranch > addr) {
					looking = true;
					addr += 4;
				} else {
					end = true;
				}
			}
			// addiu sp, sp, -X
			if ((op & 0xFFFF8000) == 0x27BD8000) {
				decreasedSp = true;
			}
			// addiu sp, sp, +X
			if ((op & 0xFFFF8000) == 0x27BD0000) {
				decreasedSp = false;
			}
			if (op == MIPS_MAKE_NOP() && currentFunction.start == addr) {
				// Skip nop padding at the beginning of functions (alignment?)
				currentFunction.start += 4;
			}

			if (looking) {
				if (addr >= furthestBranch) {
					u32 sureTarget = GetSureBranchTarget(addr);
					// Regular j only, jals are to new funcs.
					if (sureTarget == INVALIDTARGET && ((op & 0xFC000000) == 0x08000000)) {
						sureTarget = GetJumpTarget(addr);
					}

					if (sureTarget != INVALIDTARGET && sureTarget < addr) {
						end = true;
					} else if (sureTarget != INVALIDTARGET) {
						// Okay, we have a downward jump.  Might be an else or a tail call...
						// If there's a jump back upward in spitting distance of it, it's an else.
						u32 knownEnd = furthestBranch == 0 ? addr : furthestBranch;
						u32 jumpback = ScanAheadForJumpback(sureTarget, currentFunction.start, knownEnd);
						if (jumpback != INVALIDTARGET && jumpback > addr && jumpback > knownEnd) {
							furthestBranch = jumpback;
						}
					}
				}
			}

			if (end) {
				currentFunction.end = addr + 4;

				new_functions.push_back(currentFunction);

				furthestBranch = 0;
				addr += 4;
				looking = false;
				end = false;
				decreasedSp = false;
				currentFunction.start = addr + 4;
			}
		}

		if (addr < endAddr) {
			currentFunction.end = addr + 4;
			new_functions.push_back(currentFunction);
		}

		for (auto iter = new_functions.begin(); iter != new_functions.end(); iter++) {
			iter->size = iter->end - iter->start + 4;
		}

		// Concatenate the new functions to the end of the old ones.
		functions.insert(functions.end(), new_functions.begin(), new_functions.end());
	}

	// endAddr is exclusive.
	void ForgetFunctions(u32 startAddr, u32 endAddr) {


		// Most of the time, functions from the same module will be contiguous in the vector, in address order.
		std::vector<AnalyzedFunction>::iterator prevMatch = functions.end();
		for (auto iter = functions.begin(); iter != functions.end(); ++iter) {
			const bool hadPrevMatch = prevMatch != functions.end();
			const bool match = iter->start >= startAddr && iter->start < endAddr;

			if (!hadPrevMatch && match) {
				// Entering a range.
				prevMatch = iter;
			} else if (hadPrevMatch && !match) {
				// Left a range.
				iter = functions.erase(prevMatch, iter);
				prevMatch = functions.end();
			}
		}
		if (prevMatch != functions.end()) {
			// Cool, this is the fastest way.
			functions.erase(prevMatch, functions.end());
		}

		RestoreReplacedInstructions(startAddr, endAddr);
	}
}

void mips_functions_reset() {
	MIPSAnalyst::Reset();
}

void mips_functions_scan(u32 from, u32 to) {
	MIPSAnalyst::ScanForFunctions(from, to);
}

void mips_functions_forget(u32 from, u32 to) {
	MIPSAnalyst::ForgetFunctions(from, to);
}

void mips_functions_replace() {
	MIPSAnalyst::HashFunctions();
	if (!g_Config.bFuncReplacements)
		return;
	for (const auto &f : functions)
		WriteReplaceInstructions(f.start, f.hash, f.size);
}
