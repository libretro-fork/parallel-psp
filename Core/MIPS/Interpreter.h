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

/* One function for each group of instructions. They move the pc on themselves. */

#pragma once

#include "Common/CommonTypes.h"
#include "Core/MIPS/MIPSC.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Runs an instruction. The cycles it took, or -1 if it isn't a recognized one, and nothing happened. */
int ExecInstruction(MIPSState *mips, u32 op);

void Int_Syscall(MIPSState *mips, u32 op);
void Int_mxc1(MIPSState *mips, u32 op);
void Int_Cop0(MIPSState *mips, u32 op);
void Int_RelBranch(MIPSState *mips, u32 op);
void Int_RelBranchRI(MIPSState *mips, u32 op);
void Int_IType(MIPSState *mips, u32 op);
void Int_ITypeMem(MIPSState *mips, u32 op);
void Int_RType2(MIPSState *mips, u32 op);
void Int_RType3(MIPSState *mips, u32 op);
void Int_ShiftType(MIPSState *mips, u32 op);
void Int_MulDivType(MIPSState *mips, u32 op);
void Int_JumpType(MIPSState *mips, u32 op);
void Int_JumpRegType(MIPSState *mips, u32 op);
void Int_Allegrex2(MIPSState *mips, u32 op);
void Int_FPULS(MIPSState *mips, u32 op);
void Int_FPU3op(MIPSState *mips, u32 op);
void Int_FPU2op(MIPSState *mips, u32 op);
void Int_Allegrex(MIPSState *mips, u32 op);
void Int_FPUComp(MIPSState *mips, u32 op);
void Int_FPUBranch(MIPSState *mips, u32 op);
void Int_Emuhack(MIPSState *mips, u32 op);
void Int_Special2(MIPSState *mips, u32 op);
void Int_Special3(MIPSState *mips, u32 op);
void Int_Interrupt(MIPSState *mips, u32 op);
void Int_Cache(MIPSState *mips, u32 op);
void Int_Sync(MIPSState *mips, u32 op);
void Int_Break(MIPSState *mips, u32 op);
void Int_StoreSync(MIPSState *mips, u32 op);
void Int_SV(MIPSState *mips, u32 op);
void Int_SVQ(MIPSState *mips, u32 op);
void Int_Mftv(MIPSState *mips, u32 op);
void Int_VecDo3(MIPSState *mips, u32 op);
void Int_Vcst(MIPSState *mips, u32 op);
void Int_VMatrixInit(MIPSState *mips, u32 op);
void Int_VVectorInit(MIPSState *mips, u32 op);
void Int_Vmmul(MIPSState *mips, u32 op);
void Int_Vmscl(MIPSState *mips, u32 op);
void Int_Vmmov(MIPSState *mips, u32 op);
void Int_VV2Op(MIPSState *mips, u32 op);
void Int_Vrot(MIPSState *mips, u32 op);
void Int_VDot(MIPSState *mips, u32 op);
void Int_VHdp(MIPSState *mips, u32 op);
void Int_Vavg(MIPSState *mips, u32 op);
void Int_Vfad(MIPSState *mips, u32 op);
void Int_Vocp(MIPSState *mips, u32 op);
void Int_Vsocp(MIPSState *mips, u32 op);
void Int_Vsgn(MIPSState *mips, u32 op);
void Int_Vtfm(MIPSState *mips, u32 op);
void Int_Viim(MIPSState *mips, u32 op);
void Int_VScl(MIPSState *mips, u32 op);
void Int_Vidt(MIPSState *mips, u32 op);
void Int_Vcmp(MIPSState *mips, u32 op);
void Int_Vminmax(MIPSState *mips, u32 op);
void Int_Vscmp(MIPSState *mips, u32 op);
void Int_Vcrs(MIPSState *mips, u32 op);
void Int_Vdet(MIPSState *mips, u32 op);
void Int_Vcmov(MIPSState *mips, u32 op);
void Int_CrossQuat(MIPSState *mips, u32 op);
void Int_VPFX(MIPSState *mips, u32 op);
void Int_Vflush(MIPSState *mips, u32 op);
void Int_Vbfy(MIPSState *mips, u32 op);
void Int_Vsrt1(MIPSState *mips, u32 op);
void Int_Vsrt2(MIPSState *mips, u32 op);
void Int_Vsrt3(MIPSState *mips, u32 op);
void Int_Vsrt4(MIPSState *mips, u32 op);
void Int_Vf2i(MIPSState *mips, u32 op);
void Int_Vi2f(MIPSState *mips, u32 op);
void Int_Vi2x(MIPSState *mips, u32 op);
void Int_Vx2i(MIPSState *mips, u32 op);
void Int_VBranch(MIPSState *mips, u32 op);
void Int_Vrnds(MIPSState *mips, u32 op);
void Int_VrndX(MIPSState *mips, u32 op);
void Int_ColorConv(MIPSState *mips, u32 op);
void Int_Vh2f(MIPSState *mips, u32 op);
void Int_Vf2h(MIPSState *mips, u32 op);
void Int_Vsge(MIPSState *mips, u32 op);
void Int_Vslt(MIPSState *mips, u32 op);
void Int_Vmfvc(MIPSState *mips, u32 op);
void Int_Vmtvc(MIPSState *mips, u32 op);
void Int_Vlgb(MIPSState *mips, u32 op);
void Int_Vwbn(MIPSState *mips, u32 op);
void Int_Vsbn(MIPSState *mips, u32 op);
void Int_Vsbz(MIPSState *mips, u32 op);

#ifdef __cplusplus
}
#endif
