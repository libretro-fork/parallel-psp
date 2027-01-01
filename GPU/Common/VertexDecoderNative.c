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

#if PPSSPP_ARCH(RISCV64) || PPSSPP_ARCH(LOONGARCH64)

#include <float.h>
#include <stddef.h>

#include "Common/CPUDetect.h"
#include "Common/CodeSpace.h"
#include "Common/LogC.h"
#include "GPU/Common/VertexDecoderNative.h"
#include "GPU/GPUState.h"

static code_space_t space;

/* ---- Colors: with an alpha that isn't full, fullAlphaReg gets 0. ---- */

static void comp_color8888(const VertexDecoder *dec)
{
	LWU(tempReg1, srcReg, dec->coloff);
	/* -1 if it's full, and otherwise 0 */
	SRLI(tempReg2, tempReg1, 24);
	SLTIU(tempReg2, tempReg2, 0xFF);
	ADDI(tempReg2, tempReg2, -1);
	AND(fullAlphaReg, fullAlphaReg, tempReg2);
	SW(tempReg1, dstReg, dec->decFmt.c0off);
}

static void comp_color4444(const VertexDecoder *dec)
{
	LHU(tempReg1, srcReg, dec->coloff);
	/* Each to its place */
	ANDI(tempReg2, tempReg1, 0x0F);
	ANDI(tempReg3, tempReg1, 0xF0);
	SLLI(tempReg3, tempReg3, 4);
	OR(tempReg2, tempReg2, tempReg3);
	SRLI(tempReg1, tempReg1, 8);
	ANDI(tempReg3, tempReg1, 0x0F);
	SLLI(tempReg3, tempReg3, 16);
	OR(tempReg2, tempReg2, tempReg3);
	ANDI(tempReg3, tempReg1, 0xF0);
	SLLI(tempReg3, tempReg3, 20);
	OR(tempReg2, tempReg2, tempReg3);
	/* And twice */
	SLLI(tempReg3, tempReg2, 4);
	OR(tempReg2, tempReg2, tempReg3);

	SLTIU(tempReg1, tempReg1, 0xF0);
	ADDI(tempReg1, tempReg1, -1);
	AND(fullAlphaReg, fullAlphaReg, tempReg1);
	SW(tempReg2, dstReg, dec->decFmt.c0off);
}

static void comp_color565(const VertexDecoder *dec)
{
	LHU(tempReg1, srcReg, dec->coloff);
	/* Green */
	SRLI(tempReg2, tempReg1, 5);
	ANDI(tempReg2, tempReg2, 0x3F);
	SRLI(tempReg3, tempReg2, 4);
	SLLI(tempReg3, tempReg3, 8);
	SLLI(tempReg2, tempReg2, 2 + 8);
	OR(tempReg2, tempReg2, tempReg3);
	/* Blue and red at once */
	SRLI(tempReg3, tempReg1, 11);
	ANDI(tempReg1, tempReg1, 0x1F);
	SLLI(tempReg3, tempReg3, 16);
	OR(tempReg1, tempReg1, tempReg3);
	SRLI(tempReg3, tempReg1, 2);
	SLLI(tempReg1, tempReg1, 3);
	OR(tempReg1, tempReg1, tempReg3);
	LI(tempReg3, 0x00FF00FF);
	AND(tempReg1, tempReg1, tempReg3);

	OR(tempReg1, tempReg1, tempReg2);
	LI(tempReg3, (u64)(s64)(s32)0xFF000000);
	OR(tempReg1, tempReg1, tempReg3);
	SW(tempReg1, dstReg, dec->decFmt.c0off);
}

static void comp_color5551(const VertexDecoder *dec)
{
	LHU(tempReg1, srcReg, dec->coloff);
	SRLI(tempReg2, tempReg1, 5);
	SRLI(tempReg3, tempReg1, 10);
	/* -1 with the bit for alpha, and otherwise 0 */
	SLLIW(scratchReg, tempReg1, 16);
	SRAIW(scratchReg, scratchReg, 31);
	AND(fullAlphaReg, fullAlphaReg, scratchReg);
	SLLI(scratchReg, scratchReg, 24);

	ANDI(tempReg1, tempReg1, 0x1F);
	ANDI(tempReg2, tempReg2, 0x1F);
	ANDI(tempReg3, tempReg3, 0x1F);
	SLLI(tempReg2, tempReg2, 8);
	SLLI(tempReg3, tempReg3, 16);
	OR(tempReg1, tempReg1, tempReg2);
	OR(tempReg1, tempReg1, tempReg3);
	SRLI(tempReg2, tempReg1, 2);
	SLLI(tempReg1, tempReg1, 3);
	LI(tempReg3, 0x00070707);
	AND(tempReg2, tempReg2, tempReg3);
	OR(tempReg1, tempReg1, tempReg2);
	OR(tempReg1, tempReg1, scratchReg);
	SW(tempReg1, dstReg, dec->decFmt.c0off);
}

static bool comp_color(const VertexDecoder *dec, StepFunction step)
{
	if (step == Step_Color8888)
		comp_color8888(dec);
	else if (step == Step_Color4444)
		comp_color4444(dec);
	else if (step == Step_Color565)
		comp_color565(dec);
	else if (step == Step_Color5551)
		comp_color5551(dec);
	else if (step == Step_Color8888Morph || step == Step_Color4444Morph || step == Step_Color565Morph || step == Step_Color5551Morph)
		vertex_native_morph_color(dec, dec->fmt_ & GE_VTYPE_COL_MASK);
	else
		return false;
	return true;
}

/* ---- Through mode: nothing is scaled. ---- */

/* bound = reg if that is further out. Both are from 0 to 65535. */
static void extend_bound(int bound, int reg, bool max)
{
	FixupBranch skip;

#if PPSSPP_ARCH(RISCV64)
	if (cpu_info.RiscV_Zbb)
	{
		if (max)
			MAX(bound, bound, reg);
		else
			MIN(bound, bound, reg);
		return;
	}
#endif
	skip = max ? BGE(bound, reg) : BGE(reg, bound);
	MV(bound, reg);
	SetJumpTarget(skip);
}

static void comp_through_uv16(const VertexDecoder *dec)
{
	LHU(tempReg1, srcReg, dec->tcoff);
	LHU(tempReg2, srcReg, dec->tcoff + 2);
	extend_bound(boundsMinUReg, tempReg1, false);
	extend_bound(boundsMaxUReg, tempReg1, true);
	extend_bound(boundsMinVReg, tempReg2, false);
	extend_bound(boundsMaxVReg, tempReg2, true);
	vertex_native_to_float(floatReg1, tempReg1);
	vertex_native_to_float(floatReg2, tempReg2);
	FSW(floatReg1, dstReg, dec->decFmt.uvoff);
	FSW(floatReg2, dstReg, dec->decFmt.uvoff + 4);
}

static void copy_two(int to, int from)
{
	LW(tempReg1, srcReg, from);
	LW(tempReg2, srcReg, from + 4);
	SW(tempReg1, dstReg, to);
	SW(tempReg2, dstReg, to + 4);
}

/* Everything is at 0. */
static void comp_through_xyz8(const VertexDecoder *dec)
{
	SW(R_ZERO, dstReg, dec->decFmt.posoff);
	SW(R_ZERO, dstReg, dec->decFmt.posoff + 4);
	SW(R_ZERO, dstReg, dec->decFmt.posoff + 8);
}

static void comp_through_xyz16(const VertexDecoder *dec)
{
	LH(tempReg1, srcReg, dec->posoff);
	LH(tempReg2, srcReg, dec->posoff + 2);
	/* Without a sign */
	LHU(tempReg3, srcReg, dec->posoff + 4);
	vertex_native_to_float(floatReg1, tempReg1);
	vertex_native_to_float(floatReg2, tempReg2);
	vertex_native_to_float(floatReg3, tempReg3);
	FSW(floatReg1, dstReg, dec->decFmt.posoff);
	FSW(floatReg2, dstReg, dec->decFmt.posoff + 4);
	FSW(floatReg3, dstReg, dec->decFmt.posoff + 8);
}

/* z is an integer from 0 to 65535. */
static void comp_through_xyz32(const VertexDecoder *dec)
{
	copy_two(dec->decFmt.posoff, dec->posoff);
	FLW(floatReg3, srcReg, dec->posoff + 8);
	FMAX_S(floatReg3, floatReg3, floatMinReg);
	FMIN_S(floatReg3, floatReg3, floatMaxReg);
	vertex_native_truncate(floatReg3);
	FSW(floatReg3, dstReg, dec->decFmt.posoff + 8);
}

/* ---- And otherwise ---- */

/* A position that is no number gets one, and infinity gets the largest. */
static void comp_xyz32(const VertexDecoder *dec)
{
	int i;

	for (i = 0; i < 3; i++)
	{
		FLW(floatReg1, srcReg, dec->posoff + i * 4);
		FMIN_S(floatReg1, floatReg1, floatMaxReg);
		FMAX_S(floatReg1, floatReg1, floatMinReg);
		FSW(floatReg1, dstReg, dec->decFmt.posoff + i * 4);
	}
}

/* What a step does to x, y and z or to u and v */
#define STEP_PRESCALE 1
#define STEP_MORPH 1
#define STEP_SKIN 2

typedef struct step_info
{
	StepFunction func;
	u8 bits;
	u8 flags;
} step_info_t;

static const step_info_t uv_steps[] =
{
	{ Step_TcU8ToFloat, 8, 0 },
	{ Step_TcU16ToFloat, 16, 0 },
	{ Step_TcU8Prescale, 8, STEP_PRESCALE },
	{ Step_TcU16Prescale, 16, STEP_PRESCALE },
	{ Step_TcU16DoublePrescale, 16, STEP_PRESCALE },
	{ Step_TcFloatPrescale, 32, STEP_PRESCALE }
};

static const step_info_t uv_morph_steps[] =
{
	{ Step_TcU8MorphToFloat, 8, 0 },
	{ Step_TcU16MorphToFloat, 16, 0 },
	{ Step_TcFloatMorph, 32, 0 },
	{ Step_TcU8PrescaleMorph, 8, STEP_PRESCALE },
	{ Step_TcU16PrescaleMorph, 16, STEP_PRESCALE },
	{ Step_TcU16DoublePrescaleMorph, 16, STEP_PRESCALE },
	{ Step_TcFloatPrescaleMorph, 32, STEP_PRESCALE }
};

static const step_info_t normal_steps[] =
{
	{ Step_NormalS8ToFloat, 8, 0 },
	{ Step_NormalS8Skin, 8, STEP_SKIN },
	{ Step_NormalS16Skin, 16, STEP_SKIN },
	{ Step_NormalFloatSkin, 32, STEP_SKIN },
	{ Step_NormalS8Morph, 8, STEP_MORPH },
	{ Step_NormalS16Morph, 16, STEP_MORPH },
	{ Step_NormalFloatMorph, 32, STEP_MORPH },
	{ Step_NormalS8MorphSkin, 8, STEP_MORPH | STEP_SKIN },
	{ Step_NormalS16MorphSkin, 16, STEP_MORPH | STEP_SKIN },
	{ Step_NormalFloatMorphSkin, 32, STEP_MORPH | STEP_SKIN }
};

static const step_info_t position_steps[] =
{
	{ Step_PosS8, 8, 0 },
	{ Step_PosS16, 16, 0 },
	{ Step_PosS8Skin, 8, STEP_SKIN },
	{ Step_PosS16Skin, 16, STEP_SKIN },
	{ Step_PosFloatSkin, 32, STEP_SKIN },
	{ Step_PosS8Morph, 8, STEP_MORPH },
	{ Step_PosS16Morph, 16, STEP_MORPH },
	{ Step_PosFloatMorph, 32, STEP_MORPH },
	{ Step_PosS8MorphSkin, 8, STEP_MORPH | STEP_SKIN },
	{ Step_PosS16MorphSkin, 16, STEP_MORPH | STEP_SKIN },
	{ Step_PosFloatMorphSkin, 32, STEP_MORPH | STEP_SKIN }
};

static const step_info_t *find_step(const step_info_t *steps, size_t count, StepFunction func)
{
	size_t i;

	for (i = 0; i < count; i++)
		if (steps[i].func == func)
			return &steps[i];
	return NULL;
}

#define FIND(steps, func) find_step(steps, sizeof(steps) / sizeof(steps[0]), func)

static bool is_prescaled(StepFunction func)
{
	const step_info_t *step = FIND(uv_steps, func);

	if (!step)
		step = FIND(uv_morph_steps, func);
	return step && (step->flags & STEP_PRESCALE);
}

static void comp_xyz(const VertexDecoder *dec, const step_info_t *step, int from, int to, bool translate)
{
	if (step->flags & STEP_MORPH)
		vertex_native_morph_xyz(dec, from, step->bits);
	else
		vertex_native_load_xyz(from, step->bits);
	if (step->flags & STEP_SKIN)
		vertex_native_transform_xyz(dec, to, translate);
	else
		vertex_native_store_xyz(to);
}

static bool comp_uv(const VertexDecoder *dec, StepFunction func)
{
	const step_info_t *step = FIND(uv_steps, func);

	if (step)
		vertex_native_load_uv(dec->tcoff, step->bits, (step->flags & STEP_PRESCALE) != 0);
	else
	{
		step = FIND(uv_morph_steps, func);
		if (!step)
			return false;
		vertex_native_morph_uv(dec, step->bits, (step->flags & STEP_PRESCALE) != 0);
	}
	if (step->flags & STEP_PRESCALE)
		vertex_native_prescale_uv();
	vertex_native_store_uv(dec->decFmt.uvoff);
	return true;
}

static bool comp_step(const VertexDecoder *dec, StepFunction func)
{
	const step_info_t *step;

	if (func == Step_WeightsU8Skin || func == Step_WeightsU16Skin || func == Step_WeightsFloatSkin)
		vertex_native_weights(dec);
	else if (func == Step_TcFloat || func == Step_TcFloatThrough)
		copy_two(dec->decFmt.uvoff, dec->tcoff);
	else if (func == Step_TcU16ThroughToFloat)
		comp_through_uv16(dec);
	else if (func == Step_NormalS8)
		vertex_native_copy_normal(dec, 8);
	else if (func == Step_NormalS16)
		vertex_native_copy_normal(dec, 16);
	else if (func == Step_NormalFloat)
		vertex_native_copy_normal(dec, 32);
	else if (func == Step_PosS8Through)
		comp_through_xyz8(dec);
	else if (func == Step_PosS16Through)
		comp_through_xyz16(dec);
	else if (func == Step_PosFloatThrough)
		comp_through_xyz32(dec);
	else if (func == Step_PosFloat)
		comp_xyz32(dec);
	else if ((step = FIND(normal_steps, func)) != NULL)
		comp_xyz(dec, step, dec->nrmoff, dec->decFmt.nrmoff, false);
	else if ((step = FIND(position_steps, func)) != NULL)
		comp_xyz(dec, step, dec->posoff, dec->decFmt.posoff, true);
	else
		return comp_uv(dec, func) || comp_color(dec, func);
	return true;
}

/* ---- The loop ---- */

static void move_bounds(bool load)
{
	static const struct
	{
		u8 reg;
		u8 offset;
	} bounds[4] =
	{
		{ boundsMinUReg, offsetof(KnownVertexBounds, minU) },
		{ boundsMaxUReg, offsetof(KnownVertexBounds, maxU) },
		{ boundsMinVReg, offsetof(KnownVertexBounds, minV) },
		{ boundsMaxVReg, offsetof(KnownVertexBounds, maxV) }
	};
	int i;

	LI_PTR(tempReg1, &gstate_c.vertBounds);
	for (i = 0; i < 4; i++)
	{
		if (load)
			LHU(bounds[i].reg, tempReg1, bounds[i].offset);
		else
			SH(bounds[i].reg, tempReg1, bounds[i].offset);
	}
}

JittedVertexDecoder vertex_jit_compile(const VertexDecoder *dec, s32 *size)
{
	bool prescaled = false, has_bounds = false, clamps = false;
	const u8 *start, *loop;
	int i;

	for (i = 0; i < dec->numSteps_; i++)
	{
		const StepFunction step = dec->steps_[i];

		prescaled  = prescaled || is_prescaled(step);
		has_bounds = has_bounds || step == Step_TcU16ThroughToFloat;
		clamps     = clamps || step == Step_PosFloatThrough || step == Step_PosFloat;
	}

	code_space_begin(&space, 4096);
	start = AlignCode16();
	vertex_native_begin(dec, prescaled);
	if (clamps && dec->throughmode)
	{
		FMV_W_X(floatMinReg, R_ZERO);
		QuickFLI(floatMaxReg, 65535.0f, scratchReg);
	}
	else if (clamps)
	{
		QuickFLI(floatMaxReg, FLT_MAX, scratchReg);
		FNEG_S(floatMinReg, floatMaxReg);
	}
	if (dec->col)
		LI(fullAlphaReg, 0xFF);
	if (has_bounds)
		move_bounds(true);

	loop = code_ptr;
	for (i = 0; i < dec->numSteps_; i++)
	{
		char what[256];

		if (comp_step(dec, dec->steps_[i]))
			continue;
		/* As if nothing had been */
		code_ptr = (u8 *)start;
		code_space_end(&space);
		vertex_decoder_describe(dec, what, sizeof(what));
		WARN_LOG(LOG_G3D, "Could not compile vertex decoder, failed at step %s: %s", vertex_step_name(dec->steps_[i]), what);
		return NULL;
	}

	ADDI(srcReg, srcReg, dec->size);
	ADDI(dstReg, dstReg, dec->decFmt.stride);
	ADDI(counterReg, counterReg, -1);
	BLT_TO(R_ZERO, counterReg, loop);

	if (dec->col)
	{
		FixupBranch skip = BNEZ(fullAlphaReg);

		LI_PTR(tempReg1, &gstate_c.vertexFullAlpha);
		SB(fullAlphaReg, tempReg1, 0);
		SetJumpTarget(skip);
	}
	if (has_bounds)
		move_bounds(false);
	vertex_native_end(dec);
	RET();

	FlushIcacheSection(start, code_ptr);
	*size = (s32)(code_ptr - start);
	code_space_end(&space);
	return (JittedVertexDecoder)(uintptr_t)start;
}

bool vertex_jit_init(void)
{
	return vertex_native_can() && code_space_alloc(&space, 256 * 1024);
}

void vertex_jit_free(void)
{
	code_space_free(&space);
}

void vertex_jit_clear(void)
{
	code_space_clear(&space, 0, NATIVE_BREAK);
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
