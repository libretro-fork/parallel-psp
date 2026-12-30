/* Copyright 2015 Dolphin Emulator Project
 * Licensed under GPLv2+
 * Refer to the license.txt file included. */

#include <retro_posix_source.h>
#include "ppsspp_config.h"

#include <string.h>
#if defined(__APPLE__)
#include <libkern/OSCacheControl.h>
#elif defined(_WIN32)
#include "Common/CommonWindows.h"
#endif

#include "Common/Arm64Emitter.h"
#include "Common/LogC.h"
#include "Common/MemoryUtil.h"
#include "Common/SwitchMemory.h"

/* The numbers of registers, where instructions have them */
#define RD(reg)  ((u32)(reg) & 31)
#define RN(reg)  (((u32)(reg) & 31) << 5)
#define RA(reg)  (((u32)(reg) & 31) << 10)
#define RM(reg)  (((u32)(reg) & 31) << 16)
/* Bits that say how wide they are */
#define SF(reg)  (Is64Bit(reg) ? 0x80000000U : 0U)
#define DBL(reg) (((reg) & 0xC0) == 0x80 ? 1U << 22 : 0U)
#define QUAD(reg) (((reg) & 0xC0) == 0xC0 ? 1U << 30 : 0U)

static void write32(u32 value)
{
	memcpy(code_ptr + code_writable, &value, sizeof(value));
	code_ptr += sizeof(value);
}

/* Constants */

static int lowest_bit(u64 value)
{
	int bit = 0;

	while (!(value & 1))
	{
		value >>= 1;
		bit++;
	}
	return bit;
}

bool IsImmArithmetic(u64 input, u32 *val, bool *shift)
{
	*shift = input > 0xFFF;
	*val   = (u32)(*shift ? input >> 12 : input);
	return input <= 0xFFF || (input & 0xFFF000) == input;
}

/* It is a row of ones that is repeated every 2, 4, 8, 16, 32 or 64 bits, and rotated. */
bool IsImmLogical(u64 value, int width, u32 *n, u32 *imm_s, u32 *imm_r)
{
	int size = 64, first, ones;
	u64 mask = ~(u64)0, element;

	if (width == 32)
		value = (value & 0xFFFFFFFF) | value << 32;
	if (!value || !~value)
		return false;
	while (size > 2 && !((value ^ value >> (size / 2)) & (mask >> (size / 2))))
	{
		size /= 2;
		mask >>= size;
	}
	element = value & mask;
	/* One that goes round the end is a row of zeros. */
	if (element & 1 && element >> (size - 1))
		element = ~element & mask;
	first = lowest_bit(element);
	element >>= first;
	if (element & (element + 1))
		return false;
	ones = lowest_bit(~element);
	if (value & 1 && (value >> (size - 1)) & 1)
	{
		first += ones;
		ones = size - ones;
	}
	*n     = size == 64;
	*imm_s = ((u32)(0 - size) << 1 | (u32)(ones - 1)) & 0x3F;
	*imm_r = (u32)(size - first) & (size - 1);
	return true;
}

/* 1 bit of sign, 3 of exponent and 4 of mantissa */
static bool float_to_imm8(float value, u32 *imm8)
{
	u32 bits, exponent;

	memcpy(&bits, &value, sizeof(bits));
	exponent = (bits >> 23) & 0xFF;
	if ((bits & 0x7FFFF) || exponent < 0x7C || exponent > 0x83)
		return false;
	*imm8 = (bits >> 24 & 0x80) | (exponent & 0x80 ? 0 : 0x40) | (exponent & 3) << 4 | (bits >> 19 & 0xF);
	return true;
}

/* Where the next one goes */

static const u8 *align_code(int size, u32 op)
{
	while ((uintptr_t)code_ptr & (size - 1))
		write32(op);
	return code_ptr;
}

const u8 *AlignCode16(void) { return align_code(16, 0xD4200000); }
const u8 *AlignCodePage(void) { return align_code(GetMemoryProtectPageSize(), 0xD4200000); }
const u8 *NopAlignCode16(void) { return align_code(16, 0xD503201F); }

void FlushIcacheSection(const u8 *start, const u8 *end)
{
#ifdef HAVE_SWITCH_CODE
	if (!switch_code_publish(start, end))
		ERROR_LOG(LOG_JIT, "The system did not take %d bytes of code at %p", (int)(end - start), (const void *)start);
#elif defined(__APPLE__)
	sys_cache_control(kCacheFunctionPrepareForExecution, (void *)start, end - start);
#elif defined(_WIN32)
	FlushInstructionCache(GetCurrentProcess(), start, end - start);
#elif PPSSPP_ARCH(ARM64)
	/* From Dolphin, contributed by the Mono project. The cores of one CPU can have other sizes: the smallest counts. */
	static size_t icache_line = 0xFFFF, dcache_line = 0xFFFF;
	size_t size;
	uintptr_t addr;
	u64 ctr_el0;

	__asm__ __volatile__("mrs %0, ctr_el0" : "=r"(ctr_el0));
	size = (size_t)4 << (ctr_el0 & 0xF);
	if (icache_line > size)
		icache_line = size;
	size = (size_t)4 << (ctr_el0 >> 16 & 0xF);
	if (dcache_line > size)
		dcache_line = size;

	/* civac for what cvau would do, because of the Cortex-A53's errata 819472, 826319, 827319 and 824069 */
	for (addr = (uintptr_t)start & ~(uintptr_t)(dcache_line - 1); addr < (uintptr_t)end; addr += dcache_line)
		__asm__ __volatile__("dc civac, %0" : : "r"(addr) : "memory");
	__asm__ __volatile__("dsb ish" : : : "memory");
	for (addr = (uintptr_t)start & ~(uintptr_t)(icache_line - 1); addr < (uintptr_t)end; addr += icache_line)
		__asm__ __volatile__("ic ivau, %0" : : "r"(addr) : "memory");
	__asm__ __volatile__("dsb ish" : : : "memory");
	__asm__ __volatile__("isb" : : : "memory");
#endif
}

/* Branches */

/* op with its target, whose place depends on what it is */
static u32 branch_to(u32 op, const u8 *from, const u8 *target)
{
	const u32 distance = (u32)((target - from) / 4);

	if ((op & 0x7C000000) == 0x14000000)
		return op | (distance & 0x3FFFFFF);
	if ((op & 0x7E000000) == 0x36000000)
		return op | (distance & 0x3FFF) << 5;
	return op | (distance & 0x7FFFF) << 5;
}

static FixupBranch fixup_branch(u32 op)
{
	FixupBranch branch;

	branch.ptr = code_ptr;
	branch.op  = op;
	write32(op);
	return branch;
}

void SetJumpTarget(FixupBranch branch)
{
	const u32 op = branch_to(branch.op, branch.ptr, code_ptr);

	memcpy((u8 *)branch.ptr + code_writable, &op, sizeof(op));
}

FixupBranch B(void) { return fixup_branch(0x14000000); }
FixupBranch B_CC(CCFlags cond) { return fixup_branch(0x54000000 | (u32)cond); }
FixupBranch CBZ(ARM64Reg Rt) { return fixup_branch(0x34000000 | SF(Rt) | RD(Rt)); }
FixupBranch CBNZ(ARM64Reg Rt) { return fixup_branch(0x35000000 | SF(Rt) | RD(Rt)); }
FixupBranch TBZ(ARM64Reg Rt, int bit) { return fixup_branch(0x36000000 | (u32)(bit & 32) << 26 | (u32)(bit & 31) << 19 | RD(Rt)); }
FixupBranch TBNZ(ARM64Reg Rt, int bit) { return fixup_branch(0x37000000 | (u32)(bit & 32) << 26 | (u32)(bit & 31) << 19 | RD(Rt)); }

void B_TO(const void *ptr) { write32(branch_to(0x14000000, code_ptr, (const u8 *)ptr)); }
void B_CC_TO(CCFlags cond, const void *ptr) { write32(branch_to(0x54000000 | (u32)cond, code_ptr, (const u8 *)ptr)); }
void BR(ARM64Reg Rn) { write32(0xD61F0000 | RN(Rn)); }
void BLR(ARM64Reg Rn) { write32(0xD63F0000 | RN(Rn)); }
void RET(void) { write32(0xD65F0000 | RN(X30)); }

void QuickCallFunction(ARM64Reg scratchreg, const void *func)
{
	const s64 distance = (s64)((uintptr_t)func - (uintptr_t)code_ptr) / 4;

	if (distance >= -0x2000000 && distance < 0x2000000)
		write32(branch_to(0x94000000, code_ptr, (const u8 *)func));
	else
	{
		MOVP2R(scratchreg, func);
		BLR(scratchreg);
	}
}

/* Integers */

void MRS(ARM64Reg Rt, SystemReg reg) { write32(0xD5200000 | (u32)reg | RD(Rt)); }
void MSR(SystemReg reg, ARM64Reg Rt) { write32(0xD5000000 | (u32)reg | RD(Rt)); }

static void rrr(u32 op, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
	write32(op | SF(Rd) | RM(Rm) | RN(Rn) | RD(Rd));
}

static void rrrr(u32 op, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra)
{
	rrr(op | RA(Ra), Rd, Rn, Rm);
}

/* 64 or 32 is none, as it is in the assembler. */
static u32 shifted(ARM64Reg Rm, ShiftType type, int shift)
{
	return (u32)type << 22 | (u32)(shift & (Is64Bit(Rm) ? 63 : 31)) << 10;
}

static void add_imm(u32 op, ARM64Reg Rd, ARM64Reg Rn, u32 imm, bool shift)
{
	write32(op | SF(Rd) | (shift ? 1U << 22 : 0) | imm << 10 | RN(Rn) | RD(Rd));
}

static ARM64Reg zero_like(ARM64Reg reg)
{
	return Is64Bit(reg) ? ZR : WZR;
}

void ADD(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { rrr(0x0B000000, Rd, Rn, Rm); }
void SUB(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { rrr(0x4B000000, Rd, Rn, Rm); }
void SUBS(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { rrr(0x6B000000, Rd, Rn, Rm); }
void CMP(ARM64Reg Rn, ARM64Reg Rm) { SUBS(zero_like(Rn), Rn, Rm); }
void CMP_I(ARM64Reg Rn, u32 imm, bool shift) { add_imm(0x71000000, zero_like(Rn), Rn, imm, shift); }
void CMN_I(ARM64Reg Rn, u32 imm, bool shift) { add_imm(0x31000000, zero_like(Rn), Rn, imm, shift); }
void NEG(ARM64Reg Rd, ARM64Reg Rs) { SUB(Rd, zero_like(Rd), Rs); }

void AND(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { rrr(0x0A000000, Rd, Rn, Rm); }
void ORR(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { rrr(0x2A000000, Rd, Rn, Rm); }
void ORR_S(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ShiftType type, int shift) { rrr(0x2A000000 | shifted(Rm, type, shift), Rd, Rn, Rm); }
void ORN_S(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ShiftType type, int shift) { rrr(0x2A200000 | shifted(Rm, type, shift), Rd, Rn, Rm); }
void EOR(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { rrr(0x4A000000, Rd, Rn, Rm); }
void TST(ARM64Reg Rn, ARM64Reg Rm) { rrr(0x6A000000, zero_like(Rn), Rn, Rm); }
void MOV(ARM64Reg Rd, ARM64Reg Rm) { ORR(Rd, ZR, Rm); }
void MVN(ARM64Reg Rd, ARM64Reg Rm) { rrr(0x2A200000, Rd, ZR, Rm); }

void CSEL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, CCFlags cond) { rrr(0x1A800000 | (u32)cond << 12, Rd, Rn, Rm); }
void CSINC(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, CCFlags cond) { rrr(0x1A800400 | (u32)cond << 12, Rd, Rn, Rm); }
void CSET(ARM64Reg Rd, CCFlags cond) { CSINC(Rd, ZR, ZR, InvertCond(cond)); }

void RBIT(ARM64Reg Rd, ARM64Reg Rn) { rrr(0x5AC00000, Rd, Rn, 0); }
void REV16(ARM64Reg Rd, ARM64Reg Rn) { rrr(0x5AC00400, Rd, Rn, 0); }
void REV32(ARM64Reg Rd, ARM64Reg Rn) { rrr(0x5AC00800, Rd, Rn, 0); }
void CLZ(ARM64Reg Rd, ARM64Reg Rn) { rrr(0x5AC01000, Rd, Rn, 0); }

void UDIV(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { rrr(0x1AC00800, Rd, Rn, Rm); }
void SDIV(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { rrr(0x1AC00C00, Rd, Rn, Rm); }
void LSLV(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { rrr(0x1AC02000, Rd, Rn, Rm); }
void LSRV(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { rrr(0x1AC02400, Rd, Rn, Rm); }
void ASRV(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { rrr(0x1AC02800, Rd, Rn, Rm); }
void RORV(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { rrr(0x1AC02C00, Rd, Rn, Rm); }

void MSUB(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra) { rrrr(0x1B008000, Rd, Rn, Rm, Ra); }
void SMADDL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra) { rrrr(0x1B200000, Rd, Rn, Rm, Ra); }
void SMSUBL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra) { rrrr(0x1B208000, Rd, Rn, Rm, Ra); }
void SMULL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { SMADDL(Rd, Rn, Rm, ZR); }
void UMADDL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra) { rrrr(0x1BA00000, Rd, Rn, Rm, Ra); }
void UMSUBL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra) { rrrr(0x1BA08000, Rd, Rn, Rm, Ra); }
void UMULL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { UMADDL(Rd, Rn, Rm, ZR); }

static void bitfield(u32 op, ARM64Reg Rd, ARM64Reg Rn, int immr, int imms)
{
	write32(op | SF(Rd) | (Is64Bit(Rd) ? 1U << 22 : 0) | (u32)immr << 16 | (u32)imms << 10 | RN(Rn) | RD(Rd));
}

/* A moved register that is shifted, as an ORR, takes some CPUs twice as long. */
void MOV_S(ARM64Reg Rd, ARM64Reg Rm, ShiftType type, int shift)
{
	const int last = Is64Bit(Rd) ? 63 : 31;

	switch (type)
	{
	case ST_LSL:
		bitfield(0x53000000, Rd, Rm, -shift & last, last - shift);
		break;
	case ST_LSR:
		bitfield(0x53000000, Rd, Rm, shift, last);
		break;
	case ST_ASR:
		bitfield(0x13000000, Rd, Rm, shift, last);
		break;
	case ST_ROR: /* EXTR */
		bitfield(0x13800000, Rd, Rm, RM(Rm) >> 16, shift);
		break;
	}
}

void LSL(ARM64Reg Rd, ARM64Reg Rm, int shift) { MOV_S(Rd, Rm, ST_LSL, shift); }
void LSR(ARM64Reg Rd, ARM64Reg Rm, int shift) { MOV_S(Rd, Rm, ST_LSR, shift); }
void BFI(ARM64Reg Rd, ARM64Reg Rn, int lsb, int width) { bitfield(0x33000000, Rd, Rn, -lsb & (Is64Bit(Rn) ? 63 : 31), width - 1); }
void UBFX(ARM64Reg Rd, ARM64Reg Rn, int lsb, int width) { bitfield(0x53000000, Rd, Rn, lsb, lsb + width - 1); }
void SXTB(ARM64Reg Rd, ARM64Reg Rn) { bitfield(0x13000000, Rd, Rn, 0, 7); }
void SXTH(ARM64Reg Rd, ARM64Reg Rn) { bitfield(0x13000000, Rd, Rn, 0, 15); }

static void mov_wide(u32 op, ARM64Reg Rd, u32 imm, int shift)
{
	write32(op | SF(Rd) | (u32)shift << 17 | (imm & 0xFFFF) << 5 | RD(Rd));
}

void MOVK(ARM64Reg Rd, u32 imm, int shift) { mov_wide(0x72800000, Rd, imm, shift); }

/* ADR if it's within 1 MB, or ADRP and ADD, for what is up to 2 GB away */
static bool try_adr(ARM64Reg Rd, u64 imm)
{
	const s64 offset = (s64)(imm - (uintptr_t)code_ptr);
	const s64 pages  = (s64)(imm - ((uintptr_t)code_ptr & ~(uintptr_t)0xFFF));
	u32 op = 0x10000000, value = (u32)offset;

	if (pages <= -0x7FFFFFFF || pages >= 0x7FFFFFFF)
		return false;
	if (!(pages & 0xFFF) || offset < -0xFFFFF || offset > 0xFFFFF)
	{
		op    = 0x90000000;
		value = (u32)(pages >> 12);
	}
	write32(op | (value & 3) << 29 | (value & 0x1FFFFC) << 3 | RD(Rd));
	if (op == 0x90000000 && (pages & 0xFFF))
		add_imm(0x11000000, Rd, Rd, imm & 0xFFF, false);
	return true;
}

static bool try_logical(u32 op, ARM64Reg Rd, ARM64Reg Rn, u64 imm)
{
	u32 n, imm_s, imm_r;

	if (!IsImmLogical(imm, Is64Bit(Rn) ? 64 : 32, &n, &imm_s, &imm_r))
		return false;
	write32(op | SF(Rn) | n << 22 | imm_r << 16 | imm_s << 10 | RN(Rn) | RD(Rd));
	return true;
}

void MOVI2R(ARM64Reg Rd, u64 imm)
{
	const int bits = Is64Bit(Rd) ? 64 : 32;
	int i, parts = 0;
	u32 op = 0x52800000;

	if (!imm)
	{
		mov_wide(op, Rd, 0, 0);
		return;
	}
	if (imm == (bits == 64 ? ~(u64)0 : 0xFFFFFFFF))
	{
		MVN(Rd, ZR);
		return;
	}
	/* TODO: MOVN with 64 bits */
	if (bits == 32 && (imm | 0xFFFF0000) == imm)
	{
		mov_wide(0x12800000, Rd, ~(u32)imm, 0);
		return;
	}
	for (i = 0; i < bits; i += 16)
		parts += (imm >> i & 0xFFFF) != 0;
	if (parts > 1 && (try_logical(0x32000000, Rd, bits == 64 ? ZR : WZR, imm) || try_adr(Rd, imm)))
		return;
	/* The first one makes the others zero. */
	for (i = 0; i < bits; i += 16)
	{
		if (imm >> i & 0xFFFF)
		{
			mov_wide(op, Rd, (u32)(imm >> i), i);
			op = 0x72800000;
		}
	}
}

void MOVP2R(ARM64Reg Rd, const void *ptr) { MOVI2R(Rd, (uintptr_t)ptr); }

/* More bits than there are don't matter. */
static u64 to_width(ARM64Reg reg, u64 imm) { return Is64Bit(reg) ? imm : (u32)imm; }

bool TryANDI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm)
{
	imm = to_width(Rn, imm);
	if (try_logical(0x12000000, Rd, Rn, imm))
		return true;
	if (!imm)
		MOVI2R(Rd, 0);
	return !imm;
}

static bool try_or(u32 op, ARM64Reg Rd, ARM64Reg Rn, u64 imm)
{
	if (try_logical(op, Rd, Rn, imm))
		return true;
	if (!imm && Rd != Rn)
		MOV(Rd, Rn);
	return !imm;
}

bool TryORRI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm) { return try_or(0x32000000, Rd, Rn, imm); }
bool TryEORI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm) { return try_or(0x52000000, Rd, Rn, imm); }

/* Or the opposite with the opposite */
static bool try_arith(u32 op, ARM64Reg Rd, ARM64Reg Rn, u64 imm)
{
	const u64 negated = Is64Bit(Rn) ? 0 - imm : (u64)(s64)(s32)(0 - (u32)imm);
	bool shift;
	u32 val;

	if (IsImmArithmetic(imm, &val, &shift))
		add_imm(op, Rd, Rn, val, shift);
	else if (IsImmArithmetic(negated, &val, &shift))
		add_imm(op ^ 0x40000000, Rd, Rn, val, shift);
	else
		return false;
	return true;
}

bool TryADDI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm)
{
	if (imm)
		return try_arith(0x11000000, Rd, Rn, imm);
	MOV(Rd, Rn);
	return true;
}

bool TrySUBI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm)
{
	if (imm)
		return try_arith(0x51000000, Rd, Rn, imm);
	MOV(Rd, Rn);
	return true;
}

bool TryCMPI2R(ARM64Reg Rn, u64 imm) { return try_arith(0x71000000, zero_like(Rn), Rn, imm); }

void ANDI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm, ARM64Reg scratch)
{
	if (TryANDI2R(Rd, Rn, imm))
		return;
	MOVI2R(scratch, to_width(Rn, imm));
	AND(Rd, Rn, scratch);
}

void ORRI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm, ARM64Reg scratch)
{
	if (TryORRI2R(Rd, Rn, imm))
		return;
	MOVI2R(scratch, imm);
	ORR(Rd, Rn, scratch);
}

void TSTI2R(ARM64Reg Rn, u64 imm, ARM64Reg scratch)
{
	imm = to_width(Rn, imm);
	if (try_logical(0x72000000, ZR, Rn, imm))
		return;
	if (imm)
		MOVI2R(scratch, imm);
	TST(Rn, imm ? scratch : ZR);
}

void ADDI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm, ARM64Reg scratch)
{
	if (TryADDI2R(Rd, Rn, imm))
		return;
	MOVI2R(scratch, imm);
	ADD(Rd, Rn, scratch);
}

void SUBI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm, ARM64Reg scratch)
{
	if (TrySUBI2R(Rd, Rn, imm))
		return;
	MOVI2R(scratch, imm);
	SUB(Rd, Rn, scratch);
}

void SUBSI2R(ARM64Reg Rd, ARM64Reg Rn, u64 imm, ARM64Reg scratch)
{
	bool shift;
	u32 val;

	if (IsImmArithmetic(imm, &val, &shift))
	{
		add_imm(0x71000000, Rd, Rn, val, shift);
		return;
	}
	MOVI2R(scratch, imm);
	SUBS(Rd, Rn, scratch);
}

void CMPI2R(ARM64Reg Rn, u64 imm, ARM64Reg scratch)
{
	if (TryCMPI2R(Rn, imm))
		return;
	MOVI2R(scratch, imm);
	CMP(Rn, scratch);
}

/* Memory */

/* op: with INDEX_UNSIGNED */
static void load_store(u32 op, int shift, IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm)
{
	if (type == INDEX_UNSIGNED)
		op |= (u32)(imm >> shift & 0xFFF) << 10;
	else
		op = (op & ~(1U << 24)) | (u32)(imm & 0x1FF) << 12 | (type == INDEX_POST ? 0x400 : 0xC00);
	write32(op | RN(Rn) | RD(Rt));
}

static void load_store_unscaled(u32 op, ARM64Reg Rt, ARM64Reg Rn, int imm)
{
	write32(op | (u32)(imm & 0x1FF) << 12 | RN(Rn) | RD(Rt));
}

/* The upper half of a 32-bit offset is zero. */
static void load_store_reg(u32 op, ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm, bool scaled)
{
	write32(op | RM(Rm) | (Is64Bit(Rm) ? 0x6000 : 0x4000) | (scaled ? 0x1000 : 0) | RN(Rn) | RD(Rt));
}

/* Of 32 or 64 bits */
static u32 wide(ARM64Reg Rt, u32 op) { return op | (Is64Bit(Rt) ? 1U << 30 : 0); }

void LDR(IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm) { load_store(wide(Rt, 0xB9400000), Is64Bit(Rt) ? 3 : 2, type, Rt, Rn, imm); }
void LDRB(IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm) { load_store(0x39400000, 0, type, Rt, Rn, imm); }
void LDRH(IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm) { load_store(0x79400000, 1, type, Rt, Rn, imm); }
void LDRSB(IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm) { load_store(Is64Bit(Rt) ? 0x39800000 : 0x39C00000, 0, type, Rt, Rn, imm); }
void LDRSH(IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm) { load_store(Is64Bit(Rt) ? 0x79800000 : 0x79C00000, 1, type, Rt, Rn, imm); }
void STR(IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm) { load_store(wide(Rt, 0xB9000000), Is64Bit(Rt) ? 3 : 2, type, Rt, Rn, imm); }
void STRB(IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm) { load_store(0x39000000, 0, type, Rt, Rn, imm); }
void STRH(IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm) { load_store(0x79000000, 1, type, Rt, Rn, imm); }

void LDUR(ARM64Reg Rt, ARM64Reg Rn, int imm) { load_store_unscaled(wide(Rt, 0xB8400000), Rt, Rn, imm); }
void LDURH(ARM64Reg Rt, ARM64Reg Rn, int imm) { load_store_unscaled(0x78400000, Rt, Rn, imm); }

void LDR_R(ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm, bool scaled) { load_store_reg(wide(Rt, 0xB8600800), Rt, Rn, Rm, scaled); }
void LDRB_R(ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm) { load_store_reg(0x38600800, Rt, Rn, Rm, false); }
void LDRH_R(ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm) { load_store_reg(0x78600800, Rt, Rn, Rm, false); }
void LDRSB_R(ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm) { load_store_reg(Is64Bit(Rt) ? 0x38A00800 : 0x38E00800, Rt, Rn, Rm, false); }
void LDRSH_R(ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm) { load_store_reg(Is64Bit(Rt) ? 0x78A00800 : 0x78E00800, Rt, Rn, Rm, false); }
void STR_R(ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm) { load_store_reg(wide(Rt, 0xB8200800), Rt, Rn, Rm, false); }
void STRB_R(ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm) { load_store_reg(0x38200800, Rt, Rn, Rm, false); }
void STRH_R(ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm) { load_store_reg(0x78200800, Rt, Rn, Rm, false); }

static void load_store_pair(u32 op, int shift, IndexType type, ARM64Reg Rt, ARM64Reg Rt2, ARM64Reg Rn, int imm)
{
	const u32 how = type == INDEX_POST ? 1 : type == INDEX_PRE ? 3 : 2;

	write32(op | how << 23 | (u32)(imm >> shift & 0x7F) << 15 | RA(Rt2) | RN(Rn) | RD(Rt));
}

void LDP(IndexType type, ARM64Reg Rt, ARM64Reg Rt2, ARM64Reg Rn, int imm) { load_store_pair(0x28400000 | SF(Rt), Is64Bit(Rt) ? 3 : 2, type, Rt, Rt2, Rn, imm); }
void STP(IndexType type, ARM64Reg Rt, ARM64Reg Rt2, ARM64Reg Rn, int imm) { load_store_pair(0x28000000 | SF(Rt), Is64Bit(Rt) ? 3 : 2, type, Rt, Rt2, Rn, imm); }

/* X29 and X30 are at the bottom, and one that is left over has 16 bytes for itself. */
static void saved_regs(u32 gprs, u32 fprs, bool load)
{
	ARM64Reg regs[2];
	int i, count = 0, offset = 16;

	for (i = 0; i < 64; i++)
	{
		if ((i < 32 ? gprs >> i : fprs >> (i - 32)) & 1)
			regs[count++] = i < 32 ? X0 + i : D0 + i - 32;
		if (!count || (count == 1 && i != 31 && i != 63))
			continue;
		if (count == 2 && i < 32)
			(load ? LDP : STP)(INDEX_SIGNED, regs[0], regs[1], SP, offset);
		else if (count == 2)
			(load ? LDP_F : STP_F)(64, INDEX_SIGNED, regs[0], regs[1], SP, offset);
		else if (i < 32)
			(load ? LDR : STR)(INDEX_UNSIGNED, regs[0], SP, offset);
		else
			(load ? LDR_F : STR_F)(64, INDEX_UNSIGNED, regs[0], SP, offset);
		offset += 16;
		count = 0;
	}
}

static int saved_size(u32 gprs, u32 fprs)
{
	int gpr_count = 0, fpr_count = 0;

	for (; gprs; gprs &= gprs - 1)
		gpr_count++;
	for (; fprs; fprs &= fprs - 1)
		fpr_count++;
	return 16 + (gpr_count + 1) / 2 * 16 + (fpr_count + 1) / 2 * 16;
}

void ABI_PushRegisters(u32 gprs, u32 fprs)
{
	STP(INDEX_PRE, FP, LR, SP, -saved_size(gprs, fprs));
	add_imm(0x11000000, FP, SP, 0, false);
	saved_regs(gprs, fprs, false);
}

void ABI_PopRegisters(u32 gprs, u32 fprs)
{
	saved_regs(gprs, fprs, true);
	LDP(INDEX_POST, FP, LR, SP, saved_size(gprs, fprs));
}

/* The FPU */

/* 0 for 8 bits to 4 for 128 */
static int size_shift(int size) { return size == 128 ? 4 : size == 64 ? 3 : size == 32 ? 2 : size == 16 ? 1 : 0; }
/* In loads and stores */
static u32 size_bits(int size) { return size == 128 ? 1U << 23 : (u32)size_shift(size) << 30; }

void LDR_F(int size, IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm) { load_store(0x3D400000 | size_bits(size), size_shift(size), type, Rt, Rn, imm); }
void STR_F(int size, IndexType type, ARM64Reg Rt, ARM64Reg Rn, int imm) { load_store(0x3D000000 | size_bits(size), size_shift(size), type, Rt, Rn, imm); }
void LDUR_F(int size, ARM64Reg Rt, ARM64Reg Rn, int imm) { load_store_unscaled(0x3C400000 | size_bits(size), Rt, Rn, imm); }
void STUR_F(int size, ARM64Reg Rt, ARM64Reg Rn, int imm) { load_store_unscaled(0x3C000000 | size_bits(size), Rt, Rn, imm); }
void LDR_FR(int size, ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm) { load_store_reg(0x3C600800 | size_bits(size), Rt, Rn, Rm, false); }
void STR_FR(int size, ARM64Reg Rt, ARM64Reg Rn, ARM64Reg Rm) { load_store_reg(0x3C200800 | size_bits(size), Rt, Rn, Rm, false); }
void LDP_F(int size, IndexType type, ARM64Reg Rt, ARM64Reg Rt2, ARM64Reg Rn, int imm) { load_store_pair(0x2C400000 | (u32)(size_shift(size) - 2) << 30, size_shift(size), type, Rt, Rt2, Rn, imm); }
void STP_F(int size, IndexType type, ARM64Reg Rt, ARM64Reg Rt2, ARM64Reg Rn, int imm) { load_store_pair(0x2C000000 | (u32)(size_shift(size) - 2) << 30, size_shift(size), type, Rt, Rt2, Rn, imm); }

static void load_store_multiple(u32 op, int size, int count, ARM64Reg Rt, ARM64Reg Rn)
{
	static const u8 opcodes[4] = { 7, 10, 6, 2 };

	write32(op | QUAD(Rt) | (u32)opcodes[count - 1] << 12 | (u32)size_shift(size) << 10 | RN(Rn) | RD(Rt));
}

void LD1(int size, int count, ARM64Reg Rt, ARM64Reg Rn) { load_store_multiple(0x0CDF0000, size, count, Rt, Rn); }
void ST1(int size, int count, ARM64Reg Rt, ARM64Reg Rn) { load_store_multiple(0x0C9F0000, size, count, Rt, Rn); }

static void fff(u32 op, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
	write32(op | DBL(Rd) | RM(Rm) | RN(Rn) | RD(Rd));
}

void FMOV(ARM64Reg Rd, ARM64Reg Rn)
{
	if (Rn < S0)
		write32(0x1E270000 | RN(Rn) | RD(Rd));
	else if (Rd < S0)
		write32(0x1E260000 | RN(Rn) | RD(Rd));
	else
		fff(0x1E204000, Rd, Rn, 0);
}

void FABS(ARM64Reg Rd, ARM64Reg Rn) { fff(0x1E20C000, Rd, Rn, 0); }
void FNEG(ARM64Reg Rd, ARM64Reg Rn) { fff(0x1E214000, Rd, Rn, 0); }
void FSQRT(ARM64Reg Rd, ARM64Reg Rn) { fff(0x1E21C000, Rd, Rn, 0); }
void FADD(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { fff(0x1E202800, Rd, Rn, Rm); }
void FSUB(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { fff(0x1E203800, Rd, Rn, Rm); }
void FMUL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { fff(0x1E200800, Rd, Rn, Rm); }
void FNMUL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { fff(0x1E208800, Rd, Rn, Rm); }
void FDIV(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { fff(0x1E201800, Rd, Rn, Rm); }
void FMAX(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { fff(0x1E204800, Rd, Rn, Rm); }
void FMIN(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { fff(0x1E205800, Rd, Rn, Rm); }
void FMADD(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra) { fff(0x1F000000 | RA(Ra), Rd, Rn, Rm); }
void FMSUB(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, ARM64Reg Ra) { fff(0x1F008000 | RA(Ra), Rd, Rn, Rm); }
void FCMP(ARM64Reg Rn, ARM64Reg Rm) { write32(0x1E202000 | DBL(Rn) | RM(Rm) | RN(Rn)); }
void FCMP_0(ARM64Reg Rn) { write32(0x1E202008 | DBL(Rn) | RN(Rn)); }
void FCSEL(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, CCFlags cond) { fff(0x1E200C00 | (u32)cond << 12, Rd, Rn, Rm); }
void SCVTF(ARM64Reg Rd, ARM64Reg Rn) { fff(0x5E21D800, Rd, Rn, 0); }

void FCVTS(ARM64Reg Rd, ARM64Reg Rn, RoundingMode round)
{
	static const u32 ops[4] = { 0x5E21B800, 0x5E21A800, 0x5EA1A800, 0x5EA1B800 };

	fff(ops[round], Rd, Rn, 0);
}

void FCVTZS_I(ARM64Reg Rd, ARM64Reg Rn, int scale) { write32(0x5F00FC00 | (u32)(64 - scale) << 16 | RN(Rn) | RD(Rd)); }

bool TryMOVI2F(ARM64Reg Rd, float value)
{
	u32 imm8;

	if (!float_to_imm8(value, &imm8))
		return false;
	write32(0x1E201000 | imm8 << 13 | RD(Rd));
	return true;
}

void MOVI2F(ARM64Reg Rd, float value, ARM64Reg scratch, bool negate)
{
	u32 bits;

	memcpy(&bits, &value, sizeof(bits));
	if (!(bits << 1))
	{
		FMOV(Rd, WZR);
		if (negate != (bits != 0))
			FNEG(Rd, Rd);
		return;
	}
	if (negate)
	{
		bits ^= 0x80000000;
		value = -value;
	}
	if (!TryMOVI2F(Rd, value))
	{
		MOVI2R(scratch, bits);
		FMOV(Rd, scratch);
	}
}

/* Vectors */

static void vvv(u32 op, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm)
{
	write32(op | QUAD(Rd) | RM(Rm) | RN(Rn) | RD(Rd));
}

/* The size of floats, and of integers */
static u32 float_size(int size) { return (u32)(size >> 6) << 22; }
static u32 int_size(int size) { return (u32)size_shift(size) << 22; }

void MOV_V(ARM64Reg Rd, ARM64Reg Rn) { ORR_V(Rd, Rn, Rn); }
void AND_V(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { vvv(0x0E201C00, Rd, Rn, Rm); }
void ORR_V(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { vvv(0x0EA01C00, Rd, Rn, Rm); }
void EOR_V(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { vvv(0x2E201C00, Rd, Rn, Rm); }
void FNEG_V(int size, ARM64Reg Rd, ARM64Reg Rn) { vvv(0x2EA0F800 | float_size(size), Rd, Rn, 0); }
void FADD_V(int size, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { vvv(0x0E20D400 | float_size(size), Rd, Rn, Rm); }
void FMUL_V(int size, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { vvv(0x2E20DC00 | float_size(size), Rd, Rn, Rm); }
void FMLA_V(int size, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { vvv(0x0E20CC00 | float_size(size), Rd, Rn, Rm); }
void FMAXNM_V(int size, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { vvv(0x0E20C400 | float_size(size), Rd, Rn, Rm); }
void FMINNM_V(int size, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { vvv(0x0EA0C400 | float_size(size), Rd, Rn, Rm); }
void FCMEQ_V(int size, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { vvv(0x0E20E400 | float_size(size), Rd, Rn, Rm); }
void SMAX_V(int size, ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm) { vvv(0x0E206400 | int_size(size), Rd, Rn, Rm); }

/* The bits of the index are where the size has room for them. */
static u32 element(int index) { return (u32)(index & 1) << 21 | (u32)(index & 2) << 10; }

void FMUL_E(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, int index) { vvv(0x0F809000 | element(index), Rd, Rn, Rm); }
void FMLA_E(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, int index) { vvv(0x0F801000 | element(index), Rd, Rn, Rm); }

/* imm: the size of the elements, plus or minus the shift */
static void shift_imm(u32 op, int imm, ARM64Reg Rd, ARM64Reg Rn)
{
	write32(op | (u32)imm << 16 | RN(Rn) | RD(Rd));
}

static void to_float(u32 op, u32 op_scaled, int size, ARM64Reg Rd, ARM64Reg Rn, int scale)
{
	if (scale)
		shift_imm(op_scaled | QUAD(Rd), size * 2 - scale, Rd, Rn);
	else
		vvv(op | float_size(size), Rd, Rn, 0);
}

void SCVTF_V(int size, ARM64Reg Rd, ARM64Reg Rn, int scale) { to_float(0x0E21D800, 0x0F00E400, size, Rd, Rn, scale); }
void UCVTF_V(int size, ARM64Reg Rd, ARM64Reg Rn, int scale) { to_float(0x2E21D800, 0x2F00E400, size, Rd, Rn, scale); }
void FCVTZU_V(int size, ARM64Reg Rd, ARM64Reg Rn) { vvv(0x2EA1B800 | float_size(size), Rd, Rn, 0); }
void SHL_V(int size, ARM64Reg Rd, ARM64Reg Rn, int shift) { shift_imm(0x0F005400 | QUAD(Rd), size + shift, Rd, Rn); }
void USHR_V(int size, ARM64Reg Rd, ARM64Reg Rn, int shift) { shift_imm(0x2F000400 | QUAD(Rd), size * 2 - shift, Rd, Rn); }
void SXTL(int src_size, ARM64Reg Rd, ARM64Reg Rn) { shift_imm(0x0F00A400, src_size, Rd, Rn); }
void UXTL(int src_size, ARM64Reg Rd, ARM64Reg Rn) { shift_imm(0x2F00A400, src_size, Rd, Rn); }
void XTN(int dest_size, ARM64Reg Rd, ARM64Reg Rn) { write32(0x0E212800 | int_size(dest_size) | RN(Rn) | RD(Rd)); }
void UQXTN(int dest_size, ARM64Reg Rd, ARM64Reg Rn) { write32(0x2E214800 | int_size(dest_size) | RN(Rn) | RD(Rd)); }
void SHRN(int dest_size, ARM64Reg Rd, ARM64Reg Rn, int shift) { shift_imm(0x0F008400, dest_size * 2 - shift, Rd, Rn); }
void EXT(ARM64Reg Rd, ARM64Reg Rn, ARM64Reg Rm, int index) { vvv(0x2E000000 | (u32)index << 11, Rd, Rn, Rm); }

/* The lowest bit that is set is the size, the index is above it. */
static u32 lane(int size, int index) { return (u32)(index * 2 + 1) << size_shift(size); }

void INS(int size, ARM64Reg Rd, int index1, ARM64Reg Rn, int index2)
{
	write32(0x6E000400 | lane(size, index1) << 16 | (u32)index2 << size_shift(size) << 11 | RN(Rn) | RD(Rd));
}

void UMOV(int size, ARM64Reg Rd, ARM64Reg Rn, int index) { write32(0x0E003C00 | wide(Rd, 0) | lane(size, index) << 16 | RN(Rn) | RD(Rd)); }
void DUP(int size, ARM64Reg Rd, ARM64Reg Rn) { vvv(0x0E000C00 | lane(size, 0) << 16, Rd, Rn, 0); }

static void mod_imm(u32 op, ARM64Reg Rd, u32 imm8, int shift)
{
	write32(op | QUAD(Rd) | (imm8 & 0xE0) << 11 | (u32)shift << 10 | (imm8 & 0x1F) << 5 | RD(Rd));
}

void MOVI(ARM64Reg Rd, u32 imm8, int shift) { mod_imm(0x0F000400, Rd, imm8, shift); }
void MVNI(ARM64Reg Rd, u32 imm8, int shift) { mod_imm(0x2F000400, Rd, imm8, shift); }
