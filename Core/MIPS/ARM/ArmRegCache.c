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
#if PPSSPP_ARCH(ARM)

#include "Common/LogC.h"
#include "Core/MIPS/ARM/ArmRegCache.h"
#include "Core/MIPS/MIPSAnalyst.h"

/* Where the value of one of the guest's registers is */
enum
{
	ML_MEM,
	ML_IMM,
	ML_ARMREG,
	/* With the start of the memory added. Memory has the value too. */
	ML_ARMREG_AS_PTR,
	/* In a register, and known */
	ML_ARMREG_IMM
};

typedef struct mips_reg_t
{
	int loc;
	ARMReg reg; /* R0 to R15 or INVALID_REG */
	u32 imm;
	bool locked;
} mips_reg_t;

typedef struct arm_reg_t
{
	int preg; /* or MIPS_REG_INVALID */
	bool dirty;
} arm_reg_t;

/* Those that are free for any register */
static const u8 allocation_order[] = { R1, R2, R3, R4, R5, R6, R12 };
#define NUM_ALLOCATED ((int)sizeof(allocation_order))

static mips_reg_t mr[NUM_MIPS_GPRS];
static arm_reg_t ar[16];
static u32 compiler_pc;

void gpr_start(void)
{
	int i;

	for (i = 0; i < 16; i++)
	{
		ar[i].preg  = MIPS_REG_INVALID;
		ar[i].dirty = false;
	}
	for (i = 0; i < NUM_MIPS_GPRS; i++)
	{
		mr[i].loc    = ML_MEM;
		mr[i].reg    = INVALID_REG;
		mr[i].imm    = 0;
		mr[i].locked = false;
	}
}

void gpr_set_pc(u32 pc)
{
	compiler_pc = pc;
}

int gpr_offset(int preg)
{
	switch (preg)
	{
	case MIPS_REG_HI: return (int)offsetof(MIPSState, hi);
	case MIPS_REG_LO: return (int)offsetof(MIPSState, lo);
	case MIPS_REG_FPCOND: return (int)offsetof(MIPSState, fpcond);
	case MIPS_REG_VFPUCC: return (int)offsetof(MIPSState, vfpuCtrl[VFPU_CTRL_CC]);
	default: return preg * 4;
	}
}

static bool in_reg(int preg)
{
	return mr[preg].loc == ML_ARMREG || mr[preg].loc == ML_ARMREG_IMM;
}

bool gpr_is_in_ram(int preg)
{
	return mr[preg].loc == ML_MEM;
}

void gpr_write_imm(ARMReg reg, u32 imm)
{
	Operand2 op2;
	bool inverse;
	int i;

	if (!TryMakeOperand2_AllowInverse(imm, &op2, &inverse))
	{
		/* TODO: All sorts of things are possible here, shifted adds, ands/ors, etc. */
		for (i = 0; i < NUM_MIPS_GPRS; i++)
		{
			const mips_reg_t *m = &mr[i];

			if (m->loc != ML_ARMREG_IMM)
				continue;
			if (m->imm - imm < 256)
			{
				SUB(reg, m->reg, IMM(m->imm - imm));
				return;
			}
			if (imm - m->imm < 256)
			{
				ADD(reg, m->reg, IMM(imm - m->imm));
				return;
			}
			/* This could be common when using an address. */
			if ((m->imm & 0x3FFFFFFF) == imm)
			{
				BIC(reg, m->reg, IMM_ROT(0xC0, 4));
				return;
			}
		}
	}
	MOVI2R(reg, imm);
}

/* Loads it into reg, which is free. */
static void map_to(ARMReg reg, int preg, int flags)
{
	mips_reg_t *m = &mr[preg];
	int loc = ML_ARMREG;

	ar[reg].dirty = (flags & MAP_DIRTY) != 0;
	if ((flags & MAP_NOINIT) == MAP_NOINIT)
		;
	else if (preg == MIPS_REG_ZERO)
	{
		MOV(reg, IMM(0));
		m->imm = 0;
		loc = ML_ARMREG_IMM;
	}
	else if (m->loc == ML_MEM)
		LDR(reg, CTXREG, gpr_offset(preg));
	else if (m->loc == ML_IMM)
	{
		gpr_write_imm(reg, m->imm);
		/* Memory doesn't have it yet. */
		ar[reg].dirty = true;
		if (!(flags & MAP_DIRTY))
			loc = ML_ARMREG_IMM;
	}
	m->loc       = loc;
	m->reg       = reg;
	ar[reg].preg = preg;
}

/* INVALID_REG if all are locked. Those that are written before the block's next instructions read them come first,
 * and then, with unused_only, those that aren't read. */
static ARMReg best_to_spill(bool unused_only, bool *clobbered)
{
	enum { LOOKAHEAD_OPS = 30 };
	int i;

	*clobbered = false;
	for (i = 0; i < NUM_ALLOCATED; i++)
	{
		const ARMReg reg = allocation_order[i];
		const enum MIPSGPReg preg = (enum MIPSGPReg)ar[reg].preg;

		if (preg != MIPS_REG_INVALID && mr[preg].locked)
			continue;
		if (mips_is_register_clobbered(preg, compiler_pc, LOOKAHEAD_OPS))
		{
			*clobbered = true;
			return reg;
		}
		if (!unused_only || !mips_is_register_used(preg, compiler_pc, LOOKAHEAD_OPS))
			return reg;
	}
	return INVALID_REG;
}

static void flush_arm_reg(ARMReg reg)
{
	const int preg = ar[reg].preg;

	if (preg == MIPS_REG_INVALID)
		return;
	/* What is known doesn't have to be written yet. */
	if (mr[preg].loc == ML_ARMREG_IMM || preg == MIPS_REG_ZERO)
		mr[preg].loc = ML_IMM;
	else
	{
		if (ar[reg].dirty && mr[preg].loc == ML_ARMREG)
			STR(reg, CTXREG, gpr_offset(preg));
		mr[preg].loc = ML_MEM;
	}
	mr[preg].reg  = INVALID_REG;
	ar[reg].dirty = false;
	ar[reg].preg  = MIPS_REG_INVALID;
}

static ARMReg allocate(int preg)
{
	bool clobbered;
	ARMReg reg;
	int i;

	/* The first of the guest's registers have their own ones, if those are free, so that they can be written at once. */
	if (preg > MIPS_REG_ZERO && preg <= NUM_ALLOCATED && ar[allocation_order[preg - 1]].preg == MIPS_REG_INVALID)
		return allocation_order[preg - 1];
	for (i = 0; i < NUM_ALLOCATED; i++)
	{
		if (ar[allocation_order[i]].preg == MIPS_REG_INVALID)
			return allocation_order[i];
	}
	/* TODO: Use age or something to choose which register to spill? */
	reg = best_to_spill(true, &clobbered);
	if (reg == INVALID_REG)
		reg = best_to_spill(false, &clobbered);
	if (reg == INVALID_REG)
		ERROR_LOG(LOG_JIT, "Out of spillable registers at PC %08x!!!", compiler_pc);
	else if (clobbered)
		gpr_discard(ar[reg].preg);
	else
		flush_arm_reg(reg);
	return reg;
}

ARMReg gpr_map(int preg, int flags)
{
	mips_reg_t *m = &mr[preg];
	ARMReg reg    = m->reg;

	if (m->loc == ML_MEM || m->loc == ML_IMM)
	{
		reg = allocate(preg);
		if (reg != INVALID_REG)
			map_to(reg, preg, flags);
		return reg;
	}

	/* It has a register already. */
	if (m->loc == ML_ARMREG_AS_PTR)
	{
		if ((flags & MAP_NOINIT) != MAP_NOINIT)
			LDR(reg, CTXREG, gpr_offset(preg));
		m->loc = ML_ARMREG;
	}
	if (flags & MAP_DIRTY)
	{
		/* What was known isn't true any more. */
		m->loc        = ML_ARMREG;
		ar[reg].dirty = true;
	}
	return reg;
}

ARMReg gpr_map_as_pointer(int preg)
{
	ARMReg reg = mr[preg].reg;

	if (mr[preg].loc == ML_ARMREG_AS_PTR)
		return reg;
	reg = gpr_map(preg, 0);
	if (ar[reg].dirty)
		STR(reg, CTXREG, gpr_offset(preg));
	/* TODO: If SP, we can probably avoid the top bit clear. */
	BIC(reg, reg, IMM_ROT(0xC0, 4));
	ADD(reg, MEMBASEREG, reg);
	ar[reg].dirty = false;
	mr[preg].loc  = ML_ARMREG_AS_PTR;
	return reg;
}

void gpr_spill_lock(int r1, int r2, int r3, int r4)
{
	mr[r1].locked = true;
	if (r2 != MIPS_REG_INVALID)
		mr[r2].locked = true;
	if (r3 != MIPS_REG_INVALID)
		mr[r3].locked = true;
	if (r4 != MIPS_REG_INVALID)
		mr[r4].locked = true;
}

void gpr_release_locks(void)
{
	int i;

	for (i = 0; i < NUM_MIPS_GPRS; i++)
		mr[i].locked = false;
}

void gpr_map_in_in(int rd, int rs)
{
	gpr_spill_lock(rd, rs, MIPS_REG_INVALID, MIPS_REG_INVALID);
	gpr_map(rd, 0);
	gpr_map(rs, 0);
	gpr_release_locks();
}

void gpr_map_dirty_in(int rd, int rs, bool avoid_load)
{
	gpr_spill_lock(rd, rs, MIPS_REG_INVALID, MIPS_REG_INVALID);
	gpr_map(rd, !avoid_load || rd == rs ? MAP_DIRTY : MAP_NOINIT);
	gpr_map(rs, 0);
	gpr_release_locks();
}

void gpr_map_dirty_in_in(int rd, int rs, int rt, bool avoid_load)
{
	gpr_spill_lock(rd, rs, rt, MIPS_REG_INVALID);
	gpr_map(rd, !avoid_load || rd == rs || rd == rt ? MAP_DIRTY : MAP_NOINIT);
	gpr_map(rt, 0);
	gpr_map(rs, 0);
	gpr_release_locks();
}

void gpr_map_dirty_dirty_in(int rd1, int rd2, int rs, bool avoid_load)
{
	gpr_spill_lock(rd1, rd2, rs, MIPS_REG_INVALID);
	gpr_map(rd1, !avoid_load || rd1 == rs ? MAP_DIRTY : MAP_NOINIT);
	gpr_map(rd2, !avoid_load || rd2 == rs ? MAP_DIRTY : MAP_NOINIT);
	gpr_map(rs, 0);
	gpr_release_locks();
}

void gpr_map_dirty_dirty_in_in(int rd1, int rd2, int rs, int rt, bool avoid_load)
{
	gpr_spill_lock(rd1, rd2, rs, rt);
	gpr_map(rd1, !avoid_load || rd1 == rs || rd1 == rt ? MAP_DIRTY : MAP_NOINIT);
	gpr_map(rd2, !avoid_load || rd2 == rs || rd2 == rt ? MAP_DIRTY : MAP_NOINIT);
	gpr_map(rt, 0);
	gpr_map(rs, 0);
	gpr_release_locks();
}

ARMReg gpr_R(int preg)
{
	if (in_reg(preg))
		return mr[preg].reg;
	ERROR_LOG(LOG_JIT, "Reg %i not in arm reg. compilerPC = %08x", preg, compiler_pc);
	return INVALID_REG;
}

ARMReg gpr_RPtr(int preg)
{
	if (mr[preg].loc == ML_ARMREG_AS_PTR)
		return mr[preg].reg;
	ERROR_LOG(LOG_JIT, "Reg %i not in arm reg as pointer. compilerPC = %08x", preg, compiler_pc);
	return INVALID_REG;
}

void gpr_set_imm(int preg, u32 value)
{
	mips_reg_t *m = &mr[preg];

	if (preg == MIPS_REG_ZERO)
		return;
	/* It may stay in its register if it's the same. */
	if (m->loc == ML_ARMREG_IMM && m->imm == value)
		return;
	if (m->reg != INVALID_REG)
	{
		ar[m->reg].preg  = MIPS_REG_INVALID;
		ar[m->reg].dirty = false;
	}
	m->loc = ML_IMM;
	m->imm = value;
	m->reg = INVALID_REG;
}

bool gpr_is_imm(int preg)
{
	return preg == MIPS_REG_ZERO || mr[preg].loc == ML_IMM || mr[preg].loc == ML_ARMREG_IMM;
}

u32 gpr_get_imm(int preg)
{
	return preg == MIPS_REG_ZERO ? 0 : mr[preg].imm;
}

void gpr_discard(int preg)
{
	mips_reg_t *m = &mr[preg];

	if (m->reg != INVALID_REG)
	{
		ar[m->reg].dirty = false;
		ar[m->reg].preg  = MIPS_REG_INVALID;
	}
	m->loc = preg == MIPS_REG_ZERO ? ML_IMM : ML_MEM;
	m->reg = INVALID_REG;
	m->imm = 0;
}

static void flush(int preg)
{
	const mips_reg_t *m = &mr[preg];

	if (preg != MIPS_REG_ZERO)
	{
		if (m->loc == ML_IMM)
		{
			gpr_write_imm(SCRATCH1, m->imm);
			STR(SCRATCH1, CTXREG, gpr_offset(preg));
		}
		else if (m->reg != INVALID_REG && ar[m->reg].dirty)
			STR(m->reg, CTXREG, gpr_offset(preg));
	}
	gpr_discard(preg);
}

/* How many from there on are in ascending registers and have to be written. If flush_imms is set, what is known is
 * loaded to make it more. Only STMIA of the lower 32: hi and lo are elsewhere. */
static int count_sequence(int preg, bool flush_imms)
{
	const int start = preg;
	ARMReg last;

	if (!in_reg(preg) || !ar[mr[preg].reg].dirty)
		return 0;
	last = mr[preg].reg;
	for (preg++; preg < 32; preg++)
	{
		if (in_reg(preg))
		{
			if (mr[preg].reg < last || !ar[mr[preg].reg].dirty)
				break;
		}
		else
		{
			int i;

			if (!flush_imms || mr[preg].loc != ML_IMM)
				break;
			for (i = 0; i < NUM_ALLOCATED; i++)
			{
				if (allocation_order[i] > last && ar[allocation_order[i]].preg == MIPS_REG_INVALID)
					break;
			}
			if (i == NUM_ALLOCATED)
				break;
			/* It has to be in one for STR too. */
			map_to(allocation_order[i], preg, 0);
		}
		last = mr[preg].reg;
	}
	return preg - start;
}

void gpr_flush_all(void)
{
	int preg, count, i;

	/* First what is known, into registers where that helps: others are used below. */
	for (preg = 0; preg < NUM_MIPS_GPRS; preg += count >= 2 ? count : 1)
		count = count_sequence(preg, true);

	for (preg = 0; preg < NUM_MIPS_GPRS; preg += count)
	{
		count = count_sequence(preg, false);
		/* ADD and STMIA are not slower than two of STR. */
		if (count >= 2)
		{
			u32 regs = 0;

			for (i = 0; i < count; i++)
				regs |= 1U << mr[preg + i].reg;
			ADD(SCRATCH1, CTXREG, IMM(gpr_offset(preg)));
			STMIA(SCRATCH1, false, regs);
			for (i = 0; i < count; i++)
				gpr_discard(preg + i);
		}
		else
		{
			flush(preg);
			count = 1;
		}
	}
}

void gpr_flush_before_call(void)
{
	flush_arm_reg(R1);
	flush_arm_reg(R2);
	flush_arm_reg(R3);
	flush_arm_reg(R12);
}

#endif
