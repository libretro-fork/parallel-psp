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

#include <retro_posix_source.h>

#include "ppsspp_config.h"
#include "Common/LoongArch64Emitter.h"

#if PPSSPP_ARCH(LOONGARCH64) || defined(LOONGARCH64_EMITTER)

#include <stdint.h>

#include "Common/MemoryUtil.h"

/* ---- What they have in common ---- */

static void rri(u32 op, int rd, int rj, u32 imm) { code_write32(op | imm << 10 | (u32)(rj & 0x1F) << 5 | (u32)(rd & 0x1F)); }
static void rrr(u32 op, int rd, int rj, int rk) { rri(op, rd, rj, (u32)(rk & 0x1F)); }

static s64 sign_reduce(s64 value, int width)
{
	const int shift = 64 - width;

	return (s64)((u64)value << shift) >> shift;
}

static bool in_range(const void *dst, int width)
{
	const s64 distance = (const u8 *)dst - code_ptr;

	return sign_reduce(distance, width) == distance;
}

/* ---- Places ---- */

void ReserveCodeSpace(int bytes)
{
	int i;

	for (i = 0; i < bytes / 4; i++)
		code_write32(0x002A0000); /* break 0 */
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
#if PPSSPP_ARCH(LOONGARCH64)
	__builtin___clear_cache((char *)start, (char *)end);
#endif
}

/* ---- Branches ---- */

/* op with its target, whose place depends on what it is */
static u32 branch_to(u32 op, const u8 *from, const u8 *dst)
{
	const u32 distance = (u32)((dst - from) >> 2);

	switch (op >> 26)
	{
	case 0x10: /* BEQZ, BNEZ */
	case 0x11:
		return (op & 0xFC0003E0) | (distance & 0xFFFF) << 10 | ((distance >> 16) & 0x1F);
	case 0x14: /* B, BL */
	case 0x15:
		return (op & 0xFC000000) | (distance & 0xFFFF) << 10 | ((distance >> 16) & 0x3FF);
	default:
		return (op & 0xFC0003FF) | (distance & 0xFFFF) << 10;
	}
}

static u32 compare(u32 op, LoongArch64Reg rj, LoongArch64Reg rd) { return op | (u32)rj << 5 | (u32)rd; }

static void branch(u32 op, const void *dst)
{
	code_write32(branch_to(op, code_ptr, (const u8 *)dst));
}

static FixupBranch fixup_branch(u32 op)
{
	FixupBranch fixup;

	fixup.ptr = code_ptr;
	code_write32(op);
	return fixup;
}

void SetJumpTarget(FixupBranch fixup)
{
	u8 *at = fixup.ptr + code_writable;
	u32 op;

	memcpy(&op, at, sizeof(op));
	op = branch_to(op, fixup.ptr, code_ptr);
	memcpy(at, &op, sizeof(op));
}

FixupBranch B(void) { return fixup_branch(0x50000000); }
FixupBranch BEQ(LoongArch64Reg rj, LoongArch64Reg rd) { return fixup_branch(compare(0x58000000, rj, rd)); }
FixupBranch BNE(LoongArch64Reg rj, LoongArch64Reg rd) { return fixup_branch(compare(0x5C000000, rj, rd)); }
FixupBranch BLT(LoongArch64Reg rj, LoongArch64Reg rd) { return fixup_branch(compare(0x60000000, rj, rd)); }
FixupBranch BGE(LoongArch64Reg rj, LoongArch64Reg rd) { return fixup_branch(compare(0x64000000, rj, rd)); }
FixupBranch BLTU(LoongArch64Reg rj, LoongArch64Reg rd) { return fixup_branch(compare(0x68000000, rj, rd)); }
FixupBranch BEQZ(LoongArch64Reg rj) { return fixup_branch(compare(0x40000000, rj, 0)); }
FixupBranch BNEZ(LoongArch64Reg rj) { return fixup_branch(compare(0x44000000, rj, 0)); }

void B_TO(const void *dst) { branch(0x50000000, dst); }
void BLT_TO(LoongArch64Reg rj, LoongArch64Reg rd, const void *dst) { branch(compare(0x60000000, rj, rd), dst); }
void BGE_TO(LoongArch64Reg rj, LoongArch64Reg rd, const void *dst) { branch(compare(0x64000000, rj, rd), dst); }
void BEQZ_TO(LoongArch64Reg rj, const void *dst) { branch(compare(0x40000000, rj, 0), dst); }
void BNEZ_TO(LoongArch64Reg rj, const void *dst) { branch(compare(0x44000000, rj, 0), dst); }

bool BranchInRange(const void *dst) { return in_range(dst, 18); }
bool BranchZeroInRange(const void *dst) { return in_range(dst, 23); }

/* ---- Instructions ---- */

void ADD_W(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x00100000, rd, rj, rk); }
void ADD_D(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x00108000, rd, rj, rk); }
void SUB_W(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x00110000, rd, rj, rk); }
void SUB_D(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x00118000, rd, rj, rk); }
void ADDI_W(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12) { rri(0x02800000, rd, rj, si12 & 0xFFF); }
void ADDI_D(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12) { rri(0x02C00000, rd, rj, si12 & 0xFFF); }
static void LU12I_W(LoongArch64Reg rd, s32 si20) { code_write32(0x14000000 | (u32)(si20 & 0xFFFFF) << 5 | rd); }
static void LU32I_D(LoongArch64Reg rd, s32 si20) { code_write32(0x16000000 | (u32)(si20 & 0xFFFFF) << 5 | rd); }
static void LU52I_D(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12) { rri(0x03000000, rd, rj, si12 & 0xFFF); }
void SLT(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x00120000, rd, rj, rk); }
void SLTU(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x00128000, rd, rj, rk); }
void SLTI(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12) { rri(0x02000000, rd, rj, si12 & 0xFFF); }
void SLTUI(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12) { rri(0x02400000, rd, rj, si12 & 0xFFF); }
void AND(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x00148000, rd, rj, rk); }
void OR(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x00150000, rd, rj, rk); }
void XOR(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x00158000, rd, rj, rk); }
void ANDN(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x00168000, rd, rj, rk); }
void ORN(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x00160000, rd, rj, rk); }
void ANDI(LoongArch64Reg rd, LoongArch64Reg rj, u16 ui12) { rri(0x03400000, rd, rj, ui12 & 0xFFF); }
void ORI(LoongArch64Reg rd, LoongArch64Reg rj, u16 ui12) { rri(0x03800000, rd, rj, ui12 & 0xFFF); }
void XORI(LoongArch64Reg rd, LoongArch64Reg rj, u16 ui12) { rri(0x03C00000, rd, rj, ui12 & 0xFFF); }

void MUL_D(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x001D8000, rd, rj, rk); }
void MULW_D_WU(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x001F8000, rd, rj, rk); }
void DIV_W(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x00200000, rd, rj, rk); }
void MOD_W(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x00208000, rd, rj, rk); }
void DIV_WU(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x00210000, rd, rj, rk); }
void MOD_WU(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x00218000, rd, rj, rk); }

void SLL_W(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x00170000, rd, rj, rk); }
void SRL_W(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x00178000, rd, rj, rk); }
void SRA_W(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x00180000, rd, rj, rk); }
void ROTR_W(LoongArch64Reg rd, LoongArch64Reg rj, LoongArch64Reg rk) { rrr(0x001B0000, rd, rj, rk); }
void SLLI_W(LoongArch64Reg rd, LoongArch64Reg rj, u8 ui5) { rri(0x00408000, rd, rj, ui5 & 0x1F); }
void SRLI_W(LoongArch64Reg rd, LoongArch64Reg rj, u8 ui5) { rri(0x00448000, rd, rj, ui5 & 0x1F); }
void SRAI_W(LoongArch64Reg rd, LoongArch64Reg rj, u8 ui5) { rri(0x00488000, rd, rj, ui5 & 0x1F); }
void ROTRI_W(LoongArch64Reg rd, LoongArch64Reg rj, u8 ui5) { rri(0x004C8000, rd, rj, ui5 & 0x1F); }
void SLLI_D(LoongArch64Reg rd, LoongArch64Reg rj, u8 ui6) { rri(0x00410000, rd, rj, ui6 & 0x3F); }
void SRLI_D(LoongArch64Reg rd, LoongArch64Reg rj, u8 ui6) { rri(0x00450000, rd, rj, ui6 & 0x3F); }
void SRAI_D(LoongArch64Reg rd, LoongArch64Reg rj, u8 ui6) { rri(0x00490000, rd, rj, ui6 & 0x3F); }
void EXT_W_B(LoongArch64Reg rd, LoongArch64Reg rj) { rri(0x00005C00, rd, rj, 0); }
void EXT_W_H(LoongArch64Reg rd, LoongArch64Reg rj) { rri(0x00005800, rd, rj, 0); }
void CLZ_W(LoongArch64Reg rd, LoongArch64Reg rj) { rri(0x00001400, rd, rj, 0); }
void REVB_2H(LoongArch64Reg rd, LoongArch64Reg rj) { rri(0x00003000, rd, rj, 0); }
void REVB_2W(LoongArch64Reg rd, LoongArch64Reg rj) { rri(0x00003800, rd, rj, 0); }
void BITREV_W(LoongArch64Reg rd, LoongArch64Reg rj) { rri(0x00005000, rd, rj, 0); }
void BSTRINS_D(LoongArch64Reg rd, LoongArch64Reg rj, u8 msbd, u8 lsbd) { rri(0x00800000, rd, rj, (u32)(msbd & 0x3F) << 6 | (lsbd & 0x3F)); }
void BSTRPICK_D(LoongArch64Reg rd, LoongArch64Reg rj, u8 msbd, u8 lsbd) { rri(0x00C00000, rd, rj, (u32)(msbd & 0x3F) << 6 | (lsbd & 0x3F)); }

static void JIRL(LoongArch64Reg rd, LoongArch64Reg rj, s32 offs16) { rri(0x4C000000, rd, rj, (offs16 >> 2) & 0xFFFF); }
void LD_B(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12) { rri(0x28000000, rd, rj, si12 & 0xFFF); }
void LD_H(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12) { rri(0x28400000, rd, rj, si12 & 0xFFF); }
void LD_W(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12) { rri(0x28800000, rd, rj, si12 & 0xFFF); }
void LD_D(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12) { rri(0x28C00000, rd, rj, si12 & 0xFFF); }
void LD_BU(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12) { rri(0x2A000000, rd, rj, si12 & 0xFFF); }
void LD_HU(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12) { rri(0x2A400000, rd, rj, si12 & 0xFFF); }
void LD_WU(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12) { rri(0x2A800000, rd, rj, si12 & 0xFFF); }
void ST_B(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12) { rri(0x29000000, rd, rj, si12 & 0xFFF); }
void ST_H(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12) { rri(0x29400000, rd, rj, si12 & 0xFFF); }
void ST_W(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12) { rri(0x29800000, rd, rj, si12 & 0xFFF); }
void ST_D(LoongArch64Reg rd, LoongArch64Reg rj, s16 si12) { rri(0x29C00000, rd, rj, si12 & 0xFFF); }

void FADD_S(LoongArch64Reg fd, LoongArch64Reg fj, LoongArch64Reg fk) { rrr(0x01008000, fd, fj, fk); }
void FSUB_S(LoongArch64Reg fd, LoongArch64Reg fj, LoongArch64Reg fk) { rrr(0x01028000, fd, fj, fk); }
void FMUL_S(LoongArch64Reg fd, LoongArch64Reg fj, LoongArch64Reg fk) { rrr(0x01048000, fd, fj, fk); }
void FDIV_S(LoongArch64Reg fd, LoongArch64Reg fj, LoongArch64Reg fk) { rrr(0x01068000, fd, fj, fk); }
void FMADD_S(LoongArch64Reg fd, LoongArch64Reg fj, LoongArch64Reg fk, LoongArch64Reg fa) { rrr(0x08100000 | (u32)(fa & 0x1F) << 15, fd, fj, fk); }
void FMAX_S(LoongArch64Reg fd, LoongArch64Reg fj, LoongArch64Reg fk) { rrr(0x01088000, fd, fj, fk); }
void FMIN_S(LoongArch64Reg fd, LoongArch64Reg fj, LoongArch64Reg fk) { rrr(0x010A8000, fd, fj, fk); }
void FABS_S(LoongArch64Reg fd, LoongArch64Reg fj) { rri(0x01140400, fd, fj, 0); }
void FNEG_S(LoongArch64Reg fd, LoongArch64Reg fj) { rri(0x01141400, fd, fj, 0); }
void FSQRT_S(LoongArch64Reg fd, LoongArch64Reg fj) { rri(0x01144400, fd, fj, 0); }
void FCLASS_S(LoongArch64Reg fd, LoongArch64Reg fj) { rri(0x01143400, fd, fj, 0); }
void FCMP_COND_S(LoongArch64CFR cd, LoongArch64Reg fj, LoongArch64Reg fk, LoongArch64Fcond cond) { rrr(0x0C100000 | (u32)cond << 15, cd, fj, fk); }
void FFINT_S_W(LoongArch64Reg fd, LoongArch64Reg fj) { rri(0x011D1000, fd, fj, 0); }
void FTINT_W_S(LoongArch64Reg fd, LoongArch64Reg fj) { rri(0x011B0400, fd, fj, 0); }
void FTINTRM_W_S(LoongArch64Reg fd, LoongArch64Reg fj) { rri(0x011A0400, fd, fj, 0); }
void FTINTRP_W_S(LoongArch64Reg fd, LoongArch64Reg fj) { rri(0x011A4400, fd, fj, 0); }
void FTINTRZ_W_S(LoongArch64Reg fd, LoongArch64Reg fj) { rri(0x011A8400, fd, fj, 0); }
void FTINTRNE_W_S(LoongArch64Reg fd, LoongArch64Reg fj) { rri(0x011AC400, fd, fj, 0); }
void FMOV_S(LoongArch64Reg fd, LoongArch64Reg fj) { rri(0x01149400, fd, fj, 0); }
void FSEL(LoongArch64Reg fd, LoongArch64Reg fj, LoongArch64Reg fk, LoongArch64CFR ca) { rrr(0x0D000000 | (u32)(ca & 0x1F) << 15, fd, fj, fk); }
void MOVGR2FR_W(LoongArch64Reg fd, LoongArch64Reg rj) { rri(0x0114A400, fd, rj, 0); }
void MOVFR2GR_S(LoongArch64Reg rd, LoongArch64Reg fj) { rri(0x0114B400, rd, fj, 0); }
void MOVFR2GR_D(LoongArch64Reg rd, LoongArch64Reg fj) { rri(0x0114B800, rd, fj, 0); }
void MOVGR2FCSR(LoongArch64FCSR fcsr, LoongArch64Reg rj) { rri(0x0114C000, fcsr, rj, 0); }
void MOVCF2GR(LoongArch64Reg rd, LoongArch64CFR cj) { rri(0x0114DC00, rd, cj, 0); }

void FLD_S(LoongArch64Reg fd, LoongArch64Reg rj, s16 si12) { rri(0x2B000000, fd, rj, si12 & 0xFFF); }
void FLD_D(LoongArch64Reg fd, LoongArch64Reg rj, s16 si12) { rri(0x2B800000, fd, rj, si12 & 0xFFF); }
void FST_S(LoongArch64Reg fd, LoongArch64Reg rj, s16 si12) { rri(0x2B400000, fd, rj, si12 & 0xFFF); }
void FST_D(LoongArch64Reg fd, LoongArch64Reg rj, s16 si12) { rri(0x2BC00000, fd, rj, si12 & 0xFFF); }

void VFMADD_S(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk, LoongArch64Reg va) { rrr(0x09100000 | (u32)(va & 0x1F) << 15, vd, vj, vk); }
void VLD(LoongArch64Reg vd, LoongArch64Reg rj, s16 si12) { rri(0x2C000000, vd, rj, si12 & 0xFFF); }
void VST(LoongArch64Reg vd, LoongArch64Reg rj, s16 si12) { rri(0x2C400000, vd, rj, si12 & 0xFFF); }
void VLDREPL_W(LoongArch64Reg vd, LoongArch64Reg rj, s16 si10) { rri(0x30200000, vd, rj, (si10 >> 2) & 0x3FF); }
void VMAX_W(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk) { rrr(0x70710000, vd, vj, vk); }
void VILVL_W(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk) { rrr(0x711B0000, vd, vj, vk); }
void VILVL_D(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk) { rrr(0x711B8000, vd, vj, vk); }
void VPICKEV_B(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk) { rrr(0x711E0000, vd, vj, vk); }
void VPICKEV_W(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk) { rrr(0x711F0000, vd, vj, vk); }
void VPICKOD_W(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk) { rrr(0x71210000, vd, vj, vk); }
void VAND_V(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk) { rrr(0x71260000, vd, vj, vk); }
void VOR_V(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk) { rrr(0x71268000, vd, vj, vk); }
void VXOR_V(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk) { rrr(0x71270000, vd, vj, vk); }
void VORN_V(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk) { rrr(0x71288000, vd, vj, vk); }
void VFADD_S(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk) { rrr(0x71308000, vd, vj, vk); }
void VFSUB_S(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk) { rrr(0x71328000, vd, vj, vk); }
void VFMUL_S(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk) { rrr(0x71388000, vd, vj, vk); }
void VFDIV_S(LoongArch64Reg vd, LoongArch64Reg vj, LoongArch64Reg vk) { rrr(0x713A8000, vd, vj, vk); }
void VFFINT_S_W(LoongArch64Reg vd, LoongArch64Reg vj) { rri(0x729E0000, vd, vj, 0); }
void VFTINTRZ_W_S(LoongArch64Reg vd, LoongArch64Reg vj) { rri(0x729E4800, vd, vj, 0); }
void VREPLGR2VR_W(LoongArch64Reg vd, LoongArch64Reg rj) { rri(0x729F0800, vd, rj, 0); }
void VREPLGR2VR_D(LoongArch64Reg vd, LoongArch64Reg rj) { rri(0x729F0C00, vd, rj, 0); }
void VINSGR2VR_W(LoongArch64Reg vd, LoongArch64Reg rj, u8 ui2) { rri(0x72EBE000, vd, rj, ui2 & 0x3); }
void VINSGR2VR_D(LoongArch64Reg vd, LoongArch64Reg rj, u8 ui1) { rri(0x72EBF000, vd, rj, ui1 & 0x1); }
void VPICKVE2GR_WU(LoongArch64Reg rd, LoongArch64Reg vj, u8 ui2) { rri(0x72F3E000, rd, vj, ui2 & 0x3); }
void VREPLVEI_W(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui2) { rri(0x72F7E000, vd, vj, ui2 & 0x3); }
void VSLLWIL_H_B(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui3) { rri(0x73082000, vd, vj, ui3 & 0x7); }
void VSLLWIL_W_H(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui4) { rri(0x73084000, vd, vj, ui4 & 0xF); }
void VSLLWIL_HU_BU(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui3) { rri(0x730C2000, vd, vj, ui3 & 0x7); }
void VSLLWIL_WU_HU(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui4) { rri(0x730C4000, vd, vj, ui4 & 0xF); }
void VBITCLRI_W(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui5) { rri(0x73108000, vd, vj, ui5 & 0x1F); }
void VBITREVI_W(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui5) { rri(0x73188000, vd, vj, ui5 & 0x1F); }
void VSLLI_W(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui5) { rri(0x732C8000, vd, vj, ui5 & 0x1F); }
void VSRLI_W(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui5) { rri(0x73308000, vd, vj, ui5 & 0x1F); }
void VSSRANI_H_W(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui5) { rri(0x73608000, vd, vj, ui5 & 0x1F); }
void VSSRANI_BU_H(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui4) { rri(0x73644000, vd, vj, ui4 & 0xF); }
void VEXTRINS_D(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui8) { rri(0x73800000, vd, vj, ui8 & 0xFF); }
void VEXTRINS_W(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui8) { rri(0x73840000, vd, vj, ui8 & 0xFF); }
void VSHUF4I_W(LoongArch64Reg vd, LoongArch64Reg vj, u8 ui8) { rri(0x73980000, vd, vj, ui8 & 0xFF); }

void MOVE(LoongArch64Reg rd, LoongArch64Reg rj) { OR(rd, rj, R_ZERO); }
void JR(LoongArch64Reg rj) { JIRL(R_ZERO, rj, 0); }
void RET(void) { JIRL(R_ZERO, R_RA, 0); }

/* ---- What may take several ---- */

void LI(LoongArch64Reg rd, u64 value)
{
	const s64 v = (s64)value;

	if (sign_reduce(v, 12) == v)
	{
		ADDI_D(rd, R_ZERO, (s16)v);
		return;
	}
	LU12I_W(rd, (s32)((value >> 12) & 0xFFFFF));
	ORI(rd, rd, (u16)(value & 0xFFF));
	if (sign_reduce(v, 32) == v)
		return;
	LU32I_D(rd, (s32)((value >> 32) & 0xFFFFF));
	if (sign_reduce(v, 52) != v)
		LU52I_D(rd, rd, (s16)(v >> 52));
}

void LI_PTR(LoongArch64Reg rd, const volatile void *ptr)
{
	LI(rd, (u64)(uintptr_t)ptr);
}

void LI_FLOAT(LoongArch64Reg rd, float value)
{
	s32 bits;

	memcpy(&bits, &value, sizeof(bits));
	LI(rd, (u64)(s64)bits);
}

void QuickFLI(LoongArch64Reg fd, float value, LoongArch64Reg scratchreg)
{
	LI_FLOAT(scratchreg, value);
	MOVGR2FR_W(fd, scratchreg);
}

static void quick_jump(LoongArch64Reg scratchreg, LoongArch64Reg rd, const void *dst)
{
	if (in_range(dst, 28))
		branch(rd == R_RA ? 0x54000000 : 0x50000000, dst);
	else
	{
		const s64 lower = sign_reduce((s64)(intptr_t)dst, 18);

		LI(scratchreg, (u64)((s64)(intptr_t)dst - lower));
		JIRL(rd, scratchreg, (s32)lower);
	}
}

void QuickJ(LoongArch64Reg scratchreg, const void *dst)
{
	quick_jump(scratchreg, R_ZERO, dst);
}

void QuickCallFunction(const void *func, LoongArch64Reg scratchreg)
{
	quick_jump(scratchreg, R_RA, func);
}

#endif
