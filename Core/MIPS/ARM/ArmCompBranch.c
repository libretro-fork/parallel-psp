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
#include "ppsspp_config.h"
#if PPSSPP_ARCH(ARM)

#include "Common/LogC.h"
#include "Core/Core.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/HLETables.h"
#include "Core/MIPS/ARM/ArmJit.h"
#include "Core/MIPS/ARM/ArmRegCache.h"
#include "Core/MIPS/MIPSAnalyst.h"
#include "Core/MemMapC.h"

#define _RS MIPS_GET_RS(op)
#define _RT MIPS_GET_RT(op)
#define _RD MIPS_GET_RD(op)
#define TARGET16 ((u32)(s16)(op & 0xFFFF) << 2)
#define TARGET26 ((op & 0x03FFFFFF) << 2)

static bool in_delay_slot(void)
{
	if (arm_js.inDelaySlot)
		ERROR_LOG(LOG_JIT, "Branch in delay slot at %08x in block starting at %08x", arm_js.compilerPC, arm_js.blockStart);
	return arm_js.inDelaySlot;
}

/* Of a branch that is known to be taken or not to be */
static void write_known_branch(bool taken, u32 target, const BranchInfo *info)
{
	if (info->andLink)
		gpr_set_imm(MIPS_REG_RA, arm_js.compilerPC + 8);
	if (taken || !info->likely)
		arm_compile_delay_slot(DELAYSLOT_FLUSH);
	else
		arm_flush_all();
	arm_write_exit(taken ? target : branch_not_taken_target(info), arm_js.nextExit++);
	arm_js.compiling = false;
}

/* ptr: the one that isn't taken */
static void write_exits(FixupBranch ptr, u32 target, const BranchInfo *info)
{
	/* Only executed when taking the branch. */
	if (info->likely && !info->delaySlotIsBranch)
		arm_compile_delay_slot(DELAYSLOT_FLUSH);
	if (info->delaySlotIsBranch)
	{
		/* We still link when the branch is taken (targetAddr case.)
		 * Remember, it's from the perspective of the delay slot, so +12. */
		if (info->delaySlotInfo & OUT_RA)
			gpr_set_imm(MIPS_REG_RA, arm_js.compilerPC + 12);
		if (info->delaySlotInfo & OUT_RD)
			gpr_set_imm(MIPS_GET_RD(info->delaySlotOp), arm_js.compilerPC + 12);
		arm_flush_all();
	}
	arm_write_exit(target, arm_js.nextExit++);

	SetJumpTarget(ptr);
	arm_write_exit(branch_not_taken_target(info), arm_js.nextExit++);
	arm_js.compiling = false;
}

/* The one that isn't taken, after what set the flags */
static FixupBranch branch_on_flags(CCFlags cc, const BranchInfo *info)
{
	if (!info->likely && !info->delaySlotIsNice && !info->delaySlotIsBranch)
		arm_compile_delay_slot(DELAYSLOT_SAFE_FLUSH);
	else
		arm_flush_all();
	return B_CC(cc);
}

/* cc is when NOT to take the branch, as it is everywhere here. */
static void BranchRSRTComp(u32 op, CCFlags cc, bool likely)
{
	const u32 target = arm_js.compilerPC + TARGET16 + 4;
	const int rt = _RT, rs = _RS;
	BranchInfo info;
	bool rt_known, known;

	if (in_delay_slot())
		return;
	info = branch_info(arm_js.compilerPC, op, false, likely);
	info.delaySlotIsNice = mips_delay_slot_nice_reg(op, info.delaySlotOp, rt, rs);
	arm_js.downcountAmount += mips_op_cycles(info.delaySlotOp);

	if (gpr_is_imm(rs) && gpr_is_imm(rt) && !info.delaySlotIsBranch)
	{
		write_known_branch((gpr_get_imm(rs) == gpr_get_imm(rt)) != (cc == CC_EQ), target, &info);
		return;
	}

	if (!likely && info.delaySlotIsNice && !info.delaySlotIsBranch)
		arm_compile_delay_slot(DELAYSLOT_NICE);

	/* EQ and NEQ are the same the other way round. */
	rt_known = gpr_is_imm(rt);
	known    = rt_known || gpr_is_imm(rs);
	if (!known || !TryCMPI2R(gpr_map(rt_known ? rs : rt, 0), gpr_get_imm(rt_known ? rt : rs)))
	{
		gpr_map_in_in(rs, rt);
		CMP(gpr_R(rs), gpr_R(rt));
	}
	write_exits(branch_on_flags(cc, &info), target, &info);
}

static void BranchRSZeroComp(u32 op, CCFlags cc, bool andLink, bool likely)
{
	const u32 target = arm_js.compilerPC + TARGET16 + 4;
	const int rs = _RS;
	BranchInfo info;

	if (in_delay_slot())
		return;
	info = branch_info(arm_js.compilerPC, op, andLink, likely);
	info.delaySlotIsNice = mips_delay_slot_nice_reg(op, info.delaySlotOp, rs, MIPS_REG_ZERO);
	arm_js.downcountAmount += mips_op_cycles(info.delaySlotOp);

	if (gpr_is_imm(rs) && !info.delaySlotIsBranch)
	{
		const s32 imm = (s32)gpr_get_imm(rs);

		write_known_branch(!(cc == CC_GT ? imm > 0 : cc == CC_GE ? imm >= 0 : cc == CC_LT ? imm < 0 : imm <= 0), target, &info);
		return;
	}

	if (!likely && info.delaySlotIsNice && !info.delaySlotIsBranch)
		arm_compile_delay_slot(DELAYSLOT_NICE);
	CMP(gpr_map(rs, 0), IMM(0));
	if (andLink)
		gpr_set_imm(MIPS_REG_RA, arm_js.compilerPC + 8);
	write_exits(branch_on_flags(cc, &info), target, &info);
}

void arm_comp_RelBranch(void *jit, u32 op)
{
	switch (op >> 26)
	{
	case 4: BranchRSRTComp(op, CC_NEQ, false); break; /* beq */
	case 5: BranchRSRTComp(op, CC_EQ, false); break; /* bne */
	case 6: BranchRSZeroComp(op, CC_GT, false, false); break; /* blez */
	case 7: BranchRSZeroComp(op, CC_LE, false, false); break; /* bgtz */
	case 20: BranchRSRTComp(op, CC_NEQ, true); break; /* beql */
	case 21: BranchRSRTComp(op, CC_EQ, true); break; /* bnel */
	case 22: BranchRSZeroComp(op, CC_GT, false, true); break; /* blezl */
	case 23: BranchRSZeroComp(op, CC_LE, false, true); break; /* bgtzl */
	}
}

void arm_comp_RelBranchRI(void *jit, u32 op)
{
	switch ((op >> 16) & 0x1F)
	{
	case 0: BranchRSZeroComp(op, CC_GE, false, false); break; /* bltz */
	case 1: BranchRSZeroComp(op, CC_LT, false, false); break; /* bgez */
	case 2: BranchRSZeroComp(op, CC_GE, false, true); break; /* bltzl */
	case 3: BranchRSZeroComp(op, CC_LT, false, true); break; /* bgezl */
	case 16: BranchRSZeroComp(op, CC_GE, true, false); break; /* bltzal */
	case 17: BranchRSZeroComp(op, CC_LT, true, false); break; /* bgezal */
	case 18: BranchRSZeroComp(op, CC_GE, true, true); break; /* bltzall */
	case 19: BranchRSZeroComp(op, CC_LT, true, true); break; /* bgezall */
	}
}

/* On a bit of one of the registers of conditions */
static void branch_on_bit(u32 op, int preg, int bit, bool nice, bool nice_branch, CCFlags cc, bool likely)
{
	const u32 target = arm_js.compilerPC + TARGET16 + 4;
	BranchInfo info = branch_info(arm_js.compilerPC, op, false, likely);

	info.delaySlotIsNice = nice;
	arm_js.downcountAmount += mips_op_cycles(info.delaySlotOp);
	if (!likely && nice && (nice_branch || !info.delaySlotIsBranch))
		arm_compile_delay_slot(DELAYSLOT_NICE);

	TST(gpr_map(preg, 0), IMM(1 << bit));
	write_exits(branch_on_flags(cc, &info), target, &info);
}

void arm_comp_FPUBranch(void *jit, u32 op)
{
	/* bc1f, bc1t, bc1fl and bc1tl */
	if (!in_delay_slot())
		branch_on_bit(op, MIPS_REG_FPCOND, 0, mips_delay_slot_nice_fpu(mips_instruction_at(arm_js.compilerPC + 4, false)), false,
			op & (1 << 16) ? CC_EQ : CC_NEQ, (op & (1 << 17)) != 0);
}

void arm_comp_VBranch(void *jit, u32 op)
{
	/* bvf, bvt, bvfl and bvtl
	 * Sometimes there's a VFPU branch in a delay slot (Disgaea 2: Dark Hero Days, Zettai Hero Project, La Pucelle)
	 * The behavior is undefined - the CPU may take the second branch even if the first one passes.
	 * However, it does consistently try each branch, which these games seem to expect. */
	if (!in_delay_slot())
		branch_on_bit(op, MIPS_REG_VFPUCC, (op >> 18) & 7, mips_delay_slot_nice_vfpu(mips_instruction_at(arm_js.compilerPC + 4, false)), true,
			op & (1 << 16) ? CC_EQ : CC_NEQ, (op & (1 << 17)) != 0);
}

static void HitInvalidJump(u32 dest)
{
	Core_ExecException(dest, currentMIPS->pc - 8, EXEC_EXCEPTION_JUMP);
}

void arm_comp_Jump(void *jit, u32 op)
{
	const u32 target = (arm_js.compilerPC & 0xF0000000) | TARGET26;

	if (in_delay_slot())
		return;
	/* Might be a stubbed address or something? */
	if (!IsValidAddress(target))
	{
		if (arm_js.nextExit == 0)
			ERROR_LOG(LOG_JIT, "Jump to invalid address: %08x", target);
		else
			arm_js.compiling = false;
		/* TODO: Mark this block dirty or something?  May be indication it will be changed by imports. */
		arm_compile_delay_slot(DELAYSLOT_NICE);
		arm_flush_all();
		MOVI2R(SCRATCH1, arm_js.compilerPC + 8);
		arm_mov_to_pc(SCRATCH1);
		MOVI2R(R0, target);
		QuickCallFunction(R1, FN(HitInvalidJump));
		arm_write_syscall_exit();
		return;
	}

	/* jal */
	if (op >> 26 == 3)
		gpr_set_imm(MIPS_REG_RA, arm_js.compilerPC + 8);
	arm_compile_delay_slot(DELAYSLOT_NICE);
	arm_flush_all();
	arm_write_exit(target, arm_js.nextExit++);
	arm_js.compiling = false;
}

/* jr and jalr */
void arm_comp_JumpReg(void *jit, u32 op)
{
	const int rs = _RS, rd = _RD;
	const bool andLink = (op & 0x3F) == 9 && rd != MIPS_REG_ZERO;
	const u32 delay_slot_op = mips_instruction_at(arm_js.compilerPC + 4, false);
	ARMReg dest;

	if (in_delay_slot())
		return;
	arm_js.downcountAmount += mips_op_cycles(delay_slot_op);

	if (mips_is_syscall(delay_slot_op))
	{
		/* For it to be able to return. It writes the exit. */
		arm_mov_to_pc(gpr_map(rs, 0));
		if (andLink)
			gpr_set_imm(rd, arm_js.compilerPC + 8);
		arm_compile_delay_slot(DELAYSLOT_FLUSH);
		return;
	}
	if (mips_delay_slot_nice_reg(op, delay_slot_op, rs, MIPS_REG_ZERO) && !(andLink && rs == rd))
	{
		if (andLink)
			gpr_set_imm(rd, arm_js.compilerPC + 8);
		arm_compile_delay_slot(DELAYSLOT_NICE);
		/* It's still in the same register after it's flushed. */
		dest = gpr_map(rs, 0);
	}
	else
	{
		/* Since we can't be in a delay slot, should be safe to steal FLAGTEMPREG for a temp reg.
		 * It will be saved, even if a function is called. */
		dest = FLAGTEMPREG;
		MOV(dest, gpr_map(rs, 0));
		if (andLink)
			gpr_set_imm(rd, arm_js.compilerPC + 8);
		arm_compile_delay_slot(DELAYSLOT_NICE);
	}
	arm_flush_all();
	arm_write_exit_reg(dest);
	arm_js.compiling = false;
}

void arm_comp_Syscall(void *jit, u32 op)
{
	/* If we're in a delay slot, this is off by one. */
	const int offset = arm_js.inDelaySlot ? -1 : 0;
	const HLEFunction *func;
	const void *quick = NULL;
	int i;

	if (op == 0x03FFFFcc)
		WARN_LOG(LOG_JIT, "Encountered bad syscall instruction at %08x (%08x)", arm_js.compilerPC, op);

	/* These will be overwritten with DEADBEEF anyway. A0 - T3 are used for args. */
	gpr_discard(MIPS_REG_COMPILER_SCRATCH);
	for (i = MIPS_REG_T4; i <= MIPS_REG_T7; i++)
		gpr_discard(i);
	gpr_discard(MIPS_REG_T8);
	gpr_discard(MIPS_REG_T9);
	gpr_discard(MIPS_REG_HI);
	gpr_discard(MIPS_REG_LO);

	arm_write_downcount(offset);
	arm_restore_rounding(false);
	arm_js.downcountAmount = -offset;
	if (!arm_js.inDelaySlot)
	{
		MOVI2R(SCRATCH1, arm_js.compilerPC + 4);
		arm_mov_to_pc(SCRATCH1);
	}
	arm_flush_all();
	arm_save_downcount();

	/* Skip the CallSyscall where possible. Everything is flushed, so R1 is safe. */
	func = GetSyscallFunctionData(op, arm_js.compilerPC);
	if (func)
		quick = FN(GetQuickSyscallFunc(func, op));
	if (quick)
	{
		MOVP2R(R0, func);
		QuickCallFunction(R1, quick);
	}
	else if (func)
	{
		MOVI2R(R0, op);
		QuickCallFunction(R1, FN(CallSyscall));
	}
	else
	{
		MOVI2R(R0, arm_js.compilerPC);
		QuickCallFunction(R1, FN(CallSyscallUnresolvedAtPC));
	}

	arm_apply_rounding(false);
	arm_restore_downcount();
	arm_write_syscall_exit();
	arm_js.compiling = false;
}

void arm_comp_Break(void *jit, u32 op)
{
	COMP_GENERIC(op);
	arm_write_syscall_exit();
	arm_js.compiling = false;
}

#endif
