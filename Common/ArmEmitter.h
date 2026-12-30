/* Copyright (C) 2003 Dolphin Project.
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
 * Official SVN repository and contact information can be found at
 * http://code.google.com/p/dolphin-emu/ */

/* Writes the instructions of 32-bit ARM (ARMv7 with NEON) to code_ptr (CodeSpace.h). Those of one name with other
 * operands have names of their own:
 *   _R   the offset, the count or the elements are of a register
 *   _TO  a branch to code that is there already
 *   _V   all elements, with their size and type  _E  all elements by one of another register, or one element
 * D0 as the destination of the last ones is 64 bits wide, Q0 is 128. */

#ifndef COMMON_ARMEMITTER_H
#define COMMON_ARMEMITTER_H

#include <stddef.h>
#include <boolean.h>
#include <retro_inline.h>
#include "Common/ArmCommon.h"
#include "Common/CodeSpace.h"
#include "Common/CommonTypes.h"

/* The number, with what kind it is above it */
typedef int ARMReg;
enum
{
	R0 = 0, R1, R2, R3, R4, R5, R6, R7, R8, R9, R10, R11, R12, R13, R14, R15,

	R_IP = R12, R_SP = R13, R_LR = R14, R_PC = R15,
	/* As the last operand of VLD1 and VST1: go on to what's next */
	REG_UPDATE = R13,

	S0 = 0x40, S1, S2, S3, S4, S5, S6, S7, S8, S9, S10, S11, S12, S13, S14, S15,
	S16, S17, S18, S19, S20, S21, S22, S23, S24, S25, S26, S27, S28, S29, S30, S31,

	D0 = 0x80, D1, D2, D3, D4, D5, D6, D7, D8, D9, D10, D11, D12, D13, D14, D15,
	D16, D17, D18, D19, D20, D21, D22, D23, D24, D25, D26, D27, D28, D29, D30, D31,

	Q0 = 0xC0, Q1, Q2, Q3, Q4, Q5, Q6, Q7, Q8, Q9, Q10, Q11, Q12, Q13, Q14, Q15,

	INVALID_REG = -1
};

typedef int ShiftType;
enum
{
	ST_LSL = 0,
	ST_LSR = 1,
	ST_ASR = 2,
	ST_ROR = 3
};

/* The last operand of most, as in the instruction: a register is one as it is. */
typedef u32 Operand2;

/* 0 to 255, turned right by twice the rotation */
#define IMM_ROT(value, rotation) ((1U << 25) | ((u32)(rotation) & 0xF) << 8 | ((u32)(value) & 0xFF))
#define IMM(value) IMM_ROT(value, 0)

/* A register shifted by a constant from 0 to 31, or by a register. By 0 is the register as it is. */
static INLINE Operand2 SHIFT(ARMReg reg, ShiftType type, int shift)
{
	return shift & 31 ? (u32)(shift & 31) << 7 | (u32)type << 5 | (u32)reg : (u32)reg;
}
#define SHIFT_R(reg, type, by) ((u32)(by) << 8 | (u32)(type) << 5 | 0x10 | (u32)(reg))

/* False if there is no such constant. The others say whether it's of the complement or the negation. */
bool TryMakeOperand2(u32 imm, Operand2 *op2);
bool TryMakeOperand2_AllowInverse(u32 imm, Operand2 *op2, bool *inverse);
bool TryMakeOperand2_AllowNegation(s32 imm, Operand2 *op2, bool *negated);
/* For one that surely is one */
Operand2 AssumeMakeOperand2(u32 imm);

/* For VCVT */
#define TO_FLOAT      0
#define TO_INT        1
#define IS_SIGNED     2
#define ROUND_TO_ZERO 4

/* Of elements */
#define I_8        0x01
#define I_16       0x02
#define I_32       0x04
#define I_64       0x08
#define I_SIGNED   0x10
#define I_UNSIGNED 0x20
#define F_32       0x40

typedef int NEONAlignment;
enum
{
	ALIGN_NONE = 0,
	ALIGN_64   = 1,
	ALIGN_128  = 2,
	ALIGN_256  = 3
};

/* An element of a quad register, for VMUL_E and VMLA_E. For floats only Q0 to Q7 have some. */
static INLINE ARMReg QScalar(ARMReg reg, int element) { return D0 + ((element & 1) << 4 | (((reg - Q0) * 2 + (element >> 1)) & 0xF)); }
/* The lower half of a quad register */
static INLINE ARMReg D_0(ARMReg reg) { return reg >= Q0 ? D0 + (reg - Q0) * 2 : reg; }

/* A branch that doesn't know its target yet */
typedef struct
{
	u8 *ptr;
	u32 condition;
} FixupBranch;

/* For the instructions that follow, until it's CC_AL again. Those for NEON have none, nor do B_CC and B_CC_TO. */
void SetCC(CCFlags cond);

const u8 *AlignCode16(void);
const u8 *AlignCodePage(void);
const u8 *NopAlignCode16(void);
/* Before code that was written is run */
void FlushIcacheSection(const u8 *start, const u8 *end);

FixupBranch B(void);
FixupBranch B_CC(CCFlags cond);
void SetJumpTarget(FixupBranch branch);
void B_TO(const void *ptr);
void B_CC_TO(CCFlags cond, const void *ptr);
void BX(ARMReg reg);
void BLX(ARMReg reg);
void BKPT(int number);
/* Takes the register if it's too far. */
void QuickCallFunction(ARMReg scratch, const void *func);

/* Each bit is a register. */
void PUSH(u32 regs);
void POP(u32 regs);
void STMIA(ARMReg base, bool write_back, u32 regs);
void LDMIA(ARMReg base, bool write_back, u32 regs);

void AND(ARMReg Rd, ARMReg Rn, Operand2 op2);
void EOR(ARMReg Rd, ARMReg Rn, Operand2 op2);
void SUB(ARMReg Rd, ARMReg Rn, Operand2 op2);
void SUBS(ARMReg Rd, ARMReg Rn, Operand2 op2);
void RSB(ARMReg Rd, ARMReg Rn, Operand2 op2);
void ADD(ARMReg Rd, ARMReg Rn, Operand2 op2);
void ADC(ARMReg Rd, ARMReg Rn, Operand2 op2);
void SBC(ARMReg Rd, ARMReg Rn, Operand2 op2);
void ORR(ARMReg Rd, ARMReg Rn, Operand2 op2);
void BIC(ARMReg Rd, ARMReg Rn, Operand2 op2);
void TST(ARMReg Rn, Operand2 op2);
void CMP(ARMReg Rn, Operand2 op2);
void CMN(ARMReg Rn, Operand2 op2);
void MOV(ARMReg Rd, Operand2 op2);
void MVN(ARMReg Rd, Operand2 op2);
void MVNS(ARMReg Rd, Operand2 op2);

/* LSR_R is by a register. */
void LSL(ARMReg Rd, ARMReg Rm, int shift);
void LSR(ARMReg Rd, ARMReg Rm, int shift);
void LSR_R(ARMReg Rd, ARMReg Rm, ARMReg Rs);

void UBFX(ARMReg Rd, ARMReg Rn, int lsb, int width);
void BFI(ARMReg Rd, ARMReg Rn, int lsb, int width);
void SXTB(ARMReg Rd, ARMReg Rm);
void SXTH(ARMReg Rd, ARMReg Rm);
void CLZ(ARMReg Rd, ARMReg Rm);
void RBIT(ARMReg Rd, ARMReg Rm);
void REV(ARMReg Rd, ARMReg Rm);
void REV16(ARMReg Rd, ARMReg Rm);

void MUL(ARMReg Rd, ARMReg Rn, ARMReg Rm);
void UMULL(ARMReg RdLo, ARMReg RdHi, ARMReg Rn, ARMReg Rm);
void SMULL(ARMReg RdLo, ARMReg RdHi, ARMReg Rn, ARMReg Rm);
void UMLAL(ARMReg RdLo, ARMReg RdHi, ARMReg Rn, ARMReg Rm);
void SMLAL(ARMReg RdLo, ARMReg RdHi, ARMReg Rn, ARMReg Rm);
/* Only with cpu_info.bIDIVa */
void UDIV(ARMReg Rd, ARMReg Rn, ARMReg Rm);
void SDIV(ARMReg Rd, ARMReg Rn, ARMReg Rm);

/* The flags */
void MRS(ARMReg Rd);
void MSR(ARMReg Rm);

/* The offset is from -4095 to 4095, for the halves and LDRSB from -255 to 255. */
void LDR(ARMReg Rt, ARMReg Rn, int offset);
void LDRB(ARMReg Rt, ARMReg Rn, int offset);
void LDRH(ARMReg Rt, ARMReg Rn, int offset);
void LDRSB(ARMReg Rt, ARMReg Rn, int offset);
void LDRSH(ARMReg Rt, ARMReg Rn, int offset);
void STR(ARMReg Rt, ARMReg Rn, int offset);
void STRB(ARMReg Rt, ARMReg Rn, int offset);
void STRH(ARMReg Rt, ARMReg Rn, int offset);
/* It is of a register, which only those of the first two and STR and STRB can shift. */
void LDR_R(ARMReg Rt, ARMReg Rn, Operand2 offset);
void LDRB_R(ARMReg Rt, ARMReg Rn, Operand2 offset);
void LDRH_R(ARMReg Rt, ARMReg Rn, ARMReg offset);
void LDRSB_R(ARMReg Rt, ARMReg Rn, ARMReg offset);
void LDRSH_R(ARMReg Rt, ARMReg Rn, ARMReg offset);
void STR_R(ARMReg Rt, ARMReg Rn, Operand2 offset);
void STRB_R(ARMReg Rt, ARMReg Rn, Operand2 offset);
void STRH_R(ARMReg Rt, ARMReg Rn, ARMReg offset);
void PLD(ARMReg Rn, int offset);

/* Any constant, in as few instructions as it takes */
void MOVI2R(ARMReg Rd, u32 imm);
void MOVP2R(ARMReg Rd, const void *ptr);
void MOVI2FR(ARMReg Rd, float value, bool negate);
void ADDI2R(ARMReg Rd, ARMReg Rn, u32 imm, ARMReg scratch);
void ANDI2R(ARMReg Rd, ARMReg Rn, u32 imm, ARMReg scratch);
void ORI2R(ARMReg Rd, ARMReg Rn, u32 imm, ARMReg scratch);
void CMPI2R(ARMReg Rn, u32 imm, ARMReg scratch);
/* False, and nothing written, if that takes too many */
bool TryADDI2R(ARMReg Rd, ARMReg Rn, u32 imm);
bool TrySUBI2R(ARMReg Rd, ARMReg Rn, u32 imm);
bool TryANDI2R(ARMReg Rd, ARMReg Rn, u32 imm);
bool TryORI2R(ARMReg Rd, ARMReg Rn, u32 imm);
bool TryEORI2R(ARMReg Rd, ARMReg Rn, u32 imm);
bool TryCMPI2R(ARMReg Rn, u32 imm);

/* Floats, and doubles where the registers are ones */

/* Between any two registers of one size, and one for integers and one for floats */
void VMOV(ARMReg Vd, ARMReg Vm);
void VABS(ARMReg Vd, ARMReg Vm);
void VNEG(ARMReg Vd, ARMReg Vm);
void VSQRT(ARMReg Vd, ARMReg Vm);
void VADD(ARMReg Vd, ARMReg Vn, ARMReg Vm);
void VSUB(ARMReg Vd, ARMReg Vn, ARMReg Vm);
void VMUL(ARMReg Vd, ARMReg Vn, ARMReg Vm);
void VNMUL(ARMReg Vd, ARMReg Vn, ARMReg Vm);
void VDIV(ARMReg Vd, ARMReg Vn, ARMReg Vm);
/* Vd + Vn * Vm and Vd - Vn * Vm, which are rounded twice */
void VMLA(ARMReg Vd, ARMReg Vn, ARMReg Vm);
void VMLS(ARMReg Vd, ARMReg Vn, ARMReg Vm);
void VCMP(ARMReg Vd, ARMReg Vm);
void VCMP_0(ARMReg Vd);
/* Of single registers: TO_INT and so on */
void VCVT(ARMReg Sd, ARMReg Sm, int flags);
void MOVI2F(ARMReg Vd, float value, ARMReg scratch, bool negate);
void MOVIU2F(ARMReg Vd, u32 bits, ARMReg scratch);
void VMRS_APSR(void);
void VMRS(ARMReg Rt);
void VMSR(ARMReg Rt);

/* The offset is a multiple of 4 from -1020 to 1020. */
void VLDR(ARMReg Vd, ARMReg Rn, int offset);
void VSTR(ARMReg Vd, ARMReg Rn, int offset);
/* That many registers from the first one on, S or D */
void VLDMIA(ARMReg Rn, bool write_back, ARMReg first, int count);
void VSTMIA(ARMReg Rn, bool write_back, ARMReg first, int count);
void VPUSH(ARMReg first, int count);
void VPOP(ARMReg first, int count);

/* NEON */

void VAND(ARMReg Vd, ARMReg Vn, ARMReg Vm);
void VORR(ARMReg Vd, ARMReg Vn, ARMReg Vm);
void VEOR(ARMReg Vd, ARMReg Vn, ARMReg Vm);
void VADD_V(u32 size, ARMReg Vd, ARMReg Vn, ARMReg Vm);
void VMUL_V(u32 size, ARMReg Vd, ARMReg Vn, ARMReg Vm);
void VMLA_V(u32 size, ARMReg Vd, ARMReg Vn, ARMReg Vm);
/* Rounded once, of floats, and only with cpu_info.bVFPv4 */
void VFMA_V(ARMReg Vd, ARMReg Vn, ARMReg Vm);
/* Of floats: an element of QScalar() */
void VMUL_E(ARMReg Vd, ARMReg Vn, ARMReg Vm);
void VMLA_E(ARMReg Vd, ARMReg Vn, ARMReg Vm);
void VCLT_V(u32 size, ARMReg Vd, ARMReg Vn, ARMReg Vm);

/* VSHL_R is by the elements of a register, to the right by negative ones. */
void VSHL_V(u32 size, ARMReg Vd, ARMReg Vm, int shift);
void VSHL_R(u32 size, ARMReg Vd, ARMReg Vm, ARMReg Vn);
void VSHR_V(u32 size, ARMReg Vd, ARMReg Vm, int shift);
/* From elements of that size to those twice as wide */
void VSHLL(u32 size, ARMReg Vd, ARMReg Vm, int shift);
void VMOVL(u32 size, ARMReg Vd, ARMReg Vm);
/* From elements of that size to those half as wide */
void VSHRN(u32 size, ARMReg Vd, ARMReg Vm, int shift);
void VMOVN(u32 size, ARMReg Vd, ARMReg Vm);
void VQMOVN(u32 size, ARMReg Vd, ARMReg Vm);
/* To I_32 or to F_32, with whether the integers are I_SIGNED */
void VCVT_V(u32 size, ARMReg Vd, ARMReg Vm);
void VCVTF32F16(ARMReg Qd, ARMReg Dm);

/* From an integer register, or an element of a double one, to all */
void VDUP(u32 size, ARMReg Vd, ARMReg Rt);
void VDUP_E(u32 size, ARMReg Vd, ARMReg Dm, int element);
/* All floats: one with an exponent from -3 to 4 and 4 bits of mantissa, or whose lower 24 bits are 0 */
void VMOV_I(ARMReg Vd, float value);
/* Two integer registers to a double one */
void VMOV_R(ARMReg Dm, ARMReg Rt, ARMReg Rt2);

/* Rm is added to Rn afterwards, unless it is R_PC. */
void VLD1(u32 size, ARMReg Vd, ARMReg Rn, int count, NEONAlignment align, ARMReg Rm);
void VST1(u32 size, ARMReg Vd, ARMReg Rn, int count, NEONAlignment align, ARMReg Rm);
void VLD1_lane(u32 size, ARMReg Vd, ARMReg Rn, int lane, bool aligned, ARMReg Rm);
void VST1_lane(u32 size, ARMReg Vd, ARMReg Rn, int lane, bool aligned, ARMReg Rm);
void VLD1_all_lanes(u32 size, ARMReg Vd, ARMReg Rn, bool aligned, ARMReg Rm);

#endif
