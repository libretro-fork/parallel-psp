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

/* Writes x86 instructions to code_ptr (CodeSpace.h). Those of one name with other operands have names of
 * their own: _ST for one that stores the register, _I for one with a constant, _3 for one that has its
 * destination apart. */

#ifndef COMMON_X64EMITTER_H
#define COMMON_X64EMITTER_H

#include "ppsspp_config.h"
#include <stdint.h>
#include <boolean.h>
#include <retro_inline.h>
#include "Common/CodeSpace.h"
#include "Common/CommonTypes.h"

#if PPSSPP_ARCH(64BIT)
#define PTRBITS 64
#else
#define PTRBITS 32
#endif

/* AL, XMM0 etc. are the same numbers */
typedef int X64Reg;
enum
{
	EAX = 0, EBX = 3, ECX = 1, EDX = 2,
	ESI = 6, EDI = 7, EBP = 5, ESP = 4,

	RAX = 0, RBX = 3, RCX = 1, RDX = 2,
	RSI = 6, RDI = 7, RBP = 5, RSP = 4,
	R8  = 8, R9  = 9, R10 = 10, R11 = 11,
	R12 = 12, R13 = 13, R14 = 14, R15 = 15,

	AL = 0, BL = 3, CL = 1, DL = 2,
	AH = 0x104, BH = 0x107, CH = 0x105, DH = 0x106,

	XMM0 = 0, XMM1, XMM2, XMM3, XMM4, XMM5, XMM6, XMM7,
	XMM8, XMM9, XMM10, XMM11, XMM12, XMM13, XMM14, XMM15,

	INVALID_REG = -1
};

typedef int CCFlags;
enum
{
	CC_O   = 0,
	CC_NO  = 1,
	CC_B   = 2, CC_C   = 2, CC_NAE = 2,
	CC_NB  = 3, CC_NC  = 3, CC_AE  = 3,
	CC_Z   = 4, CC_E   = 4,
	CC_NZ  = 5, CC_NE  = 5,
	CC_BE  = 6, CC_NA  = 6,
	CC_NBE = 7, CC_A   = 7,
	CC_S   = 8,
	CC_NS  = 9,
	CC_P   = 10, CC_PE  = 10,
	CC_NP  = 11, CC_PO  = 11,
	CC_L   = 12, CC_NGE = 12,
	CC_NL  = 13, CC_GE  = 13,
	CC_LE  = 14, CC_NG  = 14,
	CC_NLE = 15, CC_G   = 15
};

/* Of CMPSS and CMPPS */
enum
{
	CMP_EQ    = 0,
	CMP_LT    = 1,
	CMP_LE    = 2,
	CMP_UNORD = 3,
	CMP_NEQ   = 4,
	CMP_NLT   = 5,
	CMP_NLE   = 6,
	CMP_ORD   = 7
};

enum
{
	SCALE_NONE     = 0,
	SCALE_1        = 1,
	SCALE_2        = 2,
	SCALE_4        = 4,
	SCALE_8        = 8,
	SCALE_ATREG    = 16,
	SCALE_NOBASE_2 = 34,
	SCALE_NOBASE_4 = 36,
	SCALE_NOBASE_8 = 40,
	SCALE_RIP      = 0xFF,
	SCALE_IMM8     = 0xF0,
	SCALE_IMM16    = 0xF1,
	SCALE_IMM32    = 0xF2,
	SCALE_IMM64    = 0xF3
};

/* An operand: a register, memory or a constant */
typedef struct OpArg
{
	u64 offset; /* or the constant */
	u16 offsetOrBaseReg;
	u16 indexReg;
	u8 scale;
} OpArg;

typedef struct FixupBranch
{
	u8 *ptr;
	int type; /* 0: 8 bits, 1: 32 */
} FixupBranch;

static INLINE OpArg op_arg(u64 offset, int scale, X64Reg base, X64Reg index)
{
	OpArg arg;

	arg.offset          = offset;
	arg.offsetOrBaseReg = (u16)base;
	arg.indexReg        = (u16)index;
	arg.scale           = (u8)scale;
	return arg;
}

static INLINE OpArg R(X64Reg reg) { return op_arg(0, SCALE_NONE, reg, RAX); }
static INLINE OpArg M(const volatile void *ptr) { return op_arg((u64)(uintptr_t)ptr, SCALE_RIP, RAX, RAX); }
static INLINE OpArg MatR(X64Reg reg) { return op_arg(0, SCALE_ATREG, reg, RAX); }
static INLINE OpArg MDisp(X64Reg reg, int offset) { return op_arg((u32)offset, SCALE_ATREG, reg, RAX); }
static INLINE OpArg MComplex(X64Reg base, X64Reg scaled, int scale, int offset) { return op_arg((u64)(s64)offset, scale, base, scaled); }
static INLINE OpArg MRegSum(X64Reg base, X64Reg offset) { return op_arg(0, SCALE_1, base, offset); }
static INLINE OpArg MScaled(X64Reg scaled, int scale, int offset)
{
	if (scale == SCALE_1)
		return op_arg((u64)(s64)offset, SCALE_ATREG, scaled, RAX);
	return op_arg((u64)(s64)offset, scale | 0x20, RAX, scaled);
}

static INLINE OpArg Imm8(int imm) { return op_arg((u8)imm, SCALE_IMM8, RAX, RAX); }
static INLINE OpArg Imm16(int imm) { return op_arg((u16)imm, SCALE_IMM16, RAX, RAX); }
static INLINE OpArg Imm32(u32 imm) { return op_arg(imm, SCALE_IMM32, RAX, RAX); }
static INLINE OpArg Imm64(u64 imm) { return op_arg(imm, SCALE_IMM64, RAX, RAX); }
static INLINE OpArg ImmPtr(const volatile void *ptr) { return op_arg((u64)(uintptr_t)ptr, PTRBITS == 64 ? SCALE_IMM64 : SCALE_IMM32, RAX, RAX); }
/* With 8 bits if they do */
static INLINE OpArg UImmAuto(u32 imm) { return op_arg(imm, imm >= 128 ? SCALE_IMM32 : SCALE_IMM8, RAX, RAX); }

static INLINE bool op_is_imm(OpArg arg) { return arg.scale >= SCALE_IMM8 && arg.scale <= SCALE_IMM64; }
static INLINE bool op_is_reg(OpArg arg) { return arg.scale == SCALE_NONE; }
static INLINE bool op_is_this_reg(OpArg arg, X64Reg reg) { return arg.scale == SCALE_NONE && arg.offsetOrBaseReg == reg; }
static INLINE X64Reg op_reg(OpArg arg) { return arg.scale == SCALE_NONE ? (X64Reg)arg.offsetOrBaseReg : INVALID_REG; }
/* 8, 16, 32 or 64, -1 if it's none */
static INLINE int op_imm_bits(OpArg arg) { return op_is_imm(arg) ? 8 << (arg.scale - SCALE_IMM8) : -1; }
/* Whether an instruction can have both */
static INLINE bool ops_go_together(OpArg a, OpArg b) { return op_is_reg(a) || op_is_reg(b) || op_is_imm(b); }

/* Whether there and what is written now are near enough to each other for M() */
static INLINE bool RipAccessible(const volatile void *ptr)
{
#if PPSSPP_ARCH(X86)
	return true;
#else
	const ptrdiff_t diff = code_ptr - (const volatile u8 *)ptr;

	return diff > -0x7FFFFFE0 && diff < 0x7FFFFFE0;
#endif
}

/* SSE of a register and a register or memory: name, prefix, opcode */
#define X64_SSE_OPS(X) \
	X(MOVD_xmm, 0x66, 0x6e) \
	X(ADDSS, 0xF3, 0x58) \
	X(SUBSS, 0xF3, 0x5c) \
	X(MULSS, 0xF3, 0x59) \
	X(MULSD, 0xF2, 0x59) \
	X(DIVSS, 0xF3, 0x5e) \
	X(MINSS, 0xF3, 0x5d) \
	X(MINSD, 0xF2, 0x5d) \
	X(MAXSS, 0xF3, 0x5f) \
	X(MAXSD, 0xF2, 0x5f) \
	X(SQRTSS, 0xF3, 0x51) \
	X(ADDPS, 0x00, 0x58) \
	X(SUBPS, 0x00, 0x5c) \
	X(ANDPS, 0x00, 0x54) \
	X(ANDNPS, 0x00, 0x55) \
	X(ORPS, 0x00, 0x56) \
	X(XORPS, 0x00, 0x57) \
	X(MULPS, 0x00, 0x59) \
	X(DIVPS, 0x00, 0x5e) \
	X(MINPS, 0x00, 0x5d) \
	X(MAXPS, 0x00, 0x5f) \
	X(UCOMISS, 0x00, 0x2e) \
	X(MOVAPS, 0x00, 0x28) \
	X(MOVUPS, 0x00, 0x10) \
	X(MOVDQA, 0x66, 0x6f) \
	X(MOVDQU, 0xF3, 0x6f) \
	X(MOVSS, 0xF3, 0x10) \
	X(MOVSD, 0xF2, 0x10) \
	X(CVTSS2SD, 0xF3, 0x5a) \
	X(CVTSD2SI, 0xF2, 0x2d) \
	X(CVTSS2SI, 0xF3, 0x2d) \
	X(CVTSI2SS, 0xF3, 0x2a) \
	X(CVTDQ2PS, 0x00, 0x5b) \
	X(CVTTSD2SI, 0xF2, 0x2c) \
	X(CVTTSS2SI, 0xF3, 0x2c) \
	X(CVTTPS2DQ, 0xF3, 0x5b) \
	X(UNPCKLPS, 0x00, 0x14) \
	X(UNPCKHPS, 0x00, 0x15) \
	X(PACKSSDW, 0x66, 0x6b) \
	X(PACKSSWB, 0x66, 0x63) \
	X(PACKUSWB, 0x66, 0x67) \
	X(PUNPCKLBW, 0x66, 0x60) \
	X(PUNPCKLWD, 0x66, 0x61) \
	X(PUNPCKLDQ, 0x66, 0x62) \
	X(PUNPCKLQDQ, 0x66, 0x6c) \
	X(PSRLW, 0x66, 0xd1) \
	X(PSRLD, 0x66, 0xd2) \
	X(PSLLW, 0x66, 0xf1) \
	X(PSLLD, 0x66, 0xf2) \
	X(PSRAW, 0x66, 0xe1) \
	X(PSRAD, 0x66, 0xe2) \
	X(PMULLW, 0x66, 0xd5) \
	X(PMULHUW, 0x66, 0xe4) \
	X(PMULUDQ, 0x66, 0xf4) \
	X(PMULLD, 0x66, 0x3840) \
	X(PSHUFB, 0x66, 0x3800) \
	X(PACKUSDW, 0x66, 0x382b) \
	X(PMINSD, 0x66, 0x3839) \
	X(PMAXSD, 0x66, 0x383d) \
	X(PMOVSXBD, 0x66, 0x3821) \
	X(PMOVSXWD, 0x66, 0x3823) \
	X(PMOVZXBW, 0x66, 0x3830) \
	X(PMOVZXBD, 0x66, 0x3831) \
	X(PMOVZXWD, 0x66, 0x3833) \
	X(PAND, 0x66, 0xdb) \
	X(PANDN, 0x66, 0xdf) \
	X(PXOR, 0x66, 0xef) \
	X(POR, 0x66, 0xeb) \
	X(PADDW, 0x66, 0xfd) \
	X(PADDD, 0x66, 0xfe) \
	X(PADDSW, 0x66, 0xed) \
	X(PADDUSW, 0x66, 0xdd) \
	X(PSUBB, 0x66, 0xf8) \
	X(PSUBW, 0x66, 0xf9) \
	X(PSUBD, 0x66, 0xfa) \
	X(PSUBUSB, 0x66, 0xd8) \
	X(PSUBUSW, 0x66, 0xd9) \
	X(PCMPEQW, 0x66, 0x75) \
	X(PCMPEQD, 0x66, 0x76) \
	X(PCMPGTD, 0x66, 0x66) \
	X(PMADDWD, 0x66, 0xf5) \
	X(PMADDUBSW, 0x66, 0x3804) \
	X(PMAXUB, 0x66, 0xde) \
	X(PMINUB, 0x66, 0xda)

/* The register to a register or memory */
#define X64_SSE_STORE_OPS(X) \
	X(MOVD_xmm_ST, 0x66, 0x7e) \
	X(MOVAPS_ST, 0x00, 0x29) \
	X(MOVUPS_ST, 0x00, 0x11) \
	X(MOVDQA_ST, 0x66, 0x7f) \
	X(MOVDQU_ST, 0xF3, 0x7f)

/* With a constant after them */
#define X64_SSE_IMM_OPS(X) \
	X(CMPSS, 0xF3, 0xc2) \
	X(CMPPS, 0x00, 0xc2) \
	X(SHUFPS, 0x00, 0xc6) \
	X(DPPS, 0x66, 0x3a40) \
	X(PBLENDW, 0x66, 0x3a0e) \
	X(PINSRW, 0x66, 0xc4) \
	X(PINSRB, 0x66, 0x3a20) \
	X(PINSRD, 0x66, 0x3a22) \
	X(PSHUFD, 0x66, 0x70) \
	X(PSHUFLW, 0xF2, 0x70)

/* By a constant, or by the lowest 64 bits of an operand (in X64_SSE_OPS): name, opcode, what is in the place of a register */
#define X64_SSE_SHIFTS(X) \
	X(PSRLW, 0x71, 2) \
	X(PSRLD, 0x72, 2) \
	X(PSRLDQ, 0x73, 3) \
	X(PSRAW, 0x71, 4) \
	X(PSRAD, 0x72, 4) \
	X(PSLLW, 0x71, 6) \
	X(PSLLD, 0x72, 6) \
	X(PSLLDQ, 0x73, 7)

/* AVX of a destination, a register and a register or memory. bits: 128, or 256 with AVX2 */
#define X64_AVX_OPS(X) \
	X(VPACKSSDW, 0x66, 0x6b) \
	X(VPADDW, 0x66, 0xfd) \
	X(VPCMPGTD, 0x66, 0x66) \
	X(VPMULLW, 0x66, 0xd5) \
	X(VPSUBUSW, 0x66, 0xd9) \
	X(VPSRLVD, 0x66, 0x3845)

/* The same with one number */
#define X64_AVX_SCALAR_OPS(X) \
	X(VADDSD, 0xF2, 0x58) \
	X(VMULSD, 0xF2, 0x59)

/* The integer instructions: name, what is in the place of a register */
#define X64_MULDIV_OPS(X) \
	X(NOT, 2) \
	X(NEG, 3) \
	X(MUL, 4) \
	X(IMUL, 5) \
	X(DIV, 6) \
	X(IDIV, 7)

/* By a constant or CL */
#define X64_SHIFT_OPS(X) \
	X(ROL, 0) \
	X(ROR, 1) \
	X(SHL, 4) \
	X(SHR, 5) \
	X(SAR, 7)

/* The operation of two operands: to memory, from memory (8 bits is one less, each), with a constant of 8, of
 * 32, of 8 for more bits, that of eax with one of 8 and of 32, what is in the place of a register. 0xCC: there is none. */
#define X64_NORMAL_OPS(X) \
	X(ADD,  0x01, 0x03, 0x80, 0x81, 0x83, 0x04, 0x05, 0) \
	X(ADC,  0x11, 0x13, 0x80, 0x81, 0x83, 0x14, 0x15, 2) \
	X(SUB,  0x29, 0x2B, 0x80, 0x81, 0x83, 0x2C, 0x2D, 5) \
	X(SBB,  0x19, 0x1B, 0x80, 0x81, 0x83, 0x1C, 0x1D, 3) \
	X(AND,  0x21, 0x23, 0x80, 0x81, 0x83, 0x24, 0x25, 4) \
	X(OR,   0x09, 0x0B, 0x80, 0x81, 0x83, 0x0C, 0x0D, 1) \
	X(XOR,  0x31, 0x33, 0x80, 0x81, 0x83, 0x34, 0x35, 6) \
	X(MOV,  0x89, 0x8B, 0xC6, 0xC7, 0xCC, 0xCC, 0xCC, 0) \
	X(TEST, 0x85, 0x85, 0xF6, 0xF7, 0xCC, 0xA8, 0xA9, 0) \
	X(CMP,  0x39, 0x3B, 0x80, 0x81, 0x83, 0x3C, 0x3D, 7) \
	X(XCHG, 0x87, 0x87, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 7)

typedef void (*x64_normal_t)(int bits, OpArg a1, OpArg a2);
typedef void (*x64_shift_t)(int bits, OpArg dest, OpArg shift);
typedef void (*x64_extend_t)(int dbits, int sbits, X64Reg dest, OpArg src);
typedef void (*x64_sse_t)(X64Reg reg, OpArg arg);

#ifdef __cplusplus
extern "C" {
#endif

#ifdef CALL
#undef CALL
#endif

#define X(name, prefix, op) void name(X64Reg reg, OpArg arg);
X64_SSE_OPS(X)
#undef X
#define X(name, prefix, op) void name(OpArg arg, X64Reg reg);
X64_SSE_STORE_OPS(X)
#undef X
#define X(name, prefix, op) void name(X64Reg reg, OpArg arg, u8 imm);
X64_SSE_IMM_OPS(X)
#undef X
#define X(name, op, ext) \
	void name##_I(X64Reg reg, int shift); \
	void name##_3(X64Reg dest, X64Reg reg, int shift);
X64_SSE_SHIFTS(X)
#undef X
#define X(name, prefix, op) void name(int bits, X64Reg dest, X64Reg reg, OpArg arg);
X64_AVX_OPS(X)
#undef X
#define X(name, prefix, op) void name(X64Reg dest, X64Reg reg, OpArg arg);
X64_AVX_SCALAR_OPS(X)
#undef X
#define X(name, ext) void name(int bits, OpArg arg);
X64_MULDIV_OPS(X)
#undef X
#define X(name, ext) void name(int bits, OpArg dest, OpArg shift);
X64_SHIFT_OPS(X)
#undef X
#define X(name, a, b, c, d, e, f, g, h) void name(int bits, OpArg a1, OpArg a2);
X64_NORMAL_OPS(X)
#undef X

void INT3(void);
void NOP(int bytes);
/* Until it is at a multiple, with breakpoints or with what does nothing */
u8 *AlignCode4(void);
u8 *AlignCode16(void);
u8 *AlignCodePage(void);
u8 *NopAlignCode16(void);

void PUSH(X64Reg reg);
void POP(X64Reg reg);
void PUSH_OP(int bits, OpArg arg);
void PUSHF(void);
void POPF(void);

void RET(void);
/* Forward, to where SetJumpTarget() says. far: 32 bits */
FixupBranch J(bool is_far);
FixupBranch J_CC(CCFlags cc, bool is_far);
void SetJumpTarget(FixupBranch branch);
void JMP(const u8 *addr, bool is_far);
void JMPptr(OpArg arg);
/* With 32 bits if 8 don't do */
void J_CC_TO(CCFlags cc, const u8 *addr, bool is_far);
bool CanCALLDirect(const void *func);
void CALL(const void *func);
void CALLptr(OpArg arg);

void SETcc(CCFlags cc, OpArg dest);
void CMOVcc(int bits, X64Reg dest, OpArg src, CCFlags cc);
/* The highest bit that is set */
void BSR(int bits, X64Reg dest, OpArg src);
void IMUL_R(int bits, X64Reg reg, OpArg arg);
/* arg * imm */
void IMUL_I(int bits, X64Reg dest, OpArg arg, s32 imm);
/* eax to edx */
void CDQ(void);
void LEA(int bits, X64Reg dest, OpArg src);
void BSWAP(int bits, X64Reg reg);
void MOVSX(int dbits, int sbits, X64Reg dest, OpArg src);
void MOVZX(int dbits, int sbits, X64Reg dest, OpArg src);
void STMXCSR(OpArg arg);
void LDMXCSR(OpArg arg);

void MOVSS_ST(OpArg arg, X64Reg reg);
void MOVSD_ST(OpArg arg, X64Reg reg);
void MOVQ_xmm(X64Reg reg, OpArg arg);
void MOVQ_xmm_ST(OpArg arg, X64Reg reg);
void MOVHLPS(X64Reg reg1, X64Reg reg2);
/* SSE4.1 */
void INSERTPS(X64Reg reg, OpArg arg, u8 to, u8 from, u8 zero_mask);
void PEXTRW(X64Reg dest, X64Reg reg, u8 lane);
/* SSE4.1 */
void PEXTRW_ST(OpArg dest, X64Reg reg, u8 lane);
void PEXTRD(OpArg dest, X64Reg reg, u8 lane);

/* AVX2 */
void VPBROADCASTD(int bits, X64Reg dest, OpArg arg);
void VPGATHERDD(int bits, X64Reg dest, OpArg arg, X64Reg mask);

/* BMI2 */
void SARX(int bits, X64Reg dest, OpArg arg, X64Reg shift);
void SHLX(int bits, X64Reg dest, OpArg arg, X64Reg shift);
void SHRX(int bits, X64Reg dest, OpArg arg, X64Reg shift);
void RORX(int bits, X64Reg dest, OpArg arg, u8 rotate);
void PEXT(int bits, X64Reg dest, X64Reg reg, OpArg mask);
void PDEP(int bits, X64Reg dest, X64Reg reg, OpArg mask);
/* BMI1: ~reg & arg */
void ANDN(int bits, X64Reg dest, X64Reg reg, OpArg arg);

#ifdef __cplusplus
}
#endif

static INLINE void CMPEQSS(X64Reg reg, OpArg arg) { CMPSS(reg, arg, CMP_EQ); }
static INLINE void CMPLTSS(X64Reg reg, OpArg arg) { CMPSS(reg, arg, CMP_LT); }
static INLINE void CMPLESS(X64Reg reg, OpArg arg) { CMPSS(reg, arg, CMP_LE); }
static INLINE void CMPUNORDSS(X64Reg reg, OpArg arg) { CMPSS(reg, arg, CMP_UNORD); }
static INLINE void CMPNLTSS(X64Reg reg, OpArg arg) { CMPSS(reg, arg, CMP_NLT); }
static INLINE void CMPORDSS(X64Reg reg, OpArg arg) { CMPSS(reg, arg, CMP_ORD); }

#endif
