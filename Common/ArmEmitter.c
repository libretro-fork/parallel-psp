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

#include <retro_posix_source.h>
#include "ppsspp_config.h"

#include <string.h>
#if defined(__APPLE__)
#include <libkern/OSCacheControl.h>
#elif defined(_WIN32)
#include "Common/CommonWindows.h"
#endif

#include "Common/ArmEmitter.h"
#include "Common/LogC.h"
#include "Common/MemoryUtil.h"

/* The numbers of registers, where instructions have them */
#define RD(reg) ((u32)(reg) << 12)
#define RN(reg) ((u32)(reg) << 16)
#define RS(reg) ((u32)(reg) << 8)

#define IS_QUAD(reg)   ((reg) >= Q0)
#define QUAD(reg)      (IS_QUAD(reg) ? 0x40U : 0U)
#define UNSIGNED(size) ((size) & I_UNSIGNED ? 0x01000000U : 0U)

/* Of the instructions that may have one, in the upper 4 bits */
static u32 condition = 0xE0000000;

/* With the condition */
static void op32(u32 value) { code_write32(condition | value); }

void SetCC(CCFlags cond) { condition = (u32)cond << 28; }

/* Where the next one goes */

static const u8 *align_code(int size, u32 op)
{
	while ((uintptr_t)code_ptr & (size - 1))
		code_write32(op);
	return code_ptr;
}

const u8 *AlignCode16(void) { return align_code(16, 0xE1200070); }
const u8 *AlignCodePage(void) { return align_code(GetMemoryProtectPageSize(), 0xE1200070); }
const u8 *NopAlignCode16(void) { return align_code(16, 0xE320F000); }

void FlushIcacheSection(const u8 *start, const u8 *end)
{
#if defined(__APPLE__)
	sys_cache_control(kCacheFunctionPrepareForExecution, (void *)start, end - start);
#elif defined(_WIN32)
	FlushInstructionCache(GetCurrentProcess(), start, end - start);
#elif PPSSPP_ARCH(ARM)
	__builtin___clear_cache((char *)start, (char *)end);
#else
	(void)start;
	(void)end;
#endif
}

/* Branches */

static u32 distance_to(const u8 *from, const void *to) { return ((u32)((uintptr_t)to - (uintptr_t)from - 8) >> 2) & 0x00FFFFFF; }

FixupBranch B(void)
{
	FixupBranch branch;

	branch.ptr       = code_ptr;
	branch.condition = condition;
	op32(0x01A00000);
	return branch;
}

FixupBranch B_CC(CCFlags cond)
{
	FixupBranch branch = B();

	branch.condition = (u32)cond << 28;
	return branch;
}

void SetJumpTarget(FixupBranch branch)
{
	const u32 op = branch.condition | 0x0A000000 | distance_to(branch.ptr, code_ptr);

	memcpy(branch.ptr + code_writable, &op, sizeof(op));
}

void B_TO(const void *ptr) { op32(0x0A000000 | distance_to(code_ptr, ptr)); }
void B_CC_TO(CCFlags cond, const void *ptr) { code_write32((u32)cond << 28 | 0x0A000000 | distance_to(code_ptr, ptr)); }
void BX(ARMReg reg) { op32(0x012FFF10 | reg); }
void BLX(ARMReg reg) { op32(0x012FFF30 | reg); }
void BKPT(int number) { op32(0x01200070 | (number << 4 & 0x000FFF00) | (number & 0xF)); }

void QuickCallFunction(ARMReg scratch, const void *func)
{
	const ptrdiff_t distance = (const u8 *)func - (code_ptr + 8);

	if (distance > -0x2000000 && distance < 0x2000000)
		op32(0x0B000000 | distance_to(code_ptr, func));
	else
	{
		MOVP2R(scratch, func);
		BLX(scratch);
	}
}

/* Several registers */

void PUSH(u32 regs) { op32(0x092D0000 | regs); }
void POP(u32 regs) { op32(0x08BD0000 | regs); }
void STMIA(ARMReg base, bool write_back, u32 regs) { op32(0x08800000 | (write_back ? 1U << 21 : 0) | RN(base) | regs); }
void LDMIA(ARMReg base, bool write_back, u32 regs) { op32(0x08900000 | (write_back ? 1U << 21 : 0) | RN(base) | regs); }

/* Arithmetic */

void AND(ARMReg Rd, ARMReg Rn, Operand2 op2) { op32(0x00000000 | RN(Rn) | RD(Rd) | op2); }
void EOR(ARMReg Rd, ARMReg Rn, Operand2 op2) { op32(0x00200000 | RN(Rn) | RD(Rd) | op2); }
void SUB(ARMReg Rd, ARMReg Rn, Operand2 op2) { op32(0x00400000 | RN(Rn) | RD(Rd) | op2); }
void SUBS(ARMReg Rd, ARMReg Rn, Operand2 op2) { op32(0x00500000 | RN(Rn) | RD(Rd) | op2); }
void RSB(ARMReg Rd, ARMReg Rn, Operand2 op2) { op32(0x00600000 | RN(Rn) | RD(Rd) | op2); }
void ADD(ARMReg Rd, ARMReg Rn, Operand2 op2) { op32(0x00800000 | RN(Rn) | RD(Rd) | op2); }
void ADC(ARMReg Rd, ARMReg Rn, Operand2 op2) { op32(0x00A00000 | RN(Rn) | RD(Rd) | op2); }
void SBC(ARMReg Rd, ARMReg Rn, Operand2 op2) { op32(0x00C00000 | RN(Rn) | RD(Rd) | op2); }
void ORR(ARMReg Rd, ARMReg Rn, Operand2 op2) { op32(0x01800000 | RN(Rn) | RD(Rd) | op2); }
void BIC(ARMReg Rd, ARMReg Rn, Operand2 op2) { op32(0x01C00000 | RN(Rn) | RD(Rd) | op2); }
void TST(ARMReg Rn, Operand2 op2) { op32(0x01100000 | RN(Rn) | op2); }
void CMP(ARMReg Rn, Operand2 op2) { op32(0x01500000 | RN(Rn) | op2); }
void CMN(ARMReg Rn, Operand2 op2) { op32(0x01700000 | RN(Rn) | op2); }
void MOV(ARMReg Rd, Operand2 op2) { op32(0x01A00000 | RD(Rd) | op2); }
void MVN(ARMReg Rd, Operand2 op2) { op32(0x01E00000 | RD(Rd) | op2); }
void MVNS(ARMReg Rd, Operand2 op2) { op32(0x01F00000 | RD(Rd) | op2); }

/* A logical one to the right by 0 would be by 32. */
void LSL(ARMReg Rd, ARMReg Rm, int shift) { MOV(Rd, SHIFT(Rm, ST_LSL, shift)); }
void LSR(ARMReg Rd, ARMReg Rm, int shift) { MOV(Rd, SHIFT(Rm, ST_LSR, shift)); }
void LSR_R(ARMReg Rd, ARMReg Rm, ARMReg Rs) { MOV(Rd, SHIFT_R(Rm, ST_LSR, Rs)); }

void UBFX(ARMReg Rd, ARMReg Rn, int lsb, int width) { op32(0x07E00050 | (u32)(width - 1) << 16 | RD(Rd) | (u32)lsb << 7 | Rn); }
void SXTB(ARMReg Rd, ARMReg Rm) { op32(0x06AF0070 | RD(Rd) | Rm); }
void SXTH(ARMReg Rd, ARMReg Rm) { op32(0x06BF0070 | RD(Rd) | Rm); }
void CLZ(ARMReg Rd, ARMReg Rm) { op32(0x016F0F10 | RD(Rd) | Rm); }
void RBIT(ARMReg Rd, ARMReg Rm) { op32(0x06FF0F30 | RD(Rd) | Rm); }
void REV(ARMReg Rd, ARMReg Rm) { op32(0x06BF0F30 | RD(Rd) | Rm); }
void REV16(ARMReg Rd, ARMReg Rm) { op32(0x06BF0FB0 | RD(Rd) | Rm); }

void BFI(ARMReg Rd, ARMReg Rn, int lsb, int width)
{
	const int msb = lsb + width - 1;

	op32(0x07C00010 | (u32)(msb > 31 ? 31 : msb) << 16 | RD(Rd) | (u32)lsb << 7 | Rn);
}

void MUL(ARMReg Rd, ARMReg Rn, ARMReg Rm) { op32(0x00000090 | RN(Rd) | RS(Rn) | Rm); }
void UMULL(ARMReg RdLo, ARMReg RdHi, ARMReg Rn, ARMReg Rm) { op32(0x00800090 | RN(RdHi) | RD(RdLo) | RS(Rm) | Rn); }
void SMULL(ARMReg RdLo, ARMReg RdHi, ARMReg Rn, ARMReg Rm) { op32(0x00C00090 | RN(RdHi) | RD(RdLo) | RS(Rm) | Rn); }
void UMLAL(ARMReg RdLo, ARMReg RdHi, ARMReg Rn, ARMReg Rm) { op32(0x00A00090 | RN(RdHi) | RD(RdLo) | RS(Rm) | Rn); }
void SMLAL(ARMReg RdLo, ARMReg RdHi, ARMReg Rn, ARMReg Rm) { op32(0x00E00090 | RN(RdHi) | RD(RdLo) | RS(Rm) | Rn); }
void UDIV(ARMReg Rd, ARMReg Rn, ARMReg Rm) { op32(0x0730F010 | RN(Rd) | RS(Rm) | Rn); }
void SDIV(ARMReg Rd, ARMReg Rn, ARMReg Rm) { op32(0x0710F010 | RN(Rd) | RS(Rm) | Rn); }

void MRS(ARMReg Rd) { op32(0x010F0000 | RD(Rd)); }
void MSR(ARMReg Rm) { op32(0x0128F000 | Rm); }

/* Loads and stores */

static void load_store(u32 op, ARMReg Rt, ARMReg Rn, int offset)
{
	op32(0x05000000 | op | (offset >= 0 ? (1U << 23) | (u32)offset : (u32)-offset) | RN(Rn) | RD(Rt));
}

static void load_store_half(u32 op, ARMReg Rt, ARMReg Rn, int offset)
{
	const u32 distance = (u32)(offset >= 0 ? offset : -offset);

	op32(0x01400090 | op | (offset >= 0 ? 1U << 23 : 0) | (distance & 0xF0) << 4 | (distance & 0xF) | RN(Rn) | RD(Rt));
}

void LDR(ARMReg Rt, ARMReg Rn, int offset) { load_store(0x00100000, Rt, Rn, offset); }
void LDRB(ARMReg Rt, ARMReg Rn, int offset) { load_store(0x00500000, Rt, Rn, offset); }
void STR(ARMReg Rt, ARMReg Rn, int offset) { load_store(0x00000000, Rt, Rn, offset); }
void STRB(ARMReg Rt, ARMReg Rn, int offset) { load_store(0x00400000, Rt, Rn, offset); }
void LDRH(ARMReg Rt, ARMReg Rn, int offset) { load_store_half(0x00100020, Rt, Rn, offset); }
void LDRSB(ARMReg Rt, ARMReg Rn, int offset) { load_store_half(0x00100040, Rt, Rn, offset); }
void LDRSH(ARMReg Rt, ARMReg Rn, int offset) { load_store_half(0x00100060, Rt, Rn, offset); }
void STRH(ARMReg Rt, ARMReg Rn, int offset) { load_store_half(0x00000020, Rt, Rn, offset); }

void LDR_R(ARMReg Rt, ARMReg Rn, Operand2 offset) { op32(0x07900000 | RN(Rn) | RD(Rt) | offset); }
void LDRB_R(ARMReg Rt, ARMReg Rn, Operand2 offset) { op32(0x07D00000 | RN(Rn) | RD(Rt) | offset); }
void STR_R(ARMReg Rt, ARMReg Rn, Operand2 offset) { op32(0x07800000 | RN(Rn) | RD(Rt) | offset); }
void STRB_R(ARMReg Rt, ARMReg Rn, Operand2 offset) { op32(0x07C00000 | RN(Rn) | RD(Rt) | offset); }
void LDRH_R(ARMReg Rt, ARMReg Rn, ARMReg offset) { op32(0x019000B0 | RN(Rn) | RD(Rt) | offset); }
void LDRSB_R(ARMReg Rt, ARMReg Rn, ARMReg offset) { op32(0x019000D0 | RN(Rn) | RD(Rt) | offset); }
void LDRSH_R(ARMReg Rt, ARMReg Rn, ARMReg offset) { op32(0x019000F0 | RN(Rn) | RD(Rt) | offset); }
void STRH_R(ARMReg Rt, ARMReg Rn, ARMReg offset) { op32(0x018000B0 | RN(Rn) | RD(Rt) | offset); }

void PLD(ARMReg Rn, int offset) { code_write32(0xF550F000 | (offset >= 0 ? (1U << 23) | (u32)offset : (u32)-offset) | RN(Rn)); }

/* Constants */

static u32 rotate_right(u32 value, int amount) { return amount ? value >> amount | value << (32 - amount) : value; }

bool TryMakeOperand2(u32 imm, Operand2 *op2)
{
	int i;

	for (i = 0; i < 16; i++)
	{
		const u32 value = rotate_right(imm, (32 - i * 2) & 31);

		if (value <= 0xFF)
		{
			*op2 = IMM_ROT(value, i);
			return true;
		}
	}
	return false;
}

bool TryMakeOperand2_AllowInverse(u32 imm, Operand2 *op2, bool *inverse)
{
	*inverse = !TryMakeOperand2(imm, op2);
	return !*inverse || TryMakeOperand2(~imm, op2);
}

bool TryMakeOperand2_AllowNegation(s32 imm, Operand2 *op2, bool *negated)
{
	*negated = !TryMakeOperand2((u32)imm, op2);
	return !*negated || TryMakeOperand2(0 - (u32)imm, op2);
}

Operand2 AssumeMakeOperand2(u32 imm)
{
	Operand2 op2 = IMM(0);

	if (!TryMakeOperand2(imm, &op2))
		ERROR_LOG(LOG_JIT, "Could not make assumed Operand2.");
	return op2;
}

void MOVI2R(ARMReg Rd, u32 imm)
{
	Operand2 op2;
	bool inverse;

	if (TryMakeOperand2_AllowInverse(imm, &op2, &inverse))
	{
		if (inverse)
			MVN(Rd, op2);
		else
			MOV(Rd, op2);
		return;
	}
	/* MOVW and MOVT */
	op32(0x03000000 | RD(Rd) | (imm & 0xF000) << 4 | (imm & 0xFFF));
	if (imm >> 16)
		op32(0x03400000 | RD(Rd) | (imm >> 28) << 16 | (imm >> 16 & 0xFFF));
}

void MOVP2R(ARMReg Rd, const void *ptr) { MOVI2R(Rd, (u32)(uintptr_t)ptr); }

static u32 float_bits(float value, bool negate)
{
	u32 bits;

	memcpy(&bits, &value, sizeof(bits));
	return negate ? bits ^ 0x80000000 : bits;
}

void MOVI2FR(ARMReg Rd, float value, bool negate) { MOVI2R(Rd, float_bits(value, negate)); }

void ADDI2R(ARMReg Rd, ARMReg Rn, u32 imm, ARMReg scratch)
{
	if (!TryADDI2R(Rd, Rn, imm))
	{
		MOVI2R(scratch, imm);
		ADD(Rd, Rn, scratch);
	}
}

void ANDI2R(ARMReg Rd, ARMReg Rn, u32 imm, ARMReg scratch)
{
	if (!TryANDI2R(Rd, Rn, imm))
	{
		MOVI2R(scratch, imm);
		AND(Rd, Rn, scratch);
	}
}

void ORI2R(ARMReg Rd, ARMReg Rn, u32 imm, ARMReg scratch)
{
	if (!TryORI2R(Rd, Rn, imm))
	{
		MOVI2R(scratch, imm);
		ORR(Rd, Rn, scratch);
	}
}

void CMPI2R(ARMReg Rn, u32 imm, ARMReg scratch)
{
	if (!TryCMPI2R(Rn, imm))
	{
		MOVI2R(scratch, imm);
		CMP(Rn, scratch);
	}
}

bool TryADDI2R(ARMReg Rd, ARMReg Rn, u32 imm)
{
	const u32 minus = 0 - imm;
	Operand2 op2;
	bool negated;

	if (imm == 0)
	{
		if (Rd != Rn)
			MOV(Rd, Rn);
	}
	else if (TryMakeOperand2_AllowNegation((s32)imm, &op2, &negated))
	{
		if (negated)
			SUB(Rd, Rn, op2);
		else
			ADD(Rd, Rn, op2);
	}
	/* 16 bits in two. 12 to the right is 8 to the left. */
	else if (!(imm >> 16))
	{
		ADD(Rd, Rn, IMM_ROT(imm >> 8, 12));
		ADD(Rd, Rd, IMM(imm));
	}
	else if (!(minus >> 16))
	{
		SUB(Rd, Rn, IMM_ROT(minus >> 8, 12));
		SUB(Rd, Rd, IMM(minus));
	}
	else
		return false;
	return true;
}

bool TrySUBI2R(ARMReg Rd, ARMReg Rn, u32 imm) { return TryADDI2R(Rd, Rn, 0 - imm); }

/* The parts of 8 bits, each turned by an even count, that take all ones of a value. At most 4 */
static int split_imm(u32 value, Operand2 parts[4])
{
	int count = 0, i;

	for (i = 0; i < 32; i += 2)
	{
		const u32 bits = rotate_right(value, i) & 0xFF;

		if (bits & 3)
		{
			parts[count++] = IMM_ROT(bits, i == 0 ? 0 : 16 - i / 2);
			i += 8 - 2;
		}
	}
	return count;
}

bool TryANDI2R(ARMReg Rd, ARMReg Rn, u32 imm)
{
	Operand2 op2, parts[4];
	bool inverse;
	int count, i;

	/* May improve the pipeline by avoiding the ALU */
	if (imm == 0)
	{
		MOV(Rd, IMM(0));
		return true;
	}
	if (TryMakeOperand2_AllowInverse(imm, &op2, &inverse))
	{
		if (inverse)
			BIC(Rd, Rn, op2);
		else
			AND(Rd, Rn, op2);
		return true;
	}
	/* The lowest bits alone */
	if (!(imm & (imm + 1)))
	{
		int width = 0;

		while (imm >> width & 1)
			width++;
		UBFX(Rd, Rn, 0, width);
		return true;
	}
	count = split_imm(~imm, parts);
	if (count > 3)
		return false;
	for (i = 0; i < count; i++)
		BIC(Rd, i ? Rd : Rn, parts[i]);
	return true;
}

bool TryORI2R(ARMReg Rd, ARMReg Rn, u32 imm)
{
	Operand2 op2, parts[4];
	int count, i;

	if (imm == 0)
	{
		if (Rd != Rn)
			MOV(Rd, Rn);
		return true;
	}
	if (TryMakeOperand2(imm, &op2))
	{
		ORR(Rd, Rn, op2);
		return true;
	}
	count = split_imm(imm, parts);
	/* MVN and ORR are 2. */
	if (count > 3 || (count == 3 && TryMakeOperand2(~imm, &op2)))
		return false;
	for (i = 0; i < count; i++)
		ORR(Rd, i ? Rd : Rn, parts[i]);
	return true;
}

bool TryEORI2R(ARMReg Rd, ARMReg Rn, u32 imm)
{
	Operand2 op2;

	if (!TryMakeOperand2(imm, &op2))
		return false;
	if (imm)
		EOR(Rd, Rn, op2);
	else if (Rd != Rn)
		MOV(Rd, Rn);
	return true;
}

bool TryCMPI2R(ARMReg Rn, u32 imm)
{
	Operand2 op2;
	bool negated;

	if (!TryMakeOperand2_AllowNegation((s32)imm, &op2, &negated))
		return false;
	if (negated)
		CMN(Rn, op2);
	else
		CMP(Rn, op2);
	return true;
}

/* The FPU's registers: a single one's lowest bit is apart, of the others it's the fifth. */

static u32 Vd_bits(ARMReg reg)
{
	reg = D_0(reg);
	if (reg >= D0)
		return (u32)(reg & 0x10) << 18 | (u32)(reg & 0xF) << 12;
	return (u32)(reg & 1) << 22 | (u32)(reg & 0x1E) << 11;
}

static u32 Vn_bits(ARMReg reg)
{
	reg = D_0(reg);
	if (reg >= D0)
		return (u32)(reg & 0xF) << 16 | (u32)(reg & 0x10) << 3;
	return (u32)(reg & 0x1E) << 15 | (u32)(reg & 1) << 7;
}

static u32 Vm_bits(ARMReg reg)
{
	reg = D_0(reg);
	if (reg >= D0)
		return (u32)(reg & 0x10) << 1 | (u32)(reg & 0xF);
	return (u32)(reg & 1) << 5 | (u32)(reg & 0x1E) >> 1;
}

#define DOUBLE(reg) ((reg) >= D0 ? 0x100U : 0U)

static void vfp3(u32 op, ARMReg Vd, ARMReg Vn, ARMReg Vm) { op32(op | DOUBLE(Vd) | Vn_bits(Vn) | Vd_bits(Vd) | Vm_bits(Vm)); }
static void vfp2(u32 op, ARMReg Vd, ARMReg Vm) { op32(op | DOUBLE(Vd) | Vd_bits(Vd) | Vm_bits(Vm)); }

void VMLA(ARMReg Vd, ARMReg Vn, ARMReg Vm) { vfp3(0x0E000A00, Vd, Vn, Vm); }
void VMLS(ARMReg Vd, ARMReg Vn, ARMReg Vm) { vfp3(0x0E000A40, Vd, Vn, Vm); }
void VMUL(ARMReg Vd, ARMReg Vn, ARMReg Vm) { vfp3(0x0E200A00, Vd, Vn, Vm); }
void VNMUL(ARMReg Vd, ARMReg Vn, ARMReg Vm) { vfp3(0x0E200A40, Vd, Vn, Vm); }
void VADD(ARMReg Vd, ARMReg Vn, ARMReg Vm) { vfp3(0x0E300A00, Vd, Vn, Vm); }
void VSUB(ARMReg Vd, ARMReg Vn, ARMReg Vm) { vfp3(0x0E300A40, Vd, Vn, Vm); }
void VDIV(ARMReg Vd, ARMReg Vn, ARMReg Vm) { vfp3(0x0E800A00, Vd, Vn, Vm); }
void VABS(ARMReg Vd, ARMReg Vm) { vfp2(0x0EB00AC0, Vd, Vm); }
void VNEG(ARMReg Vd, ARMReg Vm) { vfp2(0x0EB10A40, Vd, Vm); }
void VSQRT(ARMReg Vd, ARMReg Vm) { vfp2(0x0EB10AC0, Vd, Vm); }
void VCMP(ARMReg Vd, ARMReg Vm) { vfp2(0x0EB40A40, Vd, Vm); }
void VCMP_0(ARMReg Vd) { vfp2(0x0EB50A40, Vd, D0); }

void VCVT(ARMReg Sd, ARMReg Sm, int flags)
{
	if (flags & TO_INT)
		vfp2(0x0EBC0A40 | (flags & IS_SIGNED ? 1U << 16 : 0) | (flags & ROUND_TO_ZERO ? 1U << 7 : 0), Sd, Sm);
	else
		vfp2(0x0EB80A40 | (flags & IS_SIGNED ? 1U << 7 : 0), Sd, Sm);
}

void VMOV(ARMReg Vd, ARMReg Vm)
{
	if (Vd < S0)
		op32(0x0E100A10 | Vn_bits(Vm) | RD(Vd));
	else if (Vm < S0)
		op32(0x0E000A10 | Vn_bits(Vd) | RD(Vm));
	else if (IS_QUAD(Vd))
		VORR(Vd, Vm, Vm);
	else
		vfp2(0x0EB00A40, Vd, Vm);
}

void VMOV_R(ARMReg Dm, ARMReg Rt, ARMReg Rt2) { op32(0x0C400B10 | RN(Rt2) | RD(Rt) | Vm_bits(Dm)); }

/* 1 bit of sign, 3 of exponent and 4 of mantissa */
static bool float_to_imm8(u32 bits, u32 *imm8)
{
	const u32 exponent = (bits >> 23) & 0xFF;

	if ((bits & 0x7FFFF) || exponent < 0x7C || exponent > 0x83)
		return false;
	*imm8 = (bits >> 24 & 0x80) | (exponent & 0x80 ? 0 : 0x40) | (exponent & 3) << 4 | (bits >> 19 & 0xF);
	return true;
}

void MOVIU2F(ARMReg Vd, u32 bits, ARMReg scratch)
{
	u32 imm8;

	if (float_to_imm8(bits, &imm8))
		op32(0x0EB00A00 | DOUBLE(Vd) | Vd_bits(Vd) | (imm8 & 0xF0) << 12 | (imm8 & 0xF));
	else
	{
		MOVI2R(scratch, bits);
		VMOV(Vd, scratch);
	}
}

void MOVI2F(ARMReg Vd, float value, ARMReg scratch, bool negate) { MOVIU2F(Vd, float_bits(value, negate), scratch); }

void VMRS_APSR(void) { op32(0x0EF1FA10); }
void VMRS(ARMReg Rt) { op32(0x0EF10A10 | RD(Rt)); }
void VMSR(ARMReg Rt) { op32(0x0EE10A10 | RD(Rt)); }

static void vfp_load_store(u32 op, ARMReg Vd, ARMReg Rn, int offset)
{
	const u32 distance = (u32)(offset >= 0 ? offset : -offset);

	if (distance & ~0x3FCU)
		ERROR_LOG(LOG_JIT, "VLDR or VSTR: Bad offset %d", offset);
	op32(op | (offset >= 0 ? 1U << 23 : 0) | DOUBLE(Vd) | RN(Rn) | Vd_bits(Vd) | distance >> 2);
}

void VLDR(ARMReg Vd, ARMReg Rn, int offset) { vfp_load_store(0x0D100A00, Vd, Rn, offset); }
void VSTR(ARMReg Vd, ARMReg Rn, int offset) { vfp_load_store(0x0D000A00, Vd, Rn, offset); }

static void vfp_registers(u32 op, ARMReg Rn, bool write_back, ARMReg first, int count)
{
	op32(op | (write_back ? 1U << 21 : 0) | DOUBLE(first) | RN(Rn) | Vd_bits(first) | (u32)count << (first >= D0));
}

void VLDMIA(ARMReg Rn, bool write_back, ARMReg first, int count) { vfp_registers(0x0C900A00, Rn, write_back, first, count); }
void VSTMIA(ARMReg Rn, bool write_back, ARMReg first, int count) { vfp_registers(0x0C800A00, Rn, write_back, first, count); }
void VPUSH(ARMReg first, int count) { vfp_registers(0x0D000A00, R_SP, true, first, count); }
void VPOP(ARMReg first, int count) { VLDMIA(R_SP, true, first, count); }

/* NEON */

/* Of elements: 0 to 3 for those of 8 to 64 bits */
static u32 size_bits(u32 size)
{
	if (size & I_8)
		return 0;
	if (size & I_16)
		return 1;
	return size & I_64 ? 3 : 2;
}

static void neon3(u32 op, ARMReg Vd, ARMReg Vn, ARMReg Vm) { code_write32(op | QUAD(Vd) | Vn_bits(Vn) | Vd_bits(Vd) | Vm_bits(Vm)); }
static void neon2(u32 op, ARMReg Vd, ARMReg Vm) { code_write32(op | Vd_bits(Vd) | Vm_bits(Vm)); }

void VAND(ARMReg Vd, ARMReg Vn, ARMReg Vm) { neon3(0xF2000110, Vd, Vn, Vm); }
void VORR(ARMReg Vd, ARMReg Vn, ARMReg Vm) { neon3(0xF2200110, Vd, Vn, Vm); }
void VEOR(ARMReg Vd, ARMReg Vn, ARMReg Vm) { neon3(0xF3000110, Vd, Vn, Vm); }
void VADD_V(u32 size, ARMReg Vd, ARMReg Vn, ARMReg Vm) { neon3(size & F_32 ? 0xF2000D00 : 0xF2000800 | size_bits(size) << 20, Vd, Vn, Vm); }
void VMUL_V(u32 size, ARMReg Vd, ARMReg Vn, ARMReg Vm) { neon3(size & F_32 ? 0xF3000D10 : 0xF2000910 | size_bits(size) << 20, Vd, Vn, Vm); }
void VMLA_V(u32 size, ARMReg Vd, ARMReg Vn, ARMReg Vm) { neon3(size & F_32 ? 0xF2000D10 : 0xF2000900 | size_bits(size) << 20, Vd, Vn, Vm); }
void VFMA_V(ARMReg Vd, ARMReg Vn, ARMReg Vm) { neon3(0xF2000C10, Vd, Vn, Vm); }

void VCLT_V(u32 size, ARMReg Vd, ARMReg Vn, ARMReg Vm)
{
	/* As VCGT, with the operands the other way round */
	neon3(size & F_32 ? 0xF3200E00 : 0xF2000300 | UNSIGNED(size) | size_bits(size) << 20, Vd, Vm, Vn);
}

/* These have the bit for quad registers elsewhere. */
void VMUL_E(ARMReg Vd, ARMReg Vn, ARMReg Vm) { code_write32(0xF2A00940 | QUAD(Vd) << 18 | Vn_bits(Vn) | Vd_bits(Vd) | Vm_bits(Vm)); }
void VMLA_E(ARMReg Vd, ARMReg Vn, ARMReg Vm) { code_write32(0xF2A00140 | QUAD(Vd) << 18 | Vn_bits(Vn) | Vd_bits(Vd) | Vm_bits(Vm)); }

/* How many bits the elements have: the shifts are encoded from there on, or to the right up to twice as many. */
static int element_bits(u32 size) { return 8 << size_bits(size); }

static void neon_shift(u32 op, ARMReg Vd, ARMReg Vm, int count)
{
	neon2(op | 0x00800010 | (u32)(count & 0x3F) << 16 | (count & 0x40 ? 0x80 : 0), Vd, Vm);
}

void VSHL_R(u32 size, ARMReg Vd, ARMReg Vm, ARMReg Vn) { neon3(0xF2000400 | UNSIGNED(size) | size_bits(size) << 20, Vd, Vn, Vm); }
void VSHL_V(u32 size, ARMReg Vd, ARMReg Vm, int shift) { neon_shift(0xF2000500 | QUAD(Vd), Vd, Vm, element_bits(size) + shift); }
void VSHR_V(u32 size, ARMReg Vd, ARMReg Vm, int shift) { neon_shift(0xF2000000 | UNSIGNED(size) | QUAD(Vd), Vd, Vm, element_bits(size) * 2 - shift); }
void VSHRN(u32 size, ARMReg Vd, ARMReg Vm, int shift) { neon_shift(0xF2000800 | UNSIGNED(size), Vd, Vm, element_bits(size) - shift); }

void VSHLL(u32 size, ARMReg Vd, ARMReg Vm, int shift)
{
	/* By all bits is another instruction. */
	if (shift == element_bits(size))
		neon2(0xF3B20300 | size_bits(size) << 18, Vd, Vm);
	else
		neon_shift(0xF2000A00, Vd, Vm, element_bits(size) + shift);
}

void VMOVL(u32 size, ARMReg Vd, ARMReg Vm) { neon2(0xF2800A10 | UNSIGNED(size) | (size & (I_8 | I_16 | I_32)) << 19, Vd, Vm); }
void VMOVN(u32 size, ARMReg Vd, ARMReg Vm) { neon2(0xF3B20200 | (size_bits(size) - 1) << 18, Vd, Vm); }
void VQMOVN(u32 size, ARMReg Vd, ARMReg Vm) { neon2(0xF3B20280 | (size_bits(size) - 1) << 18 | (size & I_UNSIGNED ? 0x40 : 0), Vd, Vm); }

void VCVT_V(u32 size, ARMReg Vd, ARMReg Vm)
{
	neon2(0xF3BB0600 | QUAD(Vd) | (size & I_32 ? 0x100 : 0) | (size & I_UNSIGNED ? 0x80 : 0), Vd, Vm);
}

void VCVTF32F16(ARMReg Qd, ARMReg Dm) { neon2(0xF3B60700, Qd, Dm); }

void VDUP(u32 size, ARMReg Vd, ARMReg Rt)
{
	const u32 elements = size & I_8 ? 0x00400000 : size & I_16 ? 0x20 : 0;

	code_write32(0xEE800B10 | elements | QUAD(Vd) << 15 | Vn_bits(Vd) | RD(Rt));
}

void VDUP_E(u32 size, ARMReg Vd, ARMReg Dm, int element)
{
	const int bits = (int)size_bits(size);

	neon2(0xF3B00C00 | QUAD(Vd) | (u32)(element << (bits + 1) | 1 << bits) << 16, Vd, Dm);
}

void VMOV_I(ARMReg Vd, float value)
{
	const u32 bits = float_bits(value, false);
	u32 imm8 = bits >> 24, mode = 0x600;

	if (bits & 0x00FFFFFF)
	{
		mode = 0xF00;
		if (!float_to_imm8(bits, &imm8))
			ERROR_LOG(LOG_JIT, "VMOV_I: %f isn't possible", value);
	}
	code_write32(0xF2800010 | mode | QUAD(Vd) | Vd_bits(Vd) | (imm8 & 0x80) << 17 | (imm8 & 0x70) << 12 | (imm8 & 0xF));
}

static void neon_load_store(u32 op, u32 size, ARMReg Vd, ARMReg Rn, int count, NEONAlignment align, ARMReg Rm)
{
	static const u8 types[4] = { 7, 10, 6, 2 };

	code_write32(op | Vd_bits(Vd) | RN(Rn) | (u32)types[(count - 1) & 3] << 8 | size_bits(size) << 6 | (u32)align << 4 | Rm);
}

void VLD1(u32 size, ARMReg Vd, ARMReg Rn, int count, NEONAlignment align, ARMReg Rm) { neon_load_store(0xF4200000, size, Vd, Rn, count, align, Rm); }
void VST1(u32 size, ARMReg Vd, ARMReg Rn, int count, NEONAlignment align, ARMReg Rm) { neon_load_store(0xF4000000, size, Vd, Rn, count, align, Rm); }

static void neon_lane(u32 op, u32 size, ARMReg Vd, ARMReg Rn, int lane, bool aligned, ARMReg Rm)
{
	const u32 bits = size_bits(size);
	const u32 alignment = aligned ? (bits == 2 ? 3 : bits) : 0;

	/* It is of one half of a quad register. */
	if (IS_QUAD(Vd))
	{
		Vd = D_0(Vd) + (lane >> 1);
		lane &= 1;
	}
	code_write32(op | Vd_bits(Vd) | RN(Rn) | bits << 10 | ((u32)lane << (bits + 1) | alignment) << 4 | Rm);
}

void VLD1_lane(u32 size, ARMReg Vd, ARMReg Rn, int lane, bool aligned, ARMReg Rm) { neon_lane(0xF4A00000, size, Vd, Rn, lane, aligned, Rm); }
void VST1_lane(u32 size, ARMReg Vd, ARMReg Rn, int lane, bool aligned, ARMReg Rm) { neon_lane(0xF4800000, size, Vd, Rn, lane, aligned, Rm); }

void VLD1_all_lanes(u32 size, ARMReg Vd, ARMReg Rn, bool aligned, ARMReg Rm)
{
	code_write32(0xF4A00C00 | Vd_bits(Vd) | RN(Rn) | size_bits(size) << 6 | (IS_QUAD(Vd) ? 0x20 : 0) | (aligned ? 0x10 : 0) | Rm);
}
