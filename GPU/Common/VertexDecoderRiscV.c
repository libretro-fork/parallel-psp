/* Copyright (c) 2023- PPSSPP Project.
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

#if PPSSPP_ARCH(RISCV64)

#include "Common/CPUDetect.h"
#include "Core/HDRemaster.h"
#include "GPU/Common/VertexDecoderNative.h"
#include "GPU/GPUState.h"

/* TODO: With the V extension */

/* weights of the morph targets, or the matrix if there is only one */
#define morphReg X5

#define scaleUReg F0
#define scaleVReg F1
#define offsetUReg F2
#define offsetVReg F3
#define by128Reg F6
#define by32768Reg F7
#define weightReg F17

/* x, y, z (u, v) and alpha */
static const s8 value[4] = { F13, F14, F15, F16 };
static const s8 part[4]  = { F10, F11, F12, F28 };
static const s8 more[4]  = { F28, F29, F30, F31 };
static const s8 temp[3]  = { tempReg1, tempReg2, tempReg3 };

/* The weights of the 8 targets, times what each kind of value is times */
enum
{
	TIMES_BY_128,
	TIMES_BY_32768,
	TIMES_ONE,
	TIMES_COLOR4,
	TIMES_COLOR5,
	TIMES_COLOR6,
	NUM_TIMES
};
static float weights[NUM_TIMES][8];

/* 3 columns, and where it is */
static float matrix[12];

static void load_weight(int reg, int times, int target)
{
	FLW(reg, morphReg, (times * 8 + target) * 4);
}

/* ---- Before the loop ---- */

/* A bit for each of TIMES_* that the vertex type needs */
static int times_needed(u32 type)
{
	int needed = 0;

	/* Without TIMES_ONE only if it isn't prescaled, which the type doesn't say */
	switch (type & GE_VTYPE_TC_MASK)
	{
	case GE_VTYPE_TC_8BIT:
		needed |= 1 << TIMES_BY_128 | 1 << TIMES_ONE;
		break;
	case GE_VTYPE_TC_16BIT:
		needed |= 1 << TIMES_BY_32768 | 1 << TIMES_ONE;
		break;
	case GE_VTYPE_TC_FLOAT:
		needed |= 1 << TIMES_ONE;
		break;
	}
	switch (type & GE_VTYPE_COL_MASK)
	{
	case GE_VTYPE_COL_565:
		needed |= 1 << TIMES_COLOR5 | 1 << TIMES_COLOR6;
		break;
	case GE_VTYPE_COL_5551:
		needed |= 1 << TIMES_COLOR5 | 1 << TIMES_ONE;
		break;
	case GE_VTYPE_COL_4444:
		needed |= 1 << TIMES_COLOR4;
		break;
	case GE_VTYPE_COL_8888:
		needed |= 1 << TIMES_ONE;
		break;
	}
	switch (type & GE_VTYPE_NRM_MASK)
	{
	case GE_VTYPE_NRM_8BIT:
		needed |= 1 << TIMES_BY_128;
		break;
	case GE_VTYPE_NRM_16BIT:
		needed |= 1 << TIMES_BY_32768;
		break;
	case GE_VTYPE_NRM_FLOAT:
		needed |= 1 << TIMES_ONE;
		break;
	}
	switch (type & GE_VTYPE_POS_MASK)
	{
	case GE_VTYPE_POS_8BIT:
		needed |= 1 << TIMES_BY_128;
		break;
	case GE_VTYPE_POS_16BIT:
		needed |= 1 << TIMES_BY_32768;
		break;
	case GE_VTYPE_POS_FLOAT:
		needed |= 1 << TIMES_ONE;
		break;
	}
	return needed;
}

static void write_weights(const VertexDecoder *dec)
{
	static const float scales[NUM_TIMES] = { 1.0f / 128.0f, 1.0f / 32768.0f, 1.0f, 255.0f / 15.0f, 255.0f / 31.0f, 255.0f / 63.0f };
	const int needed = times_needed(dec->fmt_);
	int i, target;

	LI_PTR(morphReg, weights);
	LI_PTR(tempReg1, gstate_c.morphWeights);
	for (i = 0; i < NUM_TIMES; i++)
	{
		if (!((needed >> i) & 1))
			continue;
		if (i != TIMES_ONE)
			QuickFLI(F12, scales[i], scratchReg);
		for (target = 0; target < dec->morphcount; target++)
		{
			FLW(F10, tempReg1, target * 4);
			if (i != TIMES_ONE)
				FMUL_S(F10, F10, F12);
			FSW(F10, morphReg, (i * 8 + target) * 4);
		}
	}
}

bool vertex_native_can(void)
{
	return true;
}

void vertex_native_begin(const VertexDecoder *dec, bool prescaled)
{
	QuickFLI(by128Reg, 1.0f / 128.0f, scratchReg);
	QuickFLI(by32768Reg, 1.0f / 32768.0f, scratchReg);

	if (prescaled)
	{
		const u32 type = dec->fmt_ & GE_VTYPE_TC_MASK;

		FLW(scaleUReg, scaleReg, 0);
		FLW(scaleVReg, scaleReg, 4);
		FLW(offsetUReg, scaleReg, 8);
		FLW(offsetVReg, scaleReg, 12);
		if (type != GE_VTYPE_TC_FLOAT)
		{
			int by = type == GE_VTYPE_TC_8BIT ? by128Reg : by32768Reg;

			if (type == GE_VTYPE_TC_16BIT && g_DoubleTextureCoordinates)
			{
				FADD_S(F10, by, by);
				by = F10;
			}
			FMUL_S(scaleUReg, scaleUReg, by);
			FMUL_S(scaleVReg, scaleVReg, by);
		}
	}

	if (dec->morphcount > 1)
		write_weights(dec);
	else if (dec->skinInDecode)
		LI_PTR(morphReg, matrix);
}

void vertex_native_end(const VertexDecoder *dec)
{
}

/* ---- Skinning ---- */

void vertex_native_weights(const VertexDecoder *dec)
{
	const int size      = dec->weighttype == 1 ? 1 : dec->weighttype == 2 ? 2 : 4;
	const int boneReg   = tempReg1;
	const int endReg    = tempReg3;
	const int matrixReg = morphReg;
	FixupBranch is_zero;
	const u8 *loop;
	int i, j;

	LI_PTR(boneReg, gstate.boneMatrix);
	if (dec->morphcount > 1)
		LI_PTR(matrixReg, matrix);
	if (size == 4)
		FMV_W_X(F12, R_ZERO);
	for (i = 0; i < 12; i += 2)
		SD(R_ZERO, matrixReg, i * 4);

	/* All matrices times their weights */
	ADDI(endReg, srcReg, dec->nweights * size);
	loop = code_ptr;
	if (size == 4)
	{
		FLW(weightReg, srcReg, dec->weightoff);
		FEQ_S(scratchReg, F12, weightReg);
		is_zero = BNE(scratchReg, R_ZERO);
	}
	else
	{
		if (size == 1)
			LBU(scratchReg, srcReg, dec->weightoff);
		else
			LHU(scratchReg, srcReg, dec->weightoff);
		is_zero = BEQ(scratchReg, R_ZERO);
		FCVT_S_W(weightReg, scratchReg, ROUND_TOZERO);
		FMUL_S(weightReg, weightReg, size == 1 ? by128Reg : by32768Reg);
	}
	for (i = 0; i < 12; i += 4)
	{
		for (j = 0; j < 4; j++)
			FLW(value[j], boneReg, (i + j) * 4);
		for (j = 0; j < 4; j++)
			FLW(more[j], matrixReg, (i + j) * 4);
		for (j = 0; j < 4; j++)
			FMADD_S(more[j], value[j], weightReg, more[j]);
		for (j = 0; j < 4; j++)
			FSW(more[j], matrixReg, (i + j) * 4);
	}
	SetJumpTarget(is_zero);
	ADDI(boneReg, boneReg, 12 * 4);
	ADDI(srcReg, srcReg, size);
	BLT_TO(srcReg, endReg, loop);

	ADDI(srcReg, srcReg, -dec->nweights * size);
	if (dec->morphcount > 1)
		LI_PTR(morphReg, weights);
}

void vertex_native_transform_xyz(const VertexDecoder *dec, int offset, bool translate)
{
	int matrixReg = morphReg;
	int x, y;

	if (dec->morphcount > 1)
	{
		matrixReg = scratchReg;
		LI_PTR(matrixReg, matrix);
	}
	for (y = 0; y < 3; y++)
	{
		for (x = 0; x < 3; x++)
		{
			FLW(weightReg, matrixReg, (y * 3 + x) * 4);
			if (y == 0)
				FMUL_S(part[x], value[y], weightReg);
			else
				FMADD_S(part[x], value[y], weightReg, part[x]);
		}
	}
	if (translate)
	{
		for (x = 0; x < 3; x++)
			FLW(value[x], matrixReg, (9 + x) * 4);
		for (x = 0; x < 3; x++)
			FADD_S(part[x], part[x], value[x]);
	}
	for (x = 0; x < 3; x++)
		FSW(part[x], dstReg, offset + x * 4);
}

/* ---- Values ---- */

/* count of them, as floats in regs */
static void load_values(const s8 *regs, int count, int offset, int bits, bool is_signed)
{
	int i;

	if (bits == 32)
	{
		for (i = 0; i < count; i++)
			FLW(regs[i], srcReg, offset + i * 4);
		return;
	}
	for (i = 0; i < count; i++)
	{
		if (bits == 8 && is_signed)
			LB(temp[i], srcReg, offset + i);
		else if (bits == 8)
			LBU(temp[i], srcReg, offset + i);
		else if (is_signed)
			LH(temp[i], srcReg, offset + i * 2);
		else
			LHU(temp[i], srcReg, offset + i * 2);
	}
	for (i = 0; i < count; i++)
		FCVT_S_W(regs[i], temp[i], ROUND_TOZERO);
}

static void load_normalized(int count, int offset, int bits, bool is_signed, bool normalize)
{
	int i;

	load_values(value, count, offset, bits, is_signed);
	if (bits != 32 && normalize)
		for (i = 0; i < count; i++)
			FMUL_S(value[i], value[i], bits == 8 ? by128Reg : by32768Reg);
}

/* As the steps in C add it up, which makes one of the multiplication and the addition: from 0 on, which rounds as they do and never
 * makes -0. */
static void morph_values(const VertexDecoder *dec, int count, int offset, int bits, bool is_signed, int times)
{
	int i, target;

	for (i = 0; i < count; i++)
		FMV_W_X(value[i], R_ZERO);
	for (target = 0; target < dec->morphcount; target++)
	{
		load_weight(weightReg, times, target);
		load_values(part, count, dec->onesize_ * target + offset, bits, is_signed);
		for (i = 0; i < count; i++)
			FMADD_S(value[i], part[i], weightReg, value[i]);
	}
}

static int times_of(int bits)
{
	return bits == 8 ? TIMES_BY_128 : bits == 16 ? TIMES_BY_32768 : TIMES_ONE;
}

void vertex_native_load_uv(int offset, int bits, bool prescaled)
{
	load_normalized(2, offset, bits, false, !prescaled);
}

void vertex_native_morph_uv(const VertexDecoder *dec, int bits, bool prescaled)
{
	morph_values(dec, 2, dec->tcoff, bits, false, prescaled ? TIMES_ONE : times_of(bits));
}

void vertex_native_prescale_uv(void)
{
	FMADD_S(value[0], value[0], scaleUReg, offsetUReg);
	FMADD_S(value[1], value[1], scaleVReg, offsetVReg);
}

void vertex_native_store_uv(int offset)
{
	FSW(value[0], dstReg, offset);
	FSW(value[1], dstReg, offset + 4);
}

void vertex_native_load_xyz(int offset, int bits)
{
	load_normalized(3, offset, bits, true, true);
}

void vertex_native_morph_xyz(const VertexDecoder *dec, int offset, int bits)
{
	morph_values(dec, 3, offset, bits, true, times_of(bits));
}

void vertex_native_store_xyz(int offset)
{
	FSW(value[0], dstReg, offset);
	FSW(value[1], dstReg, offset + 4);
	FSW(value[2], dstReg, offset + 8);
}

/* A load that isn't aligned can be slow. */
void vertex_native_copy_normal(const VertexDecoder *dec, int bits)
{
	const int from = dec->nrmoff;
	const int to   = dec->decFmt.nrmoff;
	int i;

	for (i = 0; i < 3; i++)
	{
		if (bits == 8)
			LB(temp[i], srcReg, from + i);
		else if (bits == 16)
			LH(temp[i], srcReg, from + i * 2);
		else
			LW(temp[i], srcReg, from + i * 4);
	}
	for (i = 0; i < 3; i++)
	{
		if (bits == 8)
			SB(temp[i], dstReg, to + i);
		else if (bits == 16)
			SH(temp[i], dstReg, to + i * 2);
		else
			SW(temp[i], dstReg, to + i * 4);
	}
	if (bits == 8)
		SB(R_ZERO, dstReg, to + 3);
	else if (bits == 16)
		SH(R_ZERO, dstReg, to + 6);
}

void vertex_native_to_float(int fd, int rs)
{
	FCVT_S_W(fd, rs, ROUND_TOZERO);
}

void vertex_native_truncate(int fd)
{
	FCVT_W_S(scratchReg, fd, ROUND_TOZERO);
	FCVT_S_W(fd, scratchReg, ROUND_DYNAMIC);
}

/* ---- Colors ---- */

/* The sums are in value. */
static void store_color(int offset, bool has_alpha)
{
	const int count = has_alpha ? 4 : 3;
	int i;

	FMV_W_X(F10, R_ZERO);
	QuickFLI(F11, 255.0f, scratchReg);
	for (i = 0; i < count; i++)
	{
		FMAX_S(value[i], value[i], F10);
		FMIN_S(value[i], value[i], F11);
	}
	FCVT_W_S(tempReg1, value[0], ROUND_TOZERO);
	for (i = 1; i < count; i++)
	{
		FCVT_W_S(tempReg2, value[i], ROUND_TOZERO);
		if (i == 3)
			SLTIU(tempReg3, tempReg2, 0xFF);
		SLLI(tempReg2, tempReg2, i * 8);
		OR(tempReg1, tempReg1, tempReg2);
	}
	if (has_alpha)
	{
		ADDI(tempReg3, tempReg3, -1);
		AND(fullAlphaReg, fullAlphaReg, tempReg3);
	}
	else
	{
		LI(scratchReg, (u64)(s64)(s32)0xFF000000);
		OR(tempReg1, tempReg1, scratchReg);
	}
	SW(tempReg1, dstReg, offset);
}

void vertex_native_morph_color(const VertexDecoder *dec, u32 type)
{
	static const u8 bits8888[4]  = { 8, 8, 8, 8 };
	static const u8 bits4444[4]  = { 4, 4, 4, 4 };
	static const u8 bits565[4]   = { 5, 6, 5, 0 };
	static const u8 bits5551[4]  = { 5, 5, 5, 1 };
	static const u8 times8888[4] = { TIMES_ONE, TIMES_ONE, TIMES_ONE, TIMES_ONE };
	static const u8 times4444[4] = { TIMES_COLOR4, TIMES_COLOR4, TIMES_COLOR4, TIMES_COLOR4 };
	static const u8 times565[4]  = { TIMES_COLOR5, TIMES_COLOR6, TIMES_COLOR5, TIMES_COLOR5 };
	static const u8 times5551[4] = { TIMES_COLOR5, TIMES_COLOR5, TIMES_COLOR5, TIMES_ONE };
	const u8 *bits  = type == GE_VTYPE_COL_8888 ? bits8888 : type == GE_VTYPE_COL_4444 ? bits4444 : type == GE_VTYPE_COL_565 ? bits565 : bits5551;
	const u8 *times = type == GE_VTYPE_COL_8888 ? times8888 : type == GE_VTYPE_COL_4444 ? times4444 : type == GE_VTYPE_COL_565 ? times565 : times5551;
	const int count = type == GE_VTYPE_COL_565 ? 3 : 4;
	int i, target;

	for (target = 0; target < dec->morphcount; target++)
	{
		const int offset = dec->onesize_ * target + dec->coloff;

		/* There are two at most. */
		load_weight(weightReg, times[0], target);
		if (times[1] != times[0] || times[3] != times[0])
			load_weight(F12, times[1] != times[0] ? times[1] : times[3], target);
		if (type == GE_VTYPE_COL_8888)
			LWU(tempReg1, srcReg, offset);
		else
			LHU(tempReg1, srcReg, offset);
		for (i = 0; i < count; i++)
		{
			const int reg    = target == 0 ? value[i] : F10;
			const int weight = times[i] == times[0] ? weightReg : F12;

			if (i < count - 1)
			{
				ANDI(tempReg2, tempReg1, (1 << bits[i]) - 1);
				SRLI(tempReg1, tempReg1, bits[i]);
			}
			FCVT_S_W(reg, i < count - 1 ? tempReg2 : tempReg1, ROUND_TOZERO);
			if (target == 0)
				FMUL_S(reg, reg, weight);
			else
				FMADD_S(value[i], reg, weight, value[i]);
		}
	}
	/* Alpha was from 0 to 1. */
	if (type == GE_VTYPE_COL_5551)
	{
		QuickFLI(F11, 255.0f, scratchReg);
		FMUL_S(value[3], value[3], F11);
	}
	store_color(dec->decFmt.c0off, count == 4);
}

#endif
