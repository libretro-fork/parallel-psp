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
#if PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64)

#include <string.h>
#include "Common/CPUDetect.h"
#include "Common/LogC.h"
#include "Common/MemoryUtil.h"
#include "Common/x64Emitter.h"

typedef struct normal_op_t
{
	u8 to_rm, from_rm, imm8, imm32, simm8, eax_imm8, eax_imm32, ext;
} normal_op_t;

enum
{
#define X(name, a, b, c, d, e, f, g, h) NORMAL_##name,
	X64_NORMAL_OPS(X)
#undef X
	NORMAL_COUNT
};

static const normal_op_t normal_ops[NORMAL_COUNT] =
{
#define X(name, a, b, c, d, e, f, g, h) { a, b, c, d, e, f, g, h },
	X64_NORMAL_OPS(X)
#undef X
};

static u8 *align_code(int size)
{
	const int over = (int)((uintptr_t)code_ptr & (size - 1));

	if (over)
	{
		memset(code_ptr, 0xCC, size - over);
		code_ptr += size - over;
	}
	return code_ptr;
}

u8 *AlignCode4(void) { return align_code(4); }
u8 *AlignCode16(void) { return align_code(16); }
/* Memory protection is by the page. */
u8 *AlignCodePage(void) { return align_code(GetMemoryProtectPageSize()); }

u8 *NopAlignCode16(void)
{
	/* From https://stackoverflow.com/questions/25545470/long-multi-byte-nops-commonly-understood-macros-or-other-notation */
	static const u8 nops[16][15] =
	{
		{ 0 },
		{ 0x90 },
		{ 0x66, 0x90 },
		{ 0x0F, 0x1F, 0x00 },
		{ 0x0F, 0x1F, 0x40, 0x00 },
		{ 0x0F, 0x1F, 0x44, 0x00, 0x00 },
		{ 0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00 },
		{ 0x0F, 0x1F, 0x80, 0x00, 0x00, 0x00, 0x00 },
		{ 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00 },
		{ 0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00 },
		{ 0x66, 0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00 },
		{ 0x66, 0x66, 0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00 },
		{ 0x66, 0x66, 0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x90 },
		{ 0x66, 0x66, 0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x66, 0x90 },
		{ 0x66, 0x66, 0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x1F, 0x00 },
		{ 0x66, 0x66, 0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x1F, 0x40, 0x00 }
	};
	const int count = -(int)((uintptr_t)code_ptr & 15) & 15;

	memcpy(code_ptr, nops[count], count);
	code_ptr += count;
	return code_ptr;
}

static void write_modrm(int mod, int reg, int rm)
{
	code_write8((mod << 6) | ((reg & 7) << 3) | (rm & 7));
}

/* reg: the other operand, or what is in its place */
static void write_rex(OpArg arg, int op_bits, int bits, int reg)
{
#if PPSSPP_ARCH(AMD64)
	u8 op = 0x40;

	if (op_bits == 64) /* REX.W: 64 bits */
		op |= 8;
	if (reg & 8) /* REX.R: the reg field is R8-R15 */
		op |= 4;
	if (arg.indexReg & 8) /* REX.X: the index is */
		op |= 2;
	if (arg.offsetOrBaseReg & 8) /* REX.B: the rm field or the base is */
		op |= 1;
	/* Also for SIL, DIL, BPL and SPL, which would be AH etc. without */
	if (op != 0x40 || (arg.scale == SCALE_NONE && bits == 8 && (arg.offsetOrBaseReg & 0x10C) == 4) || (op_bits == 8 && (reg & 0x10C) == 4))
		code_write8(op);
#endif
}

/* extra: how many bytes there are after it, which rip-relative addresses count */
static void write_rest(OpArg arg, int extra, int reg)
{
	int base  = arg.offsetOrBaseReg;
	int index = arg.indexReg;
	int disp  = (int)(s64)arg.offset;
	int mod;
	bool sib  = false;

	if (arg.scale == SCALE_RIP)
	{
		/* On 32-bit, it's the address. */
		write_modrm(0, reg, 5);
#if PPSSPP_ARCH(AMD64)
		code_write32((u32)(arg.offset - ((u64)(uintptr_t)code_ptr + 4 + extra)));
#else
		code_write32((u32)arg.offset);
#endif
		return;
	}
	if (arg.scale == SCALE_NONE)
	{
		write_modrm(3, reg, base);
		return;
	}
	if (arg.scale >= SCALE_NOBASE_2 && arg.scale <= SCALE_NOBASE_8)
	{
		sib  = true;
		mod  = 0;
		base = 5;
	}
	else
	{
		/* That of esp is for one with an index, so it needs one that is no index. */
		if (arg.scale < SCALE_ATREG)
			sib = true;
		else if ((base & 7) == 4)
		{
			sib   = true;
			index = base;
		}
		/* That of ebp has no form without a displacement. */
		if (disp < -128 || disp > 127)
			mod = 2;
		else if (disp == 0 && arg.scale == SCALE_ATREG && (base & 7) != 4 && (base & 7) != 5)
			mod = 0;
		else
			mod = 1;
	}

	write_modrm(mod, reg, sib ? 4 : base);
	if (sib)
	{
		int shift;

		switch (arg.scale)
		{
		case SCALE_2: case SCALE_NOBASE_2: shift = 1; break;
		case SCALE_4: case SCALE_NOBASE_4: shift = 2; break;
		case SCALE_8: case SCALE_NOBASE_8: shift = 3; break;
		default: shift = 0; break;
		}
		code_write8((shift << 6) | ((index & 7) << 3) | (base & 7));
	}
	if (mod == 1)
		code_write8(disp);
	else if (mod == 2 || (arg.scale >= SCALE_NOBASE_2 && arg.scale <= SCALE_NOBASE_8))
		code_write32((u32)disp);
}

/* W if it's of 64 bits, B if it's R8-R15 */
static void write_reg_rex(int bits, X64Reg reg)
{
	const int rex = 0x40 | (bits == 64 ? 8 : 0) | (reg >> 3 ? 1 : 0);

	if (rex != 0x40)
		code_write8(rex);
}

void INT3(void) { code_write8(0xCC); }
void RET(void) { code_write8(0xC3); }
void PUSHF(void) { code_write8(0x9C); }
void POPF(void) { code_write8(0x9D); }
void CDQ(void) { code_write8(0x99); }

void NOP(int bytes)
{
	static const u8 nops[11][11] =
	{
		{ 0x90 },
		{ 0x66, 0x90 },
		{ 0x0F, 0x1F, 0x00 },
		{ 0x0F, 0x1F, 0x40, 0x00 },
		{ 0x0F, 0x1F, 0x44, 0x00, 0x00 },
		{ 0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00 },
		{ 0x0F, 0x1F, 0x80, 0x00, 0x00, 0x00, 0x00 },
		{ 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00 },
		{ 0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00 },
		{ 0x66, 0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00 },
		{ 0x66, 0x66, 0x66, 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00 }
	};

	/* Longer ones than 11 are slow on older AMD processors. */
	while (bytes > 0)
	{
		const int count = bytes < 11 ? bytes : 11;

		memcpy(code_ptr, nops[count - 1], count);
		code_ptr += count;
		bytes    -= count;
	}
}

/* These are always of 64 bits on 64-bit. */
void PUSH(X64Reg reg)
{
	write_reg_rex(32, reg);
	code_write8(0x50 + (reg & 7));
}

void POP(X64Reg reg)
{
	write_reg_rex(32, reg);
	code_write8(0x58 + (reg & 7));
}

void PUSH_OP(int bits, OpArg arg)
{
	switch (arg.scale)
	{
	case SCALE_NONE:
		PUSH(op_reg(arg));
		break;
	case SCALE_IMM8:
		code_write8(0x6A);
		code_write8((u8)arg.offset);
		break;
	case SCALE_IMM16:
		code_write8(0x66);
		code_write8(0x68);
		code_write16((u16)arg.offset);
		break;
	case SCALE_IMM32:
		code_write8(0x68);
		code_write32((u32)arg.offset);
		break;
	default:
		if (bits == 16)
			code_write8(0x66);
		write_rex(arg, bits, bits, 6);
		code_write8(0xFF);
		write_rest(arg, 0, 6);
		break;
	}
}

FixupBranch J(bool is_far)
{
	FixupBranch branch;

	if (is_far)
	{
		code_write8(0xE9);
		code_write32(0);
	}
	else
	{
		code_write8(0xEB);
		code_write8(0);
	}
	branch.type = is_far ? 1 : 0;
	branch.ptr  = code_ptr;
	return branch;
}

FixupBranch J_CC(CCFlags cc, bool is_far)
{
	FixupBranch branch;

	if (is_far)
	{
		code_write8(0x0F);
		code_write8(0x80 + cc);
		code_write32(0);
	}
	else
	{
		code_write8(0x70 + cc);
		code_write8(0);
	}
	branch.type = is_far ? 1 : 0;
	branch.ptr  = code_ptr;
	return branch;
}

void SetJumpTarget(FixupBranch branch)
{
	const s32 distance = (s32)(code_ptr - branch.ptr);

	if (branch.type == 0)
	{
		if (distance > 127)
			ERROR_LOG(LOG_JIT, "SetJumpTarget: %d bytes are too far", (int)distance);
		branch.ptr[-1] = (u8)distance;
	}
	else
		memcpy(branch.ptr - sizeof(distance), &distance, sizeof(distance));
}

void JMP(const u8 *addr, bool is_far)
{
	if (is_far)
	{
		code_write8(0xE9);
		code_write32((u32)(addr - (code_ptr + 4)));
	}
	else
	{
		code_write8(0xEB);
		code_write8((u8)(addr - (code_ptr + 1)));
	}
}

void J_CC_TO(CCFlags cc, const u8 *addr, bool is_far)
{
	const ptrdiff_t distance = addr - (code_ptr + 2);

	if (distance < -0x80 || distance >= 0x80 || is_far)
	{
		code_write8(0x0F);
		code_write8(0x80 + cc);
		code_write32((u32)(addr - (code_ptr + 4)));
	}
	else
	{
		code_write8(0x70 + cc);
		code_write8((u8)distance);
	}
}

void JMPptr(OpArg arg)
{
	write_rex(arg, 0, 0, 4);
	code_write8(0xFF);
	write_rest(arg, 0, 4);
}

bool CanCALLDirect(const void *func)
{
	const s64 distance = (const u8 *)func - (code_ptr + 5);

	return distance >= -0x7FFFFFFF - 1 && distance <= 0x7FFFFFFF;
}

void CALL(const void *func)
{
	code_write8(0xE8);
	code_write32((u32)((const u8 *)func - (code_ptr + 4)));
}

void CALLptr(OpArg arg)
{
	write_rex(arg, 0, 0, 2);
	code_write8(0xFF);
	write_rest(arg, 0, 2);
}

/* One of two bytes, the first of which is 0F */
static void write_0f(int op_bits, int bits, int op, int reg, OpArg arg)
{
	if (op_bits == 16)
		code_write8(0x66);
	write_rex(arg, op_bits, bits, reg);
	code_write8(0x0F);
	code_write8(op);
	write_rest(arg, 0, reg);
}

void SETcc(CCFlags cc, OpArg dest) { write_0f(0, 8, 0x90 + cc, 0, dest); }
void CMOVcc(int bits, X64Reg dest, OpArg src, CCFlags cc) { write_0f(bits, bits, 0x40 + cc, dest, src); }
void BSR(int bits, X64Reg dest, OpArg src) { write_0f(bits, bits, 0xBD, dest, src); }
void IMUL_R(int bits, X64Reg reg, OpArg arg) { write_0f(bits, bits, 0xAF, reg, arg); }
void STMXCSR(OpArg arg) { write_0f(0, 0, 0xAE, 3, arg); }
void LDMXCSR(OpArg arg) { write_0f(0, 0, 0xAE, 2, arg); }

void IMUL_I(int bits, X64Reg dest, OpArg arg, s32 imm)
{
	const bool fits = imm == (s8)imm;

	if (bits == 16)
		code_write8(0x66);
	write_rex(arg, bits, bits, dest);
	code_write8(fits ? 0x6B : 0x69);
	write_rest(arg, fits ? 1 : bits == 16 ? 2 : 4, dest);
	if (fits)
		code_write8(imm);
	else if (bits == 16)
		code_write16((u16)imm);
	else
		code_write32((u32)imm);
}

void BSWAP(int bits, X64Reg reg)
{
	write_reg_rex(bits, reg);
	code_write8(0x0F);
	code_write8(0xC8 + (reg & 7));
}

void LEA(int bits, X64Reg dest, OpArg src)
{
	if (bits == 16)
		code_write8(0x66);
	write_rex(src, bits, bits, dest);
	code_write8(0x8D);
	write_rest(src, 0, dest);
}

void MOVSX(int dbits, int sbits, X64Reg dest, OpArg src)
{
	if (dbits == sbits)
		MOV(dbits, R(dest), src);
	else if (sbits == 32)
	{
		write_rex(src, dbits, sbits, dest);
		code_write8(0x63);
		write_rest(src, 0, dest);
	}
	else
		write_0f(dbits, sbits, sbits == 8 ? 0xBE : 0xBF, dest, src);
}

void MOVZX(int dbits, int sbits, X64Reg dest, OpArg src)
{
	/* What is written to the lower 32 bits makes the others 0. */
	if (dbits == 64 && sbits < 64)
		dbits = 32;
	if (dbits == sbits)
		MOV(dbits, R(dest), src);
	else
		write_0f(dbits, sbits, sbits == 8 ? 0xB6 : 0xB7, dest, src);
}

static void write_muldiv(int bits, OpArg arg, int ext)
{
	if (bits == 16)
		code_write8(0x66);
	write_rex(arg, bits, bits, 0);
	code_write8(bits == 8 ? 0xF6 : 0xF7);
	write_rest(arg, 0, ext);
}

#define X(name, ext) void name(int bits, OpArg arg) { write_muldiv(bits, arg, ext); }
X64_MULDIV_OPS(X)
#undef X

static void write_shift(int bits, OpArg dest, OpArg shift, int ext)
{
	const bool imm = shift.scale == SCALE_IMM8;
	const bool one = imm && (u8)shift.offset == 1;

	if (bits == 16)
		code_write8(0x66);
	write_rex(dest, bits, bits, 0);
	code_write8((one ? 0xD0 : imm ? 0xC0 : 0xD2) + (bits == 8 ? 0 : 1));
	write_rest(dest, imm && !one ? 1 : 0, ext);
	if (imm && !one)
		code_write8((u8)shift.offset);
}

#define X(name, ext) void name(int bits, OpArg dest, OpArg shift) { write_shift(bits, dest, shift, ext); }
X64_SHIFT_OPS(X)
#undef X

static void write_normal_imm(int bits, int op, OpArg dest, OpArg imm)
{
	const normal_op_t *const n = &normal_ops[op];
	const bool reg             = dest.scale == SCALE_NONE;
	const bool eax             = reg && dest.offsetOrBaseReg == EAX;
	const s32 value            = imm.scale == SCALE_IMM16 ? (s16)imm.offset : (s32)imm.offset;

	if (bits == 16)
		code_write8(0x66);
	write_rex(dest, bits, bits, 0);

	if (bits == 8)
	{
		if (eax && n->eax_imm8 != 0xCC)
			code_write8(n->eax_imm8);
		else if (reg && op == NORMAL_MOV)
			code_write8(0xB0 + (dest.offsetOrBaseReg & 7));
		else
		{
			code_write8(n->imm8);
			write_rest(dest, 1, n->ext);
		}
		code_write8((u8)imm.offset);
	}
	else if (imm.scale == SCALE_IMM8 || (imm.scale != SCALE_IMM64 && n->simm8 != 0xCC && value == (s8)value))
	{
		code_write8(n->simm8);
		write_rest(dest, 1, n->ext);
		code_write8((u8)imm.offset);
	}
	else if (imm.scale == SCALE_IMM64)
	{
		if (op != NORMAL_MOV || !reg || bits != 64)
			ERROR_LOG(LOG_JIT, "Only MOV to a register has 64-bit constants");
		code_write8(0xB8 + (dest.offsetOrBaseReg & 7));
		code_write64(imm.offset);
	}
	else
	{
		if (reg && op == NORMAL_MOV && bits != 64)
			code_write8(0xB8 + (dest.offsetOrBaseReg & 7));
		else if (eax && n->eax_imm32 != 0xCC)
			code_write8(n->eax_imm32);
		else
		{
			code_write8(n->imm32);
			write_rest(dest, bits == 16 ? 2 : 4, n->ext);
		}
		if (bits == 16)
			code_write16((u16)imm.offset);
		else
			code_write32((u32)imm.offset);
	}
}

static void write_normal(int bits, int op, OpArg a1, OpArg a2)
{
	const bool to_rm = !op_is_reg(a1);
	const OpArg rm   = to_rm ? a1 : a2;
	const int reg    = to_rm ? a2.offsetOrBaseReg : a1.offsetOrBaseReg;

	if (op_is_imm(a1))
	{
		ERROR_LOG(LOG_JIT, "A constant can't be written to");
		return;
	}
	if (op_is_imm(a2))
	{
		write_normal_imm(bits, op, a1, a2);
		return;
	}
	if (bits == 16)
		code_write8(0x66);
	write_rex(rm, bits, bits, reg);
	code_write8((to_rm ? normal_ops[op].to_rm : normal_ops[op].from_rm) - (bits == 8 ? 1 : 0));
	write_rest(rm, 0, reg);
}

#define X(name, a, b, c, d, e, f, g, h) void name(int bits, OpArg a1, OpArg a2) { write_normal(bits, NORMAL_##name, a1, a2); }
X64_NORMAL_OPS(X)
#undef X

/* op: with 38 or 3A before it if it's one of three bytes */
static void write_sse(int prefix, int op, X64Reg reg, OpArg arg, int extra)
{
	if (prefix)
		code_write8(prefix);
	write_rex(arg, 0, 0, reg);
	code_write8(0x0F);
	if (op > 0xFF)
		code_write8(op >> 8);
	code_write8(op & 0xFF);
	write_rest(arg, extra, reg);
}

/* wide: 256 bits, w: that of 64-bit registers. reg2: INVALID_REG if there is none */
static void write_vex(bool wide, int w, int prefix, int op, X64Reg reg1, X64Reg reg2, OpArg arg, int extra)
{
	const int map  = op >> 8 == 0x3A ? 3 : op >> 8 == 0x38 ? 2 : 1;
	const int pp   = prefix == 0x66 ? 1 : prefix == 0xF3 ? 2 : prefix == 0xF2 ? 3 : 0;
	const int r    = reg1 & 8 ? 0 : 0x80;
	const int x    = arg.indexReg & 8 ? 0 : 0x40;
	const int b    = arg.offsetOrBaseReg & 8 ? 0 : 0x20;
	const int rest = ((reg2 == INVALID_REG ? 0xF : reg2 ^ 0xF) << 3) | (wide ? 4 : 0) | pp;

	if (x && b && !w && map == 1)
	{
		code_write8(0xC5);
		code_write8(r | rest);
	}
	else
	{
		code_write8(0xC4);
		code_write8(r | x | b | map);
		code_write8((w ? 0x80 : 0) | rest);
	}
	code_write8(op & 0xFF);
	write_rest(arg, extra, reg1);
}

#define X(name, prefix, op) void name(X64Reg reg, OpArg arg) { write_sse(prefix, op, reg, arg, 0); }
X64_SSE_OPS(X)
#undef X
#define X(name, prefix, op) void name(OpArg arg, X64Reg reg) { write_sse(prefix, op, reg, arg, 0); }
X64_SSE_STORE_OPS(X)
#undef X
#define X(name, prefix, op) \
	void name(X64Reg reg, OpArg arg, u8 imm) \
	{ \
		write_sse(prefix, op, reg, arg, 1); \
		code_write8(imm); \
	}
X64_SSE_IMM_OPS(X)
#undef X

static void write_sse_shift(int op, int ext, X64Reg dest, X64Reg reg, int shift)
{
	if (dest != reg && cpu_info.bAVX)
		write_vex(false, 0, 0x66, op, ext, dest, R(reg), 1);
	else
	{
		if (dest != reg)
			MOVDQA(dest, R(reg));
		write_sse(0x66, op, ext, R(dest), 1);
	}
	code_write8(shift);
}

#define X(name, op, ext) \
	void name##_I(X64Reg reg, int shift) { write_sse_shift(op, ext, reg, reg, shift); } \
	void name##_3(X64Reg dest, X64Reg reg, int shift) { write_sse_shift(op, ext, dest, reg, shift); }
X64_SSE_SHIFTS(X)
#undef X

#define X(name, prefix, op) void name(int bits, X64Reg dest, X64Reg reg, OpArg arg) { write_vex(bits == 256, 0, prefix, op, dest, reg, arg, 0); }
X64_AVX_OPS(X)
#undef X
#define X(name, prefix, op) void name(X64Reg dest, X64Reg reg, OpArg arg) { write_vex(false, 0, prefix, op, dest, reg, arg, 0); }
X64_AVX_SCALAR_OPS(X)
#undef X

/* To a register it's the other one, which Valgrind knows. */
void MOVSS_ST(OpArg arg, X64Reg reg)
{
	if (op_is_reg(arg))
		MOVSS(op_reg(arg), R(reg));
	else
		write_sse(0xF3, 0x11, reg, arg, 0);
}

void MOVSD_ST(OpArg arg, X64Reg reg)
{
	if (op_is_reg(arg))
		MOVSD(op_reg(arg), R(reg));
	else
		write_sse(0xF2, 0x11, reg, arg, 0);
}

void MOVQ_xmm(X64Reg reg, OpArg arg)
{
#if PPSSPP_ARCH(AMD64)
	code_write8(0x66);
	write_rex(arg, 64, 0, reg);
	code_write8(0x0F);
	code_write8(0x6E);
	write_rest(arg, 0, reg);
#else
	write_sse(0xF3, 0x7E, reg, arg, 0);
#endif
}

void MOVQ_xmm_ST(OpArg arg, X64Reg reg)
{
	if (reg > 7 || op_is_reg(arg))
	{
		code_write8(0x66);
		write_rex(arg, 64, 0, reg);
		code_write8(0x0F);
		code_write8(0x7E);
		write_rest(arg, 0, reg);
	}
	else
		write_sse(0x66, 0xD6, reg, arg, 0);
}

void MOVHLPS(X64Reg reg1, X64Reg reg2) { write_sse(0, 0x12, reg1, R(reg2), 0); }

void INSERTPS(X64Reg reg, OpArg arg, u8 to, u8 from, u8 zero_mask)
{
	write_sse(0x66, 0x3A21, reg, arg, 1);
	code_write8((from << 6) | (to << 4) | zero_mask);
}

void PEXTRW(X64Reg dest, X64Reg reg, u8 lane)
{
	write_sse(0x66, 0xC5, dest, R(reg), 1);
	code_write8(lane);
}

void PEXTRW_ST(OpArg dest, X64Reg reg, u8 lane)
{
	write_sse(0x66, 0x3A15, reg, dest, 1);
	code_write8(lane);
}

void PEXTRD(OpArg dest, X64Reg reg, u8 lane)
{
	write_sse(0x66, 0x3A16, reg, dest, 1);
	code_write8(lane);
}

void VPBROADCASTD(int bits, X64Reg dest, OpArg arg) { write_vex(bits == 256, 0, 0x66, 0x3858, dest, INVALID_REG, arg, 0); }
void VPGATHERDD(int bits, X64Reg dest, OpArg arg, X64Reg mask) { write_vex(bits == 256, 0, 0x66, 0x3890, dest, mask, arg, 0); }

void SARX(int bits, X64Reg dest, OpArg arg, X64Reg shift) { write_vex(false, bits == 64, 0xF3, 0x38F7, dest, shift, arg, 0); }
void SHLX(int bits, X64Reg dest, OpArg arg, X64Reg shift) { write_vex(false, bits == 64, 0x66, 0x38F7, dest, shift, arg, 0); }
void SHRX(int bits, X64Reg dest, OpArg arg, X64Reg shift) { write_vex(false, bits == 64, 0xF2, 0x38F7, dest, shift, arg, 0); }
void PEXT(int bits, X64Reg dest, X64Reg reg, OpArg mask) { write_vex(false, bits == 64, 0xF3, 0x38F5, dest, reg, mask, 0); }
void PDEP(int bits, X64Reg dest, X64Reg reg, OpArg mask) { write_vex(false, bits == 64, 0xF2, 0x38F5, dest, reg, mask, 0); }
void ANDN(int bits, X64Reg dest, X64Reg reg, OpArg arg) { write_vex(false, bits == 64, 0, 0x38F2, dest, reg, arg, 0); }

void RORX(int bits, X64Reg dest, OpArg arg, u8 rotate)
{
	write_vex(false, bits == 64, 0xF2, 0x3AF0, dest, INVALID_REG, arg, 1);
	code_write8(rotate);
}

#endif
