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
#if PPSSPP_ARCH(ARM64)

#include "Common/LogC.h"
#include "Core/MemMapC.h"
#include "Core/MIPS/ARM64/Arm64RegCache.h"
#include "Core/MIPS/MIPSAnalyst.h"

/* Where the value of one of the guest's registers is */
enum
{
	ML_MEM,
	ML_IMM,
	ML_ARMREG,
	/* With the start of the memory added, if that isn't done by pointerify */
	ML_ARMREG_AS_PTR,
	/* In a register, and known */
	ML_ARMREG_IMM
};

typedef struct mips_reg_t
{
	int loc;
	ARM64Reg reg; /* W0 to W30 or INVALID_REG */
	u64 imm;
	bool locked;
	bool is_static;
} mips_reg_t;

typedef struct arm_reg_t
{
	int preg; /* or MIPS_REG_INVALID */
	bool dirty;
	bool pointerified;
	bool temp;
} arm_reg_t;

/* Those that are free for any register */
#define LAST_ALLOCATED W15
#define NUM_ARM_GPRS   31

bool arm64_pointerify;

static mips_reg_t mr[NUM_MIPS_GPRS];
static arm_reg_t ar[NUM_ARM_GPRS];
static u32 compiler_pc;

/* The one that points to the stack is worth the most as a pointer. */
static const struct
{
	int preg;
	ARM64Reg reg;
	bool pointer;
} statics[] =
{
	{ MIPS_REG_SP, W19, true },
	{ MIPS_REG_V0, W20, false },
	{ MIPS_REG_V1, W22, false },
	{ MIPS_REG_A0, W21, false },
	{ MIPS_REG_RA, W23, false }
};
#define NUM_STATICS ((int)(sizeof(statics) / sizeof(statics[0])))

void gpr_start(void)
{
	int i;

	for (i = 0; i < NUM_ARM_GPRS; i++)
	{
		ar[i].preg         = MIPS_REG_INVALID;
		ar[i].dirty        = false;
		ar[i].pointerified = false;
		ar[i].temp         = false;
	}
	for (i = 0; i < NUM_MIPS_GPRS; i++)
	{
		mr[i].loc       = ML_MEM;
		mr[i].reg       = INVALID_REG;
		mr[i].imm       = 0;
		mr[i].locked    = false;
		mr[i].is_static = false;
	}
	for (i = 0; i < NUM_STATICS; i++)
	{
		mips_reg_t *m = &mr[statics[i].preg];

		ar[statics[i].reg].preg         = statics[i].preg;
		ar[statics[i].reg].pointerified = statics[i].pointer && arm64_pointerify;
		m->loc       = ML_ARMREG;
		m->reg       = statics[i].reg;
		m->locked    = true;
		m->is_static = true;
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

static void write_pointerify(ARM64Reg reg)
{
	MOVK(EncodeRegTo64(reg), (u32)((u64)(uintptr_t)g_memBase >> 32), 32);
}

static void write_unpointerify(ARM64Reg reg)
{
	SUB(EncodeRegTo64(reg), EncodeRegTo64(reg), MEMBASEREG);
}

void gpr_write_load_statics(void)
{
	int i;

	for (i = 0; i < NUM_STATICS; i++)
	{
		LDR(INDEX_UNSIGNED, statics[i].reg, CTXREG, gpr_offset(statics[i].preg));
		if (statics[i].pointer && arm64_pointerify)
			write_pointerify(statics[i].reg);
	}
}

void gpr_write_save_statics(void)
{
	int i;

	for (i = 0; i < NUM_STATICS; i++)
		STR(INDEX_UNSIGNED, statics[i].reg, CTXREG, gpr_offset(statics[i].preg));
}

static bool in_reg(int preg)
{
	return mr[preg].loc == ML_ARMREG || mr[preg].loc == ML_ARMREG_IMM;
}

bool gpr_is_in_ram(int preg)
{
	return mr[preg].loc == ML_MEM;
}

bool gpr_is_mapped_as_pointer(int preg)
{
	return mr[preg].loc == ML_ARMREG_AS_PTR || (mr[preg].loc == ML_ARMREG && ar[mr[preg].reg].pointerified);
}

void gpr_mark_dirty(ARM64Reg reg)
{
	ar[reg].dirty = true;
}

/* Loads it into reg, which is free. */
static void map_to(ARM64Reg reg, int preg, int flags)
{
	mips_reg_t *m = &mr[preg];
	int loc = ML_ARMREG;

	ar[reg].dirty = (flags & MAP_DIRTY) != 0;
	if ((flags & MAP_NOINIT) == MAP_NOINIT)
		;
	else if (preg == MIPS_REG_ZERO)
	{
		MOVI2R(reg, 0);
		m->imm = 0;
		loc = ML_ARMREG_IMM;
	}
	else if (m->loc == ML_MEM)
		/* hi is the upper half of lo. */
		LDR(INDEX_UNSIGNED, preg == MIPS_REG_LO ? EncodeRegTo64(reg) : reg, CTXREG, gpr_offset(preg));
	else if (m->loc == ML_IMM)
	{
		MOVI2R(reg, m->imm);
		/* Memory doesn't have it yet. */
		ar[reg].dirty = true;
		if (!(flags & MAP_DIRTY))
			loc = ML_ARMREG_IMM;
	}
	m->loc = loc;
	m->reg = reg;
	ar[reg].preg         = preg;
	ar[reg].pointerified = false;
}

/* INVALID_REG if all are locked. Those that aren't written before the block's next instructions read them come first,
 * and then, with unused_only, those that aren't read. */
static ARM64Reg best_to_spill(bool unused_only, bool *clobbered)
{
	enum { LOOKAHEAD_OPS = 30 };
	ARM64Reg reg;

	*clobbered = false;
	for (reg = W0; reg <= LAST_ALLOCATED; reg++)
	{
		const enum MIPSGPReg preg = (enum MIPSGPReg)ar[reg].preg;

		if (ar[reg].temp || (preg != MIPS_REG_INVALID && mr[preg].locked))
			continue;
		if (mips_is_register_clobbered(preg, compiler_pc, LOOKAHEAD_OPS)
			&& (preg != MIPS_REG_LO || mips_is_register_clobbered(MIPS_REG_HI, compiler_pc, LOOKAHEAD_OPS)))
		{
			*clobbered = true;
			return reg;
		}
		if (!unused_only || !mips_is_register_used(preg, compiler_pc, LOOKAHEAD_OPS))
			return reg;
	}
	return INVALID_REG;
}

static void flush_arm_reg(ARM64Reg reg);

static ARM64Reg allocate(void)
{
	bool clobbered;
	ARM64Reg reg;

	for (reg = W0; reg <= LAST_ALLOCATED; reg++)
	{
		if (ar[reg].preg == MIPS_REG_INVALID && !ar[reg].temp)
			return reg;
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

ARM64Reg gpr_lock_temp(void)
{
	const ARM64Reg reg = allocate();

	if (reg != INVALID_REG)
		ar[reg].temp = true;
	return reg;
}

ARM64Reg gpr_try_map_temp_imm(int preg)
{
	int i;

	if (in_reg(preg))
		return mr[preg].reg;
	if (mr[preg].loc != ML_IMM)
		return INVALID_REG;
	if (mr[preg].imm == 0)
		return WZR;
	for (i = 0; i < NUM_MIPS_GPRS; i++)
	{
		if (mr[i].loc == ML_ARMREG_IMM && mr[i].imm == mr[preg].imm)
			return mr[i].reg;
	}
	return INVALID_REG;
}

ARM64Reg gpr_map(int preg, int flags)
{
	const bool load = (flags & MAP_NOINIT) != MAP_NOINIT;
	mips_reg_t *m;
	ARM64Reg reg;

	if (preg == MIPS_REG_HI || preg == MIPS_REG_INVALID)
	{
		ERROR_LOG(LOG_JIT, "Cannot map register %d", preg);
		return INVALID_REG;
	}
	m   = &mr[preg];
	reg = m->reg;
	if (m->loc == ML_MEM || (m->loc == ML_IMM && !m->is_static))
	{
		reg = allocate();
		if (reg != INVALID_REG)
			map_to(reg, preg, flags);
		return reg;
	}

	/* It has a register already. */
	if (m->loc == ML_IMM && load)
	{
		MOVI2R(reg, m->imm);
		m->loc = ML_ARMREG_IMM;
		ar[reg].pointerified = false;
	}
	else if (m->loc == ML_ARMREG_AS_PTR)
	{
		if (load)
			write_unpointerify(reg);
		m->loc = ML_ARMREG;
	}
	if (flags & MAP_DIRTY)
	{
		/* What was known isn't true any more. */
		m->loc = ML_ARMREG;
		ar[reg].dirty        = true;
		ar[reg].pointerified = false;
	}
	return reg;
}

ARM64Reg gpr_map_as_pointer(int preg)
{
	ARM64Reg reg = mr[preg].reg;

	if (mr[preg].loc == ML_ARMREG_AS_PTR)
		return reg;
	if (!in_reg(preg))
		reg = gpr_map(preg, 0);
	if (reg == INVALID_REG)
		return reg;
	mr[preg].loc = ML_ARMREG;
	if (!arm64_pointerify)
	{
#ifdef MASKED_PSP_MEMORY
		ANDI2R(EncodeRegTo64(reg), EncodeRegTo64(reg), 0x3FFFFFFF, INVALID_REG);
#endif
		ADD(EncodeRegTo64(reg), EncodeRegTo64(reg), MEMBASEREG);
		mr[preg].loc = ML_ARMREG_AS_PTR;
	}
	else if (!ar[reg].pointerified)
	{
		write_pointerify(reg);
		ar[reg].pointerified = true;
	}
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

static void release_lock(int preg)
{
	mr[preg].locked = mr[preg].is_static;
}

void gpr_release_locks(void)
{
	int i;

	for (i = 0; i < NUM_MIPS_GPRS; i++)
		release_lock(i);
	for (i = 0; i < NUM_ARM_GPRS; i++)
		ar[i].temp = false;
}

void gpr_map_in_in(int rd, int rs)
{
	gpr_spill_lock(rd, rs, MIPS_REG_INVALID, MIPS_REG_INVALID);
	gpr_map(rd, 0);
	gpr_map(rs, 0);
	release_lock(rd);
	release_lock(rs);
}

void gpr_map_dirty_in(int rd, int rs, bool avoid_load)
{
	gpr_spill_lock(rd, rs, MIPS_REG_INVALID, MIPS_REG_INVALID);
	gpr_map(rd, !avoid_load || rd == rs ? MAP_DIRTY : MAP_NOINIT);
	gpr_map(rs, 0);
	release_lock(rd);
	release_lock(rs);
}

void gpr_map_dirty_in_in(int rd, int rs, int rt, bool avoid_load)
{
	gpr_spill_lock(rd, rs, rt, MIPS_REG_INVALID);
	gpr_map(rd, !avoid_load || rd == rs || rd == rt ? MAP_DIRTY : MAP_NOINIT);
	gpr_map(rt, 0);
	gpr_map(rs, 0);
	release_lock(rd);
	release_lock(rs);
	release_lock(rt);
}

/* The register to write to memory, INVALID_REG if memory has it or there is none */
static ARM64Reg reg_for_flush(int preg)
{
	const mips_reg_t *m = &mr[preg];

	if (m->is_static || preg == MIPS_REG_ZERO)
		return INVALID_REG;
	/* Another one may have the same value. */
	if (m->loc == ML_IMM)
		return gpr_try_map_temp_imm(preg);
	if (!in_reg(preg) || !ar[m->reg].dirty)
		return INVALID_REG;
	return preg == MIPS_REG_LO ? EncodeRegTo64(m->reg) : m->reg;
}

/* What reg has goes to memory, and reg is free. */
static void flush_arm_reg(ARM64Reg reg)
{
	const int preg = ar[reg].preg;
	ARM64Reg store;

	if (preg == MIPS_REG_INVALID)
		return;
	if (mr[preg].loc == ML_ARMREG_IMM || preg == MIPS_REG_ZERO)
		/* It's known, that can be written later. */
		mr[preg].loc = ML_IMM;
	else
	{
		if (ar[reg].dirty && mr[preg].loc == ML_ARMREG_AS_PTR)
		{
			write_unpointerify(reg);
			mr[preg].loc = ML_ARMREG;
		}
		store = reg_for_flush(preg);
		if (store != INVALID_REG)
			STR(INDEX_UNSIGNED, store, CTXREG, gpr_offset(preg));
		mr[preg].loc = ML_MEM;
		mr[preg].imm = 0;
	}
	mr[preg].reg = INVALID_REG;
	ar[reg].preg         = MIPS_REG_INVALID;
	ar[reg].dirty        = false;
	ar[reg].pointerified = false;
}

void gpr_discard(int preg)
{
	mips_reg_t *m = &mr[preg];

	if (m->is_static)
	{
		if (m->loc != ML_ARMREG)
		{
			m->loc = ML_ARMREG;
			ar[m->reg].pointerified = false;
			ar[m->reg].dirty        = false;
		}
		return;
	}
	if (m->reg != INVALID_REG)
	{
		ar[m->reg].preg         = MIPS_REG_INVALID;
		ar[m->reg].dirty        = false;
		ar[m->reg].pointerified = false;
	}
	m->reg = INVALID_REG;
	m->loc = preg == MIPS_REG_ZERO && m->loc != ML_MEM ? ML_IMM : ML_MEM;
	m->imm = 0;
}

void gpr_flush(int preg)
{
	mips_reg_t *m = &mr[preg];
	ARM64Reg store;

	if (m->loc == ML_ARMREG_AS_PTR && ar[m->reg].dirty)
	{
		write_unpointerify(m->reg);
		m->loc = ML_ARMREG;
	}
	if (m->loc == ML_IMM && preg == MIPS_REG_LO)
	{
		MOVI2R(SCRATCH1_64, m->imm);
		STR(INDEX_UNSIGNED, SCRATCH1_64, CTXREG, gpr_offset(preg));
	}
	else
	{
		store = reg_for_flush(preg);
		if (store == INVALID_REG && m->loc == ML_IMM && preg != MIPS_REG_ZERO)
		{
			MOVI2R(SCRATCH1, m->imm);
			store = SCRATCH1;
		}
		if (store != INVALID_REG)
			STR(INDEX_UNSIGNED, store, CTXREG, gpr_offset(preg));
	}
	if (m->reg != INVALID_REG)
	{
		ar[m->reg].preg         = MIPS_REG_INVALID;
		ar[m->reg].dirty        = false;
		ar[m->reg].pointerified = false;
	}
	m->loc = preg == MIPS_REG_ZERO ? ML_IMM : ML_MEM;
	m->reg = INVALID_REG;
	m->imm = 0;
}

/* The one that is always there is right again. */
static void flush_static(int preg)
{
	mips_reg_t *m = &mr[preg];

	if (m->loc == ML_IMM)
		MOVI2R(m->reg, m->imm);
	else if (m->loc == ML_ARMREG_AS_PTR)
		write_unpointerify(m->reg);
	if (m->loc == ML_IMM || m->loc == ML_ARMREG_IMM)
		ar[m->reg].pointerified = false;
	m->loc = ML_ARMREG;
}

void gpr_flush_all(void)
{
	int i;

	/* It has 64 bits, so it can't be one of a pair. */
	gpr_flush(MIPS_REG_LO);

	/* Two at once where that's possible. $zr is never written, and $fp and $ra are the last ones side by side. */
	for (i = 1; i < 31; i++)
	{
		ARM64Reg first = reg_for_flush(i), second = reg_for_flush(i + 1);

		if (first == INVALID_REG && mr[i].loc == ML_IMM && !mr[i].is_static)
			first = SCRATCH1;
		if (second == INVALID_REG && mr[i + 1].loc == ML_IMM && !mr[i + 1].is_static)
			second = SCRATCH2;
		if (first == INVALID_REG || second == INVALID_REG)
			continue;
		if (first == SCRATCH1)
			MOVI2R(first, mr[i].imm);
		if (second == SCRATCH2)
			MOVI2R(second, mr[i + 1].imm);
		STP(INDEX_SIGNED, first, second, CTXREG, gpr_offset(i));
		gpr_discard(i);
		gpr_discard(i + 1);
	}
	for (i = 0; i < NUM_MIPS_GPRS; i++)
	{
		if (mr[i].is_static)
			flush_static(i);
		else
			gpr_flush(i);
	}
	for (i = 0; i < NUM_STATICS; i++)
	{
		arm_reg_t *a = &ar[statics[i].reg];

		if (!statics[i].pointer)
			/* It won't be one any more after it was in memory, as it is for the interpreter. */
			a->pointerified = false;
		else if (!a->pointerified && arm64_pointerify)
		{
			write_pointerify(statics[i].reg);
			a->pointerified = true;
		}
	}
}

void gpr_flush_before_call(void)
{
	ARM64Reg reg;

	for (reg = W0; reg <= LAST_ALLOCATED; reg++)
		flush_arm_reg(reg);
}

void gpr_set_imm(int preg, u64 value)
{
	mips_reg_t *m = &mr[preg];

	if (preg == MIPS_REG_HI || (preg == MIPS_REG_ZERO && value != 0))
	{
		ERROR_LOG(LOG_JIT, "Trying to set immediate %08x to r%d at %08x", (u32)value, preg, compiler_pc);
		return;
	}
	/* That's in the register already. */
	if (m->loc == ML_ARMREG_IMM && m->imm == value)
		return;
	/* lo is hi too. */
	if (preg != MIPS_REG_LO)
		value &= 0xFFFFFFFF;
	if (m->reg != INVALID_REG)
	{
		ar[m->reg].pointerified = false;
		if (!m->is_static)
		{
			ar[m->reg].preg  = MIPS_REG_INVALID;
			ar[m->reg].dirty = false;
			m->reg = INVALID_REG;
		}
	}
	m->loc = ML_IMM;
	m->imm = value;
}

bool gpr_is_imm(int preg)
{
	return preg == MIPS_REG_ZERO || mr[preg].loc == ML_IMM || mr[preg].loc == ML_ARMREG_IMM;
}

u64 gpr_get_imm(int preg)
{
	return preg == MIPS_REG_ZERO ? 0 : mr[preg].imm;
}

ARM64Reg gpr_R(int preg)
{
	if (in_reg(preg))
		return mr[preg].reg;
	ERROR_LOG(LOG_JIT, "Reg %i not in arm reg. compilerPC = %08x", preg, compiler_pc);
	return INVALID_REG;
}

ARM64Reg gpr_RPtr(int preg)
{
	if (mr[preg].loc == ML_ARMREG_AS_PTR || (in_reg(preg) && ar[mr[preg].reg].pointerified))
		return mr[preg].reg;
	ERROR_LOG(LOG_JIT, "Reg %i is no pointer. compilerPC = %08x", preg, compiler_pc);
	return INVALID_REG;
}

#endif
