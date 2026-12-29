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
#include <string.h>
#include <retro_miscellaneous.h>

#include "GPU/Software/SoftJit.h"

#ifdef HAVE_SOFT_JIT

#include "Common/BitScan.h"
#include "Common/CPUDetect.h"
#include "Common/LogC.h"
#include "Common/x64Emitter.h"
#include "GPU/GPUState.h"
#include "GPU/Software/Sampler.h"
#include "GPU/ge_constants.h"

static int stackArgPos_;
static int stackIDOffset_;
static int stackLevelOffset_;
static int stackUV1Offset_;

static MEM_ALIGNED16(const u32, color4444mask[4]) = { 0xf00ff00f, 0xf00ff00f, 0xf00ff00f, 0xf00ff00f };

/* In the code space, NULL until they are written */
static const u8 *constWidthHeight16f_;
static const u8 *constWidthMinus1i_;
static const u8 *constHeightMinus1i_;
static const u8 *constUNext_;
static const u8 *constVNext_;
static const u8 *constOnes32_;
static const u8 *constOnes16_;
static const u8 *constMaxTexel32_;
static const u8 *const10All16_;
static const u8 *const10Low_;
static const u8 *const10All8_;
static const u8 *const5551Swizzle_;
static const u8 *const5650Swizzle_;

static const int fetchArgs[] = { GEN_ARG_U, GEN_ARG_V, GEN_ARG_TEXPTR, GEN_ARG_BUFW, GEN_ARG_LEVEL, GEN_ARG_ID };
static const int nearestArgs[] = { VEC_ARG_S, VEC_ARG_T, VEC_ARG_COLOR, GEN_ARG_TEXPTR_PTR, GEN_ARG_BUFW_PTR, GEN_ARG_LEVEL, GEN_ARG_LEVELFRAC, GEN_ARG_ID };
static const int texelArgs[] = { GEN_ARG_U, GEN_ARG_V, GEN_ARG_TEXPTR, GEN_ARG_BUFW, GEN_ARG_LEVEL, GEN_ARG_LEVELFRAC };
static const int linearArgs[] = { VEC_ARG_S, VEC_ARG_T, VEC_ARG_COLOR, GEN_ARG_TEXPTR_PTR, GEN_ARG_BUFW_PTR, GEN_ARG_LEVEL, GEN_ARG_LEVELFRAC, GEN_ARG_ID };
#if PPSSPP_PLATFORM(WINDOWS)
static const int vecSaved[] = { XMM6, XMM7, XMM8, XMM9, XMM10, XMM11, XMM12 };
#endif
static const int genSaved[] = { R15, R14, R13, R12 };

static void write_constant_pool(const SamplerID *id);
static X64Reg get_sampler_id(void);
static void unlock_sampler_id(X64Reg *r);
static bool Jit_FetchQuad(const SamplerID *id, bool level1);
static bool Jit_GetDataQuad(const SamplerID *id, bool level1, int bitsPerTexel);
static bool Jit_TransformClutIndexQuad(const SamplerID *id, int bitsPerIndex);
static bool Jit_ReadClutQuad(const SamplerID *id, bool level1);
static bool Jit_BlendQuad(const SamplerID *id, bool level1);
static bool Jit_ApplyTextureFunc(const SamplerID *id);
static bool Jit_ReadTextureFormat(const SamplerID *id);
static bool Jit_GetDXT1Color(const SamplerID *id, int blockSize, int alpha);
static bool Jit_ApplyDXTAlpha(const SamplerID *id);
static bool Jit_GetTexData(const SamplerID *id, int bitsPerTexel);
static bool Jit_GetTexDataSwizzled4(const SamplerID *id);
static bool Jit_GetTexDataSwizzled(const SamplerID *id, int bitsPerTexel);
static bool Jit_GetTexelCoords(const SamplerID *id);
static bool Jit_GetTexelCoordsQuad(const SamplerID *id);
static bool Jit_PrepareDataOffsets(const SamplerID *id, X64Reg uReg, X64Reg vReg, bool level1);
static bool Jit_PrepareDataDirectOffsets(const SamplerID *id, X64Reg uReg, X64Reg vReg, bool level1, int bitsPerTexel);
static bool Jit_PrepareDataSwizzledOffsets(const SamplerID *id, X64Reg uReg, X64Reg vReg, bool level1, int bitsPerTexel);
static bool Jit_PrepareDataDXTOffsets(const SamplerID *id, X64Reg uReg, X64Reg vReg, bool level1, int blockSize);
static bool Jit_DecodeQuad(const SamplerID *id, bool level1);
static bool Jit_Decode5650Quad(const SamplerID *id, X64Reg quadReg);
static bool Jit_Decode5650(const SamplerID *id);
static bool Jit_Decode5551Quad(const SamplerID *id, X64Reg quadReg);
static bool Jit_Decode5551(const SamplerID *id);
static bool Jit_Decode4444Quad(const SamplerID *id, X64Reg quadReg);
static bool Jit_Decode4444(const SamplerID *id);
static bool Jit_TransformClutIndex(const SamplerID *id, int bitsPerIndex);
static bool Jit_ReadClutColor(const SamplerID *id);

void sampler_compile_reset(void)
{
	constWidthHeight16f_ = NULL;
	constWidthMinus1i_ = NULL;
	constHeightMinus1i_ = NULL;
	constUNext_ = NULL;
	constVNext_ = NULL;
	constOnes32_ = NULL;
	constOnes16_ = NULL;
	constMaxTexel32_ = NULL;
	const10All16_ = NULL;
	const10Low_ = NULL;
	const10All8_ = NULL;
	const5551Swizzle_ = NULL;
	const5650Swizzle_ = NULL;
}

static void const_4x32(const u8 **ptr, u32 x, u32 y, u32 z, u32 w)
{
	if (*ptr)
		return;
	*ptr = AlignCode16();
	code_write32(x);
	code_write32(y);
	code_write32(z);
	code_write32(w);
}

/* After something that failed: as if nothing was written */
static void restart(code_space_t *space, const u8 *start, const char *what, const SamplerID *id)
{
	char desc[SOFT_DESC_SIZE];

	rc_reset();
	code_ptr = (u8 *)start;
	code_space_end(space);
	describe_sampler_id(id, desc, sizeof(desc));
	ERROR_LOG(LOG_G3D, "Failed to compile %s %s", what, desc);
}

static void load_ptrs(bool level1)
{
	X64Reg bufwReg = rc_alloc(GEN_ARG_BUFW);
	X64Reg bufwPtrReg = rc_find(GEN_ARG_BUFW_PTR);
	X64Reg srcReg, srcPtrReg;

	MOVZX(32, 16, bufwReg, MDisp(bufwPtrReg, level1 ? 2 : 0));
	rc_unlock(&bufwPtrReg, GEN_ARG_BUFW_PTR);
	rc_unlock(&bufwReg, GEN_ARG_BUFW);
	rc_force_retain(GEN_ARG_BUFW);

	srcReg = rc_alloc(GEN_ARG_TEXPTR);
	srcPtrReg = rc_find(GEN_ARG_TEXPTR_PTR);
	MOV(64, R(srcReg), MDisp(srcPtrReg, level1 ? 8 : 0));
	rc_unlock(&srcPtrReg, GEN_ARG_TEXPTR_PTR);
	rc_unlock(&srcReg, GEN_ARG_TEXPTR);
	rc_force_retain(GEN_ARG_TEXPTR);
}

static bool prepare_data_offsets(const SamplerID *id, int uPurpose, int vPurpose, bool level1)
{
	X64Reg uReg = rc_find(uPurpose);
	X64Reg vReg = rc_find(vPurpose);
	bool success = Jit_PrepareDataOffsets(id, uReg, vReg, level1);

	rc_unlock(&uReg, uPurpose);
	rc_unlock(&vReg, vPurpose);
	return success;
}

#if PPSSPP_PLATFORM(WINDOWS)
#define uArgReg RCX
#define vArgReg RDX
#define srcArgReg R8
#define bufwArgReg R9
#else
#define uArgReg RDI
#define vArgReg RSI
#define srcArgReg RDX
#define bufwArgReg RCX
#endif

/* This stores the result in an XMM for later processing.
 * We map lookups to nearest CALLs, with arg order: u, v, src, bufw, level */
static void nearest_call(const u8 *nearest, int off, bool level1)
{
	X64Reg uReg = rc_find(level1 ? VEC_U1 : VEC_ARG_U);
	X64Reg vReg = rc_find(level1 ? VEC_V1 : VEC_ARG_V);
	X64Reg indexReg, srcReg, bufwReg, vecResultReg;

	/* Otherwise, we'll overwrite them... */

	if (cpu_info.bSSE4_1)
	{
		PEXTRD(R(uArgReg), uReg, off / 4);
		PEXTRD(R(vArgReg), vReg, off / 4);
	}
	else
	{
		MOVD_xmm_ST(R(uArgReg), uReg);
		MOVD_xmm_ST(R(vArgReg), vReg);
		PSRLDQ_I(uReg, 4);
		PSRLDQ_I(vReg, 4);
	}
	rc_unlock(&uReg, level1 ? VEC_U1 : VEC_ARG_U);
	rc_unlock(&vReg, level1 ? VEC_V1 : VEC_ARG_V);

	indexReg = rc_find(level1 ? VEC_INDEX1 : VEC_INDEX);
	if (cpu_info.bSSE4_1)
		PEXTRD(R(srcArgReg), indexReg, off / 4);
	else
	{
		MOVD_xmm_ST(R(srcArgReg), indexReg);
		PSRLDQ_I(indexReg, 4);
	}
	rc_unlock(&indexReg, level1 ? VEC_INDEX1 : VEC_INDEX);

	srcReg = rc_find(GEN_ARG_TEXPTR_PTR);
	bufwReg = rc_find(GEN_ARG_BUFW_PTR);
	ADD(64, R(srcArgReg), MDisp(srcReg, level1 ? 8 : 0));
	MOVZX(32, 16, bufwArgReg, MDisp(bufwReg, level1 ? 2 : 0));
	/* Leave level/levelFrac, we just always load from RAM on Windows and lock on POSIX. */
	rc_unlock(&srcReg, GEN_ARG_TEXPTR_PTR);
	rc_unlock(&bufwReg, GEN_ARG_BUFW_PTR);

	CALL(nearest);

	vecResultReg = rc_find(level1 ? VEC_RESULT1 : VEC_RESULT);
	if (cpu_info.bSSE4_1)
		PINSRD(vecResultReg, R(RAX), off / 4);
	else if (off == 0)
		MOVD_xmm(vecResultReg, R(RAX));
	else
	{
		X64Reg tempReg = rc_alloc(VEC_TEMP0);

		MOVD_xmm(tempReg, R(RAX));
		PSLLDQ_I(tempReg, off);
		POR(vecResultReg, R(tempReg));
		rc_release(&tempReg, VEC_TEMP0);
	}
	rc_unlock(&vecResultReg, level1 ? VEC_RESULT1 : VEC_RESULT);
}

static void use_alpha_from(X64Reg resultReg, X64Reg alphaColorReg)
{
	if (cpu_info.bSSE4_1)
	{
		/* Copy only alpha. */
		PBLENDW(resultReg, R(alphaColorReg), 0x08);
	}
	else
	{
		PSRLDQ_I(alphaColorReg, 6);
		PSLLDQ_I(alphaColorReg, 6);
		/* Zero out the result alpha and OR them together. */
		PSLLDQ_I(resultReg, 10);
		PSRLDQ_I(resultReg, 10);
		POR(resultReg, R(alphaColorReg));
	}
}

static void clamp_wrap_size(X64Reg dest, X64Reg sReg, X64Reg tReg, X64Reg idReg, X64Reg levelReg, X64Reg tempReg, bool clamp, bool isY, bool isLevel1)
{
	const int offset = (int)offsetof(SamplerID, cached.sizes[0].w) + (isY ? 2 : 0) + (isLevel1 ? 4 : 0);

	/* Grab the size, already pre-shifted for us. */
	MOVZX(32, 16, tempReg, MComplex(idReg, levelReg, SCALE_4, offset));

	/* Grab the size from the multiply. */
	if (cpu_info.bSSE4_1)
	{
		if (isY || isLevel1)
			PEXTRD(R(dest), sReg, (isY ? 1 : 0) + (isLevel1 ? 2 : 0));
		else
			MOVD_xmm_ST(R(dest), sReg);
	}
	else
	{
		X64Reg srcReg = isLevel1 ? tReg : sReg;

		MOVD_xmm_ST(R(dest), srcReg);
		if (!isY)
			PSRLDQ_I(srcReg, 4);
	}

	SUB(32, R(tempReg), Imm8(1));
	AND(32, R(tempReg), Imm32(0x000001FF));
	if (clamp)
	{
		CMP(32, R(dest), R(tempReg));
		CMOVcc(32, dest, R(tempReg), CC_G);
		XOR(32, R(tempReg), R(tempReg));
		CMP(32, R(dest), R(tempReg));
		CMOVcc(32, dest, R(tempReg), CC_L);
	}
	else
		AND(32, R(dest), R(tempReg));
}

static void clamp_wrap(X64Reg dest, bool clamp, int shift)
{
	/* Clamp and wrap both max out at 512. */
	if (shift > 9)
		shift = 9;

	if (clamp)
	{
		X64Reg tempReg = rc_alloc(GEN_TEMP0);

		MOV(32, R(tempReg), Imm32((1 << shift) - 1));
		CMP(32, R(dest), R(tempReg));
		CMOVcc(32, dest, R(tempReg), CC_G);
		XOR(32, R(tempReg), R(tempReg));
		CMP(32, R(dest), R(tempReg));
		CMOVcc(32, dest, R(tempReg), CC_L);
		rc_release(&tempReg, GEN_TEMP0);
	}
	else
		AND(32, R(dest), Imm32((1 << shift) - 1));
}

static void clamp_quad(bool clamp, X64Reg stReg, OpArg bound, X64Reg temp0ClampReg, bool *temp0ClampZero)
{
	if (!clamp)
	{
		/* Wrapping is easy. */
		PAND(stReg, bound);
		return;
	}

	if (!*temp0ClampZero)
		PXOR(temp0ClampReg, R(temp0ClampReg));
	*temp0ClampZero = true;

	if (cpu_info.bSSE4_1)
	{
		PMINSD(stReg, bound);
		PMAXSD(stReg, R(temp0ClampReg));
	}
	else
	{
		*temp0ClampZero = false;
		/* Set temp to max(0, stReg) = AND(NOT(0 > stReg), stReg). */
		PCMPGTD(temp0ClampReg, R(stReg));
		PANDN(temp0ClampReg, R(stReg));

		/* Now make a mask where bound is greater than the ST value in temp0ClampReg. */
		if (cpu_info.bAVX && op_is_reg(bound))
			VPCMPGTD(128, stReg, op_reg(bound), R(temp0ClampReg));
		else
		{
			MOVDQA(stReg, bound);
			PCMPGTD(stReg, R(temp0ClampReg));
		}
		/* Throw away the values that are greater in our temp0ClampReg in progress result. */
		PAND(temp0ClampReg, R(stReg));

		/* Now, set bound only where ST was too high. */
		PANDN(stReg, bound);
		/* And put in the values that were fine. */
		POR(stReg, R(temp0ClampReg));
	}
}

const u8 *sampler_compile_fetch(code_space_t *space, const SamplerID *id)
{
	const u8 *start;
	X64Reg vecResultReg, resultReg;

	RC_SETUP_ABI(fetchArgs);
	rc_take(RAX, GEN_RESULT);
	rc_change_reg(XMM0, VEC_RESULT);

	code_space_begin(space, 2048);
	start = AlignCode16();

#if PPSSPP_PLATFORM(WINDOWS)
	/* RET and shadow space. */
	stackArgPos_ = 8 + 32;
	stackIDOffset_ = 8;
	stackLevelOffset_ = 0;
#else
	stackArgPos_ = 0;
	stackIDOffset_ = -1;
	stackLevelOffset_ = -1;
#endif

	/* This reads the pixel data into resultReg from the args. */
	if (!Jit_ReadTextureFormat(id))
	{
		restart(space, start, "fetch", id);
		return NULL;
	}

	rc_force_release(GEN_ARG_LEVEL);
	rc_force_release(GEN_ARG_ID);

	vecResultReg = rc_find(VEC_RESULT);

	resultReg = rc_find(GEN_RESULT);
	MOVD_xmm(vecResultReg, R(resultReg));
	rc_unlock(&resultReg, GEN_RESULT);
	rc_force_release(GEN_RESULT);

	if (cpu_info.bSSE4_1)
		PMOVZXBD(vecResultReg, R(vecResultReg));
	else
	{
		X64Reg vecTempReg = rc_alloc(VEC_TEMP0);

		PXOR(vecTempReg, R(vecTempReg));
		PUNPCKLBW(vecResultReg, R(vecTempReg));
		PUNPCKLWD(vecResultReg, R(vecTempReg));
		rc_release(&vecTempReg, VEC_TEMP0);
	}
	rc_unlock(&vecResultReg, VEC_RESULT);

	RET();

	rc_reset();

	code_space_end(space);
	return start;
}

const u8 *sampler_compile_nearest(code_space_t *space, const SamplerID *id)
{
	const u8 *start;
	bool success;
	X64Reg resultReg, vecResultReg;

	code_space_begin(space, 2048);

	/* Let's drop some helpful constants here. */
	write_constant_pool(id);

	start = AlignCode16();

	RC_SETUP_ABI(nearestArgs);

#if SOFTRAST_VECTOR_ARGS_BY_REF
	/* The color's address, in its position's register. */
	{
		X64Reg colorReg = rc_find(VEC_ARG_COLOR);

		MOVDQU(colorReg, MatR(R8));
		rc_unlock(&colorReg, VEC_ARG_COLOR);
	}
#endif

#if PPSSPP_PLATFORM(WINDOWS)
	/* RET + shadow space. */
	stackArgPos_ = 8 + 32;

	/* Positions: stackArgPos_+0=bufwptr, stackArgPos_+8=level, stackArgPos_+16=levelFrac */
	stackIDOffset_ = 24;
	stackLevelOffset_ = 8;
#else
	stackArgPos_ = 0;
	/* No args on the stack. */
	stackIDOffset_ = -1;
	stackLevelOffset_ = -1;
#endif

	/* Start out by saving some registers, since we'll need more. */
	PUSH(R15);
	PUSH(R14);
	PUSH(R13);
	PUSH(R12);
	rc_add(R15, GEN_INVALID);
	rc_add(R14, GEN_INVALID);
	rc_add(R13, GEN_INVALID);
	rc_add(R12, GEN_INVALID);
	stackArgPos_ += 32;

#if PPSSPP_PLATFORM(WINDOWS)
	/* Use the shadow space to save U1/V1. */
	stackUV1Offset_ = -8;
#else
	/* Use the red zone, but account for the R15-R12 we push just below. */
	stackUV1Offset_ = -stackArgPos_ - 8;
#endif

	/* We can throw these away right off if there are no mips. */
	if (!id->hasAnyMips && rc_has(GEN_ARG_LEVEL) && id->useSharedClut)
		rc_force_release(GEN_ARG_LEVEL);
	if (!id->hasAnyMips && rc_has(GEN_ARG_LEVELFRAC))
		rc_force_release(GEN_ARG_LEVELFRAC);

	if (rc_has(GEN_ARG_LEVELFRAC))
	{
		/* On Linux, RCX is currently levelFrac, but we'll need it for other things. */
		if (!cpu_info.bBMI2)
		{
			X64Reg levelFracReg = rc_find(GEN_ARG_LEVELFRAC);

			MOV(64, R(R15), R(levelFracReg));
			rc_unlock(&levelFracReg, GEN_ARG_LEVELFRAC);
			rc_force_release(GEN_ARG_LEVELFRAC);
			rc_take(R15, GEN_ARG_LEVELFRAC);
		}
	}
	else if (!rc_has(GEN_ARG_BUFW_PTR))
	{
		/* Let's load bufwptr into regs.  RDX is free. */
		MOV(64, R(RDX), MDisp(RSP, stackArgPos_ + 0));
		rc_take(RDX, GEN_ARG_BUFW_PTR);
	}
	/* Okay, now lock RCX as a shifting reg. */
	if (!cpu_info.bBMI2)
		rc_take(RCX, GEN_SHIFTVAL);

	success = true;

	/* Convert S/T + X/Y to U/V (and U1/V1 if appropriate.) */
	success = success && Jit_GetTexelCoords(id);

	/* At this point, XMM0 should be free.  Swap it to the result. */
	success = success && rc_change_reg(XMM0, VEC_RESULT);
	/* Let's also pick a reg for GEN_RESULT - doesn't matter which. */
	resultReg = rc_alloc(GEN_RESULT);
	rc_unlock(&resultReg, GEN_RESULT);
	rc_force_retain(GEN_RESULT);

	load_ptrs(false);
	success = success && Jit_ReadTextureFormat(id);

	/* Convert that to 16-bit from 8-bit channels. */
	vecResultReg = rc_find(VEC_RESULT);
	resultReg = rc_find(GEN_RESULT);
	MOVD_xmm(vecResultReg, R(resultReg));
	if (cpu_info.bSSE4_1)
		PMOVZXBW(vecResultReg, R(vecResultReg));
	else
	{
		X64Reg zeroReg = soft_zero_vec();

		PUNPCKLBW(vecResultReg, R(zeroReg));
		rc_unlock(&zeroReg, VEC_ZERO);
	}
	rc_unlock(&resultReg, GEN_RESULT);
	rc_unlock(&vecResultReg, VEC_RESULT);

	if (id->hasAnyMips)
	{
		X64Reg vecResultReg = rc_alloc(VEC_RESULT1);
		FixupBranch skip;
		X64Reg uReg, vReg, resultReg;
		bool hadId, hadZero;

		if (rc_has(GEN_ARG_LEVELFRAC))
		{
			X64Reg levelFracReg = rc_find(GEN_ARG_LEVELFRAC);

			CMP(8, R(levelFracReg), Imm8(0));
			rc_unlock(&levelFracReg, GEN_ARG_LEVELFRAC);
		}
		else
			CMP(8, MDisp(RSP, stackArgPos_ + 16), Imm8(0));
		skip = J_CC(CC_Z, true);

		/* Modify the level, so the new level value is used.  We don't need the old. */
		if (rc_has(GEN_ARG_LEVEL))
		{
			X64Reg levelReg = rc_find(GEN_ARG_LEVEL);

			ADD(32, R(levelReg), Imm8(1));
			rc_unlock(&levelReg, GEN_ARG_LEVEL);
		}
		else
		{
			/* It's fine to just modify this in place. */
			ADD(32, MDisp(RSP, stackArgPos_ + stackLevelOffset_), Imm8(1));
		}

		/* This is inside the conditional, but it's okay because we throw it away after. */
		load_ptrs(true);
		rc_force_release(GEN_ARG_BUFW_PTR);
		rc_force_release(GEN_ARG_TEXPTR_PTR);

		uReg = rc_alloc(GEN_ARG_U);
		MOV(32, R(uReg), MDisp(RSP, stackArgPos_ + stackUV1Offset_ + 0));
		rc_unlock(&uReg, GEN_ARG_U);
		rc_force_retain(GEN_ARG_U);

		vReg = rc_alloc(GEN_ARG_V);
		MOV(32, R(vReg), MDisp(RSP, stackArgPos_ + stackUV1Offset_ + 4));
		rc_unlock(&vReg, GEN_ARG_V);
		rc_force_retain(GEN_ARG_V);

		hadId = rc_has(GEN_ID);
		hadZero = rc_has(VEC_ZERO);
		success = success && Jit_ReadTextureFormat(id);

		resultReg = rc_find(GEN_RESULT);
		MOVD_xmm(vecResultReg, R(resultReg));
		if (cpu_info.bSSE4_1)
			PMOVZXBW(vecResultReg, R(vecResultReg));
		else
		{
			X64Reg zeroReg = soft_zero_vec();

			PUNPCKLBW(vecResultReg, R(zeroReg));
			rc_unlock(&zeroReg, VEC_ZERO);
		}
		rc_unlock(&resultReg, GEN_RESULT);

		/* Since we're inside a conditional, make sure these go away if we allocated them. */
		if (!hadId && rc_has(GEN_ID))
			rc_force_release(GEN_ID);
		if (!hadZero && rc_has(VEC_ZERO))
			rc_force_release(VEC_ZERO);

		SetJumpTarget(skip);

		rc_unlock(&vecResultReg, VEC_RESULT1);
	}
	else
	{
		rc_force_release(GEN_ARG_BUFW_PTR);
		rc_force_release(GEN_ARG_TEXPTR_PTR);
	}

	/* We're done with these now. */
	rc_force_release(GEN_ARG_TEXPTR_PTR);
	rc_force_release(GEN_ARG_BUFW_PTR);
	rc_force_release(GEN_ARG_LEVEL);
	rc_force_release(GEN_SHIFTVAL);
	rc_force_release(GEN_RESULT);

	if (id->hasAnyMips)
	{
		X64Reg levelFracReg, fracReg, color1Reg, invFracReg;
		FixupBranch skip;

		if (!rc_has(GEN_ARG_LEVELFRAC))
		{
			X64Reg levelFracReg = rc_alloc(GEN_ARG_LEVELFRAC);

			MOVZX(32, 8, levelFracReg, MDisp(RSP, stackArgPos_ + 16));
			rc_unlock(&levelFracReg, GEN_ARG_LEVELFRAC);
			rc_force_retain(GEN_ARG_LEVELFRAC);
		}

		levelFracReg = rc_find(GEN_ARG_LEVELFRAC);
		CMP(8, R(levelFracReg), Imm8(0));
		skip = J_CC(CC_Z, true);

		/* TODO: PMADDWD?  Refactor shared?
		 * First, broadcast the levelFrac value into an XMM. */
		fracReg = rc_alloc(VEC_TEMP0);
		MOVD_xmm(fracReg, R(levelFracReg));
		PSHUFLW(fracReg, R(fracReg), _MM_SHUFFLE(0, 0, 0, 0));
		rc_unlock(&levelFracReg, GEN_ARG_LEVELFRAC);
		rc_force_release(GEN_ARG_LEVELFRAC);

		/* Multiply level1 color by the fraction. */
		color1Reg = rc_find(VEC_RESULT1);
		PMULLW(color1Reg, R(fracReg));

		/* Okay, next we need an inverse for color 0. */
		invFracReg = rc_alloc(VEC_TEMP1);
		MOVDQA(invFracReg, M(const10All16_));
		PSUBW(invFracReg, R(fracReg));

		/* And multiply. */
		PMULLW(XMM0, R(invFracReg));
		rc_release(&fracReg, VEC_TEMP0);
		rc_release(&invFracReg, VEC_TEMP1);

		/* Okay, now sum and divide by 16 (which is what the fraction maxed at.) */
		PADDW(XMM0, R(color1Reg));
		PSRLW_I(XMM0, 4);

		/* And now we're done with color1Reg/VEC_RESULT1. */
		rc_unlock(&color1Reg, VEC_RESULT1);
		rc_force_release(VEC_RESULT1);

		SetJumpTarget(skip);
	}

	/* Finally, it's time to apply the texture function. */
	success = success && Jit_ApplyTextureFunc(id);

	/* Last of all, convert to 32-bit channels. */
	if (cpu_info.bSSE4_1)
		PMOVZXWD(XMM0, R(XMM0));
	else
	{
		X64Reg zeroReg = soft_zero_vec();

		PUNPCKLWD(XMM0, R(zeroReg));
		rc_unlock(&zeroReg, VEC_ZERO);
	}

	rc_force_release(VEC_RESULT);
	rc_force_release(GEN_ARG_ID);

	if (!success)
	{
		restart(space, start, "nearest", id);
		return NULL;
	}

	POP(R12);
	POP(R13);
	POP(R14);
	POP(R15);

	RET();

	rc_reset();

	code_space_end(space);
	return start;
}

const u8 *sampler_compile_linear(code_space_t *space, const SamplerID *id)
{
	const u8 *nearest;
	const u8 *linearResetPos;
	const u8 *start;
	bool success;

	code_space_begin(space, 2048);

	/* We don't use stackArgPos_ here, this is just for DXT. */
	stackArgPos_ = -1;

	/* Let's drop some helpful constants here. */
	write_constant_pool(id);

	nearest = NULL;
	if (id->texfmt >= GE_TFMT_DXT1)
	{
		RC_SETUP_ABI(texelArgs);
		rc_take(RAX, GEN_RESULT);
		rc_take(XMM0, VEC_ARG_U);
		rc_take(XMM1, VEC_ARG_V);
		rc_take(XMM5, VEC_RESULT);
#if !PPSSPP_PLATFORM(WINDOWS)
		if (id->hasAnyMips)
		{
			rc_take(XMM6, VEC_U1);
			rc_take(XMM7, VEC_V1);
			rc_take(XMM8, VEC_RESULT1);
			rc_take(XMM12, VEC_INDEX1);
		}
		rc_take(XMM9, VEC_ARG_COLOR);
		rc_take(XMM10, VEC_FRAC);
		rc_take(XMM11, VEC_INDEX);
#endif

		/* We'll first write the nearest sampler, which we will CALL.
		 * This may differ slightly based on the "linear" flag. */
		nearest = AlignCode16();

		if (!Jit_ReadTextureFormat(id))
		{
			restart(space, nearest, "linear nearest", id);
			return NULL;
		}

		RET();

		rc_force_release(GEN_RESULT);
		rc_force_release(VEC_ARG_U);
		rc_force_release(VEC_ARG_V);
		rc_force_release(VEC_RESULT);

		rc_force_release(GEN_ARG_LEVEL);
		rc_force_release(GEN_ARG_LEVELFRAC);
		rc_force_release(VEC_U1);
		rc_force_release(VEC_V1);
		rc_force_release(VEC_RESULT1);
		rc_force_release(VEC_ARG_COLOR);
		rc_force_release(VEC_FRAC);
		rc_force_release(VEC_INDEX);
		rc_force_release(VEC_INDEX1);
		rc_reset();
	}
	code_space_end(space);

	/* Now the actual linear func, which is exposed externally. */
	linearResetPos = code_ptr;

	RC_SETUP_ABI(linearArgs);

#if PPSSPP_PLATFORM(WINDOWS)
	/* RET + shadow space. */
	stackArgPos_ = 8 + 32;
	/* Free up some more vector regs on Windows too, where we're a bit tight. */
	stackArgPos_ += soft_prolog(space, vecSaved, ARRAY_SIZE(vecSaved), genSaved, ARRAY_SIZE(genSaved));

	/* Positions: stackArgPos_+0=bufwptr, stackArgPos_+8=level, stackArgPos_+16=levelFrac */
	stackIDOffset_ = 24;
	stackLevelOffset_ = 8;

	/* If needed, we could store UV1 data in shadow space, but we no longer do. */
	stackUV1Offset_ = -8;
#else
	stackArgPos_ = 0;
	stackArgPos_ += soft_prolog(space, NULL, 0, genSaved, ARRAY_SIZE(genSaved));
	stackIDOffset_ = -1;
	stackLevelOffset_ = -1;

	/* Use the red zone. */
	stackUV1Offset_ = -stackArgPos_ - 8;
#endif

#if SOFTRAST_VECTOR_ARGS_BY_REF
	/* The color's address, in its position's register. After the prolog, where the function starts. */
	{
		X64Reg colorReg = rc_find(VEC_ARG_COLOR);

		MOVDQU(colorReg, MatR(R8));
		rc_unlock(&colorReg, VEC_ARG_COLOR);
	}
#endif

	/* This is what we'll put in them, anyway... */
	if (nearest != NULL)
	{
		rc_take(XMM10, VEC_FRAC);
		rc_take(XMM11, VEC_INDEX);
		if (id->hasAnyMips)
			rc_take(XMM12, VEC_INDEX1);
	}

	/* Reserve a couple regs that the nearest CALL won't use. */
	if (id->hasAnyMips)
	{
		rc_change_reg(XMM6, VEC_U1);
		rc_change_reg(XMM7, VEC_V1);
		rc_force_retain(VEC_U1);
		rc_force_retain(VEC_V1);
	}
	else if (rc_has(GEN_ARG_LEVELFRAC))
		rc_force_release(GEN_ARG_LEVELFRAC);

	/* Save prim color for later in a different XMM too if we're using the nearest helper. */
	if (nearest != NULL)
	{
		X64Reg primColorReg = rc_find(VEC_ARG_COLOR);

		MOVDQA(XMM9, R(primColorReg));
		rc_unlock(&primColorReg, VEC_ARG_COLOR);
		rc_force_release(VEC_ARG_COLOR);
		rc_take(XMM9, VEC_ARG_COLOR);
	}

	/* The CALLs also use the register that the level fraction may come in. */
	if (nearest != NULL && rc_has(GEN_ARG_LEVELFRAC))
	{
		X64Reg levelFracReg = rc_find(GEN_ARG_LEVELFRAC);

		MOV(32, R(R12), R(levelFracReg));
		rc_unlock(&levelFracReg, GEN_ARG_LEVELFRAC);
		rc_force_release(GEN_ARG_LEVELFRAC);
		rc_take(R12, GEN_ARG_LEVELFRAC);
	}

	/* We also want to save src and bufw for later.  Might be in a reg already. */
	if (rc_has(GEN_ARG_TEXPTR_PTR) && rc_has(GEN_ARG_BUFW_PTR))
	{
		X64Reg srcReg = rc_find(GEN_ARG_TEXPTR_PTR);
		X64Reg bufwReg = rc_find(GEN_ARG_BUFW_PTR);

		MOV(64, R(R14), R(srcReg));
		MOV(64, R(R15), R(bufwReg));
		rc_unlock(&srcReg, GEN_ARG_TEXPTR_PTR);
		rc_unlock(&bufwReg, GEN_ARG_BUFW_PTR);
		rc_force_release(GEN_ARG_TEXPTR_PTR);
		rc_force_release(GEN_ARG_BUFW_PTR);
	}
	else if (rc_has(GEN_ARG_TEXPTR_PTR))
	{
		X64Reg srcReg = rc_find(GEN_ARG_TEXPTR_PTR);

		MOV(64, R(R14), R(srcReg));
		rc_unlock(&srcReg, GEN_ARG_TEXPTR_PTR);
		rc_force_release(GEN_ARG_TEXPTR_PTR);
		MOV(64, R(R15), MDisp(RSP, stackArgPos_ + 0));
	}
	else
	{
		MOV(64, R(R14), MDisp(RSP, stackArgPos_ + 0));
		MOV(64, R(R15), MDisp(RSP, stackArgPos_ + 8));
	}

	/* Okay, and now remember we moved to R14/R15. */
	rc_take(R14, GEN_ARG_TEXPTR_PTR);
	if (!rc_has(GEN_ARG_BUFW_PTR))
		rc_take(R15, GEN_ARG_BUFW_PTR);

	success = true;

	/* Our first goal is to convert S/T and X/Y into U/V and frac_u/frac_v. */
	success = success && Jit_GetTexelCoordsQuad(id);

	success = success && prepare_data_offsets(id, VEC_ARG_U, VEC_ARG_V, false);
	if (id->hasAnyMips)
		success = success && prepare_data_offsets(id, VEC_U1, VEC_V1, true);

	/* The data offset goes into V, except in the CLUT4 case and DXT (nearest func) cases. */
	if (nearest == NULL && id->texfmt != GE_TFMT_CLUT4)
		rc_force_release(VEC_ARG_U);

	/* Hard allocate results if we're using the func method. */
	if (nearest != NULL)
	{
		rc_take(XMM5, VEC_RESULT);
		if (id->hasAnyMips)
			rc_take(XMM8, VEC_RESULT1);
	}

	if (nearest != NULL)
	{
		nearest_call(nearest, 0, false);
		nearest_call(nearest, 4, false);
		nearest_call(nearest, 8, false);
		nearest_call(nearest, 12, false);

		/* After doing the calls, certain cached things aren't safe. */
		rc_force_release(GEN_ID);
		rc_force_release(VEC_ZERO);
	}
	else
		success = success && Jit_FetchQuad(id, false);

	if (id->hasAnyMips)
	{
		FixupBranch skip;

		if (rc_has(GEN_ARG_LEVELFRAC))
		{
			X64Reg levelFracReg = rc_find(GEN_ARG_LEVELFRAC);

			CMP(8, R(levelFracReg), Imm8(0));
			rc_unlock(&levelFracReg, GEN_ARG_LEVELFRAC);
		}
		else
			CMP(8, MDisp(RSP, stackArgPos_ + 16), Imm8(0));
		skip = J_CC(CC_Z, true);

		/* Modify the level, so the new level value is used.  We don't need the old. */
		if (rc_has(GEN_ARG_LEVEL))
		{
			X64Reg levelReg = rc_find(GEN_ARG_LEVEL);

			ADD(32, R(levelReg), Imm8(1));
			rc_unlock(&levelReg, GEN_ARG_LEVEL);
		}
		else
		{
			/* It's fine to just modify this in place. */
			ADD(32, MDisp(RSP, stackArgPos_ + stackLevelOffset_), Imm8(1));
		}

		if (nearest != NULL)
		{
			nearest_call(nearest, 0, true);
			nearest_call(nearest, 4, true);
			nearest_call(nearest, 8, true);
			nearest_call(nearest, 12, true);
		}
		else
			success = success && Jit_FetchQuad(id, true);

		SetJumpTarget(skip);
	}

	/* We're done with these now. */
	if (nearest != NULL)
	{
		rc_force_release(VEC_ARG_U);
		rc_force_release(VEC_ARG_V);
		rc_force_release(VEC_INDEX);
	}
	rc_force_release(VEC_INDEX1);
	rc_force_release(VEC_U1);
	rc_force_release(VEC_V1);
	rc_force_release(GEN_ARG_TEXPTR_PTR);
	rc_force_release(GEN_ARG_BUFW_PTR);
	rc_force_release(GEN_ARG_LEVEL);

	success = success && Jit_DecodeQuad(id, false);
	success = success && Jit_BlendQuad(id, false);
	if (id->hasAnyMips)
	{
		X64Reg levelFracReg, fracReg, color1Reg, invFracReg;
		FixupBranch skip;

		if (!rc_has(GEN_ARG_LEVELFRAC))
		{
			X64Reg levelFracReg = rc_alloc(GEN_ARG_LEVELFRAC);

			MOVZX(32, 8, levelFracReg, MDisp(RSP, stackArgPos_ + 16));
			rc_unlock(&levelFracReg, GEN_ARG_LEVELFRAC);
			rc_force_retain(GEN_ARG_LEVELFRAC);
		}

		levelFracReg = rc_find(GEN_ARG_LEVELFRAC);
		CMP(8, R(levelFracReg), Imm8(0));
		skip = J_CC(CC_Z, true);

		success = success && Jit_DecodeQuad(id, true);
		success = success && Jit_BlendQuad(id, true);

		/* First, broadcast the levelFrac value into an XMM. */
		fracReg = rc_alloc(VEC_TEMP0);
		MOVD_xmm(fracReg, R(levelFracReg));
		PSHUFLW(fracReg, R(fracReg), _MM_SHUFFLE(0, 0, 0, 0));
		rc_unlock(&levelFracReg, GEN_ARG_LEVELFRAC);
		rc_force_release(GEN_ARG_LEVELFRAC);

		/* Multiply level1 color by the fraction. */
		color1Reg = rc_find(VEC_RESULT1);
		PMULLW(color1Reg, R(fracReg));

		/* Okay, next we need an inverse for color 0. */
		invFracReg = rc_alloc(VEC_TEMP1);
		MOVDQA(invFracReg, M(const10All16_));
		PSUBW(invFracReg, R(fracReg));

		/* And multiply. */
		PMULLW(XMM0, R(invFracReg));
		rc_release(&fracReg, VEC_TEMP0);
		rc_release(&invFracReg, VEC_TEMP1);

		/* Okay, now sum and divide by 16 (which is what the fraction maxed at.) */
		PADDW(XMM0, R(color1Reg));
		PSRLW_I(XMM0, 4);

		/* And now we're done with color1Reg/VEC_RESULT1. */
		rc_unlock(&color1Reg, VEC_RESULT1);
		rc_force_release(VEC_RESULT1);

		SetJumpTarget(skip);
	}

	rc_force_release(VEC_FRAC);

	/* Finally, it's time to apply the texture function. */
	success = success && Jit_ApplyTextureFunc(id);

	/* Last of all, convert to 32-bit channels. */
	if (cpu_info.bSSE4_1)
		PMOVZXWD(XMM0, R(XMM0));
	else
	{
		X64Reg zeroReg = soft_zero_vec();

		PUNPCKLWD(XMM0, R(zeroReg));
		rc_unlock(&zeroReg, VEC_ZERO);
	}

	rc_force_release(VEC_RESULT);
	rc_force_release(GEN_ARG_ID);

	if (!success)
	{
		restart(space, nearest ? nearest : linearResetPos, "linear", id);
		return NULL;
	}

	start = soft_epilog(space);
	rc_reset();
	return start;
}

static void write_constant_pool(const SamplerID *id)
{
	/* We reuse constants in any pool, because our code space is small. */
	soft_const_8x16(&const10All16_, 0x10);
	soft_const_4x32(&const10All8_, 0x10101010);
	const_4x32(&const10Low_, 0x00100010, 0x00100010, 0, 0);
	soft_const_4x32(&constOnes32_, 1);
	soft_const_8x16(&constOnes16_, 1);
	/* This is the mask for clamp or wrap, the max texel in the S or T direction. */
	soft_const_4x32(&constMaxTexel32_, 511);
	const_4x32(&constUNext_, 0, 1, 0, 1);
	const_4x32(&constVNext_, 0, 0, 1, 1);
	soft_const_4x32(&const5551Swizzle_, 0x00070707);
	soft_const_4x32(&const5650Swizzle_, 0x00070307);

	/* These are unique to the sampler ID. */
	if (!id->hasAnyMips)
	{
		const float w16f = (float)((1 << id->width0Shift) * 16);
		const float h16f = (float)((1 << id->height0Shift) * 16);
		u32 w16, h16;

		memcpy(&w16, &w16f, sizeof(w16));
		memcpy(&h16, &h16f, sizeof(h16));
		constWidthHeight16f_ = NULL;
		const_4x32(&constWidthHeight16f_, w16, h16, w16, h16);

		constWidthMinus1i_ = NULL;
		soft_const_4x32(&constWidthMinus1i_, id->width0Shift > 9 ? 511 : (1 << id->width0Shift) - 1);
		constHeightMinus1i_ = NULL;
		soft_const_4x32(&constHeightMinus1i_, id->height0Shift > 9 ? 511 : (1 << id->height0Shift) - 1);
	}
	else
	{
		constWidthHeight16f_ = NULL;
		constWidthMinus1i_ = NULL;
		constHeightMinus1i_ = NULL;
	}
}

static X64Reg get_sampler_id(void)
{
	if (rc_has(GEN_ARG_ID))
		return rc_find(GEN_ARG_ID);
	if (!rc_has(GEN_ID))
	{
		X64Reg r = rc_alloc(GEN_ID);

		MOV(PTRBITS, R(r), MDisp(RSP, stackArgPos_ + stackIDOffset_));
		return r;
	}
	return rc_find(GEN_ID);
}

static void unlock_sampler_id(X64Reg *r)
{
	if (rc_has(GEN_ARG_ID))
		rc_unlock(r, GEN_ARG_ID);
	else
		rc_unlock(r, GEN_ID);
}

static bool Jit_FetchQuad(const SamplerID *id, bool level1)
{
	bool success = true;

	switch (id->texfmt)
	{
	case GE_TFMT_5650:
	case GE_TFMT_5551:
	case GE_TFMT_4444:
		success = Jit_GetDataQuad(id, level1, 16);
		/* Mask away the high bits, if loaded via AVX2. */
		if (cpu_info.bAVX2)
		{
			X64Reg destReg = rc_find(level1 ? VEC_RESULT1 : VEC_RESULT);

			PSLLD_I(destReg, 16);
			PSRLD_I(destReg, 16);
			rc_unlock(&destReg, level1 ? VEC_RESULT1 : VEC_RESULT);
		}
		break;

	case GE_TFMT_8888:
		success = Jit_GetDataQuad(id, level1, 32);
		break;

	case GE_TFMT_CLUT32:
		success = Jit_GetDataQuad(id, level1, 32);
		if (success)
			success = Jit_TransformClutIndexQuad(id, 32);
		if (success)
			success = Jit_ReadClutQuad(id, level1);
		break;

	case GE_TFMT_CLUT16:
		success = Jit_GetDataQuad(id, level1, 16);
		if (success)
			success = Jit_TransformClutIndexQuad(id, 16);
		if (success)
			success = Jit_ReadClutQuad(id, level1);
		break;

	case GE_TFMT_CLUT8:
		success = Jit_GetDataQuad(id, level1, 8);
		if (success)
			success = Jit_TransformClutIndexQuad(id, 8);
		if (success)
			success = Jit_ReadClutQuad(id, level1);
		break;

	case GE_TFMT_CLUT4:
		success = Jit_GetDataQuad(id, level1, 4);
		if (success)
			success = Jit_TransformClutIndexQuad(id, 4);
		if (success)
			success = Jit_ReadClutQuad(id, level1);
		break;

	case GE_TFMT_DXT1:
	case GE_TFMT_DXT3:
	case GE_TFMT_DXT5:
		/* No SIMD version currently, should use nearest helper path. */
		success = false;
		break;

	default:
		success = false;
	}

	return success;
}

static bool Jit_GetDataQuad(const SamplerID *id, bool level1, int bitsPerTexel)
{
	bool success = true;

	X64Reg baseReg = rc_alloc(GEN_ARG_TEXPTR);
	X64Reg srcReg = rc_find(GEN_ARG_TEXPTR_PTR);
	X64Reg destReg, byteOffsetReg;

	MOV(64, R(baseReg), MDisp(srcReg, level1 ? 8 : 0));
	rc_unlock(&srcReg, GEN_ARG_TEXPTR_PTR);

	destReg = INVALID_REG;
	if (id->texfmt >= GE_TFMT_CLUT4 && id->texfmt <= GE_TFMT_CLUT32)
		destReg = rc_alloc(VEC_INDEX);
	else if (rc_has(level1 ? VEC_RESULT1 : VEC_RESULT))
		destReg = rc_find(level1 ? VEC_RESULT1 : VEC_RESULT);
	else
		destReg = rc_alloc(level1 ? VEC_RESULT1 : VEC_RESULT);

	byteOffsetReg = rc_find(level1 ? VEC_V1 : VEC_ARG_V);
	if (cpu_info.bAVX2 && id->overReadSafe)
	{
		/* We have to set a mask for which values to load.  Load all 4.
		 * Note this is overwritten with zeroes by the gather instruction. */
		X64Reg maskReg = rc_alloc(VEC_TEMP0);
		PCMPEQD(maskReg, R(maskReg));
		VPGATHERDD(128, destReg, MComplex(baseReg, byteOffsetReg, SCALE_1, 0), maskReg);
		rc_release(&maskReg, VEC_TEMP0);
	}
	else
	{
		X64Reg temp2Reg;

		if (bitsPerTexel != 32)
			PXOR(destReg, R(destReg));

		/* Grab each value separately... try to use the right memory access size. */
		temp2Reg = rc_alloc(GEN_TEMP2);
		if (cpu_info.bSSE4_1)
		{
			int i;

			for (i = 0; i < 4; ++i)
			{
				PEXTRD(R(temp2Reg), byteOffsetReg, i);
				if (bitsPerTexel <= 8)
					PINSRB(destReg, MComplex(baseReg, temp2Reg, SCALE_1, 0), i * 4);
				else if (bitsPerTexel == 16)
					PINSRW(destReg, MComplex(baseReg, temp2Reg, SCALE_1, 0), i * 2);
				else if (bitsPerTexel == 32)
					PINSRD(destReg, MComplex(baseReg, temp2Reg, SCALE_1, 0), i);
			}
		}
		else
		{
			int i;

			for (i = 0; i < 4; ++i)
			{
				MOVD_xmm_ST(R(temp2Reg), byteOffsetReg);
				if (i != 3)
					PSRLDQ_I(byteOffsetReg, 4);
				if (bitsPerTexel <= 8)
				{
					MOVZX(32, 8, temp2Reg, MComplex(baseReg, temp2Reg, SCALE_1, 0));
					PINSRW(destReg, R(temp2Reg), i * 2);
				}
				else if (bitsPerTexel == 16)
					PINSRW(destReg, MComplex(baseReg, temp2Reg, SCALE_1, 0), i * 2);
				else if (bitsPerTexel == 32)
				{
					if (i == 0)
						MOVD_xmm(destReg, MComplex(baseReg, temp2Reg, SCALE_1, 0));
					else
					{
						/* Maybe a temporary would be better, but this path should be rare. */
						PINSRW(destReg, MComplex(baseReg, temp2Reg, SCALE_1, 0), i * 2);
						PINSRW(destReg, MComplex(baseReg, temp2Reg, SCALE_1, 2), i * 2 + 1);
					}
				}
			}
		}
		rc_release(&temp2Reg, GEN_TEMP2);
	}
	rc_unlock(&byteOffsetReg, level1 ? VEC_V1 : VEC_ARG_V);
	rc_force_release(level1 ? VEC_V1 : VEC_ARG_V);
	rc_release(&baseReg, GEN_ARG_TEXPTR);

	if (bitsPerTexel == 4)
	{
		/* Take only lowest bit, multiply by 4 with shifting. */
		X64Reg uReg = rc_find(level1 ? VEC_U1 : VEC_ARG_U);

		/* Next, shift away based on the odd U bits. */
		if (cpu_info.bAVX2)
		{
			/* This is really convenient with AVX.  Just make the bit into a shift amount. */
			PSLLD_I(uReg, 31);
			PSRLD_I(uReg, 29);
			VPSRLVD(128, destReg, destReg, R(uReg));
		}
		else
		{
			X64Reg unshiftedReg;

			/* This creates a mask - FFFFFFFF to shift, zero otherwise. */
			PSLLD_I(uReg, 31);
			PSRAD_I(uReg, 31);

			unshiftedReg = rc_alloc(VEC_TEMP0);
			MOVDQA(unshiftedReg, R(destReg));
			PSRLD_I(destReg, 4);
			/* Mask destReg (shifted) and reverse uReg to unshifted masked. */
			PAND(destReg, R(uReg));
			PANDN(uReg, R(unshiftedReg));
			/* Now combine. */
			POR(destReg, R(uReg));
			rc_release(&unshiftedReg, VEC_TEMP0);
		}
		rc_unlock(&uReg, level1 ? VEC_U1 : VEC_ARG_U);
		rc_force_release(level1 ? VEC_U1 : VEC_ARG_U);
	}

	if (id->texfmt >= GE_TFMT_CLUT4 && id->texfmt <= GE_TFMT_CLUT32)
		rc_unlock(&destReg, VEC_INDEX);
	else
	{
		rc_unlock(&destReg, level1 ? VEC_RESULT1 : VEC_RESULT);
		rc_force_retain(level1 ? VEC_RESULT1 : VEC_RESULT);
	}

	return success;
}

static bool Jit_TransformClutIndexQuad(const SamplerID *id, int bitsPerIndex)
{
	GEPaletteFormat fmt = id->clutfmt;
	X64Reg indexReg, formatReg, idReg;
	bool maskedIndex;

	if (!id->hasClutShift && !id->hasClutMask && !id->hasClutOffset)
	{
		/* This is simple - just mask. */
		X64Reg indexReg = rc_find(VEC_INDEX);

		/* Mask to 8 bits for CLUT8/16/32, 4 bits for CLUT4. */
		PSLLD_I(indexReg, bitsPerIndex >= 8 ? 24 : 28);
		PSRLD_I(indexReg, bitsPerIndex >= 8 ? 24 : 28);
		rc_unlock(&indexReg, VEC_INDEX);

		return true;
	}

	indexReg = rc_find(VEC_INDEX);
	maskedIndex = false;

	/* Okay, first load the actual samplerID clutformat bits we'll use. */
	formatReg = rc_alloc(VEC_TEMP0);
	idReg = get_sampler_id();
	if (cpu_info.bAVX2 && !id->hasClutShift)
		VPBROADCASTD(128, formatReg, MDisp(idReg, offsetof(SamplerID, cached.clutFormat)));
	else
		MOVD_xmm(formatReg, MDisp(idReg, offsetof(SamplerID, cached.clutFormat)));
	unlock_sampler_id(&idReg);

	/* Shift = (clutformat >> 2) & 0x1F */
	if (id->hasClutShift)
	{
		X64Reg shiftReg;

		/* Before shifting, let's mask if needed (we always read 32 bits.)
		 * We have to do this here, because the bits should be zero even if F is used as a mask. */
		if (bitsPerIndex < 32)
		{
			PSLLD_I(indexReg, 32 - bitsPerIndex);
			PSRLD_I(indexReg, 32 - bitsPerIndex);
			maskedIndex = true;
		}

		shiftReg = rc_alloc(VEC_TEMP1);
		/* Shift against walls to get 5 bits after the rightmost 2. */
		PSLLD_3(shiftReg, formatReg, 32 - 7);
		PSRLD_I(shiftReg, 32 - 5);
		/* The other lanes are zero, so we can use PSRLD. */
		PSRLD(indexReg, R(shiftReg));
		rc_release(&shiftReg, VEC_TEMP1);
	}

	/* With shifting done, we need the format in each lane. */
	if (!cpu_info.bAVX2 || id->hasClutShift)
		PSHUFD(formatReg, R(formatReg), _MM_SHUFFLE(0, 0, 0, 0));

	/* Mask = (clutformat >> 8) & 0xFF */
	if (id->hasClutMask)
	{
		X64Reg maskReg = rc_alloc(VEC_TEMP1);

		/* If it was CLUT4, grab only 4 bits of the mask. */
		PSLLD_3(maskReg, formatReg, bitsPerIndex == 4 ? 20 : 16);
		PSRLD_I(maskReg, bitsPerIndex == 4 ? 28 : 24);

		PAND(indexReg, R(maskReg));
		rc_release(&maskReg, VEC_TEMP1);
	}
	else if (!maskedIndex || bitsPerIndex > 8)
	{
		/* Apply the fixed 8 bit mask (or the CLUT4 mask if we didn't shift.) */
		PSLLD_I(indexReg, maskedIndex || bitsPerIndex >= 8 ? 24 : 28);
		PSRLD_I(indexReg, maskedIndex || bitsPerIndex >= 8 ? 24 : 28);
	}

	/* Offset = (clutformat >> 12) & 0x01F0 */
	if (id->hasClutOffset)
	{
		/* Use walls to extract the 5 bits at 16, and then put them shifted left by 4. */
		int offsetBits = fmt == GE_CMODE_32BIT_ABGR8888 ? 4 : 5;

		PSRLD_I(formatReg, 16);
		PSLLD_I(formatReg, 32 - offsetBits);
		PSRLD_I(formatReg, 32 - offsetBits - 4);

		POR(indexReg, R(formatReg));
	}

	rc_release(&formatReg, VEC_TEMP0);
	rc_unlock(&indexReg, VEC_INDEX);
	return true;
}

static bool Jit_ReadClutQuad(const SamplerID *id, bool level1)
{
	X64Reg indexReg = rc_find(VEC_INDEX);
	X64Reg idReg, clutBaseReg, resultReg, maskReg;

	if (!id->useSharedClut)
	{
		X64Reg vecLevelReg = rc_alloc(VEC_TEMP0);

		if (rc_has(GEN_ARG_LEVEL))
		{
			X64Reg levelReg = rc_find(GEN_ARG_LEVEL);

			MOVD_xmm(vecLevelReg, R(levelReg));
			PSHUFD(vecLevelReg, R(vecLevelReg), _MM_SHUFFLE(0, 0, 0, 0));
			rc_unlock(&levelReg, GEN_ARG_LEVEL);
		}
		else
		{
#if PPSSPP_PLATFORM(WINDOWS)
			if (cpu_info.bAVX2)
				VPBROADCASTD(128, vecLevelReg, MDisp(RSP, stackArgPos_ + stackLevelOffset_));
			else
			{
				MOVD_xmm(vecLevelReg, MDisp(RSP, stackArgPos_ + stackLevelOffset_));
				PSHUFD(vecLevelReg, R(vecLevelReg), _MM_SHUFFLE(0, 0, 0, 0));
			}
#else
#endif
		}

		/* Now we multiply by 16 (CLUT4) or take (level & 1) * 256 (CLUT8), and add. */
		if (id->texfmt == GE_TFMT_CLUT4)
			PSLLD_I(vecLevelReg, 4);
		else
		{
			PSLLD_I(vecLevelReg, 31);
			PSRLD_I(vecLevelReg, 23);
		}
		PADDD(indexReg, R(vecLevelReg));
		rc_release(&vecLevelReg, VEC_TEMP0);
	}

	idReg = get_sampler_id();
	clutBaseReg = rc_alloc(GEN_TEMP1);
	MOV(PTRBITS, R(clutBaseReg), MDisp(idReg, offsetof(SamplerID, cached.clut)));
	unlock_sampler_id(&idReg);

	resultReg = INVALID_REG;
	if (rc_has(level1 ? VEC_RESULT1 : VEC_RESULT))
		resultReg = rc_find(level1 ? VEC_RESULT1 : VEC_RESULT);
	else
		resultReg = rc_alloc(level1 ? VEC_RESULT1 : VEC_RESULT);
	maskReg = rc_alloc(VEC_TEMP0);
	if (cpu_info.bAVX2 && id->overReadSafe)
		PCMPEQD(maskReg, R(maskReg));

	switch (id->clutfmt)
	{
	case GE_CMODE_16BIT_BGR5650:
	case GE_CMODE_16BIT_ABGR5551:
	case GE_CMODE_16BIT_ABGR4444:
		if (cpu_info.bAVX2 && id->overReadSafe)
		{
			VPGATHERDD(128, resultReg, MComplex(clutBaseReg, indexReg, SCALE_2, 0), maskReg);
			/* Clear out the top 16 bits. */
			PCMPEQD(maskReg, R(maskReg));
			PSRLD_I(maskReg, 16);
			PAND(resultReg, R(maskReg));
		}
		else
		{
			X64Reg temp2Reg;

			PXOR(resultReg, R(resultReg));

			temp2Reg = rc_alloc(GEN_TEMP2);
			if (cpu_info.bSSE4_1)
			{
				int i;

				for (i = 0; i < 4; ++i)
				{
					PEXTRD(R(temp2Reg), indexReg, i);
					PINSRW(resultReg, MComplex(clutBaseReg, temp2Reg, SCALE_2, 0), i * 2);
				}
			}
			else
			{
				int i;

				for (i = 0; i < 4; ++i)
				{
					MOVD_xmm_ST(R(temp2Reg), indexReg);
					if (i != 3)
						PSRLDQ_I(indexReg, 4);
					PINSRW(resultReg, MComplex(clutBaseReg, temp2Reg, SCALE_2, 0), i * 2);
				}
			}
			rc_release(&temp2Reg, GEN_TEMP2);
		}
		break;

	case GE_CMODE_32BIT_ABGR8888:
		if (cpu_info.bAVX2 && id->overReadSafe)
			VPGATHERDD(128, resultReg, MComplex(clutBaseReg, indexReg, SCALE_4, 0), maskReg);
		else
		{
			X64Reg temp2Reg = rc_alloc(GEN_TEMP2);

			if (cpu_info.bSSE4_1)
			{
				int i;

				for (i = 0; i < 4; ++i)
				{
					PEXTRD(R(temp2Reg), indexReg, i);
					PINSRD(resultReg, MComplex(clutBaseReg, temp2Reg, SCALE_4, 0), i);
				}
			}
			else
			{
				int i;

				for (i = 0; i < 4; ++i)
				{
					MOVD_xmm_ST(R(temp2Reg), indexReg);
					if (i != 3)
						PSRLDQ_I(indexReg, 4);

					if (i == 0)
						MOVD_xmm(resultReg, MComplex(clutBaseReg, temp2Reg, SCALE_4, 0));
					else
					{
						MOVD_xmm(maskReg, MComplex(clutBaseReg, temp2Reg, SCALE_4, 0));
						PSLLDQ_I(maskReg, 4 * i);
						POR(resultReg, R(maskReg));
					}
				}
			}
			rc_release(&temp2Reg, GEN_TEMP2);
		}
		break;
	}
	rc_release(&maskReg, VEC_TEMP0);
	rc_unlock(&resultReg, level1 ? VEC_RESULT1 : VEC_RESULT);
	rc_force_retain(level1 ? VEC_RESULT1 : VEC_RESULT);

	rc_release(&clutBaseReg, GEN_TEMP1);
	rc_release(&indexReg, VEC_INDEX);
	return true;
}

static bool Jit_BlendQuad(const SamplerID *id, bool level1)
{
	if (cpu_info.bSSE4_1 && cpu_info.bSSSE3)
	{
		/* Like the GE, lerp horizontally first, truncating to 8 bits, then vertically (gpu/probe exp52).
		 * Let's start by rearranging from TL TR BL BR like this:
		 * ABCD EFGH IJKL MNOP -> ABCD IJKL EFGH MNOP -> AE BF CG DH IM JN KO LP -> AEIM BFJN CGKO DHLP
		 * This way, all the RGBAs are next to each other, and in order TL TR BL BR. */
		X64Reg quadReg = rc_find(level1 ? VEC_RESULT1 : VEC_RESULT);
		X64Reg tempArrangeReg = rc_alloc(VEC_TEMP0);
		X64Reg fracReg, allFracReg, zeroReg, multLRReg, multTBReg;

		PSHUFD(quadReg, R(quadReg), _MM_SHUFFLE(3, 1, 2, 0));
		PSHUFD(tempArrangeReg, R(quadReg), _MM_SHUFFLE(3, 2, 3, 2));
		PUNPCKLBW(quadReg, R(tempArrangeReg));
		/* Okay, that's left and right interleaved, now for top and bottom. */
		PSHUFD(tempArrangeReg, R(quadReg), _MM_SHUFFLE(3, 2, 3, 2));
		PUNPCKLWD(quadReg, R(tempArrangeReg));
		rc_release(&tempArrangeReg, VEC_TEMP0);

		/* Next up, we want to multiply and add using a repeated LR frac pair.
		 * That's (0x10 - frac_u) in byte 1, frac_u in byte 2, repeating. */
		fracReg = rc_alloc(VEC_TEMP0);
		allFracReg = rc_find(VEC_FRAC);
		zeroReg = soft_zero_vec();
		if (level1)
			PSHUFLW(fracReg, R(allFracReg), _MM_SHUFFLE(2, 2, 2, 2));
		else
			PSHUFLW(fracReg, R(allFracReg), _MM_SHUFFLE(0, 0, 0, 0));
		PSHUFB(fracReg, R(zeroReg));
		rc_unlock(&zeroReg, VEC_ZERO);
		rc_unlock(&allFracReg, VEC_FRAC);

		/* Now, inverse fracReg, then interleave into the actual multiplier.
		 * This gives us the repeated LR pairs we wanted. */
		multLRReg = rc_alloc(VEC_TEMP1);
		MOVDQA(multLRReg, M(const10All8_));
		PSUBB(multLRReg, R(fracReg));
		PUNPCKLBW(multLRReg, R(fracReg));
		rc_release(&fracReg, VEC_TEMP0);

		/* Now we can multiply and add paired lanes in one go, then truncate back to 8 bits. */
		PMADDUBSW(quadReg, R(multLRReg));
		PSRLW_I(quadReg, 4);
		rc_release(&multLRReg, VEC_TEMP1);

		/* With that done, we need to multiply by TB, or rather 0T0B, and sum again.
		 * Since the top and bottom of each channel are next to each other, this gives a clean total. */
		fracReg = rc_alloc(VEC_TEMP0);
		allFracReg = rc_find(VEC_FRAC);
		if (level1)
			PSHUFLW(fracReg, R(allFracReg), _MM_SHUFFLE(3, 3, 3, 3));
		else
		{
			/* We can ignore the high bits, since we'll interleave those away anyway. */
			PSHUFLW(fracReg, R(allFracReg), _MM_SHUFFLE(1, 1, 1, 1));
		}
		rc_unlock(&allFracReg, VEC_FRAC);

		/* Again, we're inversing into an interleaved multiplier.  T is the inversed one.
		 * 0T0B is (0x10 - frac_v), frac_v - 2x16 repeated four times. */
		multTBReg = rc_alloc(VEC_TEMP1);
		MOVDQA(multTBReg, M(const10All16_));
		PSUBW(multTBReg, R(fracReg));
		PUNPCKLWD(multTBReg, R(fracReg));
		rc_release(&fracReg, VEC_TEMP0);

		/* This gives us RGBA as dwords, but they're all shifted left by 4 from the multiplies. */
		PMADDWD(quadReg, R(multTBReg));
		PSRLD_I(quadReg, 4);
		rc_release(&multTBReg, VEC_TEMP1);

		/* Shrink to 16-bit, it's more convenient for later. */
		if (level1)
		{
			PACKSSDW(quadReg, R(quadReg));
			rc_unlock(&quadReg, VEC_RESULT1);
		}
		else
		{
			if (cpu_info.bAVX)
				VPACKSSDW(128, XMM0, quadReg, R(quadReg));
			else
			{
				PACKSSDW(quadReg, R(quadReg));
				MOVDQA(XMM0, R(quadReg));
			}
			rc_unlock(&quadReg, VEC_RESULT);

			rc_force_release(VEC_RESULT);
			rc_change_reg(XMM0, VEC_RESULT);
		}
	}
	else
	{
		X64Reg topReg = rc_alloc(VEC_TEMP0);
		X64Reg bottomReg = rc_alloc(VEC_TEMP1);

		X64Reg quadReg = rc_find(level1 ? VEC_RESULT1 : VEC_RESULT);
		X64Reg zeroReg = soft_zero_vec();
		X64Reg fracReg, allFracReg, fracMulReg, fracTopReg;

		PSHUFD(topReg, R(quadReg), _MM_SHUFFLE(0, 0, 1, 0));
		PSHUFD(bottomReg, R(quadReg), _MM_SHUFFLE(0, 0, 3, 2));
		PUNPCKLBW(topReg, R(zeroReg));
		PUNPCKLBW(bottomReg, R(zeroReg));
		rc_unlock(&zeroReg, VEC_ZERO);
		if (!level1)
		{
			rc_unlock(&quadReg, VEC_RESULT);
			rc_force_release(VEC_RESULT);
		}

		/* Grab frac_u and spread to lower (L) lanes. */
		fracReg = rc_alloc(VEC_TEMP2);
		allFracReg = rc_find(VEC_FRAC);
		fracMulReg = rc_alloc(VEC_TEMP3);
		if (level1)
			PSHUFLW(fracReg, R(allFracReg), _MM_SHUFFLE(2, 2, 2, 2));
		else
			PSHUFLW(fracReg, R(allFracReg), _MM_SHUFFLE(0, 0, 0, 0));
		rc_unlock(&allFracReg, VEC_FRAC);
		/* Now subtract 0x10 - frac_u in the L lanes only: 00000000 LLLLLLLL. */
		MOVDQA(fracMulReg, M(const10Low_));
		PSUBW(fracMulReg, R(fracReg));
		/* Then we just put the original frac_u in the upper bits. */
		PUNPCKLQDQ(fracMulReg, R(fracReg));
		rc_release(&fracReg, VEC_TEMP2);

		/* Okay, we have 8-bits in the top and bottom rows for the color.
		 * Multiply by frac, sum left and right, and truncate back to 8 bits like the GE (gpu/probe exp52). */
		PMULLW(topReg, R(fracMulReg));
		PMULLW(bottomReg, R(fracMulReg));
		PSHUFD(fracMulReg, R(topReg), _MM_SHUFFLE(3, 2, 3, 2));
		PADDW(topReg, R(fracMulReg));
		PSRLW_I(topReg, 4);
		PSHUFD(fracMulReg, R(bottomReg), _MM_SHUFFLE(3, 2, 3, 2));
		PADDW(bottomReg, R(fracMulReg));
		PSRLW_I(bottomReg, 4);
		rc_release(&fracMulReg, VEC_TEMP3);

		/* Time for frac_v.  This time, we want it in all 8 lanes. */
		fracReg = rc_alloc(VEC_TEMP2);
		allFracReg = rc_find(VEC_FRAC);
		fracTopReg = rc_alloc(VEC_TEMP3);
		if (level1)
			PSHUFLW(fracReg, R(allFracReg), _MM_SHUFFLE(3, 3, 3, 3));
		else
			PSHUFLW(fracReg, R(allFracReg), _MM_SHUFFLE(1, 1, 1, 1));
		PSHUFD(fracReg, R(fracReg), _MM_SHUFFLE(0, 0, 0, 0));
		rc_unlock(&allFracReg, VEC_FRAC);

		/* Now, inverse fracReg into fracTopReg for the top row. */
		MOVDQA(fracTopReg, M(const10All16_));
		PSUBW(fracTopReg, R(fracReg));

		/* 8 bits plus 4 frac, that gives us 12. */
		PMULLW(bottomReg, R(fracReg));
		PMULLW(topReg, R(fracTopReg));
		rc_release(&fracReg, VEC_TEMP2);
		rc_release(&fracTopReg, VEC_TEMP3);

		/* Finally, time to sum them up and divide by 16 to get back to 8 bits. */
		PADDW(bottomReg, R(topReg));
		PSRLW_I(bottomReg, 4);
		rc_release(&topReg, VEC_TEMP0);

		if (level1)
		{
			MOVDQA(quadReg, R(bottomReg));
			rc_release(&bottomReg, VEC_TEMP1);
			rc_unlock(&quadReg, VEC_RESULT1);
		}
		else
		{
			bool changeSuccess = rc_change_reg(XMM0, VEC_RESULT);

			if (!changeSuccess)
			{
				rc_release(&bottomReg, VEC_TEMP1);

				/* Okay, now it can be changed. */
				rc_change_reg(XMM0, VEC_RESULT);
			}
			else
			{
				MOVDQA(XMM0, R(bottomReg));
				rc_release(&bottomReg, VEC_TEMP1);
			}
		}
	}

	return true;
}

static bool Jit_ApplyTextureFunc(const SamplerID *id)
{
	X64Reg resultReg = rc_find(VEC_RESULT);
	X64Reg primColorReg = rc_find(VEC_ARG_COLOR);
	X64Reg tempReg = rc_alloc(VEC_TEMP0);

	/* Note: color is in DWORDs, but result is in WORDs. */
	switch (id->texFunc)
	{
	case GE_TEXFUNC_MODULATE:
		PACKSSDW(primColorReg, R(primColorReg));
		if (cpu_info.bAVX)
		{
			VPADDW(128, tempReg, primColorReg, M(constOnes16_));

			/* Okay, time to multiply.  This produces 16 bits, neatly. */
			VPMULLW(128, resultReg, tempReg, R(resultReg));
		}
		else
		{
			MOVDQA(tempReg, M(constOnes16_));
			PADDW(tempReg, R(primColorReg));

			PMULLW(resultReg, R(tempReg));
		}

		if (id->useColorDoubling)
			PSRLW_I(resultReg, 7);
		else
			PSRLW_I(resultReg, 8);

		if (!id->useTextureAlpha)
			use_alpha_from(resultReg, primColorReg);
		else if (id->useColorDoubling)
		{
			/* We still need to finish dividing alpha, it's currently doubled (from the 7 above.) */
			PSRLW_3(primColorReg, resultReg, 1);
			use_alpha_from(resultReg, primColorReg);
		}
		break;

	case GE_TEXFUNC_DECAL:
		PACKSSDW(primColorReg, R(primColorReg));
		if (id->useTextureAlpha)
		{
			X64Reg invAlphaReg;

			/* Get alpha into the tempReg. */
			PSHUFLW(tempReg, R(resultReg), _MM_SHUFFLE(3, 3, 3, 3));
			PADDW(resultReg, M(constOnes16_));
			PMULLW(resultReg, R(tempReg));

			invAlphaReg = rc_alloc(VEC_TEMP1);
			/* Materialize some 255s, and subtract out alpha. */
			PCMPEQD(invAlphaReg, R(invAlphaReg));
			PSRLW_I(invAlphaReg, 8);
			PSUBW(invAlphaReg, R(tempReg));

			MOVDQA(tempReg, R(primColorReg));
			PADDW(tempReg, M(constOnes16_));
			PMULLW(tempReg, R(invAlphaReg));
			rc_release(&invAlphaReg, VEC_TEMP1);

			/* Now sum, and divide. */
			PADDW(resultReg, R(tempReg));
			if (id->useColorDoubling)
				PSRLW_I(resultReg, 7);
			else
				PSRLW_I(resultReg, 8);
		}
		else if (id->useColorDoubling)
			PSLLW_I(resultReg, 1);
		use_alpha_from(resultReg, primColorReg);
		break;

	case GE_TEXFUNC_BLEND:
	{
		X64Reg idReg, texEnvReg, roundValueReg;

		PACKSSDW(primColorReg, R(primColorReg));

		/* First off, let's grab the color value. */
		idReg = get_sampler_id();
		texEnvReg = rc_alloc(VEC_TEMP1);
		if (cpu_info.bSSE4_1)
			PMOVZXBW(texEnvReg, MDisp(idReg, offsetof(SamplerID, cached.texBlendColor)));
		else
		{
			X64Reg zeroReg;

			MOVD_xmm(texEnvReg, MDisp(idReg, offsetof(SamplerID, cached.texBlendColor)));
			zeroReg = soft_zero_vec();
			PUNPCKLBW(texEnvReg, R(zeroReg));
			rc_unlock(&zeroReg, VEC_ZERO);
		}
		unlock_sampler_id(&idReg);

		/* Now merge in the prim color so we have them interleaved, texenv low. */
		PUNPCKLWD(texEnvReg, R(primColorReg));

		/* Okay, now materialize 255 for inversing resultReg and rounding. */
		PCMPEQD(tempReg, R(tempReg));
		PSRLW_I(tempReg, 8);

		/* If alpha is used, we want the roundup and factor to be zero. */
		if (id->useTextureAlpha)
			PSRLDQ_I(tempReg, 10);

		/* We're going to lose tempReg, so save the 255s. */
		roundValueReg = rc_alloc(VEC_TEMP2);
		MOVDQA(roundValueReg, R(tempReg));

		/* Okay, now inverse, then merge with resultReg low to match texenv low. */
		PSUBUSW(tempReg, R(resultReg));
		PUNPCKLWD(resultReg, R(tempReg));

		if (id->useTextureAlpha)
		{
			/* Before we multiply, let's include alpha in that multiply. */
			PADDW(primColorReg, M(constOnes16_));
			/* Mask off everything but alpha, and move to the second highest short. */
			PSRLDQ_I(primColorReg, 6);
			PSLLDQ_I(primColorReg, 12);
			/* Now simply merge in with texenv. */
			POR(texEnvReg, R(primColorReg));
		}

		/* Alright, now to multiply and add all in one go.  Note this gives us DWORDs. */
		PMADDWD(resultReg, R(texEnvReg));
		rc_release(&texEnvReg, VEC_TEMP1);

		/* Now convert back to 16 bit and add the 255s for rounding. */
		if (cpu_info.bSSE4_1)
			PACKUSDW(resultReg, R(resultReg));
		else
		{
			PSLLD_I(resultReg, 16);
			PSRAD_I(resultReg, 16);
			PACKSSDW(resultReg, R(resultReg));
		}
		PADDW(resultReg, R(roundValueReg));
		rc_release(&roundValueReg, VEC_TEMP2);

		/* Okay, divide by 256 or 128 depending on doubling (we want to preserve the precision.) */
		if (id->useColorDoubling && id->useTextureAlpha)
		{
			/* If doubling, we want to still divide alpha by 256. */
			PSRLW_I(resultReg, 7);
			PSRLW_3(primColorReg, resultReg, 1);
			use_alpha_from(resultReg, primColorReg);
		}
		else if (id->useColorDoubling)
			PSRLW_I(resultReg, 7);
		else
			PSRLW_I(resultReg, 8);

		if (!id->useTextureAlpha)
			use_alpha_from(resultReg, primColorReg);
		break;
	}

	case GE_TEXFUNC_REPLACE:
		if (id->useColorDoubling && id->useTextureAlpha)
		{
			/* We can abuse primColorReg as a temp. */
			MOVDQA(primColorReg, R(resultReg));
			/* Shift to zero out alpha in resultReg. */
			PSLLDQ_I(resultReg, 10);
			PSRLDQ_I(resultReg, 10);
			/* Now simply add them together, restoring alpha and doubling the colors. */
			PADDW(resultReg, R(primColorReg));
		}
		else if (!id->useTextureAlpha)
		{
			if (id->useColorDoubling)
			{
				/* Let's just double using shifting.  Ignore alpha. */
				PSLLW_I(resultReg, 1);
			}
			/* Now we want prim_color in W, so convert, then shift-mask away the color. */
			PACKSSDW(primColorReg, R(primColorReg));
			use_alpha_from(resultReg, primColorReg);
		}
		break;

	case GE_TEXFUNC_ADD:
	case GE_TEXFUNC_UNKNOWN1:
	case GE_TEXFUNC_UNKNOWN2:
	case GE_TEXFUNC_UNKNOWN3:
		PACKSSDW(primColorReg, R(primColorReg));
		if (id->useTextureAlpha)
		{
			MOVDQA(tempReg, M(constOnes16_));
			/* Add and multiply the alpha (and others, but we'll mask them.) */
			PADDW(tempReg, R(primColorReg));
			PMULLW(tempReg, R(resultReg));

			/* Now that we've extracted alpha, sum and double as needed. */
			PADDW(resultReg, R(primColorReg));
			if (id->useColorDoubling)
				PSLLW_I(resultReg, 1);

			/* Divide by 256 to normalize alpha. */
			PSRLW_I(tempReg, 8);
			use_alpha_from(resultReg, tempReg);
		}
		else
		{
			PADDW(resultReg, R(primColorReg));
			if (id->useColorDoubling)
				PSLLW_I(resultReg, 1);
			use_alpha_from(resultReg, primColorReg);
		}
		break;
	}

	rc_release(&tempReg, VEC_TEMP0);
	rc_unlock(&resultReg, VEC_RESULT);
	rc_unlock(&primColorReg, VEC_ARG_COLOR);
	rc_force_release(VEC_ARG_COLOR);
	return true;
}

static bool Jit_ReadTextureFormat(const SamplerID *id)
{
	GETextureFormat fmt = id->texfmt;
	bool success = true;

	switch (fmt)
	{
	case GE_TFMT_5650:
		success = Jit_GetTexData(id, 16);
		if (success)
			success = Jit_Decode5650(id);
		break;

	case GE_TFMT_5551:
		success = Jit_GetTexData(id, 16);
		if (success)
			success = Jit_Decode5551(id);
		break;

	case GE_TFMT_4444:
		success = Jit_GetTexData(id, 16);
		if (success)
			success = Jit_Decode4444(id);
		break;

	case GE_TFMT_8888:
		success = Jit_GetTexData(id, 32);
		break;

	case GE_TFMT_CLUT32:
		success = Jit_GetTexData(id, 32);
		if (success)
			success = Jit_TransformClutIndex(id, 32);
		if (success)
			success = Jit_ReadClutColor(id);
		break;

	case GE_TFMT_CLUT16:
		success = Jit_GetTexData(id, 16);
		if (success)
			success = Jit_TransformClutIndex(id, 16);
		if (success)
			success = Jit_ReadClutColor(id);
		break;

	case GE_TFMT_CLUT8:
		success = Jit_GetTexData(id, 8);
		if (success)
			success = Jit_TransformClutIndex(id, 8);
		if (success)
			success = Jit_ReadClutColor(id);
		break;

	case GE_TFMT_CLUT4:
		success = Jit_GetTexData(id, 4);
		if (success)
			success = Jit_TransformClutIndex(id, 4);
		if (success)
			success = Jit_ReadClutColor(id);
		break;

	case GE_TFMT_DXT1:
		success = Jit_GetDXT1Color(id, 8, 255);
		break;

	case GE_TFMT_DXT3:
		success = Jit_GetDXT1Color(id, 16, 0);
		if (success)
			success = Jit_ApplyDXTAlpha(id);
		break;

	case GE_TFMT_DXT5:
		success = Jit_GetDXT1Color(id, 16, 0);
		if (success)
			success = Jit_ApplyDXTAlpha(id);
		break;

	default:
		success = false;
	}

	return success;
}

/* Note: afterward, srcReg points at the block, and uReg/vReg have offset into block. */
static bool Jit_GetDXT1Color(const SamplerID *id, int blockSize, int alpha)
{
	/* Like Jit_GetTexData, this gets the color into resultReg.
	 * Note: color low bits are red, high bits are blue. */

	X64Reg colorIndexReg = INVALID_REG;
	X64Reg color1Reg, color2Reg, resultReg, srcReg;
	FixupBranch handleSimple565, handleMix23, finishZero, finishMix50, finish565, skipSwap23;

	if (!id->linear)
	{
		/* First, we need to get the block's offset, which is:
		 * blockPos = src + (v/4 * bufw/4 + u/4) * blockSize
		 * We distribute the blockSize constant for convenience:
		 * blockPos = src + (blockSize*v/4 * bufw/4 + blockSize*u/4) */

		/* Copy u (we'll need it later), and round down to the nearest 4 after scaling. */
		X64Reg uReg = rc_find(GEN_ARG_U);
		X64Reg srcBaseReg = rc_alloc(GEN_TEMP0);
		X64Reg srcReg, vReg, srcOffsetReg, bufwReg;

		LEA(32, srcBaseReg, MScaled(uReg, blockSize / 4, 0));
		AND(32, R(srcBaseReg), Imm32(blockSize == 8 ? ~7 : ~15));
		/* Add in srcReg already, since we'll be multiplying soon. */
		srcReg = rc_find(GEN_ARG_TEXPTR);
		ADD(64, R(srcBaseReg), R(srcReg));

		vReg = rc_find(GEN_ARG_V);
		srcOffsetReg = rc_alloc(GEN_TEMP1);
		LEA(32, srcOffsetReg, MScaled(vReg, blockSize / 4, 0));
		AND(32, R(srcOffsetReg), Imm32(blockSize == 8 ? ~7 : ~15));
		/* Modify bufw in place and then multiply. */
		bufwReg = rc_find(GEN_ARG_BUFW);
		SHR(32, R(bufwReg), Imm8(2));
		IMUL_R(32, srcOffsetReg, R(bufwReg));
		rc_unlock(&bufwReg, GEN_ARG_BUFW);
		/* We no longer need bufwReg. */
		rc_force_release(GEN_ARG_BUFW);

		/* And now let's chop off the offset for u and v. */
		AND(32, R(uReg), Imm32(3));
		AND(32, R(vReg), Imm32(3));

		/* Okay, at this point srcBaseReg + srcOffsetReg = blockPos.  To free up regs, put back in srcReg. */
		LEA(64, srcReg, MRegSum(srcBaseReg, srcOffsetReg));
		rc_release(&srcBaseReg, GEN_TEMP0);
		rc_release(&srcOffsetReg, GEN_TEMP1);

		/* Make sure we don't grab this as colorIndexReg. */
		if (uReg != ECX && !cpu_info.bBMI2)
			rc_change_reg(RCX, GEN_SHIFTVAL);

		/* The colorIndex is simply the 2 bits at blockPos + (v & 3), shifted right by (u & 3) twice. */
		colorIndexReg = rc_alloc(GEN_TEMP0);
		MOVZX(32, 8, colorIndexReg, MRegSum(srcReg, vReg));
		rc_unlock(&srcReg, GEN_ARG_TEXPTR);
		rc_unlock(&vReg, GEN_ARG_V);
		/* Only DXT3/5 need this reg later. */
		if (id->texfmt == GE_TFMT_DXT1)
			rc_force_release(GEN_ARG_V);

		if (uReg == ECX)
		{
			SHR(32, R(colorIndexReg), R(CL));
			SHR(32, R(colorIndexReg), R(CL));
		}
		else if (cpu_info.bBMI2)
		{
			SHRX(32, colorIndexReg, R(colorIndexReg), uReg);
			SHRX(32, colorIndexReg, R(colorIndexReg), uReg);
		}
		else
		{
			rc_change_reg(RCX, GEN_SHIFTVAL);
			LEA(32, ECX, MScaled(uReg, SCALE_2, 0));
			SHR(32, R(colorIndexReg), R(CL));
		}
		rc_unlock(&uReg, GEN_ARG_U);
		/* If DXT1, there's no alpha and we can toss this reg. */
		if (id->texfmt == GE_TFMT_DXT1)
			rc_force_release(GEN_ARG_U);
	}
	else
	{
		X64Reg uReg, srcReg;

		/* For linear, we already precalculated the block pos into srcReg.
		 * uReg is the shift for the color index fomr the 32 bits of color index data. */
		rc_force_release(GEN_ARG_BUFW);
		/* If we don't have alpha, we don't need vReg. */
		if (id->texfmt == GE_TFMT_DXT1)
			rc_force_release(GEN_ARG_V);

		/* Make sure we don't grab this as colorIndexReg. */
		uReg = rc_find(GEN_ARG_U);
		if (uReg != ECX && !cpu_info.bBMI2)
			rc_change_reg(RCX, GEN_SHIFTVAL);

		/* Shift and mask out the 2 bits we need into colorIndexReg. */
		colorIndexReg = rc_alloc(GEN_TEMP0);
		srcReg = rc_find(GEN_ARG_TEXPTR);
		if (cpu_info.bBMI2)
			SHRX(32, colorIndexReg, MatR(srcReg), uReg);
		else
		{
			MOV(32, R(colorIndexReg), MatR(srcReg));
			if (uReg != RCX)
			{
				rc_change_reg(RCX, GEN_SHIFTVAL);
				MOV(32, R(RCX), R(uReg));
			}
			SHR(32, R(colorIndexReg), R(CL));
		}
		rc_unlock(&srcReg, GEN_ARG_TEXPTR);
		/* We're done with U now. */
		rc_unlock(&uReg, GEN_ARG_U);
		rc_force_release(GEN_ARG_U);
	}

	/* Mask out the value. */
	AND(32, R(colorIndexReg), Imm32(3));

	color1Reg = rc_alloc(GEN_TEMP1);
	color2Reg = rc_alloc(GEN_TEMP2);
	resultReg = rc_find(GEN_RESULT);

	/* For colorIndex 0 or 1, we'll simply take the 565 color and convert. */
	CMP(32, R(colorIndexReg), Imm32(1));
	handleSimple565 = J_CC(CC_BE, false);

	/* Otherwise, it depends if color1 or color2 is higher, so fetch them. */
	srcReg = rc_find(GEN_ARG_TEXPTR);
	MOVZX(32, 16, color1Reg, MDisp(srcReg, 4));
	MOVZX(32, 16, color2Reg, MDisp(srcReg, 6));
	rc_unlock(&srcReg, GEN_ARG_TEXPTR);

	CMP(32, R(color1Reg), R(color2Reg));
	handleMix23 = J_CC(CC_A, true);

	/* If we're still here, then colorIndex is either 3 for 0 (easy) or 2 for 50% mix. */
	XOR(32, R(resultReg), R(resultReg));
	CMP(32, R(colorIndexReg), Imm32(3));
	finishZero = J_CC(CC_E, true);

	/* At this point, resultReg, colorIndexReg, and maybe R12/R13 can be used as temps.
	 * We'll add, then shift from 565 a bit less to "divide" by 2 for a 50/50 mix. */

	if (cpu_info.bBMI2_fast)
	{
		/* Expand everything out to 0BGR at 8888, but halved. */
		MOV(32, R(colorIndexReg), Imm32(0x007C7E7C));
		PDEP(32, color1Reg, color1Reg, R(colorIndexReg));
		PDEP(32, color2Reg, color2Reg, R(colorIndexReg));

		/* Now let's sum them together (this undoes our halving.) */
		LEA(32, resultReg, MRegSum(color1Reg, color2Reg));

		/* Time to swap into order.  Luckily we can ignore alpha. */
		BSWAP(32, resultReg);
		SHR(32, R(resultReg), Imm8(8));
	}
	else
	{
		/* We'll need more regs.  Grab two more. */
		PUSH(R12);
		PUSH(R13);

		/* Start with summing R, then shift into position. */
		MOV(32, R(resultReg), R(color1Reg));
		AND(32, R(resultReg), Imm32(0x0000F800));
		MOV(32, R(colorIndexReg), R(color2Reg));
		AND(32, R(colorIndexReg), Imm32(0x0000F800));
		LEA(32, R12, MRegSum(resultReg, colorIndexReg));
		/* The position is 9, instead of 8, due to doubling. */
		SHR(32, R(R12), Imm8(9));

		/* For G, summing leaves it 4 right (doubling made it not need more.) */
		MOV(32, R(resultReg), R(color1Reg));
		AND(32, R(resultReg), Imm32(0x000007E0));
		MOV(32, R(colorIndexReg), R(color2Reg));
		AND(32, R(colorIndexReg), Imm32(0x000007E0));
		LEA(32, resultReg, MRegSum(resultReg, colorIndexReg));
		SHL(32, R(resultReg), Imm8(5 - 1));
		/* Now add G and R together. */
		OR(32, R(resultReg), R(R12));

		/* At B, we're free to modify the regs in place, finally. */
		AND(32, R(color1Reg), Imm32(0x0000001F));
		AND(32, R(color2Reg), Imm32(0x0000001F));
		LEA(32, colorIndexReg, MRegSum(color1Reg, color2Reg));
		/* We shift left 2 into position (not 3 due to doubling), then 16 more into the B slot. */
		SHL(32, R(colorIndexReg), Imm8(16 + 2));
		/* And combine into the result. */
		OR(32, R(resultReg), R(colorIndexReg));

		POP(R13);
		POP(R12);
	}

	finishMix50 = J(true);

	/* Simply load the 565 color, and convert to 0888. */
	SetJumpTarget(handleSimple565);
	srcReg = rc_find(GEN_ARG_TEXPTR);
	MOVZX(32, 16, colorIndexReg, MComplex(srcReg, colorIndexReg, SCALE_2, 4));
	rc_unlock(&srcReg, GEN_ARG_TEXPTR);
	/* DXT1 is done with this reg. */
	if (id->texfmt == GE_TFMT_DXT1)
		rc_force_release(GEN_ARG_TEXPTR);

	if (cpu_info.bBMI2_fast)
	{
		/* We're only grabbing the high bits, no swizzle here. */
		MOV(32, R(resultReg), Imm32(0x00F8FCF8));
		PDEP(32, resultReg, colorIndexReg, R(resultReg));
		BSWAP(32, resultReg);
		SHR(32, R(resultReg), Imm8(8));
	}
	else
	{
		/* Start with R, shifting it into place. */
		MOV(32, R(resultReg), R(colorIndexReg));
		AND(32, R(resultReg), Imm32(0x0000F800));
		SHR(32, R(resultReg), Imm8(8));

		/* Then take G and shift it too. */
		MOV(32, R(color2Reg), R(colorIndexReg));
		AND(32, R(color2Reg), Imm32(0x000007E0));
		SHL(32, R(color2Reg), Imm8(5));
		/* And now combine with R, shifting that in the process. */
		OR(32, R(resultReg), R(color2Reg));

		/* Modify B in place and OR in. */
		AND(32, R(colorIndexReg), Imm32(0x0000001F));
		SHL(32, R(colorIndexReg), Imm8(16 + 3));
		OR(32, R(resultReg), R(colorIndexReg));
	}
	finish565 = J(true);

	/* Here we'll mix color1 and color2 by 2/3 (which gets the 2 depends on colorIndexReg.) */
	SetJumpTarget(handleMix23);

	/* If colorIndexReg is 2, it's color1Reg * 2 + color2Reg, but if colorIndexReg is 3, it's reversed.
	 * Let's swap the regs in that case. */
	CMP(32, R(colorIndexReg), Imm32(2));
	skipSwap23 = J_CC(CC_E, false);
	XCHG(32, R(color2Reg), R(color1Reg));
	SetJumpTarget(skipSwap23);

	if (cpu_info.bBMI2_fast)
	{
		/* Gather B, G, and R and space them apart by 14 or 15 bits. */
		MOV(64, R(colorIndexReg), Imm64(0x00001F0003F0001FULL));
		PDEP(64, color1Reg, color1Reg, R(colorIndexReg));
		PDEP(64, color2Reg, color2Reg, R(colorIndexReg));
		LEA(64, resultReg, MComplex(color2Reg, color1Reg, SCALE_2, 0));

		/* Now multiply all of them by a special constant to divide by 3.
		 * This constant is (1 << 13) / 3, which is importantly less than 14 or 15. */
		IMUL_I(64, resultReg, R(resultReg), 0x00000AAB);

		/* Now extract the BGR values to 8 bits each.
		 * We subtract 3 from 13 to get 8 from 5 bits, then 2 from 20 + 13, and 3 from 40 + 13. */
		MOV(64, R(colorIndexReg), Imm64((0xFFULL << 10) | (0xFFULL << 31) | (0xFFULL << 50)));
		PEXT(64, resultReg, resultReg, R(colorIndexReg));

		/* Finally swap B and R. */
		BSWAP(32, resultReg);
		SHR(32, R(resultReg), Imm8(8));
	}
	else
	{
		/* We'll need more regs.  Grab two more to keep the stack aligned. */
		PUSH(R12);
		PUSH(R13);

		/* Start off with R, adding together first... */
		MOV(32, R(resultReg), R(color1Reg));
		AND(32, R(resultReg), Imm32(0x0000F800));
		MOV(32, R(colorIndexReg), R(color2Reg));
		AND(32, R(colorIndexReg), Imm32(0x0000F800));
		LEA(32, resultReg, MComplex(colorIndexReg, resultReg, SCALE_2, 0));
		/* We'll overflow if we divide here, so shift into place already. */
		SHR(32, R(resultReg), Imm8(8));
		/* Now we divide that by 3, by actually multiplying by AAAB and shifting off. */
		IMUL_I(32, R12, R(resultReg), 0x0000AAAB);
		/* Now we SHR off the extra bits we added on. */
		SHR(32, R(R12), Imm8(17));

		/* Now add up G.  We leave this in place and shift right more. */
		MOV(32, R(resultReg), R(color1Reg));
		AND(32, R(resultReg), Imm32(0x000007E0));
		MOV(32, R(colorIndexReg), R(color2Reg));
		AND(32, R(colorIndexReg), Imm32(0x000007E0));
		LEA(32, resultReg, MComplex(colorIndexReg, resultReg, SCALE_2, 0));
		/* Again, multiply and now we use AAAB, this time masking. */
		IMUL_I(32, resultReg, R(resultReg), 0x0000AAAB);
		SHR(32, R(resultReg), Imm8(17 - 5));
		AND(32, R(resultReg), Imm32(0x0000FF00));
		/* Let's combine R in already. */
		OR(32, R(resultReg), R(R12));

		/* Now for B, it starts in the lowest place so we'll need to mask. */
		AND(32, R(color1Reg), Imm32(0x0000001F));
		AND(32, R(color2Reg), Imm32(0x0000001F));
		LEA(32, colorIndexReg, MComplex(color2Reg, color1Reg, SCALE_2, 0));
		/* Instead of shifting left, though, we multiply by a bit more. */
		IMUL_I(32, colorIndexReg, R(colorIndexReg), 0x0002AAAB);
		AND(32, R(colorIndexReg), Imm32(0x00FF0000));
		OR(32, R(resultReg), R(colorIndexReg));

		POP(R13);
		POP(R12);
	}

	rc_release(&colorIndexReg, GEN_TEMP0);
	rc_release(&color1Reg, GEN_TEMP1);
	rc_release(&color2Reg, GEN_TEMP2);
	rc_unlock(&resultReg, GEN_RESULT);

	SetJumpTarget(finishMix50);
	SetJumpTarget(finish565);
	/* In all these cases, it's time to add in alpha.  Zero doesn't get it. */
	if (alpha != 0)
	{
		X64Reg resultReg = rc_find(GEN_RESULT);

		OR(32, R(resultReg), Imm32((u32)alpha << 24));
		rc_unlock(&resultReg, GEN_RESULT);
	}

	SetJumpTarget(finishZero);

	return true;
}

static bool Jit_ApplyDXTAlpha(const SamplerID *id)
{
	GETextureFormat fmt = id->texfmt;

	/* At this point, srcReg points at the block, and u/v are offsets inside it. */

	bool success = false;

	if (fmt == GE_TFMT_DXT3)
	{
		X64Reg srcReg = rc_find(GEN_ARG_TEXPTR);
		X64Reg vReg = rc_find(GEN_ARG_V);

		if (id->linear)
		{
			X64Reg resultReg;

			/* We precalculated the shift for the 64 bits of alpha data in vReg. */
			if (!cpu_info.bBMI2)
				rc_change_reg(RCX, GEN_SHIFTVAL);

			if (cpu_info.bBMI2)
				SHRX(64, srcReg, MDisp(srcReg, 8), vReg);
			else
			{
				MOV(64, R(srcReg), MDisp(srcReg, 8));
				MOV(32, R(RCX), R(vReg));
				SHR(64, R(srcReg), R(CL));
			}
			/* This will mask the 4 bits we want using a wall also. */
			SHL(32, R(srcReg), Imm8(28));
			resultReg = rc_find(GEN_RESULT);
			OR(32, R(resultReg), R(srcReg));
			rc_unlock(&resultReg, GEN_RESULT);

			success = true;
		}
		else
		{
			X64Reg uReg = rc_find(GEN_ARG_U);
			X64Reg temp1Reg, resultReg;

			if (uReg != RCX && !cpu_info.bBMI2)
				rc_change_reg(RCX, GEN_SHIFTVAL);

			temp1Reg = rc_alloc(GEN_TEMP1);
			MOVZX(32, 16, temp1Reg, MComplex(srcReg, vReg, SCALE_2, 8));
			if (cpu_info.bBMI2)
			{
				LEA(32, uReg, MScaled(uReg, SCALE_4, 0));
				SHRX(32, temp1Reg, R(temp1Reg), uReg);
			}
			else
			{
				/* Still depending on it being GEN_SHIFTVAL or GEN_ARG_U above. */
				LEA(32, RCX, MScaled(uReg, SCALE_4, 0));
				SHR(32, R(temp1Reg), R(CL));
			}
			SHL(32, R(temp1Reg), Imm8(28));
			resultReg = rc_find(GEN_RESULT);
			OR(32, R(resultReg), R(temp1Reg));
			rc_unlock(&resultReg, GEN_RESULT);
			rc_release(&temp1Reg, GEN_TEMP1);

			success = true;

			rc_unlock(&uReg, GEN_ARG_U);
			rc_force_release(GEN_ARG_U);
		}

		rc_unlock(&srcReg, GEN_ARG_TEXPTR);
		rc_force_release(GEN_ARG_TEXPTR);
		rc_unlock(&vReg, GEN_ARG_V);
		rc_force_release(GEN_ARG_V);
	}
	else if (fmt == GE_TFMT_DXT5)
	{
		X64Reg vReg = rc_find(GEN_ARG_V);
		X64Reg srcReg = rc_find(GEN_ARG_TEXPTR);
		X64Reg alphaIndexReg = INVALID_REG;
		X64Reg alpha1Reg, alpha2Reg, temp3Reg, resultReg;
		FixupBranch handleSimple, handleLerp8, finishZero, finishFull, finishLerp6, finishLerp8;

		if (id->linear)
		{
			/* We precalculated the shift for the 64 bits of alpha data in vReg. */
			if (cpu_info.bBMI2)
			{
				alphaIndexReg = rc_alloc(GEN_TEMP0);
				SHRX(64, alphaIndexReg, MDisp(srcReg, 8), vReg);
			}
			else
			{
				rc_change_reg(RCX, GEN_SHIFTVAL);
				alphaIndexReg = rc_alloc(GEN_TEMP0);

				MOV(64, R(alphaIndexReg), MDisp(srcReg, 8));
				MOV(32, R(RCX), R(vReg));
				SHR(64, R(alphaIndexReg), R(CL));
			}
			rc_unlock(&vReg, GEN_ARG_V);
			rc_force_release(GEN_ARG_V);
		}
		else
		{
			X64Reg uReg = rc_find(GEN_ARG_U);

			if (uReg != RCX && !cpu_info.bBMI2)
				rc_change_reg(RCX, GEN_SHIFTVAL);
			alphaIndexReg = rc_alloc(GEN_TEMP0);

			/* Let's figure out the alphaIndex bit offset so we can read the right byte.
			 * bitOffset = (u + v * 4) * 3; */
			LEA(32, uReg, MComplex(uReg, vReg, SCALE_4, 0));
			LEA(32, uReg, MComplex(uReg, uReg, SCALE_2, 0));
			rc_unlock(&vReg, GEN_ARG_V);
			rc_force_release(GEN_ARG_V);

			if (cpu_info.bBMI2)
				SHRX(64, alphaIndexReg, MDisp(srcReg, 8), uReg);
			else
			{
				/* And now the byte offset and bit from there, from those. */
				MOV(32, R(alphaIndexReg), R(uReg));
				SHR(32, R(alphaIndexReg), Imm8(3));
				AND(32, R(uReg), Imm32(7));

				/* Load 16 bits and mask, in case it straddles bytes. */
				MOVZX(32, 16, alphaIndexReg, MComplex(srcReg, alphaIndexReg, SCALE_1, 8));
				/* If not, it's in what was bufwReg. */
				if (uReg != RCX)
					MOV(32, R(RCX), R(uReg));
				SHR(32, R(alphaIndexReg), R(CL));
			}
			rc_unlock(&uReg, GEN_ARG_U);
			rc_force_release(GEN_ARG_U);
		}

		alpha1Reg = rc_alloc(GEN_TEMP1);
		alpha2Reg = rc_alloc(GEN_TEMP2);

		AND(32, R(alphaIndexReg), Imm32(7));

		temp3Reg = rc_alloc(GEN_TEMP3);

		/* Okay, now check for 0 or 1 alphaIndex in alphaIndexReg, those are simple. */
		CMP(32, R(alphaIndexReg), Imm32(1));
		handleSimple = J_CC(CC_BE, true);

		/* Now load a1 and a2, since the rest depend on those values.  Frees up srcReg. */
		MOVZX(32, 8, alpha1Reg, MDisp(srcReg, 14));
		MOVZX(32, 8, alpha2Reg, MDisp(srcReg, 15));

		CMP(32, R(alpha1Reg), R(alpha2Reg));
		handleLerp8 = J_CC(CC_A, false);

		/* Okay, check for zero or full alpha, at alphaIndex 6 or 7. */
		CMP(32, R(alphaIndexReg), Imm32(6));
		finishZero = J_CC(CC_E, true);
		/* Remember, MOV doesn't affect flags. */
		MOV(32, R(srcReg), Imm32(0xFF));
		finishFull = J_CC(CC_A, true);

		/* At this point, we're handling a 6-step lerp between alpha1 and alpha2. */
		SHL(32, R(alphaIndexReg), Imm8(8));
		/* Prepare a multiplier in temp3Reg and multiply alpha1 by it. */
		MOV(32, R(temp3Reg), Imm32(6 << 8));
		SUB(32, R(temp3Reg), R(alphaIndexReg));
		IMUL_R(32, alpha1Reg, R(temp3Reg));
		/* And now the same for alpha2, using alphaIndexReg. */
		SUB(32, R(alphaIndexReg), Imm32(1 << 8));
		IMUL_R(32, alpha2Reg, R(alphaIndexReg));

		/* Let's skip a step and sum before dividing by 5, also adding the 31. */
		LEA(32, srcReg, MComplex(alpha1Reg, alpha2Reg, SCALE_1, 5 * 31));
		/* To divide by 5, we will actually multiply by 0x3334 and shift. */
		IMUL_I(32, srcReg, R(srcReg), 0x3334);
		SHR(32, R(srcReg), Imm8(24));
		finishLerp6 = J(true);

		/* This will be a 8-step lerp between alpha1 and alpha2. */
		SetJumpTarget(handleLerp8);
		SHL(32, R(alphaIndexReg), Imm8(8));
		/* Prepare a multiplier in temp3Reg and multiply alpha1 by it. */
		MOV(32, R(temp3Reg), Imm32(8 << 8));
		SUB(32, R(temp3Reg), R(alphaIndexReg));
		IMUL_R(32, alpha1Reg, R(temp3Reg));
		/* And now the same for alpha2, using alphaIndexReg. */
		SUB(32, R(alphaIndexReg), Imm32(1 << 8));
		IMUL_R(32, alpha2Reg, R(alphaIndexReg));

		/* And divide by 7 together here too, also adding the 31. */
		LEA(32, srcReg, MComplex(alpha1Reg, alpha2Reg, SCALE_1, 7 * 31));
		/* Our magic constant here is 0x124A, but it's a bit more complex than just a shift. */
		IMUL_I(32, alpha1Reg, R(srcReg), 0x124A);
		SHR(32, R(alpha1Reg), Imm8(15));
		SUB(32, R(srcReg), R(alpha1Reg));
		SHR(32, R(srcReg), Imm8(1));
		ADD(32, R(srcReg), R(alpha1Reg));
		SHR(32, R(srcReg), Imm8(10));

		finishLerp8 = J(false);

		SetJumpTarget(handleSimple);
		/* Just load the specified alpha byte. */
		MOVZX(32, 8, srcReg, MComplex(srcReg, alphaIndexReg, SCALE_1, 14));

		rc_release(&alphaIndexReg, GEN_TEMP0);
		rc_release(&alpha1Reg, GEN_TEMP1);
		rc_release(&alpha2Reg, GEN_TEMP2);
		rc_release(&temp3Reg, GEN_TEMP3);

		SetJumpTarget(finishFull);
		SetJumpTarget(finishLerp6);
		SetJumpTarget(finishLerp8);

		SHL(32, R(srcReg), Imm8(24));
		resultReg = rc_find(GEN_RESULT);
		OR(32, R(resultReg), R(srcReg));
		rc_unlock(&resultReg, GEN_RESULT);
		success = true;

		SetJumpTarget(finishZero);

		rc_unlock(&srcReg, GEN_ARG_TEXPTR);
		rc_force_release(GEN_ARG_TEXPTR);
	}

	return success;
}

static bool Jit_GetTexData(const SamplerID *id, int bitsPerTexel)
{
	X64Reg temp1Reg, temp2Reg, uReg, srcReg, resultReg, vReg, bufwReg;
	bool success;

	if (id->swizzle)
		return Jit_GetTexDataSwizzled(id, bitsPerTexel);

	temp1Reg = rc_alloc(GEN_TEMP1);
	temp2Reg = rc_alloc(GEN_TEMP2);

	/* srcReg might be EDX, so let's copy and uReg that before we multiply. */
	uReg = rc_find(GEN_ARG_U);
	srcReg = rc_find(GEN_ARG_TEXPTR);
	success = true;
	switch (bitsPerTexel)
	{
	case 32:
	case 16:
	case 8:
		LEA(64, temp1Reg, MComplex(srcReg, uReg, bitsPerTexel / 8, 0));
		break;

	case 4:
	{
		FixupBranch skip;

		if (cpu_info.bBMI2_fast)
			MOV(32, R(temp2Reg), Imm32(0x0F));
		else
			XOR(32, R(temp2Reg), R(temp2Reg));
		SHR(32, R(uReg), Imm8(1));
		skip = J_CC(CC_NC, false);
		/* Track whether we shifted a 1 off or not. */
		if (cpu_info.bBMI2_fast)
			SHL(32, R(temp2Reg), Imm8(4));
		else
			MOV(32, R(temp2Reg), Imm32(4));
		SetJumpTarget(skip);
		LEA(64, temp1Reg, MRegSum(srcReg, uReg));
		break;
	}

	default:
		success = false;
		break;
	}
	/* All done with u and texptr. */
	rc_unlock(&srcReg, GEN_ARG_TEXPTR);
	rc_force_release(GEN_ARG_TEXPTR);
	rc_unlock(&uReg, GEN_ARG_U);
	rc_force_release(GEN_ARG_U);

	resultReg = rc_find(GEN_RESULT);
	vReg = rc_find(GEN_ARG_V);
	MOV(32, R(resultReg), R(vReg));
	rc_unlock(&vReg, GEN_ARG_V);
	rc_force_release(GEN_ARG_V);

	bufwReg = rc_find(GEN_ARG_BUFW);
	IMUL_R(32, resultReg, R(bufwReg));
	rc_unlock(&bufwReg, GEN_ARG_BUFW);
	/* We can throw bufw away, now. */
	rc_force_release(GEN_ARG_BUFW);

	if (bitsPerTexel == 4 && !cpu_info.bBMI2)
		rc_change_reg(RCX, GEN_SHIFTVAL);

	switch (bitsPerTexel)
	{
	case 32:
	case 16:
	case 8:
		MOVZX(32, bitsPerTexel, resultReg, MComplex(temp1Reg, resultReg, bitsPerTexel / 8, 0));
		break;

	case 4:
	{
		SHR(32, R(resultReg), Imm8(1));
		if (cpu_info.bBMI2_fast)
		{
			MOV(8, R(resultReg), MRegSum(temp1Reg, resultReg));
			PEXT(32, resultReg, resultReg, R(temp2Reg));
		}
		else if (cpu_info.bBMI2)
		{
			SHRX(32, resultReg, MRegSum(temp1Reg, resultReg), temp2Reg);
			AND(32, R(resultReg), Imm8(0x0F));
		}
		else
		{
			MOV(8, R(resultReg), MRegSum(temp1Reg, resultReg));
			/* RCX is now free. */
			MOV(8, R(RCX), R(temp2Reg));
			SHR(8, R(resultReg), R(RCX));
			/* Zero out any bits not shifted off. */
			AND(32, R(resultReg), Imm8(0x0F));
		}
		break;
	}

	default:
		success = false;
		break;
	}

	rc_release(&temp1Reg, GEN_TEMP1);
	rc_release(&temp2Reg, GEN_TEMP2);
	rc_unlock(&resultReg, GEN_RESULT);
	return success;
}

static bool Jit_GetTexDataSwizzled4(const SamplerID *id)
{
	X64Reg temp1Reg = rc_alloc(GEN_TEMP1);
	X64Reg temp2Reg = rc_alloc(GEN_TEMP2);
	X64Reg uReg = rc_find(GEN_ARG_U);
	X64Reg vReg = rc_find(GEN_ARG_V);
	X64Reg srcReg, bufwReg, resultReg;
	FixupBranch skipNonZero;

	/* Get the horizontal tile pos into temp1Reg. */
	LEA(32, temp1Reg, MScaled(uReg, SCALE_4, 0));
	/* Note: imm8 sign extends negative. */
	AND(32, R(temp1Reg), Imm8(~127));

	/* Add vertical offset inside tile to temp1Reg. */
	LEA(32, temp2Reg, MScaled(vReg, SCALE_4, 0));
	AND(32, R(temp2Reg), Imm8(31));
	LEA(32, temp1Reg, MComplex(temp1Reg, temp2Reg, SCALE_4, 0));
	/* Add srcReg, since we'll need it at some point. */
	srcReg = rc_find(GEN_ARG_TEXPTR);
	ADD(64, R(temp1Reg), R(srcReg));
	rc_unlock(&srcReg, GEN_ARG_TEXPTR);
	rc_force_release(GEN_ARG_TEXPTR);

	/* Now find the vertical tile pos, and add to temp1Reg. */
	SHR(32, R(vReg), Imm8(3));
	bufwReg = rc_find(GEN_ARG_BUFW);
	LEA(32, temp2Reg, MScaled(bufwReg, SCALE_4, 0));
	rc_unlock(&bufwReg, GEN_ARG_BUFW);
	/* We can throw bufw away, now. */
	rc_force_release(GEN_ARG_BUFW);

	IMUL_R(32, temp2Reg, R(vReg));
	ADD(64, R(temp1Reg), R(temp2Reg));
	/* We no longer have a good value in vReg. */
	rc_unlock(&vReg, GEN_ARG_V);
	rc_force_release(GEN_ARG_V);

	/* Last and possible also least, the horizontal offset inside the tile. */
	AND(32, R(uReg), Imm8(31));
	SHR(32, R(uReg), Imm8(1));
	resultReg = rc_find(GEN_RESULT);
	MOV(8, R(resultReg), MRegSum(temp1Reg, uReg));
	skipNonZero = J_CC(CC_NC, false);
	/* If the horizontal offset was odd, take the upper 4. */
	SHR(8, R(resultReg), Imm8(4));
	SetJumpTarget(skipNonZero);
	/* Zero out the rest of the bits. */
	AND(32, R(resultReg), Imm8(0x0F));
	rc_unlock(&resultReg, GEN_RESULT);

	/* This destroyed u as well. */
	rc_unlock(&uReg, GEN_ARG_U);
	rc_force_release(GEN_ARG_U);

	rc_release(&temp1Reg, GEN_TEMP1);
	rc_release(&temp2Reg, GEN_TEMP2);
	return true;
}

static bool Jit_GetTexDataSwizzled(const SamplerID *id, int bitsPerTexel)
{
	bool success;
	X64Reg resultReg, temp1Reg, temp2Reg, uReg, vReg, srcReg, bufwReg;

	if (bitsPerTexel == 4)
	{
		/* Specialized implementation. */
		return Jit_GetTexDataSwizzled4(id);
	}

	success = true;

	resultReg = rc_find(GEN_RESULT);
	temp1Reg = rc_alloc(GEN_TEMP1);
	temp2Reg = rc_alloc(GEN_TEMP2);
	uReg = rc_find(GEN_ARG_U);
	vReg = rc_find(GEN_ARG_V);

	LEA(32, temp1Reg, MScaled(vReg, SCALE_4, 0));
	AND(32, R(temp1Reg), Imm8(31));
	AND(32, R(vReg), Imm8(~7));

	MOV(32, R(temp2Reg), R(uReg));
	MOV(32, R(resultReg), R(uReg));
	switch (bitsPerTexel)
	{
	case 32:
		SHR(32, R(resultReg), Imm8(2));
		break;
	case 16:
		SHR(32, R(vReg), Imm8(1));
		SHR(32, R(temp2Reg), Imm8(1));
		SHR(32, R(resultReg), Imm8(3));
		break;
	case 8:
		SHR(32, R(vReg), Imm8(2));
		SHR(32, R(temp2Reg), Imm8(2));
		SHR(32, R(resultReg), Imm8(4));
		break;
	default:
		success = false;
		break;
	}
	AND(32, R(temp2Reg), Imm8(3));
	SHL(32, R(resultReg), Imm8(5));
	ADD(32, R(temp1Reg), R(temp2Reg));
	ADD(32, R(temp1Reg), R(resultReg));

	/* We may clobber srcReg in the multiply, so let's grab it now. */
	srcReg = rc_find(GEN_ARG_TEXPTR);
	LEA(64, temp1Reg, MComplex(srcReg, temp1Reg, SCALE_4, 0));
	rc_unlock(&srcReg, GEN_ARG_TEXPTR);
	rc_force_release(GEN_ARG_TEXPTR);

	bufwReg = rc_find(GEN_ARG_BUFW);
	LEA(32, resultReg, MScaled(bufwReg, SCALE_4, 0));
	rc_unlock(&bufwReg, GEN_ARG_BUFW);
	/* We can throw bufw away, now. */
	rc_force_release(GEN_ARG_BUFW);

	IMUL_R(32, resultReg, R(vReg));
	/* We no longer have a good value in vReg. */
	rc_unlock(&vReg, GEN_ARG_V);
	rc_force_release(GEN_ARG_V);

	switch (bitsPerTexel)
	{
	case 32:
		MOV(bitsPerTexel, R(resultReg), MRegSum(temp1Reg, resultReg));
		break;
	case 16:
		AND(32, R(uReg), Imm8(1));
		LEA(32, resultReg, MComplex(resultReg, uReg, SCALE_2, 0));
		MOVZX(32, bitsPerTexel, resultReg, MRegSum(temp1Reg, resultReg));
		break;
	case 8:
		AND(32, R(uReg), Imm8(3));
		ADD(32, R(resultReg), R(uReg));
		MOVZX(32, bitsPerTexel, resultReg, MRegSum(temp1Reg, resultReg));
		break;
	default:
		success = false;
		break;
	}

	rc_unlock(&uReg, GEN_ARG_U);
	rc_force_release(GEN_ARG_U);

	rc_release(&temp1Reg, GEN_TEMP1);
	rc_release(&temp2Reg, GEN_TEMP2);
	rc_unlock(&resultReg, GEN_RESULT);
	return success;
}

static bool Jit_GetTexelCoords(const SamplerID *id)
{
	X64Reg uReg = rc_alloc(GEN_ARG_U);
	X64Reg vReg = rc_alloc(GEN_ARG_V);
	X64Reg sReg = rc_find(VEC_ARG_S);
	X64Reg tReg = rc_find(VEC_ARG_T);

	if (id->hasAnyMips)
	{
		/* We have to figure out levels and the proper width, ugh. */
		X64Reg idReg = get_sampler_id();
		X64Reg tempReg = rc_alloc(GEN_TEMP0);

		X64Reg levelReg = INVALID_REG;
		X64Reg sizesReg;

		if (rc_has(GEN_ARG_LEVEL))
			levelReg = rc_find(GEN_ARG_LEVEL);
		else
		{
			levelReg = rc_alloc(GEN_ARG_LEVEL);
			MOV(32, R(levelReg), MDisp(RSP, stackArgPos_ + stackLevelOffset_));
		}

		/* We'll multiply these at the same time, so it's nice to put together. */
		UNPCKLPS(sReg, R(tReg));
		SHUFPS(sReg, R(sReg), _MM_SHUFFLE(1, 0, 1, 0));

		sizesReg = rc_alloc(VEC_TEMP0);
		if (cpu_info.bSSE4_1)
			PMOVZXWD(sizesReg, MComplex(idReg, levelReg, SCALE_4, offsetof(SamplerID, cached.sizes[0].w)));
		else
		{
			X64Reg zeroReg;

			MOVQ_xmm(sizesReg, MComplex(idReg, levelReg, SCALE_4, offsetof(SamplerID, cached.sizes[0].w)));
			zeroReg = soft_zero_vec();
			PUNPCKLWD(sizesReg, R(zeroReg));
			rc_unlock(&zeroReg, VEC_ZERO);
		}

		/* We just want this value as a float, times 16. */
		PSLLD_I(sizesReg, 4);
		CVTDQ2PS(sizesReg, R(sizesReg));

		/* Okay, we can multiply now, and convert back to integer: the GE truncates to 1/16 texel,
		 * toward zero (gpu/probe exp57). */
		MULPS(sReg, R(sizesReg));
		CVTTPS2DQ(sReg, R(sReg));
		rc_release(&sizesReg, VEC_TEMP0);

		PSRAD_I(sReg, 4);

		/* Reuse tempXYReg for the level1 values. */
		if (!cpu_info.bSSE4_1)
			PSHUFD(tReg, R(sReg), _MM_SHUFFLE(3, 2, 3, 2));

		/* Do the next level first, so we can save them and reuse the regs.
		 * Note: for non-SSE4, this must be in S/T order. */
		clamp_wrap_size(uReg, sReg, tReg, idReg, levelReg, tempReg, id->clampS, false, true);
		clamp_wrap_size(vReg, sReg, tReg, idReg, levelReg, tempReg, id->clampT, true, true);

		/* Okay, now stuff them on the stack - we'll load them again later. */
		MOV(32, MDisp(RSP, stackArgPos_ + stackUV1Offset_ + 0), R(uReg));
		MOV(32, MDisp(RSP, stackArgPos_ + stackUV1Offset_ + 4), R(vReg));

		/* And then the given level.
		 * Note: for non-SSE4, this must be in S/T order. */
		clamp_wrap_size(uReg, sReg, tReg, idReg, levelReg, tempReg, id->clampS, false, false);
		clamp_wrap_size(vReg, sReg, tReg, idReg, levelReg, tempReg, id->clampT, true, false);

		unlock_sampler_id(&idReg);
		rc_release(&tempReg, GEN_TEMP0);
		rc_unlock(&levelReg, GEN_ARG_LEVEL);
	}
	else
	{
		bool clampApplied;

		/* Multiply, then convert to integer (1/16 texel, truncated toward zero like the GE)... */
		UNPCKLPS(sReg, R(tReg));
		MULPS(sReg, M(constWidthHeight16f_));
		CVTTPS2DQ(sReg, R(sReg));
		/* Great, shift out the fraction. */
		PSRAD_I(sReg, 4);

		/* Square textures are kinda common. */
		clampApplied = false;
		if (id->width0Shift == id->height0Shift)
		{
			if (!id->clampS && !id->clampT)
			{
				PAND(sReg, M(constWidthMinus1i_));
				clampApplied = true;
			}
			else if (id->clampS && id->clampT && cpu_info.bSSE4_1)
			{
				X64Reg zeroReg = soft_zero_vec();

				PMINSD(sReg, M(constWidthMinus1i_));
				PMAXSD(sReg, R(zeroReg));
				rc_unlock(&zeroReg, VEC_ZERO);
				clampApplied = true;
			}
		}

		/* Now extract to do the clamping (unless we already did it.) */
		MOVQ_xmm_ST(R(uReg), sReg);
		MOV(64, R(vReg), R(uReg));
		SHR(64, R(vReg), Imm8(32));
		/* Strip off the top bits. */
		AND(32, R(uReg), R(uReg));

		/* Now apply clamp/wrap. */
		if (!clampApplied)
		{
			clamp_wrap(uReg, id->clampS, id->width0Shift);
			clamp_wrap(vReg, id->clampT, id->height0Shift);
		}
	}

	rc_unlock(&uReg, GEN_ARG_U);
	rc_unlock(&vReg, GEN_ARG_V);
	rc_force_retain(GEN_ARG_U);
	rc_force_retain(GEN_ARG_V);

	/* And get rid of S and T, we're done with them now. */
	rc_unlock(&sReg, VEC_ARG_S);
	rc_unlock(&tReg, VEC_ARG_T);
	rc_force_release(VEC_ARG_S);
	rc_force_release(VEC_ARG_T);

	return true;
}

static bool Jit_GetTexelCoordsQuad(const SamplerID *id)
{
	X64Reg sReg = rc_find(VEC_ARG_S);
	X64Reg tReg = rc_find(VEC_ARG_T);

	/* We use this if there are mips later, to apply wrap/clamp. */
	X64Reg sizesReg = INVALID_REG;
	X64Reg tempXYReg, allFracReg, temp0ClampReg;
	bool temp0ClampZero;

	/* Start by multiplying with the width/height... which might be complex with mips. */
	if (id->hasAnyMips)
	{
		/* We have to figure out levels and the proper width, ugh. */
		X64Reg idReg = get_sampler_id();

		X64Reg levelReg = INVALID_REG;
		/* To avoid ABI problems, we don't hold onto level. */
		bool releaseLevelReg = !rc_has(GEN_ARG_LEVEL);
		X64Reg sizes16Reg;

		if (!releaseLevelReg)
			levelReg = rc_find(GEN_ARG_LEVEL);
		else
		{
			releaseLevelReg = true;
			levelReg = rc_alloc(GEN_ARG_LEVEL);
			MOV(32, R(levelReg), MDisp(RSP, stackArgPos_ + stackLevelOffset_));
		}

		/* This will load the current and next level's sizes, 16x4. */
		sizesReg = rc_alloc(VEC_TEMP5);
		/* We actually want this in 32-bit, though, so extend. */
		if (cpu_info.bSSE4_1)
			PMOVZXWD(sizesReg, MComplex(idReg, levelReg, SCALE_4, offsetof(SamplerID, cached.sizes[0].w)));
		else
		{
			X64Reg zeroReg;

			MOVQ_xmm(sizesReg, MComplex(idReg, levelReg, SCALE_4, offsetof(SamplerID, cached.sizes[0].w)));
			zeroReg = soft_zero_vec();
			PUNPCKLWD(sizesReg, R(zeroReg));
			rc_unlock(&zeroReg, VEC_ZERO);
		}

		if (releaseLevelReg)
			rc_release(&levelReg, GEN_ARG_LEVEL);
		else
			rc_unlock(&levelReg, GEN_ARG_LEVEL);
		unlock_sampler_id(&idReg);

		/* Now make a float version of sizesReg, times 16. */
		sizes16Reg = rc_alloc(VEC_TEMP0);
		PSLLD_3(sizes16Reg, sizesReg, 4);
		CVTDQ2PS(sizes16Reg, R(sizes16Reg));

		/* Next off, move S and T into a single reg, which will become U0 V0 U1 V1. */
		UNPCKLPS(sReg, R(tReg));
		SHUFPS(sReg, R(sReg), _MM_SHUFFLE(1, 0, 1, 0));
		/* And multiply by the sizes, all lined up already. */
		MULPS(sReg, R(sizes16Reg));
		rc_release(&sizes16Reg, VEC_TEMP0);

		/* For wrap/clamp purposes, we want width or height minus one.  Do that now. */
		PSUBD(sizesReg, M(constOnes32_));
		PAND(sizesReg, M(constMaxTexel32_));
	}
	else
	{
		/* Easy mode. */
		UNPCKLPS(sReg, R(tReg));
		MULPS(sReg, M(constWidthHeight16f_));
	}

	/* And now, convert to integers for all later processing: 1/16 texel, truncated toward zero like
	 * the GE (gpu/probe exp57). */
	CVTTPS2DQ(sReg, R(sReg));

	/* Now adjust X and Y by half a texel... */
	tempXYReg = rc_alloc(VEC_TEMP0);
	/* Product a -8 constant. */
	PCMPEQD(tempXYReg, R(tempXYReg));
	PSLLD_I(tempXYReg, 3);
	PADDD(sReg, R(tempXYReg));
	rc_release(&tempXYReg, VEC_TEMP0);

	/* We do want the fraction, though, so extract that to an XMM for later. */
	allFracReg = INVALID_REG;
	if (rc_has(VEC_FRAC))
		allFracReg = rc_find(VEC_FRAC);
	else
		allFracReg = rc_alloc(VEC_FRAC);
	/* We only want the low four bits, though. */
	PSLLD_3(allFracReg, sReg, 28);
	PSRLD_I(allFracReg, 28);
	/* It's convenient later if this is in the low words only. */
	PACKSSDW(allFracReg, R(allFracReg));
	rc_unlock(&allFracReg, VEC_FRAC);
	rc_force_retain(VEC_FRAC);

	/* With those extracted, we can now get rid of the fractional bits. */
	PSRAD_I(sReg, 4);

	/* Now it's time to separate the lanes into separate registers and add next UV offsets. */
	if (id->hasAnyMips)
	{
		X64Reg u1Reg = rc_find(VEC_U1);
		X64Reg v1Reg = rc_find(VEC_V1);

		PSHUFD(u1Reg, R(sReg), _MM_SHUFFLE(2, 2, 2, 2));
		PSHUFD(v1Reg, R(sReg), _MM_SHUFFLE(3, 3, 3, 3));
		PADDD(u1Reg, M(constUNext_));
		PADDD(v1Reg, M(constVNext_));
		rc_unlock(&u1Reg, VEC_U1);
		rc_unlock(&v1Reg, VEC_V1);
	}

	PSHUFD(tReg, R(sReg), _MM_SHUFFLE(1, 1, 1, 1));
	PSHUFD(sReg, R(sReg), _MM_SHUFFLE(0, 0, 0, 0));
	PADDD(tReg, M(constVNext_));
	PADDD(sReg, M(constUNext_));

	temp0ClampReg = rc_alloc(VEC_TEMP0);
	temp0ClampZero = false;

	if (id->hasAnyMips)
	{
		/* We'll spread sizes out into a temp. */
		X64Reg spreadSizeReg = rc_alloc(VEC_TEMP1);
		X64Reg u1Reg, v1Reg;

		PSHUFD(spreadSizeReg, R(sizesReg), _MM_SHUFFLE(0, 0, 0, 0));
		clamp_quad(id->clampS, sReg, R(spreadSizeReg), temp0ClampReg, &temp0ClampZero);
		PSHUFD(spreadSizeReg, R(sizesReg), _MM_SHUFFLE(1, 1, 1, 1));
		clamp_quad(id->clampT, tReg, R(spreadSizeReg), temp0ClampReg, &temp0ClampZero);
		u1Reg = rc_find(VEC_U1);
		v1Reg = rc_find(VEC_V1);
		PSHUFD(spreadSizeReg, R(sizesReg), _MM_SHUFFLE(2, 2, 2, 2));
		clamp_quad(id->clampS, u1Reg, R(spreadSizeReg), temp0ClampReg, &temp0ClampZero);
		PSHUFD(spreadSizeReg, R(sizesReg), _MM_SHUFFLE(3, 3, 3, 3));
		clamp_quad(id->clampT, v1Reg, R(spreadSizeReg), temp0ClampReg, &temp0ClampZero);
		rc_unlock(&u1Reg, VEC_U1);
		rc_unlock(&v1Reg, VEC_V1);

		rc_release(&spreadSizeReg, VEC_TEMP1);
	}
	else
	{
		clamp_quad(id->clampS, sReg, M(constWidthMinus1i_), temp0ClampReg, &temp0ClampZero);
		clamp_quad(id->clampT, tReg, M(constHeightMinus1i_), temp0ClampReg, &temp0ClampZero);
	}

	if (sizesReg != INVALID_REG)
		rc_release(&sizesReg, VEC_TEMP5);
	rc_release(&temp0ClampReg, VEC_TEMP0);

	rc_unlock(&sReg, VEC_ARG_S);
	rc_unlock(&tReg, VEC_ARG_T);
	rc_change(VEC_ARG_S, VEC_ARG_U);
	rc_change(VEC_ARG_T, VEC_ARG_V);
	return true;
}

static bool Jit_PrepareDataOffsets(const SamplerID *id, X64Reg uReg, X64Reg vReg, bool level1)
{
	bool success = true;
	int bits = 0;

	switch (id->texfmt)
	{
	case GE_TFMT_5650:
	case GE_TFMT_5551:
	case GE_TFMT_4444:
	case GE_TFMT_CLUT16:
		bits = 16;
		break;

	case GE_TFMT_8888:
	case GE_TFMT_CLUT32:
		bits = 32;
		break;

	case GE_TFMT_CLUT8:
		bits = 8;
		break;

	case GE_TFMT_CLUT4:
		bits = 4;
		break;

	case GE_TFMT_DXT1:
		bits = -8;
		break;

	case GE_TFMT_DXT3:
	case GE_TFMT_DXT5:
		bits = -16;
		break;

	default:
		success = false;
	}

	if (success && bits != 0)
	{
		if (bits < 0)
			success = Jit_PrepareDataDXTOffsets(id, uReg, vReg, level1, -bits);
		else if (id->swizzle)
			success = Jit_PrepareDataSwizzledOffsets(id, uReg, vReg, level1, bits);
		else
			success = Jit_PrepareDataDirectOffsets(id, uReg, vReg, level1, bits);
	}

	return success;
}

static bool Jit_PrepareDataDirectOffsets(const SamplerID *id, X64Reg uReg, X64Reg vReg, bool level1, int bitsPerTexel)
{
	X64Reg bufwVecReg = rc_alloc(VEC_TEMP0);

	if (!id->useStandardBufw || id->hasAnyMips)
	{
		/* Spread bufw into each lane. */
		X64Reg bufwReg = rc_find(GEN_ARG_BUFW_PTR);

		if (cpu_info.bSSE4_1)
			PMOVZXWD(bufwVecReg, MDisp(bufwReg, level1 ? 2 : 0));
		else
		{
			PXOR(bufwVecReg, R(bufwVecReg));
			PINSRW(bufwVecReg, MDisp(bufwReg, level1 ? 2 : 0), 0);
		}
		PSHUFD(bufwVecReg, R(bufwVecReg), _MM_SHUFFLE(0, 0, 0, 0));
		rc_unlock(&bufwReg, GEN_ARG_BUFW_PTR);

		if (bitsPerTexel == 4)
			PSRLD_I(bufwVecReg, 1);
		else if (bitsPerTexel == 16)
			PSLLD_I(bufwVecReg, 1);
		else if (bitsPerTexel == 32)
			PSLLD_I(bufwVecReg, 2);
	}

	if (id->useStandardBufw && !id->hasAnyMips)
	{
		int amt = id->width0Shift;

		if (bitsPerTexel == 4)
			amt -= 1;
		else if (bitsPerTexel == 16)
			amt += 1;
		else if (bitsPerTexel == 32)
			amt += 2;
		/* It's aligned to 16 bytes, so must at least be 16. */
		PSLLD_I(vReg, MAX(amt, 4));
	}
	else if (cpu_info.bSSE4_1)
	{
		/* And now multiply.  This is slow, but not worse than the SSE2 version... */
		PMULLD(vReg, R(bufwVecReg));
	}
	else
	{
		/* Copy that into another temp for multiply. */
		X64Reg vOddLaneReg = rc_alloc(VEC_TEMP1);

		MOVDQA(vOddLaneReg, R(vReg));

		/* Okay, first, multiply to get XXXX CCCC XXXX AAAA. */
		PMULUDQ(vReg, R(bufwVecReg));
		PSRLDQ_I(vOddLaneReg, 4);
		PSRLDQ_I(bufwVecReg, 4);
		/* And now get XXXX DDDD XXXX BBBB. */
		PMULUDQ(vOddLaneReg, R(bufwVecReg));

		/* We know everything is positive, so XXXX must be zero.  Let's combine. */
		PSLLDQ_I(vOddLaneReg, 4);
		POR(vReg, R(vOddLaneReg));
		rc_release(&vOddLaneReg, VEC_TEMP1);
	}
	rc_release(&bufwVecReg, VEC_TEMP0);

	if (bitsPerTexel == 4)
	{
		/* Need to keep uvec for the odd bit. */
		X64Reg uCopyReg = rc_alloc(VEC_TEMP0);

		MOVDQA(uCopyReg, R(uReg));
		PSRLD_I(uCopyReg, 1);
		PADDD(vReg, R(uCopyReg));
		rc_release(&uCopyReg, VEC_TEMP0);
	}
	else
	{
		/* Destroy uvec, we won't use it again. */
		if (bitsPerTexel == 16)
			PSLLD_I(uReg, 1);
		else if (bitsPerTexel == 32)
			PSLLD_I(uReg, 2);
		PADDD(vReg, R(uReg));
	}

	return true;
}

static bool Jit_PrepareDataSwizzledOffsets(const SamplerID *id, X64Reg uReg, X64Reg vReg, bool level1, int bitsPerTexel)
{
	/* See Jit_GetTexDataSwizzled() for usage of this offset. */

	X64Reg bufwVecReg = rc_alloc(VEC_TEMP0);
	X64Reg vMultReg, uCopyReg;
	int shiftAmount;

	if (!id->useStandardBufw || id->hasAnyMips)
	{
		/* Spread bufw into each lane. */
		X64Reg bufwReg = rc_find(GEN_ARG_BUFW_PTR);

		if (cpu_info.bSSE4_1)
			PMOVZXWD(bufwVecReg, MDisp(bufwReg, level1 ? 2 : 0));
		else
		{
			PXOR(bufwVecReg, R(bufwVecReg));
			PINSRW(bufwVecReg, MDisp(bufwReg, level1 ? 2 : 0), 0);
		}
		PSHUFD(bufwVecReg, R(bufwVecReg), _MM_SHUFFLE(0, 0, 0, 0));
		rc_unlock(&bufwReg, GEN_ARG_BUFW_PTR);
	}

	/* Divide vvec by 8 in a temp. */
	vMultReg = rc_alloc(VEC_TEMP1);
	PSRLD_3(vMultReg, vReg, 3);

	/* And now multiply by bufw.  May be able to use a shift in a common case. */
	shiftAmount = 32 - clz32_nonzero(bitsPerTexel - 1);
	if (id->useStandardBufw && !id->hasAnyMips)
	{
		int amt = id->width0Shift;

		/* Account for 16 byte minimum. */
		amt = MAX(amt, 7 - shiftAmount);
		shiftAmount += amt;
	}
	else if (cpu_info.bSSE4_1)
	{
		/* And now multiply.  This is slow, but not worse than the SSE2 version... */
		PMULLD(vMultReg, R(bufwVecReg));
	}
	else
	{
		/* Copy that into another temp for multiply. */
		X64Reg vOddLaneReg = rc_alloc(VEC_TEMP2);

		MOVDQA(vOddLaneReg, R(vMultReg));

		/* Okay, first, multiply to get XXXX CCCC XXXX AAAA. */
		PMULUDQ(vMultReg, R(bufwVecReg));
		PSRLDQ_I(vOddLaneReg, 4);
		PSRLDQ_I(bufwVecReg, 4);
		/* And now get XXXX DDDD XXXX BBBB. */
		PMULUDQ(vOddLaneReg, R(bufwVecReg));

		/* We know everything is positive, so XXXX must be zero.  Let's combine. */
		PSLLDQ_I(vOddLaneReg, 4);
		POR(vMultReg, R(vOddLaneReg));
		rc_release(&vOddLaneReg, VEC_TEMP2);
	}
	rc_release(&bufwVecReg, VEC_TEMP0);

	/* Multiply the result by bitsPerTexel using a shift. */
	PSLLD_I(vMultReg, shiftAmount);

	/* Now we're adding (v & 7) * 16.  Use a 16-bit wall. */
	PSLLW_I(vReg, 13);
	PSRLD_I(vReg, 9);
	PADDD(vReg, R(vMultReg));
	rc_release(&vMultReg, VEC_TEMP1);

	/* Now get ((uvec / texels_per_tile) / 4) * 32 * 4 aka (uvec / (128 / bitsPerTexel)) << 7. */
	uCopyReg = rc_alloc(VEC_TEMP0);
	PSRLD_3(uCopyReg, uReg, 7 + clz32_nonzero(bitsPerTexel - 1) - 32);
	PSLLD_I(uCopyReg, 7);
	/* Add it in to our running total. */
	PADDD(vReg, R(uCopyReg));

	if (bitsPerTexel == 4)
	{
		/* Finally, we want (uvec & 31) / 2.  Use a 16-bit wall. */
		PSLLW_3(uCopyReg, uReg, 11);
		PSRLD_I(uCopyReg, 12);
		/* With that, this is our byte offset.  uvec & 1 has which half. */
		PADDD(vReg, R(uCopyReg));
	}
	else
	{
		/* We can destroy uvec in this path.  Clear all but 2 bits for 32, 3 for 16, or 4 for 8. */
		PSLLW_I(uReg, 32 - clz32_nonzero(bitsPerTexel - 1) + 9);
		/* Now that it's at the top of the 16 bits, we always shift that to the top of 4 bits. */
		PSRLD_I(uReg, 12);
		PADDD(vReg, R(uReg));
	}
	rc_release(&uCopyReg, VEC_TEMP0);

	return true;
}

static bool Jit_PrepareDataDXTOffsets(const SamplerID *id, X64Reg uReg, X64Reg vReg, bool level1, int blockSize)
{
	/* Wwe need to get the block's offset, which is:
	 * blockPos = src + (v/4 * bufw/4 + u/4) * blockSize
	 * We distribute the blockSize constant for convenience:
	 * blockPos = src + (blockSize*v/4 * bufw/4 + blockSize*u/4) */

	X64Reg baseVReg = rc_find(level1 ? VEC_INDEX1 : VEC_INDEX);
	X64Reg bufwVecReg, baseUReg, alphaTempRegU;

	/* This gives us the V factor for the block, which we multiply by bufw. */
	PSRLD_3(baseVReg, vReg, 2);
	PSLLD_I(baseVReg, blockSize == 16 ? 4 : 3);

	bufwVecReg = rc_alloc(VEC_TEMP0);
	if (!id->useStandardBufw || id->hasAnyMips)
	{
		/* Spread bufw into each lane. */
		X64Reg bufwReg = rc_find(GEN_ARG_BUFW_PTR);

		if (cpu_info.bSSE4_1)
			PMOVZXWD(bufwVecReg, MDisp(bufwReg, level1 ? 2 : 0));
		else
		{
			PXOR(bufwVecReg, R(bufwVecReg));
			PINSRW(bufwVecReg, MDisp(bufwReg, level1 ? 2 : 0), 0);
		}
		PSHUFD(bufwVecReg, R(bufwVecReg), _MM_SHUFFLE(0, 0, 0, 0));
		rc_unlock(&bufwReg, GEN_ARG_BUFW_PTR);

		/* Divide by 4 before the multiply. */
		PSRLD_I(bufwVecReg, 2);
	}

	if (id->useStandardBufw && !id->hasAnyMips)
	{
		int amt = id->width0Shift - 2;

		if (amt < 0)
			PSRLD_I(baseVReg, -amt);
		else if (amt > 0)
			PSLLD_I(baseVReg, amt);
	}
	else if (cpu_info.bSSE4_1)
	{
		/* And now multiply.  This is slow, but not worse than the SSE2 version... */
		PMULLD(baseVReg, R(bufwVecReg));
	}
	else
	{
		/* Copy that into another temp for multiply. */
		X64Reg vOddLaneReg = rc_alloc(VEC_TEMP1);

		MOVDQA(vOddLaneReg, R(baseVReg));

		/* Okay, first, multiply to get XXXX CCCC XXXX AAAA. */
		PMULUDQ(baseVReg, R(bufwVecReg));
		PSRLDQ_I(vOddLaneReg, 4);
		PSRLDQ_I(bufwVecReg, 4);
		/* And now get XXXX DDDD XXXX BBBB. */
		PMULUDQ(vOddLaneReg, R(bufwVecReg));

		/* We know everything is positive, so XXXX must be zero.  Let's combine. */
		PSLLDQ_I(vOddLaneReg, 4);
		POR(baseVReg, R(vOddLaneReg));
		rc_release(&vOddLaneReg, VEC_TEMP1);
	}
	rc_release(&bufwVecReg, VEC_TEMP0);

	/* Now add in the U factor for the block. */
	baseUReg = rc_alloc(VEC_TEMP0);
	PSRLD_3(baseUReg, uReg, 2);
	PSLLD_I(baseUReg, blockSize == 16 ? 4 : 3);
	PADDD(baseVReg, R(baseUReg));
	rc_release(&baseUReg, VEC_TEMP0);

	/* Okay, the base index (block byte offset from src) is ready. */
	rc_unlock(&baseVReg, level1 ? VEC_INDEX1 : VEC_INDEX);
	rc_force_retain(level1 ? VEC_INDEX1 : VEC_INDEX);

	/* For everything else, we only want the low two bits of U and V. */
	PSLLD_I(uReg, 30);
	PSLLD_I(vReg, 30);

	alphaTempRegU = rc_alloc(VEC_TEMP0);
	if (id->texfmt == GE_TFMT_DXT3 || id->texfmt == GE_TFMT_DXT5)
		PSRLD_3(alphaTempRegU, uReg, 30);

	PSRLD_I(uReg, 30 - 1);
	PSRLD_I(vReg, 30 - 3);
	/* At this point, uReg is now the bit offset of the color index. */
	PADDD(uReg, R(vReg));

	/* Grab the alpha index into vReg next. */
	if (id->texfmt == GE_TFMT_DXT3 || id->texfmt == GE_TFMT_DXT5)
	{
		PSRLD_I(vReg, 1);
		PADDD(vReg, R(alphaTempRegU));

		if (id->texfmt == GE_TFMT_DXT3)
			PSLLD_I(vReg, 2);
		else if (id->texfmt == GE_TFMT_DXT5)
		{
			/* Multiply by 3. */
			PSLLD_3(alphaTempRegU, vReg, 1);
			PADDD(vReg, R(alphaTempRegU));
		}
	}
	rc_release(&alphaTempRegU, VEC_TEMP0);

	return true;
}

static bool Jit_DecodeQuad(const SamplerID *id, bool level1)
{
	GETextureFormat decodeFmt = id->texfmt;
	bool success;
	X64Reg quadReg;

	switch (id->texfmt)
	{
	case GE_TFMT_CLUT32:
	case GE_TFMT_CLUT16:
	case GE_TFMT_CLUT8:
	case GE_TFMT_CLUT4:
		/* The values match, so just use the clut fmt. */
		decodeFmt = (GETextureFormat)id->clutfmt;
		break;

	default:
		/* We'll decode below. */
		break;
	}

	success = true;
	quadReg = rc_find(level1 ? VEC_RESULT1 : VEC_RESULT);

	switch (decodeFmt)
	{
	case GE_TFMT_5650:
		success = Jit_Decode5650Quad(id, quadReg);
		break;

	case GE_TFMT_5551:
		success = Jit_Decode5551Quad(id, quadReg);
		break;

	case GE_TFMT_4444:
		success = Jit_Decode4444Quad(id, quadReg);
		break;

	default:
		/* Doesn't need decoding. */
		break;
	}

	rc_unlock(&quadReg, level1 ? VEC_RESULT1 : VEC_RESULT);
	return success;
}

static bool Jit_Decode5650Quad(const SamplerID *id, X64Reg quadReg)
{
	X64Reg temp1Reg = rc_alloc(VEC_TEMP1);
	X64Reg temp2Reg = rc_alloc(VEC_TEMP2);

	/* Filter out red only into temp1.  We do this by shifting into a wall. */
	PSLLD_3(temp1Reg, quadReg, 32 - 5);
	/* Move it right to the top of the 8 bits. */
	PSRLD_I(temp1Reg, 24);

	/* Now we bring in blue, since it's also 5 like red.
	 * Luckily, we know the top 16 bits are zero.  Shift right into a wall. */
	PSRLD_3(temp2Reg, quadReg, 11);
	/* Shift blue into place at 19, and merge back to temp1. */
	PSLLD_I(temp2Reg, 19);
	POR(temp1Reg, R(temp2Reg));

	/* Make a copy back in temp2, and shift left 1 so we can swizzle together with G. */
	PSLLD_3(temp2Reg, temp1Reg, 1);

	/* We go to green last because it's the different one.  Shift off red and blue. */
	PSRLD_I(quadReg, 5);
	/* Use a word shift to put a wall just at the right place, top 6 bits of second byte. */
	PSLLW_I(quadReg, 10);
	/* Combine with temp2 (for swizzling), then merge in temp1 (R+B pre-swizzle.) */
	POR(temp2Reg, R(quadReg));
	POR(quadReg, R(temp1Reg));

	/* Now shift and mask temp2 for swizzle. */
	PSRLD_I(temp2Reg, 6);
	PAND(temp2Reg, M(const5650Swizzle_));
	/* And then OR that in too.  Only alpha left now. */
	POR(quadReg, R(temp2Reg));

	if (id->useTextureAlpha)
	{
		/* Just put a fixed FF in.  Maybe we could even avoid this and act like it's FF later... */
		PCMPEQD(temp2Reg, R(temp2Reg));
		PSLLD_I(temp2Reg, 24);
		POR(quadReg, R(temp2Reg));
	}

	rc_release(&temp1Reg, VEC_TEMP1);
	rc_release(&temp2Reg, VEC_TEMP2);
	return true;
}

static bool Jit_Decode5650(const SamplerID *id)
{
	X64Reg resultReg = rc_find(GEN_RESULT);
	X64Reg temp1Reg = rc_alloc(GEN_TEMP1);
	X64Reg temp2Reg = rc_alloc(GEN_TEMP2);

	if (cpu_info.bBMI2_fast)
	{
		/* Start off with the high bits. */
		MOV(32, R(temp1Reg), Imm32(0x00F8FCF8));
		PDEP(32, temp1Reg, resultReg, R(temp1Reg));
		if (id->useTextureAlpha || id->fetch)
			OR(32, R(temp1Reg), Imm32(0xFF000000));

		/* Now grab the low bits (they end up packed.) */
		MOV(32, R(temp2Reg), Imm32(0x0000E61C));
		PEXT(32, resultReg, resultReg, R(temp2Reg));
		/* And spread them back out. */
		MOV(32, R(temp2Reg), Imm32(0x00070307));
		PDEP(32, resultReg, resultReg, R(temp2Reg));

		/* Finally put the high bits in, we're done. */
		OR(32, R(resultReg), R(temp1Reg));
	}
	else
	{
		MOV(32, R(temp2Reg), R(resultReg));
		AND(32, R(temp2Reg), Imm32(0x0000001F));

		/* B (we do R and B at the same time, they're both 5.) */
		MOV(32, R(temp1Reg), R(resultReg));
		AND(32, R(temp1Reg), Imm32(0x0000F800));
		SHL(32, R(temp1Reg), Imm8(5));
		OR(32, R(temp2Reg), R(temp1Reg));

		/* Expand 5 -> 8.  At this point we have 00BB00RR. */
		MOV(32, R(temp1Reg), R(temp2Reg));
		SHL(32, R(temp2Reg), Imm8(3));
		SHR(32, R(temp1Reg), Imm8(2));
		OR(32, R(temp2Reg), R(temp1Reg));
		AND(32, R(temp2Reg), Imm32(0x00FF00FF));

		/* Now's as good a time to put in A as any. */
		if (id->useTextureAlpha || id->fetch)
			OR(32, R(temp2Reg), Imm32(0xFF000000));

		/* Last, we need to align, extract, and expand G.
		 * 3 to align to G, and then 2 to expand to 8. */
		SHL(32, R(resultReg), Imm8(3 + 2));
		AND(32, R(resultReg), Imm32(0x0000FC00));
		MOV(32, R(temp1Reg), R(resultReg));
		/* 2 to account for resultReg being preshifted, 4 for expansion. */
		SHR(32, R(temp1Reg), Imm8(2 + 4));
		OR(32, R(resultReg), R(temp1Reg));
		AND(32, R(resultReg), Imm32(0x0000FF00));
		OR(32, R(resultReg), R(temp2Reg));
	}

	rc_release(&temp1Reg, GEN_TEMP1);
	rc_release(&temp2Reg, GEN_TEMP2);
	rc_unlock(&resultReg, GEN_RESULT);
	return true;
}

static bool Jit_Decode5551Quad(const SamplerID *id, X64Reg quadReg)
{
	X64Reg temp1Reg = rc_alloc(VEC_TEMP1);
	X64Reg temp2Reg = rc_alloc(VEC_TEMP2);

	/* Filter out red only into temp1.  We do this by shifting into a wall. */
	PSLLD_3(temp1Reg, quadReg, 32 - 5);
	/* Move it right to the top of the 8 bits. */
	PSRLD_I(temp1Reg, 24);

	/* Add in green and shift into place (top 5 bits of byte 2.) */
	PSRLD_3(temp2Reg, quadReg, 5);
	PSLLW_I(temp2Reg, 11);
	POR(temp1Reg, R(temp2Reg));

	/* First, extend alpha using an arithmetic shift.
	 * We use 10 to meanwhile get rid of green too.  The extra alpha bits are fine. */
	PSRAW_I(quadReg, 10);
	/* This gets rid of those extra alpha bits and puts blue in place too. */
	PSLLD_I(quadReg, 19);

	/* Combine both together, we still need to swizzle. */
	POR(quadReg, R(temp1Reg));
	PSRLD_3(temp1Reg, quadReg, 5);

	/* Now for swizzle, we'll mask carefully to avoid overflow. */
	PAND(temp1Reg, M(const5551Swizzle_));
	/* Then finally merge in the swizzle bits. */
	POR(quadReg, R(temp1Reg));

	rc_release(&temp1Reg, VEC_TEMP1);
	rc_release(&temp2Reg, VEC_TEMP2);
	return true;
}

static bool Jit_Decode5551(const SamplerID *id)
{
	X64Reg resultReg = rc_find(GEN_RESULT);
	X64Reg temp1Reg = rc_alloc(GEN_TEMP1);
	X64Reg temp2Reg = rc_alloc(GEN_TEMP2);

	if (cpu_info.bBMI2_fast)
	{
		/* First, grab the top bits. */
		bool keepAlpha = id->useTextureAlpha || id->fetch;

		MOV(32, R(temp1Reg), Imm32(keepAlpha ? 0x01F8F8F8 : 0x00F8F8F8));
		PDEP(32, resultReg, resultReg, R(temp1Reg));

		/* Now make the swizzle bits. */
		MOV(32, R(temp2Reg), R(resultReg));
		SHR(32, R(temp2Reg), Imm8(5));
		AND(32, R(temp2Reg), Imm32(0x00070707));

		if (keepAlpha)
		{
			/* Sign extend the alpha bit to 8 bits. */
			SHL(32, R(resultReg), Imm8(7));
			SAR(32, R(resultReg), Imm8(7));
		}

		OR(32, R(resultReg), R(temp2Reg));
	}
	else
	{
		MOV(32, R(temp2Reg), R(resultReg));
		MOV(32, R(temp1Reg), R(resultReg));
		AND(32, R(temp2Reg), Imm32(0x0000001F));
		AND(32, R(temp1Reg), Imm32(0x000003E0));
		SHL(32, R(temp1Reg), Imm8(3));
		OR(32, R(temp2Reg), R(temp1Reg));

		MOV(32, R(temp1Reg), R(resultReg));
		AND(32, R(temp1Reg), Imm32(0x00007C00));
		SHL(32, R(temp1Reg), Imm8(6));
		OR(32, R(temp2Reg), R(temp1Reg));

		/* Expand 5 -> 8.  After this is just A. */
		MOV(32, R(temp1Reg), R(temp2Reg));
		SHL(32, R(temp2Reg), Imm8(3));
		SHR(32, R(temp1Reg), Imm8(2));
		/* Chop off the bits that were shifted out. */
		AND(32, R(temp1Reg), Imm32(0x00070707));
		OR(32, R(temp2Reg), R(temp1Reg));

		if (id->useTextureAlpha || id->fetch)
		{
			/* For A, we sign extend to get either 16 1s or 0s of alpha. */
			SAR(16, R(resultReg), Imm8(15));
			/* Now, shift left by 24 to get the lowest 8 of those at the top. */
			SHL(32, R(resultReg), Imm8(24));
			OR(32, R(resultReg), R(temp2Reg));
		}
		else
			MOV(32, R(resultReg), R(temp2Reg));
	}

	rc_release(&temp1Reg, GEN_TEMP1);
	rc_release(&temp2Reg, GEN_TEMP2);
	rc_unlock(&resultReg, GEN_RESULT);
	return true;
}

static bool Jit_Decode4444Quad(const SamplerID *id, X64Reg quadReg)
{
	X64Reg temp1Reg = rc_alloc(VEC_TEMP1);
	X64Reg temp2Reg = rc_alloc(VEC_TEMP2);

	/* Mask and move red into position within temp1. */
	PSLLD_3(temp1Reg, quadReg, 28);
	PSRLD_I(temp1Reg, 24);

	/* Green is easy too, we use a word shift to get a free wall. */
	PSRLD_3(temp2Reg, quadReg, 4);
	PSLLW_I(temp2Reg, 12);
	POR(temp1Reg, R(temp2Reg));

	/* Blue isn't last this time, but it's next. */
	PSRLD_3(temp2Reg, quadReg, 8);
	PSLLD_I(temp2Reg, 28);
	PSRLD_I(temp2Reg, 8);
	POR(temp1Reg, R(temp2Reg));

	if (id->useTextureAlpha)
	{
		/* Last but not least, alpha. */
		PSRLW_I(quadReg, 12);
		PSLLD_I(quadReg, 28);
		POR(quadReg, R(temp1Reg));

		/* Masking isn't necessary here since everything is 4 wide. */
		PSRLD_3(temp1Reg, quadReg, 4);
		POR(quadReg, R(temp1Reg));
	}
	else
	{
		/* Overwrite quadReg (we need temp1 as a copy anyway.) */
		PSRLD_3(quadReg, temp1Reg, 4);
		POR(quadReg, R(temp1Reg));
	}

	rc_release(&temp1Reg, VEC_TEMP1);
	rc_release(&temp2Reg, VEC_TEMP2);
	return true;
}

static bool Jit_Decode4444(const SamplerID *id)
{
	X64Reg resultReg = rc_find(GEN_RESULT);

	if (cpu_info.bBMI2_fast)
	{
		X64Reg temp1Reg = rc_alloc(GEN_TEMP1);

		/* First, spread the bits out with spaces. */
		MOV(32, R(temp1Reg), Imm32(0xF0F0F0F0));
		PDEP(32, resultReg, resultReg, R(temp1Reg));

		/* Now swizzle the low bits in. */
		MOV(32, R(temp1Reg), R(resultReg));
		SHR(32, R(temp1Reg), Imm8(4));
		OR(32, R(resultReg), R(temp1Reg));

		rc_release(&temp1Reg, GEN_TEMP1);
	}
	else
	{
		X64Reg vecTemp1Reg = rc_alloc(VEC_TEMP1);
		X64Reg vecTemp2Reg = rc_alloc(VEC_TEMP2);
		X64Reg vecTemp3Reg = rc_alloc(VEC_TEMP3);

		MOVD_xmm(vecTemp1Reg, R(resultReg));
		PUNPCKLBW(vecTemp1Reg, R(vecTemp1Reg));
		if (RipAccessible(color4444mask))
			PAND(vecTemp1Reg, M(color4444mask));
		else
		{
			X64Reg temp1Reg = rc_alloc(GEN_TEMP1);

			MOV(PTRBITS, R(temp1Reg), ImmPtr(color4444mask));
			PAND(vecTemp1Reg, MatR(temp1Reg));
			rc_release(&temp1Reg, GEN_TEMP1);
		}
		MOVSS(vecTemp2Reg, R(vecTemp1Reg));
		MOVSS(vecTemp3Reg, R(vecTemp1Reg));
		PSRLW_I(vecTemp2Reg, 4);
		PSLLW_I(vecTemp3Reg, 4);
		POR(vecTemp1Reg, R(vecTemp2Reg));
		POR(vecTemp1Reg, R(vecTemp3Reg));
		MOVD_xmm_ST(R(resultReg), vecTemp1Reg);

		rc_release(&vecTemp1Reg, VEC_TEMP1);
		rc_release(&vecTemp2Reg, VEC_TEMP2);
		rc_release(&vecTemp3Reg, VEC_TEMP3);
	}
	rc_unlock(&resultReg, GEN_RESULT);
	return true;
}

static bool Jit_TransformClutIndex(const SamplerID *id, int bitsPerIndex)
{
	GEPaletteFormat fmt = id->clutfmt;
	X64Reg temp1Reg, idReg, resultReg;
	int shiftedToSoFar;
	u32 offsetMask;

	if (!id->hasClutShift && !id->hasClutMask && !id->hasClutOffset)
	{
		/* This is simple - just mask if necessary. */
		if (bitsPerIndex > 8)
		{
			X64Reg resultReg = rc_find(GEN_RESULT);

			AND(32, R(resultReg), Imm32(0x000000FF));
			rc_unlock(&resultReg, GEN_RESULT);
		}
		return true;
	}

	if (!cpu_info.bBMI2)
		rc_change_reg(RCX, GEN_SHIFTVAL);

	temp1Reg = rc_alloc(GEN_TEMP1);
	idReg = get_sampler_id();
	MOV(32, R(temp1Reg), MDisp(idReg, offsetof(SamplerID, cached.clutFormat)));
	unlock_sampler_id(&idReg);

	resultReg = rc_find(GEN_RESULT);
	shiftedToSoFar = 0;

	/* Shift = (clutformat >> 2) & 0x1F */
	if (id->hasClutShift)
	{
		SHR(32, R(temp1Reg), Imm8(2 - shiftedToSoFar));
		shiftedToSoFar = 2;

		if (cpu_info.bBMI2)
			SHRX(32, resultReg, R(resultReg), temp1Reg);
		else
		{
			MOV(32, R(RCX), R(temp1Reg));
			SHR(32, R(resultReg), R(RCX));
		}
	}

	/* Mask = (clutformat >> 8) & 0xFF */
	if (id->hasClutMask)
	{
		SHR(32, R(temp1Reg), Imm8(8 - shiftedToSoFar));
		shiftedToSoFar = 8;

		AND(32, R(resultReg), R(temp1Reg));
	}

	/* We need to wrap any entries beyond the first 1024 bytes. */
	offsetMask = fmt == GE_CMODE_32BIT_ABGR8888 ? 0x00FF : 0x01FF;

	/* We must mask to 0xFF before ORing 0x100 in 16 bit CMODEs.
	 * But skip if we'll mask 0xFF after offset anyway. */
	if (bitsPerIndex > 8 && (!id->hasClutOffset || offsetMask != 0x00FF))
		AND(32, R(resultReg), Imm32(0x000000FF));

	/* Offset = (clutformat >> 12) & 0x01F0 */
	if (id->hasClutOffset)
	{
		SHR(32, R(temp1Reg), Imm8(16 - shiftedToSoFar));
		SHL(32, R(temp1Reg), Imm8(4));
		OR(32, R(resultReg), R(temp1Reg));
		AND(32, R(resultReg), Imm32(offsetMask));
	}

	rc_release(&temp1Reg, GEN_TEMP1);
	rc_unlock(&resultReg, GEN_RESULT);
	return true;
}

static bool Jit_ReadClutColor(const SamplerID *id)
{
	X64Reg resultReg = rc_find(GEN_RESULT);
	X64Reg idReg, temp1Reg;

	if (!id->useSharedClut)
	{
		X64Reg temp2Reg = rc_alloc(GEN_TEMP2);

		if (rc_has(GEN_ARG_LEVEL))
		{
			X64Reg levelReg = rc_find(GEN_ARG_LEVEL);

			MOV(32, R(temp2Reg), R(levelReg));
			rc_unlock(&levelReg, GEN_ARG_LEVEL);
			if (id->fetch)
				rc_force_release(GEN_ARG_LEVEL);
		}
		else
		{
			/* The argument was saved on the stack. */
			MOV(32, R(temp2Reg), MDisp(RSP, stackArgPos_ + stackLevelOffset_));
		}

		/* CLUT4 adds level * 16, CLUT8 (level & 1) * 256. */
		if (id->texfmt == GE_TFMT_CLUT4)
			SHL(32, R(temp2Reg), Imm8(4));
		else
		{
			SHL(32, R(temp2Reg), Imm8(31));
			SHR(32, R(temp2Reg), Imm8(23));
		}
		ADD(64, R(resultReg), R(temp2Reg));
		rc_release(&temp2Reg, GEN_TEMP2);
	}

	idReg = get_sampler_id();
	temp1Reg = rc_alloc(GEN_TEMP1);
	MOV(PTRBITS, R(temp1Reg), MDisp(idReg, offsetof(SamplerID, cached.clut)));
	unlock_sampler_id(&idReg);

	switch (id->clutfmt)
	{
	case GE_CMODE_16BIT_BGR5650:
	case GE_CMODE_16BIT_ABGR5551:
	case GE_CMODE_16BIT_ABGR4444:
		MOVZX(32, 16, resultReg, MComplex(temp1Reg, resultReg, SCALE_2, 0));
		break;

	case GE_CMODE_32BIT_ABGR8888:
		MOV(32, R(resultReg), MComplex(temp1Reg, resultReg, SCALE_4, 0));
		break;
	}

	rc_release(&temp1Reg, GEN_TEMP1);
	rc_unlock(&resultReg, GEN_RESULT);

	switch (id->clutfmt)
	{
	case GE_CMODE_16BIT_BGR5650:
		return Jit_Decode5650(id);

	case GE_CMODE_16BIT_ABGR5551:
		return Jit_Decode5551(id);

	case GE_CMODE_16BIT_ABGR4444:
		return Jit_Decode4444(id);

	case GE_CMODE_32BIT_ABGR8888:
		return true;

	default:
		return false;
	}
}

#endif
