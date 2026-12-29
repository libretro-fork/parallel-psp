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

#include "Common/CPUDetect.h"
#include "Core/MemMapC.h"
#include "Core/MIPS/LoongArch64/LoongArch64Jit.h"
#include "Core/MIPS/LoongArch64/LoongArch64RegCache.h"

// This file contains compilation for integer / arithmetic / logic related instructions.
//

#define DISABLE { CompIR_Generic(inst); return; }
#define INVALIDOP { CompIR_Generic(inst); return; }

namespace MIPSComp {

using namespace LoongArch64Gen;
using namespace LoongArch64JitConstants;

void LoongArch64JitBackend::CompIR_Arith(IRInst inst) {
	bool allowPtrMath = true;
#ifdef MASKED_PSP_MEMORY
	// Since we modify it, we can't safely.
	allowPtrMath = false;
#endif

	// LoongArch64 only adds signed immediates, so rewrite a small enough subtract to an add.
	// We use -2047 and 2048 here because the range swaps.
	if (inst.op == IROP_SubConst && (int32_t)inst.constant >= -2047 && (int32_t)inst.constant <= 2048) {
		inst.op = IROP_AddConst;
		inst.constant = (uint32_t)-(int32_t)inst.constant;
	}

	switch (inst.op) {
	case IROP_Add:
		regs_.Map(inst);
		ADD_W(regs_.R(inst.dest), regs_.R(inst.src1), regs_.R(inst.src2));
		regs_.MarkGPRDirty(inst.dest, true);
		break;

	case IROP_Sub:
		regs_.Map(inst);
		SUB_W(regs_.R(inst.dest), regs_.R(inst.src1), regs_.R(inst.src2));
		regs_.MarkGPRDirty(inst.dest, true);
		break;

	case IROP_AddConst:
		if ((int32_t)inst.constant >= -2048 && (int32_t)inst.constant <= 2047) {
			// Typical of stack pointer updates.
			if (regs_.IsGPRMappedAsPointer(inst.dest) && inst.dest == inst.src1 && allowPtrMath) {
				regs_.MarkGPRAsPointerDirty(inst.dest);
				ADDI_D(regs_.RPtr(inst.dest), regs_.RPtr(inst.dest), inst.constant);
			} else {
				regs_.Map(inst);
				ADDI_W(regs_.R(inst.dest), regs_.R(inst.src1), inst.constant);
				regs_.MarkGPRDirty(inst.dest, true);
			}
		} else {
			regs_.Map(inst);
			LI(SCRATCH1, (int32_t)inst.constant);
			ADD_W(regs_.R(inst.dest), regs_.R(inst.src1), SCRATCH1);
			regs_.MarkGPRDirty(inst.dest, true);
		}
		break;

	case IROP_SubConst:
		regs_.Map(inst);
		LI(SCRATCH1, (int32_t)inst.constant);
		SUB_W(regs_.R(inst.dest), regs_.R(inst.src1), SCRATCH1);
		regs_.MarkGPRDirty(inst.dest, true);
		break;

	case IROP_Neg:
		regs_.Map(inst);
		SUB_W(regs_.R(inst.dest), R_ZERO, regs_.R(inst.src1));
		regs_.MarkGPRDirty(inst.dest, true);
		break;

	default:
		INVALIDOP;
		break;
	}
}

void LoongArch64JitBackend::CompIR_Logic(IRInst inst) {
	bool resultNormalized = false;
	switch (inst.op) {
	case IROP_And:
		if (inst.src1 != inst.src2) {
			regs_.Map(inst);
			AND(regs_.R(inst.dest), regs_.R(inst.src1), regs_.R(inst.src2));
		} else if (inst.src1 != inst.dest) {
			regs_.Map(inst);
			MOVE(regs_.R(inst.dest), regs_.R(inst.src1));
			regs_.MarkGPRDirty(inst.dest, regs_.IsNormalized32(inst.src1));
		}
		break;

	case IROP_Or:
		if (inst.src1 != inst.src2) {
			// If both were normalized before, the result is normalized.
			resultNormalized = regs_.IsNormalized32(inst.src1) && regs_.IsNormalized32(inst.src2);
			regs_.Map(inst);
			OR(regs_.R(inst.dest), regs_.R(inst.src1), regs_.R(inst.src2));
			regs_.MarkGPRDirty(inst.dest, resultNormalized);
		} else if (inst.src1 != inst.dest) {
			regs_.Map(inst);
			MOVE(regs_.R(inst.dest), regs_.R(inst.src1));
			regs_.MarkGPRDirty(inst.dest, regs_.IsNormalized32(inst.src1));
		}
		break;

	case IROP_Xor:
		if (inst.src1 == inst.src2) {
			regs_.SetGPRImm(inst.dest, 0);
		} else {
			regs_.Map(inst);
			XOR(regs_.R(inst.dest), regs_.R(inst.src1), regs_.R(inst.src2));
		}
		break;

	case IROP_AndConst:
		resultNormalized = regs_.IsNormalized32(inst.src1);
		regs_.Map(inst);
        // LoongArch64's ANDI use unsigned 12-bit immediate
		if ((int32_t)inst.constant >= 0 && (int32_t)inst.constant < 4096) {
			ANDI(regs_.R(inst.dest), regs_.R(inst.src1), inst.constant);
		} else {
			LI(SCRATCH1, (int32_t)inst.constant);
			AND(regs_.R(inst.dest), regs_.R(inst.src1), SCRATCH1);
		}
		// If the sign bits aren't cleared, and it was normalized before - it still is.
		if ((inst.constant & 0x80000000) != 0 && resultNormalized)
			regs_.MarkGPRDirty(inst.dest, true);
		// Otherwise, if we cleared the sign bits, it's naturally normalized.
		else if ((inst.constant & 0x80000000) == 0)
			regs_.MarkGPRDirty(inst.dest, true);
		break;

	case IROP_OrConst:
		resultNormalized = regs_.IsNormalized32(inst.src1);
		regs_.Map(inst);
		if ((int32_t)inst.constant >= 0 && (int32_t)inst.constant < 4096) {
			ORI(regs_.R(inst.dest), regs_.R(inst.src1), inst.constant);
		} else {
			LI(SCRATCH1, (int32_t)inst.constant);
			OR(regs_.R(inst.dest), regs_.R(inst.src1), SCRATCH1);
		}
		// Since our constant is normalized, oring its bits in won't hurt normalization.
		regs_.MarkGPRDirty(inst.dest, resultNormalized);
		break;

	case IROP_XorConst:
		regs_.Map(inst);
		if ((int32_t)inst.constant >= 0 && (int32_t)inst.constant < 4096) {
			XORI(regs_.R(inst.dest), regs_.R(inst.src1), inst.constant);
		} else {
			LI(SCRATCH1, (int32_t)inst.constant);
			XOR(regs_.R(inst.dest), regs_.R(inst.src1), SCRATCH1);
		}
		break;

	case IROP_Not:
		regs_.Map(inst);
		ORN(regs_.R(inst.dest), R_ZERO, regs_.R(inst.src1));
		break;

	default:
		INVALIDOP;
		break;
	}
}

void LoongArch64JitBackend::CompIR_Assign(IRInst inst) {
	switch (inst.op) {
	case IROP_Mov:
		if (inst.dest != inst.src1) {
			regs_.Map(inst);
			MOVE(regs_.R(inst.dest), regs_.R(inst.src1));
			regs_.MarkGPRDirty(inst.dest, regs_.IsNormalized32(inst.src1));
		}
		break;

	case IROP_Ext8to32:
		regs_.Map(inst);
		EXT_W_B(regs_.R(inst.dest), regs_.R(inst.src1));
		regs_.MarkGPRDirty(inst.dest, true);
		break;

	case IROP_Ext16to32:
		regs_.Map(inst);
		EXT_W_H(regs_.R(inst.dest), regs_.R(inst.src1));
		regs_.MarkGPRDirty(inst.dest, true);
		break;

	default:
		INVALIDOP;
		break;
	}
}

void LoongArch64JitBackend::CompIR_Bits(IRInst inst) {
	switch (inst.op) {
	case IROP_ReverseBits:
        regs_.Map(inst);
		BITREV_W(regs_.R(inst.dest), regs_.R(inst.src1));
        regs_.MarkGPRDirty(inst.dest, true);
		break;

	case IROP_BSwap16:
        regs_.Map(inst);
		REVB_2H(regs_.R(inst.dest), regs_.R(inst.src1));
        regs_.MarkGPRDirty(inst.dest, true);
		break;

	case IROP_BSwap32:
        regs_.Map(inst);
		REVB_2W(regs_.R(inst.dest), regs_.R(inst.src1));
		// REVB.2W will also swap the upper 32-bit, so mark normalized32 as false.
		regs_.MarkGPRDirty(inst.dest, false);
		break;

	case IROP_Clz:
        regs_.Map(inst);
		CLZ_W(regs_.R(inst.dest), regs_.R(inst.src1));
		regs_.MarkGPRDirty(inst.dest, true);
		break;

	default:
		INVALIDOP;
		break;
	}
}

void LoongArch64JitBackend::CompIR_Shift(IRInst inst) {
	switch (inst.op) {
	case IROP_Shl:
		regs_.Map(inst);
		SLL_W(regs_.R(inst.dest), regs_.R(inst.src1), regs_.R(inst.src2));
		regs_.MarkGPRDirty(inst.dest, true);
		break;

	case IROP_Shr:
		regs_.Map(inst);
		SRL_W(regs_.R(inst.dest), regs_.R(inst.src1), regs_.R(inst.src2));
		regs_.MarkGPRDirty(inst.dest, true);
		break;

	case IROP_Sar:
		regs_.Map(inst);
		SRA_W(regs_.R(inst.dest), regs_.R(inst.src1), regs_.R(inst.src2));
		regs_.MarkGPRDirty(inst.dest, true);
		break;

	case IROP_Ror:
        regs_.Map(inst);
        ROTR_W(regs_.R(inst.dest), regs_.R(inst.src1), regs_.R(inst.src2));
        regs_.MarkGPRDirty(inst.dest, true);
		break;

	case IROP_ShlImm:
		// Shouldn't happen, but let's be safe of any passes that modify the ops.
		if (inst.src2 >= 32) {
			regs_.SetGPRImm(inst.dest, 0);
		} else if (inst.src2 == 0) {
			if (inst.dest != inst.src1) {
				regs_.Map(inst);
				MOVE(regs_.R(inst.dest), regs_.R(inst.src1));
				regs_.MarkGPRDirty(inst.dest, regs_.IsNormalized32(inst.src1));
			}
		} else {
			regs_.Map(inst);
			SLLI_W(regs_.R(inst.dest), regs_.R(inst.src1), inst.src2);
			regs_.MarkGPRDirty(inst.dest, true);
		}
		break;

	case IROP_ShrImm:
		// Shouldn't happen, but let's be safe of any passes that modify the ops.
		if (inst.src2 >= 32) {
			regs_.SetGPRImm(inst.dest, 0);
		} else if (inst.src2 == 0) {
			if (inst.dest != inst.src1) {
				regs_.Map(inst);
				MOVE(regs_.R(inst.dest), regs_.R(inst.src1));
				regs_.MarkGPRDirty(inst.dest, regs_.IsNormalized32(inst.src1));
			}
		} else {
			regs_.Map(inst);
			SRLI_W(regs_.R(inst.dest), regs_.R(inst.src1), inst.src2);
			regs_.MarkGPRDirty(inst.dest, true);
		}
		break;

	case IROP_SarImm:
		// Shouldn't happen, but let's be safe of any passes that modify the ops.
		if (inst.src2 >= 32) {
			regs_.Map(inst);
			SRAI_W(regs_.R(inst.dest), regs_.R(inst.src1), 31);
			regs_.MarkGPRDirty(inst.dest, true);
		} else if (inst.src2 == 0) {
			if (inst.dest != inst.src1) {
				regs_.Map(inst);
				MOVE(regs_.R(inst.dest), regs_.R(inst.src1));
				regs_.MarkGPRDirty(inst.dest, regs_.IsNormalized32(inst.src1));
			}
		} else {
			regs_.Map(inst);
			SRAI_W(regs_.R(inst.dest), regs_.R(inst.src1), inst.src2);
			regs_.MarkGPRDirty(inst.dest, true);
		}
		break;

	case IROP_RorImm:
		if (inst.src2 == 0) {
			if (inst.dest != inst.src1) {
				regs_.Map(inst);
				MOVE(regs_.R(inst.dest), regs_.R(inst.src1));
				regs_.MarkGPRDirty(inst.dest, regs_.IsNormalized32(inst.src1));
			}
		} else {
			regs_.Map(inst);
			ROTRI_W(regs_.R(inst.dest), regs_.R(inst.src1), inst.src2 & 31);
			regs_.MarkGPRDirty(inst.dest, true);
		}
		break;

	default:
		INVALIDOP;
		break;
	}
}

void LoongArch64JitBackend::CompIR_Compare(IRInst inst) {
	LoongArch64Reg lhs = INVALID_REG;
	LoongArch64Reg rhs = INVALID_REG;
	switch (inst.op) {
	case IROP_Slt:
		regs_.Map(inst);
		NormalizeSrc12(inst, &lhs, &rhs, SCRATCH1, SCRATCH2, true);

		SLT(regs_.R(inst.dest), lhs, rhs);
		regs_.MarkGPRDirty(inst.dest, true);
		break;

	case IROP_SltConst:
		if (inst.constant == 0) {
			// Basically, getting the sign bit.  Let's shift instead.
			regs_.Map(inst);
			SRLI_W(regs_.R(inst.dest), regs_.R(inst.src1), 31);
			regs_.MarkGPRDirty(inst.dest, true);
		} else {
			regs_.Map(inst);
			NormalizeSrc1(inst, &lhs, SCRATCH1, false);

			if ((int32_t)inst.constant >= -2048 && (int32_t)inst.constant <= 2047) {
				SLTI(regs_.R(inst.dest), lhs, (int32_t)inst.constant);
			} else {
				LI(SCRATCH2, (int32_t)inst.constant);
				SLT(regs_.R(inst.dest), lhs, SCRATCH2);
			}
			regs_.MarkGPRDirty(inst.dest, true);
		}
		break;

	case IROP_SltU:
		regs_.Map(inst);
		// It's still fine to sign extend, the biggest just get even bigger.
		NormalizeSrc12(inst, &lhs, &rhs, SCRATCH1, SCRATCH2, true);

		SLTU(regs_.R(inst.dest), lhs, rhs);
		regs_.MarkGPRDirty(inst.dest, true);
		break;

	case IROP_SltUConst:
		if (inst.constant == 0) {
			regs_.SetGPRImm(inst.dest, 0);
		} else {
			regs_.Map(inst);
			NormalizeSrc1(inst, &lhs, SCRATCH1, false);

			// We sign extend because we're comparing against something normalized.
			// It's also the most efficient to set.
			if ((int32_t)inst.constant >= -2048 && (int32_t)inst.constant <= 2047) {
				SLTUI(regs_.R(inst.dest), lhs, (int32_t)inst.constant);
			} else {
				LI(SCRATCH2, (int32_t)inst.constant);
				SLTU(regs_.R(inst.dest), lhs, SCRATCH2);
			}
			regs_.MarkGPRDirty(inst.dest, true);
		}
		break;

	default:
		INVALIDOP;
		break;
	}
}

void LoongArch64JitBackend::CompIR_CondAssign(IRInst inst) {
	LoongArch64Reg lhs = INVALID_REG;
	LoongArch64Reg rhs = INVALID_REG;
	FixupBranch fixup;
	switch (inst.op) {
	case IROP_MovZ:
	case IROP_MovNZ:
		if (inst.dest == inst.src2)
			return;

		// We could have a "zero" with wrong upper due to XOR, so we have to normalize.
		regs_.Map(inst);
		NormalizeSrc1(inst, &lhs, SCRATCH1, true);

		switch (inst.op) {
		case IROP_MovZ:
			fixup = BNEZ(lhs);
			break;
		case IROP_MovNZ:
			fixup = BEQZ(lhs);
			break;
		default:
			INVALIDOP;
			break;
		}

		MOVE(regs_.R(inst.dest), regs_.R(inst.src2));
		SetJumpTarget(fixup);
		break;

	case IROP_Max:
	case IROP_Min:
		if (inst.src1 != inst.src2) {
			regs_.Map(inst);
			// A signed 64-bit compare, so both need to be sign extended.
			NormalizeSrc12(inst, &lhs, &rhs, SCRATCH1, SCRATCH2, true);
			// Branch when lhs is the answer. dest may be either source, so each path moves once.
			FixupBranch useLhs = inst.op == IROP_Min ? BLT(lhs, rhs) : BLT(rhs, lhs);
			MOVE(regs_.R(inst.dest), rhs);
			FixupBranch done = B();
			SetJumpTarget(useLhs);
			MOVE(regs_.R(inst.dest), lhs);
			SetJumpTarget(done);
			// Both inputs were normalized, so the result is too.
			regs_.MarkGPRDirty(inst.dest, true);
		} else if (inst.dest != inst.src1) {
			regs_.Map(inst);
			MOVE(regs_.R(inst.dest), regs_.R(inst.src1));
			regs_.MarkGPRDirty(inst.dest, regs_.IsNormalized32(inst.src1));
		}
		break;

	default:
		INVALIDOP;
		break;
	}
}

void LoongArch64JitBackend::CompIR_HiLo(IRInst inst) {
	switch (inst.op) {
	case IROP_MtLo:
		regs_.MapWithExtra(inst, { { 'G', IRREG_LO, 2, MIPSMap::DIRTY } });
        // 32-63 bits of IRREG_LO + 0-31 bits of inst.src1
        BSTRINS_D(regs_.R(IRREG_LO), regs_.R(inst.src1), 31, 0);
		break;

	case IROP_MtHi:
		regs_.MapWithExtra(inst, { { 'G', IRREG_LO, 2, MIPSMap::DIRTY } });
        BSTRINS_D(regs_.R(IRREG_LO), regs_.R(inst.src1), 63, 32);
		break;

	case IROP_MfLo:
		regs_.MapWithExtra(inst, { { 'G', IRREG_LO, 2, MIPSMap::INIT } });
		// It won't be normalized, but that's fine...
		MOVE(regs_.R(inst.dest), regs_.R(IRREG_LO));
		break;

	case IROP_MfHi:
		regs_.MapWithExtra(inst, { { 'G', IRREG_LO, 2, MIPSMap::INIT } });
		SRAI_D(regs_.R(inst.dest), regs_.R(IRREG_LO), 32);
		regs_.MarkGPRDirty(inst.dest, true);
		break;

	default:
		INVALIDOP;
		break;
	}
}

void LoongArch64JitBackend::CompIR_Mult(IRInst inst) {
	auto putArgsIntoScratches = [&](LoongArch64Reg *lhs, LoongArch64Reg *rhs) {
		MOVE(SCRATCH1, regs_.R(inst.src1));
		MOVE(SCRATCH2, regs_.R(inst.src2));
		*lhs = SCRATCH1;
		*rhs = SCRATCH2;
	};

	LoongArch64Reg lhs = INVALID_REG;
	LoongArch64Reg rhs = INVALID_REG;
	switch (inst.op) {
	case IROP_Mult:
		// TODO: Maybe IR could simplify when HI is not needed or clobbered?
		regs_.MapWithExtra(inst, { { 'G', IRREG_LO, 2, MIPSMap::NOINIT } });
		NormalizeSrc12(inst, &lhs, &rhs, SCRATCH1, SCRATCH2, true);
		MUL_D(regs_.R(IRREG_LO), lhs, rhs);
		break;

	case IROP_MultU:
		// This is an "anti-norm32" case.  Let's just zero always.
		// TODO: If we could know that LO was only needed, we could use MULW.
		regs_.MapWithExtra(inst, { { 'G', IRREG_LO, 2, MIPSMap::NOINIT } });
		putArgsIntoScratches(&lhs, &rhs);
		MULW_D_WU(regs_.R(IRREG_LO), lhs, rhs);
		break;

	case IROP_Madd:
		regs_.MapWithExtra(inst, { { 'G', IRREG_LO, 2, MIPSMap::DIRTY } });
		NormalizeSrc12(inst, &lhs, &rhs, SCRATCH1, SCRATCH2, true);
		MUL_D(SCRATCH1, lhs, rhs);
		ADD_D(regs_.R(IRREG_LO), regs_.R(IRREG_LO), SCRATCH1);
		break;

	case IROP_MaddU:
		regs_.MapWithExtra(inst, { { 'G', IRREG_LO, 2, MIPSMap::DIRTY } });
		putArgsIntoScratches(&lhs, &rhs);
		MULW_D_WU(SCRATCH1, lhs, rhs);
		ADD_D(regs_.R(IRREG_LO), regs_.R(IRREG_LO), SCRATCH1);
		break;

	case IROP_Msub:
		regs_.MapWithExtra(inst, { { 'G', IRREG_LO, 2, MIPSMap::DIRTY } });
		NormalizeSrc12(inst, &lhs, &rhs, SCRATCH1, SCRATCH2, true);
		MUL_D(SCRATCH1, lhs, rhs);
		SUB_D(regs_.R(IRREG_LO), regs_.R(IRREG_LO), SCRATCH1);
		break;

	case IROP_MsubU:
		regs_.MapWithExtra(inst, { { 'G', IRREG_LO, 2, MIPSMap::DIRTY } });
		putArgsIntoScratches(&lhs, &rhs);
		MULW_D_WU(SCRATCH1, lhs, rhs);
		SUB_D(regs_.R(IRREG_LO), regs_.R(IRREG_LO), SCRATCH1);
		break;

	default:
		INVALIDOP;
		break;
	}
}

void LoongArch64JitBackend::CompIR_Div(IRInst inst) {
	LoongArch64Reg numReg, denomReg;
	switch (inst.op) {
	case IROP_Div:
		regs_.MapWithExtra(inst, { { 'G', IRREG_LO, 2, MIPSMap::NOINIT } });
		// We have to do this because of the divide by zero and overflow checks below.
		NormalizeSrc12(inst, &numReg, &denomReg, SCRATCH1, SCRATCH2, true);
		DIV_W(regs_.R(IRREG_LO), numReg, denomReg);
		MOD_W(R_RA, numReg, denomReg);
		// Now to combine them.  We'll do more with them below...
		BSTRINS_D(regs_.R(IRREG_LO), R_RA, 63, 32);

		// Now some tweaks for divide by zero and overflow.
		{
			// Start with divide by zero, the quotient and remainder are arbitrary numbers.
			FixupBranch skipNonZero = BNEZ(denomReg);
			// Clear the arbitrary number
			XOR(regs_.R(IRREG_LO), regs_.R(IRREG_LO), regs_.R(IRREG_LO));
			// Replace remainder to numReg
			BSTRINS_D(regs_.R(IRREG_LO), numReg, 63, 32);
			FixupBranch keepNegOne = BGE(numReg, R_ZERO);
			// Replace quotient with 1. The low half is zero, so setting the bit is enough.
			ORI(regs_.R(IRREG_LO), regs_.R(IRREG_LO), 1);
			FixupBranch skipNegOne = B();
			SetJumpTarget(keepNegOne);
			// Replace quotient with -1. Insert it - subtracting one would borrow into the
			// remainder sitting in the high half.
			LI(R_RA, -1);
			BSTRINS_D(regs_.R(IRREG_LO), R_RA, 31, 0);
			SetJumpTarget(skipNegOne);
			SetJumpTarget(skipNonZero);

			// For overflow (INT_MIN / -1), LoongArch gives INT_MIN with remainder zero, which is also
			// what the hardware does (cpu/cpu_alu/cpu_div). Nothing to fix up.
		}
		break;

	case IROP_DivU:
		regs_.MapWithExtra(inst, { { 'G', IRREG_LO, 2, MIPSMap::NOINIT } });
		// We have to do this because of the divide by zero check below.
		NormalizeSrc12(inst, &numReg, &denomReg, SCRATCH1, SCRATCH2, true);
		DIV_WU(regs_.R(IRREG_LO), numReg, denomReg);
		MOD_WU(R_RA, numReg, denomReg);

		// On divide by zero, special dealing with the 0xFFFF case.
		{
			FixupBranch skipNonZero = BNEZ(denomReg);
            // Move -1 to quotient.
            ADDI_D(regs_.R(IRREG_LO), R_ZERO, -1);
            // Move numReg to remainder (stores in RA currently).
            MOVE(R_RA, numReg);
			// Luckily, we don't need SCRATCH2/denomReg anymore.
			LI(SCRATCH2, 0xFFFF);
			FixupBranch keepNegOne = BLTU(SCRATCH2, numReg);
			MOVE(regs_.R(IRREG_LO), SCRATCH2);
			SetJumpTarget(keepNegOne);
			SetJumpTarget(skipNonZero);
		}

		// Now combine the remainder in.
		BSTRINS_D(regs_.R(IRREG_LO), R_RA, 63, 32);
		break;

	default:
		INVALIDOP;
		break;
	}
}

} // namespace MIPSComp
