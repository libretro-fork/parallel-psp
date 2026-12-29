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
#if PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64)

#include "Common/ABI.h"
#include "Common/LogC.h"
#include "Core/Core.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/HLETables.h"
#include "Core/MIPS/MIPSAnalyst.h"
#include "Core/MIPS/x86/Jit.h"
#include "Core/MIPS/x86/RegCache.h"
#include "Core/MemMapC.h"

#define _RS MIPS_GET_RS(op)
#define _RT MIPS_GET_RT(op)
#define _RD MIPS_GET_RD(op)
#define _IMM26 (op & 0x03FFFFFF)

CCFlags x86_swap_cc(CCFlags flag)
{
	/* This swaps the comparison for an lhs/rhs swap, but doesn't flip/invert the logic. */
	switch (flag)
	{
	case CC_O: return CC_O;
	case CC_NO: return CC_NO;
	case CC_B: return CC_A;
	case CC_NB: return CC_NA;
	case CC_Z: return CC_Z;
	case CC_NZ: return CC_NZ;
	case CC_BE: return CC_AE;
	case CC_NBE: return CC_NAE;
	case CC_S: return CC_S;
	case CC_NS: return CC_NS;
	case CC_P: return CC_P;
	case CC_NP: return CC_NP;
	case CC_L: return CC_G;
	case CC_NL: return CC_NG;
	case CC_LE: return CC_GE;
	case CC_NLE: return CC_NGE;
	}
	ERROR_LOG(LOG_JIT, "SwapCCFlag: Unexpected CC flag: %d", flag);
	return CC_O;
}

static void CompBranchExits(CCFlags cc, u32 targetAddr, u32 notTakenAddr, const BranchInfo *branchInfo)
{
	FixupBranch ptr;

	if (branchInfo->andLink)
		gpr_set_imm(MIPS_REG_RA, x86_js.compilerPC + 8);

	if (!branchInfo->likely)
	{
		if (!branchInfo->delaySlotIsNice && !branchInfo->delaySlotIsBranch)
			x86_compile_delay_slot(DELAYSLOT_SAFE_FLUSH);
		else
			x86_flush_all();
		ptr = J_CC(cc, true);
	}
	else
	{
		x86_flush_all();
		ptr = J_CC(cc, true);
		if (!branchInfo->delaySlotIsBranch)
			x86_compile_delay_slot(DELAYSLOT_FLUSH);
	}

	/* Handle the linkage of a delay slot, even when we're taking the branch. */
	if (branchInfo->delaySlotIsBranch)
	{
		/* We still link when the branch is taken (targetAddr case.)
		 * Remember, it's from the perspective of the delay slot, so +12. */
		if ((branchInfo->delaySlotInfo & OUT_RA) != 0)
			gpr_set_imm(MIPS_REG_RA, x86_js.compilerPC + 12);
		if ((branchInfo->delaySlotInfo & OUT_RD) != 0)
			gpr_set_imm(MIPS_GET_RD(branchInfo->delaySlotOp), x86_js.compilerPC + 12);
		x86_flush_all();
	}

	/* Take the branch */
	x86_write_exit(targetAddr, x86_js.nextExit++);

	/* Not taken */
	SetJumpTarget(ptr);
	x86_write_exit(notTakenAddr, x86_js.nextExit++);
	x86_js.compiling = false;
}

static void CompBranchExit(bool taken, u32 targetAddr, u32 notTakenAddr, const BranchInfo *branchInfo)
{
	u32 destAddr;

	/* Continuing is handled in the imm branch case... TODO: move it here? */
	if (branchInfo->andLink)
		gpr_set_imm(MIPS_REG_RA, x86_js.compilerPC + 8);
	if (branchInfo->delaySlotIsBranch)
	{
		if (taken)
		{
			/* We still link when the branch is taken (targetAddr case.)
			 * Remember, it's from the perspective of the delay slot, so +12. */
			if ((branchInfo->delaySlotInfo & OUT_RA) != 0)
				gpr_set_imm(MIPS_REG_RA, x86_js.compilerPC + 12);
			if ((branchInfo->delaySlotInfo & OUT_RD) != 0)
				gpr_set_imm(MIPS_GET_RD(branchInfo->delaySlotOp), x86_js.compilerPC + 12);
		}
		x86_flush_all();
	}
	else if (taken || !branchInfo->likely)
		x86_compile_delay_slot(DELAYSLOT_FLUSH);
	else
		x86_flush_all();

	destAddr = taken ? targetAddr : notTakenAddr;
	x86_write_exit(destAddr, x86_js.nextExit++);
	x86_js.compiling = false;
}

static void BranchRSRTComp(u32 op, CCFlags cc, bool likely)
{
	int offset, rt, rs;
	u32 targetAddr, notTakenTarget;
	BranchInfo branchInfo;
	bool immBranch, immBranchTaken;

	if (x86_js.inDelaySlot)
	{
		ERROR_LOG(LOG_JIT, "Branch in RSRTComp delay slot at %08x in block starting at %08x", x86_js.compilerPC, x86_js.blockStart);
		return;
	}
	offset = ((int)((u32)(s16)(op & 0xFFFF) << 2));
	rt = _RT;
	rs = _RS;
	targetAddr = x86_js.compilerPC + offset + 4;

	branchInfo = branch_info(x86_js.compilerPC, op, false, likely);
	branchInfo.delaySlotIsNice = mips_delay_slot_nice_reg(op, branchInfo.delaySlotOp, rt, rs);

	immBranch = false;
	immBranchTaken = false;
	if (gpr_is_imm(rs) && gpr_is_imm(rt) && !branchInfo.delaySlotIsBranch)
	{
		/* The cc flags are opposites: when NOT to take the branch. */
		bool immBranchNotTaken;
		s32 rsImm = (s32)gpr_get_imm(rs);
		s32 rtImm = (s32)gpr_get_imm(rt);

		switch (cc)
		{
		case CC_E: immBranchNotTaken = rsImm == rtImm; break;
		case CC_NE: immBranchNotTaken = rsImm != rtImm; break;
		default: immBranchNotTaken = false;
		}
		immBranch = true;
		immBranchTaken = !immBranchNotTaken;
	}

	x86_js.downcountAmount += mips_op_cycles(branchInfo.delaySlotOp);

	notTakenTarget = branch_not_taken_target(&branchInfo);
	if (immBranch)
		CompBranchExit(immBranchTaken, targetAddr, notTakenTarget, &branchInfo);
	else
	{
		if (!likely && branchInfo.delaySlotIsNice && !branchInfo.delaySlotIsBranch)
			x86_compile_delay_slot(DELAYSLOT_NICE);

		if (gpr_is_imm(rt) && gpr_get_imm(rt) == 0)
		{
			gpr_kill_imm(rs, true, false);
			CMP(32, gpr_R(rs), Imm32(0));
		}
		else
		{
			gpr_map(rs, true, false);
			CMP(32, gpr_R(rs), gpr_R(rt));
		}

		CompBranchExits(cc, targetAddr, notTakenTarget, &branchInfo);
	}
}

static void BranchRSZeroComp(u32 op, CCFlags cc, bool andLink, bool likely)
{
	int offset, rs;
	u32 targetAddr, notTakenTarget;
	BranchInfo branchInfo;
	bool immBranch, immBranchTaken;

	if (x86_js.inDelaySlot)
	{
		ERROR_LOG(LOG_JIT, "Branch in RSZeroComp delay slot at %08x in block starting at %08x", x86_js.compilerPC, x86_js.blockStart);
		return;
	}
	offset = ((int)((u32)(s16)(op & 0xFFFF) << 2));
	rs = _RS;
	targetAddr = x86_js.compilerPC + offset + 4;

	branchInfo = branch_info(x86_js.compilerPC, op, andLink, likely);
	branchInfo.delaySlotIsNice = mips_delay_slot_nice_reg(op, branchInfo.delaySlotOp, rs, MIPS_REG_ZERO);
	x86_js.downcountAmount += mips_op_cycles(branchInfo.delaySlotOp);

	immBranch = false;
	immBranchTaken = false;
	if (gpr_is_imm(rs) && !branchInfo.delaySlotIsBranch)
	{
		/* The cc flags are opposites: when NOT to take the branch. */
		bool immBranchNotTaken;
		s32 imm = (s32)gpr_get_imm(rs);

		switch (cc)
		{
		case CC_G: immBranchNotTaken = imm > 0; break;
		case CC_GE: immBranchNotTaken = imm >= 0; break;
		case CC_L: immBranchNotTaken = imm < 0; break;
		case CC_LE: immBranchNotTaken = imm <= 0; break;
		default: immBranchNotTaken = false;
		}
		immBranch = true;
		immBranchTaken = !immBranchNotTaken;
	}

	x86_js.downcountAmount += mips_op_cycles(branchInfo.delaySlotOp);

	notTakenTarget = branch_not_taken_target(&branchInfo);
	if (immBranch)
		CompBranchExit(immBranchTaken, targetAddr, notTakenTarget, &branchInfo);
	else
	{
		if (!likely && branchInfo.delaySlotIsNice && !branchInfo.delaySlotIsBranch)
			x86_compile_delay_slot(DELAYSLOT_NICE);

		gpr_map(rs, true, false);
		CMP(32, gpr_R(rs), Imm32(0));

		CompBranchExits(cc, targetAddr, notTakenTarget, &branchInfo);
	}
}

void x86_comp_RelBranch(void *jit, u32 op)
{
	switch (op >> 26)
	{
	case 4: BranchRSRTComp(op, CC_NZ, false); break; /* beq */
	case 5: BranchRSRTComp(op, CC_Z, false); break; /* bne */

	case 6: BranchRSZeroComp(op, CC_G, false, false); break; /* blez */
	case 7: BranchRSZeroComp(op, CC_LE, false, false); break; /* bgtz */

	case 20: BranchRSRTComp(op, CC_NZ, true); break; /* beql */
	case 21: BranchRSRTComp(op, CC_Z, true); break; /* bnel */

	case 22: BranchRSZeroComp(op, CC_G, false, true); break; /* blezl */
	case 23: BranchRSZeroComp(op, CC_LE, false, true); break; /* bgtzl */

	default:
		break;
	}
}

void x86_comp_RelBranchRI(void *jit, u32 op)
{
	switch ((op >> 16) & 0x1F)
	{
	case 0: BranchRSZeroComp(op, CC_GE, false, false); break; /* bltz: if ((s32)R(rs) < 0) DelayBranchTo(addr); else PC += 4 */
	case 1: BranchRSZeroComp(op, CC_L, false, false); break; /* bgez: if ((s32)R(rs) >= 0) DelayBranchTo(addr); else PC += 4 */
	case 2: BranchRSZeroComp(op, CC_GE, false, true); break; /* bltzl: if ((s32)R(rs) < 0) DelayBranchTo(addr); else PC += 8 */
	case 3: BranchRSZeroComp(op, CC_L, false, true); break; /* bgezl: if ((s32)R(rs) >= 0) DelayBranchTo(addr); else PC += 8 */
	case 16: BranchRSZeroComp(op, CC_GE, true, false); break; /* bltzal: R(MIPS_REG_RA) = PC + 8; if ((s32)R(rs) < 0) DelayBranchTo(addr); else PC += 4 */
	case 17: BranchRSZeroComp(op, CC_L, true, false); break; /* bgezal: R(MIPS_REG_RA) = PC + 8; if ((s32)R(rs) >= 0) DelayBranchTo(addr); else PC += 4 */
	case 18: BranchRSZeroComp(op, CC_GE, true, true); break; /* bltzall: R(MIPS_REG_RA) = PC + 8; if ((s32)R(rs) < 0) DelayBranchTo(addr); else SkipLikely() */
	case 19: BranchRSZeroComp(op, CC_L, true, true); break; /* bgezall: R(MIPS_REG_RA) = PC + 8; if ((s32)R(rs) >= 0) DelayBranchTo(addr); else SkipLikely() */
	default:
		break;
	}
}

/* If likely is set, discard the branch slot if NOT taken. */
static void BranchFPFlag(u32 op, CCFlags cc, bool likely)
{
	int offset;
	u32 targetAddr, notTakenTarget;
	BranchInfo branchInfo;

	if (x86_js.inDelaySlot)
	{
		ERROR_LOG(LOG_JIT, "Branch in FPFlag delay slot at %08x in block starting at %08x", x86_js.compilerPC, x86_js.blockStart);
		return;
	}
	offset = ((int)((u32)(s16)(op & 0xFFFF) << 2));
	targetAddr = x86_js.compilerPC + offset + 4;

	branchInfo = branch_info(x86_js.compilerPC, op, false, likely);
	branchInfo.delaySlotIsNice = mips_delay_slot_nice_fpu(branchInfo.delaySlotOp);

	x86_js.downcountAmount += mips_op_cycles(branchInfo.delaySlotOp);
	if (!likely && branchInfo.delaySlotIsNice && !branchInfo.delaySlotIsBranch)
		x86_compile_delay_slot(DELAYSLOT_NICE);

	gpr_kill_imm(MIPS_REG_FPCOND, true, false);
	TEST(32, gpr_R(MIPS_REG_FPCOND), Imm32(1));

	notTakenTarget = branch_not_taken_target(&branchInfo);
	CompBranchExits(cc, targetAddr, notTakenTarget, &branchInfo);
}

void x86_comp_FPUBranch(void *jit, u32 op)
{
	switch ((op >> 16) & 0x1f)
	{
	case 0: BranchFPFlag(op, CC_NZ, false); break; /* bc1f */
	case 1: BranchFPFlag(op, CC_Z, false); break; /* bc1t */
	case 2: BranchFPFlag(op, CC_NZ, true); break; /* bc1fl */
	case 3: BranchFPFlag(op, CC_Z, true); break; /* bc1tl */
	default:
		break;
	}
}

/* If likely is set, discard the branch slot if NOT taken. */
static void BranchVFPUFlag(u32 op, CCFlags cc, bool likely)
{
	int offset, imm3;
	u32 targetAddr, notTakenTarget;
	BranchInfo branchInfo;

	if (x86_js.inDelaySlot)
	{
		/* I think we can safely just warn-log this without reporting, it's pretty clear that this type
		 * of branch is ignored. */
		WARN_LOG(LOG_JIT, "Branch in VFPU delay slot at %08x in block starting at %08x", x86_js.compilerPC, x86_js.blockStart);
		return;
	}
	offset = ((int)((u32)(s16)(op & 0xFFFF) << 2));
	targetAddr = x86_js.compilerPC + offset + 4;

	branchInfo = branch_info(x86_js.compilerPC, op, false, likely);
	/* Sometimes there's a VFPU branch in a delay slot (Disgaea 2: Dark Hero Days, Zettai Hero Project, La Pucelle)
	 * The behavior is undefined - the CPU may take the second branch even if the first one passes.
	 * However, it does consistently try each branch, which these games seem to expect. */
	branchInfo.delaySlotIsNice = mips_delay_slot_nice_vfpu(branchInfo.delaySlotOp);

	x86_js.downcountAmount += mips_op_cycles(branchInfo.delaySlotOp);
	if (!likely && branchInfo.delaySlotIsNice && !branchInfo.delaySlotIsBranch)
		x86_compile_delay_slot(DELAYSLOT_NICE);

	/* THE CONDITION */
	imm3 = (op >> 18) & 7;

	gpr_kill_imm(MIPS_REG_VFPUCC, true, false);
	TEST(32, gpr_R(MIPS_REG_VFPUCC), Imm32(1 << imm3));

	notTakenTarget = branch_not_taken_target(&branchInfo);
	CompBranchExits(cc, targetAddr, notTakenTarget, &branchInfo);
}

void x86_comp_VBranch(void *jit, u32 op)
{
	switch ((op >> 16) & 3)
	{
	case 0: BranchVFPUFlag(op, CC_NZ, false); break; /* bvf */
	case 1: BranchVFPUFlag(op, CC_Z, false); break; /* bvt */
	case 2: BranchVFPUFlag(op, CC_NZ, true); break; /* bvfl */
	case 3: BranchVFPUFlag(op, CC_Z, true); break; /* bvtl */
	default:
		break;
	}
}

static void HitInvalidJump(u32 dest)
{
	Core_ExecException(dest, currentMIPS->pc - 8, EXEC_EXCEPTION_JUMP);
}

void x86_comp_Jump(void *jit, u32 op)
{
	u32 off, targetAddr;

	if (x86_js.inDelaySlot)
	{
		ERROR_LOG(LOG_JIT, "Branch in Jump delay slot at %08x in block starting at %08x", x86_js.compilerPC, x86_js.blockStart);
		return;
	}
	off = (_IMM26 << 2);
	targetAddr = (x86_js.compilerPC & 0xF0000000) | off;

	/* Might be a stubbed address or something? */
	if (!IsValidAddress(targetAddr) || (targetAddr & 3) != 0)
	{
		if (x86_js.nextExit == 0)
			ERROR_LOG(LOG_JIT, "Jump to invalid address: %08x PC %08x RA %08x", targetAddr, x86_js.compilerPC, currentMIPS->r[MIPS_REG_RA]);
		else
			x86_js.compiling = false;
		/* TODO: Mark this block dirty or something?  May be indication it will be changed by imports. */

		x86_compile_delay_slot(DELAYSLOT_NICE);
		x86_flush_all();
		MOV(32, MIPSSTATE_VAR(pc), Imm32(x86_js.compilerPC + 8));
		ABI_CallFunctionC(FN(HitInvalidJump), targetAddr);
		x86_write_syscall_exit();
		return;
	}

	switch (op >> 26)
	{
	case 2: /* j */
		x86_compile_delay_slot(DELAYSLOT_NICE);
		x86_flush_all();
		x86_write_exit(targetAddr, x86_js.nextExit++);
		break;

	case 3: /* jal */
		/* Save return address - might be overwritten by delay slot. */
		gpr_set_imm(MIPS_REG_RA, x86_js.compilerPC + 8);
		x86_compile_delay_slot(DELAYSLOT_NICE);
		x86_flush_all();
		x86_write_exit(targetAddr, x86_js.nextExit++);
		break;

	default:
		break;
	}
	x86_js.compiling = false;
}

void x86_comp_JumpReg(void *jit, u32 op)
{
	int rs, rd;
	bool andLink, delaySlotIsNice;
	u32 delaySlotOp;
	X64Reg destReg;

	if (x86_js.inDelaySlot)
	{
		ERROR_LOG(LOG_JIT, "Branch in JumpReg delay slot at %08x in block starting at %08x", x86_js.compilerPC, x86_js.blockStart);
		return;
	}
	rs = _RS;
	rd = _RD;
	andLink = (op & 0x3f) == 9 && rd != MIPS_REG_ZERO;

	delaySlotOp = mips_instruction_at(x86_js.compilerPC + 4, false);
	x86_js.downcountAmount += mips_op_cycles(delaySlotOp);
	delaySlotIsNice = mips_delay_slot_nice_reg(op, delaySlotOp, rs, MIPS_REG_ZERO);
	if (andLink && rs == rd)
		delaySlotIsNice = false;

	destReg = EAX;
	if (mips_is_syscall(delaySlotOp))
	{
		/* If this is a syscall, write the pc (for thread switching and other good reasons.) */
		gpr_map(rs, true, false);
		MOV(32, MIPSSTATE_VAR(pc), gpr_R(rs));
		if (andLink)
			gpr_set_imm(rd, x86_js.compilerPC + 8);
		x86_compile_delay_slot(DELAYSLOT_FLUSH);

		/* Syscalls write the exit code for us. */
		return;
	}
	else if (delaySlotIsNice)
	{
		if (andLink)
			gpr_set_imm(rd, x86_js.compilerPC + 8);
		x86_compile_delay_slot(DELAYSLOT_NICE);

		if (op_is_reg(gpr_R(rs)))
			destReg = op_reg(gpr_R(rs));
		else
			MOV(32, R(EAX), gpr_R(rs));
		x86_flush_all();
	}
	else
	{
		/* Latch destination now - save it in memory. */
		gpr_map(rs, true, false);
		MOV(32, MIPSSTATE_VAR(savedPC), gpr_R(rs));
		if (andLink)
			gpr_set_imm(rd, x86_js.compilerPC + 8);
		x86_compile_delay_slot(DELAYSLOT_NICE);
		MOV(32, R(EAX), MIPSSTATE_VAR(savedPC));
		x86_flush_all();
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

	x86_write_exit_reg(destReg);
	x86_js.compiling = false;
}

void x86_comp_Syscall(void *jit, u32 op)
{
	int offset;
	const HLEFunction *func;

	if (op == 0x03FFFFcc)
		WARN_LOG(LOG_JIT, "Encountered bad syscall instruction at %08x (%08x)", x86_js.compilerPC, op);

	{
		/* All of these will be overwritten with DEADBEEF anyway. */
		gpr_discard(MIPS_REG_COMPILER_SCRATCH);
		/* We need to keep A0 - T3, which are used for args. */
		gpr_discard(MIPS_REG_T4);
		gpr_discard(MIPS_REG_T5);
		gpr_discard(MIPS_REG_T6);
		gpr_discard(MIPS_REG_T7);
		gpr_discard(MIPS_REG_T8);
		gpr_discard(MIPS_REG_T9);

		gpr_discard(MIPS_REG_HI);
		gpr_discard(MIPS_REG_LO);
	}
	x86_flush_all();

	/* If we're in a delay slot, this is off by one. */
	offset = x86_js.inDelaySlot ? -1 : 0;
	x86_write_downcount(offset);
	x86_restore_rounding(false);
	x86_js.downcountAmount = -offset;

	if (!x86_js.inDelaySlot)
		MOV(32, MIPSSTATE_VAR(pc), Imm32(x86_js.compilerPC + 4));

	/* Skip the CallSyscall where possible. */
	func = GetSyscallFunctionData(op, x86_js.compilerPC);
	if (func)
	{
		const void *quickFunc = FN(GetQuickSyscallFunc(func, op));

		if (quickFunc)
			ABI_CallFunctionP(quickFunc, func);
		else
			ABI_CallFunctionC(FN(CallSyscall), op);
	}
	else
		ABI_CallFunctionC(FN(CallSyscallUnresolvedAtPC), x86_js.compilerPC);

	x86_apply_rounding(false);
	x86_write_syscall_exit();
	x86_js.compiling = false;
}

void x86_comp_Break(void *jit, u32 op)
{
	COMP_GENERIC(op);
	x86_write_syscall_exit();
	x86_js.compiling = false;
}

#endif
