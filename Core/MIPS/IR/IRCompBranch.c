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

#include <retro_posix_source.h>

#include "Common/LogC.h"
#include "Core/HLE/HLEC.h"
#include "Core/MIPS/IR/IRFrontend.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/MIPS/MIPSAnalyst.h"
#include "Core/MIPS/MIPSCode.h"
#include "Core/MemMapC.h"

/* The exit that is taken when the branch isn't */
static int not_taken_exit(IRComparison comparison)
{
	switch (comparison)
	{
	case IRCOMP_Equal: return IROP_ExitToConstIfEq;
	case IRCOMP_NotEqual: return IROP_ExitToConstIfNeq;
	case IRCOMP_Greater: return IROP_ExitToConstIfGtZ;
	case IRCOMP_GreaterEqual: return IROP_ExitToConstIfGeZ;
	case IRCOMP_Less: return IROP_ExitToConstIfLtZ;
	default: return IROP_ExitToConstIfLeZ;
	}
}

#define MIPS_IS_BREAK(op) (((op) & 0xFC00003F) == 13)

static void BranchRSRTComp(u32 op, IRComparison cc, bool likely)
{
	int offset, rt, rs, lhs, rhs, dcAmount;
	u32 targetAddr;
	BranchInfo branchInfo;

	if (ir_js.inDelaySlot)
	{
		ERROR_LOG(LOG_JIT, "Branch in RSRTComp delay slot at %08x in block starting at %08x", ir_js.compilerPC, ir_js.blockStart);
		return;
	}
	offset = ((int)((u32)(s16)(op & 0xFFFF) << 2));
	rt = _RT;
	rs = _RS;
	targetAddr = ir_js.compilerPC + offset + 4;

	branchInfo = branch_info(ir_js.compilerPC, op, false, likely);
	branchInfo.delaySlotIsNice = mips_delay_slot_nice_reg(op, branchInfo.delaySlotOp, rt, rs);

	ir_js.downcountAmount += mips_op_cycles(branchInfo.delaySlotOp);

	/* Often, div/divu are followed by a likely "break" if the divisor was zero.
	 * Stalling is not really useful for us, so we optimize this out. */
	if (likely && offset == 4 && MIPS_IS_BREAK(branchInfo.delaySlotOp))
	{
		/* Okay, let's not actually branch at all.  We're done here. */
		ir_eat_instruction(branchInfo.delaySlotOp);
		/* Let's not double-count the downcount, though. */
		ir_js.downcountAmount--;
		return;
	}

	lhs = rs;
	rhs = rt;
	if (!branchInfo.delaySlotIsNice && !likely)
	{ /* if likely, we don't need this */
		if (rs != 0)
		{
			ir_emit(IROP_Mov, IRTEMP_LHS, rs, 0, 0);
			lhs = IRTEMP_LHS;
		}
		if (rt != 0)
		{
			ir_emit(IROP_Mov, IRTEMP_RHS, rt, 0, 0);
			rhs = IRTEMP_RHS;
		}
	}

	if (!likely && !branchInfo.delaySlotIsBranch)
		ir_compile_delay_slot();

	dcAmount = ir_js.downcountAmount;
	ir_emit(IROP_Downcount, 0, 0, 0, dcAmount);
	ir_js.downcountAmount = 0;

	ir_flush_prefix();
	ir_emit(not_taken_exit(cc), 0, lhs, rhs, branch_not_taken_target(&branchInfo));
	/* This makes the block "impure" :( */
	if (likely && !branchInfo.delaySlotIsBranch)
		ir_compile_delay_slot();
	if (branchInfo.delaySlotIsBranch)
	{
		/* We still link when the branch is taken (targetAddr case.)
		 * Remember, it's from the perspective of the delay slot, so +12. */
		if ((branchInfo.delaySlotInfo & OUT_RA) != 0)
			ir_emit_const(MIPS_REG_RA, ir_js.compilerPC + 12);
		if ((branchInfo.delaySlotInfo & OUT_RD) != 0)
			ir_emit_const(MIPS_GET_RD(branchInfo.delaySlotOp), ir_js.compilerPC + 12);
	}

	ir_flush_prefix();
	ir_emit(IROP_ExitToConst, 0, 0, 0, targetAddr);

	/* Account for the delay slot. */
	ir_js.compilerPC += 4;
	ir_js.compiling = false;
}

static void BranchRSZeroComp(u32 op, IRComparison cc, bool andLink, bool likely)
{
	int offset, rs, lhs, dcAmount;
	u32 targetAddr;
	BranchInfo branchInfo;

	if (ir_js.inDelaySlot)
	{
		ERROR_LOG(LOG_JIT, "Branch in RSZeroComp delay slot at %08x in block starting at %08x", ir_js.compilerPC, ir_js.blockStart);
		return;
	}
	offset = ((int)((u32)(s16)(op & 0xFFFF) << 2));
	rs = _RS;
	targetAddr = ir_js.compilerPC + offset + 4;

	branchInfo = branch_info(ir_js.compilerPC, op, andLink, likely);
	branchInfo.delaySlotIsNice = mips_delay_slot_nice_reg(op, branchInfo.delaySlotOp, rs, MIPS_REG_ZERO);

	ir_js.downcountAmount += mips_op_cycles(branchInfo.delaySlotOp);

	lhs = rs;
	if (!branchInfo.delaySlotIsNice)
	{ /* if likely, we don't need this */
		ir_emit(IROP_Mov, IRTEMP_LHS, rs, 0, 0);
		lhs = IRTEMP_LHS;
	}
	if (andLink)
		ir_emit_const(MIPS_REG_RA, ir_js.compilerPC + 8);

	if (!likely && !branchInfo.delaySlotIsBranch)
		ir_compile_delay_slot();

	dcAmount = ir_js.downcountAmount;
	ir_emit(IROP_Downcount, 0, 0, 0, dcAmount);
	ir_js.downcountAmount = 0;

	ir_flush_prefix();
	ir_emit(not_taken_exit(cc), 0, lhs, 0, branch_not_taken_target(&branchInfo));
	if (likely && !branchInfo.delaySlotIsBranch)
		ir_compile_delay_slot();
	if (branchInfo.delaySlotIsBranch)
	{
		/* We still link when the branch is taken (targetAddr case.)
		 * Remember, it's from the perspective of the delay slot, so +12. */
		if ((branchInfo.delaySlotInfo & OUT_RA) != 0)
			ir_emit_const(MIPS_REG_RA, ir_js.compilerPC + 12);
		if ((branchInfo.delaySlotInfo & OUT_RD) != 0)
			ir_emit_const(MIPS_GET_RD(branchInfo.delaySlotOp), ir_js.compilerPC + 12);
	}

	/* Taken */
	ir_flush_prefix();
	ir_emit(IROP_ExitToConst, 0, 0, 0, targetAddr);

	/* Account for the delay slot. */
	ir_js.compilerPC += 4;
	ir_js.compiling = false;
}

void ir_comp_RelBranch(void *jit, u32 op)
{
	/* The CC flags here should be opposite of the actual branch because they skip the branching action. */
	switch (op >> 26)
	{
	case 4: BranchRSRTComp(op, IRCOMP_NotEqual, false); break; /* beq */
	case 5: BranchRSRTComp(op, IRCOMP_Equal, false); break; /* bne */

	case 6: BranchRSZeroComp(op, IRCOMP_Greater, false, false); break; /* blez */
	case 7: BranchRSZeroComp(op, IRCOMP_LessEqual, false, false); break; /* bgtz */

	case 20: BranchRSRTComp(op, IRCOMP_NotEqual, true); break; /* beql */
	case 21: BranchRSRTComp(op, IRCOMP_Equal, true); break; /* bnel */

	case 22: BranchRSZeroComp(op, IRCOMP_Greater, false, true); break; /* blezl */
	case 23: BranchRSZeroComp(op, IRCOMP_LessEqual, false, true); break; /* bgtzl */

	default:
		break;
	}
}

void ir_comp_RelBranchRI(void *jit, u32 op)
{
	switch ((op >> 16) & 0x1F)
	{
	case 0: BranchRSZeroComp(op, IRCOMP_GreaterEqual, false, false); break; /* bltz: if ((s32)R(rs) <  0) DelayBranchTo(addr); else PC += 4 */
	case 1: BranchRSZeroComp(op, IRCOMP_Less, false, false); break; /* bgez: if ((s32)R(rs) >= 0) DelayBranchTo(addr); else PC += 4 */
	case 2: BranchRSZeroComp(op, IRCOMP_GreaterEqual, false, true); break; /* bltzl: if ((s32)R(rs) <  0) DelayBranchTo(addr); else PC += 8 */
	case 3: BranchRSZeroComp(op, IRCOMP_Less, false, true); break; /* bgezl: if ((s32)R(rs) >= 0) DelayBranchTo(addr); else PC += 8 */
	case 16: BranchRSZeroComp(op, IRCOMP_GreaterEqual, true, false); break; /* bltzal: R(MIPS_REG_RA) = PC + 8; if ((s32)R(rs) <  0) DelayBranchTo(addr); else PC += 4 */
	case 17: BranchRSZeroComp(op, IRCOMP_Less, true, false); break; /* bgezal: R(MIPS_REG_RA) = PC + 8; if ((s32)R(rs) >= 0) DelayBranchTo(addr); else PC += 4 */
	case 18: BranchRSZeroComp(op, IRCOMP_GreaterEqual, true, true); break; /* bltzall: R(MIPS_REG_RA) = PC + 8; if ((s32)R(rs) <  0) DelayBranchTo(addr); else SkipLikely() */
	case 19: BranchRSZeroComp(op, IRCOMP_Less, true, true); break; /* bgezall: R(MIPS_REG_RA) = PC + 8; if ((s32)R(rs) >= 0) DelayBranchTo(addr); else SkipLikely() */
	default:
		break;
	}
}

/* If likely is set, discard the branch slot if NOT taken. */
static void BranchFPFlag(u32 op, IRComparison cc, bool likely)
{
	int offset, dcAmount;
	u32 targetAddr;
	BranchInfo branchInfo;

	if (ir_js.inDelaySlot)
	{
		ERROR_LOG(LOG_JIT, "Branch in FPFlag delay slot at %08x in block starting at %08x", ir_js.compilerPC, ir_js.blockStart);
		return;
	}
	offset = ((int)((u32)(s16)(op & 0xFFFF) << 2));
	targetAddr = ir_js.compilerPC + offset + 4;

	branchInfo = branch_info(ir_js.compilerPC, op, false, likely);

	ir_emit(IROP_FpCondToReg, IRTEMP_LHS, 0, 0, 0);
	if (!likely && !branchInfo.delaySlotIsBranch)
		ir_compile_delay_slot();

	dcAmount = ir_js.downcountAmount;
	ir_emit(IROP_Downcount, 0, 0, 0, dcAmount);
	ir_js.downcountAmount = 0;

	ir_flush_prefix();
	/* Not taken */
	ir_emit(not_taken_exit(cc), 0, IRTEMP_LHS, 0, branch_not_taken_target(&branchInfo));
	/* Taken */
	if (likely && !branchInfo.delaySlotIsBranch)
		ir_compile_delay_slot();
	if (branchInfo.delaySlotIsBranch)
	{
		/* We still link when the branch is taken (targetAddr case.)
		 * Remember, it's from the perspective of the delay slot, so +12. */
		if ((branchInfo.delaySlotInfo & OUT_RA) != 0)
			ir_emit_const(MIPS_REG_RA, ir_js.compilerPC + 12);
		if ((branchInfo.delaySlotInfo & OUT_RD) != 0)
			ir_emit_const(MIPS_GET_RD(branchInfo.delaySlotOp), ir_js.compilerPC + 12);
	}

	ir_flush_prefix();
	ir_emit(IROP_ExitToConst, 0, 0, 0, targetAddr);

	/* Account for the delay slot. */
	ir_js.compilerPC += 4;
	ir_js.compiling = false;
}

void ir_comp_FPUBranch(void *jit, u32 op)
{
	switch ((op >> 16) & 0x1f)
	{
	case 0: BranchFPFlag(op, IRCOMP_NotEqual, false); break; /* bc1f */
	case 1: BranchFPFlag(op, IRCOMP_Equal, false); break; /* bc1t */
	case 2: BranchFPFlag(op, IRCOMP_NotEqual, true); break; /* bc1fl */
	case 3: BranchFPFlag(op, IRCOMP_Equal, true); break; /* bc1tl */
	default:
		break;
	}
}

/* If likely is set, discard the branch slot if NOT taken. */
static void BranchVFPUFlag(u32 op, IRComparison cc, bool likely)
{
	int offset, dcAmount, imm3;
	u32 targetAddr;
	BranchInfo branchInfo;

	if (ir_js.inDelaySlot)
	{
		ERROR_LOG(LOG_JIT, "Branch in VFPU delay slot at %08x in block starting at %08x", ir_js.compilerPC, ir_js.blockStart);
		return;
	}
	offset = ((int)((u32)(s16)(op & 0xFFFF) << 2));
	targetAddr = ir_js.compilerPC + offset + 4;

	branchInfo = branch_info(ir_js.compilerPC, op, false, likely);

	ir_js.downcountAmount += mips_op_cycles(branchInfo.delaySlotOp);
	ir_emit(IROP_VfpuCtrlToReg, IRTEMP_LHS, VFPU_CTRL_CC, 0, 0);

	/* Sometimes there's a VFPU branch in a delay slot (Disgaea 2: Dark Hero Days, Zettai Hero Project, La Pucelle)
	 * The behavior is undefined - the CPU may take the second branch even if the first one passes.
	 * However, it does consistently try each branch, which these games seem to expect. */
	if (!likely && !branchInfo.delaySlotIsBranch)
		ir_compile_delay_slot();

	dcAmount = ir_js.downcountAmount;
	ir_emit(IROP_Downcount, 0, 0, 0, dcAmount);
	ir_js.downcountAmount = 0;

	imm3 = (op >> 18) & 7;

	ir_emit(IROP_AndConst, IRTEMP_LHS, IRTEMP_LHS, 0, 1 << imm3);
	ir_flush_prefix();
	ir_emit(not_taken_exit(cc), 0, IRTEMP_LHS, 0, branch_not_taken_target(&branchInfo));

	if (likely && !branchInfo.delaySlotIsBranch)
		ir_compile_delay_slot();
	if (branchInfo.delaySlotIsBranch)
	{
		/* We still link when the branch is taken (targetAddr case.)
		 * Remember, it's from the perspective of the delay slot, so +12. */
		if ((branchInfo.delaySlotInfo & OUT_RA) != 0)
			ir_emit_const(MIPS_REG_RA, ir_js.compilerPC + 12);
		if ((branchInfo.delaySlotInfo & OUT_RD) != 0)
			ir_emit_const(MIPS_GET_RD(branchInfo.delaySlotOp), ir_js.compilerPC + 12);
	}

	/* Taken */
	ir_flush_prefix();
	ir_emit(IROP_ExitToConst, 0, 0, 0, targetAddr);

	/* Account for the delay slot. */
	ir_js.compilerPC += 4;
	ir_js.compiling = false;
}

void ir_comp_VBranch(void *jit, u32 op)
{
	switch ((op >> 16) & 3)
	{
	case 0: BranchVFPUFlag(op, IRCOMP_NotEqual, false); break; /* bvf */
	case 1: BranchVFPUFlag(op, IRCOMP_Equal, false); break; /* bvt */
	case 2: BranchVFPUFlag(op, IRCOMP_NotEqual, true); break; /* bvfl */
	case 3: BranchVFPUFlag(op, IRCOMP_Equal, true); break; /* bvtl */
	}
}

void ir_comp_Jump(void *jit, u32 op)
{
	u32 off, targetAddr;
	int dcAmount;

	if (ir_js.inDelaySlot)
	{
		ERROR_LOG(LOG_JIT, "Branch in Jump delay slot at %08x in block starting at %08x", ir_js.compilerPC, ir_js.blockStart);
		return;
	}

	off = (_IMM26 << 2);
	targetAddr = (ir_js.compilerPC & 0xF0000000) | off;

	/* Might be a stubbed address or something? */
	if (!IsValidAddress(targetAddr))
	{
		/* If preloading, flush - this block will likely be fixed later. */
		ERROR_LOG(LOG_JIT, "Jump to invalid address: %08x", targetAddr);
		/* TODO: Mark this block dirty or something?  May be indication it will be changed by imports.
		 * Continue so the block gets completed and crashes properly. */
	}

	switch (op >> 26)
	{
	case 2: /* j */
		ir_compile_delay_slot();
		break;

	case 3: /* jal */
		ir_emit_const(MIPS_REG_RA, ir_js.compilerPC + 8);
		ir_compile_delay_slot();
		break;

	default:
		break;
	}

	dcAmount = ir_js.downcountAmount;
	ir_emit(IROP_Downcount, 0, 0, 0, dcAmount);
	ir_js.downcountAmount = 0;

	ir_flush_prefix();
	ir_emit(IROP_ExitToConst, 0, 0, 0, targetAddr);

	/* Account for the delay slot. */
	ir_js.compilerPC += 4;
	ir_js.compiling = false;
}

void ir_comp_JumpReg(void *jit, u32 op)
{
	int rs, rd, destReg, dcAmount;
	bool andLink, delaySlotIsNice;
	u32 delaySlotOp;

	if (ir_js.inDelaySlot)
	{
		ERROR_LOG(LOG_JIT, "Branch in JumpReg delay slot at %08x in block starting at %08x", ir_js.compilerPC, ir_js.blockStart);
		return;
	}
	rs = _RS;
	rd = _RD;
	andLink = (op & 0x3f) == 9 && rd != MIPS_REG_ZERO;

	delaySlotOp = mips_instruction_at(ir_js.compilerPC + 4, false);
	ir_js.downcountAmount += mips_op_cycles(delaySlotOp);
	delaySlotIsNice = mips_delay_slot_nice_reg(op, delaySlotOp, rs, MIPS_REG_ZERO);
	if (andLink && rs == rd)
		delaySlotIsNice = false;

	if (mips_is_syscall(delaySlotOp))
	{
		ir_emit(IROP_SetPC, 0, rs, 0, 0);
		if (andLink)
			ir_emit_const(rd, ir_js.compilerPC + 8);
		ir_compile_delay_slot();
		/* Syscall (the delay slot) does FlushAll. */

		/* Account for the delay slot itself in total bytes. */
		ir_js.compilerPC += 4;
		return; /* Syscall (delay slot) wrote exit code. */
	}
	else if (delaySlotIsNice)
	{
		if (andLink)
			ir_emit_const(rd, ir_js.compilerPC + 8);
		ir_compile_delay_slot();
		destReg = rs; /* Safe because FlushAll doesn't change any regs */
		ir_flush_prefix();
	}
	else
	{
		/* Bad delay slot. */
		ir_emit(IROP_Mov, IRTEMP_LHS, rs, 0, 0);
		destReg = IRTEMP_LHS;
		if (andLink)
			ir_emit_const(rd, ir_js.compilerPC + 8);
		ir_compile_delay_slot();
		ir_flush_prefix();
	}

	switch (op & 0x3f)
	{
	case 8: /* jr */
		break;
	case 9: /* jalr */
		break;
	default:
		break;
	}

	dcAmount = ir_js.downcountAmount;
	ir_emit(IROP_Downcount, 0, 0, 0, dcAmount);
	ir_js.downcountAmount = 0;

	ir_emit(IROP_ExitToReg, 0, destReg, 0, 0);

	/* Account for the delay slot. */
	ir_js.compilerPC += 4;
	ir_js.compiling = false;
}

void ir_comp_Syscall(void *jit, u32 op)
{
	/* Note: If we're in a delay slot, this is off by one compared to the interpreter. */
	int dcAmount = ir_js.downcountAmount + (ir_js.inDelaySlot ? -1 : 0);
	const HLEFunction *func;

	ir_emit(IROP_Downcount, 0, 0, 0, dcAmount);
	ir_js.downcountAmount = 0;

	/* If not in a delay slot, we need to update PC.
	 * However we also need the PC for some diagnostics so let's just always do it.
	 * Not exactly a bottleneck. */
	if (!ir_js.inDelaySlot)
		ir_emit(IROP_SetPCConst, 0, 0, 0, ir_js.compilerPC + 4);

	ir_flush_prefix();

	ir_restore_rounding();
	func = GetSyscallFunctionData(op, ir_js.compilerPC);
	if (func)
		ir_emit(IROP_Syscall, 0, 0, 0, op);
	else
		ir_emit(IROP_SyscallUnresolved, 0, 0, 0, ir_js.compilerPC);
	ir_apply_rounding();
	ir_emit(IROP_ExitToPC, 0, 0, 0, 0);

	ir_js.compiling = false;
}

void ir_comp_Break(void *jit, u32 op)
{
	ir_emit(IROP_SetPCConst, 0, 0, 0, ir_js.compilerPC);
	ir_emit(IROP_Break, 0, 0, 0, 0);
	ir_js.compiling = false;
}
