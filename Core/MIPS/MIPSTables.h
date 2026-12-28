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

/* What the interpreter and the jits do for each of the guest's instructions. */

#pragma once

#include "Common/CommonTypes.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MIPS/MIPSCode.h"

/* The functions of the jits, Comp_ and the name: see MIPSFrontendInterface. */
#define COMPILE_LIST(X) \
	X(Jump) X(RelBranch) X(IType) X(ITypeMem) X(Cache) X(StoreSync) X(FPULS) X(SV) \
	X(SVQ) X(DoNothing) X(ShiftType) X(JumpReg) X(RType3) X(Syscall) X(Break) X(MulDivType) \
	X(RType2) X(Generic) X(Special3) X(RelBranchRI) X(Mftv) X(VBranch) X(mxc1) X(FPUBranch) \
	X(FPU3op) X(FPU2op) X(FPUComp) X(VecDo3) X(VDot) X(VScl) X(VHdp) X(VCrs) \
	X(VDet) X(Vcmp) X(Vcst) X(Vf2i) X(Vi2f) X(Vcmov) X(Vh2f) X(Vx2i) \
	X(Vi2x) X(VV2Op) X(VIdt) X(VVectorInit) X(VPFX) X(Viim) X(Vfim) X(Vmmul) \
	X(Vtfm) X(Vmscl) X(VCrossQuat) X(VRot) X(Vmmov) X(VMatrixInit) X(Vbfy) X(Vocp) \
	X(Vhoriz) X(Vsgn) X(Vmfvc) X(Vmtvc) X(ColorConv) X(Allegrex2) X(Allegrex) X(RunBlock) \
	X(ReplacementFunc)

enum {
	COMPILE_NONE,
#define COMPILE_ENUM(name) COMPILE_##name,
	COMPILE_LIST(COMPILE_ENUM)
#undef COMPILE_ENUM
	COMPILE_COUNT
};

typedef void (*mips_op_function_t)(MIPSState *mips, u32 op);

#ifdef __cplusplus
extern "C" {
#endif

/* TODO: Do something that makes sense here. */
int mips_op_cycles(u32 op);
/* COMPILE_*, or -1 if there is no such instruction. */
int mips_op_compile(u32 op);
/* The interpreter's. NULL if there is none. */
mips_op_function_t mips_op_function(u32 op);

/* Runs the instruction, whatever is at the pc. */
void mips_interpret(MIPSState *mips, u32 op);
/* The same with currentMIPS, for the code of the jits, which only passes on the instruction. */
void mips_interpret_current(u32 op);
/* The one at the pc, and leaves the delay slot if that is what it is. Returns its cycles. */
int mips_interpreter_step(MIPSState *mips);
/* Until that tick, or until the core state changes */
void mips_interpreter_run(MIPSState *mips, u64 ticks);

#ifdef __cplusplus
}
#endif
