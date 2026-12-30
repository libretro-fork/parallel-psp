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

#pragma once

#include <boolean.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Core/MIPS/MIPSC.h"

#ifdef __cplusplus
extern "C" {
#endif

#define _VD (op & 0x7F)
#define _VS ((op >> 8) & 0x7F)
#define _VT ((op >> 16) & 0x7F)

static INLINE int Xpose(int v)
{
	return v ^ 0x20;
}

/* The VFPU uses weird angles where 4.0 represents a full circle. This makes it possible to return
 * exact 1.0/-1.0 values at certain angles.
 *
 * The current code attempts to match VFPU sin/cos exactly.
 * Possibly affected games:
 *     Final Fantasy III               (#2921 )
 *     Hitman Reborn 2                 (#12900)
 *     Cho Aniki Zero                  (#13705)
 *     Hajime no Ippo                  (#13671)
 *     Dissidia Duodecim Final Fantasy (#6710 )
 *
 * Messing around with the modulo functions? try https://www.desmos.com/calculator. */

float vfpu_sin(float);
float vfpu_cos(float);
void vfpu_sincos(float angle, float *sine, float *cosine);
/* vfpu_sincos with the sine in the low 32 bits of the result and the cosine in the high, for the JITs. */
double vfpu_sincos_packed(float);

float vfpu_asin(float);

static INLINE float vfpu_clamp(float v, float min, float max)
{
	/* Note: NAN is preserved, and -0.0 becomes +0.0 if min=+0.0. */
	return v >= max ? max : (v <= min ? min : v);
}

float vfpu_dot(const float a[4], const float b[4]);
/* The portable version vfpu_dot is checked against. */
float vfpu_dot_reference(const float a[4], const float b[4]);
float vfpu_sqrt(float a);
float vfpu_rsqrt(float a);

float vfpu_exp2(float);
float vfpu_rexp2(float);
float vfpu_log2(float);
float vfpu_rcp(float);

/* For vcst */
extern const float cst_constants[32];

void vrnd_init(u32 seed, u32 *rcx);
u32 vrnd_generate(u32 *rcx);

typedef enum VectorSize
{
	V_Single = 1,
	V_Pair = 2,
	V_Triple = 3,
	V_Quad = 4,
	V_Invalid = -1
} VectorSize;

typedef enum MatrixSize
{
	M_1x1 = 1,
	M_2x2 = 2,
	M_3x3 = 3,
	M_4x4 = 4,
	M_Invalid = -1
} MatrixSize;

static INLINE u32 VFPU_SWIZZLE(int x, int y, int z, int w)
{
	return (x << 0) | (y << 2) | (z << 4) | (w << 6);
}

static INLINE u32 VFPU_MASK(int x, int y, int z, int w)
{
	return (x << 0) | (y << 1) | (z << 2) | (w << 3);
}

static INLINE u32 VFPU_ANY_SWIZZLE(void)
{
	return 0x000000FF;
}

static INLINE u32 VFPU_ABS(int x, int y, int z, int w)
{
	return VFPU_MASK(x, y, z, w) << 8;
}

static INLINE u32 VFPU_NEGATE(int x, int y, int z, int w)
{
	return VFPU_MASK(x, y, z, w) << 16;
}

enum
{
	VFPU_CONST_NONE = -1,
	VFPU_CONST_ZERO,
	VFPU_CONST_ONE,
	VFPU_CONST_TWO,
	VFPU_CONST_HALF,
	VFPU_CONST_THREE,
	VFPU_CONST_THIRD,
	VFPU_CONST_FOURTH,
	VFPU_CONST_SIXTH
};

static INLINE u32 VFPU_MAKE_CONSTANTS(int x, int y, int z, int w)
{
	u32 result = 0;
	if (x != VFPU_CONST_NONE)
	{
		/* This sets the constant flag and the swizzle/abs flags for the right constant. */
		result |= ((x & 3) << 0) | ((x & 4) << 6) | (1 << 12);
	}
	if (y != VFPU_CONST_NONE)
		result |= ((y & 3) << 2) | ((y & 4) << 7) | (1 << 13);
	if (z != VFPU_CONST_NONE)
		result |= ((z & 3) << 4) | ((z & 4) << 8) | (1 << 14);
	if (w != VFPU_CONST_NONE)
		result |= ((w & 3) << 6) | ((w & 4) << 9) | (1 << 15);
	return result;
}

u32 VFPURewritePrefix(MIPSState *mips, int ctrl, u32 remove, u32 add);

void ReadMatrix(const MIPSState *mips, float *rd, MatrixSize size, int reg);
void WriteMatrix(MIPSState *mips, const float *rs, MatrixSize size, int reg);

void ReadVector(const MIPSState *mips, float *rd, VectorSize N, int reg);
void WriteVector(MIPSState *mips, const float *rs, VectorSize N, int reg);

void GetVectorRegs(u8 *regs, VectorSize N, int vectorReg);
void GetMatrixRegs(u8 regs[16], MatrixSize N, int matrixReg);

/* Translate between vector and matrix size. Possibly we should simply
 * join the two enums, but the type safety is kind of nice. */
VectorSize GetVectorSize(MatrixSize sz);

/* Note that if matrix is a transposed matrix (E format), GetColumn will actually return rows,
 * and vice versa. */
int GetColumnName(int matrix, MatrixSize msize, int column, int offset);
int GetRowName(int matrix, MatrixSize msize, int row, int offset);

void GetMatrixColumns(int matrixReg, MatrixSize msize, u8 vecs[4]);
void GetMatrixRows(int matrixReg, MatrixSize msize, u8 vecs[4]);

typedef enum MatrixOverlapType
{
	OVERLAP_NONE = 0,
	OVERLAP_PARTIAL = 1,
	OVERLAP_EQUAL = 2
	/* Transposed too?  (same space but transposed) */
} MatrixOverlapType;

/* What the jits check before they compile an instruction. A position of a prefix past the size may only be the
 * identity, and a position within it may not name a lane past it (which zeroes the result lane on hardware, see
 * cpu/vfpu/prefix_ctrl - the interpreter handles that). */
bool IsPrefixWithinSize(u32 prefix, VectorSize sz);
/* Whether lane di can be written while the others are still read. Vector regs can overlap in all sorts of swizzled
 * ways. The first one also takes a lane that is written to where it's read. tn can be 0. */
bool IsOverlapSafeAllowS(int dreg, int di, int sn, const u8 sregs[], int tn, const u8 tregs[]);
bool IsOverlapSafe(int dreg, int di, int sn, const u8 sregs[], int tn, const u8 tregs[]);

MatrixOverlapType GetMatrixOverlap(int m1, int m2, MatrixSize msize);

/* Returns a number from 0-7, good for checking overlap for 4x4 matrices. */
static INLINE int GetMtx(int matrixReg)
{
	return (matrixReg >> 2) & 7;
}

static INLINE VectorSize GetVecSize(u32 op)
{
	int a = (op >> 7) & 1;
	int b = (op >> 14) & 2;
	return (VectorSize)(a + b + 1); /* Safe, there are no other possibilities */
}

static INLINE MatrixSize GetMtxSize(u32 op)
{
	int a = (op >> 7) & 1;
	int b = (op >> 14) & 2;
	return (MatrixSize)(a + b + 1); /* Safe, there are no other possibilities */
}

VectorSize GetDoubleVectorSizeSafe(VectorSize sz);

static INLINE int GetNumVectorElements(VectorSize sz)
{
	switch (sz)
	{
	case V_Single: return 1;
	case V_Pair: return 2;
	case V_Triple: return 3;
	case V_Quad: return 4;
	default: return 1; /* let's not confuse static analyzers more than necessary. Anyway, in reality this is unreachable. */
	}
}

int GetMatrixSide(MatrixSize sz);
/* Its name as a disassembler has it, into out, which is what is returned. */
const char *GetVectorNotation(char out[8], int reg, VectorSize size);
const char *GetMatrixNotation(char out[8], int reg, MatrixSize size);
static INLINE bool IsMatrixTransposed(int matrixReg)
{
	return (matrixReg >> 5) & 1;
}
/* Whether it's one that has a name. The others wrap around at the edge of the 4x4 one they're in. */
static INLINE bool IsWholeMatrix(int matrixReg, MatrixSize sz)
{
	switch (sz)
	{
	case M_2x2: return (matrixReg & 1) == 0;
	case M_3x3: return (matrixReg & 2) == 0;
	case M_4x4: return (matrixReg & 0x43) == 0;
	default: return false;
	}
}
/* The same elements the other way round: the row it starts at becomes the column. Only for whole ones. */
static INLINE int TransposeMatrixReg(int matrixReg, MatrixSize sz)
{
	const int column = sz == M_2x2 ? 2 : 1;
	const int moved  = matrixReg & (0x40 | column);

	if (moved == 0x40 || moved == column)
		matrixReg ^= 0x40 | column;
	return matrixReg ^ 0x20;
}

bool GetVFPUCtrlMask(int reg, u32 *mask);
/* Bits a write to the register always sets, on top of the mask: the RNG state registers keep
 * 0x3F800000 in their top bits whatever is written (cpu/vfpu/vrnd). */
u32 GetVFPUCtrlSetBits(int reg);

float Float16ToFloat32(unsigned short l);

/* vh2f and vf2h, bit-exact to the hardware (cpu/vfpu/specials). vf2h truncates the mantissa,
 * flushes below 2^-14 to zero and keeps the low ten mantissa bits of a NaN; vh2f flushes
 * subnormal halves and keeps inf/NaN mantissa bits unshifted. */
u32 vfpu_h2f(u16 h);
/* vh2f of the lower or upper half of a word, with the word and result as float bits. For the JITs. */
float vfpu_h2f_lower(float word);
float vfpu_h2f_upper(float word);
u16 vfpu_f2h(u32 f);

#ifdef __cplusplus
}
#endif
