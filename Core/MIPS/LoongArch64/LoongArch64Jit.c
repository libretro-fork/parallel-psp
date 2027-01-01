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

#if PPSSPP_ARCH(LOONGARCH64)

#include <stddef.h>

#include "Common/CommonFuncs.h"
#include "Common/CPUDetect.h"
#include "Core/MIPS/IR/IRNative.h"
#include "Core/MIPS/IR/IRRegCache.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MemMapC.h"

const s8 native_saved_gprs[] = { R_RA, R22, R23, R24, R25, R26, R27, R28, R29, R30, R31 };
const s8 native_saved_fprs[] = { F24, F25, F26, F27, F28, F29, F30, F31 };
const int native_num_saved_gprs = ARRAY_SIZE(native_saved_gprs);
const int native_num_saved_fprs = ARRAY_SIZE(native_saved_fprs);

const static_reg_t native_statics[] =
{
	{ MIPS_REG_SP, R22 },
	{ MIPS_REG_V0, R23 },
	{ MIPS_REG_V1, R24 },
	{ MIPS_REG_A0, R25 },
	{ MIPS_REG_A1, R26 },
	{ MIPS_REG_RA, R27 }
};
const int native_num_statics = ARRAY_SIZE(native_statics);

const s8 *native_order(reg_loc_t loc, int *count)
{
	static const s8 general[] =
	{
		R4, R5, R6, R7, R8, R9, R10, R11, R14, R15, R16, R17, R18, R19, R20
	};
	/* First those that survive calls. F8 and F9 are for scratch. */
	static const s8 fp[] =
	{
		F24, F25, F26, F27, F28, F29, F30, F31,
		F0, F1, F2, F3, F4, F5, F6, F7,
		F10, F11, F12, F13, F14, F15, F16, F17, F18, F19, F20, F21, F22, F23
	};

	*count = loc == LOC_REG ? (int)ARRAY_SIZE(general) : (int)ARRAY_SIZE(fp);
	return loc == LOC_REG ? general : fp;
}

void native_init(void)
{
	regs_init(cpu_info.LOONGARCH_LSX, ((uintptr_t)g_memBase & 0xFFFFFFFF) == 0);
}

void native_add_u32(int rd, int rs, int base)
{
	SLLI_D(rd, rs, 32);
	SRLI_D(rd, rd, 32);
	ADD_D(rd, rd, base);
}

void native_load(int reg, IRReg first, int lanes)
{
	const int offset = regs_offset(first);

	if (reg < F0)
	{
		if (lanes == 1)
			LD_W(reg, CTXREG, offset);
		else
			LD_D(reg, CTXREG, offset);
		ir_regs.native[reg].normalized = true;
	}
	else if (lanes == 1)
		FLD_S(reg, CTXREG, offset);
	else if (lanes == 2)
		FLD_D(reg, CTXREG, offset);
	else
		VLD(EncodeRegToV(reg), CTXREG, offset);
}

void native_store(int reg, IRReg first, int lanes)
{
	const int offset = regs_offset(first);

	if (reg < F0)
	{
		if (lanes == 1)
			ST_W(reg, CTXREG, offset);
		else
			ST_D(reg, CTXREG, offset);
	}
	else if (lanes == 1)
		FST_S(reg, CTXREG, offset);
	else if (lanes == 2)
		FST_D(reg, CTXREG, offset);
	else
		VST(EncodeRegToV(reg), CTXREG, offset);
}

void native_adjust_ptr(int reg, bool to_pointer)
{
	if (to_pointer)
		native_add_u32(reg, reg, MEMBASEREG);
	else
		SUB_D(reg, reg, MEMBASEREG);
	ir_regs.native[reg].normalized = false;
}

/* ---- From one lane to several and back ---- */

static bool transfer_to_one(int nreg, int dest, IRReg first, int oldlanes)
{
	IRReg oldfirst = ir_regs.native[nreg].ir;

	/* Is it worth preserving any of the old regs? */
	int numKept = 0;
	int i;

	for (i = 0; i < oldlanes; ++i)
	{
		int freeReg;
		/* Skip whichever one this is extracting. */
		if (oldfirst + i == first)
			continue;
		/* If 0 isn't being transfered, easy to keep in its original reg. */
		if (i == 0 && dest != nreg)
		{
			numKept++;
			continue;
		}

		freeReg = native_find_free(LOC_FREG);
		if (freeReg != -1 && regs_is_read(LOC_FREG, oldfirst + i))
		{
			/* If there's one free, use it.  Don't modify nreg, though. */
			VREPLVEI_W(EncodeRegToV(freeReg), EncodeRegToV(nreg), i);

			/* Update accounting. */
			ir_regs.native[freeReg].dirty = ir_regs.native[nreg].dirty;
			ir_regs.native[freeReg].ir = oldfirst + i;
			ir_regs.ir[oldfirst + i].lane = -1;
			ir_regs.ir[oldfirst + i].native = freeReg;
			numKept++;
		}
	}

	/* Unless all other lanes were kept, store. */
	if (ir_regs.native[nreg].dirty && numKept < oldlanes - 1)
	{
		native_store(nreg, oldfirst, oldlanes);
		/* Set false even for regs that were split out, since they were flushed too. */
		for (i = 0; i < oldlanes; ++i)
			if (ir_regs.ir[oldfirst + i].native != -1)
				ir_regs.native[ir_regs.ir[oldfirst + i].native].dirty = false;
	}

	/* Next, shuffle the desired element into first place. */
	if (ir_regs.ir[first].lane > 0)
		VREPLVEI_W(EncodeRegToV(dest), EncodeRegToV(nreg), ir_regs.ir[first].lane);
	else if (ir_regs.ir[first].lane <= 0 && dest != nreg)
		VREPLVEI_W(EncodeRegToV(dest), EncodeRegToV(nreg), 0);

	/* Now update accounting. */
	for (i = 0; i < oldlanes; ++i)
	{
		ir_reg_t *mreg = &ir_regs.ir[oldfirst + i];

		if (oldfirst + i == first)
		{
			mreg->lane = -1;
			mreg->native = dest;
		}
		else if (mreg->native == nreg && i == 0 && nreg != dest)
		{
			/* Still in the same register, but no longer a vec. */
			mreg->lane = -1;
		}
		else if (mreg->native == nreg)
		{
			/* No longer in a register. */
			mreg->native = -1;
			mreg->lane = -1;
			mreg->loc = LOC_MEM;
		}
	}

	if (dest != nreg)
	{
		ir_regs.native[dest].dirty = ir_regs.native[nreg].dirty;
		if (oldfirst == first)
		{
			ir_regs.native[nreg].ir = IRREG_INVALID;
			ir_regs.native[nreg].dirty = false;
		}
	}
	ir_regs.native[dest].ir = first;

	return true;
}

static bool transfer_to_four(int nreg, int dest, IRReg first, int lanes)
{
	int cur[4];
	int numInRegs = 0;
	u8 blendMask = 0;
	int i;

	for (i = 0; i < lanes; ++i)
	{
		if (ir_regs.ir[first + i].lane != -1 || (i != 0 && ir_regs.ir[first + i].locked_at >= ir_regs.index))
		{
			/* Can't do it, either double mapped or overlapping vec. */
			return false;
		}

		if (ir_regs.ir[first + i].native == -1)
		{
			cur[i] = INVALID_REG;
			blendMask |= 1 << i;
		}
		else
		{
			cur[i] = ir_regs.ir[first + i].native;
			numInRegs++;
		}
	}

	/* Shouldn't happen, this should only get called to transfer one in a reg. */
	if (numInRegs == 0)
		return false;

	/* If everything's currently in a reg, move it into this reg. */
	if (lanes == 4)
	{
		/* Go with an exhaustive approach, only 15 possibilities... */
		if (blendMask == 0)
		{
			/* y = yw##, x = xz##, dest = xyzw. */
			VILVL_W(EncodeRegToV(cur[1]), EncodeRegToV(cur[3]), EncodeRegToV(cur[1]));
			VILVL_W(EncodeRegToV(cur[0]), EncodeRegToV(cur[2]), EncodeRegToV(cur[0]));
			VILVL_W(EncodeRegToV(dest), EncodeRegToV(cur[1]), EncodeRegToV(cur[0]));
		}
		else if (blendMask == 0x1)
		{
			/* y = yw##, w = x###, w = xz##, dest = xyzw. */
			VILVL_W(EncodeRegToV(cur[1]), EncodeRegToV(cur[3]), EncodeRegToV(cur[1]));
			FLD_S(SCRATCHF1, CTXREG, regs_offset(first + 0));
			VEXTRINS_W(EncodeRegToV(cur[3]), EncodeRegToV(SCRATCHF1), 0);
			VILVL_W(EncodeRegToV(cur[3]), EncodeRegToV(cur[2]), EncodeRegToV(cur[3]));
			VILVL_W(EncodeRegToV(dest), EncodeRegToV(cur[1]), EncodeRegToV(cur[3]));
		}
		else if (blendMask == 0x2)
		{
			/* x = xz##, z = y###, z = yw##, dest = xyzw. */
			VILVL_W(EncodeRegToV(cur[0]), EncodeRegToV(cur[2]), EncodeRegToV(cur[0]));
			FLD_S(SCRATCHF1, CTXREG, regs_offset(first + 1));
			VEXTRINS_W(EncodeRegToV(cur[2]), EncodeRegToV(SCRATCHF1), 0);
			VILVL_W(EncodeRegToV(cur[2]), EncodeRegToV(cur[3]), EncodeRegToV(cur[2]));
			VILVL_W(EncodeRegToV(dest), EncodeRegToV(cur[2]), EncodeRegToV(cur[0]));
		}
		else if (blendMask == 0x3 && (first & 1) == 0)
		{
			/* z = zw##, w = xy##, dest = xyzw.  Mixed lane sizes. */
			VILVL_W(EncodeRegToV(cur[2]), EncodeRegToV(cur[3]), EncodeRegToV(cur[2]));
			FLD_D(SCRATCHF1, CTXREG, regs_offset(first + 0));
			VEXTRINS_D(EncodeRegToV(cur[3]), EncodeRegToV(SCRATCHF1), 0);
			VILVL_D(EncodeRegToV(dest), EncodeRegToV(cur[2]), EncodeRegToV(cur[3]));
		}
		else if (blendMask == 0x4)
		{
			/* y = yw##, w = z###, x = xz##, dest = xyzw. */
			VILVL_W(EncodeRegToV(cur[1]), EncodeRegToV(cur[3]), EncodeRegToV(cur[1]));
			FLD_S(SCRATCHF1, CTXREG, regs_offset(first + 2));
			VEXTRINS_W(EncodeRegToV(cur[3]), EncodeRegToV(SCRATCHF1), 0);
			VILVL_W(EncodeRegToV(cur[0]), EncodeRegToV(cur[3]), EncodeRegToV(cur[0]));
			VILVL_W(EncodeRegToV(dest), EncodeRegToV(cur[1]), EncodeRegToV(cur[0]));
		}
		else if (blendMask == 0x5 && (first & 3) == 0)
		{
			/* y = yw##, w=x#z#, w = xz##, dest = xyzw. */
			VILVL_W(EncodeRegToV(cur[1]), EncodeRegToV(cur[3]), EncodeRegToV(cur[1]));
			VLD(EncodeRegToV(cur[3]), CTXREG, regs_offset(first));
			VPICKEV_W(EncodeRegToV(cur[3]), EncodeRegToV(cur[3]), EncodeRegToV(cur[3]));
			VILVL_W(EncodeRegToV(dest), EncodeRegToV(cur[1]), EncodeRegToV(cur[3]));
		}
		else if (blendMask == 0x6 && (first & 3) == 0)
		{
			if (dest == cur[0])
			{
				/* w = wx##, dest = #yz#, dest = xyz#, dest = xyzw. */
				VILVL_W(EncodeRegToV(cur[3]), EncodeRegToV(cur[0]), EncodeRegToV(cur[3]));
				VLD(EncodeRegToV(dest), CTXREG, regs_offset(first));
				VEXTRINS_W(EncodeRegToV(dest), EncodeRegToV(cur[3]), 1);
				VEXTRINS_W(EncodeRegToV(dest), EncodeRegToV(cur[3]), (3 << 4));
			}
			else
			{
				/* Assumes dest may equal cur[3].
				 * x = xw##, dest = #yz#, dest = xyz#, dest = xyzw. */
				VILVL_W(EncodeRegToV(cur[0]), EncodeRegToV(cur[3]), EncodeRegToV(cur[0]));
				VLD(EncodeRegToV(dest), CTXREG, regs_offset(first));
				VEXTRINS_W(EncodeRegToV(dest), EncodeRegToV(cur[0]), 0);
				VEXTRINS_W(EncodeRegToV(dest), EncodeRegToV(cur[0]), (3 << 4 | 1));
			}
		}
		else if (blendMask == 0x7 && (first & 3) == 0 && dest != cur[3])
		{
			/* dest = xyz#, dest = xyzw. */
			VLD(EncodeRegToV(dest), CTXREG, regs_offset(first));
			VEXTRINS_W(EncodeRegToV(dest), EncodeRegToV(cur[3]), (3 << 4));
		}
		else if (blendMask == 0x8)
		{
			/* x = xz##, z = w###, y = yw##, dest = xyzw. */
			VILVL_W(EncodeRegToV(cur[0]), EncodeRegToV(cur[2]), EncodeRegToV(cur[0]));
			FLD_S(SCRATCHF1, CTXREG, regs_offset(first + 3));
			VEXTRINS_W(EncodeRegToV(cur[2]), EncodeRegToV(SCRATCHF1), 0);
			VILVL_W(EncodeRegToV(cur[1]), EncodeRegToV(cur[2]), EncodeRegToV(cur[1]));
			VILVL_W(EncodeRegToV(dest), EncodeRegToV(cur[1]), EncodeRegToV(cur[0]));
		}
		else if (blendMask == 0x9 && (first & 3) == 0)
		{
			if (dest == cur[1])
			{
				/* w = zy##, dest = x##w, dest = xy#w, dest = xyzw. */
				VILVL_W(EncodeRegToV(cur[2]), EncodeRegToV(cur[1]), EncodeRegToV(cur[2]));
				VLD(EncodeRegToV(dest), CTXREG, regs_offset(first));
				VEXTRINS_W(EncodeRegToV(dest), EncodeRegToV(cur[2]), (1 << 4 | 1));
				VEXTRINS_W(EncodeRegToV(dest), EncodeRegToV(cur[2]), (2 << 4));
			}
			else
			{
				/* Assumes dest may equal cur[2].
				 * y = yz##, dest = x##w, dest = xy#w, dest = xyzw. */
				VILVL_W(EncodeRegToV(cur[1]), EncodeRegToV(cur[2]), EncodeRegToV(cur[1]));
				VLD(EncodeRegToV(dest), CTXREG, regs_offset(first));
				VEXTRINS_W(EncodeRegToV(dest), EncodeRegToV(cur[1]), (1 << 4));
				VEXTRINS_W(EncodeRegToV(dest), EncodeRegToV(cur[1]), (2 << 4 | 1));
			}
		}
		else if (blendMask == 0xA && (first & 3) == 0)
		{
			/* x = xz##, z = #y#w, z=yw##, dest = xyzw. */
			VILVL_W(EncodeRegToV(cur[0]), EncodeRegToV(cur[2]), EncodeRegToV(cur[0]));
			VLD(EncodeRegToV(cur[2]), CTXREG, regs_offset(first));
			VPICKOD_W(EncodeRegToV(cur[2]), EncodeRegToV(cur[2]), EncodeRegToV(cur[2]));
			VILVL_W(EncodeRegToV(dest), EncodeRegToV(cur[2]), EncodeRegToV(cur[0]));
		}
		else if (blendMask == 0xB && (first & 3) == 0 && dest != cur[2])
		{
			/* dest = xy#w, dest = xyzw. */
			VLD(EncodeRegToV(dest), CTXREG, regs_offset(first));
			VEXTRINS_W(EncodeRegToV(dest), EncodeRegToV(cur[2]), (2 << 4));
		}
		else if (blendMask == 0xC && (first & 1) == 0)
		{
			/* x = xy##, y = zw##, dest = xyzw.  Mixed lane sizes. */
			VILVL_W(EncodeRegToV(cur[0]), EncodeRegToV(cur[1]), EncodeRegToV(cur[0]));
			FLD_D(SCRATCHF1, CTXREG, regs_offset(first + 2));
			VEXTRINS_D(EncodeRegToV(cur[1]), EncodeRegToV(SCRATCHF1), 0);
			VILVL_D(EncodeRegToV(dest), EncodeRegToV(cur[1]), EncodeRegToV(cur[0]));
		}
		else if (blendMask == 0xD && (first & 3) == 0 && dest != cur[1])
		{
			/* dest = x#zw, dest = xyzw. */
			VLD(EncodeRegToV(dest), CTXREG, regs_offset(first));
			VEXTRINS_W(EncodeRegToV(dest), EncodeRegToV(cur[1]), (1 << 4));
		}
		else if (blendMask == 0xE && (first & 3) == 0 && dest != cur[0])
		{
			/* dest = #yzw, dest = xyzw. */
			VLD(EncodeRegToV(dest), CTXREG, regs_offset(first));
			VEXTRINS_W(EncodeRegToV(dest), EncodeRegToV(cur[0]), 0);
		}
		else if (blendMask == 0xE && (first & 3) == 0)
		{
			/* If dest == cur[0] (which may be common), we need a temp... */
			int freeReg = native_find_free(LOC_FREG);
			/* Very unfortunate. */
			if (freeReg == INVALID_REG)
				return false;

			/* free = x###, dest = #yzw, dest = xyzw. */
			VREPLVEI_W(EncodeRegToV(freeReg), EncodeRegToV(cur[0]), 0);
			VLD(EncodeRegToV(dest), CTXREG, regs_offset(first));
			VEXTRINS_W(EncodeRegToV(dest), EncodeRegToV(freeReg), 0);
		}
		else
		{
			return false;
		}
	}
	else
	{
		return false;
	}

	ir_regs.ir[first].lane = 0;
	for (i = 0; i < lanes; ++i)
	{
		if (ir_regs.ir[first + i].native != -1)
		{
			/* If this was dirty, the combined reg is now dirty. */
			if (ir_regs.native[ir_regs.ir[first + i].native].dirty)
				ir_regs.native[dest].dirty = true;

			/* Throw away the other register we're no longer using. */
			if (i != 0)
				native_discard(ir_regs.ir[first + i].native);
		}

		/* And set it as using the new one. */
		ir_regs.ir[first + i].lane = i;
		ir_regs.ir[first + i].loc = LOC_FREG;
		ir_regs.ir[first + i].native = dest;
	}

	if (dest != nreg)
	{
		ir_regs.native[dest].ir = first;
		ir_regs.native[nreg].ir = IRREG_INVALID;
		ir_regs.native[nreg].dirty = false;
	}

	return true;
}

bool native_transfer(int reg, int dest, reg_loc_t loc, IRReg first, int lanes, int flags)
{
	const int old_first = ir_regs.native[reg].ir;
	int old_lanes = 0;

	if (ir_regs.ir[old_first].is_static || loc != LOC_FREG || flags == MAP_NOINIT)
		return false;
	while (ir_regs.ir[old_first + old_lanes].native == reg)
		old_lanes++;
	if (lanes == 1)
		return transfer_to_one(reg, dest, first, old_lanes);
	return old_lanes == 1 && transfer_to_four(reg, dest, first, lanes);
}

void regs_flush_before_call(void)
{
	int i;

	for (i = R4; i <= R20; i++)
		native_flush(i);
	for (i = F0; i <= F23; i++)
		native_flush(i);
	/* F24 to F31 survive calls, but only the lower half of a vector does. */
	for (i = F24; i <= F31; i++)
		if (ir_regs.native[i].ir != IRREG_INVALID && regs_fpr_lanes(ir_regs.native[i].ir - 32) > 2)
			native_flush(i);
}

void native_restore_rounding(void)
{
	MOVGR2FCSR(FCSR3, R_ZERO);
}

void native_apply_rounding(void)
{
	FixupBranch skip;

	/* The modes have the same numbers. There is no flush to zero. */
	LD_WU(SCRATCH2, CTXREG, offsetof(MIPSState, fcr31));
	ANDI(SCRATCH2, SCRATCH2, 3);
	/* FMUL wouldn't be exact otherwise, and games (Patapon) don't come out of loops. */
	SLLI_D(SCRATCH2, SCRATCH2, 8);
	skip = BEQZ(SCRATCH2);
	MOVGR2FCSR(FCSR3, SCRATCH2);
	SetJumpTarget(skip);
}

#endif
