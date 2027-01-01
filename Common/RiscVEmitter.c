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

#include <retro_posix_source.h>

#include "ppsspp_config.h"
#include "Common/RiscVEmitter.h"

#if PPSSPP_ARCH(RISCV64) || defined(RISCV_EMITTER)

#include <stdint.h>

#if PPSSPP_ARCH(RISCV64) && PPSSPP_PLATFORM(LINUX)
#include <sys/cachectl.h>
#endif

#include "Common/BitScan.h"
#include "Common/CPUDetect.h"
#include "Common/MemoryUtil.h"

/* ---- What they have in common ---- */

static void r(u32 op, int rd, int rs1, int rs2) { code_write32(op | (u32)(rs2 & 0x1F) << 20 | (u32)(rs1 & 0x1F) << 15 | (u32)(rd & 0x1F) << 7); }
static void i(u32 op, int rd, int rs1, s32 imm) { code_write32(op | (u32)imm << 20 | (u32)(rs1 & 0x1F) << 15 | (u32)(rd & 0x1F) << 7); }
static void s(u32 op, int rs1, int rs2, s32 imm) { r(op | ((u32)imm >> 5 & 0x7F) << 25, imm, rs1, rs2); }

/* Some bits of value, moved to where they belong */
static u32 bits(s64 value, int from, int count, int to) { return ((u32)(value >> from) & ((1u << count) - 1)) << to; }

static s64 sign_reduce(s64 value, int width)
{
	const int shift = 64 - width;

	return (s64)((u64)value << shift) >> shift;
}

static bool fits(s64 value, int width) { return sign_reduce(value, width) == value; }

static s64 distance_to(const void *dst) { return (const u8 *)dst - code_ptr; }

/* ---- The short forms ---- */

/* Most have 3 bits for a register. */
static bool is_short(int reg) { return cpu_info.RiscV_C && (reg & 0x18) == 8; }

static void c_rr(u32 op, int rd, int rs2) { code_write16((u16)(op | (u32)(rd & 0x1F) << 7 | (u32)(rs2 & 0x1F) << 2)); }
static void c_ri(u32 op, int rd, s32 imm) { code_write16((u16)(op | bits(imm, 5, 1, 12) | (u32)(rd & 0x1F) << 7 | bits(imm, 0, 5, 2))); }
static void c_short_rr(u32 op, int rd, int rs2) { code_write16((u16)(op | (u32)(rd & 7) << 7 | (u32)(rs2 & 7) << 2)); }
static void c_short_ri(u32 op, int rd, s32 imm) { code_write16((u16)(op | bits(imm, 5, 1, 12) | (u32)(rd & 7) << 7 | bits(imm, 0, 5, 2))); }
static void c_mem4(u32 op, int reg, int rs1, s32 offset) { c_short_rr(op | bits(offset, 3, 3, 10) | bits(offset, 2, 1, 6) | bits(offset, 6, 1, 5), rs1, reg); }
static void c_mem8(u32 op, int reg, int rs1, s32 offset) { c_short_rr(op | bits(offset, 3, 3, 10) | bits(offset, 6, 2, 5), rs1, reg); }

/* ---- Places ---- */

void ReserveCodeSpace(int bytes)
{
	int n;

	for (n = 0; n < bytes / 4; n++)
		code_write32(0x00100073); /* ebreak */
	if (bytes & 2)
		code_write16(cpu_info.RiscV_C ? 0x9002 : 0);
}

static const u8 *align_code(int size)
{
	const int over = (int)((uintptr_t)code_ptr & (size - 1));

	if (over)
		ReserveCodeSpace(size - over);
	return code_ptr;
}

const u8 *AlignCode16(void)
{
	return align_code(16);
}

const u8 *AlignCodePage(void)
{
	return align_code(GetMemoryProtectPageSize());
}

void FlushIcacheSection(const u8 *start, const u8 *end)
{
#if PPSSPP_ARCH(RISCV64) && PPSSPP_PLATFORM(LINUX)
	__riscv_flush_icache((char *)start, (char *)end, 0);
#elif PPSSPP_ARCH(RISCV64)
	__builtin___clear_cache((char *)start, (char *)end);
#endif
}

/* ---- Branches ---- */

static u32 branch_bits(s64 distance) { return bits(distance, 12, 1, 31) | bits(distance, 5, 6, 25) | bits(distance, 1, 4, 8) | bits(distance, 11, 1, 7); }
static u32 jump_bits(s64 distance) { return bits(distance, 20, 1, 31) | bits(distance, 1, 10, 21) | bits(distance, 11, 1, 20) | bits(distance, 12, 8, 12); }

static void branch(u32 op, RiscVReg rs1, RiscVReg rs2, const void *dst)
{
	r(op | branch_bits(distance_to(dst)), 0, rs1, rs2);
}

/* BEQ or BNE, which have a short form if it's for zero and near */
static void branch_equal(u32 op, u32 short_op, RiscVReg rs1, RiscVReg rs2, const void *dst)
{
	const s64 distance = distance_to(dst);
	const RiscVReg other = rs2 == R_ZERO ? rs1 : rs2;

	if ((rs1 == R_ZERO || rs2 == R_ZERO) && is_short(other) && fits(distance, 9))
		code_write16((u16)(short_op | bits(distance, 8, 1, 12) | bits(distance, 3, 2, 10) | (u32)(other & 7) << 7
				| bits(distance, 6, 2, 5) | bits(distance, 1, 2, 3) | bits(distance, 5, 1, 2)));
	else
		branch(op, rs1, rs2, dst);
}

static FixupBranch fixup_branch(u32 op, RiscVReg rs1, RiscVReg rs2)
{
	FixupBranch fixup;

	fixup.ptr = code_ptr;
	r(op, 0, rs1, rs2);
	return fixup;
}

void SetJumpTarget(FixupBranch fixup)
{
	const s64 distance = code_ptr - fixup.ptr;
	u8 *at = fixup.ptr + code_writable;
	u32 op;

	memcpy(&op, at, sizeof(op));
	/* Is it JAL? */
	if ((op & 0x7F) == 0x6F)
		op = (op & 0x00000FFF) | jump_bits(distance);
	else
		op = (op & 0x01FFF07F) | branch_bits(distance);
	memcpy(at, &op, sizeof(op));
}

FixupBranch J(void) { return fixup_branch(0x0000006F, 0, 0); }
FixupBranch BEQ(RiscVReg rs1, RiscVReg rs2) { return fixup_branch(0x00000063, rs1, rs2); }
FixupBranch BNE(RiscVReg rs1, RiscVReg rs2) { return fixup_branch(0x00001063, rs1, rs2); }
FixupBranch BLT(RiscVReg rs1, RiscVReg rs2) { return fixup_branch(0x00004063, rs1, rs2); }
FixupBranch BGE(RiscVReg rs1, RiscVReg rs2) { return fixup_branch(0x00005063, rs1, rs2); }
FixupBranch BLTU(RiscVReg rs1, RiscVReg rs2) { return fixup_branch(0x00006063, rs1, rs2); }

void BEQ_TO(RiscVReg rs1, RiscVReg rs2, const void *dst) { branch_equal(0x00000063, 0xC001, rs1, rs2, dst); }
void BNE_TO(RiscVReg rs1, RiscVReg rs2, const void *dst) { branch_equal(0x00001063, 0xE001, rs1, rs2, dst); }
void BLT_TO(RiscVReg rs1, RiscVReg rs2, const void *dst) { branch(0x00004063, rs1, rs2, dst); }
void BGE_TO(RiscVReg rs1, RiscVReg rs2, const void *dst) { branch(0x00005063, rs1, rs2, dst); }

bool BInRange(const void *dst) { return fits(distance_to(dst), 13); }

static void JALR(RiscVReg rd, RiscVReg rs1, s32 simm12)
{
	if (cpu_info.RiscV_C && rs1 != R_ZERO && simm12 == 0 && (rd == R_ZERO || rd == R_RA))
		c_rr(rd == R_ZERO ? 0x8002 : 0x9002, rs1, 0);
	else
		i(0x00000067, rd, rs1, simm12);
}

void JR(RiscVReg rs1) { JALR(R_ZERO, rs1, 0); }
void RET(void) { JALR(R_ZERO, R_RA, 0); }

/* To where JAL reaches */
static void near_jump(RiscVReg rd, s64 distance)
{
	if (cpu_info.RiscV_C && rd == R_ZERO && fits(distance, 12))
		code_write16((u16)(0xA001 | bits(distance, 11, 1, 12) | bits(distance, 4, 1, 11) | bits(distance, 8, 2, 9) | bits(distance, 10, 1, 8)
				| bits(distance, 6, 1, 7) | bits(distance, 7, 1, 6) | bits(distance, 1, 3, 3) | bits(distance, 5, 1, 2)));
	else
		code_write32(0x0000006F | jump_bits(distance) | (u32)rd << 7);
}

void J_TO(const void *dst)
{
	near_jump(R_ZERO, distance_to(dst));
}

static void quick_jump(RiscVReg scratchreg, RiscVReg rd, const void *dst)
{
	const s64 distance = distance_to(dst);
	const s64 to = (s64)(intptr_t)dst;
	s64 lower;

	if (fits(distance, 21))
	{
		near_jump(rd, distance);
		return;
	}
	if (distance < (s64)1 << 32 && distance >= -((s64)1 << 32))
	{
		/* So that AUIPC does it. */
		lower = sign_reduce(distance, 12);
		LI(scratchreg, (u64)(to - lower));
	}
	else
	{
		lower = sign_reduce(to, 12);
		LI_TEMP(scratchreg, (u64)(to - lower), rd == scratchreg ? R_ZERO : rd);
	}
	JALR(rd, scratchreg, (s32)lower);
}

void QuickJ(RiscVReg scratchreg, const void *dst)
{
	quick_jump(scratchreg, R_ZERO, dst);
}

void QuickCallFunction(const void *func, RiscVReg scratchreg)
{
	quick_jump(scratchreg, R_RA, func);
}

/* ---- Those with a short form ---- */

void ADD(RiscVReg rd, RiscVReg rs1, RiscVReg rs2)
{
	if (cpu_info.RiscV_C && rs1 != R_ZERO && rs2 == R_ZERO)
		c_rr(0x8002, rd, rs1); /* c.mv */
	else if (cpu_info.RiscV_C && rs1 == R_ZERO && rs2 != R_ZERO)
		c_rr(0x8002, rd, rs2);
	else if (cpu_info.RiscV_C && rd == rs1 && rs2 != R_ZERO)
		c_rr(0x9002, rd, rs2);
	else if (cpu_info.RiscV_C && rd == rs2 && rs1 != R_ZERO)
		c_rr(0x9002, rd, rs1);
	else
		r(0x00000033, rd, rs1, rs2);
}

void OR(RiscVReg rd, RiscVReg rs1, RiscVReg rs2)
{
	if (rd == rs1 && is_short(rd) && is_short(rs2))
		c_short_rr(0x8C41, rd, rs2);
	else if (cpu_info.RiscV_C && rs1 != R_ZERO && rs2 == R_ZERO)
		c_rr(0x8002, rd, rs1);
	else if (cpu_info.RiscV_C && rs1 == R_ZERO && rs2 != R_ZERO)
		c_rr(0x8002, rd, rs2);
	else
		r(0x00006033, rd, rs1, rs2);
}

static void short_or_long(u32 short_op, u32 op, RiscVReg rd, RiscVReg rs1, RiscVReg rs2)
{
	if (rd == rs1 && is_short(rd) && is_short(rs2))
		c_short_rr(short_op, rd, rs2);
	else
		r(op, rd, rs1, rs2);
}

void SUB(RiscVReg rd, RiscVReg rs1, RiscVReg rs2) { short_or_long(0x8C01, 0x40000033, rd, rs1, rs2); }
void XOR(RiscVReg rd, RiscVReg rs1, RiscVReg rs2) { short_or_long(0x8C21, 0x00004033, rd, rs1, rs2); }
void AND(RiscVReg rd, RiscVReg rs1, RiscVReg rs2) { short_or_long(0x8C61, 0x00007033, rd, rs1, rs2); }
void SUBW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2) { short_or_long(0x9C01, 0x4000003B, rd, rs1, rs2); }
void ADDW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2) { short_or_long(0x9C21, 0x0000003B, rd, rs1, rs2); }

void ADDI(RiscVReg rd, RiscVReg rs1, s32 simm12)
{
	if (is_short(rd) && rs1 == R_SP && simm12 != 0 && (simm12 & 0x3FC) == simm12)
		code_write16((u16)(0x0000 | bits(simm12, 4, 2, 11) | bits(simm12, 6, 4, 7) | bits(simm12, 2, 1, 6) | bits(simm12, 3, 1, 5) | (u32)(rd & 7) << 2));
	else if (cpu_info.RiscV_C && rd != R_ZERO && rd == rs1 && simm12 != 0 && fits(simm12, 6))
		c_ri(0x0001, rd, simm12);
	else if (cpu_info.RiscV_C && rd != R_ZERO && rs1 == R_ZERO && fits(simm12, 6))
		c_ri(0x4001, rd, simm12); /* c.li */
	else if (cpu_info.RiscV_C && rd == R_SP && rd == rs1 && simm12 != 0 && !(simm12 & 0xF) && fits(simm12, 10))
		code_write16((u16)(0x6101 | bits(simm12, 9, 1, 12) | bits(simm12, 4, 1, 6) | bits(simm12, 6, 1, 5) | bits(simm12, 7, 2, 3) | bits(simm12, 5, 1, 2)));
	else if (cpu_info.RiscV_C && rd != R_ZERO && rs1 != R_ZERO && simm12 == 0)
		c_rr(0x8002, rd, rs1);
	else
		i(0x00000013, rd, rs1, simm12);
}

void ADDIW(RiscVReg rd, RiscVReg rs1, s32 simm12)
{
	if (cpu_info.RiscV_C && rd != R_ZERO && rd == rs1 && fits(simm12, 6))
		c_ri(0x2001, rd, simm12);
	else
		i(0x0000001B, rd, rs1, simm12);
}

void ANDI(RiscVReg rd, RiscVReg rs1, s32 simm12)
{
	if (rd == rs1 && is_short(rd) && fits(simm12, 6))
		c_short_ri(0x8801, rd, simm12);
	else
		i(0x00007013, rd, rs1, simm12);
}

void ORI(RiscVReg rd, RiscVReg rs1, s32 simm12)
{
	if (cpu_info.RiscV_C && rd != R_ZERO && rs1 != R_ZERO && simm12 == 0)
		c_rr(0x8002, rd, rs1);
	else
		i(0x00006013, rd, rs1, simm12);
}

void SLLI(RiscVReg rd, RiscVReg rs1, u32 shamt)
{
	if (cpu_info.RiscV_C && rd == rs1 && shamt != 0)
		c_ri(0x0002, rd, shamt);
	else
		i(0x00001013, rd, rs1, shamt);
}

void SRLI(RiscVReg rd, RiscVReg rs1, u32 shamt)
{
	if (rd == rs1 && is_short(rd))
		c_short_ri(0x8001, rd, shamt);
	else
		i(0x00005013, rd, rs1, shamt);
}

void SRAI(RiscVReg rd, RiscVReg rs1, u32 shamt)
{
	if (rd == rs1 && is_short(rd))
		c_short_ri(0x8401, rd, shamt);
	else
		i(0x40005013, rd, rs1, shamt);
}

void LW(RiscVReg rd, RiscVReg rs1, s32 simm12)
{
	if (is_short(rd) && is_short(rs1) && (simm12 & 0x7C) == simm12)
		c_mem4(0x4000, rd, rs1, simm12);
	else if (cpu_info.RiscV_C && rd != R_ZERO && rs1 == R_SP && (simm12 & 0xFC) == simm12)
		c_ri(0x4002, rd, (simm12 & 0x3C) | simm12 >> 6);
	else
		i(0x00002003, rd, rs1, simm12);
}

void SW(RiscVReg rs2, RiscVReg rs1, s32 simm12)
{
	if (is_short(rs2) && is_short(rs1) && (simm12 & 0x7C) == simm12)
		c_mem4(0xC000, rs2, rs1, simm12);
	else if (cpu_info.RiscV_C && rs1 == R_SP && (simm12 & 0xFC) == simm12)
		c_rr(0xC002 | bits(simm12, 2, 4, 9) | bits(simm12, 6, 2, 7), 0, rs2);
	else
		s(0x00002023, rs1, rs2, simm12);
}

/* LD and FLD */
static void load8(u32 short_op, u32 op, RiscVReg rd, RiscVReg rs1, s32 simm12)
{
	if (is_short(rd) && is_short(rs1) && (simm12 & 0xF8) == simm12)
		c_mem8(short_op, rd, rs1, simm12);
	else if (cpu_info.RiscV_C && rd != R_ZERO && rs1 == R_SP && (simm12 & 0x1F8) == simm12)
		c_ri(short_op | 2, rd, (simm12 & 0x38) | simm12 >> 6);
	else
		i(op, rd, rs1, simm12);
}

/* SD and FSD */
static void store8(u32 short_op, u32 op, RiscVReg rs2, RiscVReg rs1, s32 simm12)
{
	if (is_short(rs2) && is_short(rs1) && (simm12 & 0xF8) == simm12)
		c_mem8(short_op, rs2, rs1, simm12);
	else if (cpu_info.RiscV_C && rs1 == R_SP && (simm12 & 0x1F8) == simm12)
		c_rr(short_op | 2 | bits(simm12, 3, 3, 10) | bits(simm12, 6, 3, 7), 0, rs2);
	else
		s(op, rs1, rs2, simm12);
}

void LD(RiscVReg rd, RiscVReg rs1, s32 simm12) { load8(0x6000, 0x00003003, rd, rs1, simm12); }
void FLD(RiscVReg rd, RiscVReg rs1, s32 simm12) { load8(0x2000, 0x00003007, rd, rs1, simm12); }
void SD(RiscVReg rs2, RiscVReg rs1, s32 simm12) { store8(0xE000, 0x00003023, rs2, rs1, simm12); }
void FSD(RiscVReg rs2, RiscVReg rs1, s32 simm12) { store8(0xA000, 0x00003027, rs2, rs1, simm12); }

/* ---- Those without ---- */

void SLT(RiscVReg rd, RiscVReg rs1, RiscVReg rs2) { r(0x00002033, rd, rs1, rs2); }
void SLTU(RiscVReg rd, RiscVReg rs1, RiscVReg rs2) { r(0x00003033, rd, rs1, rs2); }
void ADD_UW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2) { r(0x0800003B, rd, rs1, rs2); }

void SLLW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2) { r(0x0000103B, rd, rs1, rs2); }
void SRLW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2) { r(0x0000503B, rd, rs1, rs2); }
void SRAW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2) { r(0x4000503B, rd, rs1, rs2); }
void RORW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2) { r(0x6000503B, rd, rs1, rs2); }

void MUL(RiscVReg rd, RiscVReg rs1, RiscVReg rs2) { r(0x02000033, rd, rs1, rs2); }
void DIVW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2) { r(0x0200403B, rd, rs1, rs2); }
void DIVUW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2) { r(0x0200503B, rd, rs1, rs2); }
void REMW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2) { r(0x0200603B, rd, rs1, rs2); }
void REMUW(RiscVReg rd, RiscVReg rs1, RiscVReg rs2) { r(0x0200703B, rd, rs1, rs2); }

void MIN(RiscVReg rd, RiscVReg rs1, RiscVReg rs2) { r(0x0A004033, rd, rs1, rs2); }
void MAX(RiscVReg rd, RiscVReg rs1, RiscVReg rs2) { r(0x0A006033, rd, rs1, rs2); }

void SLTI(RiscVReg rd, RiscVReg rs1, s32 simm12) { i(0x00002013, rd, rs1, simm12); }
void SLTIU(RiscVReg rd, RiscVReg rs1, s32 simm12) { i(0x00003013, rd, rs1, simm12); }
void XORI(RiscVReg rd, RiscVReg rs1, s32 simm12) { i(0x00004013, rd, rs1, simm12); }
void SLLIW(RiscVReg rd, RiscVReg rs1, u32 shamt) { i(0x0000101B, rd, rs1, shamt); }
void SRLIW(RiscVReg rd, RiscVReg rs1, u32 shamt) { i(0x0000501B, rd, rs1, shamt); }
void SRAIW(RiscVReg rd, RiscVReg rs1, u32 shamt) { i(0x4000501B, rd, rs1, shamt); }
void RORIW(RiscVReg rd, RiscVReg rs1, u32 shamt) { i(0x6000501B, rd, rs1, shamt); }
void BEXTI(RiscVReg rd, RiscVReg rs1, u32 shamt) { i(0x48005013, rd, rs1, shamt); }

void CLZW(RiscVReg rd, RiscVReg rs) { r(0x6000101B, rd, rs, 0); }
void SEXT_B(RiscVReg rd, RiscVReg rs) { r(0x60401013, rd, rs, 0); }
void SEXT_H(RiscVReg rd, RiscVReg rs) { r(0x60501013, rd, rs, 0); }
void REV8(RiscVReg rd, RiscVReg rs) { r(0x6B805013, rd, rs, 0); }
void ZEXT_W(RiscVReg rd, RiscVReg rs) { ADD_UW(rd, rs, R_ZERO); }
void SEXT_W(RiscVReg rd, RiscVReg rs) { ADDIW(rd, rs, 0); }
void MV(RiscVReg rd, RiscVReg rs) { ADDI(rd, rs, 0); }
void NOT(RiscVReg rd, RiscVReg rs) { XORI(rd, rs, -1); }
void NEG(RiscVReg rd, RiscVReg rs) { SUB(rd, R_ZERO, rs); }
void SEQZ(RiscVReg rd, RiscVReg rs) { SLTIU(rd, rs, 1); }
void SNEZ(RiscVReg rd, RiscVReg rs) { SLTU(rd, R_ZERO, rs); }

void LB(RiscVReg rd, RiscVReg rs1, s32 simm12) { i(0x00000003, rd, rs1, simm12); }
void LBU(RiscVReg rd, RiscVReg rs1, s32 simm12) { i(0x00004003, rd, rs1, simm12); }
void LH(RiscVReg rd, RiscVReg rs1, s32 simm12) { i(0x00001003, rd, rs1, simm12); }
void LHU(RiscVReg rd, RiscVReg rs1, s32 simm12) { i(0x00005003, rd, rs1, simm12); }
void LWU(RiscVReg rd, RiscVReg rs1, s32 simm12) { i(0x00006003, rd, rs1, simm12); }
void SB(RiscVReg rs2, RiscVReg rs1, s32 simm12) { s(0x00000023, rs1, rs2, simm12); }
void SH(RiscVReg rs2, RiscVReg rs1, s32 simm12) { s(0x00001023, rs1, rs2, simm12); }
void FLW(RiscVReg rd, RiscVReg rs1, s32 simm12) { i(0x00002007, rd, rs1, simm12); }
void FSW(RiscVReg rs2, RiscVReg rs1, s32 simm12) { s(0x00002027, rs1, rs2, simm12); }

void FADD_S(RiscVReg fd, RiscVReg fs1, RiscVReg fs2) { r(0x00007053, fd, fs1, fs2); }
void FSUB_S(RiscVReg fd, RiscVReg fs1, RiscVReg fs2) { r(0x08007053, fd, fs1, fs2); }
void FMUL_S(RiscVReg fd, RiscVReg fs1, RiscVReg fs2) { r(0x10007053, fd, fs1, fs2); }
void FDIV_S(RiscVReg fd, RiscVReg fs1, RiscVReg fs2) { r(0x18007053, fd, fs1, fs2); }
void FMUL_S_RM(RiscVReg fd, RiscVReg fs1, RiscVReg fs2, RiscVRound rm) { r(0x10000053 | (u32)rm << 12, fd, fs1, fs2); }
void FMADD_S(RiscVReg fd, RiscVReg fs1, RiscVReg fs2, RiscVReg fs3) { r(0x00007043 | (u32)(fs3 & 0x1F) << 27, fd, fs1, fs2); }
void FSQRT_S(RiscVReg fd, RiscVReg fs) { r(0x58007053, fd, fs, 0); }
void FMIN_S(RiscVReg fd, RiscVReg fs1, RiscVReg fs2) { r(0x28000053, fd, fs1, fs2); }
void FMAX_S(RiscVReg fd, RiscVReg fs1, RiscVReg fs2) { r(0x28001053, fd, fs1, fs2); }
void FSGNJ_S(RiscVReg fd, RiscVReg fs1, RiscVReg fs2) { r(0x20000053, fd, fs1, fs2); }
void FMV_S(RiscVReg fd, RiscVReg fs) { r(0x20000053, fd, fs, fs); }
void FNEG_S(RiscVReg fd, RiscVReg fs) { r(0x20001053, fd, fs, fs); }
void FABS_S(RiscVReg fd, RiscVReg fs) { r(0x20002053, fd, fs, fs); }

void FEQ_S(RiscVReg rd, RiscVReg fs1, RiscVReg fs2) { r(0xA0002053, rd, fs1, fs2); }
void FLT_S(RiscVReg rd, RiscVReg fs1, RiscVReg fs2) { r(0xA0001053, rd, fs1, fs2); }
void FLE_S(RiscVReg rd, RiscVReg fs1, RiscVReg fs2) { r(0xA0000053, rd, fs1, fs2); }
void FCLASS_S(RiscVReg rd, RiscVReg fs) { r(0xE0001053, rd, fs, 0); }

void FCVT_W_S(RiscVReg rd, RiscVReg fs, RiscVRound rm) { r(0xC0000053 | (u32)rm << 12, rd, fs, 0); }
void FCVT_S_W(RiscVReg fd, RiscVReg rs, RiscVRound rm) { r(0xD0000053 | (u32)rm << 12, fd, rs, 0); }
void FMV_X_W(RiscVReg rd, RiscVReg fs) { r(0xE0000053, rd, fs, 0); }
void FMV_X_D(RiscVReg rd, RiscVReg fs) { r(0xE2000053, rd, fs, 0); }
void FMV_W_X(RiscVReg fd, RiscVReg rs) { r(0xF0000053, fd, rs, 0); }
void FSRM(RiscVReg rs) { i(0x00001073, R_ZERO, rs, 2); }
void FSRMI(RiscVRound rm) { i(0x00005073, R_ZERO, rm, 2); }

/* ---- Values ---- */

static void LUI(RiscVReg rd, s32 upper)
{
	if (cpu_info.RiscV_C && rd != R_SP && upper != 0 && fits(upper, 18))
		c_ri(0x6001, rd, upper >> 12);
	else
		code_write32(0x00000037 | (u32)upper | (u32)rd << 7);
}

/* With LUI and maybe one more, if it's that small */
static bool load_upper(RiscVReg rd, s64 value)
{
	const s32 lower = (s32)sign_reduce(value, 12);
	const s32 upper = (s32)sign_reduce(value - lower, 32);

	if (!fits(value, 32))
		return false;
	LUI(rd, upper);
	/* What LUI got wrong goes away with ADDIW. */
	if (value >= 0 && upper < 0)
		ADDIW(rd, rd, lower);
	else if (lower != 0)
		ADDI(rd, rd, lower);
	return true;
}

/* The same from here */
static bool load_near(RiscVReg rd, s64 value)
{
	const s64 distance = value - (s64)(intptr_t)code_ptr;
	const s32 lower = (s32)sign_reduce(distance, 12);

	if (!fits(distance, 32) || !fits(distance - lower, 32))
		return false;
	code_write32(0x00000017 | (u32)(distance - lower) | (u32)rd << 7); /* auipc */
	if (lower != 0)
		ADDI(rd, rd, lower);
	return true;
}

void LI_TEMP(RiscVReg rd, u64 value, RiscVReg temp)
{
	const s64 v = (s64)value;
	u32 left;
	int shift, shifted;

	if (fits(v, 12))
	{
		ADDI(rd, R_ZERO, (s32)v);
		return;
	}
	if (load_upper(rd, v) || load_near(rd, v))
		return;

	/* 32 bits with zeros behind */
	for (shift = 1; shift <= 32; shift++)
	{
		const s32 v32 = (s32)(v >> shift);

		if ((s64)((u64)(s64)v32 << shift) == v)
		{
			LI(rd, (u64)(s64)v32);
			SLLI(rd, rd, shift);
			return;
		}
	}

	if ((value >> 32) == 0)
	{
		LI(rd, (u64)(s64)(s32)value);
		if (cpu_info.RiscV_Zba)
			ZEXT_W(rd, rd);
		else
		{
			SLLI(rd, rd, 32);
			SRLI(rd, rd, 32);
		}
		return;
	}

	if (temp != R_ZERO)
	{
		const s64 lower = (s32)value;

		LI(rd, (u64)((s64)(value - (u64)lower) >> 32));
		SLLI(rd, rd, 32);
		LI(temp, (u64)lower);
		ADD(rd, rd, temp);
		return;
	}

	/* 11 bits at once, and zeros for free */
	LI(rd, (u64)(v >> 32));
	left    = (u32)value;
	shifted = 0;
	while (left != 0)
	{
		const int to = (left >> 11) ? clz32_nonzero(left) + 11 : 32;
		const u32 chunk = (left >> (32 - to)) & 0x7FF;

		SLLI(rd, rd, to - shifted);
		ADDI(rd, rd, (s32)chunk);
		shifted = to;
		left &= ~(chunk << (32 - to));
	}
	if (shifted < 32)
		SLLI(rd, rd, 32 - shifted);
}

void LI(RiscVReg rd, u64 value)
{
	LI_TEMP(rd, value, R_ZERO);
}

void LI_PTR(RiscVReg rd, const volatile void *ptr)
{
	LI(rd, (u64)(uintptr_t)ptr);
}

void LI_FLOAT(RiscVReg rd, float value)
{
	s32 v;

	memcpy(&v, &value, sizeof(v));
	LI(rd, (u64)(s64)v);
}

/* Which one of Zfa's it is, or -1 */
static int fli_index(float value)
{
	static const u32 values[32] =
	{
		0xBF800000, 0x00800000, 0x37800000, 0x38000000, 0x3B800000, 0x3C000000, 0x3D800000, 0x3E000000,
		0x3E800000, 0x3EA00000, 0x3EC00000, 0x3EE00000, 0x3F000000, 0x3F200000, 0x3F400000, 0x3F600000,
		0x3F800000, 0x3FA00000, 0x3FC00000, 0x3FE00000, 0x40000000, 0x40200000, 0x40400000, 0x40800000,
		0x41000000, 0x41800000, 0x43000000, 0x43800000, 0x47000000, 0x47800000, 0x7F800000, 0x7FC00000
	};
	u32 v;
	int n;

	memcpy(&v, &value, sizeof(v));
	for (n = 0; n < 32; n++)
		if (values[n] == v)
			return n;
	return -1;
}

void FLI_S(RiscVReg fd, float value)
{
	r(0xF0100053, fd, fli_index(value), 0);
}

void QuickFLI(RiscVReg fd, float value, RiscVReg scratchreg)
{
	if (cpu_info.RiscV_Zfa && fli_index(value) >= 0)
		FLI_S(fd, value);
	else
	{
		LI_FLOAT(scratchreg, value);
		FMV_W_X(fd, scratchreg);
	}
}

#endif
