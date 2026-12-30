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

#if PPSSPP_ARCH(ARM)

#include <stddef.h>

#include "Common/ArmEmitter.h"
#include "Common/CPUDetect.h"
#include "Common/CodeSpace.h"
#include "Common/LogC.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/GPUState.h"

static code_space_t space;
/* What is compiled */
static const VertexDecoder *dec_;

static MEM_ALIGNED16(float, bones[16 * 8]); /* First two are kept in registers */
static MEM_ALIGNED16(const float, boneMask[4]) = { 1.0f, 1.0f, 1.0f, 0.0f };

/* NEON register allocation:
 * Q0: Texture scaling parameters
 * Q1: Temp storage
 * Q2: Vector-by-matrix accumulator
 * Q3: Unused (multiplier temp when morphing)
 *
 * When skinning, we'll use Q4-Q7 as the "matrix accumulator".
 * First two matrices will be preloaded into Q8-Q11 and Q12-Q15 to reduce
 * memory bandwidth requirements.
 * The rest will be dumped to bones as on x86.
 *
 * When morphing, we never skin.  So we're free to use Q4+.
 * Q4 is for color shift values, and Q5 is a secondary multipler inside the morph.
 * TODO: Maybe load all morph weights to Q6+ to avoid memory access?
 * Also in PosFloat we're free to use Q4. */

/* NOTE: Avoid R9, it's dangerous on iOS.
 *
 * r0-r3: parameters
 * r4-r11: local vars. save, except R9.
 * r12: interprocedure scratch
 * r13: stack8 */

static const float by128 = 1.0f / 128.0f;
static const float by32768 = 1.0f / 32768.0f;

#define tempReg1 R3
#define tempReg2 R4
#define tempReg3 R5
#define scratchReg R6
#define scratchReg2 R7
#define fullAlphaReg R12
#define srcReg R0
#define dstReg R1
#define counterReg R2

/* Simpler aliases for NEON. Overlaps with corresponding VFP regs. */
#define neonUVScaleReg D0
#define neonUVOffsetReg D1
#define neonScratchReg D2
#define neonScratchReg2 D3
#define neonScratchRegQ Q1 /* Overlaps with all the scratch regs */

/* Everything above S6 is fair game for skinning */

/* S8-S15 are used during matrix generation */

/* These only live through the matrix multiplication */

#define srcNEON Q2
#define accNEON Q3

static const u8 neonWeightRegsQ[2] = { Q2, Q3 };

static void Jit_AnyS8ToFloat(int srcoff)
{
	ADD(scratchReg, srcReg, IMM(srcoff));
	VMOV_I(Q3, by128);
	VLD1_lane(I_32, neonScratchReg, scratchReg, 0, false, R_PC);
	VMOVL(I_8 | I_SIGNED, neonScratchRegQ, neonScratchReg); /* Widen to 16-bit */
	VMOVL(I_16 | I_SIGNED, neonScratchRegQ, neonScratchReg); /* Widen to 32-bit */
	VCVT_V(F_32 | I_SIGNED, neonScratchRegQ, neonScratchRegQ);
	VMUL_V(F_32, srcNEON, neonScratchReg, Q3);
}

static void Jit_AnyS16ToFloat(int srcoff)
{
	ADD(scratchReg, srcReg, IMM(srcoff));
	VMOV_I(Q3, by32768);
	VLD1(I_32, neonScratchReg, scratchReg, 1, ALIGN_NONE, R_PC);
	VMOVL(I_16 | I_SIGNED, neonScratchRegQ, neonScratchReg); /* Widen to 32-bit */
	VCVT_V(F_32 | I_SIGNED, neonScratchRegQ, neonScratchRegQ);
	VMUL_V(F_32, srcNEON, neonScratchReg, Q3);
}

static void Jit_WriteMatrixMul(int outOff, bool pos)
{
	/* Multiply with the matrix sitting in Q4-Q7. */
	ADD(scratchReg, dstReg, IMM(outOff));
	VMUL_E(accNEON, Q4, QScalar(srcNEON, 0));
	VMLA_E(accNEON, Q5, QScalar(srcNEON, 1));
	VMLA_E(accNEON, Q6, QScalar(srcNEON, 2));
	if (pos)
		VADD_V(F_32, accNEON, accNEON, Q7);
	VST1(F_32, accNEON, scratchReg, 2, ALIGN_NONE, R_PC);
}

static void Jit_ApplyWeights(void)
{
	int i;

	/* We construct a matrix in Q4-Q7
	 * We can use Q1 as temp. */
	if (dec_->nweights >= 2)
		MOVP2R(scratchReg, bones + 16 * 2);
	for (i = 0; i < dec_->nweights; i++)
	{
		switch (i)
		{
		case 0:
			VMUL_E(Q4, Q8, QScalar(neonWeightRegsQ[0], 0));
			VMUL_E(Q5, Q9, QScalar(neonWeightRegsQ[0], 0));
			VMUL_E(Q6, Q10, QScalar(neonWeightRegsQ[0], 0));
			VMUL_E(Q7, Q11, QScalar(neonWeightRegsQ[0], 0));
			break;
		case 1:
			/* Krait likes VDUP + VFMA better than VMLA, and it's easy to do here. */
			if (cpu_info.bVFPv4)
			{
				VDUP_E(F_32, Q1, neonWeightRegsQ[i >> 2], i & 1);
				VFMA_V(Q4, Q12, Q1);
				VFMA_V(Q5, Q13, Q1);
				VFMA_V(Q6, Q14, Q1);
				VFMA_V(Q7, Q15, Q1);
			}
			else
			{
				VMLA_E(Q4, Q12, QScalar(neonWeightRegsQ[0], 1));
				VMLA_E(Q5, Q13, QScalar(neonWeightRegsQ[0], 1));
				VMLA_E(Q6, Q14, QScalar(neonWeightRegsQ[0], 1));
				VMLA_E(Q7, Q15, QScalar(neonWeightRegsQ[0], 1));
			}
			break;
		default:
			/* Matrices 2+ need to be loaded from memory.
			 * Wonder if we can free up one more register so we could get some parallelism.
			 * Actually Q3 is free if there are fewer than 5 weights... */
			if (dec_->nweights <= 4)
			{
				VLD1(F_32, Q1, scratchReg, 2, ALIGN_128, REG_UPDATE);
				VLD1(F_32, Q3, scratchReg, 2, ALIGN_128, REG_UPDATE);
				VMLA_E(Q4, Q1, QScalar(neonWeightRegsQ[i >> 2], i & 3));
				VMLA_E(Q5, Q3, QScalar(neonWeightRegsQ[i >> 2], i & 3));
				VLD1(F_32, Q1, scratchReg, 2, ALIGN_128, REG_UPDATE);
				VLD1(F_32, Q3, scratchReg, 2, ALIGN_128, REG_UPDATE);
				VMLA_E(Q6, Q1, QScalar(neonWeightRegsQ[i >> 2], i & 3));
				VMLA_E(Q7, Q3, QScalar(neonWeightRegsQ[i >> 2], i & 3));
			}
			else
			{
				VLD1(F_32, Q1, scratchReg, 2, ALIGN_128, REG_UPDATE);
				VMLA_E(Q4, Q1, QScalar(neonWeightRegsQ[i >> 2], i & 3));
				VLD1(F_32, Q1, scratchReg, 2, ALIGN_128, REG_UPDATE);
				VMLA_E(Q5, Q1, QScalar(neonWeightRegsQ[i >> 2], i & 3));
				VLD1(F_32, Q1, scratchReg, 2, ALIGN_128, REG_UPDATE);
				VMLA_E(Q6, Q1, QScalar(neonWeightRegsQ[i >> 2], i & 3));
				VLD1(F_32, Q1, scratchReg, 2, ALIGN_128, REG_UPDATE);
				VMLA_E(Q7, Q1, QScalar(neonWeightRegsQ[i >> 2], i & 3));
			}
			break;
		}
	}
}

static void Jit_WeightsU8Skin(void)
{
	/* Weight is first so srcReg is correct. */
	switch (dec_->nweights)
	{
	case 1:
		VLD1_lane(I_8, neonScratchReg, srcReg, 0, false, R_PC);
		break;
	case 2:
		VLD1_lane(I_16, neonScratchReg, srcReg, 0, false, R_PC);
		break;
	default:
		/* For 3, we over read, for over 4, we read more later. */
		VLD1_lane(I_32, neonScratchReg, srcReg, 0, false, R_PC);
		break;
	}
	/* This can be represented as a constant. */
	VMOV_I(Q3, by128);
	VMOVL(I_8 | I_UNSIGNED, neonScratchRegQ, neonScratchReg);
	VMOVL(I_16 | I_UNSIGNED, neonScratchRegQ, neonScratchReg);
	VCVT_V(F_32 | I_UNSIGNED, neonScratchRegQ, neonScratchRegQ);
	VMUL_V(F_32, neonWeightRegsQ[0], neonScratchRegQ, Q3);

	if (dec_->nweights > 4)
	{
		ADD(tempReg1, srcReg, IMM(4 * sizeof(u8)));
		switch (dec_->nweights)
		{
		case 5:
			VLD1_lane(I_8, neonScratchReg, tempReg1, 0, false, R_PC);
			break;
		case 6:
			VLD1_lane(I_16, neonScratchReg, tempReg1, 0, false, R_PC);
			break;
		case 7:
		case 8:
			VLD1_lane(I_32, neonScratchReg, tempReg1, 0, false, R_PC);
			break;
		}
		VMOVL(I_8 | I_UNSIGNED, neonScratchRegQ, neonScratchReg);
		VMOVL(I_16 | I_UNSIGNED, neonScratchRegQ, neonScratchReg);
		VCVT_V(F_32 | I_UNSIGNED, neonScratchRegQ, neonScratchRegQ);
		VMUL_V(F_32, neonWeightRegsQ[1], neonScratchRegQ, Q3);
	}
	Jit_ApplyWeights();
}

static void Jit_WeightsU16Skin(void)
{
	switch (dec_->nweights)
	{
	case 1:
		VLD1_lane(I_16, neonScratchReg, srcReg, 0, true, R_PC);
		break;
	case 2:
		VLD1_lane(I_32, neonScratchReg, srcReg, 0, false, R_PC);
		break;
	default:
		/* For 3, we over read, for over 4, we read more later. */
		VLD1(I_32, neonScratchReg, srcReg, 1, ALIGN_NONE, R_PC);
		break;
	}
	/* This can be represented as a constant. */
	VMOV_I(Q3, by32768);
	VMOVL(I_16 | I_UNSIGNED, neonScratchRegQ, neonScratchReg);
	VCVT_V(F_32 | I_UNSIGNED, neonScratchRegQ, neonScratchRegQ);
	VMUL_V(F_32, neonWeightRegsQ[0], neonScratchRegQ, Q3);

	if (dec_->nweights > 4)
	{
		ADD(tempReg1, srcReg, IMM(4 * sizeof(u16)));
		switch (dec_->nweights)
		{
		case 5:
			VLD1_lane(I_16, neonScratchReg, tempReg1, 0, true, R_PC);
			break;
		case 6:
			VLD1_lane(I_32, neonScratchReg, tempReg1, 0, false, R_PC);
			break;
		case 7:
		case 8:
			VLD1(I_32, neonScratchReg, tempReg1, 1, ALIGN_NONE, R_PC);
			break;
		}
		VMOVL(I_16 | I_UNSIGNED, neonScratchRegQ, neonScratchReg);
		VCVT_V(F_32 | I_UNSIGNED, neonScratchRegQ, neonScratchRegQ);
		VMUL_V(F_32, neonWeightRegsQ[1], neonScratchRegQ, Q3);
	}
	Jit_ApplyWeights();
}

static void Jit_WeightsFloatSkin(void)
{
	/* Weights are always first, so we can use srcReg directly. */
	if (dec_->nweights == 1)
	{
		VLD1_lane(F_32, D4, srcReg, 0, true, R_PC);
	}
	else
	{
		/* We may over-read by one float but this is not a tragedy. */
		VLD1(F_32, D4, srcReg, (dec_->nweights + 1) / 2, ALIGN_NONE, R_PC);
	}
	Jit_ApplyWeights();
}

static void Jit_TcFloat(void)
{
	LDR(tempReg1, srcReg, dec_->tcoff);
	LDR(tempReg2, srcReg, dec_->tcoff + 4);
	STR(tempReg1, dstReg, dec_->decFmt.uvoff);
	STR(tempReg2, dstReg, dec_->decFmt.uvoff + 4);
}

/* In gstate_c.vertBounds, which scratchReg points to */
static void UpdateSide(ARMReg r, CCFlags cc, int off)
{
	LDRH(tempReg3, scratchReg, off);
	CMP(r, tempReg3);
	SetCC(cc);
	STRH(r, scratchReg, off);
	SetCC(CC_AL);
}

static void Jit_TcU16ThroughToFloat(void)
{
	LDRH(tempReg1, srcReg, dec_->tcoff);
	LDRH(tempReg2, srcReg, dec_->tcoff + 2);

	MOVP2R(scratchReg, &gstate_c.vertBounds.minU);

	/* TODO: Can this actually be fast?  Hmm, floats aren't better. */
	UpdateSide(tempReg1, CC_LT, (int)offsetof(KnownVertexBounds, minU));
	UpdateSide(tempReg1, CC_GT, (int)offsetof(KnownVertexBounds, maxU));
	UpdateSide(tempReg2, CC_LT, (int)offsetof(KnownVertexBounds, minV));
	UpdateSide(tempReg2, CC_GT, (int)offsetof(KnownVertexBounds, maxV));

	ADD(scratchReg, srcReg, IMM(dec_->tcoff));
	VLD1_lane(I_32, neonScratchReg, scratchReg, 0, false, R_PC);
	VMOVL(I_16 | I_UNSIGNED, neonScratchRegQ, neonScratchReg); /* Widen to 32-bit */
	VCVT_V(F_32 | I_UNSIGNED, neonScratchRegQ, neonScratchRegQ);
	ADD(scratchReg2, dstReg, IMM(dec_->decFmt.uvoff));
	VST1(F_32, neonScratchReg, scratchReg2, 1, ALIGN_NONE, R_PC);
}

static void Jit_TcFloatThrough(void)
{
	LDR(tempReg1, srcReg, dec_->tcoff);
	LDR(tempReg2, srcReg, dec_->tcoff + 4);
	STR(tempReg1, dstReg, dec_->decFmt.uvoff);
	STR(tempReg2, dstReg, dec_->decFmt.uvoff + 4);
}

static void Jit_TcU8Prescale(void)
{
	ADD(scratchReg, srcReg, IMM(dec_->tcoff));
	VLD1_lane(I_16, neonScratchReg, scratchReg, 0, false, R_PC);
	VMOVL(I_8 | I_UNSIGNED, neonScratchRegQ, neonScratchReg); /* Widen to 16-bit */
	VMOVL(I_16 | I_UNSIGNED, neonScratchRegQ, neonScratchReg); /* Widen to 32-bit */
	VCVT_V(F_32 | I_UNSIGNED, neonScratchRegQ, neonScratchRegQ);
	ADD(scratchReg2, dstReg, IMM(dec_->decFmt.uvoff));
	VMUL_V(F_32, neonScratchReg, neonScratchReg, neonUVScaleReg);
	VADD_V(F_32, neonScratchReg, neonScratchReg, neonUVOffsetReg);
	VST1(F_32, neonScratchReg, scratchReg2, 1, ALIGN_NONE, R_PC);
}

static void Jit_TcU8ToFloat(void)
{
	ADD(scratchReg, srcReg, IMM(dec_->tcoff));
	VLD1_lane(I_16, neonScratchReg, scratchReg, 0, false, R_PC);
	VMOVL(I_8 | I_UNSIGNED, neonScratchRegQ, neonScratchReg); /* Widen to 16-bit */
	VMOVL(I_16 | I_UNSIGNED, neonScratchRegQ, neonScratchReg); /* Widen to 32-bit */
	VCVT_V(F_32 | I_UNSIGNED, neonScratchRegQ, neonScratchRegQ);
	VMOV_I(neonScratchReg2, by128);
	VMUL_V(F_32, neonScratchReg, neonScratchReg, neonScratchReg2);
	ADD(scratchReg2, dstReg, IMM(dec_->decFmt.uvoff));
	VST1(F_32, neonScratchReg, scratchReg2, 1, ALIGN_NONE, R_PC);
}

static void Jit_TcU16Prescale(void)
{
	ADD(scratchReg, srcReg, IMM(dec_->tcoff));
	VLD1_lane(I_32, neonScratchReg, scratchReg, 0, false, R_PC);
	VMOVL(I_16 | I_UNSIGNED, neonScratchRegQ, neonScratchReg); /* Widen to 32-bit */
	VCVT_V(F_32 | I_UNSIGNED, neonScratchRegQ, neonScratchRegQ);
	ADD(scratchReg2, dstReg, IMM(dec_->decFmt.uvoff));
	VMUL_V(F_32, neonScratchReg, neonScratchReg, neonUVScaleReg);
	VADD_V(F_32, neonScratchReg, neonScratchReg, neonUVOffsetReg);
	VST1(F_32, neonScratchReg, scratchReg2, 1, ALIGN_NONE, R_PC);
}

static void Jit_TcU16ToFloat(void)
{
	ADD(scratchReg, srcReg, IMM(dec_->tcoff));
	VLD1_lane(I_32, neonScratchReg, scratchReg, 0, false, R_PC);
	VMOVL(I_16 | I_UNSIGNED, neonScratchRegQ, neonScratchReg); /* Widen to 32-bit */
	VCVT_V(F_32 | I_UNSIGNED, neonScratchRegQ, neonScratchRegQ);
	ADD(scratchReg2, dstReg, IMM(dec_->decFmt.uvoff));
	VMOV_I(neonScratchReg2, by32768);
	VMUL_V(F_32, neonScratchReg, neonScratchReg, neonScratchReg2);
	VST1(F_32, neonScratchReg, scratchReg2, 1, ALIGN_NONE, R_PC);
}

static void Jit_TcFloatPrescale(void)
{
	ADD(scratchReg, srcReg, IMM(dec_->tcoff));
	VLD1(F_32, neonScratchReg, scratchReg, 1, ALIGN_NONE, R_PC);
	ADD(scratchReg2, dstReg, IMM(dec_->decFmt.uvoff));
	VMUL_V(F_32, neonScratchReg, neonScratchReg, neonUVScaleReg);
	VADD_V(F_32, neonScratchReg, neonScratchReg, neonUVOffsetReg);
	VST1(F_32, neonScratchReg, scratchReg2, 1, ALIGN_NONE, R_PC);
}

static void Jit_Color8888(void)
{
	LDR(tempReg1, srcReg, dec_->coloff);
	/* Set flags to determine if alpha != 0xFF. */
	MVNS(tempReg2, SHIFT(tempReg1, ST_ASR, 24));
	STR(tempReg1, dstReg, dec_->decFmt.c0off);
	SetCC(CC_NEQ);
	MOV(fullAlphaReg, IMM(0));
	SetCC(CC_AL);
}

static void Jit_Color4444(void)
{
	LDRH(tempReg1, srcReg, dec_->coloff);

	/* Spread out the components. */
	ANDI2R(tempReg2, tempReg1, 0x000F, scratchReg);
	ANDI2R(tempReg3, tempReg1, 0x00F0, scratchReg);
	ORR(tempReg2, tempReg2, SHIFT(tempReg3, ST_LSL, 4));
	ANDI2R(tempReg3, tempReg1, 0x0F00, scratchReg);
	ORR(tempReg2, tempReg2, SHIFT(tempReg3, ST_LSL, 8));
	ANDI2R(tempReg3, tempReg1, 0xF000, scratchReg);
	ORR(tempReg2, tempReg2, SHIFT(tempReg3, ST_LSL, 12));

	/* And expand to 8 bits. */
	ORR(tempReg1, tempReg2, SHIFT(tempReg2, ST_LSL, 4));

	STR(tempReg1, dstReg, dec_->decFmt.c0off);

	/* Set flags to determine if alpha != 0xFF. */
	MVNS(tempReg2, SHIFT(tempReg1, ST_ASR, 24));
	SetCC(CC_NEQ);
	MOV(fullAlphaReg, IMM(0));
	SetCC(CC_AL);
}

static void Jit_Color565(void)
{
	LDRH(tempReg1, srcReg, dec_->coloff);

	/* Spread out R and B first.  This puts them in 0x001F001F. */
	ANDI2R(tempReg2, tempReg1, 0x001F, scratchReg);
	ANDI2R(tempReg3, tempReg1, 0xF800, scratchReg);
	ORR(tempReg2, tempReg2, SHIFT(tempReg3, ST_LSL, 5));

	/* Expand 5 -> 8. */
	LSL(tempReg3, tempReg2, 3);
	ORR(tempReg2, tempReg3, SHIFT(tempReg2, ST_LSR, 2));
	ANDI2R(tempReg2, tempReg2, 0xFFFF00FF, scratchReg);

	/* Now finally G.  We start by shoving it into a wall. */
	LSR(tempReg1, tempReg1, 5);
	ANDI2R(tempReg1, tempReg1, 0x003F, scratchReg);
	LSL(tempReg3, tempReg1, 2);
	/* Don't worry, shifts into a wall. */
	ORR(tempReg3, tempReg3, SHIFT(tempReg1, ST_LSR, 4));
	ORR(tempReg2, tempReg2, SHIFT(tempReg3, ST_LSL, 8));

	/* Add in full alpha.  No need to update fullAlphaReg. */
	ORI2R(tempReg1, tempReg2, 0xFF000000, scratchReg);

	STR(tempReg1, dstReg, dec_->decFmt.c0off);
}

static void Jit_Color5551(void)
{
	LDRSH(tempReg1, srcReg, dec_->coloff);

	ANDI2R(tempReg2, tempReg1, 0x001F, scratchReg);
	ANDI2R(tempReg3, tempReg1, 0x03E0, scratchReg);
	ORR(tempReg2, tempReg2, SHIFT(tempReg3, ST_LSL, 3));
	ANDI2R(tempReg3, tempReg1, 0x7C00, scratchReg);
	ORR(tempReg2, tempReg2, SHIFT(tempReg3, ST_LSL, 6));

	/* Expand 5 -> 8. */
	LSR(tempReg3, tempReg2, 2);
	/* Clean up the bits that were shifted right. */
	BIC(tempReg3, tempReg3, AssumeMakeOperand2(0x000000F8));
	BIC(tempReg3, tempReg3, AssumeMakeOperand2(0x0000F800));
	ORR(tempReg2, tempReg3, SHIFT(tempReg2, ST_LSL, 3));

	/* Now we just need alpha.  Since we loaded as signed, it'll be extended. */
	ANDI2R(tempReg1, tempReg1, 0xFF000000, scratchReg);
	ORR(tempReg2, tempReg2, tempReg1);

	/* Set flags to determine if alpha != 0xFF. */
	MVNS(tempReg3, SHIFT(tempReg1, ST_ASR, 24));
	STR(tempReg2, dstReg, dec_->decFmt.c0off);
	SetCC(CC_NEQ);
	MOV(fullAlphaReg, IMM(0));
	SetCC(CC_AL);
}

/* Expects RGBA color in S8 - S11, which is Q2. */
static void Jit_WriteMorphColor(int outOff, bool checkAlpha)
{
	ADDI2R(tempReg1, dstReg, outOff, scratchReg);
	VCVT_V(I_32 | I_UNSIGNED, Q2, Q2);
	VQMOVN(I_32 | I_UNSIGNED, D4, Q2);
	VQMOVN(I_16 | I_UNSIGNED, D4, Q2);
	VST1_lane(I_32, D4, tempReg1, 0, true, R_PC);
	/* Set flags to determine if alpha != 0xFF. */
	if (checkAlpha)
	{
		VMOV(scratchReg, S8);
		MVNS(tempReg2, SHIFT(scratchReg, ST_ASR, 24));
		SetCC(CC_NEQ);
		MOV(fullAlphaReg, IMM(0));
		SetCC(CC_AL);
	}
}

/* Adds neonScratchRegQ times Q3 to Q2, or for the first one sets it. */
static void write_morph_sum(int n)
{
	if (n == 0)
		VMUL_V(F_32, Q2, neonScratchRegQ, Q3);
	else if (cpu_info.bVFPv4)
		VFMA_V(Q2, neonScratchRegQ, Q3);
	else
		VMLA_V(F_32, Q2, neonScratchRegQ, Q3);
}

static void Jit_Color8888Morph(void)
{
	int n;

	ADDI2R(tempReg1, srcReg, dec_->coloff, scratchReg);
	MOVP2R(tempReg2, &gstate_c.morphWeights[0]);

	for (n = 0; n < dec_->morphcount; ++n)
	{
		VLD1_lane(I_32, neonScratchReg, tempReg1, 0, true, R_PC);
		VLD1_all_lanes(F_32, Q3, tempReg2, true, REG_UPDATE);

		ADDI2R(tempReg1, tempReg1, dec_->onesize_, scratchReg);
		VMOVL(I_8 | I_UNSIGNED, neonScratchRegQ, neonScratchReg);
		VMOVL(I_16 | I_UNSIGNED, neonScratchRegQ, neonScratchReg);
		VCVT_V(F_32 | I_UNSIGNED, neonScratchRegQ, neonScratchRegQ);

		write_morph_sum(n);
	}

	Jit_WriteMorphColor(dec_->decFmt.c0off, true);
}

/* First is the left shift, second is the right shift (against walls, to get the RGBA values.) */
static MEM_ALIGNED16(const s16, color4444Shift[2][4]) = { { 12, 8, 4, 0 }, { -12, -12, -12, -12 } };

static void Jit_Color4444Morph(void)
{
	int n;

	ADDI2R(tempReg1, srcReg, dec_->coloff, scratchReg);
	MOVP2R(tempReg2, &gstate_c.morphWeights[0]);

	MOVP2R(scratchReg, color4444Shift);
	MOVI2FR(scratchReg2, 255.0f / 15.0f, false);
	VDUP(I_32, Q5, scratchReg2);
	VLD1(I_16, D8, scratchReg, 2, ALIGN_128, R_PC);

	for (n = 0; n < dec_->morphcount; ++n)
	{
		VLD1_all_lanes(I_16, neonScratchReg, tempReg1, true, R_PC);
		VLD1_all_lanes(F_32, Q3, tempReg2, true, REG_UPDATE);

		/* Shift against walls and then back to get R, G, B, A in each 16-bit lane. */
		VSHL_R(I_16 | I_UNSIGNED, neonScratchReg, neonScratchReg, D8);
		VSHL_R(I_16 | I_UNSIGNED, neonScratchReg, neonScratchReg, D9);
		ADDI2R(tempReg1, tempReg1, dec_->onesize_, scratchReg);
		VMOVL(I_16 | I_UNSIGNED, neonScratchRegQ, neonScratchReg);
		VCVT_V(F_32 | I_UNSIGNED, neonScratchRegQ, neonScratchRegQ);

		VMUL_V(F_32, Q3, Q3, Q5);

		write_morph_sum(n);
	}

	Jit_WriteMorphColor(dec_->decFmt.c0off, true);
}

/* First is the left shift, second is the right shift (against walls, to get the RGBA values.) */
static MEM_ALIGNED16(const s16, color565Shift[2][4]) = { { 11, 5, 0, 0 }, { -11, -10, -11, 0 } };
static MEM_ALIGNED16(const float, byColor565[4]) = { 255.0f / 31.0f, 255.0f / 63.0f, 255.0f / 31.0f, 0.0f };

static void Jit_Color565Morph(void)
{
	int n;

	ADDI2R(tempReg1, srcReg, dec_->coloff, scratchReg);
	MOVP2R(tempReg2, &gstate_c.morphWeights[0]);
	MOVI2FR(tempReg3, 255.0f, false);

	MOVP2R(scratchReg, color565Shift);
	MOVP2R(scratchReg2, byColor565);
	VLD1(I_16, D8, scratchReg, 2, ALIGN_128, R_PC);
	VLD1(F_32, D10, scratchReg2, 2, ALIGN_128, R_PC);

	for (n = 0; n < dec_->morphcount; ++n)
	{
		VLD1_all_lanes(I_16, neonScratchReg, tempReg1, true, R_PC);
		VLD1_all_lanes(F_32, Q3, tempReg2, true, REG_UPDATE);

		VSHL_R(I_16 | I_UNSIGNED, neonScratchReg, neonScratchReg, D8);
		VSHL_R(I_16 | I_UNSIGNED, neonScratchReg, neonScratchReg, D9);
		ADDI2R(tempReg1, tempReg1, dec_->onesize_, scratchReg);
		VMOVL(I_16 | I_UNSIGNED, neonScratchRegQ, neonScratchReg);
		VCVT_V(F_32 | I_UNSIGNED, neonScratchRegQ, neonScratchRegQ);

		VMUL_V(F_32, Q3, Q3, Q5);

		write_morph_sum(n);
	}

	/* Overwrite A with 255.0f. */
	VMOV(S11, tempReg3);

	Jit_WriteMorphColor(dec_->decFmt.c0off, false);
}

/* First is the left shift, second is the right shift (against walls, to get the RGBA values.) */
static MEM_ALIGNED16(const s16, color5551Shift[2][4]) = { { 11, 6, 1, 0 }, { -11, -11, -11, -15 } };
static MEM_ALIGNED16(const float, byColor5551[4]) = { 255.0f / 31.0f, 255.0f / 31.0f, 255.0f / 31.0f, 255.0f / 1.0f };

static void Jit_Color5551Morph(void)
{
	int n;

	ADDI2R(tempReg1, srcReg, dec_->coloff, scratchReg);
	MOVP2R(tempReg2, &gstate_c.morphWeights[0]);

	MOVP2R(scratchReg, color5551Shift);
	MOVP2R(scratchReg2, byColor5551);
	VLD1(I_16, D8, scratchReg, 2, ALIGN_128, R_PC);
	VLD1(F_32, D10, scratchReg2, 2, ALIGN_128, R_PC);

	for (n = 0; n < dec_->morphcount; ++n)
	{
		VLD1_all_lanes(I_16, neonScratchReg, tempReg1, true, R_PC);
		VLD1_all_lanes(F_32, Q3, tempReg2, true, REG_UPDATE);

		VSHL_R(I_16 | I_UNSIGNED, neonScratchReg, neonScratchReg, D8);
		VSHL_R(I_16 | I_UNSIGNED, neonScratchReg, neonScratchReg, D9);
		ADDI2R(tempReg1, tempReg1, dec_->onesize_, scratchReg);
		VMOVL(I_16 | I_UNSIGNED, neonScratchRegQ, neonScratchReg);
		VCVT_V(F_32 | I_UNSIGNED, neonScratchRegQ, neonScratchRegQ);

		VMUL_V(F_32, Q3, Q3, Q5);

		write_morph_sum(n);
	}

	Jit_WriteMorphColor(dec_->decFmt.c0off, true);
}

static void Jit_NormalS8(void)
{
	LDRB(tempReg1, srcReg, dec_->nrmoff);
	LDRB(tempReg2, srcReg, dec_->nrmoff + 1);
	LDRB(tempReg3, srcReg, dec_->nrmoff + 2);
	ORR(tempReg1, tempReg1, SHIFT(tempReg2, ST_LSL, 8));
	ORR(tempReg1, tempReg1, SHIFT(tempReg3, ST_LSL, 16));
	STR(tempReg1, dstReg, dec_->decFmt.nrmoff);

	/* Copy 3 bytes and then a zero. Might as well copy four.
	 * LDR(tempReg1, srcReg, dec_->nrmoff);
	 * ANDI2R(tempReg1, tempReg1, 0x00FFFFFF, scratchReg);
	 * STR(tempReg1, dstReg, dec_->decFmt.nrmoff); */
}

/* Copy 6 bytes and then 2 zeroes. */
static void Jit_NormalS16(void)
{
	LDRH(tempReg1, srcReg, dec_->nrmoff);
	LDRH(tempReg2, srcReg, dec_->nrmoff + 2);
	LDRH(tempReg3, srcReg, dec_->nrmoff + 4);
	ORR(tempReg1, tempReg1, SHIFT(tempReg2, ST_LSL, 16));
	STR(tempReg1, dstReg, dec_->decFmt.nrmoff);
	STR(tempReg3, dstReg, dec_->decFmt.nrmoff + 4);
}

static void Jit_NormalFloat(void)
{
	ADD(scratchReg, srcReg, IMM(dec_->nrmoff));
	LDMIA(scratchReg, false, 1 << tempReg1 | 1 << tempReg2 | 1 << tempReg3);
	ADD(scratchReg, dstReg, IMM(dec_->decFmt.nrmoff));
	STMIA(scratchReg, false, 1 << tempReg1 | 1 << tempReg2 | 1 << tempReg3);
}

static void Jit_PosS8Through(void)
{

	/* 8-bit positions in throughmode always decode to 0, depth included. */
	VEOR(neonScratchReg, neonScratchReg, neonScratchReg);
	VEOR(neonScratchReg2, neonScratchReg, neonScratchReg);
	ADD(scratchReg, dstReg, IMM(dec_->decFmt.posoff));
	VST1(F_32, neonScratchReg, scratchReg, 2, ALIGN_NONE, R_PC);
}

/* Through expands into floats, always. Might want to look at changing this. */
static void Jit_PosS16Through(void)
{

	LDRSH(tempReg1, srcReg, dec_->posoff);
	LDRSH(tempReg2, srcReg, dec_->posoff + 2);
	LDRH(tempReg3, srcReg, dec_->posoff + 4);
	ADD(scratchReg, dstReg, IMM(dec_->decFmt.posoff));
	VMOV_R(neonScratchReg, tempReg1, tempReg2);
	VMOV_R(neonScratchReg2, tempReg3, tempReg3);
	VCVT_V(F_32 | I_SIGNED, neonScratchRegQ, neonScratchRegQ);
	VST1(F_32, neonScratchReg, scratchReg, 2, ALIGN_NONE, R_PC);
}

static void Jit_PosFloatThrough(void)
{
	LDR(tempReg1, srcReg, dec_->posoff);
	LDR(tempReg2, srcReg, dec_->posoff + 4);
	STR(tempReg1, dstReg, dec_->decFmt.posoff);
	STR(tempReg2, dstReg, dec_->decFmt.posoff + 4);

	/* Z is an integer, which saturates to 16 bits. */
	ADD(scratchReg, srcReg, IMM(dec_->posoff + 8));
	VLD1_lane(F_32, neonScratchReg, scratchReg, 0, true, R_PC);
	VCVT_V(I_32 | I_UNSIGNED, neonScratchReg, neonScratchReg);
	VQMOVN(I_32 | I_UNSIGNED, neonScratchReg, neonScratchRegQ);
	VMOVL(I_16 | I_UNSIGNED, neonScratchRegQ, neonScratchReg);
	VCVT_V(F_32 | I_UNSIGNED, neonScratchReg, neonScratchReg);
	ADD(scratchReg, dstReg, IMM(dec_->decFmt.posoff + 8));
	VST1_lane(F_32, neonScratchReg, scratchReg, 0, true, R_PC);
}

static void Jit_PosS8(void)
{
	Jit_AnyS8ToFloat(dec_->posoff);

	ADD(scratchReg, dstReg, IMM(dec_->decFmt.posoff));
	VST1(F_32, srcNEON, scratchReg, 2, ALIGN_NONE, R_PC);
}

static void Jit_PosS16(void)
{
	Jit_AnyS16ToFloat(dec_->posoff);

	ADD(scratchReg, dstReg, IMM(dec_->decFmt.posoff));
	VST1(F_32, srcNEON, scratchReg, 2, ALIGN_NONE, R_PC);
}

/* Clean NaNs and Infs from position floats */
static void Jit_PosFloat(void)
{
	ADD(scratchReg, srcReg, IMM(dec_->posoff));
	/* Load the 3 floats (12 bytes) into srcNEON (Q2) */
	VLD1(F_32, srcNEON, scratchReg, 2, ALIGN_NONE, R_PC);

	/* Efficient NaN/Inf detection: shift left by 1 to remove sign bit, then check if < 0xFF000000
	 * Finite numbers: exponent < 0xFF, so (value << 1) < 0xFF000000
	 * NaN or Inf: exponent == 0xFF, so (value << 1) >= 0xFF000000 */

	/* Shift left by 1 into neonScratchRegQ (Q1), treating srcNEON as integer bits */
	VSHL_V(I_32, neonScratchRegQ, srcNEON, 1);

	/* Create the comparison value 0xFF000000 in Q4 (available, used when skinning but we're not skinning if we're in PosFloat) */
	MOVI2R(scratchReg, 0xFF000000);
	VDUP(I_32, Q4, scratchReg);

	/* Compare unsigned: finite_mask = (abs_shifted < inf_shifted)
	 * Result in neonScratchRegQ (Q1): all-1s where finite, all-0s where NaN/Inf */
	VCLT_V(I_32 | I_UNSIGNED, neonScratchRegQ, neonScratchRegQ, Q4);

	/* AND with the mask to zero out NaN/Inf values, keep finite values */
	VAND(srcNEON, srcNEON, neonScratchRegQ);

	/* Store the cleaned result */
	ADD(scratchReg, dstReg, IMM(dec_->decFmt.posoff));
	VST1(F_32, srcNEON, scratchReg, 2, ALIGN_NONE, R_PC);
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
	ADD(tempReg1, srcReg, IMM(dec_->nrmoff));
	VLD1(F_32, srcNEON, tempReg1, 2, ALIGN_NONE, R_PC);
	Jit_WriteMatrixMul(dec_->decFmt.nrmoff, false);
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
	ADD(tempReg1, srcReg, IMM(dec_->posoff));
	VLD1(F_32, srcNEON, tempReg1, 2, ALIGN_NONE, R_PC);
	Jit_WriteMatrixMul(dec_->decFmt.posoff, true);
}

static void Jit_AnyS8Morph(int srcoff, int dstoff)
{
	int n;

	ADDI2R(tempReg1, srcReg, srcoff, scratchReg);
	MOVP2R(tempReg2, &gstate_c.morphWeights[0]);

	MOVI2FR(scratchReg2, by128, false);
	VDUP(I_32, Q5, scratchReg2);

	for (n = 0; n < dec_->morphcount; ++n)
	{
		VLD1_lane(I_32, neonScratchReg, tempReg1, 0, false, R_PC);
		VLD1_all_lanes(F_32, Q3, tempReg2, true, REG_UPDATE);

		ADDI2R(tempReg1, tempReg1, dec_->onesize_, scratchReg);
		VMOVL(I_8 | I_SIGNED, neonScratchRegQ, neonScratchReg);
		VMOVL(I_16 | I_SIGNED, neonScratchRegQ, neonScratchReg);
		VCVT_V(F_32 | I_SIGNED, neonScratchRegQ, neonScratchRegQ);

		VMUL_V(F_32, Q3, Q3, Q5);

		write_morph_sum(n);
	}

	ADDI2R(tempReg1, dstReg, dstoff, scratchReg);
	/* TODO: Is it okay that we're over-writing by 4 bytes?  Probably... */
	VSTMIA(tempReg1, false, D4, 2);
}

static void Jit_AnyS16Morph(int srcoff, int dstoff)
{
	int n;

	ADDI2R(tempReg1, srcReg, srcoff, scratchReg);
	MOVP2R(tempReg2, &gstate_c.morphWeights[0]);

	MOVI2FR(scratchReg, by32768, false);
	VDUP(I_32, Q5, scratchReg);

	for (n = 0; n < dec_->morphcount; ++n)
	{
		VLD1(I_32, neonScratchReg, tempReg1, 1, ALIGN_NONE, R_PC);
		VLD1_all_lanes(F_32, Q3, tempReg2, true, REG_UPDATE);

		ADDI2R(tempReg1, tempReg1, dec_->onesize_, scratchReg);
		VMOVL(I_16 | I_SIGNED, neonScratchRegQ, neonScratchReg);
		VCVT_V(F_32 | I_SIGNED, neonScratchRegQ, neonScratchRegQ);

		VMUL_V(F_32, Q3, Q3, Q5);

		write_morph_sum(n);
	}

	ADDI2R(tempReg1, dstReg, dstoff, scratchReg);
	/* TODO: Is it okay that we're over-writing by 4 bytes?  Probably... */
	VSTMIA(tempReg1, false, D4, 2);
}

static void Jit_AnyFloatMorph(int srcoff, int dstoff)
{
	int n;

	ADDI2R(tempReg1, srcReg, srcoff, scratchReg);
	MOVP2R(tempReg2, &gstate_c.morphWeights[0]);

	for (n = 0; n < dec_->morphcount; ++n)
	{
		/* Load an extra float to stay in NEON mode. */
		VLD1(F_32, neonScratchRegQ, tempReg1, 2, ALIGN_NONE, R_PC);
		VLD1_all_lanes(F_32, Q3, tempReg2, true, REG_UPDATE);
		ADDI2R(tempReg1, tempReg1, dec_->onesize_, scratchReg);

		write_morph_sum(n);
	}

	ADDI2R(tempReg1, dstReg, dstoff, scratchReg);
	/* TODO: Is it okay that we're over-writing by 4 bytes?  Probably... */
	VSTMIA(tempReg1, false, D4, 2);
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

static bool compile_step(StepFunction step)
{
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
		JIT(TcFloatThrough)
		JIT(TcU16ThroughToFloat)
		JIT(NormalS8)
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
	size_t i;

	for (i = 0; i < sizeof(steps) / sizeof(steps[0]); i++)
	{
		if (steps[i].func == step)
		{
			steps[i].compile();
			return true;
		}
	}
	return false;
}

/* What the caller needs again, of those that are used */
#define SAVED_REGS (1 << R4 | 1 << R5 | 1 << R6 | 1 << R7 | 1 << R8)

JittedVertexDecoder vertex_jit_compile(const VertexDecoder *dec, s32 *jittedSize)
{
	int i;
	bool saveQ4;
	const u8 *start;
	bool prescaleStep;
	const u8 *loopStart;

	dec_ = dec;
	code_space_begin(&space, 4096);
	start = AlignCode16();

	prescaleStep = false;

	/* Look for prescaled texcoord steps */
	for (i = 0; i < dec->numSteps_; i++)
		if (dec->steps_[i] == Step_TcU8Prescale ||
			dec->steps_[i] == Step_TcU16Prescale ||
			dec->steps_[i] == Step_TcFloatPrescale)
			prescaleStep = true;

	/* Q4 to Q7 are only used with weights and morph targets, and to
	 * clean the floats of a position. */
	saveQ4 = dec->skinInDecode || dec->morphcount > 1 || dec->pos == 3;
	PUSH(SAVED_REGS | 1 << R_LR);
	if (saveQ4)
		VPUSH(D8, 8);

	/* Keep the scale/offset in a few fp registers if we need it. */
	if (prescaleStep)
	{
		VLD1(F_32, neonUVScaleReg, R3, 2, ALIGN_NONE, R_PC);
		if ((dec->fmt_ & GE_VTYPE_TC_MASK) == GE_VTYPE_TC_8BIT)
		{
			VMOV_I(neonScratchReg, by128);
			VMUL_V(F_32, neonUVScaleReg, neonUVScaleReg, neonScratchReg);
		}
		else if ((dec->fmt_ & GE_VTYPE_TC_MASK) == GE_VTYPE_TC_16BIT)
		{
			VMOV_I(neonScratchReg, by32768);
			VMUL_V(F_32, neonUVScaleReg, neonUVScaleReg, neonScratchReg);
		}
	}

	/* Add code to convert matrices to 4x4.
	 * Later we might want to do this when the matrices are loaded instead. */
	if (dec->skinInDecode)
	{
		/* Copying from R3 to R4 */
		MOVP2R(R3, gstate.boneMatrix);
		MOVP2R(R4, bones);
		MOVP2R(R5, boneMask);
		VLD1(F_32, Q3, R5, 2, ALIGN_128, R_PC);
		for (i = 0; i < dec->nweights; i++)
		{
			VLD1(F_32, Q4, R3, 2, ALIGN_NONE, R_PC); /* Load 128 bits even though we just want 96 */
			VMUL_V(F_32, Q4, Q4, Q3);
			ADD(R3, R3, IMM(12));
			VLD1(F_32, Q5, R3, 2, ALIGN_NONE, R_PC);
			VMUL_V(F_32, Q5, Q5, Q3);
			ADD(R3, R3, IMM(12));
			VLD1(F_32, Q6, R3, 2, ALIGN_NONE, R_PC);
			VMUL_V(F_32, Q6, Q6, Q3);
			ADD(R3, R3, IMM(12));
			VLD1(F_32, Q7, R3, 2, ALIGN_NONE, R_PC);
			VMUL_V(F_32, Q7, Q7, Q3);
			ADD(R3, R3, IMM(12));
			/* First two matrices are in registers. */
			if (i == 0)
			{
				VMOV(Q8, Q4);
				VMOV(Q9, Q5);
				VMOV(Q10, Q6);
				VMOV(Q11, Q7);
				ADD(R4, R4, IMM(16 * 4));
			}
			else if (i == 1)
			{
				VMOV(Q12, Q4);
				VMOV(Q13, Q5);
				VMOV(Q14, Q6);
				VMOV(Q15, Q7);
				ADD(R4, R4, IMM(16 * 4));
			}
			else
			{
				VST1(F_32, Q4, R4, 2, ALIGN_128, REG_UPDATE);
				VST1(F_32, Q5, R4, 2, ALIGN_128, REG_UPDATE);
				VST1(F_32, Q6, R4, 2, ALIGN_128, REG_UPDATE);
				VST1(F_32, Q7, R4, 2, ALIGN_128, REG_UPDATE);
			}
		}
	}

	if (dec->col)
	{
		/* Or LDB and skip the conditional?  This is probably cheaper. */
		MOV(fullAlphaReg, IMM(0xFF));
	}

	loopStart = NopAlignCode16();
	/* Preload data cache ahead of reading. This offset seems pretty good. */
	PLD(srcReg, 64);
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

	ADDI2R(srcReg, srcReg, dec->size, scratchReg);
	ADDI2R(dstReg, dstReg, dec->decFmt.stride, scratchReg);
	SUBS(counterReg, counterReg, IMM(1));
	B_CC_TO(CC_NEQ, loopStart);

	if (dec->col)
	{
		MOVP2R(tempReg1, &gstate_c.vertexFullAlpha);
		CMP(fullAlphaReg, IMM(0));
		SetCC(CC_EQ);
		STRB(fullAlphaReg, tempReg1, 0);
		SetCC(CC_AL);
	}

	if (saveQ4)
		VPOP(D8, 8);
	POP(SAVED_REGS | 1 << R_PC);

	FlushIcacheSection(start, code_ptr);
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
	code_space_clear(&space, 0, 0xE1200070);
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
