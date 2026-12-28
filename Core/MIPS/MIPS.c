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

#include <string.h>

#include "ppsspp_config.h"

#include <retro_inline.h>

#if PPSSPP_ARCH(SSE2)
#include <emmintrin.h>
#elif PPSSPP_ARCH(ARM64)
#ifdef _MSC_VER
#include <arm64intr.h>
#endif
#else
#include <fenv.h>
#endif

#include "Common/LogC.h"
#include "Common/Serialize/SerializeC.h"
#include "Core/ConfigC.h"
#include "Core/CoreC.h"
#include "Core/HLE/PSPThreadContext.h"
#include "Core/MIPS/JitCommon/JitC.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MIPS/MIPSTables.h"

MIPSState mipsr4k;
MIPSState *currentMIPS = &mipsr4k;

/* This reordering of the VFPU registers in RAM means that instead of being like this:
 *
 * 0x00 0x20 0x40 0x60 -> "columns", the most common direction
 * 0x01 0x21 0x41 0x61
 * 0x02 0x22 0x42 0x62
 * 0x03 0x23 0x43 0x63
 *
 * 0x04 0x24 0x44 0x64
 * 0x05 0x25 0x45 0x65
 * ....
 *
 * the VPU registers are effectively organized like this:
 * 0x00 0x01 0x02 0x03
 * 0x04 0x05 0x06 0x07
 * 0x08 0x09 0x0a 0x0b
 * ....
 *
 * This is because the original indices look like this:
 * 0XXMMMYY where M is the matrix number.
 *
 * We will now map 0YYMMMXX to 0MMMXXYY.
 *
 * Advantages:
 * * Columns can be flushed and reloaded faster "at once"
 * * 4x4 Matrices are contiguous in RAM, making them, too, fast-loadable in NEON
 *
 * Disadvantages:
 * * Extra indirection, can be confusing and slower (interpreter only, however we can often skip the table by rerranging formulas)
 * * Flushing and reloading row registers is now slower */
#define VOFFSET_COLUMN(x, m) (m) * 16 + (x), (m) * 16 + 4 + (x), (m) * 16 + 8 + (x), (m) * 16 + 12 + (x)
#define VOFFSET_ROW(x) \
	VOFFSET_COLUMN(x, 0), VOFFSET_COLUMN(x, 1), VOFFSET_COLUMN(x, 2), VOFFSET_COLUMN(x, 3), \
	VOFFSET_COLUMN(x, 4), VOFFSET_COLUMN(x, 5), VOFFSET_COLUMN(x, 6), VOFFSET_COLUMN(x, 7)
const u8 voffset[128] = { VOFFSET_ROW(0), VOFFSET_ROW(1), VOFFSET_ROW(2), VOFFSET_ROW(3) };

#define FROMVOFFSET_COLUMN(m, y) (m) * 4 + (y), (m) * 4 + (y) + 32, (m) * 4 + (y) + 64, (m) * 4 + (y) + 96
#define FROMVOFFSET_MATRIX(m) \
	FROMVOFFSET_COLUMN(m, 0), FROMVOFFSET_COLUMN(m, 1), FROMVOFFSET_COLUMN(m, 2), FROMVOFFSET_COLUMN(m, 3)
const u8 fromvoffset[128] = {
	FROMVOFFSET_MATRIX(0), FROMVOFFSET_MATRIX(1), FROMVOFFSET_MATRIX(2), FROMVOFFSET_MATRIX(3),
	FROMVOFFSET_MATRIX(4), FROMVOFFSET_MATRIX(5), FROMVOFFSET_MATRIX(6), FROMVOFFSET_MATRIX(7)
};

/* One of CPU_CORE_* */
static int cpu_core;

/* Ranges of code that have changed, which the jit hasn't been told of yet. Not in states. */
#define PENDING_INVALIDATES 1024
static struct
{
	u32 addr;
	u32 size;
} pending[PENDING_INVALIDATES];
static int pending_count;
static bool invalidate_all;
static bool keep_jit_on_load;

u32 mips_pc(void)
{
	return currentMIPS->pc;
}

void mips_set_pc(u32 pc)
{
	currentMIPS->pc = pc;
}

void mips_save_context(PSPThreadContext *ctx, bool vfpu)
{
	const MIPSState *mips = currentMIPS;

	memcpy(ctx->r, mips->r, sizeof(ctx->r));
	memcpy(ctx->f, mips->f, sizeof(ctx->f));
	if (vfpu)
	{
		memcpy(ctx->v, mips->v, sizeof(ctx->v));
		memcpy(ctx->vfpuCtrl, mips->vfpuCtrl, sizeof(ctx->vfpuCtrl));
	}
	ctx->pc     = mips->pc;
	ctx->lo     = mips->lo;
	ctx->hi     = mips->hi;
	ctx->fcr31  = mips->fcr31;
	ctx->fpcond = mips->fpcond;
	ctx->pad    = mips->pad;
}

void mips_load_context(const PSPThreadContext *ctx, bool vfpu)
{
	MIPSState *mips = currentMIPS;

	memcpy(mips->r, ctx->r, sizeof(ctx->r));
	memcpy(mips->f, ctx->f, sizeof(ctx->f));
	if (vfpu)
	{
		memcpy(mips->v, ctx->v, sizeof(ctx->v));
		memcpy(mips->vfpuCtrl, ctx->vfpuCtrl, sizeof(ctx->vfpuCtrl));
	}
	mips->pc     = ctx->pc;
	mips->lo     = ctx->lo;
	mips->hi     = ctx->hi;
	mips->fcr31  = ctx->fcr31;
	mips->fpcond = ctx->fpcond;
	mips->pad    = ctx->pad;
	/* When thread switching, we must update the rounding mode if cached in the jit. */
	jit_update_fcr31();
	/* The other thread may have touched memory. */
	mips->llBit = 0;
}

void mips_eat_cycles(int cycles)
{
	currentMIPS->downcount -= cycles;
}

void mips_clear_ll(void)
{
	currentMIPS->llBit = 0;
}

#if PPSSPP_ARCH(ARM64)

static INLINE u64 read_fpcr(void)
{
#ifdef _MSC_VER
	return _ReadStatusReg(ARM64_FPCR);
#else
	u64 fpcr;  /* not really 64-bit, just to match the register size. */

	__asm__ volatile ("mrs %0, fpcr" : "=r" (fpcr));
	return fpcr;
#endif
}

static INLINE void write_fpcr(u64 fpcr)
{
#ifdef _MSC_VER
	_WriteStatusReg(ARM64_FPCR, fpcr);
#else
	__asm__ volatile ("msr fpcr, %0" : : "r" (fpcr));
#endif
}

#endif

void mips_rounding_apply(const MIPSState *mips)
{
	int mode       = mips->fcr31 & 3;
	const bool ftz = (mips->fcr31 & 0x01000000) != 0;

	/* If these are 0, we just leave things as they are. */
	if (!mode && !ftz)
		return;
#if PPSSPP_ARCH(SSE2)
	/* Translate the rounding mode bits to X86, the same way as in Asm.cpp. */
	if (mode & 1)
		mode ^= 2;
	_mm_setcsr((_mm_getcsr() & ~0x6000) | (mode << 13) | (ftz ? 0x8000 : 0));
#elif PPSSPP_ARCH(ARM64)
	{
		static const u8 lookup[4] = { 0, 3, 1, 2 };
		u64 fpcr                  = read_fpcr() & ~((u64)3 << 22);

		fpcr |= (u64)lookup[mode] << 22;
		if (ftz)
			fpcr |= 1 << 24;
		write_fpcr(fpcr);
	}
#else
	{
		/* No control register access written for this architecture, so go through the standard
		 * call. Rounding is all it can do: there is no portable flush-to-zero, and neither
		 * riscv64 nor loongarch64 has one in the base ISA either, so denormals stay as they are. */
		static const int lookup[4] = { FE_TONEAREST, FE_TOWARDZERO, FE_UPWARD, FE_DOWNWARD };

		fesetround(lookup[mode]);
	}
#endif
}

/* TODO: We should avoid this if we didn't apply rounding in the first place. */
void mips_rounding_restore(void)
{
#if PPSSPP_ARCH(SSE2)
	_mm_setcsr(_mm_getcsr() & ~(7 << 13));
#elif PPSSPP_ARCH(ARM64)
	/* Bits 22 and 23 for rounding, 24 for FTZ */
	write_fpcr(read_fpcr() & ~((u64)7 << 22));
#else
	fesetround(FE_TONEAREST);
#endif
}

bool mips_has_default_prefix(const MIPSState *mips)
{
	return mips->vfpuCtrl[VFPU_CTRL_SPREFIX] == 0xe4 && mips->vfpuCtrl[VFPU_CTRL_TPREFIX] == 0xe4 && mips->vfpuCtrl[VFPU_CTRL_DPREFIX] == 0;
}

static void drop_pending(void)
{
	pending_count  = 0;
	invalidate_all = false;
}

static void reset_registers(MIPSState *mips)
{
	memset(mips->r, 0, sizeof(mips->r));
	memset(mips->f, 0, sizeof(mips->f));
	memset(mips->v, 0, sizeof(mips->v));
	memset(mips->vfpuCtrl, 0, sizeof(mips->vfpuCtrl));

	mips->vfpuCtrl[VFPU_CTRL_SPREFIX] = 0xe4;  /* passthru */
	mips->vfpuCtrl[VFPU_CTRL_TPREFIX] = 0xe4;  /* passthru */
	mips->vfpuCtrl[VFPU_CTRL_CC]      = 0x3f;
	mips->vfpuCtrl[VFPU_CTRL_REV]     = 0x7772ceab;
	mips->vfpuCtrl[VFPU_CTRL_RCX0]    = 0x3f800001;
	mips->vfpuCtrl[VFPU_CTRL_RCX1]    = 0x3f800002;
	mips->vfpuCtrl[VFPU_CTRL_RCX2]    = 0x3f800004;
	mips->vfpuCtrl[VFPU_CTRL_RCX3]    = 0x3f800008;
	mips->vfpuCtrl[VFPU_CTRL_RCX4]    = 0x3f800000;
	mips->vfpuCtrl[VFPU_CTRL_RCX5]    = 0x3f800000;
	mips->vfpuCtrl[VFPU_CTRL_RCX6]    = 0x3f800000;
	mips->vfpuCtrl[VFPU_CTRL_RCX7]    = 0x3f800000;

	mips->pc          = 0;
	mips->hi          = 0;
	mips->lo          = 0;
	mips->fpcond      = 0;
	mips->fcr31       = 0;
	mips->debugCount  = 0;
	mips->inDelaySlot = false;
	mips->llBit       = 0;
	mips->nextPC      = 0;
	mips->downcount   = 0;
	memset(mips->vcmpResult, 0, sizeof(mips->vcmpResult));
	currentMIPS = mips;
}

void mips_shutdown(void)
{
	jit_destroy();
	drop_pending();
}

void mips_reset(int core)
{
	mips_shutdown();
	reset_registers(&mipsr4k);
	cpu_core = core;
	jit_create(core);
}

void mips_set_core(int core)
{
	if (core == cpu_core)
		return;
	IncrementDebugCounter(DEBUG_COUNTER_CPUCORE_SWITCHES);
	/* Get rid of the old JIT first, before switching. */
	jit_destroy();
	cpu_core = core;
	jit_create(core);
	INFO_LOG(LOG_CPU, "Switched to CPU core %d", core);
}

void mips_keep_jit_on_load(bool keep)
{
	keep_jit_on_load = keep;
}

void mips_do_state(PointerWrap *p)
{
	MIPSState *mips = currentMIPS;
	int unused      = 0;
	const int ver   = state_section(p, "MIPSState", 1, 4);

	if (!ver)
		return;

	/* Reset the jit if we're loading, unless the load keeps it. Pending invalidations were for the
	 * memory being replaced; the load checks every block instead. */
	if (state_loading(p))
	{
		if (keep_jit_on_load && jit_exists())
		{
			drop_pending();
			reset_registers(mips);
		}
		else
			mips_reset(cpu_core);
	}
	jit_do_state(p);

	STATE_DO(p, mips->r);
	STATE_DO(p, mips->f);
	if (ver <= 2)
	{
		/* The registers in their own order */
		int i;

		for (i = 0; i < 128; i++)
			STATE_DO(p, mips->v[voffset[i]]);
	}
	else
		STATE_DO(p, mips->v);
	STATE_DO(p, mips->vfpuCtrl);
	STATE_DO(p, mips->pc);
	STATE_DO(p, mips->nextPC);
	STATE_DO(p, mips->downcount);
	/* Reversed, but we can just leave it that way. */
	STATE_DO(p, mips->hi);
	STATE_DO(p, mips->lo);
	STATE_DO(p, mips->fpcond);
	if (ver <= 1)
		STATE_DO(p, unused);  /* fcr0 */
	STATE_DO(p, mips->fcr31);
	if (ver <= 3)
	{
		/* What the random numbers were made from */
		STATE_DO(p, unused);
		STATE_DO(p, unused);
	}

	STATE_DO(p, mips->inDelaySlot);
	STATE_DO(p, mips->llBit);
	STATE_DO(p, mips->debugCount);
	if (state_loading(p))
		jit_update_fcr31();
	state_section_end(p, "MIPSState");
}

void mips_invalidate_icache_now(u32 address, u32 length)
{
	if (length != 0)
		jit_invalidate(address, length);
}

void mips_invalidate_icache(u32 address, u32 length)
{
	if (!jit_exists())
		return;

	/* TODO: We can try to merge the invalidate with the previous one.
	 * More than there is room for: all of it, then. */
	if (pending_count == PENDING_INVALIDATES)
		invalidate_all = true;
	else
	{
		pending[pending_count].addr   = address;
		pending[pending_count++].size = length;
	}
	Core_ReenterDispatcher();
}

static void process_pending(void)
{
	int i;

	if (invalidate_all)
		jit_clear();
	else
	{
		for (i = 0; i < pending_count; i++)
			jit_invalidate(pending[i].addr, pending[i].size);
	}
	drop_pending();
}

void mips_run_until(u64 ticks)
{
	MIPSState *mips = &mipsr4k;

	if (cpu_core == CPU_CORE_INTERPRETER)
	{
		mips_interpreter_run(mips, ticks);
		return;
	}
	/* We must get out of the delay slot before going into jit.
	 * This normally should never take more than one step... */
	while (mips->inDelaySlot)
		mips->downcount -= mips_interpreter_step(mips);
	process_pending();
	jit_run(ticks);
}
