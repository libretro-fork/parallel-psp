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

#if PPSSPP_ARCH(ARM64)

#include <stddef.h>

#include "Common/Arm64Emitter.h"
#include "Common/CodeSpace.h"
#include "Common/LogC.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/GPUState.h"

static code_space_t space;
/* What is compiled */
static const VertexDecoder *dec_;

/* The first four are kept in registers. */
static MEM_ALIGNED16(float, bones[16 * 8]);

/* Pointers, X regs (X0 - X17 safe to use.) */
#define srcReg X0
#define dstReg X1

#define counterReg W2

#define tempReg1 W3
#define tempRegPtr X3
#define tempReg2 W4
#define tempReg3 W5
#define scratchReg W6
#define scratchReg64 X6
#define alphaNonFullReg W12
#define boundsMinUReg W13
#define boundsMinVReg W14
#define boundsMaxUReg W15
#define boundsMaxVReg W16

#define neonScratchRegD D2
#define neonScratchRegQ Q2
#define neonScratchReg2D D3
#define neonScratchReg2Q Q3

#define neonUVScaleReg D0
#define neonUVOffsetReg D1

#define srcD D2
#define srcQ Q2

#define accNEON Q9

static const u8 neonWeightRegsQ[2] = { Q3, Q2 }; /* reverse order to prevent clash with neonScratchReg in Jit_WeightsU*Skin. */

/* Q4-Q7 is the generated matrix that we multiply things by.
 * Q8,Q9 are accumulators/scratch for matrix mul.
 * Q10, Q11 are more scratch for matrix mul.
 * Q16+ are free-for-all for matrices. In 16 registers, we can fit 4 4x4 matrices. */

static void Jit_AnyS8ToFloat(int srcoff)
{
	LDUR_F(32, S2, srcReg, srcoff);
	SXTL(8, srcD, S2);
	SXTL(16, srcQ, srcD);
	SCVTF_V(32, srcQ, srcQ, 7);
}

static void Jit_AnyS16ToFloat(int srcoff)
{
	LDUR_F(64, S2, srcReg, srcoff);
	SXTL(16, srcQ, srcD);
	SCVTF_V(32, srcQ, srcQ, 15);
}

static void Jit_WriteMatrixMul(int outOff, bool pos)
{
	/* Multiply srcQ with the matrix sitting in Q4-Q7. */
	FMUL_E(accNEON, Q4, srcQ, 0);
	FMLA_E(accNEON, Q5, srcQ, 1);
	FMLA_E(accNEON, Q6, srcQ, 2);
	if (pos)
		FADD_V(32, accNEON, accNEON, Q7);
	STUR_F(128, accNEON, dstReg, outOff);
}

static void Jit_ApplyWeights(void)
{
	int i;

	/* We construct a matrix in Q4-Q7 */
	if (dec_->nweights > 4)
		MOVP2R(scratchReg64, bones + 16 * 4);
	for (i = 0; i < dec_->nweights; i++)
	{
		switch (i)
		{
		case 0:
			FMUL_E(Q4, Q16, neonWeightRegsQ[0], 0);
			FMUL_E(Q5, Q17, neonWeightRegsQ[0], 0);
			FMUL_E(Q6, Q18, neonWeightRegsQ[0], 0);
			FMUL_E(Q7, Q19, neonWeightRegsQ[0], 0);
			break;
		case 1:
			FMLA_E(Q4, Q20, neonWeightRegsQ[0], 1);
			FMLA_E(Q5, Q21, neonWeightRegsQ[0], 1);
			FMLA_E(Q6, Q22, neonWeightRegsQ[0], 1);
			FMLA_E(Q7, Q23, neonWeightRegsQ[0], 1);
			break;
		case 2:
			FMLA_E(Q4, Q24, neonWeightRegsQ[0], 2);
			FMLA_E(Q5, Q25, neonWeightRegsQ[0], 2);
			FMLA_E(Q6, Q26, neonWeightRegsQ[0], 2);
			FMLA_E(Q7, Q27, neonWeightRegsQ[0], 2);
			break;
		case 3:
			FMLA_E(Q4, Q28, neonWeightRegsQ[0], 3);
			FMLA_E(Q5, Q29, neonWeightRegsQ[0], 3);
			FMLA_E(Q6, Q30, neonWeightRegsQ[0], 3);
			FMLA_E(Q7, Q31, neonWeightRegsQ[0], 3);
			break;
		default:
			/* Matrices 4+ need to be loaded from memory. */
			LD1(32, 4, Q8, scratchReg64);
			FMLA_E(Q4, Q8, neonWeightRegsQ[i >> 2], i & 3);
			FMLA_E(Q5, Q9, neonWeightRegsQ[i >> 2], i & 3);
			FMLA_E(Q6, Q10, neonWeightRegsQ[i >> 2], i & 3);
			FMLA_E(Q7, Q11, neonWeightRegsQ[i >> 2], i & 3);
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
		LDR_F(8, INDEX_UNSIGNED, neonScratchRegD, srcReg, 0);
		break;
	case 2:
		LDR_F(16, INDEX_UNSIGNED, neonScratchRegD, srcReg, 0);
		break;
	default:
		/* For 3, we over read, for over 4, we read more later. */
		LDR_F(32, INDEX_UNSIGNED, neonScratchRegD, srcReg, 0);
		break;
	}

	UXTL(8, neonScratchRegQ, neonScratchRegD);
	UXTL(16, neonScratchRegQ, neonScratchRegD);
	UCVTF_V(32, neonWeightRegsQ[0], neonScratchRegQ, 7);

	if (dec_->nweights > 4)
	{
		switch (dec_->nweights)
		{
		case 5:
			LDR_F(8, INDEX_UNSIGNED, neonScratchRegD, srcReg, 4);
			break;
		case 6:
			LDR_F(16, INDEX_UNSIGNED, neonScratchRegD, srcReg, 4);
			break;
		case 7:
		case 8:
			LDR_F(32, INDEX_UNSIGNED, neonScratchRegD, srcReg, 4);
			break;
		}
		UXTL(8, neonScratchRegQ, neonScratchRegD);
		UXTL(16, neonScratchRegQ, neonScratchRegD);
		UCVTF_V(32, neonWeightRegsQ[1], neonScratchRegQ, 7);
	}
	Jit_ApplyWeights();
}

static void Jit_WeightsU16Skin(void)
{
	switch (dec_->nweights)
	{
	case 1:
		LDR_F(16, INDEX_UNSIGNED, neonScratchRegD, srcReg, 0);
		break;
	case 2:
		LDR_F(32, INDEX_UNSIGNED, neonScratchRegD, srcReg, 0);
		break;
	default:
		/* For 3, we over read, for over 4, we read more later. */
		LDR_F(64, INDEX_UNSIGNED, neonScratchRegD, srcReg, 0);
		break;
	}
	UXTL(16, neonScratchRegQ, neonScratchRegD);
	UCVTF_V(32, neonWeightRegsQ[0], neonScratchRegQ, 15);

	if (dec_->nweights > 4)
	{
		switch (dec_->nweights)
		{
		case 5:
			LDR_F(16, INDEX_UNSIGNED, neonScratchRegD, srcReg, 8);
			break;
		case 6:
			LDR_F(32, INDEX_UNSIGNED, neonScratchRegD, srcReg, 8);
			break;
		case 7:
		case 8:
			LDR_F(64, INDEX_UNSIGNED, neonScratchRegD, srcReg, 8);
			break;
		}
		UXTL(16, neonScratchRegQ, neonScratchRegD);
		UCVTF_V(32, neonWeightRegsQ[1], neonScratchRegQ, 15);
	}
	Jit_ApplyWeights();
}

static void Jit_WeightsFloatSkin(void)
{
	switch (dec_->nweights)
	{
	case 1:
		LDR_F(32, INDEX_UNSIGNED, neonWeightRegsQ[0], srcReg, 0);
		break;
	case 2:
		LDR_F(64, INDEX_UNSIGNED, neonWeightRegsQ[0], srcReg, 0);
		break;
	case 3:
	case 4:
		LDR_F(128, INDEX_UNSIGNED, neonWeightRegsQ[0], srcReg, 0);
		break;

	case 5:
		LDR_F(128, INDEX_UNSIGNED, neonWeightRegsQ[0], srcReg, 0);
		LDR_F(32, INDEX_UNSIGNED, neonWeightRegsQ[1], srcReg, 16);
		break;
	case 6:
		LDR_F(128, INDEX_UNSIGNED, neonWeightRegsQ[0], srcReg, 0);
		LDR_F(64, INDEX_UNSIGNED, neonWeightRegsQ[1], srcReg, 16);
		break;
	case 7:
	case 8:
		LDP_F(128, INDEX_SIGNED, neonWeightRegsQ[0], neonWeightRegsQ[1], srcReg, 0);
		break;
	}
	Jit_ApplyWeights();
}

static void Jit_Color8888(void)
{
	LDR(INDEX_UNSIGNED, tempReg1, srcReg, dec_->coloff);

	/* Or any non-set bits into alphaNonFullReg.  This way it's non-zero if not full. */
	ORN_S(alphaNonFullReg, alphaNonFullReg, tempReg1, ST_ASR, 24);

	STR(INDEX_UNSIGNED, tempReg1, dstReg, dec_->decFmt.c0off);
}

static void Jit_Color4444(void)
{
	LDRH(INDEX_UNSIGNED, tempReg1, srcReg, dec_->coloff);

	/* Spread out the components. */
	ANDI2R(tempReg2, tempReg1, 0x000F, scratchReg);
	ANDI2R(tempReg3, tempReg1, 0x00F0, scratchReg);
	ORR_S(tempReg2, tempReg2, tempReg3, ST_LSL, 4);
	ANDI2R(tempReg3, tempReg1, 0x0F00, scratchReg);
	ORR_S(tempReg2, tempReg2, tempReg3, ST_LSL, 8);
	ANDI2R(tempReg3, tempReg1, 0xF000, scratchReg);
	ORR_S(tempReg2, tempReg2, tempReg3, ST_LSL, 12);

	/* And expand to 8 bits. */
	ORR_S(tempReg1, tempReg2, tempReg2, ST_LSL, 4);

	/* Or any non-set bits into alphaNonFullReg.  This way it's non-zero if not full. */
	ORN_S(alphaNonFullReg, alphaNonFullReg, tempReg1, ST_ASR, 24);

	STR(INDEX_UNSIGNED, tempReg1, dstReg, dec_->decFmt.c0off);
}

static void Jit_Color565(void)
{
	LDRH(INDEX_UNSIGNED, tempReg1, srcReg, dec_->coloff);

	/* Spread out R and B first.  This puts them in 0x001F001F. */
	ANDI2R(tempReg2, tempReg1, 0x001F, scratchReg);
	ANDI2R(tempReg3, tempReg1, 0xF800, scratchReg);
	ORR_S(tempReg2, tempReg2, tempReg3, ST_LSL, 5);

	/* Expand 5 -> 8. */
	LSL(tempReg3, tempReg2, 3);
	ORR_S(tempReg2, tempReg3, tempReg2, ST_LSR, 2);
	ANDI2R(tempReg2, tempReg2, 0xFFFF00FF, scratchReg);

	/* Now finally G.  We start by shoving it into a wall. */
	LSR(tempReg1, tempReg1, 5);
	ANDI2R(tempReg1, tempReg1, 0x003F, scratchReg);
	LSL(tempReg3, tempReg1, 2);
	/* Don't worry, shifts into a wall. */
	ORR_S(tempReg3, tempReg3, tempReg1, ST_LSR, 4);
	ORR_S(tempReg2, tempReg2, tempReg3, ST_LSL, 8);

	/* Add in full alpha.  No need to update alphaNonFullReg. */
	ORRI2R(tempReg1, tempReg2, 0xFF000000, scratchReg);

	STR(INDEX_UNSIGNED, tempReg1, dstReg, dec_->decFmt.c0off);
}

static void Jit_Color5551(void)
{
	LDRSH(INDEX_UNSIGNED, tempReg1, srcReg, dec_->coloff);

	ANDI2R(tempReg2, tempReg1, 0x001F, scratchReg);
	ANDI2R(tempReg3, tempReg1, 0x03E0, scratchReg);
	ORR_S(tempReg2, tempReg2, tempReg3, ST_LSL, 3);
	ANDI2R(tempReg3, tempReg1, 0x7C00, scratchReg);
	ORR_S(tempReg2, tempReg2, tempReg3, ST_LSL, 6);

	/* Expand 5 -> 8. */
	LSR(tempReg3, tempReg2, 2);
	/* Clean up the bits that were shifted right. */
	ANDI2R(tempReg3, tempReg3, ~0x000000F8, INVALID_REG);
	ANDI2R(tempReg3, tempReg3, ~0x0000F800, INVALID_REG);
	ORR_S(tempReg2, tempReg3, tempReg2, ST_LSL, 3);

	/* Now we just need alpha.  Since we loaded as signed, it'll be extended. */
	ANDI2R(tempReg1, tempReg1, 0xFF000000, scratchReg);
	ORR(tempReg2, tempReg2, tempReg1);

	/* Or any non-set bits into alphaNonFullReg.  This way it's non-zero if not full. */
	ORN_S(alphaNonFullReg, alphaNonFullReg, tempReg1, ST_ASR, 24);

	STR(INDEX_UNSIGNED, tempReg2, dstReg, dec_->decFmt.c0off);
}

static void UpdateSide(ARM64Reg src, CCFlags cc, ARM64Reg dst)
{
	CMP(src, dst);
	CSEL(dst, src, dst, cc);
}

static void Jit_TcU16ThroughToFloat(void)
{
	LDRH(INDEX_UNSIGNED, tempReg1, srcReg, dec_->tcoff);
	LDRH(INDEX_UNSIGNED, tempReg2, srcReg, dec_->tcoff + 2);

	UpdateSide(tempReg1, CC_LT, boundsMinUReg);
	UpdateSide(tempReg1, CC_GT, boundsMaxUReg);
	UpdateSide(tempReg2, CC_LT, boundsMinVReg);
	UpdateSide(tempReg2, CC_GT, boundsMaxVReg);

	LDUR_F(32, neonScratchRegD, srcReg, dec_->tcoff);
	UXTL(16, neonScratchRegQ, neonScratchRegD); /* Widen to 32-bit */
	UCVTF_V(32, neonScratchRegD, neonScratchRegD, 0);
	STUR_F(64, neonScratchRegD, dstReg, dec_->decFmt.uvoff);
}

static void Jit_TcFloatThrough(void)
{
	LDP(INDEX_SIGNED, tempReg1, tempReg2, srcReg, dec_->tcoff);
	STP(INDEX_SIGNED, tempReg1, tempReg2, dstReg, dec_->decFmt.uvoff);
}

static void Jit_TcFloat(void)
{
	LDP(INDEX_SIGNED, tempReg1, tempReg2, srcReg, dec_->tcoff);
	STP(INDEX_SIGNED, tempReg1, tempReg2, dstReg, dec_->decFmt.uvoff);
}

static void Jit_TcU8Prescale(void)
{
	LDUR_F(16, neonScratchReg2D, srcReg, dec_->tcoff);
	UXTL(8, neonScratchReg2Q, neonScratchReg2D); /* Widen to 16-bit */
	UXTL(16, neonScratchReg2Q, neonScratchReg2D); /* Widen to 32-bit */
	UCVTF_V(32, neonScratchReg2D, neonScratchReg2D, 7);
	MOV_V(neonScratchRegD, neonUVOffsetReg);
	FMLA_V(32, neonScratchRegD, neonScratchReg2D, neonUVScaleReg);
	STUR_F(64, neonScratchRegD, dstReg, dec_->decFmt.uvoff);
}

static void Jit_TcU8ToFloat(void)
{
	LDUR_F(16, neonScratchRegD, srcReg, dec_->tcoff);
	UXTL(8, neonScratchRegQ, neonScratchRegD); /* Widen to 16-bit */
	UXTL(16, neonScratchRegQ, neonScratchRegD); /* Widen to 32-bit */
	UCVTF_V(32, neonScratchRegD, neonScratchRegD, 7);
	STUR_F(64, neonScratchRegD, dstReg, dec_->decFmt.uvoff);
}

static void Jit_TcU16Prescale(void)
{
	LDUR_F(32, neonScratchReg2D, srcReg, dec_->tcoff);
	UXTL(16, neonScratchReg2Q, neonScratchReg2D); /* Widen to 32-bit */
	UCVTF_V(32, neonScratchReg2D, neonScratchReg2D, 15);
	MOV_V(neonScratchRegD, neonUVOffsetReg);
	FMLA_V(32, neonScratchRegD, neonScratchReg2D, neonUVScaleReg);
	STUR_F(64, neonScratchRegD, dstReg, dec_->decFmt.uvoff);
}

static void Jit_TcU16ToFloat(void)
{
	LDUR_F(32, neonScratchRegD, srcReg, dec_->tcoff);
	UXTL(16, neonScratchRegQ, neonScratchRegD); /* Widen to 32-bit */
	UCVTF_V(32, neonScratchRegD, neonScratchRegD, 15);
	STUR_F(64, neonScratchRegD, dstReg, dec_->decFmt.uvoff);
}

static void Jit_TcFloatPrescale(void)
{
	LDUR_F(64, neonScratchReg2D, srcReg, dec_->tcoff);
	MOV_V(neonScratchRegD, neonUVOffsetReg);
	FMLA_V(32, neonScratchRegD, neonScratchReg2D, neonUVScaleReg);
	STUR_F(64, neonScratchRegD, dstReg, dec_->decFmt.uvoff);
}

static void Jit_PosS8(void)
{
	Jit_AnyS8ToFloat(dec_->posoff);
	STUR_F(128, srcQ, dstReg, dec_->decFmt.posoff);
}

static void Jit_PosS16(void)
{
	Jit_AnyS16ToFloat(dec_->posoff);
	STUR_F(128, srcQ, dstReg, dec_->decFmt.posoff);
}

static void Jit_PosFloat(void)
{
	/* Load the 3 floats (12 bytes) into neonScratchRegQ (Q2) */
	LDUR_F(128, neonScratchRegQ, srcReg, dec_->posoff);
	/* Check for NaN: compare each element with itself; NaN != NaN, so comparison produces 0 for NaNs */
	FCMEQ_V(32, neonScratchReg2Q, neonScratchRegQ, neonScratchRegQ);
	/* Now neonScratchReg2Q contains all 1s for non-NaN values, all 0s for NaN values
	 * AND with the original to zero out NaNs */
	AND_V(neonScratchRegQ, neonScratchRegQ, neonScratchReg2Q);
	/* Now handle infinities by clamping
	 * Load FLT_MAX into neonScratchReg2Q (Q3)
	 * which is the negation of 0xFF7FFFFF. */
	MVNI(neonScratchReg2Q, 0x80, 16);
	FNEG_V(32, neonScratchReg2Q, neonScratchReg2Q);
	/* Clamp to FLT_MAX (handles +Inf and values > FLT_MAX) */
	FMINNM_V(32, neonScratchRegQ, neonScratchRegQ, neonScratchReg2Q);
	/* Negate to get -FLT_MAX */
	FNEG_V(32, neonScratchReg2Q, neonScratchReg2Q);
	/* Clamp to -FLT_MAX (handles -Inf and values < -FLT_MAX) */
	FMAXNM_V(32, neonScratchRegQ, neonScratchRegQ, neonScratchReg2Q);
	/* Store the cleaned result */
	STUR_F(128, neonScratchRegQ, dstReg, dec_->decFmt.posoff);
}

static void Jit_PosS8Through(void)
{
	/* 8-bit positions in throughmode always decode to 0, depth included. */
	STR(INDEX_UNSIGNED, WZR, dstReg, dec_->decFmt.posoff);
	STR(INDEX_UNSIGNED, WZR, dstReg, dec_->decFmt.posoff + 4);
	STR(INDEX_UNSIGNED, WZR, dstReg, dec_->decFmt.posoff + 8);
}

static void Jit_PosS16Through(void)
{
	/* Start with X and Y (which is signed.) */
	LDUR_F(32, S2, srcReg, dec_->posoff);
	SXTL(16, srcD, S2);
	SCVTF_V(32, srcD, srcD, 0);
	STUR_F(64, S2, dstReg, dec_->decFmt.posoff);
	/* Now load in Z (which is unsigned.) */
	LDR_F(16, INDEX_UNSIGNED, S3, srcReg, dec_->posoff + 4);
	SCVTF(S3, S3);
	STR_F(32, INDEX_UNSIGNED, S3, dstReg, dec_->decFmt.posoff + 8);
}

static void Jit_PosFloatThrough(void)
{
	/* TODO: Should probably clean out infs just like in Jit_PosFloat... */

	/* Instead of just copying 12 bytes, we copy 8 and clamp Z. */
	if ((dec_->posoff & 7) == 0 && (dec_->decFmt.posoff & 7) == 0)
	{
		LDR(INDEX_UNSIGNED, EncodeRegTo64(tempReg1), srcReg, dec_->posoff);
		STR(INDEX_UNSIGNED, EncodeRegTo64(tempReg1), dstReg, dec_->decFmt.posoff);
	}
	else
	{
		LDP(INDEX_SIGNED, tempReg1, tempReg2, srcReg, dec_->posoff);
		STP(INDEX_SIGNED, tempReg1, tempReg2, dstReg, dec_->decFmt.posoff);
	}

	LDUR_F(32, neonScratchRegD, srcReg, dec_->posoff + 8);
	FCVTZU_V(32, neonScratchRegD, neonScratchRegD);
	/* Narrow to 16 bit, saturating meanwhile. */
	UQXTN(16, neonScratchRegD, neonScratchRegD);
	UXTL(16, neonScratchRegD, neonScratchRegD);
	UCVTF_V(32, neonScratchRegD, neonScratchRegD, 0);
	STUR_F(32, neonScratchRegD, dstReg, dec_->decFmt.posoff + 8);
}

static void Jit_NormalS8(void)
{
	LDURH(tempReg1, srcReg, dec_->nrmoff);
	LDRB(INDEX_UNSIGNED, tempReg3, srcReg, dec_->nrmoff + 2);
	ORR_S(tempReg1, tempReg1, tempReg3, ST_LSL, 16);
	STR(INDEX_UNSIGNED, tempReg1, dstReg, dec_->decFmt.nrmoff);
}

/* Copy 6 bytes and then 2 zeroes. */
static void Jit_NormalS16(void)
{
	/* NOTE: Not LDRH, we just copy the raw bytes here. */
	LDUR(tempReg1, srcReg, dec_->nrmoff);
	LDRH(INDEX_UNSIGNED, tempReg2, srcReg, dec_->nrmoff + 4);
	STP(INDEX_SIGNED, tempReg1, tempReg2, dstReg, dec_->decFmt.nrmoff);
}

static void Jit_NormalFloat(void)
{
	/* Only need to copy 12 bytes, but copying 16 should be okay (and is faster.) */
	if ((dec_->nrmoff & 7) == 0 && (dec_->decFmt.nrmoff & 7) == 0)
	{
		LDP(INDEX_SIGNED, EncodeRegTo64(tempReg1), EncodeRegTo64(tempReg2), srcReg, dec_->nrmoff);
		STP(INDEX_SIGNED, EncodeRegTo64(tempReg1), EncodeRegTo64(tempReg2), dstReg, dec_->decFmt.nrmoff);
	}
	else
	{
		LDP(INDEX_SIGNED, tempReg1, tempReg2, srcReg, dec_->nrmoff);
		STP(INDEX_SIGNED, tempReg1, tempReg2, dstReg, dec_->decFmt.nrmoff);
		LDR(INDEX_UNSIGNED, tempReg3, srcReg, dec_->nrmoff + 8);
		STR(INDEX_UNSIGNED, tempReg3, dstReg, dec_->decFmt.nrmoff + 8);
	}
}

static void Jit_NormalS8ToFloat(void)
{
	Jit_AnyS8ToFloat(dec_->nrmoff);
	STUR_F(128, srcQ, dstReg, dec_->decFmt.nrmoff);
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
	LDUR_F(128, srcQ, srcReg, dec_->nrmoff);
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
	LDUR_F(128, srcQ, srcReg, dec_->posoff);
	Jit_WriteMatrixMul(dec_->decFmt.posoff, true);
}

/* Morph. Each step sums its attribute over the morph frames exactly the way its step function
 * does, so the results match bit for bit. Where that step is plain C++, the compiler fuses its
 * multiply-adds on arm64, so we use FMLA; where it's simd.h (separate multiply and add
 * intrinsics), we don't.
 *
 * Registers: Q6 is the sum, Q2 the frame's data, Q3 its weight, and Q4, Q5 constants. That's
 * part of the skin matrix (Q4-Q7), which is fine: the *MorphSkin steps aren't JITed, so no decoder
 * with a morph step here ever uses that matrix. Q8-Q15 would need saving, Q16+ hold bones. */
#define morphSumQ Q6
#define morphSumD D6
/* Walks the morph frames, since their offsets can be past what LDUR reaches. */
#define morphFrameReg X7

typedef enum
{
	MORPH_S8x3,
	MORPH_S16x3,
	MORPH_U8x2,
	MORPH_U16x2,
	MORPH_U8x4,
	MORPH_F32x2,
	MORPH_F32x3
} MorphInput;

static void Jit_MorphSum(MorphInput input, int srcoff, int fracBits, bool fused)
{
	int n;

	MOVP2R(tempRegPtr, &gstate_c.morphWeights[0]);
	ADDI2R(morphFrameReg, srcReg, srcoff, scratchReg);
	MOVI(morphSumQ, 0, 0);
	for (n = 0; n < dec_->morphcount; n++)
	{
		if (n > 0)
			ADDI2R(morphFrameReg, morphFrameReg, dec_->onesize_, scratchReg);
		/* Scaling by a power of two commutes with rounding, so doing it on load (the fixed point
		 * conversions) instead of after the sum like some of the steps gives the same result. */
		switch (input)
		{
		case MORPH_S8x3:
			LDUR_F(32, S2, morphFrameReg, 0);
			SXTL(8, D2, S2);
			SXTL(16, Q2, D2);
			break;
		case MORPH_S16x3:
			LDUR_F(64, D2, morphFrameReg, 0);
			SXTL(16, Q2, D2);
			break;
		case MORPH_U8x2:
			LDUR_F(16, D2, morphFrameReg, 0);
			UXTL(8, Q2, D2);
			UXTL(16, Q2, D2);
			break;
		case MORPH_U16x2:
			LDUR_F(32, D2, morphFrameReg, 0);
			UXTL(16, Q2, D2);
			break;
		case MORPH_U8x4:
			LDUR_F(32, S2, morphFrameReg, 0);
			UXTL(8, Q2, D2);
			UXTL(16, Q2, D2);
			break;
		case MORPH_F32x2:
			LDUR_F(64, D2, morphFrameReg, 0);
			break;
		case MORPH_F32x3:
			LDUR_F(128, Q2, morphFrameReg, 0);
			break;
		}
		if (input == MORPH_S8x3 || input == MORPH_S16x3)
		{
			if (fracBits)
				SCVTF_V(32, Q2, Q2, fracBits);
			else
				SCVTF_V(32, Q2, Q2, 0);
		}
		else if (input != MORPH_F32x2 && input != MORPH_F32x3)
		{
			if (fracBits)
				UCVTF_V(32, Q2, Q2, fracBits);
			else
				UCVTF_V(32, Q2, Q2, 0);
		}

		LDR_F(32, INDEX_UNSIGNED, S3, tempRegPtr, n * 4);
		if (fused)
		{
			FMLA_E(morphSumQ, Q2, Q3, 0);
		}
		else
		{
			FMUL_E(Q2, Q2, Q3, 0);
			FADD_V(32, morphSumQ, morphSumQ, Q2);
		}
	}
}

static void Jit_TcU8MorphToFloat(void)
{
	Jit_MorphSum(MORPH_U8x2, dec_->tcoff, 7, true);
	STUR_F(64, morphSumD, dstReg, dec_->decFmt.uvoff);
}

static void Jit_TcU16MorphToFloat(void)
{
	Jit_MorphSum(MORPH_U16x2, dec_->tcoff, 15, true);
	STUR_F(64, morphSumD, dstReg, dec_->decFmt.uvoff);
}

static void Jit_TcFloatMorph(void)
{
	Jit_MorphSum(MORPH_F32x2, dec_->tcoff, 0, true);
	STUR_F(64, morphSumD, dstReg, dec_->decFmt.uvoff);
}

/* The steps round sum * scale before applying the 1/128 (or 1/32768) and adding the offset. With the
 * fraction already applied to the sum, multiplying by the scale gives that same rounding, and the
 * offset is then added separately. */
static void Jit_TcU8PrescaleMorph(void)
{
	Jit_MorphSum(MORPH_U8x2, dec_->tcoff, 7, true);
	FMUL_V(32, morphSumD, morphSumD, neonUVScaleReg);
	FADD_V(32, morphSumD, morphSumD, neonUVOffsetReg);
	STUR_F(64, morphSumD, dstReg, dec_->decFmt.uvoff);
}

static void Jit_TcU16PrescaleMorph(void)
{
	Jit_MorphSum(MORPH_U16x2, dec_->tcoff, 15, true);
	FMUL_V(32, morphSumD, morphSumD, neonUVScaleReg);
	FADD_V(32, morphSumD, morphSumD, neonUVOffsetReg);
	STUR_F(64, morphSumD, dstReg, dec_->decFmt.uvoff);
}

static void Jit_TcFloatPrescaleMorph(void)
{
	Jit_MorphSum(MORPH_F32x2, dec_->tcoff, 0, true);
	MOV_V(neonScratchRegD, neonUVOffsetReg);
	FMLA_V(32, neonScratchRegD, morphSumD, neonUVScaleReg);
	STUR_F(64, neonScratchRegD, dstReg, dec_->decFmt.uvoff);
}

static void Jit_NormalS8Morph(void)
{
	Jit_MorphSum(MORPH_S8x3, dec_->nrmoff, 7, false);
	STUR_F(128, morphSumQ, dstReg, dec_->decFmt.nrmoff);
}

static void Jit_NormalS16Morph(void)
{
	Jit_MorphSum(MORPH_S16x3, dec_->nrmoff, 15, true);
	STUR_F(128, morphSumQ, dstReg, dec_->decFmt.nrmoff);
}

static void Jit_NormalFloatMorph(void)
{
	Jit_MorphSum(MORPH_F32x3, dec_->nrmoff, 0, false);
	STUR_F(128, morphSumQ, dstReg, dec_->decFmt.nrmoff);
}

static void Jit_PosS8Morph(void)
{
	Jit_MorphSum(MORPH_S8x3, dec_->posoff, 7, true);
	STUR_F(128, morphSumQ, dstReg, dec_->decFmt.posoff);
}

static void Jit_PosS16Morph(void)
{
	Jit_MorphSum(MORPH_S16x3, dec_->posoff, 15, false);
	STUR_F(128, morphSumQ, dstReg, dec_->decFmt.posoff);
}

static void Jit_PosFloatMorph(void)
{
	Jit_MorphSum(MORPH_F32x3, dec_->posoff, 0, true);
	STUR_F(128, morphSumQ, dstReg, dec_->decFmt.posoff);
}

/* Truncates the RGBA sum to bytes and stores it, like clamp_u8((int)x) in the steps. */
static void Jit_WriteMorphColorArm64(bool checkAlpha, bool forceFullAlpha)
{
	FCVTZU_V(32, morphSumQ, morphSumQ);
	UQXTN(16, morphSumD, morphSumQ);
	UQXTN(8, morphSumD, morphSumQ);
	UMOV(32, tempReg1, morphSumQ, 0);
	if (forceFullAlpha)
	{
		ORRI2R(tempReg1, tempReg1, 0xFF000000, scratchReg);
	}
	else if (checkAlpha)
	{
		/* Or any non-set bits into alphaNonFullReg. This way it's non-zero if not full. */
		ORN_S(alphaNonFullReg, alphaNonFullReg, tempReg1, ST_ASR, 24);
	}
	STR(INDEX_UNSIGNED, tempReg1, dstReg, dec_->decFmt.c0off);
}

static void Jit_Color8888Morph(void)
{
	Jit_MorphSum(MORPH_U8x4, dec_->coloff, 0, false);
	Jit_WriteMorphColorArm64(true, false);
}

/* The steps compute w * c * k per channel and add that to the sum, which the compiler fuses. w * c
 * is exact, so a multiply followed by a fused multiply-add gives the same result. Instead of shifting
 * each channel down, the masks leave it in place, and k is divided by the same power of two, which
 * keeps w * c exact and the product with k unchanged. */
typedef struct
{
	u32 masks[4];
	float scales[4];
} ColorMorphConstants;
static MEM_ALIGNED16(const ColorMorphConstants, color565Morph) = {
	{ 0x001F, 0x07E0, 0xF800, 0 },
	{ 255.0f / 31.0f, (255.0f / 63.0f) / 32.0f, (255.0f / 31.0f) / 2048.0f, 0.0f },
};
static MEM_ALIGNED16(const ColorMorphConstants, color5551Morph) = {
	{ 0x001F, 0x03E0, 0x7C00, 0x8000 },
	{ 255.0f / 31.0f, (255.0f / 31.0f) / 32.0f, (255.0f / 31.0f) / 1024.0f, 255.0f / 32768.0f },
};
static MEM_ALIGNED16(const ColorMorphConstants, color4444Morph) = {
	{ 0x000F, 0x00F0, 0x0F00, 0xF000 },
	{ 255.0f / 15.0f, (255.0f / 15.0f) / 16.0f, (255.0f / 15.0f) / 256.0f, (255.0f / 15.0f) / 4096.0f },
};

static void Jit_ColorMorph16(const void *constants, bool fullAlpha)
{
	int n;

	MOVP2R(scratchReg64, constants);
	LDR_F(128, INDEX_UNSIGNED, Q4, scratchReg64, offsetof(ColorMorphConstants, masks));
	LDR_F(128, INDEX_UNSIGNED, Q5, scratchReg64, offsetof(ColorMorphConstants, scales));
	MOVP2R(tempRegPtr, &gstate_c.morphWeights[0]);
	MOVI(morphSumQ, 0, 0);
	for (n = 0; n < dec_->morphcount; n++)
	{
		LDRH(INDEX_UNSIGNED, tempReg2, srcReg, dec_->onesize_ * n + dec_->coloff);
		DUP(32, Q2, tempReg2);
		AND_V(Q2, Q2, Q4);
		UCVTF_V(32, Q2, Q2, 0);
		LDR_F(32, INDEX_UNSIGNED, S3, tempRegPtr, n * 4);
		FMUL_E(Q2, Q2, Q3, 0);
		FMLA_V(32, morphSumQ, Q2, Q5);
	}
	Jit_WriteMorphColorArm64(!fullAlpha, fullAlpha);
}

static void Jit_Color565Morph(void)
{
	Jit_ColorMorph16(&color565Morph, true);
}

static void Jit_Color5551Morph(void)
{
	Jit_ColorMorph16(&color5551Morph, false);
}

static void Jit_Color4444Morph(void)
{
	Jit_ColorMorph16(&color4444Morph, false);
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
		JIT(NormalS8ToFloat)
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
		JIT(TcU8MorphToFloat)
		JIT(TcU16MorphToFloat)
		JIT(TcFloatMorph)
		JIT(TcU8PrescaleMorph)
		JIT(TcU16PrescaleMorph)
		JIT(TcFloatPrescaleMorph)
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

JittedVertexDecoder vertex_jit_compile(const VertexDecoder *dec, s32 *jittedSize)
{
	int i;
	const u8 *start;
	bool prescaleStep;
	bool updateTexBounds;
	bool updateFullAlpha;
	const u8 *loopStart;

	dec_ = dec;
	code_space_begin(&space, 4096);
	start = AlignCode16();

	prescaleStep = false;
	updateTexBounds = false;

	/* Look for prescaled texcoord steps */
	for (i = 0; i < dec->numSteps_; i++)
	{
		if (dec->steps_[i] == Step_TcU8Prescale ||
			dec->steps_[i] == Step_TcU16Prescale ||
			dec->steps_[i] == Step_TcFloatPrescale ||
			dec->steps_[i] == Step_TcU8PrescaleMorph ||
			dec->steps_[i] == Step_TcU16PrescaleMorph ||
			dec->steps_[i] == Step_TcFloatPrescaleMorph)
			prescaleStep = true;
		if (dec->steps_[i] == Step_TcU16ThroughToFloat)
			updateTexBounds = true;
	}

	updateFullAlpha = dec->col;
	if (updateFullAlpha && (dec->fmt_ & GE_VTYPE_COL_MASK) == GE_VTYPE_COL_565)
		updateFullAlpha = false;

	/* X0 to X17 do not need to be saved, and Q8 to Q15 are only used for skinning. */
	if (dec->skinInDecode)
		ABI_PushRegisters(0, ALL_CALLEE_SAVED_FP);

	/* Keep the scale/offset in a few fp registers if we need it. */
	if (prescaleStep)
		LDP_F(64, INDEX_SIGNED, neonUVScaleReg, neonUVOffsetReg, X3, 0);

	/* Add code to convert matrices to 4x4.
	 * Later we might want to do this when the matrices are loaded instead. */
	if (dec->skinInDecode)
	{
		/* Copying from R3 to R4 */
		MOVP2R(X3, gstate.boneMatrix);
		/* This is only used with more than 4 weights, and points to the first of them. */
		if (dec->nweights > 4)
			MOVP2R(X4, &bones[16 * 4]);

		/* Construct a mask to zero out the top lane with. */
		MVNI(Q3, 0, 0);
		MOVI(Q4, 0, 0);
		EXT(Q3, Q3, Q4, 4);

		for (i = 0; i < dec->nweights; i++)
		{
			/* The first four matrices are in registers from Q16 on. */
			const ARM64Reg row = i < 4 ? Q16 + i * 4 : Q4;

			/* This loads Q4,Q5,Q6 with 12 floats and increases X3, all in one go. */
			LD1(32, 3, Q4, X3);
			/* Now sort those floats into 4 regs: ABCD EFGH IJKL -> ABC0 DEF0 GHI0 JKL0.
			 * Go backwards to avoid overwriting. */
			EXT(Q7, Q6, Q6, 4); /* I[JKLI]JKL */
			EXT(Q6, Q5, Q6, 8); /* EF[GHIJ]KL */
			EXT(Q5, Q4, Q5, 12); /* ABC[DEFG]H */

			/* Zero out the top lane of each one with the mask created above. */
			AND_V(row, Q4, Q3);
			AND_V(row + 1, Q5, Q3);
			AND_V(row + 2, Q6, Q3);
			AND_V(row + 3, Q7, Q3);

			if (i >= 4)
				ST1(32, 4, row, X4);
		}
	}

	if (updateFullAlpha)
	{
		/* This ends up non-zero if alpha is not full.
		 * Often we just ORN into it. */
		MOVI2R(alphaNonFullReg, 0);
	}

	if (updateTexBounds)
	{
		MOVP2R(scratchReg64, &gstate_c.vertBounds.minU);
		LDRH(INDEX_UNSIGNED, boundsMinUReg, scratchReg64, offsetof(KnownVertexBounds, minU));
		LDRH(INDEX_UNSIGNED, boundsMaxUReg, scratchReg64, offsetof(KnownVertexBounds, maxU));
		LDRH(INDEX_UNSIGNED, boundsMinVReg, scratchReg64, offsetof(KnownVertexBounds, minV));
		LDRH(INDEX_UNSIGNED, boundsMaxVReg, scratchReg64, offsetof(KnownVertexBounds, maxV));
	}

	loopStart = NopAlignCode16();
	for (i = 0; i < dec->numSteps_; i++)
	{
		if (!compile_step(dec->steps_[i]))
		{
			char temp[256];

			/* Reset the code ptr (effectively undoing what we generated) and return zero to indicate that we failed. */
			code_ptr = (u8 *)start;
			code_space_end(&space);
			vertex_decoder_describe(dec, temp, sizeof(temp));
			WARN_LOG(LOG_G3D, "Could not compile vertex decoder, failed at step %s: %s", vertex_step_name(dec->steps_[i]), temp);
			return NULL;
		}
	}

	ADDI2R(srcReg, srcReg, dec->size, scratchReg);
	ADDI2R(dstReg, dstReg, dec->decFmt.stride, scratchReg);
	SUBSI2R(counterReg, counterReg, 1, INVALID_REG);
	B_CC_TO(CC_NEQ, loopStart);

	if (updateFullAlpha)
	{
		FixupBranch skip = CBZ(alphaNonFullReg);

		MOVP2R(tempRegPtr, &gstate_c.vertexFullAlpha);
		STRB(INDEX_UNSIGNED, WZR, tempRegPtr, 0);
		SetJumpTarget(skip);
	}

	if (updateTexBounds)
	{
		MOVP2R(scratchReg64, &gstate_c.vertBounds.minU);
		STRH(INDEX_UNSIGNED, boundsMinUReg, scratchReg64, offsetof(KnownVertexBounds, minU));
		STRH(INDEX_UNSIGNED, boundsMaxUReg, scratchReg64, offsetof(KnownVertexBounds, maxU));
		STRH(INDEX_UNSIGNED, boundsMinVReg, scratchReg64, offsetof(KnownVertexBounds, minV));
		STRH(INDEX_UNSIGNED, boundsMaxVReg, scratchReg64, offsetof(KnownVertexBounds, maxV));
	}

	if (dec->skinInDecode)
		ABI_PopRegisters(0, ALL_CALLEE_SAVED_FP);

	RET();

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
	code_space_clear(&space, 0, 0xD4200000);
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
