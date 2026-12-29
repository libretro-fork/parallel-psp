/* Copyright (c) 2013- PPSSPP Project.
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

#include <stddef.h>

#include "Common/CPUDetect.h"
#include "Common/CodeSpace.h"
#include "Common/LogC.h"
#include "Common/Math/SIMDHeaders.h"
#include "Common/x64Emitter.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/GPUState.h"

#define ALIGNED16_CONST(type, name) MEM_ALIGNED16(const type, name)

static code_space_t space;
/* What is compiled */
static const VertexDecoder *dec_;

/* We start out by converting the active matrices into 4x4 which are easier to multiply with
 * using SSE / NEON and store them here. */
static MEM_ALIGNED16(float, bones[16 * 8]);
static ALIGNED16_CONST(float, by128[4]) = {
	1.0f / 128.0f, 1.0f / 128.0f, 1.0f / 128.0f, 1.0f / 128.0f
};
static ALIGNED16_CONST(float, by32768[4]) = {
	1.0f / 32768.0f, 1.0f / 32768.0f, 1.0f / 32768.0f, 1.0f / 32768.0f,
};
static ALIGNED16_CONST(float, by128_11[4]) = {
	1.0f / 128.0f, 1.0f / 128.0f, 1.0f, 1.0f,
};
static ALIGNED16_CONST(float, by32768_11[4]) = {
	1.0f / 32768.0f, 1.0f / 32768.0f, 1.0f, 1.0f,
};

static ALIGNED16_CONST(u32, threeMasks[4]) = { 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0 };
static ALIGNED16_CONST(u32, aOne[4]) = { 0, 0, 0, 0x3F800000 };

#if PPSSPP_ARCH(AMD64)
#ifdef _WIN32
#define tempReg1 RAX
#define tempReg2 R9
#define tempReg3 R10
#define srcReg RCX
#define dstReg RDX
#define counterReg R8
#define uvScalePtrReg R9 /* only used during init */
#define alphaReg R11
#else
#define tempReg1 RAX
#define tempReg2 R9
#define tempReg3 R10
#define srcReg RDI
#define dstReg RSI
#define counterReg RDX
#define uvScalePtrReg RCX /* only used during init */
#define alphaReg R11
#endif
/* This will align the stack properly to 16 bytes (the call of this function pushed RIP, which is 8 bytes). */
#define STACK_FIXED_ALLOC (96 + 8)
#else
#define tempReg1 EAX
#define tempReg2 EBX
#define tempReg3 EDX
#define srcReg ESI
#define dstReg EDI
#define counterReg ECX
#define uvScalePtrReg EDX /* only used during init */
#define STACK_FIXED_ALLOC 64
#endif

/* XMM0-XMM5 are volatile on Windows X64
 * XMM0-XMM7 are arguments (and thus volatile) on System V ABI (other x64 platforms) */
#define fpScaleOffsetReg XMM0

#define fpScratchReg XMM1
#define fpScratchReg2 XMM2
#define fpScratchReg3 XMM3
#define fpScratchReg4 XMM4

/* We're gonna keep the current skinning matrix in 4 XMM regs. Fortunately we easily
 * have space for that now. */

/* This could be a bit shorter with AVX 3-operand instructions and FMA. */
static void Jit_WriteMatrixMul(int outOff, bool pos)
{
	MOVAPS(XMM1, R(XMM3));
	MOVAPS(XMM2, R(XMM3));
	SHUFPS(XMM1, R(XMM1), _MM_SHUFFLE(0, 0, 0, 0));
	SHUFPS(XMM2, R(XMM2), _MM_SHUFFLE(1, 1, 1, 1));
	SHUFPS(XMM3, R(XMM3), _MM_SHUFFLE(2, 2, 2, 2));
	MULPS(XMM1, R(XMM4));
	MULPS(XMM2, R(XMM5));
	MULPS(XMM3, R(XMM6));
	ADDPS(XMM1, R(XMM2));
	ADDPS(XMM1, R(XMM3));
	if (pos)
		ADDPS(XMM1, R(XMM7));
	MOVUPS_ST(MDisp(dstReg, outOff), XMM1);
}

static void Jit_WriteMorphColor(int outOff, bool checkAlpha)
{
	/* Pack back into a u32, with saturation. Truncate like the other color paths. */
	CVTTPS2DQ(fpScratchReg, R(fpScratchReg));
	PACKSSDW(fpScratchReg, R(fpScratchReg));
	PACKUSWB(fpScratchReg, R(fpScratchReg));
	MOVD_xmm_ST(R(tempReg1), fpScratchReg);

	/* TODO: May be a faster way to do this without the MOVD. */
	if (checkAlpha)
	{
		FixupBranch skip;

		CMP(32, R(tempReg1), Imm32(0xFF000000));
		skip = J_CC(CC_AE, false);
#if PPSSPP_ARCH(AMD64)
		XOR(32, R(alphaReg), R(alphaReg));
#else
		if (RipAccessible(&gstate_c.vertexFullAlpha))
			MOV(8, M(&gstate_c.vertexFullAlpha), Imm8(0)); /* rip accessible */
		else
		{
			MOV(PTRBITS, R(tempReg2), ImmPtr(&gstate_c.vertexFullAlpha));
			MOV(8, MatR(tempReg2), Imm8(0));
		}
#endif
		SetJumpTarget(skip);
	}
	else
	{
		/* Force alpha to full if we're not checking it. */
		OR(32, R(tempReg1), Imm32(0xFF000000));
	}

	MOV(32, MDisp(dstReg, outOff), R(tempReg1));
}

static void Jit_AnyS8ToFloat(int srcoff)
{
	MOVD_xmm(XMM1, MDisp(srcReg, srcoff));
	if (cpu_info.bSSE4_1)
		PMOVSXBD(XMM1, R(XMM1));
	else
	{
		PUNPCKLBW(XMM1, R(XMM1));
		PUNPCKLWD(XMM1, R(XMM1));
		PSRAD_I(XMM1, 24);
	}
	CVTDQ2PS(XMM3, R(XMM1));
	if (RipAccessible(&by128))
		MULPS(XMM3, M(&by128)); /* rip accessible */
	else
	{
		MOV(PTRBITS, R(tempReg1), ImmPtr(&by128));
		MULPS(XMM3, MatR(tempReg1));
	}
}

static void Jit_AnyS16ToFloat(int srcoff)
{
	MOVQ_xmm(XMM1, MDisp(srcReg, srcoff));
	if (cpu_info.bSSE4_1)
		PMOVSXWD(XMM1, R(XMM1));
	else
	{
		PUNPCKLWD(XMM1, R(XMM1));
		PSRAD_I(XMM1, 16);
	}
	CVTDQ2PS(XMM3, R(XMM1));
	if (RipAccessible(&by32768))
		MULPS(XMM3, M(&by32768)); /* rip accessible */
	else
	{
		MOV(PTRBITS, R(tempReg1), ImmPtr(&by32768));
		MULPS(XMM3, MatR(tempReg1));
	}
}

static void Jit_AnyU8ToFloat(int srcoff, u32 bits)
{
	if (!cpu_info.bSSE4_1)
		PXOR(XMM3, R(XMM3));
	if (bits == 32)
		MOVD_xmm(XMM1, MDisp(srcReg, srcoff));
	else if (bits == 24)
	{
		MOV(32, R(tempReg1), MDisp(srcReg, srcoff));
		AND(32, R(tempReg1), Imm32(0x00FFFFFF));
		MOVD_xmm(XMM1, R(tempReg1));
	}
	else
	{
		MOVZX(32, bits, tempReg1, MDisp(srcReg, srcoff));
		MOVD_xmm(XMM1, R(tempReg1));
	}
	if (cpu_info.bSSE4_1)
		PMOVZXBD(XMM1, R(XMM1));
	else
	{
		PUNPCKLBW(XMM1, R(XMM3));
		PUNPCKLWD(XMM1, R(XMM3));
	}
	CVTDQ2PS(XMM3, R(XMM1));
	if (RipAccessible(&by128))
		MULPS(XMM3, M(&by128)); /* rip accessible */
	else
	{
		MOV(PTRBITS, R(tempReg1), ImmPtr(&by128));
		MULPS(XMM3, MatR(tempReg1));
	}
}

static void Jit_AnyU16ToFloat(int srcoff, u32 bits)
{
	if (!cpu_info.bSSE4_1)
		PXOR(XMM3, R(XMM3));
	if (bits == 64)
		MOVQ_xmm(XMM1, MDisp(srcReg, srcoff));
	else if (bits == 48)
	{
		MOVD_xmm(XMM1, MDisp(srcReg, srcoff));
		PINSRW(XMM1, MDisp(srcReg, srcoff + 4), 2);
	}
	else if (bits == 32)
		MOVD_xmm(XMM1, MDisp(srcReg, srcoff));
	else if (bits == 16)
	{
		MOVZX(32, bits, tempReg1, MDisp(srcReg, srcoff));
		MOVD_xmm(XMM1, R(tempReg1));
	}
	if (cpu_info.bSSE4_1)
		PMOVZXWD(XMM1, R(XMM1));
	else
		PUNPCKLWD(XMM1, R(XMM3));
	CVTDQ2PS(XMM3, R(XMM1));
	if (RipAccessible(&by32768))
		MULPS(XMM3, M(&by32768)); /* rip accessible */
	else
	{
		MOV(PTRBITS, R(tempReg1), ImmPtr(&by32768));
		MULPS(XMM3, MatR(tempReg1));
	}
}

static void Jit_AnyS8Morph(int srcoff, int dstoff)
{
	bool first;
	int n;

	if (RipAccessible(&by128))
		MOVAPS(XMM5, M(&by128)); /* rip accessible */
	else
	{
		MOV(PTRBITS, R(tempReg1), ImmPtr(&by128));
		MOVAPS(XMM5, MatR(tempReg1));
	}
	MOV(PTRBITS, R(tempReg1), ImmPtr(&gstate_c.morphWeights[0]));

	/* Sum into fpScratchReg. */
	first = true;
	for (n = 0; n < dec_->morphcount; ++n)
	{
		const X64Reg reg = first ? fpScratchReg : fpScratchReg2;

		/* Okay, first convert to floats. */
		MOVD_xmm(reg, MDisp(srcReg, dec_->onesize_ * n + srcoff));
		if (cpu_info.bSSE4_1)
			PMOVSXBD(reg, R(reg));
		else
		{
			PUNPCKLBW(reg, R(reg));
			PUNPCKLWD(reg, R(reg));
			PSRAD_I(reg, 24);
		}
		CVTDQ2PS(reg, R(reg));

		/* Now, It's time to multiply by the weight and 1.0f/128.0f. */
		MOVSS(fpScratchReg3, MDisp(tempReg1, sizeof(float) * n));
		MULSS(fpScratchReg3, R(XMM5));
		SHUFPS(fpScratchReg3, R(fpScratchReg3), _MM_SHUFFLE(0, 0, 0, 0));

		MULPS(reg, R(fpScratchReg3));
		if (!first)
			ADDPS(fpScratchReg, R(fpScratchReg2));
		else
			first = false;
	}

	/* The steps sum onto +0, which turns a sum of -0s into +0. Adding +0 at the end does the same. */
	XORPS(fpScratchReg2, R(fpScratchReg2));
	ADDPS(fpScratchReg, R(fpScratchReg2));
	MOVUPS_ST(MDisp(dstReg, dstoff), fpScratchReg);
}

static void Jit_AnyS16Morph(int srcoff, int dstoff)
{
	bool first;
	int n;

	if (RipAccessible(&by32768))
		MOVAPS(XMM5, M(&by32768)); /* rip accessible */
	else
	{
		MOV(PTRBITS, R(tempReg1), ImmPtr(&by32768));
		MOVAPS(XMM5, MatR(tempReg1));
	}
	MOV(PTRBITS, R(tempReg1), ImmPtr(&gstate_c.morphWeights[0]));

	/* Sum into fpScratchReg. */
	first = true;
	for (n = 0; n < dec_->morphcount; ++n)
	{
		const X64Reg reg = first ? fpScratchReg : fpScratchReg2;

		/* Okay, first convert to floats. */
		MOVQ_xmm(reg, MDisp(srcReg, dec_->onesize_ * n + srcoff));
		if (cpu_info.bSSE4_1)
			PMOVSXWD(reg, R(reg));
		else
		{
			PUNPCKLWD(reg, R(reg));
			PSRAD_I(reg, 16);
		}
		CVTDQ2PS(reg, R(reg));

		/* Now, It's time to multiply by the weight and 1.0f/32768.0f. */
		MOVSS(fpScratchReg3, MDisp(tempReg1, sizeof(float) * n));
		MULSS(fpScratchReg3, R(XMM5));
		SHUFPS(fpScratchReg3, R(fpScratchReg3), _MM_SHUFFLE(0, 0, 0, 0));

		MULPS(reg, R(fpScratchReg3));
		if (!first)
			ADDPS(fpScratchReg, R(fpScratchReg2));
		else
			first = false;
	}

	/* The steps sum onto +0, which turns a sum of -0s into +0. Adding +0 at the end does the same. */
	XORPS(fpScratchReg2, R(fpScratchReg2));
	ADDPS(fpScratchReg, R(fpScratchReg2));
	MOVUPS_ST(MDisp(dstReg, dstoff), fpScratchReg);
}

static void Jit_AnyFloatMorph(int srcoff, int dstoff)
{
	bool first;
	int n;

	MOV(PTRBITS, R(tempReg1), ImmPtr(&gstate_c.morphWeights[0]));

	/* Sum into fpScratchReg. */
	first = true;
	for (n = 0; n < dec_->morphcount; ++n)
	{
		const X64Reg reg = first ? fpScratchReg : fpScratchReg2;

		MOVUPS(reg, MDisp(srcReg, dec_->onesize_ * n + srcoff));
		MOVSS(fpScratchReg3, MDisp(tempReg1, sizeof(float) * n));
		SHUFPS(fpScratchReg3, R(fpScratchReg3), _MM_SHUFFLE(0, 0, 0, 0));
		MULPS(reg, R(fpScratchReg3));
		if (!first)
			ADDPS(fpScratchReg, R(fpScratchReg2));
		else
			first = false;
	}

	/* The steps sum onto +0, which turns a sum of -0s into +0. Adding +0 at the end does the same. */
	XORPS(fpScratchReg2, R(fpScratchReg2));
	ADDPS(fpScratchReg, R(fpScratchReg2));
	MOVUPS_ST(MDisp(dstReg, dstoff), fpScratchReg);
}

#if PPSSPP_ARCH(AMD64)
/* Lanes 0 to 3 are in XMM8, 4 to 7 in XMM9. INVALID_REG means ruin the existing src (it's not needed any more.) */
static void weight_to_all_lanes(X64Reg dst, int lane)
{
	const X64Reg src = lane < 4 ? XMM8 : XMM9;

	if (dst == INVALID_REG)
		dst = src;
	else if (dst != src)
		MOVAPS(dst, R(src));
	SHUFPS(dst, R(dst), _MM_SHUFFLE(lane % 4, lane % 4, lane % 4, lane % 4));
}
#endif

static void update_side(X64Reg r, CCFlags skipCC, int offset)
{
	FixupBranch skip;

	CMP(16, R(r), MDisp(tempReg3, offset));
	skip = J_CC(skipCC, false);
	MOV(16, MDisp(tempReg3, offset), R(r));
	SetJumpTarget(skip);
}

static void Jit_WeightsU8Skin(void)
{
	int j;

	MOV(PTRBITS, R(tempReg2), ImmPtr(&bones));

#if PPSSPP_ARCH(AMD64)
	if (dec_->nweights > 4)
	{
		/* This reads 8 bytes, we split the top 4 so we can expand each set of 4. */
		MOVQ_xmm(XMM8, MDisp(srcReg, dec_->weightoff));
		PSHUFD(XMM9, R(XMM8), _MM_SHUFFLE(1, 1, 1, 1));
	}
	else
		MOVD_xmm(XMM8, MDisp(srcReg, dec_->weightoff));
	if (cpu_info.bSSE4_1)
		PMOVZXBD(XMM8, R(XMM8));
	else
	{
		PXOR(fpScratchReg, R(fpScratchReg));
		PUNPCKLBW(XMM8, R(fpScratchReg));
		PUNPCKLWD(XMM8, R(fpScratchReg));
	}
	if (dec_->nweights > 4)
	{
		if (cpu_info.bSSE4_1)
			PMOVZXBD(XMM9, R(XMM9));
		else
		{
			PUNPCKLBW(XMM9, R(fpScratchReg));
			PUNPCKLWD(XMM9, R(fpScratchReg));
		}
	}
	CVTDQ2PS(XMM8, R(XMM8));
	if (dec_->nweights > 4)
		CVTDQ2PS(XMM9, R(XMM9));

	if (RipAccessible(&by128))
	{
		MULPS(XMM8, M(&by128)); /* rip accessible */
		if (dec_->nweights > 4)
			MULPS(XMM9, M(&by128)); /* rip accessible */
	}
	else
	{
		MOV(PTRBITS, R(tempReg1), ImmPtr(&by128));
		MULPS(XMM8, MatR(tempReg1));
		if (dec_->nweights > 4)
			MULPS(XMM9, MatR(tempReg1));
	}

#endif

	for (j = 0; j < dec_->nweights; j++)
	{
		X64Reg weight = XMM1;

#if PPSSPP_ARCH(AMD64)
		X64Reg weightSrc = j < 4 ? XMM8 : XMM9;
		if (j == 3 || j == dec_->nweights - 1)
		{
			/* In the previous iteration, we already spread this value to all lanes. */
			weight = weightSrc;
			if (j == 0)
			{
				/* If there's only the one weight, no one shuffled it for us yet. */
				weight_to_all_lanes(weight, j);
			}
			/* If we're on #3, prepare #4 if it's the last (and only for that reg, in fact.) */
			if (j == dec_->nweights - 2)
				weight_to_all_lanes(INVALID_REG, j + 1);
		}
		else
		{
			weight_to_all_lanes(weight, j);
			/* To improve latency, we shuffle in the last weight of the reg.
			 * If we're on slot #2, slot #3 will be the last.  Otherwise, nweights - 1 is last. */
			if ((j == 2 && dec_->nweights > 3) || (j == dec_->nweights - 2))
			{
				/* Prepare the last one now for better latency. */
				weight_to_all_lanes(INVALID_REG, j + 1);
			}
		}
#else
		MOVZX(32, 8, tempReg1, MDisp(srcReg, dec_->weightoff + j));
		CVTSI2SS(weight, R(tempReg1));
		MULSS(weight, M(&by128)); /* rip accessible (x86) */
		SHUFPS(weight, R(weight), _MM_SHUFFLE(0, 0, 0, 0));
#endif
		if (j == 0)
		{
			MOVAPS(XMM4, MDisp(tempReg2, 0));
			MOVAPS(XMM5, MDisp(tempReg2, 16));
			MOVAPS(XMM6, MDisp(tempReg2, 32));
			MOVAPS(XMM7, MDisp(tempReg2, 48));
			MULPS(XMM4, R(weight));
			MULPS(XMM5, R(weight));
			MULPS(XMM6, R(weight));
			MULPS(XMM7, R(weight));
		}
		else
		{
			MOVAPS(XMM2, MDisp(tempReg2, 0));
			MOVAPS(XMM3, MDisp(tempReg2, 16));
			MULPS(XMM2, R(weight));
			MULPS(XMM3, R(weight));
			ADDPS(XMM4, R(XMM2));
			ADDPS(XMM5, R(XMM3));
			MOVAPS(XMM2, MDisp(tempReg2, 32));
			MOVAPS(XMM3, MDisp(tempReg2, 48));
			MULPS(XMM2, R(weight));
			MULPS(XMM3, R(weight));
			ADDPS(XMM6, R(XMM2));
			ADDPS(XMM7, R(XMM3));
		}
		ADD(PTRBITS, R(tempReg2), Imm8(4 * 16));
	}
}

static void Jit_WeightsU16Skin(void)
{
	int j;

	MOV(PTRBITS, R(tempReg2), ImmPtr(&bones));

#if PPSSPP_ARCH(AMD64)
	if (dec_->nweights > 6)
	{
		/* Since this is probably not aligned, two MOVQs are better than one MOVDQU. */
		MOVQ_xmm(XMM8, MDisp(srcReg, dec_->weightoff));
		MOVQ_xmm(XMM9, MDisp(srcReg, dec_->weightoff + 8));
	}
	else if (dec_->nweights > 4)
	{
		/* Since this is probably not aligned, two MOVQs are better than one MOVDQU. */
		MOVQ_xmm(XMM8, MDisp(srcReg, dec_->weightoff));
		MOVD_xmm(XMM9, MDisp(srcReg, dec_->weightoff + 8));
	}
	else if (dec_->nweights > 2)
		MOVQ_xmm(XMM8, MDisp(srcReg, dec_->weightoff));
	else
		MOVD_xmm(XMM8, MDisp(srcReg, dec_->weightoff));
	if (cpu_info.bSSE4_1)
		PMOVZXWD(XMM8, R(XMM8));
	else
	{
		PXOR(fpScratchReg, R(fpScratchReg));
		PUNPCKLWD(XMM8, R(fpScratchReg));
	}
	if (dec_->nweights > 4)
	{
		if (cpu_info.bSSE4_1)
			PMOVZXWD(XMM9, R(XMM9));
		else
			PUNPCKLWD(XMM9, R(fpScratchReg));
	}
	CVTDQ2PS(XMM8, R(XMM8));
	if (dec_->nweights > 4)
		CVTDQ2PS(XMM9, R(XMM9));

	if (RipAccessible(&by32768))
	{
		MULPS(XMM8, M(&by32768)); /* rip accessible */
		if (dec_->nweights > 4)
			MULPS(XMM9, M(&by32768)); /* rip accessible */
	}
	else
	{
		MOV(PTRBITS, R(tempReg1), ImmPtr(&by32768));
		MULPS(XMM8, MatR(tempReg1));
		if (dec_->nweights > 4)
			MULPS(XMM9, MatR(tempReg1));
	}

#endif

	for (j = 0; j < dec_->nweights; j++)
	{
		X64Reg weight = XMM1;

#if PPSSPP_ARCH(AMD64)
		X64Reg weightSrc = j < 4 ? XMM8 : XMM9;
		if (j == 3 || j == dec_->nweights - 1)
		{
			/* In the previous iteration, we already spread this value to all lanes. */
			weight = weightSrc;
			if (j == 0)
			{
				/* If there's only the one weight, no one shuffled it for us yet. */
				weight_to_all_lanes(weight, j);
			}
			/* If we're on #3, prepare #4 if it's the last (and only for that reg, in fact.) */
			if (j == dec_->nweights - 2)
				weight_to_all_lanes(INVALID_REG, j + 1);
		}
		else
		{
			weight_to_all_lanes(weight, j);
			/* To improve latency, we shuffle in the last weight of the reg.
			 * If we're on slot #2, slot #3 will be the last.  Otherwise, nweights - 1 is last. */
			if ((j == 2 && dec_->nweights > 3) || (j == dec_->nweights - 2))
			{
				/* Prepare the last one now for better latency. */
				weight_to_all_lanes(INVALID_REG, j + 1);
			}
		}
#else
		MOVZX(32, 16, tempReg1, MDisp(srcReg, dec_->weightoff + j * 2));
		CVTSI2SS(weight, R(tempReg1));
		MULSS(weight, M(&by32768)); /* rip accessible (x86) */
		SHUFPS(weight, R(weight), _MM_SHUFFLE(0, 0, 0, 0));
#endif
		if (j == 0)
		{
			MOVAPS(XMM4, MDisp(tempReg2, 0));
			MOVAPS(XMM5, MDisp(tempReg2, 16));
			MOVAPS(XMM6, MDisp(tempReg2, 32));
			MOVAPS(XMM7, MDisp(tempReg2, 48));
			MULPS(XMM4, R(weight));
			MULPS(XMM5, R(weight));
			MULPS(XMM6, R(weight));
			MULPS(XMM7, R(weight));
		}
		else
		{
			MOVAPS(XMM2, MDisp(tempReg2, 0));
			MOVAPS(XMM3, MDisp(tempReg2, 16));
			MULPS(XMM2, R(weight));
			MULPS(XMM3, R(weight));
			ADDPS(XMM4, R(XMM2));
			ADDPS(XMM5, R(XMM3));
			MOVAPS(XMM2, MDisp(tempReg2, 32));
			MOVAPS(XMM3, MDisp(tempReg2, 48));
			MULPS(XMM2, R(weight));
			MULPS(XMM3, R(weight));
			ADDPS(XMM6, R(XMM2));
			ADDPS(XMM7, R(XMM3));
		}
		ADD(PTRBITS, R(tempReg2), Imm8(4 * 16));
	}
}

static void Jit_WeightsFloatSkin(void)
{
	int j;

	MOV(PTRBITS, R(tempReg2), ImmPtr(&bones));
	for (j = 0; j < dec_->nweights; j++)
	{
		MOVSS(XMM1, MDisp(srcReg, dec_->weightoff + j * 4));
		SHUFPS(XMM1, R(XMM1), _MM_SHUFFLE(0, 0, 0, 0));
		if (j == 0)
		{
			MOVAPS(XMM4, MDisp(tempReg2, 0));
			MOVAPS(XMM5, MDisp(tempReg2, 16));
			MOVAPS(XMM6, MDisp(tempReg2, 32));
			MOVAPS(XMM7, MDisp(tempReg2, 48));
			MULPS(XMM4, R(XMM1));
			MULPS(XMM5, R(XMM1));
			MULPS(XMM6, R(XMM1));
			MULPS(XMM7, R(XMM1));
		}
		else
		{
			MOVAPS(XMM2, MDisp(tempReg2, 0));
			MOVAPS(XMM3, MDisp(tempReg2, 16));
			MULPS(XMM2, R(XMM1));
			MULPS(XMM3, R(XMM1));
			ADDPS(XMM4, R(XMM2));
			ADDPS(XMM5, R(XMM3));
			MOVAPS(XMM2, MDisp(tempReg2, 32));
			MOVAPS(XMM3, MDisp(tempReg2, 48));
			MULPS(XMM2, R(XMM1));
			MULPS(XMM3, R(XMM1));
			ADDPS(XMM6, R(XMM2));
			ADDPS(XMM7, R(XMM3));
		}
		ADD(PTRBITS, R(tempReg2), Imm8(4 * 16));
	}
}

static void Jit_TcU8ToFloat(void)
{
	Jit_AnyU8ToFloat(dec_->tcoff, 16);
	MOVQ_xmm_ST(MDisp(dstReg, dec_->decFmt.uvoff), XMM3);
}

static void Jit_TcU16ToFloat(void)
{
	Jit_AnyU16ToFloat(dec_->tcoff, 32);
	MOVQ_xmm_ST(MDisp(dstReg, dec_->decFmt.uvoff), XMM3);
}

static void Jit_TcFloat(void)
{
#if PPSSPP_ARCH(AMD64)
	MOV(64, R(tempReg1), MDisp(srcReg, dec_->tcoff));
	MOV(64, MDisp(dstReg, dec_->decFmt.uvoff), R(tempReg1));
#else
	MOV(32, R(tempReg1), MDisp(srcReg, dec_->tcoff));
	MOV(32, R(tempReg2), MDisp(srcReg, dec_->tcoff + 4));
	MOV(32, MDisp(dstReg, dec_->decFmt.uvoff), R(tempReg1));
	MOV(32, MDisp(dstReg, dec_->decFmt.uvoff + 4), R(tempReg2));
#endif
}

static void Jit_TcU8Prescale(void)
{
	/* TODO: The first five instructions could be done in 1 or 2 in SSE4 */
	MOVZX(32, 8, tempReg1, MDisp(srcReg, dec_->tcoff));
	MOVZX(32, 8, tempReg2, MDisp(srcReg, dec_->tcoff + 1));
	CVTSI2SS(fpScratchReg, R(tempReg1));
	CVTSI2SS(fpScratchReg2, R(tempReg2));
	UNPCKLPS(fpScratchReg, R(fpScratchReg2));
	/* TODO: These are a lot of nasty consecutive dependencies. Can probably be made faster
	 * if we can spare another register to avoid the shuffle, like on ARM. */
	MULPS(fpScratchReg, R(fpScaleOffsetReg));
	SHUFPS(fpScaleOffsetReg, R(fpScaleOffsetReg), _MM_SHUFFLE(1, 0, 3, 2));
	ADDPS(fpScratchReg, R(fpScaleOffsetReg));
	SHUFPS(fpScaleOffsetReg, R(fpScaleOffsetReg), _MM_SHUFFLE(1, 0, 3, 2));
	MOVQ_xmm_ST(MDisp(dstReg, dec_->decFmt.uvoff), fpScratchReg);
}

static void Jit_TcU16Prescale(void)
{
	PXOR(fpScratchReg2, R(fpScratchReg2));
	MOVD_xmm(fpScratchReg, MDisp(srcReg, dec_->tcoff));
	PUNPCKLWD(fpScratchReg, R(fpScratchReg2));
	CVTDQ2PS(fpScratchReg, R(fpScratchReg));
	MULPS(fpScratchReg, R(fpScaleOffsetReg));
	SHUFPS(fpScaleOffsetReg, R(fpScaleOffsetReg), _MM_SHUFFLE(1, 0, 3, 2));
	ADDPS(fpScratchReg, R(fpScaleOffsetReg));
	SHUFPS(fpScaleOffsetReg, R(fpScaleOffsetReg), _MM_SHUFFLE(1, 0, 3, 2));
	MOVQ_xmm_ST(MDisp(dstReg, dec_->decFmt.uvoff), fpScratchReg);
}

static void Jit_TcFloatPrescale(void)
{
	MOVQ_xmm(fpScratchReg, MDisp(srcReg, dec_->tcoff));
	MULPS(fpScratchReg, R(fpScaleOffsetReg));
	SHUFPS(fpScaleOffsetReg, R(fpScaleOffsetReg), _MM_SHUFFLE(1, 0, 3, 2));
	ADDPS(fpScratchReg, R(fpScaleOffsetReg));
	SHUFPS(fpScaleOffsetReg, R(fpScaleOffsetReg), _MM_SHUFFLE(1, 0, 3, 2));
	MOVQ_xmm_ST(MDisp(dstReg, dec_->decFmt.uvoff), fpScratchReg);
}

static void Jit_TcAnyMorph(int bits)
{
	bool first;
	int n;

	MOV(PTRBITS, R(tempReg1), ImmPtr(&gstate_c.morphWeights[0]));
	if (!cpu_info.bSSE4_1)
		PXOR(fpScratchReg4, R(fpScratchReg4));

	first = true;
	for (n = 0; n < dec_->morphcount; ++n)
	{
		const X64Reg reg = first ? fpScratchReg : fpScratchReg2;
		const OpArg src = MDisp(srcReg, dec_->onesize_ * n + dec_->tcoff);

		/* Load the actual values and convert to float. */
		if (bits == 32)
		{
			/* Two floats: just load as a MOVQ. */
			MOVQ_xmm(reg, src);
		}
		else
		{
			if (bits == 8)
			{
				MOVZX(32, 16, tempReg2, src);
				MOVD_xmm(reg, R(tempReg2));
			}
			else
				MOVD_xmm(reg, src);
			if (cpu_info.bSSE4_1)
			{
				if (bits == 8)
					PMOVZXBD(reg, R(reg));
				else
					PMOVZXWD(reg, R(reg));
			}
			else
			{
				if (bits == 8)
					PUNPCKLBW(reg, R(fpScratchReg4));
				PUNPCKLWD(reg, R(fpScratchReg4));
			}

			CVTDQ2PS(reg, R(reg));
		}

		/* And now scale by the weight. */
		MOVSS(fpScratchReg3, MDisp(tempReg1, n * sizeof(float)));
		SHUFPS(fpScratchReg3, R(fpScratchReg3), _MM_SHUFFLE(0, 0, 0, 0));
		MULPS(reg, R(fpScratchReg3));

		if (!first)
			ADDPS(fpScratchReg, R(fpScratchReg2));
		else
			first = false;
	}

	/* The steps sum onto +0, which turns a sum of -0s into +0. Adding +0 at the end does the same. */
	XORPS(fpScratchReg2, R(fpScratchReg2));
	ADDPS(fpScratchReg, R(fpScratchReg2));
}

static void Jit_TcU8MorphToFloat(void)
{
	Jit_TcAnyMorph(8);
	/* They were all added (weighted) pre-normalize, we normalize once here. */
	if (RipAccessible(&by128))
		MULPS(fpScratchReg, M(&by128)); /* rip accessible */
	else
	{
		MOV(PTRBITS, R(tempReg1), ImmPtr(&by128));
		MULPS(fpScratchReg, MatR(tempReg1));
	}
	MOVQ_xmm_ST(MDisp(dstReg, dec_->decFmt.uvoff), fpScratchReg);
}

static void Jit_TcU16MorphToFloat(void)
{
	Jit_TcAnyMorph(16);
	/* They were all added (weighted) pre-normalize, we normalize once here. */
	if (RipAccessible(&by32768))
		MULPS(fpScratchReg, M(&by32768)); /* rip accessible */
	else
	{
		MOV(PTRBITS, R(tempReg1), ImmPtr(&by32768));
		MULPS(fpScratchReg, MatR(tempReg1));
	}
	MOVQ_xmm_ST(MDisp(dstReg, dec_->decFmt.uvoff), fpScratchReg);
}

static void Jit_TcFloatMorph(void)
{
	Jit_TcAnyMorph(32);
	MOVQ_xmm_ST(MDisp(dstReg, dec_->decFmt.uvoff), fpScratchReg);
}

static void Jit_TcU8PrescaleMorph(void)
{
	Jit_TcAnyMorph(8);
	/* The scale takes into account the u8 normalization. */
	MULPS(fpScratchReg, R(fpScaleOffsetReg));
	SHUFPS(fpScaleOffsetReg, R(fpScaleOffsetReg), _MM_SHUFFLE(1, 0, 3, 2));
	ADDPS(fpScratchReg, R(fpScaleOffsetReg));
	SHUFPS(fpScaleOffsetReg, R(fpScaleOffsetReg), _MM_SHUFFLE(1, 0, 3, 2));
	MOVQ_xmm_ST(MDisp(dstReg, dec_->decFmt.uvoff), fpScratchReg);
}

static void Jit_TcU16PrescaleMorph(void)
{
	Jit_TcAnyMorph(16);
	/* The scale takes into account the u16 normalization. */
	MULPS(fpScratchReg, R(fpScaleOffsetReg));
	SHUFPS(fpScaleOffsetReg, R(fpScaleOffsetReg), _MM_SHUFFLE(1, 0, 3, 2));
	ADDPS(fpScratchReg, R(fpScaleOffsetReg));
	SHUFPS(fpScaleOffsetReg, R(fpScaleOffsetReg), _MM_SHUFFLE(1, 0, 3, 2));
	MOVQ_xmm_ST(MDisp(dstReg, dec_->decFmt.uvoff), fpScratchReg);
}

static void Jit_TcFloatPrescaleMorph(void)
{
	Jit_TcAnyMorph(32);
	MULPS(fpScratchReg, R(fpScaleOffsetReg));
	SHUFPS(fpScaleOffsetReg, R(fpScaleOffsetReg), _MM_SHUFFLE(1, 0, 3, 2));
	ADDPS(fpScratchReg, R(fpScaleOffsetReg));
	SHUFPS(fpScaleOffsetReg, R(fpScaleOffsetReg), _MM_SHUFFLE(1, 0, 3, 2));
	MOVQ_xmm_ST(MDisp(dstReg, dec_->decFmt.uvoff), fpScratchReg);
}

static void Jit_TcU16ThroughToFloat(void)
{
	PXOR(fpScratchReg2, R(fpScratchReg2));
	MOV(32, R(tempReg1), MDisp(srcReg, dec_->tcoff));
	MOVD_xmm(fpScratchReg, R(tempReg1));
	PUNPCKLWD(fpScratchReg, R(fpScratchReg2));
	CVTDQ2PS(fpScratchReg, R(fpScratchReg));
	MOVQ_xmm_ST(MDisp(dstReg, dec_->decFmt.uvoff), fpScratchReg);

	MOV(32, R(tempReg2), R(tempReg1));
	SHR(32, R(tempReg2), Imm8(16));

	MOV(PTRBITS, R(tempReg3), ImmPtr(&gstate_c.vertBounds));

	/* TODO: Can this actually be fast?  Hmm, floats aren't better.
	 * The bounds are unsigned, so unsigned conditions. */
	update_side(tempReg1, CC_AE, offsetof(KnownVertexBounds, minU));
	update_side(tempReg1, CC_BE, offsetof(KnownVertexBounds, maxU));
	update_side(tempReg2, CC_AE, offsetof(KnownVertexBounds, minV));
	update_side(tempReg2, CC_BE, offsetof(KnownVertexBounds, maxV));
}

static void Jit_TcFloatThrough(void)
{
#if PPSSPP_ARCH(AMD64)
	MOV(64, R(tempReg1), MDisp(srcReg, dec_->tcoff));
	MOV(64, MDisp(dstReg, dec_->decFmt.uvoff), R(tempReg1));
#else
	MOV(32, R(tempReg1), MDisp(srcReg, dec_->tcoff));
	MOV(32, R(tempReg2), MDisp(srcReg, dec_->tcoff + 4));
	MOV(32, MDisp(dstReg, dec_->decFmt.uvoff), R(tempReg1));
	MOV(32, MDisp(dstReg, dec_->decFmt.uvoff + 4), R(tempReg2));
#endif
}

static void Jit_Color8888(void)
{
	FixupBranch skip;

	MOV(32, R(tempReg1), MDisp(srcReg, dec_->coloff));
	MOV(32, MDisp(dstReg, dec_->decFmt.c0off), R(tempReg1));

	CMP(32, R(tempReg1), Imm32(0xFF000000));
	skip = J_CC(CC_AE, false);
#if PPSSPP_ARCH(AMD64)
	/* Would like to use CMOV or SetCC but CMOV doesn't take immediates and SetCC isn't right. So... */
	XOR(32, R(alphaReg), R(alphaReg));
#else
	if (RipAccessible(&gstate_c.vertexFullAlpha))
		MOV(8, M(&gstate_c.vertexFullAlpha), Imm8(0)); /* rip accessible */
	else
	{
		MOV(PTRBITS, R(tempReg1), ImmPtr(&gstate_c.vertexFullAlpha));
		MOV(8, MatR(tempReg1), Imm8(0));
	}
#endif
	SetJumpTarget(skip);
}

static ALIGNED16_CONST(u32, color4444mask[4]) = {
	0xf00ff00f,
	0xf00ff00f,
	0xf00ff00f,
	0xf00ff00f,
};

static void Jit_Color4444(void)
{
	FixupBranch skip;

	/* This over-reads slightly, but we assume pos or another component follows anyway. */
	MOVD_xmm(fpScratchReg, MDisp(srcReg, dec_->coloff));
	/* Spread to RGBA -> R00GB00A. */
	PUNPCKLBW(fpScratchReg, R(fpScratchReg));
	if (RipAccessible(&color4444mask[0]))
		PAND(fpScratchReg, M(&color4444mask[0])); /* rip accessible */
	else
	{
		MOV(PTRBITS, R(tempReg1), ImmPtr(&color4444mask));
		PAND(fpScratchReg, MatR(tempReg1));
	}
	MOVSS(fpScratchReg2, R(fpScratchReg));
	MOVSS(fpScratchReg3, R(fpScratchReg));
	/* Create 0R000B00 and 00G000A0. */
	PSRLW_I(fpScratchReg2, 4);
	PSLLW_I(fpScratchReg3, 4);
	/* Combine for the complete set: RRGGBBAA. */
	POR(fpScratchReg, R(fpScratchReg2));
	POR(fpScratchReg, R(fpScratchReg3));
	MOVD_xmm_ST(R(tempReg1), fpScratchReg);
	MOV(32, MDisp(dstReg, dec_->decFmt.c0off), R(tempReg1));

	CMP(32, R(tempReg1), Imm32(0xFF000000));
	skip = J_CC(CC_AE, false);
#if PPSSPP_ARCH(AMD64)
	XOR(32, R(alphaReg), R(alphaReg));
#else
	if (RipAccessible(&gstate_c.vertexFullAlpha))
		MOV(8, M(&gstate_c.vertexFullAlpha), Imm8(0)); /* rip accessible */
	else
	{
		MOV(PTRBITS, R(tempReg1), ImmPtr(&gstate_c.vertexFullAlpha));
		MOV(8, MatR(tempReg1), Imm8(0));
	}
#endif
	SetJumpTarget(skip);
}

static void Jit_Color565(void)
{
	MOVZX(32, 16, tempReg1, MDisp(srcReg, dec_->coloff));

	MOV(32, R(tempReg2), R(tempReg1));
	AND(32, R(tempReg2), Imm32(0x0000001F));

	/* B (we do R and B at the same time, they're both 5.) */
	MOV(32, R(tempReg3), R(tempReg1));
	AND(32, R(tempReg3), Imm32(0x0000F800));
	SHL(32, R(tempReg3), Imm8(5));
	OR(32, R(tempReg2), R(tempReg3));

	/* Expand 5 -> 8.  At this point we have 00BB00RR. */
	MOV(32, R(tempReg3), R(tempReg2));
	SHL(32, R(tempReg2), Imm8(3));
	SHR(32, R(tempReg3), Imm8(2));
	OR(32, R(tempReg2), R(tempReg3));
	AND(32, R(tempReg2), Imm32(0x00FF00FF));

	/* Now's as good a time to put in A as any. */
	OR(32, R(tempReg2), Imm32(0xFF000000));

	/* Last, we need to align, extract, and expand G.
	 * 3 to align to G, and then 2 to expand to 8. */
	SHL(32, R(tempReg1), Imm8(3 + 2));
	AND(32, R(tempReg1), Imm32(0x0000FC00));
	MOV(32, R(tempReg3), R(tempReg1));
	/* 2 to account for tempReg1 being preshifted, 4 for expansion. */
	SHR(32, R(tempReg3), Imm8(2 + 4));
	OR(32, R(tempReg1), R(tempReg3));
	AND(32, R(tempReg1), Imm32(0x0000FF00));
	OR(32, R(tempReg2), R(tempReg1));

	MOV(32, MDisp(dstReg, dec_->decFmt.c0off), R(tempReg2));
	/* Never has alpha, no need to update fullAlphaArg. */
}

static void Jit_Color5551(void)
{
	MOVZX(32, 16, tempReg1, MDisp(srcReg, dec_->coloff));

	MOV(32, R(tempReg2), R(tempReg1));
	MOV(32, R(tempReg3), R(tempReg1));
	AND(32, R(tempReg2), Imm32(0x0000001F));
	AND(32, R(tempReg3), Imm32(0x000003E0));
	SHL(32, R(tempReg3), Imm8(3));
	OR(32, R(tempReg2), R(tempReg3));

	/* This mask intentionally keeps alpha, but it's all the same bit so we can keep it. */
	AND(32, R(tempReg1), Imm32(0x0000FC00));
	SHL(32, R(tempReg1), Imm8(6));
	/* At this point, 0x003F1F1F are potentially set in tempReg2. */
	OR(32, R(tempReg2), R(tempReg1));

	/* Expand 5 -> 8.  After this is just expanding A. */
	MOV(32, R(tempReg3), R(tempReg2));
	SHL(32, R(tempReg2), Imm8(3));
	SHR(32, R(tempReg3), Imm8(2));
	/* Chop off the bits that were shifted out (and also alpha.) */
	AND(32, R(tempReg3), Imm32(0x00070707));
	OR(32, R(tempReg2), R(tempReg3));

	/* For A, use sign extend to repeat the bit.  B is still here, but it's the same bits. */
	SHL(32, R(tempReg1), Imm8(10));
	SAR(32, R(tempReg1), Imm8(7));
	OR(32, R(tempReg2), R(tempReg1));

	MOV(32, MDisp(dstReg, dec_->decFmt.c0off), R(tempReg2));

	/* Let's AND to avoid a branch, tempReg1 has alpha only in the top 8 bits, and they're all equal. */
	SHR(32, R(tempReg1), Imm8(24));
#if PPSSPP_ARCH(AMD64)
	AND(8, R(alphaReg), R(tempReg1));
#else
	if (RipAccessible(&gstate_c.vertexFullAlpha))
		AND(8, M(&gstate_c.vertexFullAlpha), R(tempReg1)); /* rip accessible */
	else
	{
		MOV(PTRBITS, R(tempReg3), ImmPtr(&gstate_c.vertexFullAlpha));
		AND(8, MatR(tempReg3), R(tempReg1));
	}
#endif
}

static void Jit_Color8888Morph(void)
{
	bool first;
	int n;

	MOV(PTRBITS, R(tempReg1), ImmPtr(&gstate_c.morphWeights[0]));
	if (!cpu_info.bSSE4_1)
		PXOR(fpScratchReg4, R(fpScratchReg4));

	first = true;
	for (n = 0; n < dec_->morphcount; ++n)
	{
		const X64Reg reg = first ? fpScratchReg : fpScratchReg2;

		MOVD_xmm(reg, MDisp(srcReg, dec_->onesize_ * n + dec_->coloff));
		if (cpu_info.bSSE4_1)
			PMOVZXBD(reg, R(reg));
		else
		{
			PUNPCKLBW(reg, R(fpScratchReg4));
			PUNPCKLWD(reg, R(fpScratchReg4));
		}

		CVTDQ2PS(reg, R(reg));

		/* And now the weight. */
		MOVSS(fpScratchReg3, MDisp(tempReg1, n * sizeof(float)));
		SHUFPS(fpScratchReg3, R(fpScratchReg3), _MM_SHUFFLE(0, 0, 0, 0));
		MULPS(reg, R(fpScratchReg3));

		if (!first)
			ADDPS(fpScratchReg, R(fpScratchReg2));
		else
			first = false;
	}

	Jit_WriteMorphColor(dec_->decFmt.c0off, true);
}

static ALIGNED16_CONST(float, byColor4444[4]) = {
	255.0f / 15.0f,
	255.0f / 15.0f,
	255.0f / 15.0f,
	255.0f / 15.0f,
};

static void Jit_Color4444Morph(void)
{
	bool first;
	int n;

	MOV(PTRBITS, R(tempReg1), ImmPtr(&gstate_c.morphWeights[0]));
	if (!cpu_info.bSSE4_1)
		PXOR(fpScratchReg4, R(fpScratchReg4));
	MOV(PTRBITS, R(tempReg2), ImmPtr(color4444mask));
	MOVDQA(XMM5, MatR(tempReg2));
	MOV(PTRBITS, R(tempReg2), ImmPtr(byColor4444));
	MOVAPS(XMM6, MatR(tempReg2));

	first = true;
	for (n = 0; n < dec_->morphcount; ++n)
	{
		const X64Reg reg = first ? fpScratchReg : fpScratchReg2;

		MOVD_xmm(reg, MDisp(srcReg, dec_->onesize_ * n + dec_->coloff));
		PUNPCKLBW(reg, R(reg));
		PAND(reg, R(XMM5));
		MOVSS(fpScratchReg3, R(reg));
		PSLLW_I(fpScratchReg3, 4);
		POR(reg, R(fpScratchReg3));
		PSRLW_I(reg, 4);

		if (cpu_info.bSSE4_1)
			PMOVZXBD(reg, R(reg));
		else
		{
			PUNPCKLBW(reg, R(fpScratchReg4));
			PUNPCKLWD(reg, R(fpScratchReg4));
		}

		CVTDQ2PS(reg, R(reg));

		/* The weight goes on before the scale, same order as the steps (it rounds differently). */
		MOVSS(fpScratchReg3, MDisp(tempReg1, n * sizeof(float)));
		SHUFPS(fpScratchReg3, R(fpScratchReg3), _MM_SHUFFLE(0, 0, 0, 0));
		MULPS(reg, R(fpScratchReg3));
		MULPS(reg, R(XMM6));

		if (!first)
			ADDPS(fpScratchReg, R(fpScratchReg2));
		else
			first = false;
	}

	Jit_WriteMorphColor(dec_->decFmt.c0off, true);
}

/* The mask is intentionally in reverse order (but skips A.) */
static ALIGNED16_CONST(u32, color565Mask[4]) = {
	0x0000f800,
	0x000007e0,
	0x0000001f,
	0x00000000,
};
static ALIGNED16_CONST(float, byColor565[4]) = {
	255.0f / 31.0f,
	255.0f / 63.0f,
	255.0f / 31.0f,
	255.0f / 1.0f,
};

static void Jit_Color565Morph(void)
{
	bool first;
	int n;

	MOV(PTRBITS, R(tempReg1), ImmPtr(&gstate_c.morphWeights[0]));
	MOV(PTRBITS, R(tempReg2), ImmPtr(color565Mask));
	MOVDQA(XMM5, MatR(tempReg2));
	MOV(PTRBITS, R(tempReg2), ImmPtr(byColor565));
	MOVAPS(XMM6, MatR(tempReg2));

	first = true;
	for (n = 0; n < dec_->morphcount; ++n)
	{
		const X64Reg reg = first ? fpScratchReg : fpScratchReg3;

		MOVD_xmm(fpScratchReg2, MDisp(srcReg, dec_->onesize_ * n + dec_->coloff));
		/* Spread it out into each lane.  We end up with it reversed (R high, A low.)
		 * Below, we shift out each lane from low to high and reverse them. */
		PSHUFD(fpScratchReg2, R(fpScratchReg2), _MM_SHUFFLE(0, 0, 0, 0));
		PAND(fpScratchReg2, R(XMM5));

		/* Alpha handled in Jit_WriteMorphColor. */

		/* Blue first. */
		MOVSS(reg, R(fpScratchReg2));
		PSRLD_I(reg, 6);
		PSHUFD(reg, R(reg), _MM_SHUFFLE(3, 0, 0, 0));

		/* Green, let's shift it into the right lane first. */
		PSRLDQ_I(fpScratchReg2, 4);
		MOVSS(reg, R(fpScratchReg2));
		PSRLD_I(reg, 5);
		PSHUFD(reg, R(reg), _MM_SHUFFLE(3, 2, 0, 0));

		/* Last one, red. */
		PSRLDQ_I(fpScratchReg2, 4);
		MOVSS(reg, R(fpScratchReg2));

		CVTDQ2PS(reg, R(reg));

		/* The weight goes on before the scale, same order as the steps (it rounds differently). */
		MOVSS(fpScratchReg2, MDisp(tempReg1, n * sizeof(float)));
		SHUFPS(fpScratchReg2, R(fpScratchReg2), _MM_SHUFFLE(0, 0, 0, 0));
		MULPS(reg, R(fpScratchReg2));
		MULPS(reg, R(XMM6));

		if (!first)
			ADDPS(fpScratchReg, R(fpScratchReg3));
		else
			first = false;
	}

	Jit_WriteMorphColor(dec_->decFmt.c0off, false);
}

/* The mask is intentionally in reverse order. */
static ALIGNED16_CONST(u32, color5551Mask[4]) = {
	0x00008000,
	0x00007c00,
	0x000003e0,
	0x0000001f,
};
static ALIGNED16_CONST(float, byColor5551[4]) = {
	255.0f / 31.0f,
	255.0f / 31.0f,
	255.0f / 31.0f,
	255.0f / 1.0f,
};

static void Jit_Color5551Morph(void)
{
	bool first;
	int n;

	MOV(PTRBITS, R(tempReg1), ImmPtr(&gstate_c.morphWeights[0]));
	MOV(PTRBITS, R(tempReg2), ImmPtr(color5551Mask));
	MOVDQA(XMM5, MatR(tempReg2));
	MOV(PTRBITS, R(tempReg2), ImmPtr(byColor5551));
	MOVAPS(XMM6, MatR(tempReg2));

	first = true;
	for (n = 0; n < dec_->morphcount; ++n)
	{
		const X64Reg reg = first ? fpScratchReg : fpScratchReg3;

		MOVD_xmm(fpScratchReg2, MDisp(srcReg, dec_->onesize_ * n + dec_->coloff));
		/* Spread it out into each lane. */
		PSHUFD(fpScratchReg2, R(fpScratchReg2), _MM_SHUFFLE(0, 0, 0, 0));
		PAND(fpScratchReg2, R(XMM5));

		/* Alpha first. */
		MOVSS(reg, R(fpScratchReg2));
		PSRLD_I(reg, 5);
		PSHUFD(reg, R(reg), _MM_SHUFFLE(0, 0, 0, 0));

		/* Blue, let's shift it into the right lane first. */
		PSRLDQ_I(fpScratchReg2, 4);
		MOVSS(reg, R(fpScratchReg2));
		PSRLD_I(reg, 5);
		PSHUFD(reg, R(reg), _MM_SHUFFLE(3, 0, 0, 0));

		/* Green. */
		PSRLDQ_I(fpScratchReg2, 4);
		MOVSS(reg, R(fpScratchReg2));
		PSRLD_I(reg, 5);
		PSHUFD(reg, R(reg), _MM_SHUFFLE(3, 2, 0, 0));

		/* Last one, red. */
		PSRLDQ_I(fpScratchReg2, 4);
		MOVSS(reg, R(fpScratchReg2));

		CVTDQ2PS(reg, R(reg));

		/* The weight goes on before the scale, same order as the steps (it rounds differently). */
		MOVSS(fpScratchReg2, MDisp(tempReg1, n * sizeof(float)));
		SHUFPS(fpScratchReg2, R(fpScratchReg2), _MM_SHUFFLE(0, 0, 0, 0));
		MULPS(reg, R(fpScratchReg2));
		MULPS(reg, R(XMM6));

		if (!first)
			ADDPS(fpScratchReg, R(fpScratchReg3));
		else
			first = false;
	}

	Jit_WriteMorphColor(dec_->decFmt.c0off, true);
}

/* Copy 3 bytes and then a zero. Might as well copy four. */
static void Jit_NormalS8(void)
{
	MOV(32, R(tempReg1), MDisp(srcReg, dec_->nrmoff));
	AND(32, R(tempReg1), Imm32(0x00FFFFFF));
	MOV(32, MDisp(dstReg, dec_->decFmt.nrmoff), R(tempReg1));
}

static void Jit_NormalS8ToFloat(void)
{
	Jit_AnyS8ToFloat(dec_->nrmoff);
	MOVUPS_ST(MDisp(dstReg, dec_->decFmt.nrmoff), XMM3);
}

/* Copy 6 bytes and then 2 zeroes. */
static void Jit_NormalS16(void)
{
	MOV(32, R(tempReg1), MDisp(srcReg, dec_->nrmoff));
	MOVZX(32, 16, tempReg2, MDisp(srcReg, dec_->nrmoff + 4));
	MOV(32, MDisp(dstReg, dec_->decFmt.nrmoff), R(tempReg1));
	MOV(32, MDisp(dstReg, dec_->decFmt.nrmoff + 4), R(tempReg2));
}

static void Jit_NormalFloat(void)
{
	if (sizeof(void *) == 8)
	{
		MOV(64, R(tempReg1), MDisp(srcReg, dec_->nrmoff));
		MOV(32, R(tempReg3), MDisp(srcReg, dec_->nrmoff + 8));
		MOV(64, MDisp(dstReg, dec_->decFmt.nrmoff), R(tempReg1));
		MOV(32, MDisp(dstReg, dec_->decFmt.nrmoff + 8), R(tempReg3));
	}
	else
	{
		MOV(32, R(tempReg1), MDisp(srcReg, dec_->nrmoff));
		MOV(32, R(tempReg2), MDisp(srcReg, dec_->nrmoff + 4));
		MOV(32, R(tempReg3), MDisp(srcReg, dec_->nrmoff + 8));
		MOV(32, MDisp(dstReg, dec_->decFmt.nrmoff), R(tempReg1));
		MOV(32, MDisp(dstReg, dec_->decFmt.nrmoff + 4), R(tempReg2));
		MOV(32, MDisp(dstReg, dec_->decFmt.nrmoff + 8), R(tempReg3));
	}
}

static void Jit_NormalS8Skin(void)
{
	Jit_AnyS8ToFloat(dec_->nrmoff);
	Jit_WriteMatrixMul(dec_->decFmt.nrmoff, false);
}

static void Jit_NormalS16Skin(void)
{
	Jit_AnyS16ToFloat(dec_->nrmoff);
	Jit_WriteMatrixMul(dec_->decFmt.nrmoff, false);
}

static void Jit_NormalFloatSkin(void)
{
	MOVUPS(XMM3, MDisp(srcReg, dec_->nrmoff));
	Jit_WriteMatrixMul(dec_->decFmt.nrmoff, false);
}

/* Through expands into floats, always. Might want to look at changing this. */
static void Jit_PosS8Through(void)
{
	int i;

	/* SIMD doesn't really matter since this isn't useful on hardware. */
	XORPS(fpScratchReg, R(fpScratchReg));
	for (i = 0; i < 3; i++)
		MOVSS_ST(MDisp(dstReg, dec_->decFmt.posoff + i * 4), fpScratchReg);
}

/* Through expands into floats, always. Might want to look at changing this. */
static void Jit_PosS16Through(void)
{
	if (cpu_info.bSSE4_1)
	{
		MOVD_xmm(fpScratchReg, MDisp(srcReg, dec_->posoff));
		MOVZX(32, 16, tempReg3, MDisp(srcReg, dec_->posoff + 4));
		MOVD_xmm(fpScratchReg2, R(tempReg3));
		PMOVSXWD(fpScratchReg, R(fpScratchReg));
		PUNPCKLQDQ(fpScratchReg, R(fpScratchReg2));
		CVTDQ2PS(fpScratchReg, R(fpScratchReg));
		MOVUPS_ST(MDisp(dstReg, dec_->decFmt.posoff), fpScratchReg);
	}
	else
	{
		MOVSX(32, 16, tempReg1, MDisp(srcReg, dec_->posoff));
		MOVSX(32, 16, tempReg2, MDisp(srcReg, dec_->posoff + 2));
		MOVZX(32, 16, tempReg3, MDisp(srcReg, dec_->posoff + 4)); /* NOTE: MOVZX */
		CVTSI2SS(fpScratchReg, R(tempReg1));
		MOVSS_ST(MDisp(dstReg, dec_->decFmt.posoff), fpScratchReg);
		CVTSI2SS(fpScratchReg, R(tempReg2));
		MOVSS_ST(MDisp(dstReg, dec_->decFmt.posoff + 4), fpScratchReg);
		CVTSI2SS(fpScratchReg, R(tempReg3));
		MOVSS_ST(MDisp(dstReg, dec_->decFmt.posoff + 8), fpScratchReg);
	}
}

static void Jit_PosFloatThrough(void)
{
	PXOR(fpScratchReg2, R(fpScratchReg2));
	if (sizeof(void *) == 8)
	{
		MOV(64, R(tempReg1), MDisp(srcReg, dec_->posoff));
		MOVSS(fpScratchReg, MDisp(srcReg, dec_->posoff + 8));
		MOV(64, MDisp(dstReg, dec_->decFmt.posoff), R(tempReg1));
	}
	else
	{
		MOV(32, R(tempReg1), MDisp(srcReg, dec_->posoff));
		MOV(32, R(tempReg2), MDisp(srcReg, dec_->posoff + 4));
		MOVSS(fpScratchReg, MDisp(srcReg, dec_->posoff + 8));
		MOV(32, MDisp(dstReg, dec_->decFmt.posoff), R(tempReg1));
		MOV(32, MDisp(dstReg, dec_->decFmt.posoff + 4), R(tempReg2));
	}

	CVTTPS2DQ(fpScratchReg, R(fpScratchReg));
	/* Use pack to saturate to 0,65535. */
	if (cpu_info.bSSE4_1)
		PACKUSDW(fpScratchReg, R(fpScratchReg));
	else
	{
		PSLLD_I(fpScratchReg, 16);
		PSRAD_I(fpScratchReg, 16);
		PACKSSDW(fpScratchReg, R(fpScratchReg));
	}
	PUNPCKLWD(fpScratchReg, R(fpScratchReg2));
	CVTDQ2PS(fpScratchReg, R(fpScratchReg));

	MOVSS_ST(MDisp(dstReg, dec_->decFmt.posoff + 8), fpScratchReg);
}

static void Jit_PosS8(void)
{
	Jit_AnyS8ToFloat(dec_->posoff);
	MOVUPS_ST(MDisp(dstReg, dec_->decFmt.posoff), XMM3);
}

static void Jit_PosS16(void)
{
	Jit_AnyS16ToFloat(dec_->posoff);
	MOVUPS_ST(MDisp(dstReg, dec_->decFmt.posoff), XMM3);
}

static void Jit_PosFloat(void)
{
	/* Load the constants we need. */
	static ALIGNED16_CONST(float, fltMax[4]) = {
		FLT_MAX,
		FLT_MAX,
		FLT_MAX,
		FLT_MAX,
	};
	static ALIGNED16_CONST(float, fltMaxNeg[4]) = {
		-FLT_MAX,
		-FLT_MAX,
		-FLT_MAX,
		-FLT_MAX,
	};
	if (RipAccessible(&fltMax))
	{
		MOVAPS(fpScratchReg2, M(&fltMax)); /* rip accessible */
		MOVAPS(fpScratchReg3, M(&fltMaxNeg));
	}
	else
	{
		MOV(PTRBITS, R(tempReg1), ImmPtr(&fltMax));
		MOVAPS(fpScratchReg2, MatR(tempReg1));
		MOV(PTRBITS, R(tempReg1), ImmPtr(&fltMaxNeg));
		MOVAPS(fpScratchReg3, MatR(tempReg1));
	}

	MOVUPS(fpScratchReg, MDisp(srcReg, dec_->posoff));
	MINPS(fpScratchReg, R(fpScratchReg2));
	MAXPS(fpScratchReg, R(fpScratchReg3));
	/* Just store 4 floats. We'll overwrite the last one with other components or the next vertex. */
	MOVUPS_ST(MDisp(dstReg, dec_->decFmt.posoff), fpScratchReg);
}

static void Jit_PosS8Skin(void)
{
	Jit_AnyS8ToFloat(dec_->posoff);
	Jit_WriteMatrixMul(dec_->decFmt.posoff, true);
}

static void Jit_PosS16Skin(void)
{
	Jit_AnyS16ToFloat(dec_->posoff);
	Jit_WriteMatrixMul(dec_->decFmt.posoff, true);
}

static void Jit_PosFloatSkin(void)
{
	/* TODO: Should clean inf/nan here. */
	MOVUPS(XMM3, MDisp(srcReg, dec_->posoff));
	Jit_WriteMatrixMul(dec_->decFmt.posoff, true);
}

static void Jit_PosS8Morph(void)
{
	Jit_AnyS8Morph(dec_->posoff, dec_->decFmt.posoff);
}

static void Jit_PosS16Morph(void)
{
	Jit_AnyS16Morph(dec_->posoff, dec_->decFmt.posoff);
}

static void Jit_PosFloatMorph(void)
{
	Jit_AnyFloatMorph(dec_->posoff, dec_->decFmt.posoff);
}

static void Jit_NormalS8Morph(void)
{
	Jit_AnyS8Morph(dec_->nrmoff, dec_->decFmt.nrmoff);
}

static void Jit_NormalS16Morph(void)
{
	Jit_AnyS16Morph(dec_->nrmoff, dec_->decFmt.nrmoff);
}

static void Jit_NormalFloatMorph(void)
{
	Jit_AnyFloatMorph(dec_->nrmoff, dec_->decFmt.nrmoff);
}

/* Without one, the interpreter does it all. */
static bool compile_step(StepFunction step)
{
	size_t i;

	static const struct
	{
		StepFunction func;

		void (*compile)(void);
	} steps[] = {
#define JIT(name) { Step_##name, Jit_##name },
		JIT(WeightsU8Skin)
			JIT(WeightsU16Skin)
				JIT(WeightsFloatSkin)
					JIT(TcFloat)
						JIT(TcU8ToFloat)
							JIT(TcU16ToFloat)
								JIT(TcU8Prescale)
									JIT(TcU16Prescale)
										JIT(TcFloatPrescale)
											JIT(TcU16ThroughToFloat)
												JIT(TcFloatThrough)
													JIT(TcU8MorphToFloat)
														JIT(TcU16MorphToFloat)
															JIT(TcFloatMorph)
																JIT(TcU8PrescaleMorph)
																	JIT(TcU16PrescaleMorph)
																		JIT(TcFloatPrescaleMorph)
																			JIT(NormalS8)
																				JIT(NormalS8ToFloat)
																					JIT(NormalS16)
																						JIT(NormalFloat)
																							JIT(NormalS8Skin)
																								JIT(NormalS16Skin)
																									JIT(NormalFloatSkin)
																										JIT(Color8888)
																											JIT(Color4444)
																												JIT(Color565)
																													JIT(Color5551)
																														JIT(PosS8Through)
																															JIT(PosS16Through)
																																JIT(PosFloatThrough)
																																	JIT(PosS8)
																																		JIT(PosS16)
																																			JIT(PosFloat)
																																				JIT(PosS8Skin)
																																					JIT(PosS16Skin)
																																						JIT(PosFloatSkin)
																																							JIT(NormalS8Morph)
																																								JIT(NormalS16Morph)
																																									JIT(NormalFloatMorph)
																																										JIT(PosS8Morph)
																																											JIT(PosS16Morph)
																																												JIT(PosFloatMorph)
																																													JIT(Color8888Morph)
																																														JIT(Color4444Morph)
																																															JIT(Color565Morph)
																																																JIT(Color5551Morph)
#undef JIT
	};

	for (i = 0; i < sizeof(steps) / sizeof(steps[0]); i++)
		if (step == steps[i].func)
		{
			steps[i].compile();
			return true;
		}
	return false;
}

JittedVertexDecoder vertex_jit_compile(const VertexDecoder *dec, s32 *jittedSize)
{
	const u8 *start;
	bool prescaleStep;
	int i;
	const u8 *loopStart;

	dec_ = dec;
	code_space_begin(&space, 4096);
	start = AlignCode16();

	/* Look for prescaled texcoord steps */
	prescaleStep = false;
	for (i = 0; i < dec->numSteps_; i++)
	{
		if (dec->steps_[i] == Step_TcU8Prescale ||
			dec->steps_[i] == Step_TcU16Prescale ||
			dec->steps_[i] == Step_TcFloatPrescale ||
			dec->steps_[i] == Step_TcU8PrescaleMorph ||
			dec->steps_[i] == Step_TcU16PrescaleMorph ||
			dec->steps_[i] == Step_TcFloatPrescaleMorph)
			prescaleStep = true;
	}

#if PPSSPP_ARCH(X86)
	/* Store register values */
	PUSH(ESI);
	PUSH(EDI);
	PUSH(EBX);
	PUSH(EBP);

	/* Read parameters */
	MOV(32, R(srcReg), MDisp(ESP, 16 + 4));
	MOV(32, R(dstReg), MDisp(ESP, 16 + 8));
	MOV(32, R(counterReg), MDisp(ESP, 16 + 12));
	MOV(32, R(uvScalePtrReg), MDisp(ESP, 16 + 16));
#else
	/* Parameters automatically fall into place. */
#endif

	/* Allocate temporary storage on the stack. */
	SUB(PTRBITS, R(ESP), Imm8(STACK_FIXED_ALLOC));
	/* Save XMM4/XMM5 which apparently can be problematic?
	 * Actually, if they are, it must be a compiler bug because they SHOULD be ok.
	 * So I won't bother. */
	MOVUPS_ST(MDisp(ESP, 0), XMM4);
	MOVUPS_ST(MDisp(ESP, 16), XMM5);
	MOVUPS_ST(MDisp(ESP, 32), XMM6);
	MOVUPS_ST(MDisp(ESP, 48), XMM7);
#if PPSSPP_ARCH(AMD64)
	MOVUPS_ST(MDisp(ESP, 64), XMM8);
	MOVUPS_ST(MDisp(ESP, 80), XMM9);
#endif

	/* Initialize alpha reg. */
#if PPSSPP_ARCH(AMD64)
	if (dec->col)
		MOV(32, R(alphaReg), Imm32(1));
#endif

	/* Keep the scale/offset in a few fp registers if we need it.
	 * TODO: Read it from an argument pointer instead of gstate_c.uv. */
	if (prescaleStep)
	{
		/* uvScalePtrReg should point to gstate_c.uv, or wherever the UV scale we want to use is located. */
		MOVUPS(fpScaleOffsetReg, MatR(uvScalePtrReg));
		if ((dec->fmt_ & GE_VTYPE_TC_MASK) == GE_VTYPE_TC_8BIT)
		{
			MOV(PTRBITS, R(tempReg2), ImmPtr(&by128_11));
			MULPS(fpScaleOffsetReg, MatR(tempReg2));
		}
		else if ((dec->fmt_ & GE_VTYPE_TC_MASK) == GE_VTYPE_TC_16BIT)
		{
			MOV(PTRBITS, R(tempReg2), ImmPtr(&by32768_11));
			MULPS(fpScaleOffsetReg, MatR(tempReg2));
		}
	}

	/* Add code to convert matrices to 4x4.
	 * Later we might want to do this when the matrices are loaded instead.
	 * Can't touch fpScaleOffsetReg (XMM0) in here! */
	if (dec->skinInDecode)
	{
		int i;

		MOV(PTRBITS, R(tempReg1), ImmPtr(&threeMasks));
		MOVAPS(XMM5, MatR(tempReg1));
		MOV(PTRBITS, R(tempReg1), ImmPtr(&aOne));
		MOVUPS(XMM6, MatR(tempReg1));
		MOV(PTRBITS, R(tempReg1), ImmPtr(gstate.boneMatrix));
		MOV(PTRBITS, R(tempReg2), ImmPtr(bones));
		for (i = 0; i < dec->nweights; i++)
		{
			MOVUPS(XMM1, MDisp(tempReg1, (12 * i) * 4));
			MOVUPS(XMM2, MDisp(tempReg1, (12 * i + 3) * 4));
			MOVUPS(XMM3, MDisp(tempReg1, (12 * i + 3 * 2) * 4));
			MOVUPS(XMM4, MDisp(tempReg1, (12 * i + 3 * 3) * 4));
			ANDPS(XMM1, R(XMM5));
			ANDPS(XMM2, R(XMM5));
			ANDPS(XMM3, R(XMM5));
			ANDPS(XMM4, R(XMM5));
			ORPS(XMM4, R(XMM6));
			MOVAPS_ST(MDisp(tempReg2, (16 * i) * 4), XMM1);
			MOVAPS_ST(MDisp(tempReg2, (16 * i + 4) * 4), XMM2);
			MOVAPS_ST(MDisp(tempReg2, (16 * i + 8) * 4), XMM3);
			MOVAPS_ST(MDisp(tempReg2, (16 * i + 12) * 4), XMM4);
		}
	}

	/* Let's not bother with a proper stack frame. We just grab the arguments and go. */
	loopStart = NopAlignCode16();
	for (i = 0; i < dec->numSteps_; i++)
	{
		if (!compile_step(dec->steps_[i]))
		{
			char temp[256];

			/* Reset the code ptr and return zero to indicate that we failed. */
			code_ptr = (u8 *)start;
			code_space_end(&space);
			vertex_decoder_describe(dec, temp, sizeof(temp));
			WARN_LOG(LOG_G3D, "Could not compile vertex decoder, failed at step %s: %s", vertex_step_name(dec->steps_[i]), temp);
			return NULL;
		}
	}

	ADD(PTRBITS, R(srcReg), Imm32(dec->size));
	ADD(PTRBITS, R(dstReg), Imm32(dec->decFmt.stride));
	SUB(32, R(counterReg), Imm8(1));
	J_CC_TO(CC_NZ, loopStart, true);

	/* Writeback alpha reg */
#if PPSSPP_ARCH(AMD64)
	if (dec->col)
	{
		FixupBranch alphaJump;

		CMP(32, R(alphaReg), Imm32(1));
		alphaJump = J_CC(CC_E, false);
		if (RipAccessible(&gstate_c.vertexFullAlpha))
			MOV(8, M(&gstate_c.vertexFullAlpha), Imm8(0)); /* rip accessible */
		else
		{
			MOV(PTRBITS, R(tempReg1), ImmPtr(&gstate_c.vertexFullAlpha));
			MOV(8, MatR(tempReg1), Imm8(0)); /* rip accessible */
		}
		SetJumpTarget(alphaJump);
	}
#endif

	MOVUPS(XMM4, MDisp(ESP, 0));
	MOVUPS(XMM5, MDisp(ESP, 16));
	MOVUPS(XMM6, MDisp(ESP, 32));
	MOVUPS(XMM7, MDisp(ESP, 48));
#if PPSSPP_ARCH(AMD64)
	MOVUPS(XMM8, MDisp(ESP, 64));
	MOVUPS(XMM9, MDisp(ESP, 80));
#endif
	ADD(PTRBITS, R(ESP), Imm8(STACK_FIXED_ALLOC));

#if PPSSPP_ARCH(X86)
	/* Restore register values */
	POP(EBP);
	POP(EBX);
	POP(EDI);
	POP(ESI);
#endif

	RET();

	*jittedSize = (s32)(code_ptr - start);
	code_space_end(&space);
	return (JittedVertexDecoder)(uintptr_t)start;
}

bool vertex_jit_init(void)
{
	/* 256k should be enough. */
	return code_space_alloc(&space, 1024 * 64 * 4);
}

void vertex_jit_free(void)
{
	code_space_free(&space);
}

void vertex_jit_clear(void)
{
	code_space_clear(&space, 0, 0xCCCCCCCC);
}

size_t vertex_jit_space_left(void)
{
	return code_space_left(&space);
}

bool vertex_jit_has(const u8 *ptr)
{
	return code_space_has(&space, ptr);
}

#endif
