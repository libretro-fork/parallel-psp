/* Copyright (c) 2012- PPSSPP Project.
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

#include <math.h>
#include <stddef.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/BitScan.h"
#include "Common/Math/float_util.h"
#include "Core/Core.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/ReplaceTables.h"
#include "Core/MemMapC.h"
#include "Core/MIPS/IR/IRInterpreter.h"
#include "Core/MIPS/MIPSTables.h"
#include "Core/MIPS/MIPSVFPUUtils.h"

#if PPSSPP_ARCH(SSE2)
#include <emmintrin.h>
#elif PPSSPP_ARCH(ARM_NEON)
#if defined(_MSC_VER) && PPSSPP_ARCH(ARM64)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif
#endif

#ifdef mips
/* Why do MIPS compilers define something so generic?  Try to keep defined, at least... */
#undef mips
#define mips mips
#endif

/* The registers and temporaries follow each other in the state, so an op's number can be past the array's end. */
#define IR_R ((u32 *)(void *)((u8 *)mips + offsetof(MIPSState, r)))
#define IR_F ((float *)(void *)((u8 *)mips + offsetof(MIPSState, f)))
#define IR_FI ((u32 *)(void *)((u8 *)mips + offsetof(MIPSState, f)))
#define IR_FS ((s32 *)(void *)((u8 *)mips + offsetof(MIPSState, f)))

/* By VEC4_* */
static const float vec4_init_values[7][4] = {
	{ 0.0f, 0.0f, 0.0f, 0.0f },
	{ 1.0f, 1.0f, 1.0f, 1.0f },
	{ -1.0f, -1.0f, -1.0f, -1.0f },
	{ 1.0f, 0.0f, 0.0f, 0.0f },
	{ 0.0f, 1.0f, 0.0f, 0.0f },
	{ 0.0f, 0.0f, 1.0f, 0.0f },
	{ 0.0f, 0.0f, 0.0f, 1.0f }
};

/* With GCC and Clang, each op jumps straight to the next op's handler through a table ("threaded"
 * dispatch), which predicts much better than the one shared indirect jump of a switch. Other
 * compilers get the switch. */
#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wpedantic"
#define IR_THREADED_DISPATCH 1
#define IR_CASE(name) L_##name:
#define IR_JUMP goto *dispatch[inst->op]
#define IR_NEXT do { inst++; IR_JUMP; } while (0)
#else
#define IR_CASE(name) case IROP_##name:
#define IR_NEXT { inst++; continue; }
#endif

/* The jit's generated code can be resumed after a fault, but not this function: a bad address has to be
 * caught here, whatever the fast memory setting says. A bad read gives zero, a bad write does nothing,
 * and the block ends where that isn't ignored. Accesses aren't checked for alignment, like in the jit. */
#define IR_CHECK_ACCESS(addr, size, kind, otherwise) \
	if (!ir_valid_address(addr, size) && !valid_unaligned(addr, size)) \
	{ \
		otherwise; \
		if (bad_access(mips, addr, size, (size) > 4 ? MEMORY_EXCEPTION_##kind##_BLOCK : MEMORY_EXCEPTION_##kind##_WORD)) \
			return mips->pc; \
		IR_NEXT; \
	}

#define IR_VALIDATE(size) \
	if (ir_validate_address(mips->pc, IR_R[inst->src1] + inst->constant, size, inst->src2)) \
	{ \
		coretiming_force_check(); \
		return mips->pc; \
	} \
	IR_NEXT

/* Aligned to that size, a constant, which makes it fast */
static INLINE bool ir_valid_address(u32 address, u32 size)
{
	if ((address & (0x3E000000 | (size - 1))) == 0x08000000)
		return true;
	/* 0xBxx above: Let's disallow kernel-flagged VRAM. We don't have it mapped and I am not sure if it's accessible. */
	if ((address & (0xBF800000 | (size - 1))) == 0x04000000)
		return true;
	if ((address & (0x3FFFC000 | (size - 1))) == 0x00010000)
		return true;
	if ((address & 0x3FFFFFFF) >= 0x08000000 && (address & 0x3FFFFFFF) < 0x08000000 + g_MemorySize)
		return (address & (size - 1)) == 0;
	return false;
}

static NO_INLINE bool valid_unaligned(u32 addr, u32 size)
{
	return IsValidAddress(addr) && IsValidAddress(addr + size - 1);
}

/* True if the core has stopped because of it. */
static NO_INLINE bool bad_access(MIPSState *mips, u32 addr, u32 size, int type)
{
	Core_MemoryException(addr, size, mips->pc, type, NULL);
	if (CORE_STATE() == CORE_RUNNING_CPU)
		return false;
	coretiming_force_check();
	return true;
}

/* As above, for the ValidateAddress instructions */
static NO_INLINE bool bad_validated(u32 pc, u32 addr, u32 size, u32 is_write)
{
	int type = MEMORY_EXCEPTION_ALIGNMENT;

	if (!ir_valid_address(addr, size))
	{
		if (size > 4)
			type = is_write ? MEMORY_EXCEPTION_WRITE_BLOCK : MEMORY_EXCEPTION_READ_BLOCK;
		else
			type = is_write ? MEMORY_EXCEPTION_WRITE_WORD : MEMORY_EXCEPTION_READ_WORD;
	}
	Core_MemoryException(addr, size, pc, type, NULL);
	return CORE_STATE() != CORE_RUNNING_CPU;
}

static INLINE bool ir_validate_address(u32 pc, u32 addr, u32 size, u32 is_write)
{
	return (!ir_valid_address(addr, size) || (addr & (size - 1)) != 0) && bad_validated(pc, addr, size, is_write);
}

/* The registers of a vector are aligned to its size. */
#if PPSSPP_ARCH(SSE2)

typedef __m128 vec4_t;

static INLINE vec4_t vec4_load(const float *f) { return _mm_load_ps(f); }
static INLINE void vec4_store(float *f, vec4_t v) { _mm_store_ps(f, v); }
static INLINE vec4_t vec4_add(vec4_t a, vec4_t b) { return _mm_add_ps(a, b); }
static INLINE vec4_t vec4_sub(vec4_t a, vec4_t b) { return _mm_sub_ps(a, b); }
static INLINE vec4_t vec4_mul(vec4_t a, vec4_t b) { return _mm_mul_ps(a, b); }
static INLINE vec4_t vec4_div(vec4_t a, vec4_t b) { return _mm_div_ps(a, b); }
static INLINE vec4_t vec4_scale(vec4_t a, float f) { return _mm_mul_ps(a, _mm_set1_ps(f)); }
static INLINE vec4_t vec4_neg(vec4_t a) { return _mm_xor_ps(a, _mm_castsi128_ps(_mm_set1_epi32((int)0x80000000))); }
static INLINE vec4_t vec4_abs(vec4_t a) { return _mm_and_ps(a, _mm_castsi128_ps(_mm_set1_epi32(0x7FFFFFFF))); }

/* Each byte to the top of a lane */
static INLINE void vec4_unpack8(u32 *out, u32 bytes)
{
	__m128i v = _mm_cvtsi32_si128((int)bytes);

	v = _mm_unpacklo_epi8(v, _mm_setzero_si128());
	v = _mm_unpacklo_epi16(v, _mm_setzero_si128());
	_mm_store_si128((__m128i *)out, _mm_slli_epi32(v, 24));
}

/* The top byte of each lane */
static INLINE u32 vec4_pack32(const u32 *lanes)
{
	__m128i v = _mm_srli_epi32(_mm_loadu_si128((const __m128i *)lanes), 24);

	v = _mm_packs_epi32(v, v);
	return (u32)_mm_cvtsi128_si32(_mm_packus_epi16(v, v));
}

/* Bits 30-23 of each lane, with negative lanes clamped to zero: an arithmetic shift leaves 0-255 for positive
 * lanes and negative values for negative ones, which the unsigned saturation in the second pack turns into 0. */
static INLINE u32 vec4_pack31(const u32 *lanes)
{
	__m128i v = _mm_srai_epi32(_mm_loadu_si128((const __m128i *)lanes), 23);

	v = _mm_packs_epi32(v, v);
	return (u32)_mm_cvtsi128_si32(_mm_packus_epi16(v, v));
}

#else

#if PPSSPP_ARCH(ARM_NEON)

typedef float32x4_t vec4_t;

static INLINE vec4_t vec4_load(const float *f) { return vld1q_f32(f); }
static INLINE void vec4_store(float *f, vec4_t v) { vst1q_f32(f, v); }
static INLINE vec4_t vec4_add(vec4_t a, vec4_t b) { return vaddq_f32(a, b); }
static INLINE vec4_t vec4_sub(vec4_t a, vec4_t b) { return vsubq_f32(a, b); }
static INLINE vec4_t vec4_mul(vec4_t a, vec4_t b) { return vmulq_f32(a, b); }
static INLINE vec4_t vec4_scale(vec4_t a, float f) { return vmulq_n_f32(a, f); }
static INLINE vec4_t vec4_neg(vec4_t a) { return vnegq_f32(a); }
static INLINE vec4_t vec4_abs(vec4_t a) { return vabsq_f32(a); }

static INLINE vec4_t vec4_div(vec4_t a, vec4_t b)
{
#if PPSSPP_ARCH(ARM64_NEON)
	return vdivq_f32(a, b);
#else
	float x[4], y[4];
	int i;

	vst1q_f32(x, a);
	vst1q_f32(y, b);
	for (i = 0; i < 4; i++)
		x[i] /= y[i];
	return vld1q_f32(x);
#endif
}

#else

typedef struct
{
	float f[4];
} vec4_t;

#define VEC4_OP(name, expression) \
	static INLINE vec4_t name(vec4_t a, vec4_t b) \
	{ \
		int i; \
		for (i = 0; i < 4; i++) \
			a.f[i] = expression; \
		return a; \
	}

VEC4_OP(vec4_add, a.f[i] + b.f[i])
VEC4_OP(vec4_sub, a.f[i] - b.f[i])
VEC4_OP(vec4_mul, a.f[i] * b.f[i])
VEC4_OP(vec4_div, a.f[i] / b.f[i])

static INLINE vec4_t vec4_load(const float *f)
{
	vec4_t v;

	memcpy(v.f, f, sizeof(v.f));
	return v;
}

static INLINE void vec4_store(float *f, vec4_t v)
{
	memcpy(f, v.f, sizeof(v.f));
}

static INLINE vec4_t vec4_scale(vec4_t a, float f)
{
	int i;

	for (i = 0; i < 4; i++)
		a.f[i] *= f;
	return a;
}

static INLINE vec4_t vec4_neg(vec4_t a)
{
	int i;

	for (i = 0; i < 4; i++)
		a.f[i] = -a.f[i];
	return a;
}

static INLINE vec4_t vec4_abs(vec4_t a)
{
	int i;

	for (i = 0; i < 4; i++)
		a.f[i] = float_from_bits(float_to_bits(a.f[i]) & 0x7FFFFFFF);
	return a;
}

#endif

/* Each byte to the top of a lane */
static INLINE void vec4_unpack8(u32 *out, u32 bytes)
{
	out[0] = bytes << 24;
	out[1] = (bytes << 16) & 0xFF000000;
	out[2] = (bytes << 8) & 0xFF000000;
	out[3] = bytes & 0xFF000000;
}

/* The top byte of each lane */
static INLINE u32 vec4_pack32(const u32 *lanes)
{
	return (lanes[0] >> 24) | ((lanes[1] >> 16) & 0xFF00) | ((lanes[2] >> 8) & 0xFF0000) | (lanes[3] & 0xFF000000);
}

/* Bits 30-23 of each lane, with negative lanes clamped to zero */
static INLINE u32 vec4_pack31(const u32 *lanes)
{
	u32 value = 0;
	int i;

	for (i = 0; i < 4; i++)
	{
		if ((s32)lanes[i] > 0)
			value |= ((lanes[i] >> 23) & 0xFF) << (8 * i);
	}
	return value;
}

#endif

u32 IRInterpret(MIPSState *mips, const IRInst *inst)
{
#ifdef IR_THREADED_DISPATCH
	static const void *const dispatch[IROP_COUNT] = {
#define X(name, text, types, flags) &&L_##name,
#include "Core/MIPS/IR/IROps.h"
#undef X
	};

	IR_JUMP;
#else
	for (;;)
	{
		switch (inst->op)
		{
#endif

	IR_CASE(SetConst)
		IR_R[inst->dest] = inst->constant;
		IR_NEXT;

	IR_CASE(SetConstF)
		memcpy(&IR_F[inst->dest], &inst->constant, 4);
		IR_NEXT;

	IR_CASE(Add)
		IR_R[inst->dest] = IR_R[inst->src1] + IR_R[inst->src2];
		IR_NEXT;

	IR_CASE(Sub)
		IR_R[inst->dest] = IR_R[inst->src1] - IR_R[inst->src2];
		IR_NEXT;

	IR_CASE(And)
		IR_R[inst->dest] = IR_R[inst->src1] & IR_R[inst->src2];
		IR_NEXT;

	IR_CASE(Or)
		IR_R[inst->dest] = IR_R[inst->src1] | IR_R[inst->src2];
		IR_NEXT;

	IR_CASE(Xor)
		IR_R[inst->dest] = IR_R[inst->src1] ^ IR_R[inst->src2];
		IR_NEXT;

	IR_CASE(Mov)
		IR_R[inst->dest] = IR_R[inst->src1];
		IR_NEXT;

	IR_CASE(AddConst)
		IR_R[inst->dest] = IR_R[inst->src1] + inst->constant;
		IR_NEXT;

	/* For this one, it's worth having a "unary" variant of the above that only needs to read one register param. */
	IR_CASE(OptAddConst)
		IR_R[inst->dest] += inst->constant;
		IR_NEXT;

	IR_CASE(SubConst)
		IR_R[inst->dest] = IR_R[inst->src1] - inst->constant;
		IR_NEXT;

	IR_CASE(AndConst)
		IR_R[inst->dest] = IR_R[inst->src1] & inst->constant;
		IR_NEXT;

	/* For this one, it's worth having a "unary" variant of the above that only needs to read one register param. */
	IR_CASE(OptAndConst)
		IR_R[inst->dest] &= inst->constant;
		IR_NEXT;

	IR_CASE(OrConst)
		IR_R[inst->dest] = IR_R[inst->src1] | inst->constant;
		IR_NEXT;

	IR_CASE(OptOrConst)
		IR_R[inst->dest] |= inst->constant;
		IR_NEXT;

	IR_CASE(XorConst)
		IR_R[inst->dest] = IR_R[inst->src1] ^ inst->constant;
		IR_NEXT;

	IR_CASE(Neg)
		IR_R[inst->dest] = 0 - IR_R[inst->src1];
		IR_NEXT;

	IR_CASE(Not)
		IR_R[inst->dest] = ~IR_R[inst->src1];
		IR_NEXT;

	IR_CASE(Ext8to32)
		IR_R[inst->dest] = (u32)(s8)IR_R[inst->src1];
		IR_NEXT;

	IR_CASE(Ext16to32)
		IR_R[inst->dest] = (u32)(s16)IR_R[inst->src1];
		IR_NEXT;

	IR_CASE(ReverseBits)
		IR_R[inst->dest] = reverse_bits32(IR_R[inst->src1]);
		IR_NEXT;

	IR_CASE(Load8)
	{
		const u32 addr = IR_R[inst->src1] + inst->constant;

		IR_CHECK_ACCESS(addr, 1, READ, IR_R[inst->dest] = 0);
		IR_R[inst->dest] = ReadUnchecked_U8(addr);
		IR_NEXT;
	}

	IR_CASE(Load8Ext)
	{
		const u32 addr = IR_R[inst->src1] + inst->constant;

		IR_CHECK_ACCESS(addr, 1, READ, IR_R[inst->dest] = 0);
		IR_R[inst->dest] = (u32)(s8)ReadUnchecked_U8(addr);
		IR_NEXT;
	}

	IR_CASE(Load16)
	{
		const u32 addr = IR_R[inst->src1] + inst->constant;

		IR_CHECK_ACCESS(addr, 2, READ, IR_R[inst->dest] = 0);
		IR_R[inst->dest] = ReadUnchecked_U16(addr);
		IR_NEXT;
	}

	IR_CASE(Load16Ext)
	{
		const u32 addr = IR_R[inst->src1] + inst->constant;

		IR_CHECK_ACCESS(addr, 2, READ, IR_R[inst->dest] = 0);
		IR_R[inst->dest] = (u32)(s16)ReadUnchecked_U16(addr);
		IR_NEXT;
	}

	IR_CASE(Load32)
	{
		const u32 addr = IR_R[inst->src1] + inst->constant;

		IR_CHECK_ACCESS(addr, 4, READ, IR_R[inst->dest] = 0);
		IR_R[inst->dest] = ReadUnchecked_U32(addr);
		IR_NEXT;
	}

	IR_CASE(Load32Left)
	{
		const u32 addr = IR_R[inst->src1] + inst->constant;
		const u32 shift = (addr & 3) * 8;
		const u32 destMask = 0x00ffffff >> shift;
		u32 mem;

		IR_CHECK_ACCESS(addr & 0xfffffffc, 4, READ, IR_R[inst->dest] &= destMask);
		mem = ReadUnchecked_U32(addr & 0xfffffffc);
		IR_R[inst->dest] = (IR_R[inst->dest] & destMask) | (mem << (24 - shift));
		IR_NEXT;
	}

	IR_CASE(Load32Right)
	{
		const u32 addr = IR_R[inst->src1] + inst->constant;
		const u32 shift = (addr & 3) * 8;
		const u32 destMask = 0xffffff00 << (24 - shift);
		u32 mem;

		IR_CHECK_ACCESS(addr & 0xfffffffc, 4, READ, IR_R[inst->dest] &= destMask);
		mem = ReadUnchecked_U32(addr & 0xfffffffc);
		IR_R[inst->dest] = (IR_R[inst->dest] & destMask) | (mem >> shift);
		IR_NEXT;
	}

	IR_CASE(Load32Linked)
	{
		const u32 addr = IR_R[inst->src1] + inst->constant;

		mips->llBit = 1;
		if (inst->dest != MIPS_REG_ZERO)
		{
			IR_CHECK_ACCESS(addr, 4, READ, IR_R[inst->dest] = 0);
			IR_R[inst->dest] = ReadUnchecked_U32(addr);
		}
		IR_NEXT;
	}

	IR_CASE(LoadFloat)
	{
		const u32 addr = IR_R[inst->src1] + inst->constant;

		IR_CHECK_ACCESS(addr, 4, READ, IR_F[inst->dest] = 0);
		IR_F[inst->dest] = ReadUnchecked_Float(addr);
		IR_NEXT;
	}

	IR_CASE(Store8)
	{
		const u32 addr = IR_R[inst->src1] + inst->constant;

		IR_CHECK_ACCESS(addr, 1, WRITE, );
		WriteUnchecked_U8(IR_R[inst->dest], addr);
		IR_NEXT;
	}

	IR_CASE(Store16)
	{
		const u32 addr = IR_R[inst->src1] + inst->constant;

		IR_CHECK_ACCESS(addr, 2, WRITE, );
		WriteUnchecked_U16(IR_R[inst->dest], addr);
		IR_NEXT;
	}

	IR_CASE(Store32)
	{
		const u32 addr = IR_R[inst->src1] + inst->constant;

		IR_CHECK_ACCESS(addr, 4, WRITE, );
		WriteUnchecked_U32(IR_R[inst->dest], addr);
		IR_NEXT;
	}

	IR_CASE(Store32Left)
	{
		const u32 addr = IR_R[inst->src1] + inst->constant;
		const u32 shift = (addr & 3) * 8;
		u32 mem, memMask;

		IR_CHECK_ACCESS(addr & 0xfffffffc, 4, WRITE, );
		mem = ReadUnchecked_U32(addr & 0xfffffffc);
		memMask = 0xffffff00 << shift;
		WriteUnchecked_U32((IR_R[inst->dest] >> (24 - shift)) | (mem & memMask), addr & 0xfffffffc);
		IR_NEXT;
	}

	IR_CASE(Store32Right)
	{
		const u32 addr = IR_R[inst->src1] + inst->constant;
		const u32 shift = (addr & 3) * 8;
		u32 mem, memMask;

		IR_CHECK_ACCESS(addr & 0xfffffffc, 4, WRITE, );
		mem = ReadUnchecked_U32(addr & 0xfffffffc);
		memMask = 0x00ffffff >> (24 - shift);
		WriteUnchecked_U32((IR_R[inst->dest] << shift) | (mem & memMask), addr & 0xfffffffc);
		IR_NEXT;
	}

	IR_CASE(Store32Conditional)
	{
		const u32 addr = IR_R[inst->src1] + inst->constant;
		const u32 value = IR_R[inst->dest];
		const bool store = mips->llBit != 0;

		/* Dropping a store is success too, or the usual retry loop would spin on the address forever. */
		if (inst->dest != MIPS_REG_ZERO)
			IR_R[inst->dest] = store ? 1 : 0;
		if (store)
		{
			IR_CHECK_ACCESS(addr, 4, WRITE, );
			WriteUnchecked_U32(value, addr);
		}
		IR_NEXT;
	}

	IR_CASE(StoreFloat)
	{
		const u32 addr = IR_R[inst->src1] + inst->constant;

		IR_CHECK_ACCESS(addr, 4, WRITE, );
		WriteUnchecked_Float(IR_F[inst->dest], addr);
		IR_NEXT;
	}

	IR_CASE(LoadVec4)
	{
		const u32 base = IR_R[inst->src1] + inst->constant;

		IR_CHECK_ACCESS(base, 16, READ, memset(&IR_F[inst->dest], 0, 4 * 4));
		/* This compiles to a nice SSE load/store on x86, and hopefully similar on ARM. */
		memcpy(&IR_F[inst->dest], GetPointerUnchecked(base), 4 * 4);
		IR_NEXT;
	}

	IR_CASE(StoreVec4)
	{
		const u32 base = IR_R[inst->src1] + inst->constant;

		IR_CHECK_ACCESS(base, 16, WRITE, );
		memcpy(GetPointerWriteUnchecked(base), &IR_F[inst->dest], 4 * 4);
		IR_NEXT;
	}

	IR_CASE(Vec4Init)
		memcpy(&IR_F[inst->dest], vec4_init_values[inst->src1], 4 * sizeof(float));
		IR_NEXT;

	/* Can't use the SSE shuffle here because it takes an immediate. pshufb with a table would work though,
	 * or a big switch - there are only 256 shuffles possible (4^4) */
	IR_CASE(Vec4Shuffle)
	{
		float temp[4];
		u32 i, dest;

		for (i = 0; i < 4; i++)
			temp[i] = IR_F[(u32)inst->src1 + (u32)((inst->src2 >> (i * 2)) & 3)];
		dest = inst->dest;
		for (i = 0; i < 4; i++)
			IR_F[dest + i] = temp[i];
		IR_NEXT;
	}

	/* 90% of calls to this is inst->constant == 7 or inst->constant == 8. Some are 1 and 4, others very rare.
	 * Could use _mm_blendv_ps (SSE4+BMI), vbslq_f32 (ARM), __riscv_vmerge_vvm (RISC-V) */
	IR_CASE(Vec4Blend)
	{
		const u32 dest = inst->dest;
		const u32 src1 = inst->src1;
		const u32 src2 = inst->src2;
		const u32 constant = inst->constant;
		float temp[4];
		u32 i;

		for (i = 0; i < 4; i++)
			temp[i] = ((constant >> i) & 1) ? IR_F[src2 + i] : IR_F[src1 + i];
		for (i = 0; i < 4; i++)
			IR_F[dest + i] = temp[i];
		IR_NEXT;
	}

	IR_CASE(Vec4Mov)
		vec4_store(&IR_F[inst->dest], vec4_load(&IR_F[inst->src1]));
		IR_NEXT;

	IR_CASE(Vec4Add)
		vec4_store(&IR_F[inst->dest], vec4_add(vec4_load(&IR_F[inst->src1]), vec4_load(&IR_F[inst->src2])));
		IR_NEXT;

	IR_CASE(Vec4Sub)
		vec4_store(&IR_F[inst->dest], vec4_sub(vec4_load(&IR_F[inst->src1]), vec4_load(&IR_F[inst->src2])));
		IR_NEXT;

	IR_CASE(Vec4Mul)
		vec4_store(&IR_F[inst->dest], vec4_mul(vec4_load(&IR_F[inst->src1]), vec4_load(&IR_F[inst->src2])));
		IR_NEXT;

	IR_CASE(Vec4Div)
		vec4_store(&IR_F[inst->dest], vec4_div(vec4_load(&IR_F[inst->src1]), vec4_load(&IR_F[inst->src2])));
		IR_NEXT;

	IR_CASE(Vec4Scale)
		vec4_store(&IR_F[inst->dest], vec4_scale(vec4_load(&IR_F[inst->src1]), IR_F[inst->src2]));
		IR_NEXT;

	IR_CASE(Vec4Neg)
		vec4_store(&IR_F[inst->dest], vec4_neg(vec4_load(&IR_F[inst->src1])));
		IR_NEXT;

	IR_CASE(Vec4Abs)
		vec4_store(&IR_F[inst->dest], vec4_abs(vec4_load(&IR_F[inst->src1])));
		IR_NEXT;

	IR_CASE(Vec2Unpack16To31)
	{
		const u32 dest = inst->dest;
		const u32 src1 = inst->src1;
		const u32 temp0 = (IR_FI[src1] << 16) >> 1;
		const u32 temp1 = (IR_FI[src1] & 0xFFFF0000) >> 1;

		IR_FI[dest] = temp0;
		IR_FI[dest + 1] = temp1;
		IR_NEXT;
	}

	IR_CASE(Vec2Unpack16To32)
	{
		const u32 dest = inst->dest;
		const u32 src1 = inst->src1;
		const u32 temp0 = (IR_FI[src1] << 16);
		const u32 temp1 = (IR_FI[src1] & 0xFFFF0000);

		IR_FI[dest] = temp0;
		IR_FI[dest + 1] = temp1;
		IR_NEXT;
	}

	/* Used in Gran Turismo */
	IR_CASE(Vec4Unpack8To32)
		vec4_unpack8(&IR_FI[inst->dest], IR_FI[inst->src1]);
		IR_NEXT;

	IR_CASE(Vec2Pack32To16)
	{
		u32 val = IR_FI[inst->src1] >> 16;

		IR_FI[inst->dest] = val | (IR_FI[(u32)inst->src1 + 1] & 0xFFFF0000);
		IR_NEXT;
	}

	IR_CASE(Vec2Pack31To16)
	{
		/* Used in Tekken 6. Negative lanes clamp to zero. */
		const u32 s0 = (s32)IR_FI[inst->src1] < 0 ? 0 : IR_FI[inst->src1];
		const u32 s1 = (s32)IR_FI[(u32)inst->src1 + 1] < 0 ? 0 : IR_FI[(u32)inst->src1 + 1];

		IR_FI[inst->dest] = ((s0 >> 15) & 0xFFFF) | ((s1 << 1) & 0xFFFF0000);
		IR_NEXT;
	}

	IR_CASE(Vec4Pack32To8)
		IR_FI[inst->dest] = vec4_pack32(&IR_FI[inst->src1]);
		IR_NEXT;

	/* Used in Tekken 6, Gran Turismo */
	IR_CASE(Vec4Pack31To8)
		IR_FI[inst->dest] = vec4_pack31(&IR_FI[inst->src1]);
		IR_NEXT;

	/* For vuc2i, the weird one. */
	IR_CASE(Vec4DuplicateUpperBitsAndShift1)
	{
		const int src1 = inst->src1;
		const int dest = inst->dest;
		u32 temp[4];
		int i;

		for (i = 0; i < 4; i++)
		{
			u32 val = IR_FI[src1 + i];

			val = val | (val >> 8);
			val = val | (val >> 16);
			temp[i] = val >> 1;
		}
		for (i = 0; i < 4; i++)
			IR_FI[dest + i] = temp[i];
		IR_NEXT;
	}

	IR_CASE(FCmpVfpuBit)
	{
		const int op = inst->dest & 0xF;
		const int bit = inst->dest >> 4;
		int result = 0;

		switch (op)
		{
		case VC_EQ: result = IR_F[inst->src1] == IR_F[inst->src2]; break;
		case VC_NE: result = IR_F[inst->src1] != IR_F[inst->src2]; break;
		case VC_LT: result = IR_F[inst->src1] < IR_F[inst->src2]; break;
		case VC_LE: result = IR_F[inst->src1] <= IR_F[inst->src2]; break;
		case VC_GT: result = IR_F[inst->src1] > IR_F[inst->src2]; break;
		case VC_GE: result = IR_F[inst->src1] >= IR_F[inst->src2]; break;
		case VC_EZ: result = IR_F[inst->src1] == 0.0f; break;
		case VC_NZ: result = IR_F[inst->src1] != 0.0f; break;
		case VC_EN: result = my_isnan(IR_F[inst->src1]); break;
		case VC_NN: result = !my_isnan(IR_F[inst->src1]); break;
		case VC_EI: result = my_isinf(IR_F[inst->src1]); break;
		case VC_NI: result = !my_isinf(IR_F[inst->src1]); break;
		case VC_ES: result = my_isnanorinf(IR_F[inst->src1]); break;
		case VC_NS: result = !my_isnanorinf(IR_F[inst->src1]); break;
		case VC_TR: result = 1; break;
		case VC_FL: result = 0; break;
		default:
			result = 0;
		}
		if (result != 0)
			mips->vfpuCtrl[VFPU_CTRL_CC] |= (1 << bit);
		else
			mips->vfpuCtrl[VFPU_CTRL_CC] &= ~(1 << bit);
		IR_NEXT;
	}

	IR_CASE(FCmpVfpuAggregate)
	{
		const u32 mask = inst->dest;
		const u32 cc = mips->vfpuCtrl[VFPU_CTRL_CC];
		int anyBit = (cc & mask) ? 0x10 : 0x00;
		int allBit = (cc & mask) == mask ? 0x20 : 0x00;

		mips->vfpuCtrl[VFPU_CTRL_CC] = (cc & ~0x30) | anyBit | allBit;
		IR_NEXT;
	}

	IR_CASE(FCmovVfpuCC)
		if (((mips->vfpuCtrl[VFPU_CTRL_CC] >> (inst->src2 & 0xf)) & 1) == ((u32)inst->src2 >> 7))
			IR_F[inst->dest] = IR_F[inst->src1];
		IR_NEXT;

	/* Not quickly implementable on all platforms, unfortunately.
	 * Though, this is still pretty fast compared to one split into multiple IR instructions. */
	IR_CASE(Vec4Dot)
	{
		const float *a = &IR_F[(u32)inst->src1];
		const float *b = &IR_F[(u32)inst->src2];

		IR_F[inst->dest] = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
		IR_NEXT;
	}

	IR_CASE(FSin)
		IR_F[inst->dest] = vfpu_sin(IR_F[inst->src1]);
		IR_NEXT;

	IR_CASE(FCos)
		IR_F[inst->dest] = vfpu_cos(IR_F[inst->src1]);
		IR_NEXT;

	IR_CASE(FRSqrt)
		IR_F[inst->dest] = vfpu_rsqrt(IR_F[inst->src1]);
		IR_NEXT;

	IR_CASE(FRecip)
		IR_F[inst->dest] = vfpu_rcp(IR_F[inst->src1]);
		IR_NEXT;

	IR_CASE(FAsin)
		IR_F[inst->dest] = vfpu_asin(IR_F[inst->src1]);
		IR_NEXT;

	IR_CASE(FVSqrt)
		IR_F[inst->dest] = vfpu_sqrt(IR_F[inst->src1]);
		IR_NEXT;

	IR_CASE(FExp2)
		IR_F[inst->dest] = vfpu_exp2(IR_F[inst->src1]);
		IR_NEXT;

	IR_CASE(FLog2)
		IR_F[inst->dest] = vfpu_log2(IR_F[inst->src1]);
		IR_NEXT;

	IR_CASE(FSinCos)
	{
		float s, c;

		vfpu_sincos(IR_F[inst->src1], &s, &c);
		IR_F[inst->dest] = s;
		IR_F[inst->dest + 1] = c;
		IR_NEXT;
	}

	IR_CASE(FHalfToFloat)
		IR_FI[inst->dest] = vfpu_h2f((u16)(inst->src2 ? IR_FI[inst->src1] >> 16 : IR_FI[inst->src1] & 0xFFFF));
		IR_NEXT;

	IR_CASE(ShlImm)
		IR_R[inst->dest] = IR_R[inst->src1] << (int)inst->src2;
		IR_NEXT;

	IR_CASE(ShrImm)
		IR_R[inst->dest] = IR_R[inst->src1] >> (int)inst->src2;
		IR_NEXT;

	IR_CASE(SarImm)
		IR_R[inst->dest] = (s32)IR_R[inst->src1] >> (int)inst->src2;
		IR_NEXT;

	IR_CASE(RorImm)
		IR_R[inst->dest] = rotate_right32(IR_R[inst->src1], inst->src2);
		IR_NEXT;

	IR_CASE(Shl)
		IR_R[inst->dest] = IR_R[inst->src1] << (IR_R[inst->src2] & 31);
		IR_NEXT;

	IR_CASE(Shr)
		IR_R[inst->dest] = IR_R[inst->src1] >> (IR_R[inst->src2] & 31);
		IR_NEXT;

	IR_CASE(Sar)
		IR_R[inst->dest] = (s32)IR_R[inst->src1] >> (IR_R[inst->src2] & 31);
		IR_NEXT;

	IR_CASE(Ror)
		IR_R[inst->dest] = rotate_right32(IR_R[inst->src1], IR_R[inst->src2]);
		IR_NEXT;

	IR_CASE(Clz)
		IR_R[inst->dest] = clz32(IR_R[inst->src1]);
		IR_NEXT;

	IR_CASE(Slt)
		IR_R[inst->dest] = (s32)IR_R[inst->src1] < (s32)IR_R[inst->src2];
		IR_NEXT;

	IR_CASE(SltU)
		IR_R[inst->dest] = IR_R[inst->src1] < IR_R[inst->src2];
		IR_NEXT;

	IR_CASE(SltConst)
		IR_R[inst->dest] = (s32)IR_R[inst->src1] < (s32)inst->constant;
		IR_NEXT;

	IR_CASE(SltUConst)
		IR_R[inst->dest] = IR_R[inst->src1] < inst->constant;
		IR_NEXT;

	IR_CASE(MovZ)
		if (IR_R[inst->src1] == 0)
			IR_R[inst->dest] = IR_R[inst->src2];
		IR_NEXT;

	IR_CASE(MovNZ)
		if (IR_R[inst->src1] != 0)
			IR_R[inst->dest] = IR_R[inst->src2];
		IR_NEXT;

	IR_CASE(Max)
		IR_R[inst->dest] = (s32)IR_R[inst->src1] > (s32)IR_R[inst->src2] ? IR_R[inst->src1] : IR_R[inst->src2];
		IR_NEXT;

	IR_CASE(Min)
		IR_R[inst->dest] = (s32)IR_R[inst->src1] < (s32)IR_R[inst->src2] ? IR_R[inst->src1] : IR_R[inst->src2];
		IR_NEXT;

	IR_CASE(MtLo)
		mips->lo = IR_R[inst->src1];
		IR_NEXT;

	IR_CASE(MtHi)
		mips->hi = IR_R[inst->src1];
		IR_NEXT;

	IR_CASE(MfLo)
		IR_R[inst->dest] = mips->lo;
		IR_NEXT;

	IR_CASE(MfHi)
		IR_R[inst->dest] = mips->hi;
		IR_NEXT;

	IR_CASE(Mult)
	{
		s64 result = (s64)(s32)IR_R[inst->src1] * (s64)(s32)IR_R[inst->src2];

		memcpy(&mips->lo, &result, 8); /* note: lo is followed by hi, so this is ok (little-endian). */
		IR_NEXT;
	}

	IR_CASE(MultU)
	{
		u64 result = (u64)IR_R[inst->src1] * (u64)IR_R[inst->src2];

		memcpy(&mips->lo, &result, 8);
		IR_NEXT;
	}

	IR_CASE(Madd)
	{
		u64 result;

		memcpy(&result, &mips->lo, 8);
		result += (u64)((s64)(s32)IR_R[inst->src1] * (s64)(s32)IR_R[inst->src2]);
		memcpy(&mips->lo, &result, 8);
		IR_NEXT;
	}

	IR_CASE(MaddU)
	{
		u64 result;

		memcpy(&result, &mips->lo, 8);
		result += (u64)IR_R[inst->src1] * (u64)IR_R[inst->src2];
		memcpy(&mips->lo, &result, 8);
		IR_NEXT;
	}

	IR_CASE(Msub)
	{
		u64 result;

		memcpy(&result, &mips->lo, 8);
		result -= (u64)((s64)(s32)IR_R[inst->src1] * (s64)(s32)IR_R[inst->src2]);
		memcpy(&mips->lo, &result, 8);
		IR_NEXT;
	}

	IR_CASE(MsubU)
	{
		u64 result;

		memcpy(&result, &mips->lo, 8);
		result -= (u64)IR_R[inst->src1] * (u64)IR_R[inst->src2];
		memcpy(&mips->lo, &result, 8);
		IR_NEXT;
	}

	IR_CASE(Div)
	{
		s32 numerator = (s32)IR_R[inst->src1];
		s32 denominator = (s32)IR_R[inst->src2];

		if (numerator == (s32)0x80000000 && denominator == -1)
		{
			/* The one overflow. Hardware leaves the remainder at zero (cpu/cpu_alu/cpu_div). */
			mips->lo = 0x80000000;
			mips->hi = 0;
		}
		else if (denominator != 0)
		{
			mips->lo = (u32)(numerator / denominator);
			mips->hi = (u32)(numerator % denominator);
		}
		else
		{
			mips->lo = numerator < 0 ? 1 : -1;
			mips->hi = numerator;
		}
		IR_NEXT;
	}

	IR_CASE(DivU)
	{
		u32 numerator = IR_R[inst->src1];
		u32 denominator = IR_R[inst->src2];

		if (denominator != 0)
		{
			mips->lo = numerator / denominator;
			mips->hi = numerator % denominator;
		}
		else
		{
			mips->lo = numerator <= 0xFFFF ? 0xFFFF : -1;
			mips->hi = numerator;
		}
		IR_NEXT;
	}

	IR_CASE(BSwap16)
	{
		u32 x = IR_R[inst->src1];

		/* Don't think we can beat this with intrinsics. */
		IR_R[inst->dest] = ((x & 0xFF00FF00) >> 8) | ((x & 0x00FF00FF) << 8);
		IR_NEXT;
	}

	IR_CASE(BSwap32)
		IR_R[inst->dest] = swap_bytes32(IR_R[inst->src1]);
		IR_NEXT;

	IR_CASE(FAdd)
		IR_F[inst->dest] = IR_F[inst->src1] + IR_F[inst->src2];
		IR_NEXT;

	IR_CASE(FSub)
		IR_F[inst->dest] = IR_F[inst->src1] - IR_F[inst->src2];
		IR_NEXT;

	IR_CASE(FMul)
	{
		float a = IR_F[inst->src1];
		float b = IR_F[inst->src2];

		if ((b == 0.0f && my_isinf(a)) || (a == 0.0f && my_isinf(b)))
			IR_FI[inst->dest] = 0x7fc00000;
		else
			IR_F[inst->dest] = a * b;
		IR_NEXT;
	}

	IR_CASE(FDiv)
		IR_F[inst->dest] = IR_F[inst->src1] / IR_F[inst->src2];
		IR_NEXT;

	IR_CASE(FMin)
		if (my_isnan(IR_F[inst->src1]) || my_isnan(IR_F[inst->src2]))
		{
			/* See interpreter for this logic: this is for vmin, we're comparing mantissa+exp. */
			if (IR_FS[inst->src1] < 0 && IR_FS[inst->src2] < 0)
				IR_FS[inst->dest] = MAX(IR_FS[inst->src2], IR_FS[inst->src1]);
			else
				IR_FS[inst->dest] = MIN(IR_FS[inst->src2], IR_FS[inst->src1]);
		}
		else
		{
			/* Of two zeroes the second is taken, whatever its sign. */
			IR_F[inst->dest] = MIN(IR_F[inst->src1], IR_F[inst->src2]);
		}
		IR_NEXT;

	IR_CASE(FMax)
		if (my_isnan(IR_F[inst->src1]) || my_isnan(IR_F[inst->src2]))
		{
			/* See interpreter for this logic: this is for vmax, we're comparing mantissa+exp. */
			if (IR_FS[inst->src1] < 0 && IR_FS[inst->src2] < 0)
				IR_FS[inst->dest] = MIN(IR_FS[inst->src2], IR_FS[inst->src1]);
			else
				IR_FS[inst->dest] = MAX(IR_FS[inst->src2], IR_FS[inst->src1]);
		}
		else
			IR_F[inst->dest] = MAX(IR_F[inst->src1], IR_F[inst->src2]);
		IR_NEXT;

	IR_CASE(FMov)
		IR_F[inst->dest] = IR_F[inst->src1];
		IR_NEXT;

	IR_CASE(FAbs)
		IR_FI[inst->dest] = IR_FI[inst->src1] & 0x7FFFFFFF;
		IR_NEXT;

	IR_CASE(FSqrt)
	{
		float src = IR_F[inst->src1];

		IR_F[inst->dest] = (float)sqrt(src);
		/* A negative input gives a positive NaN, not the host's (cpu/fpu/roundmode). */
		if (src < 0.0f)
			IR_FI[inst->dest] = 0x7FC00000;
		IR_NEXT;
	}

	IR_CASE(FNeg)
		IR_F[inst->dest] = -IR_F[inst->src1];
		IR_NEXT;

	IR_CASE(FSat0_1)
		/* We have to do this carefully to handle NAN and -0.0f. */
		IR_F[inst->dest] = vfpu_clamp(IR_F[inst->src1], 0.0f, 1.0f);
		IR_NEXT;

	IR_CASE(FSatMinus1_1)
		IR_F[inst->dest] = vfpu_clamp(IR_F[inst->src1], -1.0f, 1.0f);
		IR_NEXT;

	IR_CASE(FSign)
	{
		/* Bitwise trickery. Denormals give zero, as on the hardware. */
		u32 val;

		memcpy(&val, &IR_F[inst->src1], sizeof(u32));
		if ((val & 0x7F800000) == 0)
			IR_F[inst->dest] = 0.0f;
		else if ((val >> 31) == 0)
			IR_F[inst->dest] = 1.0f;
		else
			IR_F[inst->dest] = -1.0f;
		IR_NEXT;
	}

	IR_CASE(FpCondFromReg)
		/* Note: the register is in src1, see the "_G" meta - the native backends read it there. */
		mips->fpcond = IR_R[inst->src1];
		IR_NEXT;

	IR_CASE(FpCondToReg)
		IR_R[inst->dest] = mips->fpcond;
		IR_NEXT;

	IR_CASE(FpCtrlFromReg)
		mips->fcr31 = IR_R[inst->src1] & 0x0181FFFF;
		/* Extract the new fpcond value.
		 * TODO: Is it really helping us to keep it separate? */
		mips->fpcond = (mips->fcr31 >> 23) & 1;
		IR_NEXT;

	IR_CASE(FpCtrlToReg)
		/* Update the fpcond bit first. */
		mips->fcr31 = (mips->fcr31 & ~(1 << 23)) | ((mips->fpcond & 1) << 23);
		IR_R[inst->dest] = mips->fcr31;
		IR_NEXT;

	IR_CASE(VfpuCtrlToReg)
		IR_R[inst->dest] = mips->vfpuCtrl[inst->src1];
		IR_NEXT;

	IR_CASE(FRound)
		IR_FS[inst->dest] = SaturatedFloatToInt(round_ieee_754(IR_F[inst->src1]));
		IR_NEXT;

	IR_CASE(FTrunc)
		IR_FS[inst->dest] = SaturatedFloatToInt(IR_F[inst->src1]);
		IR_NEXT;

	IR_CASE(FCeil)
		IR_FS[inst->dest] = SaturatedFloatToInt(ceil(IR_F[inst->src1]));
		IR_NEXT;

	IR_CASE(FFloor)
		IR_FS[inst->dest] = SaturatedFloatToInt(floor(IR_F[inst->src1]));
		IR_NEXT;

	IR_CASE(FCmp)
		switch (inst->dest)
		{
		case IRFCMP_False:
			mips->fpcond = 0;
			break;
		case IRFCMP_EitherUnordered:
		{
			float a = IR_F[inst->src1];
			float b = IR_F[inst->src2];

			mips->fpcond = !(a > b || a < b || a == b);
			break;
		}
		case IRFCMP_EqualOrdered:
			mips->fpcond = IR_F[inst->src1] == IR_F[inst->src2];
			break;
		case IRFCMP_EqualUnordered:
			mips->fpcond = IR_F[inst->src1] == IR_F[inst->src2] || my_isnan(IR_F[inst->src1]) || my_isnan(IR_F[inst->src2]);
			break;
		case IRFCMP_LessEqualOrdered:
			mips->fpcond = IR_F[inst->src1] <= IR_F[inst->src2];
			break;
		case IRFCMP_LessEqualUnordered:
			mips->fpcond = !(IR_F[inst->src1] > IR_F[inst->src2]);
			break;
		case IRFCMP_LessOrdered:
			mips->fpcond = IR_F[inst->src1] < IR_F[inst->src2];
			break;
		case IRFCMP_LessUnordered:
			mips->fpcond = !(IR_F[inst->src1] >= IR_F[inst->src2]);
			break;
		}
		IR_NEXT;

	IR_CASE(FCvtSW)
		IR_F[inst->dest] = (float)IR_FS[inst->src1];
		IR_NEXT;

	IR_CASE(FCvtWS)
	{
		float src = IR_F[inst->src1];

		/* TODO: Inline assembly to use here would be better. */
		switch (mips->fcr31 & 3)
		{
		case IRROUND_RINT_0: IR_FS[inst->dest] = SaturatedFloatToInt(round_ieee_754(src)); break;
		case IRROUND_CAST_1: IR_FS[inst->dest] = SaturatedFloatToInt(src); break;
		case IRROUND_CEIL_2: IR_FS[inst->dest] = SaturatedFloatToInt(ceil(src)); break;
		case IRROUND_FLOOR_3: IR_FS[inst->dest] = SaturatedFloatToInt(floor(src)); break;
		}
		IR_NEXT;
	}

	IR_CASE(FCvtScaledSW)
		IR_F[inst->dest] = (float)IR_FS[inst->src1] * (1.0f / (1U << (inst->src2 & 0x1F)));
		IR_NEXT;

	IR_CASE(FCvtScaledWS)
	{
		float src = IR_F[inst->src1];
		float mult;
		double sv;

		if (my_isnan(src))
		{
			/* TODO: True for negatives too? */
			IR_FS[inst->dest] = 0x7fffffff;
			IR_NEXT;
		}

		mult = (float)(1U << (inst->src2 & 0x1F));
		sv = src * mult; /* (float)0x7fffffff == (float)0x80000000 */
		/* Cap/floor it to 0x7fffffff / 0x80000000 */
		if (sv > (double)0x7fffffff)
			IR_FS[inst->dest] = 0x7fffffff;
		else if (sv <= (double)(int)0x80000000)
			IR_FS[inst->dest] = (s32)0x80000000;
		else
		{
			switch (inst->src2 >> 6)
			{
			case IRROUND_RINT_0: IR_FS[inst->dest] = (int)round_ieee_754(sv); break;
			case IRROUND_CAST_1: IR_FS[inst->dest] = src >= 0 ? (int)floor(sv) : (int)ceil(sv); break;
			case IRROUND_CEIL_2: IR_FS[inst->dest] = (int)ceil(sv); break;
			case IRROUND_FLOOR_3: IR_FS[inst->dest] = (int)floor(sv); break;
			}
		}
		IR_NEXT;
	}

	IR_CASE(FMovFromGPR)
		memcpy(&IR_F[inst->dest], &IR_R[inst->src1], 4);
		IR_NEXT;

	IR_CASE(OptFCvtSWFromGPR)
		IR_F[inst->dest] = (float)(int)IR_R[inst->src1];
		IR_NEXT;

	IR_CASE(FMovToGPR)
		memcpy(&IR_R[inst->dest], &IR_F[inst->src1], 4);
		IR_NEXT;

	IR_CASE(OptFMovToGPRShr8)
	{
		u32 temp;

		memcpy(&temp, &IR_F[inst->src1], 4);
		IR_R[inst->dest] = temp >> 8;
		IR_NEXT;
	}

	IR_CASE(ExitToConst)
		return inst->constant;

	IR_CASE(ExitToReg)
		return IR_R[inst->src1];

	/* The next instruction is the ExitToConst to take otherwise, never run itself. */
	IR_CASE(OptExitToConstIfEqElse)
		return IR_R[inst->src1] == IR_R[inst->src2] ? inst->constant : inst[1].constant;

	IR_CASE(OptExitToConstIfNeqElse)
		return IR_R[inst->src1] != IR_R[inst->src2] ? inst->constant : inst[1].constant;

	IR_CASE(OptExitToConstIfGtZElse)
		return (s32)IR_R[inst->src1] > 0 ? inst->constant : inst[1].constant;

	IR_CASE(OptExitToConstIfGeZElse)
		return (s32)IR_R[inst->src1] >= 0 ? inst->constant : inst[1].constant;

	IR_CASE(OptExitToConstIfLtZElse)
		return (s32)IR_R[inst->src1] < 0 ? inst->constant : inst[1].constant;

	IR_CASE(OptExitToConstIfLeZElse)
		return (s32)IR_R[inst->src1] <= 0 ? inst->constant : inst[1].constant;

	IR_CASE(ExitToConstIfEq)
		if (IR_R[inst->src1] == IR_R[inst->src2])
			return inst->constant;
		IR_NEXT;

	IR_CASE(ExitToConstIfNeq)
		if (IR_R[inst->src1] != IR_R[inst->src2])
			return inst->constant;
		IR_NEXT;

	IR_CASE(ExitToConstIfGtZ)
		if ((s32)IR_R[inst->src1] > 0)
			return inst->constant;
		IR_NEXT;

	IR_CASE(ExitToConstIfGeZ)
		if ((s32)IR_R[inst->src1] >= 0)
			return inst->constant;
		IR_NEXT;

	IR_CASE(ExitToConstIfLtZ)
		if ((s32)IR_R[inst->src1] < 0)
			return inst->constant;
		IR_NEXT;

	IR_CASE(ExitToConstIfLeZ)
		if ((s32)IR_R[inst->src1] <= 0)
			return inst->constant;
		IR_NEXT;

	IR_CASE(Downcount)
		mips->downcount -= (int)inst->constant;
		IR_NEXT;

	IR_CASE(SetPC)
		mips->pc = IR_R[inst->src1];
		IR_NEXT;

	IR_CASE(SetPCConst)
		mips->pc = inst->constant;
		IR_NEXT;

	/* The syscall is valid, and SetPC was executed before. */
	IR_CASE(Syscall)
		CallSyscall(inst->constant);
		if (CORE_STATE() != CORE_RUNNING_CPU)
			coretiming_force_check();
		IR_NEXT;

	/* The syscall is invalid. */
	IR_CASE(SyscallUnresolved)
		CallSyscallUnresolvedAtPC(inst->constant);
		if (CORE_STATE() != CORE_RUNNING_CPU)
			coretiming_force_check();
		IR_NEXT;

	IR_CASE(ExitToPC)
		return mips->pc;

	/* SLOW fallback. Can be made faster. Ideally should be removed but may be useful for debugging. */
	IR_CASE(Interpret)
		mips_interpret(mips, inst->constant);
		IR_NEXT;

	IR_CASE(CallReplacement)
	{
		const int cycles = GetReplacementFunc(inst->constant)->replaceFunc();

		IR_R[inst->dest] = cycles < 0 ? -1 : 0;
		mips->downcount -= cycles < 0 ? -cycles : cycles;
		IR_NEXT;
	}

	IR_CASE(SetCtrlVFPU)
		mips->vfpuCtrl[inst->dest] = inst->constant;
		IR_NEXT;

	IR_CASE(SetCtrlVFPUReg)
		mips->vfpuCtrl[inst->dest] = IR_R[inst->src1];
		IR_NEXT;

	IR_CASE(SetCtrlVFPUFReg)
		memcpy(&mips->vfpuCtrl[inst->dest], &IR_F[inst->src1], 4);
		IR_NEXT;

	IR_CASE(ApplyRoundingMode)
		mips_rounding_apply(mips);
		IR_NEXT;

	IR_CASE(RestoreRoundingMode)
		mips_rounding_restore();
		IR_NEXT;

	IR_CASE(UpdateRoundingMode)
		/* TODO: Implement */
		IR_NEXT;

	IR_CASE(Break)
		Core_BreakException(mips->pc);
		return mips->pc + 4;

	IR_CASE(ValidateAddress8)
		IR_VALIDATE(1);

	IR_CASE(ValidateAddress16)
		IR_VALIDATE(2);

	IR_CASE(ValidateAddress32)
		IR_VALIDATE(4);

	IR_CASE(ValidateAddress128)
		IR_VALIDATE(16);

	IR_CASE(Nop)
		IR_NEXT;

	IR_CASE(Bad)
		return mips->pc;

#ifndef IR_THREADED_DISPATCH
		default:
			return mips->pc;
		}
	}
#endif
}
