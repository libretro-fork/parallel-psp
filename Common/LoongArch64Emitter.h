/* Copyright (c) 2025- PPSSPP Project.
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

/* Writes LoongArch's instructions where code_ptr is (CodeSpace.h): those that the recompiler and the vertex decoders use. */

#ifndef COMMON_LOONGARCH64_EMITTER_H
#define COMMON_LOONGARCH64_EMITTER_H

#include "Common/CodeSpace.h"

typedef int LoongArch64Reg;
enum
{
	R0 = 0x00, R1, R2, R3, R4, R5, R6, R7,
	R8, R9, R10, R11, R12, R13, R14, R15,
	R16, R17, R18, R19, R20, R21, R22, R23,
	R24, R25, R26, R27, R28, R29, R30, R31,

	R_ZERO = 0,
	R_RA = 1,
	R_SP = 3,

	F0 = 0x20, F1, F2, F3, F4, F5, F6, F7,
	F8, F9, F10, F11, F12, F13, F14, F15,
	F16, F17, F18, F19, F20, F21, F22, F23,
	F24, F25, F26, F27, F28, F29, F30, F31,

	/* The low half of V0 is F0, and so on. */
	V0 = 0x40, V1, V2, V3, V4, V5, V6, V7,
	V8, V9, V10, V11, V12, V13, V14, V15,
	V16, V17, V18, V19, V20, V21, V22, V23,
	V24, V25, V26, V27, V28, V29, V30, V31,

	INVALID_REG = -1
};

typedef int LoongArch64CFR;
enum
{
	FCC0 = 0, FCC1, FCC2, FCC3, FCC4, FCC5, FCC6, FCC7
};

typedef int LoongArch64FCSR;
enum
{
	/* The others are parts of the first. */
	FCSR0 = 0, FCSR1, FCSR2, FCSR3
};

/* FCMP_COND_S. Those that begin with S raise an exception for any NaN. */
typedef int LoongArch64Fcond;
enum
{
	FCOND_CAF = 0x0,
	FCOND_CUN = 0x8,
	FCOND_CEQ = 0x4,
	FCOND_CUEQ = 0xC,
	FCOND_CLT = 0x2,
	FCOND_CULT = 0xA,
	FCOND_CLE = 0x6,
	FCOND_CULE = 0xE,
	FCOND_CNE = 0x10,
	FCOND_COR = 0x14,
	FCOND_CUNE = 0x18,
	FCOND_SLT = 0x3,
	FCOND_SLE = 0x7
};

static INLINE LoongArch64Reg DecodeReg(LoongArch64Reg reg) { return reg & 0x1F; }
static INLINE bool IsGPR(LoongArch64Reg reg) { return (reg & ~0x1F) == 0; }
static INLINE LoongArch64Reg EncodeRegToV(LoongArch64Reg reg) { return DecodeReg(reg) + V0; }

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

FixupBranch B(void);
FixupBranch BEQ(LoongArch64Reg rj, LoongArch64Reg rd);
FixupBranch BNE(LoongArch64Reg rj, LoongArch64Reg rd);
FixupBranch BLT(LoongArch64Reg rj, LoongArch64Reg rd);
FixupBranch BGE(LoongArch64Reg rj, LoongArch64Reg rd);
FixupBranch BLTU(LoongArch64Reg rj, LoongArch64Reg rd);
FixupBranch BEQZ(LoongArch64Reg rj);
FixupBranch BNEZ(LoongArch64Reg rj);
/* It goes here. */
void SetJumpTarget(FixupBranch branch);

void B_TO(const void *dst);
void BLT_TO(LoongArch64Reg rj, LoongArch64Reg rd, const void *dst);
void BGE_TO(LoongArch64Reg rj, LoongArch64Reg rd, const void *dst);
void BEQZ_TO(LoongArch64Reg rj, const void *dst);
void BNEZ_TO(LoongArch64Reg rj, const void *dst);
/* Of BLT_TO() and BGE_TO(), and of BEQZ_TO() and BNEZ_TO() */
bool BranchInRange(const void *dst);
bool BranchZeroInRange(const void *dst);
void JR(LoongArch64Reg rj);
void RET(void);
/* scratchreg is used if it's too far away. */
void QuickJ(LoongArch64Reg scratchreg, const void *dst);
void QuickCallFunction(const void *func, LoongArch64Reg scratchreg);

/* All 64 bits */
void LI(LoongArch64Reg rd, u64 value);
void LI_PTR(LoongArch64Reg rd, const volatile void *ptr);
void LI_FLOAT(LoongArch64Reg rd, float value);
void QuickFLI(LoongArch64Reg fd, float value, LoongArch64Reg scratchreg);
void MOVE(LoongArch64Reg rd, LoongArch64Reg rj);

void ADD_W(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void ADD_D(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void SUB_W(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void SUB_D(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void ADDI_W(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12);
void ADDI_D(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12);
void SLT(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void SLTU(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void SLTI(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12);
void SLTUI(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12);
void AND(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void OR(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void XOR(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void ANDN(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void ORN(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void ANDI(LoongArch64Reg rd, LoongArch64Reg rj, u16 ui12);
void ORI(LoongArch64Reg rd, LoongArch64Reg rj, u16 ui12);
void XORI(LoongArch64Reg rd, LoongArch64Reg rj, u16 ui12);

void MUL_D(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void MULW_D_WU(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void DIV_W(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void MOD_W(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void DIV_WU(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void MOD_WU(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);

void SLL_W(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void SRL_W(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void SRA_W(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void ROTR_W(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk);
void SLLI_W(LoongArch64Reg rd, LoongArch64Reg rj, u8 ui5);
void SRLI_W(LoongArch64Reg rd, LoongArch64Reg rj, u8 ui5);
void SRAI_W(LoongArch64Reg rd, LoongArch64Reg rj, u8 ui5);
void ROTRI_W(LoongArch64Reg rd, LoongArch64Reg rj, u8 ui5);
void SLLI_D(LoongArch64Reg rd, LoongArch64Reg rj, u8 ui6);
void SRLI_D(LoongArch64Reg rd, LoongArch64Reg rj, u8 ui6);
void SRAI_D(LoongArch64Reg rd, LoongArch64Reg rj, u8 ui6);
void EXT_W_B(LoongArch64Reg rd, LoongArch64Reg rj);
void EXT_W_H(LoongArch64Reg rd, LoongArch64Reg rj);
void CLZ_W(LoongArch64Reg rd, LoongArch64Reg rj);
void REVB_2H(LoongArch64Reg rd, LoongArch64Reg rj);
void REVB_2W(LoongArch64Reg rd, LoongArch64Reg rj);
void BITREV_W(LoongArch64Reg rd, LoongArch64Reg rj);
void BSTRINS_D(LoongArch64Reg rd, LoongArch64Reg rj, u8 msbd, u8 lsbd);
void BSTRPICK_D(LoongArch64Reg rd, LoongArch64Reg rj, u8 msbd, u8 lsbd);

void LD_B(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12);
void LD_H(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12);
void LD_W(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12);
void LD_D(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12);
void LD_BU(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12);
void LD_HU(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12);
void LD_WU(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12);
void ST_B(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12);
void ST_H(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12);
void ST_W(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12);
void ST_D(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12);

void FADD_S(LoongArch64Reg fd, LoongArch64Reg fj, LoongArch64Reg fk);
void FSUB_S(LoongArch64Reg fd, LoongArch64Reg fj, LoongArch64Reg fk);
void FMUL_S(LoongArch64Reg fd, LoongArch64Reg fj, LoongArch64Reg fk);
void FDIV_S(LoongArch64Reg fd, LoongArch64Reg fj, LoongArch64Reg fk);
void FMADD_S(LoongArch64Reg fd, LoongArch64Reg fj, LoongArch64Reg fk, LoongArch64Reg fa);
void FMAX_S(LoongArch64Reg fd, LoongArch64Reg fj, LoongArch64Reg fk);
void FMIN_S(LoongArch64Reg fd, LoongArch64Reg fj, LoongArch64Reg fk);
void FABS_S(LoongArch64Reg fd, LoongArch64Reg fj);
void FNEG_S(LoongArch64Reg fd, LoongArch64Reg fj);
void FSQRT_S(LoongArch64Reg fd, LoongArch64Reg fj);
void FCLASS_S(LoongArch64Reg fd, LoongArch64Reg fj);
void FCMP_COND_S(LoongArch64CFR cd, LoongArch64Reg fj, LoongArch64Reg fk, LoongArch64Fcond cond);
void FFINT_S_W(LoongArch64Reg fd, LoongArch64Reg fj);
void FTINT_W_S(LoongArch64Reg fd, LoongArch64Reg fj);
void FTINTRM_W_S(LoongArch64Reg fd, LoongArch64Reg fj);
void FTINTRP_W_S(LoongArch64Reg fd, LoongArch64Reg fj);
void FTINTRZ_W_S(LoongArch64Reg fd, LoongArch64Reg fj);
void FTINTRNE_W_S(LoongArch64Reg fd, LoongArch64Reg fj);
void FMOV_S(LoongArch64Reg fd, LoongArch64Reg fj);
void FSEL(LoongArch64Reg fd, LoongArch64Reg fj, LoongArch64Reg fk, LoongArch64CFR ca);
void MOVGR2FR_W(LoongArch64Reg fd, LoongArch64Reg rj);
void MOVFR2GR_S(LoongArch64Reg rd, LoongArch64Reg fj);
void MOVFR2GR_D(LoongArch64Reg rd, LoongArch64Reg fj);
void MOVGR2FCSR(LoongArch64FCSR fcsr, LoongArch64Reg rj);
void MOVCF2GR(LoongArch64Reg rd, LoongArch64CFR cj);

void FLD_S(LoongArch64Reg fd, LoongArch64Reg rj, s16 si12);
void FLD_D(LoongArch64Reg fd, LoongArch64Reg rj, s16 si12);
void FST_S(LoongArch64Reg fd, LoongArch64Reg rj, s16 si12);
void FST_D(LoongArch64Reg fd, LoongArch64Reg rj, s16 si12);

void VFMADD_S(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk, LoongArch64Reg va);
void VLD(LoongArch64Reg vd, LoongArch64Reg rj, s16 si12);
void VST(LoongArch64Reg vd, LoongArch64Reg rj, s16 si12);
void VLDREPL_W(LoongArch64Reg vd, LoongArch64Reg rj, s16 si10);
void VMAX_W(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk);
void VILVL_W(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk);
void VILVL_D(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk);
void VPICKEV_B(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk);
void VPICKEV_W(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk);
void VPICKOD_W(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk);
void VAND_V(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk);
void VOR_V(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk);
void VXOR_V(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk);
void VORN_V(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk);
void VFADD_S(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk);
void VFSUB_S(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk);
void VFMUL_S(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk);
void VFDIV_S(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk);
void VFFINT_S_W(LoongArch64Reg vd, LoongArch64Reg vj);
void VFTINTRZ_W_S(LoongArch64Reg vd, LoongArch64Reg vj);
void VREPLGR2VR_W(LoongArch64Reg vd, LoongArch64Reg rj);
void VREPLGR2VR_D(LoongArch64Reg vd, LoongArch64Reg rj);
void VINSGR2VR_W(LoongArch64Reg vd, LoongArch64Reg rj, u8 ui2);
void VINSGR2VR_D(LoongArch64Reg vd, LoongArch64Reg rj, u8 ui1);
void VPICKVE2GR_WU(LoongArch64Reg rd, LoongArch64Reg vj, u8 ui2);
void VREPLVEI_W(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui2);
void VSLLWIL_H_B(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui3);
void VSLLWIL_W_H(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui4);
void VSLLWIL_HU_BU(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui3);
void VSLLWIL_WU_HU(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui4);
void VBITCLRI_W(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui5);
void VBITREVI_W(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui5);
void VSLLI_W(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui5);
void VSRLI_W(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui5);
void VSSRANI_H_W(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui5);
void VSSRANI_BU_H(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui4);
void VEXTRINS_D(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui8);
void VEXTRINS_W(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui8);
void VSHUF4I_W(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui8);

#ifdef __cplusplus
}
#endif

#endif
