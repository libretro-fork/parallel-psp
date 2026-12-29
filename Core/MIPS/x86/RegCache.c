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
#if PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64)

#include <string.h>
#include <retro_miscellaneous.h>
#include "Common/LogC.h"
#include "Core/MIPS/MIPSAnalyst.h"
#include "Core/MIPS/x86/Jit.h"
#include "Core/MIPS/x86/RegCache.h"

/* The parameters of calls (ecx and edx, on Unix edi and esi) are never in use on 64-bit. R12 as a base can give bad
 * code, for example in a LEA. The last one only if the dispatcher doesn't need it. */
static const X64Reg allocation_order[] =
{
#if PPSSPP_ARCH(AMD64)
#ifdef _WIN32
	RSI, RDI, R8, R9, R10, R11, R12, R13, R15
#else
	RBP, R8, R9, R10, R11, R12, R13, R15
#endif
#else
	ESI, EDI, EDX, ECX, EBX
#endif
};

/* How many instructions ahead it's worth looking for the next use */
#define UNUSED_LOOKAHEAD_OPS 30

GPRRegCache gpr;

static int allocation_count(void)
{
#if PPSSPP_ARCH(AMD64)
	if (x86_jo.reserveR15ForAsm)
		return (int)ARRAY_SIZE(allocation_order) - 1;
#endif
	return (int)ARRAY_SIZE(allocation_order);
}

static OpArg home_of(int preg)
{
	if (preg < 32)
		return MDisp(CTXREG, -128 + preg * 4);
	switch (preg)
	{
	case MIPS_REG_HI: return MIPSSTATE_VAR(hi);
	case MIPS_REG_LO: return MIPSSTATE_VAR(lo);
	case MIPS_REG_FPCOND: return MIPSSTATE_VAR(fpcond);
	case MIPS_REG_VFPUCC: return MIPSSTATE_VAR(vfpuCtrl[VFPU_CTRL_CC]);
	default:
		ERROR_LOG(LOG_JIT, "Bad mips register %d", preg);
		return MIPSSTATE_VAR(r[0]);
	}
}

void gpr_start(void)
{
	int i;

	for (i = 0; i < NUM_X_REGS; i++)
	{
		gpr.xregs[i].mipsReg     = MIPS_REG_INVALID;
		gpr.xregs[i].free        = true;
		gpr.xregs[i].dirty       = false;
		gpr.xregs[i].allocLocked = false;
	}
	for (i = 0; i < NUM_MIPS_GPRS; i++)
	{
		gpr.regs[i].location = home_of(i);
		gpr.regs[i].away     = false;
		gpr.regs[i].locked   = false;
	}
	gpr_set_imm(MIPS_REG_ZERO, 0);
}

void gpr_lock(int p1, int p2, int p3)
{
	gpr.regs[p1].locked = true;
	if (p2 != MIPS_REG_INVALID)
		gpr.regs[p2].locked = true;
	if (p3 != MIPS_REG_INVALID)
		gpr.regs[p3].locked = true;
}

void gpr_unlock_all(void)
{
	int i;

	for (i = 0; i < NUM_MIPS_GPRS; i++)
		gpr.regs[i].locked = false;
	/* In case it was written to */
	gpr_set_imm(MIPS_REG_ZERO, 0);
}

void gpr_unlock_all_x(void)
{
	int i;

	for (i = 0; i < NUM_X_REGS; i++)
		gpr.xregs[i].allocLocked = false;
}

/* clobbered: it's written before it's read, so what is in it isn't needed. */
static X64Reg best_to_spill(bool unused_only, bool *clobbered)
{
	const int count = allocation_count();
	int i;

	*clobbered = false;
	for (i = 0; i < count; i++)
	{
		const X64Reg reg = allocation_order[i];
		const int preg   = gpr.xregs[reg].mipsReg;

		if (gpr.xregs[reg].allocLocked || (preg != MIPS_REG_INVALID && gpr.regs[preg].locked))
			continue;
		if (mips_is_register_clobbered(preg, x86_js.compilerPC, UNUSED_LOOKAHEAD_OPS))
		{
			*clobbered = true;
			return reg;
		}
		if (!unused_only || !mips_is_register_used(preg, x86_js.compilerPC, UNUSED_LOOKAHEAD_OPS))
			return reg;
	}
	return INVALID_REG;
}

static void forget(int preg)
{
	const X64Reg xr = gpr_RX(preg);

	if (xr == INVALID_REG)
		return;
	gpr.xregs[xr].free      = true;
	gpr.xregs[xr].dirty     = false;
	gpr.xregs[xr].mipsReg   = MIPS_REG_INVALID;
	gpr.regs[preg].away     = false;
	gpr.regs[preg].location = preg == MIPS_REG_ZERO ? Imm32(0) : home_of(preg);
}

static X64Reg free_x_reg(void)
{
	const int count = allocation_count();
	bool clobbered;
	X64Reg reg;
	int i;

	for (i = 0; i < count; i++)
	{
		reg = allocation_order[i];
		if (!gpr.xregs[reg].allocLocked && gpr.xregs[reg].free)
			return reg;
	}

	reg = best_to_spill(true, &clobbered);
	if (reg == INVALID_REG)
		reg = best_to_spill(false, &clobbered);
	if (reg == INVALID_REG)
		ERROR_LOG(LOG_JIT, "All registers are locked at %08x", x86_js.compilerPC);
	/* TODO: Broken somehow in Dante's Inferno, but most games work. Bad flags in MIPSTables somewhere? */
	else if (clobbered)
		forget(gpr.xregs[reg].mipsReg);
	else
		gpr_store(gpr.xregs[reg].mipsReg);
	return reg;
}

static void flush_x(X64Reg reg)
{
	if (!gpr.xregs[reg].free)
		gpr_store(gpr.xregs[reg].mipsReg);
}

void gpr_flush_lock_x(X64Reg reg1, X64Reg reg2)
{
	flush_x(reg1);
	if (reg2 != INVALID_REG)
	{
		flush_x(reg2);
		gpr.xregs[reg2].allocLocked = true;
	}
	gpr.xregs[reg1].allocLocked = true;
}

void gpr_discard(int preg)
{
	if (gpr_RX(preg) != INVALID_REG)
		forget(preg);
	else if (gpr.regs[preg].away)
	{
		gpr.regs[preg].away     = false;
		gpr.regs[preg].location = preg == MIPS_REG_ZERO ? Imm32(0) : home_of(preg);
	}
}

void gpr_set_imm(int preg, u32 value)
{
	forget(preg);
	gpr.regs[preg].away     = true;
	gpr.regs[preg].location = Imm32(preg == MIPS_REG_ZERO ? 0 : value);
}

void gpr_kill_imm(int preg, bool load, bool dirty)
{
	if (gpr.regs[preg].away)
		gpr_map(preg, load, dirty);
}

void gpr_map(int preg, bool load, bool dirty)
{
	MIPSCachedReg *const reg = &gpr.regs[preg];

	if (!reg->away || op_is_imm(reg->location))
	{
		const X64Reg xr = free_x_reg();

		gpr.xregs[xr].free    = false;
		gpr.xregs[xr].mipsReg = preg;
		gpr.xregs[xr].dirty   = dirty || op_is_imm(reg->location);
		if (load)
			MOV(32, R(xr), preg == MIPS_REG_ZERO ? Imm32(0) : reg->location);
		reg->away     = true;
		reg->location = R(xr);
	}
	else if (dirty)
		gpr.xregs[op_reg(reg->location)].dirty = true;
}

void gpr_store(int preg)
{
	MIPSCachedReg *const reg = &gpr.regs[preg];
	const OpArg home         = home_of(preg);
	bool store               = true;

	if (!reg->away)
		return;
	if (op_is_reg(reg->location))
	{
		X64CachedReg *const xreg = &gpr.xregs[op_reg(reg->location)];

		store         = xreg->dirty;
		xreg->free    = true;
		xreg->mipsReg = MIPS_REG_INVALID;
		xreg->dirty   = false;
	}
	if (store && preg != MIPS_REG_ZERO)
		MOV(32, home, reg->location);
	reg->location = home;
	reg->away     = false;
}

void gpr_flush(void)
{
	int i;

	gpr_set_imm(MIPS_REG_ZERO, 0);
	for (i = 1; i < NUM_MIPS_GPRS; i++)
		gpr_store(i);
}

#endif
