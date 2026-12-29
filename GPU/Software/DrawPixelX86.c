/* Copyright (c) 2021- PPSSPP Project.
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

#include <stddef.h>
#include <retro_miscellaneous.h>

#include "GPU/Software/SoftJit.h"

#ifdef HAVE_SOFT_JIT

#include "Common/CPUDetect.h"
#include "Common/LogC.h"
#include "Common/x64Emitter.h"
#include "GPU/GPUState.h"
#include "GPU/Software/DrawPixel.h"
#include "GPU/ge_constants.h"

/* This is used to add a fixed point 0.5 (as s.11.4) for blend factors to multiply accurately. */
static const u8 *constBlendHalf_11_4s_;
/* This is used for shifted blend factors, to inverse them. */
static const u8 *constBlendInvert_11_4s_;

/* Used for any test failure. */
static FixupBranch discards[32];
static int num_discards;
/* Used in Jit_ApplyLogicOp() to skip the standard MOV/OR write. */
static FixupBranch skipWrites[16];
static int numSkipWrites;

static int stackIDOffset_;
static bool colorIs16Bit_;

static X64Reg get_pixel_id(void);
static void unlock_pixel_id(X64Reg *r);
static X64Reg GetColorOff(const PixelFuncID *id);
static X64Reg GetDepthOff(const PixelFuncID *id);
static X64Reg GetDestStencil(const PixelFuncID *id);
static bool Jit_ApplyDepthRange(const PixelFuncID *id);
static bool Jit_AlphaTest(const PixelFuncID *id);
static bool Jit_ColorTest(const PixelFuncID *id);
static bool Jit_ApplyFog(const PixelFuncID *id);
static bool Jit_StencilAndDepthTest(const PixelFuncID *id);
static bool Jit_StencilTest(const PixelFuncID *id, X64Reg stencilReg, X64Reg maskedReg);
static bool Jit_DepthTestForStencil(const PixelFuncID *id, X64Reg stencilReg);
static bool Jit_ApplyStencilOp(const PixelFuncID *id, GEStencilOp op, X64Reg stencilReg);
static bool Jit_WriteStencilOnly(const PixelFuncID *id, X64Reg stencilReg);
static bool Jit_DepthTest(const PixelFuncID *id);
static bool Jit_WriteDepth(const PixelFuncID *id);
static bool Jit_AlphaBlend(const PixelFuncID *id);
static bool Jit_BlendFactor(const PixelFuncID *id, X64Reg factorReg, X64Reg dstReg, PixelBlendFactor factor);
static bool Jit_DstBlendFactor(const PixelFuncID *id, X64Reg srcFactorReg, X64Reg dstFactorReg, X64Reg dstReg);
static bool Jit_Dither(const PixelFuncID *id);
static bool Jit_WriteColor(const PixelFuncID *id);
static bool Jit_ApplyLogicOp(const PixelFuncID *id, X64Reg colorReg, X64Reg maskReg);
static bool Jit_ConvertTo565(const PixelFuncID *id, X64Reg colorReg, X64Reg temp1Reg, X64Reg temp2Reg);
static bool Jit_ConvertTo5551(const PixelFuncID *id, X64Reg colorReg, X64Reg temp1Reg, X64Reg temp2Reg, bool keepAlpha);
static bool Jit_ConvertTo4444(const PixelFuncID *id, X64Reg colorReg, X64Reg temp1Reg, X64Reg temp2Reg, bool keepAlpha);
static bool Jit_ConvertFrom565(const PixelFuncID *id, X64Reg colorReg, X64Reg temp1Reg, X64Reg temp2Reg);
static bool Jit_ConvertFrom5551(const PixelFuncID *id, X64Reg colorReg, X64Reg temp1Reg, X64Reg temp2Reg, bool keepAlpha);
static bool Jit_ConvertFrom4444(const PixelFuncID *id, X64Reg colorReg, X64Reg temp1Reg, X64Reg temp2Reg, bool keepAlpha);

static void discard(void)
{
	discards[num_discards++] = J(true);
}

static void discard_if(CCFlags cc)
{
	discards[num_discards++] = J_CC(cc, true);
}

void pixel_compile_reset(void)
{
	constBlendHalf_11_4s_ = NULL;
	constBlendInvert_11_4s_ = NULL;
}

static void write_constant_pool(void)
{
	soft_const_8x16(&constBlendHalf_11_4s_, 1 << 3);
	soft_const_8x16(&constBlendInvert_11_4s_, 0xFF << 4);
}

static const int args[] = { GEN_ARG_X, GEN_ARG_Y, GEN_ARG_Z, GEN_ARG_FOG, VEC_ARG_COLOR, GEN_ARG_ID };
#if PPSSPP_PLATFORM(WINDOWS)
static const int vecSaved[] = { XMM6, XMM7, XMM8, XMM9, XMM10, XMM11, XMM12, XMM13, XMM14, XMM15 };
static const int genSaved[] = { R12, R13, R14, R15 };
#endif

const u8 *pixel_compile(code_space_t *space, const PixelFuncID *id)
{
	u8 *resetPos;
	const u8 *start;
	bool success;
	X64Reg argColorReg;

	/* Setup the reg cache and disallow spill for arguments. */
	RC_SETUP_ABI(args);

	code_space_begin(space, 64);
	write_constant_pool();
	resetPos = AlignCode16();
	code_space_end(space);

	success = true;

#if PPSSPP_PLATFORM(WINDOWS)
	/* RET + Windows reserves space to save args, half of 1 xmm + 4 ints before the id. */
	if (id->hasStencilTestMask)
		stackIDOffset_ = soft_prolog(space, vecSaved, ARRAY_SIZE(vecSaved), genSaved, ARRAY_SIZE(genSaved));
	else
		stackIDOffset_ = soft_prolog(space, NULL, 0, NULL, 0);
	stackIDOffset_ += 8 + 8 + 4 * PTRBITS / 8;
#if SOFTRAST_VECTOR_ARGS_BY_REF
	/* The color's address, in its position's stack slot just before the id's. RAX is no argument. */
	{
		X64Reg colorReg = rc_find(VEC_ARG_COLOR);

		MOV(PTRBITS, R(RAX), MDisp(RSP, stackIDOffset_ - PTRBITS / 8));
		MOVDQU(colorReg, MatR(RAX));
		rc_unlock(&colorReg, VEC_ARG_COLOR);
	}
#endif
#else
	soft_prolog(space, NULL, 0, NULL, 0);
	stackIDOffset_ = -1;
#endif

	/* Start with the depth range. */
	success = success && Jit_ApplyDepthRange(id);

	/* Next, let's clamp the color (might affect alpha test, and everything expects it clamped.)
	 * We simply convert to 4x8-bit to clamp.  Everything else expects color in this format. */
	argColorReg = rc_find(VEC_ARG_COLOR);
	PACKSSDW(argColorReg, R(argColorReg));
	PACKUSWB(argColorReg, R(argColorReg));
	rc_unlock(&argColorReg, VEC_ARG_COLOR);
	colorIs16Bit_ = false;

	success = success && Jit_AlphaTest(id);
	/* Fog is applied prior to color test.  Maybe before alpha test too, but it doesn't affect it... */
	success = success && Jit_ApplyFog(id);
	success = success && Jit_ColorTest(id);

	if (id->stencilTest && !id->clearMode)
		success = success && Jit_StencilAndDepthTest(id);
	else if (!id->clearMode)
		success = success && Jit_DepthTest(id);
	success = success && Jit_WriteDepth(id);

	success = success && Jit_AlphaBlend(id);
	success = success && Jit_Dither(id);
	success = success && Jit_WriteColor(id);

	while (num_discards)
		SetJumpTarget(discards[--num_discards]);

	rc_force_release(GEN_ARG_ID);

	if (!success)
	{
		char desc[SOFT_DESC_SIZE];

		describe_pixel_func_id(id, desc, sizeof(desc));
		ERROR_LOG(LOG_G3D, "Could not compile pixel func: %s", desc);

		rc_reset();
		code_ptr = resetPos;
		code_space_end(space);
		return NULL;
	}

	start = soft_epilog(space);
	rc_reset();
	return start;
}

static X64Reg get_pixel_id(void)
{
	if (rc_has(GEN_ARG_ID))
		return rc_find(GEN_ARG_ID);
	if (!rc_has(GEN_ID))
	{
		X64Reg r = rc_alloc(GEN_ID);

		MOV(PTRBITS, R(r), MDisp(RSP, stackIDOffset_));
		return r;
	}
	return rc_find(GEN_ID);
}

static void unlock_pixel_id(X64Reg *r)
{
	if (rc_has(GEN_ARG_ID))
		rc_unlock(r, GEN_ARG_ID);
	else
		rc_unlock(r, GEN_ID);
}

static X64Reg GetColorOff(const PixelFuncID *id)
{
	if (!rc_has(GEN_COLOR_OFF))
	{
		X64Reg argYReg, r, argXReg, temp;

		if (id->useStandardStride && !id->dithering)
		{
			bool loadDepthOff = id->depthWrite || (id->depthTestFunc != GE_COMP_ALWAYS && !id->earlyZChecks);
			X64Reg depthTemp = INVALID_REG;
			X64Reg argYReg = rc_find(GEN_ARG_Y);
			X64Reg argXReg = rc_find(GEN_ARG_X);

			/* In this mode, we force argXReg to the off, and throw away argYReg. */
			SHL(32, R(argYReg), Imm8(9));
			ADD(32, R(argXReg), R(argYReg));

			/* Now add the pointer for the color buffer. */
			if (loadDepthOff)
			{
				depthTemp = rc_alloc(GEN_DEPTH_OFF);
				if (RipAccessible(&fb.data) && RipAccessible(&depthbuf.data))
					MOV(PTRBITS, R(argYReg), M(&fb.data));
				else
				{
					MOV(PTRBITS, R(depthTemp), ImmPtr(&fb.data));
					MOV(PTRBITS, R(argYReg), MatR(depthTemp));
				}
			}
			else
			{
				if (RipAccessible(&fb.data))
					MOV(PTRBITS, R(argYReg), M(&fb.data));
				else
				{
					MOV(PTRBITS, R(argYReg), ImmPtr(&fb.data));
					MOV(PTRBITS, R(argYReg), MatR(argYReg));
				}
			}
			LEA(PTRBITS, argYReg, MComplex(argYReg, argXReg, id->fbFormat == GE_FORMAT_8888 ? 4 : 2, 0));
			/* With that, argYOff is now GEN_COLOR_OFF. */
			rc_unlock(&argYReg, GEN_ARG_Y);
			rc_change(GEN_ARG_Y, GEN_COLOR_OFF);
			/* Retain it, because we can't recalculate this. */
			rc_force_retain(GEN_COLOR_OFF);

			/* Next, also calculate the depth offset, unless we won't need it at all. */
			if (loadDepthOff)
			{
				if (RipAccessible(&fb.data) && RipAccessible(&depthbuf.data))
					MOV(PTRBITS, R(depthTemp), M(&depthbuf.data));
				else
					MOV(PTRBITS, R(depthTemp), MDisp(depthTemp, (int)((const u8 *)&depthbuf.data - (const u8 *)&fb.data)));
				LEA(PTRBITS, argXReg, MComplex(depthTemp, argXReg, 2, 0));
				rc_release(&depthTemp, GEN_DEPTH_OFF);

				/* Okay, same deal - release as GEN_DEPTH_OFF and force retain it. */
				rc_unlock(&argXReg, GEN_ARG_X);
				rc_change(GEN_ARG_X, GEN_DEPTH_OFF);
				rc_force_retain(GEN_DEPTH_OFF);
			}
			else
			{
				rc_unlock(&argXReg, GEN_ARG_X);
				rc_force_release(GEN_ARG_X);
			}

			return rc_find(GEN_COLOR_OFF);
		}

		argYReg = rc_find(GEN_ARG_Y);
		r = rc_alloc(GEN_COLOR_OFF);
		if (id->useStandardStride)
		{
			MOV(32, R(r), R(argYReg));
			SHL(32, R(r), Imm8(9));
		}
		else
		{
			if (rc_has(GEN_ARG_ID) || rc_has(GEN_ID))
			{
				X64Reg idReg = get_pixel_id();

				MOVZX(32, 16, r, MDisp(idReg, offsetof(PixelFuncID, cached.framebufStride)));
				unlock_pixel_id(&idReg);
			}
			else
			{
				MOV(PTRBITS, R(r), MDisp(RSP, stackIDOffset_));
				MOVZX(32, 16, r, MDisp(r, offsetof(PixelFuncID, cached.framebufStride)));
			}

			IMUL_R(32, r, R(argYReg));
		}
		rc_unlock(&argYReg, GEN_ARG_Y);

		argXReg = rc_find(GEN_ARG_X);
		ADD(32, R(r), R(argXReg));
		rc_unlock(&argXReg, GEN_ARG_X);

		temp = rc_alloc(GEN_TEMP_HELPER);
		if (RipAccessible(&fb.data))
			MOV(PTRBITS, R(temp), M(&fb.data));
		else
		{
			MOV(PTRBITS, R(temp), ImmPtr(&fb.data));
			MOV(PTRBITS, R(temp), MatR(temp));
		}
		LEA(PTRBITS, r, MComplex(temp, r, id->fbFormat == GE_FORMAT_8888 ? 4 : 2, 0));
		rc_release(&temp, GEN_TEMP_HELPER);

		return r;
	}
	return rc_find(GEN_COLOR_OFF);
}

static X64Reg GetDepthOff(const PixelFuncID *id)
{
	if (!rc_has(GEN_DEPTH_OFF))
	{
		X64Reg argYReg, r, argXReg, temp;

		/* If both color and depth use 512, the offsets are the same. */
		if (id->useStandardStride && !id->dithering)
		{
			/* Calculate once inside GetColorOff(). */
			X64Reg colorOffReg = GetColorOff(id);

			rc_unlock(&colorOffReg, GEN_COLOR_OFF);
			return rc_find(GEN_DEPTH_OFF);
		}

		argYReg = rc_find(GEN_ARG_Y);
		r = rc_alloc(GEN_DEPTH_OFF);
		if (id->useStandardStride)
		{
			MOV(32, R(r), R(argYReg));
			SHL(32, R(r), Imm8(9));
		}
		else
		{
			if (rc_has(GEN_ARG_ID) || rc_has(GEN_ID))
			{
				X64Reg idReg = get_pixel_id();

				MOVZX(32, 16, r, MDisp(idReg, offsetof(PixelFuncID, cached.depthbufStride)));
				unlock_pixel_id(&idReg);
			}
			else
			{
				MOV(PTRBITS, R(r), MDisp(RSP, stackIDOffset_));
				MOVZX(32, 16, r, MDisp(r, offsetof(PixelFuncID, cached.depthbufStride)));
			}

			IMUL_R(32, r, R(argYReg));
		}
		rc_unlock(&argYReg, GEN_ARG_Y);

		argXReg = rc_find(GEN_ARG_X);
		ADD(32, R(r), R(argXReg));
		rc_unlock(&argXReg, GEN_ARG_X);

		temp = rc_alloc(GEN_TEMP_HELPER);
		if (RipAccessible(&depthbuf.data))
			MOV(PTRBITS, R(temp), M(&depthbuf.data));
		else
		{
			MOV(PTRBITS, R(temp), ImmPtr(&depthbuf.data));
			MOV(PTRBITS, R(temp), MatR(temp));
		}
		LEA(PTRBITS, r, MComplex(temp, r, 2, 0));
		rc_release(&temp, GEN_TEMP_HELPER);

		return r;
	}
	return rc_find(GEN_DEPTH_OFF);
}

static X64Reg GetDestStencil(const PixelFuncID *id)
{
	X64Reg colorOffReg, stencilReg;

	/* Skip if 565, since stencil is fixed zero. */
	if (id->fbFormat == GE_FORMAT_565)
		return INVALID_REG;

	colorOffReg = GetColorOff(id);
	stencilReg = rc_alloc(GEN_STENCIL);
	if (id->fbFormat == GE_FORMAT_8888)
		MOVZX(32, 8, stencilReg, MDisp(colorOffReg, 3));
	else if (id->fbFormat == GE_FORMAT_5551)
	{
		MOVZX(32, 8, stencilReg, MDisp(colorOffReg, 1));
		SAR(8, R(stencilReg), Imm8(7));
	}
	else if (id->fbFormat == GE_FORMAT_4444)
	{
		X64Reg temp;

		MOVZX(32, 8, stencilReg, MDisp(colorOffReg, 1));
		SHR(32, R(stencilReg), Imm8(4));
		temp = rc_alloc(GEN_TEMP_HELPER);
		MOV(32, R(temp), R(stencilReg));
		SHL(32, R(temp), Imm8(4));
		OR(32, R(stencilReg), R(temp));
		rc_release(&temp, GEN_TEMP_HELPER);
	}
	rc_unlock(&colorOffReg, GEN_COLOR_OFF);

	return stencilReg;
}

static bool Jit_ApplyDepthRange(const PixelFuncID *id)
{
	if (id->applyDepthRange && !id->earlyZChecks)
	{
		X64Reg argZReg = rc_find(GEN_ARG_Z);
		X64Reg idReg = get_pixel_id();

		/* We expanded this to 32 bits, so it's convenient to compare. */
		CMP(32, R(argZReg), MDisp(idReg, offsetof(PixelFuncID, cached.minz)));
		discard_if(CC_L);

		/* We load the low 16 bits, but compare all 32 of z.  Above handles < 0. */
		CMP(32, R(argZReg), MDisp(idReg, offsetof(PixelFuncID, cached.maxz)));
		discard_if(CC_G);

		unlock_pixel_id(&idReg);
		rc_unlock(&argZReg, GEN_ARG_Z);
	}

	/* Since this is early on, try to free up the z reg if we don't need it anymore. */
	if (id->clearMode && !id->depthWrite)
		rc_force_release(GEN_ARG_Z);
	else if (!id->clearMode && !id->depthWrite && (id->depthTestFunc == GE_COMP_ALWAYS || id->earlyZChecks))
		rc_force_release(GEN_ARG_Z);

	return true;
}

static bool Jit_AlphaTest(const PixelFuncID *id)
{
	X64Reg alphaReg;

	/* Take care of ALWAYS/NEVER first.  ALWAYS is common, means disabled. */
	switch (id->alphaTestFunc)
	{
	case GE_COMP_NEVER:
		discard();
		return true;

	case GE_COMP_ALWAYS:
		return true;

	default:
		break;
	}

	/* Load alpha into its own general reg. */
	if (rc_has(GEN_SRC_ALPHA))
		alphaReg = rc_find(GEN_SRC_ALPHA);
	else
	{
		X64Reg argColorReg;

		alphaReg = rc_alloc(GEN_SRC_ALPHA);
		argColorReg = rc_find(VEC_ARG_COLOR);
		MOVD_xmm_ST(R(alphaReg), argColorReg);
		rc_unlock(&argColorReg, VEC_ARG_COLOR);
		SHR(32, R(alphaReg), Imm8(24));
	}

	if (id->hasAlphaTestMask)
	{
		/* Unfortunate, we'll need pixelID to load the mask.
		 * Note: we leave the ALPHA purpose untouched and free it, because later code may reuse. */
		X64Reg idReg = get_pixel_id();
		X64Reg maskedReg = rc_alloc(GEN_TEMP0);

		MOVZX(32, 8, maskedReg, MDisp(idReg, offsetof(PixelFuncID, cached.alphaTestMask)));
		unlock_pixel_id(&idReg);
		AND(32, R(maskedReg), R(alphaReg));
		rc_unlock(&alphaReg, GEN_SRC_ALPHA);

		/* Okay now do the rest using the masked reg, which we modified. */
		alphaReg = maskedReg;
	}

	/* We hardcode the ref into this jit func. */
	CMP(8, R(alphaReg), Imm8(id->alphaTestRef));
	if (id->hasAlphaTestMask)
		rc_release(&alphaReg, GEN_TEMP0);
	else
		rc_unlock(&alphaReg, GEN_SRC_ALPHA);

	switch (id->alphaTestFunc)
	{
	case GE_COMP_NEVER:
	case GE_COMP_ALWAYS:
		break;

	case GE_COMP_EQUAL:
		discard_if(CC_NE);
		break;

	case GE_COMP_NOTEQUAL:
		discard_if(CC_E);
		break;

	case GE_COMP_LESS:
		discard_if(CC_AE);
		break;

	case GE_COMP_LEQUAL:
		discard_if(CC_A);
		break;

	case GE_COMP_GREATER:
		discard_if(CC_BE);
		break;

	case GE_COMP_GEQUAL:
		discard_if(CC_B);
		break;
	}

	return true;
}

static bool Jit_ColorTest(const PixelFuncID *id)
{
	X64Reg idReg, funcReg, maskReg, refReg, argColorReg;
	FixupBranch skip, doEqual, skip2;

	if (!id->colorTest || id->clearMode)
		return true;

	/* We'll have 4 with fog released, so we're using them all... */
	idReg = get_pixel_id();
	funcReg = rc_alloc(GEN_TEMP0);
	maskReg = rc_alloc(GEN_TEMP1);
	refReg = rc_alloc(GEN_TEMP2);

	/* First, load the registers: mask and ref. */
	MOV(32, R(maskReg), MDisp(idReg, offsetof(PixelFuncID, cached.colorTestMask)));
	MOV(32, R(refReg), MDisp(idReg, offsetof(PixelFuncID, cached.colorTestRef)));

	argColorReg = rc_find(VEC_ARG_COLOR);
	if (colorIs16Bit_)
	{
		/* If it's expanded, we need to clamp anyway if it was fogged. */
		PACKUSWB(argColorReg, R(argColorReg));
		colorIs16Bit_ = false;
	}

	/* Temporarily abuse funcReg to grab the color into maskReg. */
	MOVD_xmm_ST(R(funcReg), argColorReg);
	AND(32, R(maskReg), R(funcReg));
	rc_unlock(&argColorReg, VEC_ARG_COLOR);

	/* Now that we're setup, get the func and follow it. */
	MOVZX(32, 8, funcReg, MDisp(idReg, offsetof(PixelFuncID, cached.colorTestFunc)));
	unlock_pixel_id(&idReg);

	CMP(8, R(funcReg), Imm8(GE_COMP_ALWAYS));
	/* Discard for GE_COMP_NEVER... */
	discard_if(CC_B);
	skip = J_CC(CC_E, false);

	CMP(8, R(funcReg), Imm8(GE_COMP_EQUAL));
	doEqual = J_CC(CC_E, false);
	rc_release(&funcReg, GEN_TEMP0);

	/* The not equal path here... if they are equal, we discard. */
	CMP(32, R(refReg), R(maskReg));
	discard_if(CC_E);
	skip2 = J(false);

	SetJumpTarget(doEqual);
	CMP(32, R(refReg), R(maskReg));
	discard_if(CC_NE);

	rc_release(&maskReg, GEN_TEMP1);
	rc_release(&refReg, GEN_TEMP2);

	SetJumpTarget(skip);
	SetJumpTarget(skip2);

	return true;
}

static bool Jit_ApplyFog(const PixelFuncID *id)
{
	X64Reg fogColorReg, idReg, invertReg, argColorReg, alphaReg, fogMultReg, argFogReg;

	if (!id->applyFog)
	{
		/* Okay, anyone can use the fog register then. */
		rc_force_release(GEN_ARG_FOG);
		return true;
	}

	/* Load fog and expand to 16 bit.  Ignore the high 8 bits, which'll match up with A. */
	fogColorReg = rc_alloc(VEC_TEMP1);
	idReg = get_pixel_id();
	if (cpu_info.bSSE4_1)
		PMOVZXBW(fogColorReg, MDisp(idReg, offsetof(PixelFuncID, cached.fogColor)));
	else
	{
		X64Reg zeroReg = soft_zero_vec();

		MOVD_xmm(fogColorReg, MDisp(idReg, offsetof(PixelFuncID, cached.fogColor)));
		PUNPCKLBW(fogColorReg, R(zeroReg));
		rc_unlock(&zeroReg, VEC_ZERO);
	}
	unlock_pixel_id(&idReg);

	/* Load a set of 255s at 16 bit into a reg for later... */
	invertReg = rc_alloc(VEC_TEMP2);
	PCMPEQW(invertReg, R(invertReg));
	PSRLW_I(invertReg, 8);

	/* Expand (we clamped) color to 16 bit as well, so we can multiply with fog. */
	argColorReg = rc_find(VEC_ARG_COLOR);
	if (!colorIs16Bit_)
	{
		if (cpu_info.bSSE4_1)
			PMOVZXBW(argColorReg, R(argColorReg));
		else
		{
			X64Reg zeroReg = soft_zero_vec();

			PUNPCKLBW(argColorReg, R(zeroReg));
			rc_unlock(&zeroReg, VEC_ZERO);
		}
		colorIs16Bit_ = true;
	}

	/* Save A so we can put it back, we don't "fog" A. */
	if (rc_has(GEN_SRC_ALPHA))
		alphaReg = rc_find(GEN_SRC_ALPHA);
	else
	{
		alphaReg = rc_alloc(GEN_SRC_ALPHA);
		PEXTRW(alphaReg, argColorReg, 3);
	}

	/* Okay, let's broadcast fog to an XMM. */
	fogMultReg = rc_alloc(VEC_TEMP3);
	argFogReg = rc_find(GEN_ARG_FOG);
	MOVD_xmm(fogMultReg, R(argFogReg));
	PSHUFLW(fogMultReg, R(fogMultReg), _MM_SHUFFLE(0, 0, 0, 0));
	rc_unlock(&argFogReg, GEN_ARG_FOG);
	/* We can free up the actual fog reg now. */
	rc_force_release(GEN_ARG_FOG);

	/* Our goal here is to calculate this formula:
	 * (argColor * fog + fogColor * (255 - fog) + 255) / 256 */

	/* Now we multiply the existing color by fog... */
	PMULLW(argColorReg, R(fogMultReg));
	/* Before inversing, let's add that 255 we loaded in as well, since we have it. */
	PADDW(argColorReg, R(invertReg));
	/* And then inverse the fog value using those 255s, and multiply by fog color. */
	PSUBW(invertReg, R(fogMultReg));
	PMULLW(fogColorReg, R(invertReg));
	/* At this point, argColorReg and fogColorReg are multiplied at 16-bit, so we need to sum. */
	PADDW(argColorReg, R(fogColorReg));
	rc_release(&fogColorReg, VEC_TEMP1);
	rc_release(&invertReg, VEC_TEMP2);
	rc_release(&fogMultReg, VEC_TEMP3);

	/* Now we simply divide by 256, or in other words shift by 8. */
	PSRLW_I(argColorReg, 8);

	/* Okay, put A back in, we'll shrink it to 8888 when needed. */
	PINSRW(argColorReg, R(alphaReg), 3);
	rc_unlock(&argColorReg, VEC_ARG_COLOR);

	/* We most likely won't use alphaReg again. */
	rc_unlock(&alphaReg, GEN_SRC_ALPHA);

	return true;
}

static bool Jit_StencilAndDepthTest(const PixelFuncID *id)
{
	X64Reg stencilReg = GetDestStencil(id);
	X64Reg maskedReg = stencilReg;
	bool success;

	if (id->hasStencilTestMask && stencilReg != INVALID_REG)
	{
		X64Reg idReg = get_pixel_id();

		maskedReg = rc_alloc(GEN_TEMP0);
		MOV(32, R(maskedReg), R(stencilReg));
		AND(8, R(maskedReg), MDisp(idReg, offsetof(PixelFuncID, cached.stencilTestMask)));
		unlock_pixel_id(&idReg);
	}

	success = true;
	success = success && Jit_StencilTest(id, stencilReg, maskedReg);
	if (maskedReg != stencilReg)
		rc_release(&maskedReg, GEN_TEMP0);

	/* Next up, the depth test. */
	if (stencilReg == INVALID_REG)
	{
		/* Just use the standard one, since we don't need to write stencil.
		 * We also don't need to worry about cleanup either. */
		return success && Jit_DepthTest(id);
	}

	success = success && Jit_DepthTestForStencil(id, stencilReg);
	success = success && Jit_ApplyStencilOp(id, id->zPass, stencilReg);

	/* At this point, stencilReg can't be spilled.  It contains the updated value. */
	rc_unlock(&stencilReg, GEN_STENCIL);
	rc_force_retain(GEN_STENCIL);

	return success;
}

static bool Jit_StencilTest(const PixelFuncID *id, X64Reg stencilReg, X64Reg maskedReg)
{
	bool hasFixedResult = false;
	bool fixedResult = false;
	FixupBranch toPass;
	bool hadColorOffReg, hadIdReg, success;

	if (stencilReg == INVALID_REG)
	{
		/* This means stencil is a fixed value 0. */
		hasFixedResult = true;
		switch (id->stencilTestFunc)
		{
		case GE_COMP_NEVER: fixedResult = false; break;
		case GE_COMP_ALWAYS: fixedResult = true; break;
		case GE_COMP_EQUAL: fixedResult = id->stencilTestRef == 0; break;
		case GE_COMP_NOTEQUAL: fixedResult = id->stencilTestRef != 0; break;
		case GE_COMP_LESS: fixedResult = false; break;
		case GE_COMP_LEQUAL: fixedResult = id->stencilTestRef == 0; break;
		case GE_COMP_GREATER: fixedResult = id->stencilTestRef != 0; break;
		case GE_COMP_GEQUAL: fixedResult = true; break;
		}
	}
	else if (id->stencilTestFunc == GE_COMP_ALWAYS)
	{
		/* Fairly common, skip the CMP. */
		hasFixedResult = true;
		fixedResult = true;
	}
	else
	{
		/* Reversed here because of the imm, so tests below are reversed. */
		CMP(8, R(maskedReg), Imm8(id->stencilTestRef));
		switch (id->stencilTestFunc)
		{
		case GE_COMP_NEVER:
			hasFixedResult = true;
			fixedResult = false;
			break;

		case GE_COMP_ALWAYS:
			break;

		case GE_COMP_EQUAL:
			toPass = J_CC(CC_E, false);
			break;

		case GE_COMP_NOTEQUAL:
			toPass = J_CC(CC_NE, false);
			break;

		case GE_COMP_LESS:
			toPass = J_CC(CC_A, false);
			break;

		case GE_COMP_LEQUAL:
			toPass = J_CC(CC_AE, false);
			break;

		case GE_COMP_GREATER:
			toPass = J_CC(CC_B, false);
			break;

		case GE_COMP_GEQUAL:
			toPass = J_CC(CC_BE, false);
			break;
		}
	}

	if (hasFixedResult && !fixedResult && stencilReg == INVALID_REG)
	{
		discard();
		return true;
	}

	hadColorOffReg = rc_has(GEN_COLOR_OFF);
	hadIdReg = rc_has(GEN_ID);

	success = true;
	if (stencilReg != INVALID_REG && (!hasFixedResult || !fixedResult))
	{
		/* This is the fail path. */
		success = success && Jit_ApplyStencilOp(id, id->sFail, stencilReg);
		success = success && Jit_WriteStencilOnly(id, stencilReg);

		discard();
	}

	/* If we allocated either id or colorOff in the conditional, forget. */
	if (!hadColorOffReg && rc_has(GEN_COLOR_OFF))
		rc_change(GEN_COLOR_OFF, GEN_INVALID);
	if (!hadIdReg && rc_has(GEN_ID))
		rc_change(GEN_ID, GEN_INVALID);

	if (!hasFixedResult)
		SetJumpTarget(toPass);
	return success;
}

static bool Jit_DepthTestForStencil(const PixelFuncID *id, X64Reg stencilReg)
{
	X64Reg depthOffReg, argZReg;
	FixupBranch skip;
	bool hadColorOffReg, hadIdReg, success;

	if (id->depthTestFunc == GE_COMP_ALWAYS || id->earlyZChecks)
		return true;

	depthOffReg = GetDepthOff(id);
	argZReg = rc_find(GEN_ARG_Z);
	CMP(16, R(argZReg), MatR(depthOffReg));
	rc_unlock(&depthOffReg, GEN_DEPTH_OFF);
	rc_unlock(&argZReg, GEN_ARG_Z);

	/* We discard the opposite of the passing test. */
	switch (id->depthTestFunc)
	{
	case GE_COMP_NEVER:
		/* Shouldn't happen, just do an extra CMP. */
		CMP(32, R(RAX), R(RAX));
		/* This is just to have a skip that is valid. */
		skip = J_CC(CC_NE, false);
		break;

	case GE_COMP_ALWAYS:
		/* Shouldn't happen, just do an extra CMP. */
		CMP(32, R(RAX), R(RAX));
		skip = J_CC(CC_E, false);
		break;

	case GE_COMP_EQUAL:
		skip = J_CC(CC_E, false);
		break;

	case GE_COMP_NOTEQUAL:
		skip = J_CC(CC_NE, false);
		break;

	case GE_COMP_LESS:
		skip = J_CC(CC_B, false);
		break;

	case GE_COMP_LEQUAL:
		skip = J_CC(CC_BE, false);
		break;

	case GE_COMP_GREATER:
		skip = J_CC(CC_A, false);
		break;

	case GE_COMP_GEQUAL:
		skip = J_CC(CC_AE, false);
		break;
	}

	hadColorOffReg = rc_has(GEN_COLOR_OFF);
	hadIdReg = rc_has(GEN_ID);

	success = true;
	success = success && Jit_ApplyStencilOp(id, id->zFail, stencilReg);
	success = success && Jit_WriteStencilOnly(id, stencilReg);
	discard();

	/* If we allocated either id or colorOff in the conditional, forget. */
	if (!hadColorOffReg && rc_has(GEN_COLOR_OFF))
		rc_change(GEN_COLOR_OFF, GEN_INVALID);
	if (!hadIdReg && rc_has(GEN_ID))
		rc_change(GEN_ID, GEN_INVALID);

	SetJumpTarget(skip);

	/* Like in Jit_DepthTest(), at this point we may not need this reg anymore. */
	if (!id->depthWrite)
		rc_force_release(GEN_ARG_Z);

	return success;
}

static bool Jit_ApplyStencilOp(const PixelFuncID *id, GEStencilOp op, X64Reg stencilReg)
{
	FixupBranch skip;

	switch (op)
	{
	case GE_STENCILOP_KEEP:
		/* Nothing to do. */
		break;

	case GE_STENCILOP_ZERO:
		XOR(32, R(stencilReg), R(stencilReg));
		break;

	case GE_STENCILOP_REPLACE:
		if (id->hasStencilTestMask)
		{
			/* Load the unmasked value. */
			X64Reg idReg = get_pixel_id();

			MOVZX(32, 8, stencilReg, MDisp(idReg, offsetof(PixelFuncID, cached.stencilRef)));
			unlock_pixel_id(&idReg);
		}
		else
			MOV(8, R(stencilReg), Imm8(id->stencilTestRef));
		break;

	case GE_STENCILOP_INVERT:
		NOT(8, R(stencilReg));
		break;

	case GE_STENCILOP_INCR:
		switch (id->fbFormat)
		{
		case GE_FORMAT_565:
			break;

		case GE_FORMAT_5551:
			MOV(8, R(stencilReg), Imm8(0xFF));
			break;

		case GE_FORMAT_4444:
			CMP(8, R(stencilReg), Imm8(0xF0));
			skip = J_CC(CC_AE, false);
			ADD(8, R(stencilReg), Imm8(0x11));
			SetJumpTarget(skip);
			break;

		case GE_FORMAT_8888:
			CMP(8, R(stencilReg), Imm8(0xFF));
			skip = J_CC(CC_E, false);
			ADD(8, R(stencilReg), Imm8(0x01));
			SetJumpTarget(skip);
			break;
		}
		break;

	case GE_STENCILOP_DECR:
		switch (id->fbFormat)
		{
		case GE_FORMAT_565:
			break;

		case GE_FORMAT_5551:
			XOR(32, R(stencilReg), R(stencilReg));
			break;

		case GE_FORMAT_4444:
			CMP(8, R(stencilReg), Imm8(0x11));
			skip = J_CC(CC_B, false);
			SUB(8, R(stencilReg), Imm8(0x11));
			SetJumpTarget(skip);
			break;

		case GE_FORMAT_8888:
			CMP(8, R(stencilReg), Imm8(0x00));
			skip = J_CC(CC_E, false);
			SUB(8, R(stencilReg), Imm8(0x01));
			SetJumpTarget(skip);
			break;
		}
		break;
	}

	return true;
}

static bool Jit_WriteStencilOnly(const PixelFuncID *id, X64Reg stencilReg)
{
	/* It's okay to destroy stencilReg here, we know we're the last writing it. */
	X64Reg colorOffReg = GetColorOff(id);

	if (id->applyColorWriteMask)
	{
		X64Reg idReg = get_pixel_id();
		X64Reg maskReg = rc_alloc(GEN_TEMP5);

		switch (id->fbFormat)
		{
		case GE_FORMAT_565:
			break;

		case GE_FORMAT_5551:
			/* Read the high 8 bits of the 16-bit color mask. */
			MOVZX(32, 8, maskReg, MDisp(idReg, offsetof(PixelFuncID, cached.colorWriteMask) + 1));
			OR(8, R(maskReg), Imm8(0x7F));

			/* Poor man's BIC... */
			NOT(32, R(stencilReg));
			OR(32, R(stencilReg), R(maskReg));
			NOT(32, R(stencilReg));

			AND(8, MDisp(colorOffReg, 1), R(maskReg));
			OR(8, MDisp(colorOffReg, 1), R(stencilReg));
			break;

		case GE_FORMAT_4444:
			/* Read the high 8 bits of the 16-bit color mask. */
			MOVZX(32, 8, maskReg, MDisp(idReg, offsetof(PixelFuncID, cached.colorWriteMask) + 1));
			OR(8, R(maskReg), Imm8(0x0F));

			/* Poor man's BIC... */
			NOT(32, R(stencilReg));
			OR(32, R(stencilReg), R(maskReg));
			NOT(32, R(stencilReg));

			AND(8, MDisp(colorOffReg, 1), R(maskReg));
			OR(8, MDisp(colorOffReg, 1), R(stencilReg));
			break;

		case GE_FORMAT_8888:
			/* Read the high 8 bits of the 32-bit color mask. */
			MOVZX(32, 8, maskReg, MDisp(idReg, offsetof(PixelFuncID, cached.colorWriteMask) + 3));

			/* Poor man's BIC... */
			NOT(32, R(stencilReg));
			OR(32, R(stencilReg), R(maskReg));
			NOT(32, R(stencilReg));

			AND(8, MDisp(colorOffReg, 3), R(maskReg));
			OR(8, MDisp(colorOffReg, 3), R(stencilReg));
			break;
		}

		rc_release(&maskReg, GEN_TEMP5);
		unlock_pixel_id(&idReg);
	}
	else
	{
		switch (id->fbFormat)
		{
		case GE_FORMAT_565:
			break;

		case GE_FORMAT_5551:
			AND(8, R(stencilReg), Imm8(0x80));
			AND(8, MDisp(colorOffReg, 1), Imm8(0x7F));
			OR(8, MDisp(colorOffReg, 1), R(stencilReg));
			break;

		case GE_FORMAT_4444:
			AND(8, MDisp(colorOffReg, 1), Imm8(0x0F));
			AND(8, R(stencilReg), Imm8(0xF0));
			OR(8, MDisp(colorOffReg, 1), R(stencilReg));
			break;

		case GE_FORMAT_8888:
			MOV(8, MDisp(colorOffReg, 3), R(stencilReg));
			break;
		}
	}

	rc_unlock(&colorOffReg, GEN_COLOR_OFF);
	return true;
}

static bool Jit_DepthTest(const PixelFuncID *id)
{
	X64Reg depthOffReg, argZReg;

	if (id->depthTestFunc == GE_COMP_ALWAYS || id->earlyZChecks)
		return true;

	if (id->depthTestFunc == GE_COMP_NEVER)
	{
		discard();
		/* This should be uncommon, just keep going to have shared cleanup... */
	}

	depthOffReg = GetDepthOff(id);
	argZReg = rc_find(GEN_ARG_Z);
	CMP(16, R(argZReg), MatR(depthOffReg));
	rc_unlock(&depthOffReg, GEN_DEPTH_OFF);
	rc_unlock(&argZReg, GEN_ARG_Z);

	/* We discard the opposite of the passing test. */
	switch (id->depthTestFunc)
	{
	case GE_COMP_NEVER:
	case GE_COMP_ALWAYS:
		break;

	case GE_COMP_EQUAL:
		discard_if(CC_NE);
		break;

	case GE_COMP_NOTEQUAL:
		discard_if(CC_E);
		break;

	case GE_COMP_LESS:
		discard_if(CC_AE);
		break;

	case GE_COMP_LEQUAL:
		discard_if(CC_A);
		break;

	case GE_COMP_GREATER:
		discard_if(CC_BE);
		break;

	case GE_COMP_GEQUAL:
		discard_if(CC_B);
		break;
	}

	/* If we're not writing, we don't need Z anymore.  We'll free GEN_DEPTH_OFF in Jit_WriteDepth(). */
	if (!id->depthWrite)
		rc_force_release(GEN_ARG_Z);

	return true;
}

static bool Jit_WriteDepth(const PixelFuncID *id)
{
	/* Clear mode shares depthWrite for DepthClear(). */
	if (id->depthWrite)
	{
		X64Reg depthOffReg = GetDepthOff(id);
		X64Reg argZReg = rc_find(GEN_ARG_Z);

		MOV(16, MatR(depthOffReg), R(argZReg));
		rc_unlock(&depthOffReg, GEN_DEPTH_OFF);
		rc_unlock(&argZReg, GEN_ARG_Z);
		rc_force_release(GEN_ARG_Z);
	}

	/* We can free up this reg if we force locked it. */
	if (rc_has(GEN_DEPTH_OFF))
		rc_force_release(GEN_DEPTH_OFF);

	return true;
}

static bool Jit_AlphaBlend(const PixelFuncID *id)
{
	PixelBlendState blendState;
	bool success;
	X64Reg dstReg, argColorReg, tempReg;

	if (!id->alphaBlend)
		return true;

	/* Check if we need to load and prep factors. */
	compute_pixel_blend_state(&blendState, id);

	success = true;

	/* Step 1: Load and expand dest color. */
	dstReg = rc_alloc(VEC_TEMP0);
	if (!blendState.readsDstPixel)
	{
		/* Let's load colorOff just for registers to be consistent. */
		X64Reg colorOff = GetColorOff(id);

		rc_unlock(&colorOff, GEN_COLOR_OFF);

		PXOR(dstReg, R(dstReg));
	}
	else if (id->fbFormat == GE_FORMAT_8888)
	{
		X64Reg colorOff = GetColorOff(id);

		MOVD_xmm(dstReg, MatR(colorOff));
		rc_unlock(&colorOff, GEN_COLOR_OFF);
	}
	else
	{
		X64Reg colorOff = GetColorOff(id);
		X64Reg dstGenReg = rc_alloc(GEN_TEMP0);
		X64Reg temp1Reg, temp2Reg;

		MOVZX(32, 16, dstGenReg, MatR(colorOff));
		rc_unlock(&colorOff, GEN_COLOR_OFF);

		temp1Reg = rc_alloc(GEN_TEMP1);
		temp2Reg = rc_alloc(GEN_TEMP2);

		switch (id->fbFormat)
		{
		case GE_FORMAT_565:
			success = success && Jit_ConvertFrom565(id, dstGenReg, temp1Reg, temp2Reg);
			break;

		case GE_FORMAT_5551:
			success = success && Jit_ConvertFrom5551(id, dstGenReg, temp1Reg, temp2Reg, blendState.usesDstAlpha);
			break;

		case GE_FORMAT_4444:
			success = success && Jit_ConvertFrom4444(id, dstGenReg, temp1Reg, temp2Reg, blendState.usesDstAlpha);
			break;

		case GE_FORMAT_8888:
			break;
		}

		MOVD_xmm(dstReg, R(dstGenReg));

		rc_release(&dstGenReg, GEN_TEMP0);
		rc_release(&temp1Reg, GEN_TEMP1);
		rc_release(&temp2Reg, GEN_TEMP2);
	}

	/* Step 2: Load and apply factors. */
	argColorReg = rc_find(VEC_ARG_COLOR);
	if (blendState.usesFactors)
	{
		X64Reg srcFactorReg = rc_alloc(VEC_TEMP1);
		X64Reg dstFactorReg = rc_alloc(VEC_TEMP2);
		bool multiplySrc, multiplyDst;
		X64Reg halfReg;

		/* We apply these at 16-bit, because they can be doubled and have a half offset. */
		if (cpu_info.bSSE4_1)
		{
			if (!colorIs16Bit_)
				PMOVZXBW(argColorReg, R(argColorReg));
			PMOVZXBW(dstReg, R(dstReg));
		}
		else
		{
			X64Reg zeroReg = soft_zero_vec();

			if (!colorIs16Bit_)
				PUNPCKLBW(argColorReg, R(zeroReg));
			PUNPCKLBW(dstReg, R(zeroReg));
			rc_unlock(&zeroReg, VEC_ZERO);
		}
		colorIs16Bit_ = true;

		/* Skip multiplying by factors if we can. */
		multiplySrc = id->alphaBlendSrc != PIXEL_BLEND_ZERO && id->alphaBlendSrc != PIXEL_BLEND_ONE;
		multiplyDst = id->alphaBlendDst != PIXEL_BLEND_ZERO && id->alphaBlendDst != PIXEL_BLEND_ONE;
		/* We also shift left by 4, so mulhi gives us a free shift
		 * We also need to add a half bit later, so this gives us space. */
		if (multiplySrc || blendState.srcColorAsFactor)
			PSLLW_I(argColorReg, 4);
		if (multiplyDst || blendState.dstColorAsFactor || blendState.usesDstAlpha)
			PSLLW_I(dstReg, 4);

		/* Okay, now grab our factors.  Don't bother if they're known values. */
		if (id->alphaBlendSrc < PIXEL_BLEND_ZERO)
			success = success && Jit_BlendFactor(id, srcFactorReg, dstReg, id->alphaBlendSrc);
		if (id->alphaBlendDst < PIXEL_BLEND_ZERO)
			success = success && Jit_DstBlendFactor(id, srcFactorReg, dstFactorReg, dstReg);

		halfReg = INVALID_REG;
		if (multiplySrc || multiplyDst)
		{
			halfReg = rc_alloc(VEC_TEMP3);
			/* We'll use this several times, so load into a reg. */
			MOVDQA(halfReg, M(constBlendHalf_11_4s_));
		}

		/* Add in the half bit to the factors and color values, then multiply.
		 * We take the high 16 bits to get a free right shift by 16. */
		if (multiplySrc)
		{
			POR(srcFactorReg, R(halfReg));
			POR(argColorReg, R(halfReg));
			PMULHUW(argColorReg, R(srcFactorReg));
		}
		else if (id->alphaBlendSrc == PIXEL_BLEND_ZERO)
			PXOR(argColorReg, R(argColorReg));
		else if (id->alphaBlendSrc == PIXEL_BLEND_ONE)
		{
			if (blendState.srcColorAsFactor)
				PSRLW_I(argColorReg, 4);
		}

		if (multiplyDst)
		{
			POR(dstFactorReg, R(halfReg));
			POR(dstReg, R(halfReg));
			PMULHUW(dstReg, R(dstFactorReg));
		}
		else if (id->alphaBlendDst == PIXEL_BLEND_ZERO)
		{
			/* No need to add or subtract zero, unless we're negating.
			 * This is common for bloom preparation. */
			if (id->alphaBlendEq == GE_BLENDMODE_MUL_AND_SUBTRACT_REVERSE)
				PXOR(dstReg, R(dstReg));
		}
		else if (id->alphaBlendDst == PIXEL_BLEND_ONE)
		{
			if (blendState.dstColorAsFactor || blendState.usesDstAlpha)
				PSRLW_I(dstReg, 4);
		}

		rc_release(&srcFactorReg, VEC_TEMP1);
		rc_release(&dstFactorReg, VEC_TEMP2);
		if (halfReg != INVALID_REG)
			rc_release(&halfReg, VEC_TEMP3);
	}
	else if (colorIs16Bit_)
	{
		/* If it's expanded, shrink and clamp for our min/max/absdiff handling. */
		PACKUSWB(argColorReg, R(argColorReg));
		colorIs16Bit_ = false;
	}

	/* Step 3: Apply equation.
	 * Note: below, we completely ignore what happens to the alpha bits.
	 * It won't matter, since we'll replace those with stencil anyway. */
	tempReg = rc_alloc(VEC_TEMP1);
	switch (id->alphaBlendEq)
	{
	case GE_BLENDMODE_MUL_AND_ADD:
		if (id->alphaBlendDst != PIXEL_BLEND_ZERO)
			PADDUSW(argColorReg, R(dstReg));
		break;

	case GE_BLENDMODE_MUL_AND_SUBTRACT:
		if (id->alphaBlendDst != PIXEL_BLEND_ZERO)
			PSUBUSW(argColorReg, R(dstReg));
		break;

	case GE_BLENDMODE_MUL_AND_SUBTRACT_REVERSE:
		if (cpu_info.bAVX)
			VPSUBUSW(128, argColorReg, dstReg, R(argColorReg));
		else
		{
			MOVDQA(tempReg, R(argColorReg));
			MOVDQA(argColorReg, R(dstReg));
			PSUBUSW(argColorReg, R(tempReg));
		}
		break;

	case GE_BLENDMODE_MIN:
		PMINUB(argColorReg, R(dstReg));
		break;

	case GE_BLENDMODE_MAX:
		PMAXUB(argColorReg, R(dstReg));
		break;

	case GE_BLENDMODE_ABSDIFF:
		/* Calculate A=(dst-src < 0 ? 0 : dst-src) and B=(src-dst < 0 ? 0 : src-dst)... */
		MOVDQA(tempReg, R(dstReg));
		PSUBUSB(tempReg, R(argColorReg));
		PSUBUSB(argColorReg, R(dstReg));

		/* Now, one of those must be zero, and the other one is the result (could also be zero.) */
		POR(argColorReg, R(tempReg));
		break;
	}

	rc_release(&dstReg, VEC_TEMP0);
	rc_release(&tempReg, VEC_TEMP1);
	rc_unlock(&argColorReg, VEC_ARG_COLOR);

	return success;
}

static bool Jit_BlendFactor(const PixelFuncID *id, X64Reg factorReg, X64Reg dstReg, PixelBlendFactor factor)
{
	X64Reg idReg = INVALID_REG;
	X64Reg tempReg = INVALID_REG;
	X64Reg argColorReg = rc_find(VEC_ARG_COLOR);

	/* Everything below expects an expanded 16-bit color */

	/* Between source and dest factors, only DSTCOLOR, INVDSTCOLOR, and FIXA differ.
	 * In those cases, it uses SRCCOLOR, INVSRCCOLOR, and FIXB respectively. */

	/* Load the invert constant first off, if needed. */
	switch (factor)
	{
	case PIXEL_BLEND_INVOTHERCOLOR:
	case PIXEL_BLEND_INVSRCALPHA:
	case PIXEL_BLEND_INVDSTALPHA:
	case PIXEL_BLEND_DOUBLEINVSRCALPHA:
	case PIXEL_BLEND_DOUBLEINVDSTALPHA:
		MOVDQA(factorReg, M(constBlendInvert_11_4s_));
		break;

	default:
		break;
	}

	switch (factor)
	{
	case PIXEL_BLEND_OTHERCOLOR:
		MOVDQA(factorReg, R(dstReg));
		break;

	case PIXEL_BLEND_INVOTHERCOLOR:
		PSUBUSW(factorReg, R(dstReg));
		break;

	case PIXEL_BLEND_SRCALPHA:
		PSHUFLW(factorReg, R(argColorReg), _MM_SHUFFLE(3, 3, 3, 3));
		break;

	case PIXEL_BLEND_INVSRCALPHA:
		tempReg = rc_alloc(VEC_TEMP3);

		PSHUFLW(tempReg, R(argColorReg), _MM_SHUFFLE(3, 3, 3, 3));
		PSUBUSW(factorReg, R(tempReg));
		break;

	case PIXEL_BLEND_DSTALPHA:
		PSHUFLW(factorReg, R(dstReg), _MM_SHUFFLE(3, 3, 3, 3));
		break;

	case PIXEL_BLEND_INVDSTALPHA:
		tempReg = rc_alloc(VEC_TEMP3);

		PSHUFLW(tempReg, R(dstReg), _MM_SHUFFLE(3, 3, 3, 3));
		PSUBUSW(factorReg, R(tempReg));
		break;

	case PIXEL_BLEND_DOUBLESRCALPHA:
		PSHUFLW(factorReg, R(argColorReg), _MM_SHUFFLE(3, 3, 3, 3));
		PSLLW_I(factorReg, 1);
		break;

	case PIXEL_BLEND_DOUBLEINVSRCALPHA:
		tempReg = rc_alloc(VEC_TEMP3);

		PSHUFLW(tempReg, R(argColorReg), _MM_SHUFFLE(3, 3, 3, 3));
		PSLLW_I(tempReg, 1);
		PSUBUSW(factorReg, R(tempReg));
		break;

	case PIXEL_BLEND_DOUBLEDSTALPHA:
		PSHUFLW(factorReg, R(dstReg), _MM_SHUFFLE(3, 3, 3, 3));
		PSLLW_I(factorReg, 1);
		break;

	case PIXEL_BLEND_DOUBLEINVDSTALPHA:
		tempReg = rc_alloc(VEC_TEMP3);

		PSHUFLW(tempReg, R(dstReg), _MM_SHUFFLE(3, 3, 3, 3));
		PSLLW_I(tempReg, 1);
		PSUBUSW(factorReg, R(tempReg));
		break;

	case PIXEL_BLEND_ZERO:
		/* Special value meaning zero. */
		PXOR(factorReg, R(factorReg));
		break;

	case PIXEL_BLEND_ONE:
		/* Special value meaning all 255s. */
		PCMPEQD(factorReg, R(factorReg));
		PSLLW_I(factorReg, 8);
		PSRLW_I(factorReg, 4);
		break;

	case PIXEL_BLEND_FIX:
	default:
		idReg = get_pixel_id();
		if (cpu_info.bSSE4_1)
			PMOVZXBW(factorReg, MDisp(idReg, offsetof(PixelFuncID, cached.alphaBlendSrc)));
		else
		{
			X64Reg zeroReg = soft_zero_vec();

			MOVD_xmm(factorReg, MDisp(idReg, offsetof(PixelFuncID, cached.alphaBlendSrc)));
			PUNPCKLBW(factorReg, R(zeroReg));
			rc_unlock(&zeroReg, VEC_ZERO);
		}
		/* Round it out by shifting into place. */
		PSLLW_I(factorReg, 4);
		break;
	}

	if (idReg != INVALID_REG)
		unlock_pixel_id(&idReg);
	if (tempReg != INVALID_REG)
		rc_release(&tempReg, VEC_TEMP3);
	rc_unlock(&argColorReg, VEC_ARG_COLOR);

	return true;
}

static bool Jit_DstBlendFactor(const PixelFuncID *id, X64Reg srcFactorReg, X64Reg dstFactorReg, X64Reg dstReg)
{
	bool success = true;
	X64Reg idReg = INVALID_REG;
	X64Reg argColorReg = rc_find(VEC_ARG_COLOR);

	/* Everything below expects an expanded 16-bit color */

	PixelBlendState blendState;

	compute_pixel_blend_state(&blendState, id);

	/* We might be able to reuse srcFactorReg for dst, in some cases. */
	switch (id->alphaBlendDst)
	{
	case PIXEL_BLEND_OTHERCOLOR:
		MOVDQA(dstFactorReg, R(argColorReg));
		break;

	case PIXEL_BLEND_INVOTHERCOLOR:
		MOVDQA(dstFactorReg, M(constBlendInvert_11_4s_));
		PSUBUSW(dstFactorReg, R(argColorReg));
		break;

	case PIXEL_BLEND_SRCALPHA:
	case PIXEL_BLEND_INVSRCALPHA:
	case PIXEL_BLEND_DSTALPHA:
	case PIXEL_BLEND_INVDSTALPHA:
	case PIXEL_BLEND_DOUBLESRCALPHA:
	case PIXEL_BLEND_DOUBLEINVSRCALPHA:
	case PIXEL_BLEND_DOUBLEDSTALPHA:
	case PIXEL_BLEND_DOUBLEINVDSTALPHA:
	case PIXEL_BLEND_ZERO:
	case PIXEL_BLEND_ONE:
		/* These are all equivalent for src factor, so reuse that logic. */
		if (id->alphaBlendSrc == id->alphaBlendDst)
			MOVDQA(dstFactorReg, R(srcFactorReg));
		else if (blendState.dstFactorIsInverse)
		{
			MOVDQA(dstFactorReg, M(constBlendInvert_11_4s_));
			PSUBUSW(dstFactorReg, R(srcFactorReg));
		}
		else
			success = success && Jit_BlendFactor(id, dstFactorReg, dstReg, id->alphaBlendDst);
		break;

	case PIXEL_BLEND_FIX:
	default:
		idReg = get_pixel_id();
		if (cpu_info.bSSE4_1)
			PMOVZXBW(dstFactorReg, MDisp(idReg, offsetof(PixelFuncID, cached.alphaBlendDst)));
		else
		{
			X64Reg zeroReg = soft_zero_vec();

			MOVD_xmm(dstFactorReg, MDisp(idReg, offsetof(PixelFuncID, cached.alphaBlendDst)));
			PUNPCKLBW(dstFactorReg, R(zeroReg));
			rc_unlock(&zeroReg, VEC_ZERO);
		}
		/* Round it out by shifting into place. */
		PSLLW_I(dstFactorReg, 4);
		break;
	}

	if (idReg != INVALID_REG)
		unlock_pixel_id(&idReg);
	rc_unlock(&argColorReg, VEC_ARG_COLOR);

	return success;
}

static bool Jit_Dither(const PixelFuncID *id)
{
	X64Reg valueReg, argYReg, colorOffReg, argXReg, vecValueReg, argColorReg;

	if (!id->dithering)
		return true;

	valueReg = rc_alloc(GEN_TEMP0);

	/* Load the row dither matrix entry (will still need to get the X.) */
	argYReg = rc_find(GEN_ARG_Y);
	MOV(32, R(valueReg), R(argYReg));
	AND(32, R(valueReg), Imm8(3));

	/* At this point, we're done with depth and y, so let's grab GEN_COLOR_OFF and retain it.
	 * Then we can modify x and throw it away too, which is our actual goal. */
	colorOffReg = GetColorOff(id);
	rc_unlock(&colorOffReg, GEN_COLOR_OFF);
	rc_force_retain(GEN_COLOR_OFF);
	/* And get rid of y, we can use for other regs. */
	rc_unlock(&argYReg, GEN_ARG_Y);
	rc_force_release(GEN_ARG_Y);

	argXReg = rc_find(GEN_ARG_X);
	AND(32, R(argXReg), Imm32(3));

	/* Sum up (x + y * 4) + ditherMatrix offset to valueReg. */
	LEA(32, valueReg, MComplex(argXReg, valueReg, 4, offsetof(PixelFuncID, cached.ditherMatrix)));

	/* Okay, now abuse argXReg to read the PixelFuncID pointer on the stack. */
	if (rc_has(GEN_ARG_ID) || rc_has(GEN_ID))
	{
		X64Reg idReg = get_pixel_id();

		MOVSX(32, 8, valueReg, MRegSum(idReg, valueReg));
		unlock_pixel_id(&idReg);
	}
	else
	{
		MOV(PTRBITS, R(argXReg), MDisp(RSP, stackIDOffset_));
		MOVSX(32, 8, valueReg, MRegSum(argXReg, valueReg));
	}
	rc_unlock(&argXReg, GEN_ARG_X);
	rc_force_release(GEN_ARG_X);

	/* Copy that value into a vec to add to the color. */
	vecValueReg = rc_alloc(VEC_TEMP0);
	MOVD_xmm(vecValueReg, R(valueReg));
	rc_release(&valueReg, GEN_TEMP0);

	/* Now we want to broadcast RGB in 16-bit, but keep A as 0.
	 * Luckily, we know that third lane (in 16-bit) is zero from MOVD clearing it.
	 * We use 16-bit because we need a signed add, but we also want to saturate. */
	PSHUFLW(vecValueReg, R(vecValueReg), _MM_SHUFFLE(2, 0, 0, 0));

	/* With that, now let's convert the color to 16 bit... */
	argColorReg = rc_find(VEC_ARG_COLOR);
	if (!colorIs16Bit_)
	{
		if (cpu_info.bSSE4_1)
			PMOVZXBW(argColorReg, R(argColorReg));
		else
		{
			X64Reg zeroReg = soft_zero_vec();

			PUNPCKLBW(argColorReg, R(zeroReg));
			rc_unlock(&zeroReg, VEC_ZERO);
		}
		colorIs16Bit_ = true;
	}
	/* And simply add the dither values. */
	PADDSW(argColorReg, R(vecValueReg));
	rc_release(&vecValueReg, VEC_TEMP0);
	rc_unlock(&argColorReg, VEC_ARG_COLOR);

	return true;
}

static bool Jit_WriteColor(const PixelFuncID *id)
{
	X64Reg colorOff = GetColorOff(id);
	X64Reg argColorReg, colorReg, stencilReg, temp1Reg, temp2Reg, maskReg;
	bool convertAlpha, writeAlpha, success;
	u32 fixedKeepMask;

	if (rc_has(GEN_ARG_X))
	{
		/* We normally toss x and y during dithering or useStandardStride with no dithering.
		 * Free up the regs now to get more reg space. */
		rc_force_release(GEN_ARG_X);
		rc_force_release(GEN_ARG_Y);

		/* But make sure we don't lose GEN_COLOR_OFF, we'll be lost without that now. */
		rc_force_retain(GEN_COLOR_OFF);
	}

	/* Convert back to 8888 and clamp. */
	argColorReg = rc_find(VEC_ARG_COLOR);
	if (colorIs16Bit_)
	{
		PACKUSWB(argColorReg, R(argColorReg));
		colorIs16Bit_ = false;
	}

	if (id->clearMode)
	{
		bool drawingDone = false;
		bool success;

		if (!id->colorTest && !id->stencilTest)
			drawingDone = true;
		if (!id->colorTest && id->fbFormat == GE_FORMAT_565)
			drawingDone = true;

		success = true;
		if (!id->colorTest && !drawingDone)
		{
			/* Let's reuse Jit_WriteStencilOnly for this path. */
			X64Reg alphaReg;

			if (rc_has(GEN_SRC_ALPHA))
				alphaReg = rc_find(GEN_SRC_ALPHA);
			else
			{
				alphaReg = rc_alloc(GEN_SRC_ALPHA);
				MOVD_xmm_ST(R(alphaReg), argColorReg);
				SHR(32, R(alphaReg), Imm8(24));
			}
			success = Jit_WriteStencilOnly(id, alphaReg);
			rc_release(&alphaReg, GEN_SRC_ALPHA);

			drawingDone = true;
		}

		if (drawingDone)
		{
			rc_unlock(&argColorReg, VEC_ARG_COLOR);
			rc_force_release(VEC_ARG_COLOR);
			rc_unlock(&colorOff, GEN_COLOR_OFF);
			rc_force_release(GEN_COLOR_OFF);
			return success;
		}

		/* In this case, we're clearing only color or only color and stencil.  Proceed. */
	}

	colorReg = rc_alloc(GEN_TEMP0);
	MOVD_xmm_ST(R(colorReg), argColorReg);
	rc_unlock(&argColorReg, VEC_ARG_COLOR);
	rc_force_release(VEC_ARG_COLOR);

	stencilReg = INVALID_REG;
	if (rc_has(GEN_STENCIL))
		stencilReg = rc_find(GEN_STENCIL);

	temp1Reg = rc_alloc(GEN_TEMP1);
	temp2Reg = rc_alloc(GEN_TEMP2);
	convertAlpha = id->clearMode && id->stencilTest;
	writeAlpha = convertAlpha || stencilReg != INVALID_REG;
	fixedKeepMask = 0x00000000;

	success = true;

	/* Step 1: Load the color into colorReg. */
	switch (id->fbFormat)
	{
	case GE_FORMAT_565:
		/* In this case, stencil doesn't matter. */
		success = success && Jit_ConvertTo565(id, colorReg, temp1Reg, temp2Reg);
		break;

	case GE_FORMAT_5551:
		success = success && Jit_ConvertTo5551(id, colorReg, temp1Reg, temp2Reg, convertAlpha);

		if (stencilReg != INVALID_REG)
		{
			/* Truncate off the top bit of the stencil. */
			SHR(32, R(stencilReg), Imm8(7));
			SHL(32, R(stencilReg), Imm8(15));
		}
		else if (!writeAlpha)
			fixedKeepMask = 0x8000;
		break;

	case GE_FORMAT_4444:
		success = success && Jit_ConvertTo4444(id, colorReg, temp1Reg, temp2Reg, convertAlpha);

		if (stencilReg != INVALID_REG)
		{
			/* Truncate off the top bit of the stencil. */
			SHR(32, R(stencilReg), Imm8(4));
			SHL(32, R(stencilReg), Imm8(12));
		}
		else if (!writeAlpha)
			fixedKeepMask = 0xF000;
		break;

	case GE_FORMAT_8888:
		if (stencilReg != INVALID_REG)
		{
			SHL(32, R(stencilReg), Imm8(24));
			/* Clear out the alpha bits so we can fit the stencil. */
			AND(32, R(colorReg), Imm32(0x00FFFFFF));
		}
		else if (!writeAlpha)
			fixedKeepMask = 0xFF000000;
		break;
	}

	/* Step 2: Load write mask if needed.
	 * Note that we apply the write mask at the destination bit depth. */
	maskReg = INVALID_REG;
	if (id->applyColorWriteMask)
	{
		maskReg = rc_alloc(GEN_TEMP3);
		/* Load the pre-converted and combined write mask. */
		if (rc_has(GEN_ARG_ID) || rc_has(GEN_ID))
		{
			X64Reg idReg = get_pixel_id();

			MOV(32, R(maskReg), MDisp(idReg, offsetof(PixelFuncID, cached.colorWriteMask)));
			unlock_pixel_id(&idReg);
		}
		else
		{
			MOV(PTRBITS, R(maskReg), MDisp(RSP, stackIDOffset_));
			MOV(32, R(maskReg), MDisp(maskReg, offsetof(PixelFuncID, cached.colorWriteMask)));
		}
	}

	/* We've run out of regs, let's live without temp2 from here on. */
	rc_release(&temp2Reg, GEN_TEMP2);

	/* Step 3: Apply logic op, combine stencil. */
	if (id->applyLogicOp)
	{
		/* Note: we combine stencil during logic op, because it's a bit complex to retain. */
		success = success && Jit_ApplyLogicOp(id, colorReg, maskReg);
	}
	else if (stencilReg != INVALID_REG)
		OR(32, R(colorReg), R(stencilReg));

	/* Step 4: Write and apply write mask. */
	switch (id->fbFormat)
	{
	case GE_FORMAT_565:
	case GE_FORMAT_5551:
	case GE_FORMAT_4444:
		if (maskReg != INVALID_REG)
		{
			/* Zero all other bits, then flip maskReg to clear the bits we're keeping in colorReg. */
			AND(16, MatR(colorOff), R(maskReg));
			if (cpu_info.bBMI1)
				ANDN(32, colorReg, maskReg, R(colorReg));
			else
			{
				NOT(32, R(maskReg));
				AND(32, R(colorReg), R(maskReg));
			}
			OR(16, MatR(colorOff), R(colorReg));
		}
		else if (fixedKeepMask == 0)
			MOV(16, MatR(colorOff), R(colorReg));
		else
		{
			/* Clear the non-stencil bits and or in the color. */
			AND(16, MatR(colorOff), Imm16((u16)fixedKeepMask));
			OR(16, MatR(colorOff), R(colorReg));
		}
		break;

	case GE_FORMAT_8888:
		if (maskReg != INVALID_REG)
		{
			/* Zero all other bits, then flip maskReg to clear the bits we're keeping in colorReg. */
			AND(32, MatR(colorOff), R(maskReg));
			if (cpu_info.bBMI1)
				ANDN(32, colorReg, maskReg, R(colorReg));
			else
			{
				NOT(32, R(maskReg));
				AND(32, R(colorReg), R(maskReg));
			}
			OR(32, MatR(colorOff), R(colorReg));
		}
		else if (fixedKeepMask == 0)
			MOV(32, MatR(colorOff), R(colorReg));
		else if (fixedKeepMask == 0xFF000000)
		{
			/* We want to set 24 bits only, since we're not changing stencil.
			 * For now, let's do two writes rather than reading in the old stencil. */
			MOV(16, MatR(colorOff), R(colorReg));
			SHR(32, R(colorReg), Imm8(16));
			MOV(8, MDisp(colorOff, 2), R(colorReg));
		}
		else
		{
			AND(32, MatR(colorOff), Imm32(fixedKeepMask));
			OR(32, MatR(colorOff), R(colorReg));
		}
		break;
	}

	while (numSkipWrites)
		SetJumpTarget(skipWrites[--numSkipWrites]);

	rc_unlock(&colorOff, GEN_COLOR_OFF);
	rc_force_release(GEN_COLOR_OFF);
	rc_release(&colorReg, GEN_TEMP0);
	rc_release(&temp1Reg, GEN_TEMP1);
	if (maskReg != INVALID_REG)
		rc_release(&maskReg, GEN_TEMP3);
	if (stencilReg != INVALID_REG)
	{
		rc_unlock(&stencilReg, GEN_STENCIL);
		rc_force_release(GEN_STENCIL);
	}

	return success;
}

static bool Jit_ApplyLogicOp(const PixelFuncID *id, X64Reg colorReg, X64Reg maskReg)
{
	X64Reg logicOpReg = rc_alloc(GEN_TEMP4);
	X64Reg stencilReg, colorOff, temp1Reg;
	int bits, numFinishes, i;
	OpArg stencilMask, notStencilMask;
	FixupBranch finishes[16];
	FixupBranch skipTable;
	const u8 *tableValues[16] = { 0 };
	const u8 *tablePtr;

	if (rc_has(GEN_ARG_ID) || rc_has(GEN_ID))
	{
		X64Reg idReg = get_pixel_id();

		MOVZX(32, 8, logicOpReg, MDisp(idReg, offsetof(PixelFuncID, cached.logicOp)));
		unlock_pixel_id(&idReg);
	}
	else
	{
		MOV(PTRBITS, R(logicOpReg), MDisp(RSP, stackIDOffset_));
		MOVZX(32, 8, logicOpReg, MDisp(logicOpReg, offsetof(PixelFuncID, cached.logicOp)));
	}

	stencilReg = INVALID_REG;
	if (rc_has(GEN_STENCIL))
		stencilReg = rc_find(GEN_STENCIL);

	/* Should already be allocated. */
	colorOff = rc_find(GEN_COLOR_OFF);
	temp1Reg = rc_alloc(GEN_TEMP5);

	/* We'll use these in several cases, so prepare. */
	bits = id->fbFormat == GE_FORMAT_8888 ? 32 : 16;
	switch (id->fbFormat)
	{
	case GE_FORMAT_565:
		stencilMask = Imm16(0);
		notStencilMask = Imm16(0xFFFF);
		break;
	case GE_FORMAT_5551:
		stencilMask = Imm16(0x8000);
		notStencilMask = Imm16(0x7FFF);
		break;
	case GE_FORMAT_4444:
		stencilMask = Imm16(0xF000);
		notStencilMask = Imm16(0x0FFF);
		break;
	case GE_FORMAT_8888:
		stencilMask = Imm32(0xFF000000);
		notStencilMask = Imm32(0x00FFFFFF);
		break;
	}

	numFinishes = 0;
	skipTable = J(true);

	tableValues[GE_LOGIC_CLEAR] = code_ptr;
	if (stencilReg != INVALID_REG)
	{
		/* If clearing and setting the stencil, that's easy - stencilReg has it. */
		MOV(32, R(colorReg), R(stencilReg));
		finishes[numFinishes++] = J(true);
	}
	else if (maskReg != INVALID_REG)
	{
		/* Just and out the unmasked bits (stencil already included in maskReg.) */
		AND(bits, MatR(colorOff), R(maskReg));
		skipWrites[numSkipWrites++] = J(true);
	}
	else
	{
		/* Otherwise, no mask, just AND the stencil bits to zero the rest. */
		AND(bits, MatR(colorOff), stencilMask);
		skipWrites[numSkipWrites++] = J(true);
	}

	tableValues[GE_LOGIC_AND] = code_ptr;
	if (stencilReg != INVALID_REG && maskReg != INVALID_REG)
	{
		/* Since we're ANDing, set the mask bits (AND will keep them as-is.) */
		OR(32, R(colorReg), R(maskReg));
		OR(32, R(colorReg), R(stencilReg));

		/* To apply stencil, we'll OR the stencil unmasked bits in memory, so our AND keeps them. */
		NOT(32, R(maskReg));
		AND(bits, R(maskReg), stencilMask);
		OR(bits, MatR(colorOff), R(maskReg));
	}
	else if (stencilReg != INVALID_REG)
	{
		OR(32, R(colorReg), R(stencilReg));
		/* No mask, so just or in the stencil bits so our AND can set any we want. */
		OR(bits, MatR(colorOff), stencilMask);
	}
	else if (maskReg != INVALID_REG)
	{
		/* Force in the mask (which includes all stencil bits) so both are kept as-is. */
		OR(32, R(colorReg), R(maskReg));
	}
	else
	{
		/* Force on the stencil bits so they AND and keep the existing value. */
		if ((u32)stencilMask.offset != 0)
			OR(bits, R(colorReg), stencilMask);
	}
	/* Now the AND, which applies stencil and the logic op. */
	AND(bits, MatR(colorOff), R(colorReg));
	skipWrites[numSkipWrites++] = J(true);

	tableValues[GE_LOGIC_AND_REVERSE] = code_ptr;
	/* Reverse memory in a temp reg so we can apply the write mask easily. */
	MOV(bits, R(temp1Reg), MatR(colorOff));
	if (cpu_info.bBMI1)
		ANDN(32, colorReg, temp1Reg, R(colorReg));
	else
	{
		NOT(32, R(temp1Reg));
		AND(32, R(colorReg), R(temp1Reg));
	}
	/* Now add in the stencil bits (must be zero before, since we used AND.) */
	if (stencilReg != INVALID_REG)
		OR(32, R(colorReg), R(stencilReg));
	finishes[numFinishes++] = J(true);

	tableValues[GE_LOGIC_COPY] = code_ptr;
	/* This is just a standard write, nothing complex. */
	if (stencilReg != INVALID_REG)
		OR(32, R(colorReg), R(stencilReg));
	finishes[numFinishes++] = J(true);

	tableValues[GE_LOGIC_AND_INVERTED] = code_ptr;
	if (stencilReg != INVALID_REG)
	{
		/* Set the stencil bits, so they're zero when we invert. */
		OR(bits, R(colorReg), stencilMask);
		NOT(32, R(colorReg));
		OR(32, R(colorReg), R(stencilReg));

		if (maskReg != INVALID_REG)
		{
			/* This way our AND will keep all those bits. */
			OR(32, R(colorReg), R(maskReg));

			/* To apply stencil, we'll OR the stencil unmasked bits in memory, so our AND keeps them. */
			NOT(32, R(maskReg));
			AND(bits, R(maskReg), stencilMask);
			OR(bits, MatR(colorOff), R(maskReg));
		}
		else
		{
			/* Force memory to take our stencil bits by ORing for the AND. */
			OR(bits, MatR(colorOff), stencilMask);
		}
	}
	else if (maskReg != INVALID_REG)
	{
		NOT(32, R(colorReg));
		/* This way our AND will keep all those bits. */
		OR(32, R(colorReg), R(maskReg));
	}
	else
	{
		/* Invert our color, but then add in stencil bits so the AND keeps them. */
		NOT(32, R(colorReg));
		/* We only do this for 8888 since the rest will have had 0 stencil bits (which turned to 1s.) */
		if (id->fbFormat == GE_FORMAT_8888)
			OR(bits, R(colorReg), stencilMask);
	}
	AND(bits, MatR(colorOff), R(colorReg));
	skipWrites[numSkipWrites++] = J(true);

	tableValues[GE_LOGIC_NOOP] = code_ptr;
	if (stencilReg != INVALID_REG && maskReg != INVALID_REG)
	{
		/* Start by clearing masked bits from stencilReg. */
		if (cpu_info.bBMI1)
			ANDN(32, stencilReg, maskReg, R(stencilReg));
		else
		{
			NOT(32, R(maskReg));
			AND(32, R(stencilReg), R(maskReg));
			NOT(32, R(maskReg));
		}

		/* Now mask out the stencil bits we're writing from memory. */
		OR(bits, R(maskReg), notStencilMask);
		AND(bits, MatR(colorOff), R(maskReg));

		/* Now set those remaining stencil bits. */
		OR(bits, MatR(colorOff), R(stencilReg));
		skipWrites[numSkipWrites++] = J(true);
	}
	else if (stencilReg != INVALID_REG)
	{
		/* Clear and set just the stencil bits. */
		AND(bits, MatR(colorOff), notStencilMask);
		OR(bits, MatR(colorOff), R(stencilReg));
		skipWrites[numSkipWrites++] = J(true);
	}
	else
		discard();

	tableValues[GE_LOGIC_XOR] = code_ptr;
	XOR(bits, R(colorReg), MatR(colorOff));
	if (stencilReg != INVALID_REG)
	{
		/* Purge out the stencil bits from the XOR and copy ours in. */
		AND(bits, R(colorReg), notStencilMask);
		OR(32, R(colorReg), R(stencilReg));
	}
	else if (maskReg == INVALID_REG && (u32)stencilMask.offset != 0)
	{
		/* XOR might've set some bits, and without a maskReg we won't clear them. */
		AND(bits, R(colorReg), notStencilMask);
	}
	finishes[numFinishes++] = J(true);

	tableValues[GE_LOGIC_OR] = code_ptr;
	if (stencilReg != INVALID_REG && maskReg != INVALID_REG)
	{
		OR(32, R(colorReg), R(stencilReg));

		/* Clear the bits we should be masking out. */
		if (cpu_info.bBMI1)
			ANDN(32, colorReg, maskReg, R(colorReg));
		else
		{
			NOT(32, R(maskReg));
			AND(32, R(colorReg), R(maskReg));
			NOT(32, R(maskReg));
		}

		/* Clear all the unmasked stencil bits, so we can set our own. */
		OR(bits, R(maskReg), notStencilMask);
		AND(bits, MatR(colorOff), R(maskReg));
	}
	else if (stencilReg != INVALID_REG)
	{
		OR(32, R(colorReg), R(stencilReg));
		/* AND out the stencil bits so we set our own. */
		AND(bits, MatR(colorOff), notStencilMask);
	}
	else if (maskReg != INVALID_REG)
	{
		/* Clear the bits we should be masking out. */
		if (cpu_info.bBMI1)
			ANDN(32, colorReg, maskReg, R(colorReg));
		else
		{
			NOT(32, R(maskReg));
			AND(32, R(colorReg), R(maskReg));
		}
	}
	else if (id->fbFormat == GE_FORMAT_8888)
	{
		/* We only need to do this for 8888, the others already have 0 stencil. */
		AND(bits, R(colorReg), notStencilMask);
	}
	/* Now the OR, which applies stencil and the logic op itself. */
	OR(bits, MatR(colorOff), R(colorReg));
	skipWrites[numSkipWrites++] = J(true);

	tableValues[GE_LOGIC_NOR] = code_ptr;
	OR(bits, R(colorReg), MatR(colorOff));
	NOT(32, R(colorReg));
	if (stencilReg != INVALID_REG)
	{
		AND(bits, R(colorReg), notStencilMask);
		OR(32, R(colorReg), R(stencilReg));
	}
	else if (maskReg == INVALID_REG && (u32)stencilMask.offset != 0)
	{
		/* We need to clear the stencil bits since the standard write logic assumes they're zero. */
		AND(bits, R(colorReg), notStencilMask);
	}
	finishes[numFinishes++] = J(true);

	tableValues[GE_LOGIC_EQUIV] = code_ptr;
	XOR(bits, R(colorReg), MatR(colorOff));
	NOT(32, R(colorReg));
	if (stencilReg != INVALID_REG)
	{
		AND(bits, R(colorReg), notStencilMask);
		OR(32, R(colorReg), R(stencilReg));
	}
	else if (maskReg == INVALID_REG && (u32)stencilMask.offset != 0)
	{
		/* We need to clear the stencil bits since the standard write logic assumes they're zero. */
		AND(bits, R(colorReg), notStencilMask);
	}
	finishes[numFinishes++] = J(true);

	tableValues[GE_LOGIC_INVERTED] = code_ptr;
	/* We just toss our color entirely. */
	MOV(bits, R(colorReg), MatR(colorOff));
	NOT(32, R(colorReg));
	if (stencilReg != INVALID_REG)
	{
		AND(bits, R(colorReg), notStencilMask);
		OR(32, R(colorReg), R(stencilReg));
	}
	else if (maskReg == INVALID_REG && (u32)stencilMask.offset != 0)
	{
		/* We need to clear the stencil bits since the standard write logic assumes they're zero. */
		AND(bits, R(colorReg), notStencilMask);
	}
	finishes[numFinishes++] = J(true);

	tableValues[GE_LOGIC_OR_REVERSE] = code_ptr;
	/* Reverse in a temp reg so we can mask properly. */
	MOV(bits, R(temp1Reg), MatR(colorOff));
	NOT(32, R(temp1Reg));
	OR(32, R(colorReg), R(temp1Reg));
	if (stencilReg != INVALID_REG)
	{
		AND(bits, R(colorReg), notStencilMask);
		OR(32, R(colorReg), R(stencilReg));
	}
	else if (maskReg == INVALID_REG && (u32)stencilMask.offset != 0)
	{
		/* We need to clear the stencil bits since the standard write logic assumes they're zero. */
		AND(bits, R(colorReg), notStencilMask);
	}
	finishes[numFinishes++] = J(true);

	tableValues[GE_LOGIC_COPY_INVERTED] = code_ptr;
	NOT(32, R(colorReg));
	if (stencilReg != INVALID_REG)
	{
		AND(bits, R(colorReg), notStencilMask);
		OR(32, R(colorReg), R(stencilReg));
	}
	else if (maskReg == INVALID_REG && (u32)stencilMask.offset != 0)
	{
		/* We need to clear the stencil bits since the standard write logic assumes they're zero. */
		AND(bits, R(colorReg), notStencilMask);
	}
	finishes[numFinishes++] = J(true);

	tableValues[GE_LOGIC_OR_INVERTED] = code_ptr;
	NOT(32, R(colorReg));
	if (stencilReg != INVALID_REG && maskReg != INVALID_REG)
	{
		AND(bits, R(colorReg), notStencilMask);
		OR(32, R(colorReg), R(stencilReg));

		/* Clear the bits we should be masking out. */
		if (cpu_info.bBMI1)
			ANDN(32, colorReg, maskReg, R(colorReg));
		else
		{
			NOT(32, R(maskReg));
			AND(32, R(colorReg), R(maskReg));
			NOT(32, R(maskReg));
		}

		/* Clear all the unmasked stencil bits, so we can set our own. */
		OR(bits, R(maskReg), notStencilMask);
		AND(bits, MatR(colorOff), R(maskReg));
	}
	else if (stencilReg != INVALID_REG)
	{
		AND(bits, R(colorReg), notStencilMask);
		OR(32, R(colorReg), R(stencilReg));
		/* AND out the stencil bits so we set our own. */
		AND(bits, MatR(colorOff), notStencilMask);
	}
	else if (maskReg != INVALID_REG)
	{
		/* Clear the bits we should be masking out. */
		NOT(32, R(maskReg));
		AND(32, R(colorReg), R(maskReg));
	}
	else if (id->fbFormat == GE_FORMAT_8888)
	{
		/* We only need to do this for 8888, the others already have 0 stencil. */
		AND(bits, R(colorReg), notStencilMask);
	}
	OR(bits, MatR(colorOff), R(colorReg));
	skipWrites[numSkipWrites++] = J(true);

	tableValues[GE_LOGIC_NAND] = code_ptr;
	AND(bits, R(colorReg), MatR(colorOff));
	NOT(32, R(colorReg));
	if (stencilReg != INVALID_REG)
	{
		AND(bits, R(colorReg), notStencilMask);
		OR(32, R(colorReg), R(stencilReg));
	}
	else if (maskReg == INVALID_REG && (u32)stencilMask.offset != 0)
	{
		/* We need to clear the stencil bits since the standard write logic assumes they're zero. */
		AND(bits, R(colorReg), notStencilMask);
	}
	finishes[numFinishes++] = J(true);

	tableValues[GE_LOGIC_SET] = code_ptr;
	if (stencilReg != INVALID_REG && maskReg != INVALID_REG)
	{
		OR(32, R(colorReg), R(stencilReg));
		OR(bits, R(colorReg), notStencilMask);
		finishes[numFinishes++] = J(true);
	}
	else if (stencilReg != INVALID_REG)
	{
		/* Set bits directly in stencilReg, and then put in memory. */
		OR(bits, R(stencilReg), notStencilMask);
		MOV(bits, MatR(colorOff), R(stencilReg));
		skipWrites[numSkipWrites++] = J(true);
	}
	else if (maskReg != INVALID_REG)
	{
		/* OR in the bits we're allowed to write (won't be any stencil.) */
		NOT(32, R(maskReg));
		OR(bits, MatR(colorOff), R(maskReg));
		skipWrites[numSkipWrites++] = J(true);
	}
	else
	{
		OR(bits, MatR(colorOff), notStencilMask);
		skipWrites[numSkipWrites++] = J(true);
	}

	tablePtr = code_ptr;
	for (i = 0; i < 16; ++i)
		code_write64((uintptr_t)tableValues[i]);

	SetJumpTarget(skipTable);
	LEA(64, temp1Reg, M(tablePtr));
	JMPptr(MComplex(temp1Reg, logicOpReg, 8, 0));

	while (numFinishes)
		SetJumpTarget(finishes[--numFinishes]);

	rc_unlock(&colorOff, GEN_COLOR_OFF);
	rc_release(&logicOpReg, GEN_TEMP4);
	rc_release(&temp1Reg, GEN_TEMP5);
	if (stencilReg != INVALID_REG)
		rc_unlock(&stencilReg, GEN_STENCIL);

	return true;
}

static bool Jit_ConvertTo565(const PixelFuncID *id, X64Reg colorReg, X64Reg temp1Reg, X64Reg temp2Reg)
{
	if (cpu_info.bBMI2_fast)
	{
		MOV(32, R(temp1Reg), Imm32(0x00F8FCF8));
		PEXT(32, colorReg, colorReg, R(temp1Reg));
		return true;
	}

	/* Assemble the 565 color, starting with R... */
	MOV(32, R(temp1Reg), R(colorReg));
	SHR(32, R(temp1Reg), Imm8(3));
	AND(16, R(temp1Reg), Imm16(0x1F << 0));

	/* For G, move right 5 (because the top 6 are offset by 10.) */
	MOV(32, R(temp2Reg), R(colorReg));
	SHR(32, R(temp2Reg), Imm8(5));
	AND(16, R(temp2Reg), Imm16(0x3F << 5));
	OR(32, R(temp1Reg), R(temp2Reg));

	/* And finally B, move right 8 (top 5 are offset by 19.) */
	SHR(32, R(colorReg), Imm8(8));
	AND(16, R(colorReg), Imm16(0x1F << 11));
	OR(32, R(colorReg), R(temp1Reg));

	return true;
}

static bool Jit_ConvertTo5551(const PixelFuncID *id, X64Reg colorReg, X64Reg temp1Reg, X64Reg temp2Reg, bool keepAlpha)
{
	if (cpu_info.bBMI2_fast)
	{
		MOV(32, R(temp1Reg), Imm32(keepAlpha ? 0x80F8F8F8 : 0x00F8F8F8));
		PEXT(32, colorReg, colorReg, R(temp1Reg));
		return true;
	}

	/* This is R, pretty simple. */
	MOV(32, R(temp1Reg), R(colorReg));
	SHR(32, R(temp1Reg), Imm8(3));
	AND(16, R(temp1Reg), Imm16(0x1F << 0));

	/* G moves right 6, to match the top 5 at 11. */
	MOV(32, R(temp2Reg), R(colorReg));
	SHR(32, R(temp2Reg), Imm8(6));
	AND(16, R(temp2Reg), Imm16(0x1F << 5));
	OR(32, R(temp1Reg), R(temp2Reg));

	if (keepAlpha)
	{
		/* Grab A into tempReg2 before handling B. */
		MOV(32, R(temp2Reg), R(colorReg));
		SHR(32, R(temp2Reg), Imm8(31));
		SHL(32, R(temp2Reg), Imm8(15));
	}

	/* B moves right 9, to match the top 5 at 19. */
	SHR(32, R(colorReg), Imm8(9));
	AND(16, R(colorReg), Imm16(0x1F << 10));
	OR(32, R(colorReg), R(temp1Reg));

	if (keepAlpha)
		OR(32, R(colorReg), R(temp2Reg));

	return true;
}

static bool Jit_ConvertTo4444(const PixelFuncID *id, X64Reg colorReg, X64Reg temp1Reg, X64Reg temp2Reg, bool keepAlpha)
{
	if (cpu_info.bBMI2_fast)
	{
		MOV(32, R(temp1Reg), Imm32(keepAlpha ? 0xF0F0F0F0 : 0x00F0F0F0));
		PEXT(32, colorReg, colorReg, R(temp1Reg));
		return true;
	}

	/* Shift and mask out R. */
	MOV(32, R(temp1Reg), R(colorReg));
	SHR(32, R(temp1Reg), Imm8(4));
	AND(16, R(temp1Reg), Imm16(0xF << 0));

	/* Shift G into position and mask. */
	MOV(32, R(temp2Reg), R(colorReg));
	SHR(32, R(temp2Reg), Imm8(8));
	AND(16, R(temp2Reg), Imm16(0xF << 4));
	OR(32, R(temp1Reg), R(temp2Reg));

	if (keepAlpha)
	{
		/* Grab A into tempReg2 before handling B. */
		MOV(32, R(temp2Reg), R(colorReg));
		SHR(32, R(temp2Reg), Imm8(28));
		SHL(32, R(temp2Reg), Imm8(12));
	}

	/* B moves right 12, to match the top 4 at 20. */
	SHR(32, R(colorReg), Imm8(12));
	AND(16, R(colorReg), Imm16(0xF << 8));
	OR(32, R(colorReg), R(temp1Reg));

	if (keepAlpha)
		OR(32, R(colorReg), R(temp2Reg));

	return true;
}

static bool Jit_ConvertFrom565(const PixelFuncID *id, X64Reg colorReg, X64Reg temp1Reg, X64Reg temp2Reg)
{
	if (cpu_info.bBMI2_fast)
	{
		/* Start off with the high bits. */
		MOV(32, R(temp1Reg), Imm32(0x00F8FCF8));
		PDEP(32, temp1Reg, colorReg, R(temp1Reg));

		/* Now grab the low bits (they end up packed.) */
		MOV(32, R(temp2Reg), Imm32(0x0000E61C));
		PEXT(32, colorReg, colorReg, R(temp2Reg));
		/* And spread them back out. */
		MOV(32, R(temp2Reg), Imm32(0x00070307));
		PDEP(32, colorReg, colorReg, R(temp2Reg));

		/* Finally put the high bits in, we're done. */
		OR(32, R(colorReg), R(temp1Reg));
		return true;
	}

	/* Filter out red only into temp1. */
	MOV(32, R(temp1Reg), R(colorReg));
	AND(16, R(temp1Reg), Imm16(0x1F << 0));
	/* Move it left to the top of the 8 bits. */
	SHL(32, R(temp1Reg), Imm8(3));

	/* Now we bring in blue, since it's also 5 like red. */
	MOV(32, R(temp2Reg), R(colorReg));
	AND(16, R(temp2Reg), Imm16(0x1F << 11));
	/* Shift blue into place, 8 left (at 19), and merge back to temp1. */
	SHL(32, R(temp2Reg), Imm8(8));
	OR(32, R(temp1Reg), R(temp2Reg));

	/* Make a copy back in temp2, and shift left 1 so we can swizzle together with G. */
	OR(32, R(temp2Reg), R(temp1Reg));
	SHL(32, R(temp2Reg), Imm8(1));

	/* We go to green last because it's the different one.  Put it in place. */
	AND(16, R(colorReg), Imm16(0x3F << 5));
	SHL(32, R(colorReg), Imm8(5));
	/* Combine with temp2 (for swizzling), then merge in temp1 (R+B pre-swizzle.) */
	OR(32, R(temp2Reg), R(colorReg));
	OR(32, R(colorReg), R(temp1Reg));

	/* Now shift and mask temp2 for swizzle. */
	SHR(32, R(temp2Reg), Imm8(6));
	AND(32, R(temp2Reg), Imm32(0x00070307));
	/* And then OR that in too.  We're done. */
	OR(32, R(colorReg), R(temp2Reg));

	return true;
}

static bool Jit_ConvertFrom5551(const PixelFuncID *id, X64Reg colorReg, X64Reg temp1Reg, X64Reg temp2Reg, bool keepAlpha)
{
	if (cpu_info.bBMI2_fast)
	{
		/* First, grab the top bits. */
		MOV(32, R(temp1Reg), Imm32(keepAlpha ? 0x01F8F8F8 : 0x00F8F8F8));
		PDEP(32, colorReg, colorReg, R(temp1Reg));

		/* Now make the swizzle bits. */
		MOV(32, R(temp2Reg), R(colorReg));
		SHR(32, R(temp2Reg), Imm8(5));
		AND(32, R(temp2Reg), Imm32(0x00070707));

		if (keepAlpha)
		{
			/* Sign extend the alpha bit to 8 bits. */
			SHL(32, R(colorReg), Imm8(7));
			SAR(32, R(colorReg), Imm8(7));
		}

		OR(32, R(colorReg), R(temp2Reg));
		return true;
	}

	/* Filter out red only into temp1. */
	MOV(32, R(temp1Reg), R(colorReg));
	AND(16, R(temp1Reg), Imm16(0x1F << 0));
	/* Move it left to the top of the 8 bits. */
	SHL(32, R(temp1Reg), Imm8(3));

	/* Add in green and shift into place (top bits.) */
	MOV(32, R(temp2Reg), R(colorReg));
	AND(16, R(temp2Reg), Imm16(0x1F << 5));
	SHL(32, R(temp2Reg), Imm8(6));
	OR(32, R(temp1Reg), R(temp2Reg));

	if (keepAlpha)
	{
		/* Now take blue and alpha together. */
		AND(16, R(colorReg), Imm16(0x8000 | (0x1F << 10)));
		/* We move all the way left, then sign extend right to expand alpha. */
		SHL(32, R(colorReg), Imm8(16));
		SAR(32, R(colorReg), Imm8(7));
	}
	else
	{
		AND(16, R(colorReg), Imm16(0x1F << 10));
		SHL(32, R(colorReg), Imm8(9));
	}

	/* Combine both together, we still need to swizzle. */
	OR(32, R(colorReg), R(temp1Reg));
	OR(32, R(temp1Reg), R(colorReg));
	/* Now for swizzle, we'll mask carefully to avoid overflow. */
	SHR(32, R(temp1Reg), Imm8(5));
	AND(32, R(temp1Reg), Imm32(0x00070707));

	/* Then finally merge in the swizzle bits. */
	OR(32, R(colorReg), R(temp1Reg));
	return true;
}

static bool Jit_ConvertFrom4444(const PixelFuncID *id, X64Reg colorReg, X64Reg temp1Reg, X64Reg temp2Reg, bool keepAlpha)
{
	if (cpu_info.bBMI2_fast)
	{
		/* First, spread the bits out with spaces. */
		MOV(32, R(temp1Reg), Imm32(keepAlpha ? 0xF0F0F0F0 : 0x00F0F0F0));
		PDEP(32, colorReg, colorReg, R(temp1Reg));

		/* Now swizzle the low bits in. */
		MOV(32, R(temp1Reg), R(colorReg));
		SHR(32, R(temp1Reg), Imm8(4));
		OR(32, R(colorReg), R(temp1Reg));
		return true;
	}

	/* Move red into position within temp1. */
	MOV(32, R(temp1Reg), R(colorReg));
	AND(16, R(temp1Reg), Imm16(0xF << 0));
	SHL(32, R(temp1Reg), Imm8(4));

	/* Green is just as simple. */
	MOV(32, R(temp2Reg), R(colorReg));
	AND(16, R(temp2Reg), Imm16(0xF << 4));
	SHL(32, R(temp2Reg), Imm8(8));
	OR(32, R(temp1Reg), R(temp2Reg));

	/* Blue isn't last this time, but it's next. */
	MOV(32, R(temp2Reg), R(colorReg));
	AND(16, R(temp2Reg), Imm16(0xF << 8));
	SHL(32, R(temp2Reg), Imm8(12));
	OR(32, R(temp1Reg), R(temp2Reg));

	if (keepAlpha)
	{
		/* Last but not least, alpha. */
		AND(16, R(colorReg), Imm16(0xF << 12));
		SHL(32, R(colorReg), Imm8(16));
		OR(32, R(colorReg), R(temp1Reg));

		/* Copy to temp1 again for swizzling. */
		OR(32, R(temp1Reg), R(colorReg));
	}
	else
	{
		/* Overwrite colorReg (we need temp1 as a copy anyway.) */
		MOV(32, R(colorReg), R(temp1Reg));
	}

	/* Masking isn't necessary here since everything is 4 wide. */
	SHR(32, R(temp1Reg), Imm8(4));
	OR(32, R(colorReg), R(temp1Reg));
	return true;
}

#endif
