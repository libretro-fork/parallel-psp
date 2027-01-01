/* Copyright (c) 2022- PPSSPP Project.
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

/* Writes RISC-V's instructions where code_ptr is (CodeSpace.h): those that the recompiler and the vertex decoders use.
 * 64 bits only. The short form is taken where there is one and the CPU has it. */

#ifndef COMMON_RISCV_EMITTER_H
#define COMMON_RISCV_EMITTER_H

#include "Common/CodeSpace.h"

typedef int RiscVReg;
enum
{
	X0 = 0x00, X1, X2, X3, X4, X5, X6, X7,
	X8, X9, X10, X11, X12, X13, X14, X15,
	X16, X17, X18, X19, X20, X21, X22, X23,
	X24, X25, X26, X27, X28, X29, X30, X31,

	R_ZERO = 0,
	R_RA = 1,
	R_SP = 2,

	F0 = 0x20, F1, F2, F3, F4, F5, F6, F7,
	F8, F9, F10, F11, F12, F13, F14, F15,
	F16, F17, F18, F19, F20, F21, F22, F23,
	F24, F25, F26, F27, F28, F29, F30, F31,

	INVALID_REG = -1
};

typedef int RiscVRound;
enum
{
	ROUND_NEAREST_EVEN = 0,
	ROUND_TOZERO = 1,
	ROUND_DOWN = 2,
	ROUND_UP = 3,
	/* What FSRM() says */
	ROUND_DYNAMIC = 7
};

static INLINE RiscVReg DecodeReg(RiscVReg reg) { return reg & 0x1F; }
static INLINE bool IsGPR(RiscVReg reg) { return (reg & ~0x1F) == 0; }

typedef struct FixupBranch
{
	u8 *ptr;
} FixupBranch;

#ifdef __cplusplus
extern "C" {
#endif

/* Up to there with breakpoints. The result is where it is then. */
const u8 *AlignCode16(void);
const u8 *AlignCodePage(void);
void ReserveCodeSpace(int bytes);
/* The CPU has to see code that was written before it runs that. */
void FlushIcacheSection(const u8 *start, const u8 *end);

FixupBranch J(void);
FixupBranch BEQ(RiscVReg rs1, RiscVReg rs2);
FixupBranch BNE(RiscVReg rs1, RiscVReg rs2);
FixupBranch BLT(RiscVReg rs1, RiscVReg rs2);
FixupBranch BGE(RiscVReg rs1, RiscVReg rs2);
FixupBranch BLTU(RiscVReg rs1, RiscVReg rs2);
/* It goes here. */
void SetJumpTarget(FixupBranch branch);

void J_TO(const void *dst);
void BEQ_TO(RiscVReg rs1, RiscVReg rs2, const void *dst);
void BNE_TO(RiscVReg rs1, RiscVReg rs2, const void *dst);
void BLT_TO(RiscVReg rs1, RiscVReg rs2, const void *dst);
void BGE_TO(RiscVReg rs1, RiscVReg rs2, const void *dst);
/* Of the four above */
bool BInRange(const void *dst);
void JR(RiscVReg rs1);
void RET(void);
/* scratchreg is used if it's too far away. */
void QuickJ(RiscVReg scratchreg, const void *dst);
void QuickCallFunction(const void *func, RiscVReg scratchreg);

/* All 64 bits. temp can save instructions if that's many; R_ZERO if there is none. */
void LI(RiscVReg rd, u64 value);
void LI_TEMP(RiscVReg rd, u64 value, RiscVReg temp);
void LI_PTR(RiscVReg rd, const volatile void *ptr);
void LI_FLOAT(RiscVReg rd, float value);

/* True if FLI_S() can, without another register */
void FLI_S(RiscVReg fd, float value);
void QuickFLI(RiscVReg fd, float value, RiscVReg scratchreg);

void ADD(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);
void SUB(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);
void AND(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);
void OR(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);
void XOR(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);
void ADDW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);
void SUBW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);

void ADDI(RiscVReg rd, RiscVReg rs1, s32 simm12);
void ADDIW(RiscVReg rd, RiscVReg rs1, s32 simm12);
void ANDI(RiscVReg rd, RiscVReg rs1, s32 simm12);
void ORI(RiscVReg rd, RiscVReg rs1, s32 simm12);
void SLLI(RiscVReg rd, RiscVReg rs1, u32 shamt);
void SRLI(RiscVReg rd, RiscVReg rs1, u32 shamt);
void SRAI(RiscVReg rd, RiscVReg rs1, u32 shamt);

void LW(RiscVReg rd, RiscVReg rs1, s32 simm12);
void LD(RiscVReg rd, RiscVReg rs1, s32 simm12);
void FLD(RiscVReg rd, RiscVReg rs1, s32 simm12);
void SW(RiscVReg rs2, RiscVReg rs1, s32 simm12);
void SD(RiscVReg rs2, RiscVReg rs1, s32 simm12);
void FSD(RiscVReg rs2, RiscVReg rs1, s32 simm12);

void SLT(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);
void SLTU(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);
void ADD_UW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);

void SLLW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);
void SRLW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);
void SRAW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);
void RORW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);

void MUL(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);
void DIVW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);
void DIVUW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);
void REMW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);
void REMUW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);

void MIN(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);
void MAX(RiscVReg rd, RiscVReg rs1, RiscVReg rs2);

void SLTI(RiscVReg rd, RiscVReg rs1, s32 simm12);
void SLTIU(RiscVReg rd, RiscVReg rs1, s32 simm12);
void XORI(RiscVReg rd, RiscVReg rs1, s32 simm12);
void SLLIW(RiscVReg rd, RiscVReg rs1, u32 shamt);
void SRLIW(RiscVReg rd, RiscVReg rs1, u32 shamt);
void SRAIW(RiscVReg rd, RiscVReg rs1, u32 shamt);
void RORIW(RiscVReg rd, RiscVReg rs1, u32 shamt);
void BEXTI(RiscVReg rd, RiscVReg rs1, u32 shamt);

void CLZW(RiscVReg rd, RiscVReg rs);
void SEXT_B(RiscVReg rd, RiscVReg rs);
void SEXT_H(RiscVReg rd, RiscVReg rs);
void REV8(RiscVReg rd, RiscVReg rs);
void ZEXT_W(RiscVReg rd, RiscVReg rs);
void SEXT_W(RiscVReg rd, RiscVReg rs);
void MV(RiscVReg rd, RiscVReg rs);
void NOT(RiscVReg rd, RiscVReg rs);
void NEG(RiscVReg rd, RiscVReg rs);
void SEQZ(RiscVReg rd, RiscVReg rs);
void SNEZ(RiscVReg rd, RiscVReg rs);

void LB(RiscVReg rd, RiscVReg rs1, s32 simm12);
void LBU(RiscVReg rd, RiscVReg rs1, s32 simm12);
void LH(RiscVReg rd, RiscVReg rs1, s32 simm12);
void LHU(RiscVReg rd, RiscVReg rs1, s32 simm12);
void LWU(RiscVReg rd, RiscVReg rs1, s32 simm12);
void SB(RiscVReg rs2, RiscVReg rs1, s32 simm12);
void SH(RiscVReg rs2, RiscVReg rs1, s32 simm12);
void FLW(RiscVReg rd, RiscVReg rs1, s32 simm12);
void FSW(RiscVReg rs2, RiscVReg rs1, s32 simm12);

void FADD_S(RiscVReg fd, RiscVReg fs1, RiscVReg fs2);
void FSUB_S(RiscVReg fd, RiscVReg fs1, RiscVReg fs2);
void FMUL_S(RiscVReg fd, RiscVReg fs1, RiscVReg fs2);
void FDIV_S(RiscVReg fd, RiscVReg fs1, RiscVReg fs2);
void FMUL_S_RM(RiscVReg fd, RiscVReg fs1, RiscVReg fs2, RiscVRound rm);
void FMADD_S(RiscVReg fd, RiscVReg fs1, RiscVReg fs2, RiscVReg fs3);
void FSQRT_S(RiscVReg fd, RiscVReg fs);
void FMIN_S(RiscVReg fd, RiscVReg fs1, RiscVReg fs2);
void FMAX_S(RiscVReg fd, RiscVReg fs1, RiscVReg fs2);
void FSGNJ_S(RiscVReg fd, RiscVReg fs1, RiscVReg fs2);
void FMV_S(RiscVReg fd, RiscVReg fs);
void FNEG_S(RiscVReg fd, RiscVReg fs);
void FABS_S(RiscVReg fd, RiscVReg fs);

void FEQ_S(RiscVReg rd, RiscVReg fs1, RiscVReg fs2);
void FLT_S(RiscVReg rd, RiscVReg fs1, RiscVReg fs2);
void FLE_S(RiscVReg rd, RiscVReg fs1, RiscVReg fs2);
void FCLASS_S(RiscVReg rd, RiscVReg fs);

void FCVT_W_S(RiscVReg rd, RiscVReg fs, RiscVRound rm);
void FCVT_S_W(RiscVReg fd, RiscVReg rs, RiscVRound rm);
void FMV_X_W(RiscVReg rd, RiscVReg fs);
void FMV_X_D(RiscVReg rd, RiscVReg fs);
void FMV_W_X(RiscVReg fd, RiscVReg rs);
void FSRM(RiscVReg rs);
void FSRMI(RiscVRound rm);

#ifdef __cplusplus
}
#endif

#endif
