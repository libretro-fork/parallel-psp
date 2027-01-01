/* Copyright (c) 2025- PPSSPP Project.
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

#if PPSSPP_ARCH(LOONGARCH64)

#include <retro_miscellaneous.h>

#include "Common/CPUDetect.h"
#include "Core/HDRemaster.h"
#include "GPU/Common/VertexDecoderNative.h"
#include "GPU/GPUState.h"

/* The matrix of the vertex is in V4 to V7. Those of the first four weights are from V16 on, and the others in memory. */
#define MATRIX V4
#define BONES V16

/* Scale and offset of u and v, and offset and scale */
#define scaleV V0
#define offsetV V1
/* What the steps work on: x, y and z or u and v */
#define valueV V2
#define valueF F2
#define tempV V3
#define tempF F3
#define weightV V10
#define colorV V11
#define by128V V14
#define by32768V V15

static const u8 weights_reg[2] = { V12, V13 };

static MEM_ALIGNED16(float, bones[16 * 4]);

static int as_float(int reg)
{
	return DecodeReg(reg) + F0;
}

static void fill_lanes(int reg, float number)
{
	LI_FLOAT(scratchReg, number);
	VREPLGR2VR_W(reg, scratchReg);
}

/* ---- Before the loop and after it ---- */

bool vertex_native_can(void)
{
	return cpu_info.LOONGARCH_LSX;
}

static void load_bones(const VertexDecoder *dec)
{
	int i, j;

	LI_PTR(tempReg1, gstate.boneMatrix);
	if (dec->nweights > 4)
		LI_PTR(tempReg2, bones);
	/* Everything but the last lane */
	VORN_V(V3, V3, V3);
	VINSGR2VR_W(V3, R_ZERO, 3);

	/* Four rows of four out of four rows of three */
	for (i = 0; i < dec->nweights; i++)
	{
		const int row = i < 4 ? BONES + i * 4 : V4;

		for (j = 0; j < 4; j++)
			VLD(V4 + j, tempReg1, i * 48 + j * 12);
		for (j = 0; j < 4; j++)
			VAND_V(row + j, V4 + j, V3);
		if (i >= 4)
			for (j = 0; j < 4; j++)
				VST(row + j, tempReg2, (i - 4) * 64 + j * 16);
	}
}

void vertex_native_begin(const VertexDecoder *dec, bool prescaled)
{
	const u32 type = dec->fmt_ & GE_VTYPE_TC_MASK;
	int i;

	fill_lanes(by128V, 1.0f / 128.0f);
	fill_lanes(by32768V, 1.0f / 32768.0f);

	if (prescaled)
	{
		VLD(scaleV, scaleReg, 0);
		if (type != GE_VTYPE_TC_FLOAT)
		{
			/* Only the scale */
			fill_lanes(tempV, type == GE_VTYPE_TC_8BIT ? 1.0f / 128.0f : g_DoubleTextureCoordinates ? 1.0f / 16384.0f : 1.0f / 32768.0f);
			VFMUL_S(tempV, tempV, scaleV);
			VEXTRINS_D(scaleV, tempV, 0);
		}
		VSHUF4I_W(offsetV, scaleV, 1 << 6 | 0 << 4 | 3 << 2 | 2);
	}

	if (dec->skinInDecode)
	{
		/* The lower halves of these have to stay as they are. */
		ADDI_D(R_SP, R_SP, -64);
		for (i = 0; i < 8; i++)
			FST_D(F24 + i, R_SP, i * 8);
		load_bones(dec);
	}
}

void vertex_native_end(const VertexDecoder *dec)
{
	int i;

	if (!dec->skinInDecode)
		return;
	for (i = 0; i < 8; i++)
		FLD_D(F24 + i, R_SP, i * 8);
	ADDI_D(R_SP, R_SP, 64);
}

/* ---- Skinning ---- */

/* count weights, up to 4, as floats */
static void load_weights(int reg, int offset, int count, int bits)
{
	if (bits == 32)
	{
		if (count == 1)
			FLD_S(as_float(reg), srcReg, offset);
		else if (count == 2)
			FLD_D(as_float(reg), srcReg, offset);
		else
			VLD(reg, srcReg, offset);
		return;
	}
	/* 3 are read as 4. */
	switch (count * bits)
	{
	case 8:
		LD_BU(scratchReg, srcReg, offset);
		break;
	case 16:
		LD_HU(scratchReg, srcReg, offset);
		break;
	case 24:
	case 32:
		LD_WU(scratchReg, srcReg, offset);
		break;
	default:
		LD_D(scratchReg, srcReg, offset);
		break;
	}
	VINSGR2VR_D(reg, scratchReg, 0);
	if (bits == 8)
		VSLLWIL_HU_BU(reg, reg, 0);
	VSLLWIL_WU_HU(reg, reg, 0);
	VFFINT_S_W(reg, reg);
	VFMUL_S(reg, reg, bits == 8 ? by128V : by32768V);
}

void vertex_native_weights(const VertexDecoder *dec)
{
	const int bits = dec->weighttype == 1 ? 8 : dec->weighttype == 2 ? 16 : 32;
	int i, j;

	load_weights(weights_reg[0], dec->weightoff, dec->nweights < 4 ? dec->nweights : 4, bits);
	if (dec->nweights > 4)
	{
		load_weights(weights_reg[1], dec->weightoff + bits / 2, dec->nweights - 4, bits);
		LI_PTR(scratchReg, bones);
	}

	for (i = 0; i < dec->nweights; i++)
	{
		int row = BONES + i * 4;

		if (i >= 4)
		{
			row = V8;
			for (j = 0; j < 4; j++)
				VLD(row + j, scratchReg, (i - 4) * 64 + j * 16);
		}
		VREPLVEI_W(valueV, weights_reg[i >> 2], i & 3);
		for (j = 0; j < 4; j++)
		{
			if (i == 0)
				VFMUL_S(MATRIX + j, row + j, valueV);
			else
				VFMADD_S(MATRIX + j, row + j, valueV, MATRIX + j);
		}
	}
}

void vertex_native_transform_xyz(const VertexDecoder *dec, int offset, bool translate)
{
	int i;

	for (i = 0; i < 3; i++)
	{
		VREPLVEI_W(tempV, valueV, i);
		if (i == 0)
			VFMUL_S(V9, MATRIX, tempV);
		else
			VFMADD_S(V9, MATRIX + i, tempV, V9);
	}
	if (translate)
		VFADD_S(V9, V9, MATRIX + 3);
	VST(V9, dstReg, offset);
}

/* ---- Values ---- */

/* Two without a sign, or three with one, as floats */
static void load_uv(int reg, int offset, int bits)
{
	if (bits == 32)
	{
		FLD_D(as_float(reg), srcReg, offset);
		return;
	}
	if (bits == 8)
	{
		LD_HU(scratchReg, srcReg, offset);
		VINSGR2VR_W(reg, scratchReg, 0);
		VSLLWIL_HU_BU(reg, reg, 0);
	}
	else
		FLD_S(as_float(reg), srcReg, offset);
	VSLLWIL_WU_HU(reg, reg, 0);
	VFFINT_S_W(reg, reg);
}

static void load_xyz(int reg, int offset, int bits)
{
	if (bits == 32)
	{
		VLD(reg, srcReg, offset);
		return;
	}
	if (bits == 8)
	{
		FLD_S(as_float(reg), srcReg, offset);
		VSLLWIL_H_B(reg, reg, 0);
	}
	else
		FLD_D(as_float(reg), srcReg, offset);
	VSLLWIL_W_H(reg, reg, 0);
	VFFINT_S_W(reg, reg);
}

/* The next one times its weight, which is in weightV */
static void add_target(int target)
{
	if (target == 0)
		VFMUL_S(valueV, valueV, weightV);
	else
	{
		VFMUL_S(tempV, tempV, weightV);
		VFADD_S(valueV, valueV, tempV);
	}
}

static void load_weight(int target)
{
	VLDREPL_W(weightV, tempReg1, target * 4);
}

void vertex_native_load_uv(int offset, int bits, bool prescaled)
{
	load_uv(valueV, offset, bits);
	if (bits != 32 && !prescaled)
		VFMUL_S(valueV, valueV, bits == 8 ? by128V : by32768V);
}

void vertex_native_morph_uv(const VertexDecoder *dec, int bits, bool prescaled)
{
	int target;

	LI_PTR(tempReg1, gstate_c.morphWeights);
	for (target = 0; target < dec->morphcount; target++)
	{
		load_uv(target == 0 ? valueV : tempV, dec->onesize_ * target + dec->tcoff, bits);
		load_weight(target);
		add_target(target);
	}
	if (bits != 32 && !prescaled)
		VFMUL_S(valueV, valueV, bits == 8 ? by128V : by32768V);
}

void vertex_native_prescale_uv(void)
{
	VFMADD_S(valueV, valueV, scaleV, offsetV);
}

void vertex_native_store_uv(int offset)
{
	FST_D(valueF, dstReg, offset);
}

void vertex_native_load_xyz(int offset, int bits)
{
	load_xyz(valueV, offset, bits);
	if (bits != 32)
		VFMUL_S(valueV, valueV, bits == 8 ? by128V : by32768V);
}

void vertex_native_morph_xyz(const VertexDecoder *dec, int offset, int bits)
{
	int target;

	LI_PTR(tempReg1, gstate_c.morphWeights);
	for (target = 0; target < dec->morphcount; target++)
	{
		load_xyz(target == 0 ? valueV : tempV, dec->onesize_ * target + offset, bits);
		load_weight(target);
		if (bits != 32)
			VFMUL_S(weightV, weightV, bits == 8 ? by128V : by32768V);
		add_target(target);
	}
}

/* One more is written, which is overwritten later or is between vertices. */
void vertex_native_store_xyz(int offset)
{
	VST(valueV, dstReg, offset);
}

void vertex_native_copy_normal(const VertexDecoder *dec, int bits)
{
	const int from = dec->nrmoff;
	const int to   = dec->decFmt.nrmoff;

	switch (bits)
	{
	case 8:
		LD_W(tempReg1, srcReg, from);
		BSTRINS_D(tempReg1, R_ZERO, 31, 24);
		ST_W(tempReg1, dstReg, to);
		break;
	case 16:
		LD_D(tempReg1, srcReg, from);
		BSTRINS_D(tempReg1, R_ZERO, 63, 48);
		ST_D(tempReg1, dstReg, to);
		break;
	default:
		LD_D(tempReg1, srcReg, from);
		LD_W(tempReg2, srcReg, from + 8);
		ST_D(tempReg1, dstReg, to);
		ST_W(tempReg2, dstReg, to + 8);
		break;
	}
}

void vertex_native_to_float(int fd, int rs)
{
	MOVGR2FR_W(fd, rs);
	FFINT_S_W(fd, fd);
}

void vertex_native_truncate(int fd)
{
	FTINTRZ_W_S(fd, fd);
	FFINT_S_W(fd, fd);
}

/* ---- Colors ---- */

/* The sums are in valueV. */
static void store_color(int offset, bool has_alpha)
{
	/* With signs as long as it can be negative, and then from 0 to 255 */
	VFTINTRZ_W_S(valueV, valueV);
	VSSRANI_H_W(valueV, valueV, 0);
	VSSRANI_BU_H(valueV, valueV, 0);
	VPICKVE2GR_WU(tempReg1, valueV, 0);

	if (has_alpha)
	{
		/* -1 if it's full, and otherwise 0 */
		SRLI_D(tempReg2, tempReg1, 24);
		SLTUI(tempReg2, tempReg2, 0xFF);
		ADDI_D(tempReg2, tempReg2, -1);
		AND(fullAlphaReg, fullAlphaReg, tempReg2);
	}
	else
	{
		LI(tempReg2, 0xFF000000);
		OR(tempReg1, tempReg1, tempReg2);
	}
	ST_W(tempReg1, dstReg, offset);
}

void vertex_native_morph_color(const VertexDecoder *dec, u32 type)
{
	/* By what to multiply */
	static const MEM_ALIGNED16(float, scales[3][4]) =
	{
		{ 255.0f / 31.0f, 255.0f / 63.0f, 255.0f / 31.0f, 255.0f },
		{ 255.0f / 31.0f, 255.0f / 31.0f, 255.0f / 31.0f, 255.0f },
		{ 255.0f / 15.0f, 255.0f / 15.0f, 255.0f / 15.0f, 255.0f / 15.0f }
	};
	static const u8 bits[3][4] = { { 5, 6, 5, 0 }, { 5, 5, 5, 1 }, { 4, 4, 4, 4 } };
	const int format = type == GE_VTYPE_COL_565 ? 0 : type == GE_VTYPE_COL_5551 ? 1 : 2;
	const int count  = type == GE_VTYPE_COL_565 ? 3 : 4;
	int i, target;

	LI_PTR(tempReg1, gstate_c.morphWeights);
	if (type == GE_VTYPE_COL_8888)
	{
		for (target = 0; target < dec->morphcount; target++)
		{
			const int reg = target == 0 ? valueV : tempV;

			FLD_S(as_float(reg), srcReg, dec->onesize_ * target + dec->coloff);
			VSLLWIL_HU_BU(reg, reg, 0);
			VSLLWIL_WU_HU(reg, reg, 0);
			VFFINT_S_W(reg, reg);
			load_weight(target);
			add_target(target);
		}
		store_color(dec->decFmt.c0off, true);
		return;
	}

	VXOR_V(valueV, valueV, valueV);
	LI_PTR(tempReg2, scales[format]);
	VLD(colorV, tempReg2, 0);
	for (target = 0; target < dec->morphcount; target++)
	{
		int shift = 0;

		load_weight(target);
		LD_HU(tempReg2, srcReg, dec->onesize_ * target + dec->coloff);
		for (i = 0; i < count; i++)
		{
			BSTRPICK_D(tempReg3, tempReg2, shift + bits[format][i] - 1, shift);
			VINSGR2VR_W(tempV, tempReg3, i);
			shift += bits[format][i];
		}
		VFFINT_S_W(tempV, tempV);
		/* First the weight and then the scale, as the steps do it */
		VFMUL_S(tempV, tempV, weightV);
		VFMADD_S(valueV, tempV, colorV, valueV);
	}
	store_color(dec->decFmt.c0off, count == 4);
}

#endif
